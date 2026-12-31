#define __BUILDING_LIBCSOUND
#include "csoundCore.h"
#include "gtest/gtest.h"
#include <algorithm>
#include <cstring>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <string>
#include <vector>

extern "C" uint64_t pfield_string_code_bits_c(int32_t index);

namespace {

uint64_t code_bits(cs_float code)
{
    uint64_t bits = 0;
    std::memcpy(&bits, &code, sizeof(code));
    return bits;
}

class StringAllocations {
public:
    explicit StringAllocations(CSOUND *engine)
        : csound(engine), previousHostData(csoundGetHostData(engine)),
          allocate(engine->Malloc), release(engine->Free)
    {
        csoundSetHostData(csound, this);
        csound->Malloc = recordAllocation;
        csound->Free = recordFree;
    }

    ~StringAllocations()
    {
        csound->Malloc = allocate;
        csound->Free = release;
        csoundSetHostData(csound, previousHostData);
    }

    int32_t replace(INSDS *instance, const char *text)
    {
        capturing = true;
        const int32_t result = set_instance_strings(
            csound, instance, 1, text, std::strlen(text) + 1);
        capturing = false;
        return result;
    }

    bool freed(size_t index) const { return records.at(index).freed; }
    size_t count() const { return records.size(); }
    size_t live() const
    {
        return std::count_if(records.begin(), records.end(),
                             [](const Record &record) { return !record.freed; });
    }

private:
    struct Record {
        void *pointer;
        bool freed;
    };

    static void *recordAllocation(CSOUND *engine, size_t bytes)
    {
        auto *state = static_cast<StringAllocations *>(csoundGetHostData(engine));
        void *pointer = state->allocate(engine, bytes);
        if (state->capturing && pointer != nullptr)
            state->records.push_back({pointer, false});
        return pointer;
    }

    static void recordFree(CSOUND *engine, void *pointer)
    {
        auto *state = static_cast<StringAllocations *>(csoundGetHostData(engine));
        for (auto &record : state->records)
            if (record.pointer == pointer)
                record.freed = true;
        state->release(engine, pointer);
    }

    CSOUND *csound;
    void *previousHostData;
    void *(*allocate)(CSOUND *, size_t);
    void (*release)(CSOUND *, void *);
    bool capturing = false;
    std::vector<Record> records;
};

class PfieldStringTests : public ::testing::Test {
protected:
    CSOUND *csound = nullptr;

    void SetUp() override
    {
        csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        ASSERT_EQ(csoundSetOption(csound, "-n"), CSOUND_SUCCESS);
    }

    void TearDown() override { csoundDestroy(csound); }

    const char *lookup(INSDS *instance, cs_float code)
    {
        OPCODE_EXECUTION execution;
        opcode_execution_enter(csound, &execution, OPCODE_PERF, instance, nullptr);
        const char *result = csoundGetArgString(csound, code);
        opcode_execution_leave(&execution);
        return result;
    }
};

TEST_F(PfieldStringTests, CppStringCodesPassTheCReader)
{
    for (int32_t index = 0; index < 2; ++index) {
        const cs_float code = csound_encode_sstrcod(index);
        EXPECT_EQ(pfield_string_index(code), index)
            << "C++ bits 0x" << std::hex << code_bits(code)
            << ", C bits 0x" << pfield_string_code_bits_c(index);

        uint64_t c_bits = pfield_string_code_bits_c(index);
        cs_float c_code;
        std::memcpy(&c_code, &c_bits, sizeof(c_code));
        EXPECT_EQ(pfield_string_index(c_code), index);

        unsigned char bytes[sizeof(code)];
        std::memcpy(bytes, &code, sizeof(code));
        bytes[byte_order() ? 0 : sizeof(code) - 1] ^= 0x80;
        cs_float opposite_sign;
        std::memcpy(&opposite_sign, bytes, sizeof(opposite_sign));
        EXPECT_EQ(pfield_string_index(opposite_sign), index);
    }
}

TEST_F(PfieldStringTests, OtherNaNPayloadDoesNotNameAString)
{
    const cs_float code = csound_encode_sstrcod(2);
    cs_float unrelated;
#ifdef USE_DOUBLE
    uint64_t bits;
#else
    uint32_t bits;
#endif
    std::memcpy(&bits, &code, sizeof(bits));
#ifdef USE_DOUBLE
    bits ^= UINT64_C(1) << 48;
#else
    bits ^= UINT32_C(1) << 16;
#endif
    std::memcpy(&unrelated, &bits, sizeof(unrelated));
    ASSERT_TRUE(IsStringCode(unrelated));
    EXPECT_EQ(pfield_string_index(unrelated), -1);

    ASSERT_EQ(csoundCompileOrc(csound, "instr 1\nendin\n", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    INSDS *instance = create_instance(csound, 1);
    ASSERT_NE(instance, nullptr);
    const cs_float valid = csound_encode_sstrcod(0);
    cs_float fields[] = {0, 1, 0, 1, unrelated, valid};
    char text[] = "text";
    EVTBLK event{};
    event.opcod = 'i';
    event.p = fields;
    event.pcnt = 5;
    event.strarg = text;
    event.scnt = 1;
    EXPECT_EQ(get_string_arg_from_evt(csound, unrelated, &event), nullptr);
    EXPECT_STREQ(get_string_arg_from_evt(csound, valid, &event), "text");
    EXPECT_EQ(init_instance(csound, instance, &event), CSOUND_SUCCESS);
    free_instance(csound, instance);
    instance_process_pending_turnoffs(csound);
}

TEST_F(PfieldStringTests, InstanceKeepsItsOwnStringsUntilTheNextEvent)
{
    const char *orc = "instr 1\niFirst = p4\niSecond = p5\nendin\n";
    ASSERT_EQ(csoundCompileOrc(csound, orc, 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    INSDS *instance = create_instance(csound, 1);
    ASSERT_NE(instance, nullptr);

    const cs_float first = csound_encode_sstrcod(0);
    const cs_float second = csound_encode_sstrcod(1);
    cs_float fields[] = {0, 1, 0, 1, first, second};
    char strings[] = "first\0second";
    EVTBLK event{};
    event.opcod = 'i';
    event.p = fields;
    event.pcnt = 5;
    event.strarg = strings;
    event.scnt = 2;
    ASSERT_EQ(init_instance(csound, instance, &event), CSOUND_SUCCESS);

    strings[0] = strings[sizeof("first")] = 'X';
    EXPECT_STREQ(lookup(instance, first), "first");
    EXPECT_STREQ(lookup(instance, second), "second");
    EXPECT_TRUE(lookup(instance, csound_encode_sstrcod(2)) == nullptr);

    char empty[] = "";
    event.strarg = empty;
    event.scnt = 1;
    fields[5] = 34;
    ASSERT_EQ(init_instance(csound, instance, &event), CSOUND_SUCCESS);
    EXPECT_STREQ(lookup(instance, first), "");
    EXPECT_EQ(lookup(instance, second), nullptr);

    fields[4] = 12;
    event.strarg = nullptr;
    event.scnt = 0;
    ASSERT_EQ(init_instance(csound, instance, &event), CSOUND_SUCCESS);
    EXPECT_EQ(lookup(instance, first), nullptr);
    EXPECT_EQ(lookup(instance, second), nullptr);
    free_instance(csound, instance);
    instance_process_pending_turnoffs(csound);
}

TEST_F(PfieldStringTests, EventLookupChecksTheCodeAndStringCount)
{
    const cs_float first = csound_encode_sstrcod(0);
    const cs_float second = csound_encode_sstrcod(1);
    char strings[] = "first\0second\0past the end";
    EVTBLK event{};
    event.strarg = strings;
    event.scnt = 2;
    auto lookupEvent = [&](cs_float code) {
        return get_string_arg_from_evt(csound, code, &event);
    };
    EXPECT_STREQ(lookupEvent(first), "first");
    EXPECT_STREQ(lookupEvent(second), "second");
    EXPECT_EQ(lookupEvent(csound_encode_sstrcod(2)), nullptr);
    EXPECT_EQ(lookupEvent(FL(1.0)), nullptr);
    EXPECT_EQ(lookupEvent(std::numeric_limits<cs_float>::infinity()), nullptr);

    // Older event producers supply a single string without a count.
    event.scnt = 0;
    EXPECT_STREQ(lookupEvent(first), "first");
    EXPECT_EQ(lookupEvent(second), nullptr);
    event.scnt = -1;
    EXPECT_EQ(lookupEvent(first), nullptr);
    event.scnt = UINT16_MAX + 2;
    EXPECT_EQ(lookupEvent(first), nullptr);
    EXPECT_EQ(evtblk_strarg_size(&event), 0u);
}

TEST_F(PfieldStringTests, InvalidStringIndexFailsBeforeNoteInit)
{
    ASSERT_EQ(csoundCompileOrc(csound, R"(
instr 1
  SText strget p4
  chnset 1, "initialized"
endin
)", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    cs_float fields[] = {0, 1, 0, 1, csound_encode_sstrcod(1)};
    char text[] = "only one";
    EVTBLK event{};
    event.opcod = 'i';
    event.p = fields;
    event.pcnt = 4;
    event.strarg = text;
    event.scnt = 1;
    EXPECT_NE(insert_event(csound, 1, &event), CSOUND_SUCCESS);
    EXPECT_EQ(csound->engineState.instrtxtp[1]->active, 0);
    EXPECT_EQ(csoundGetControlChannel(csound, "initialized", nullptr), FL(0.0));
}

TEST_F(PfieldStringTests, ReplacedStringStaysReadableThroughRenderAndDeinit)
{
    ASSERT_EQ(csoundCompileOrc(csound, "instr 1\niValue = p4\nendin\n", 0),
              CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    INSDS *instance = create_instance(csound, 1);
    ASSERT_NE(instance, nullptr);

    const cs_float code = csound_encode_sstrcod(0);
    cs_float fields[] = {0, 1, 0, 1, code};
    char first[] = "first";
    EVTBLK event{};
    event.opcod = 'i';
    event.p = fields;
    event.pcnt = 4;
    event.strarg = first;
    event.scnt = 1;
    ASSERT_EQ(init_instance(csound, instance, &event), CSOUND_SUCCESS);
    const char *held = lookup(instance, code);
    ASSERT_NE(held, nullptr);

    /* A render opcode may still hold this pointer when a tied event arrives. */
    ATOMIC_SET(csound->performance_epoch, 1L);
    char replacement[] = "a longer string that needs a new allocation";
    event.strarg = replacement;
    const int32_t result = init_instance(csound, instance, &event);
    EXPECT_STREQ(held, "first");
    ATOMIC_SET(csound->performance_epoch, 2L);
    EXPECT_EQ(result, CSOUND_SUCCESS);
    EXPECT_STREQ(lookup(instance, code), replacement);
    const char *heldReplacement = lookup(instance, code);
    ASSERT_NE(heldReplacement, nullptr);

    /* Post-render deinit runs at the even epoch. */
    char third[] = "another tied string";
    event.strarg = third;
    EXPECT_EQ(init_instance(csound, instance, &event), CSOUND_SUCCESS);
    EXPECT_STREQ(held, "first");
    EXPECT_STREQ(heldReplacement, replacement);
    ATOMIC_SET(csound->performance_epoch, 3L);
    EXPECT_STREQ(lookup(instance, code), third);
    ATOMIC_SET(csound->performance_epoch, 4L);

    free_instance(csound, instance);
    instance_process_pending_turnoffs(csound);
}

TEST_F(PfieldStringTests, ReplacedStringStaysReadableUntilOuterInitEnds)
{
    ASSERT_EQ(csoundCompileOrc(csound, "instr 1\niValue = p4\nendin\n", 0),
              CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    INSDS *instance = create_instance(csound, 1);
    ASSERT_NE(instance, nullptr);

    const cs_float code = csound_encode_sstrcod(0);
    cs_float fields[] = {0, 1, 0, 1, code};
    char first[] = "first";
    EVTBLK event{};
    event.opcod = 'i';
    event.p = fields;
    event.pcnt = 4;
    event.strarg = first;
    event.scnt = 1;
    ASSERT_EQ(init_instance(csound, instance, &event), CSOUND_SUCCESS);

    ASSERT_EQ(instance_init_begin(csound, instance), CSOUND_SUCCESS);
    const char *held = lookup(instance, code);
    ASSERT_NE(held, nullptr);
    char replacement[] = "a longer nested string";
    event.strarg = replacement;
    const int32_t result = init_instance(csound, instance, &event);
    EXPECT_STREQ(held, "first");
    EXPECT_EQ(result, CSOUND_SUCCESS);
    EXPECT_EQ(instance_init_finish(csound, instance), INSTANCE_INIT_COMPLETE);

    free_instance(csound, instance);
    instance_process_pending_turnoffs(csound);
}

TEST_F(PfieldStringTests, AReplacementBatchStaysAliveUntilTheNextRender)
{
    ASSERT_EQ(csoundCompileOrc(csound, "instr 1\nendin\n", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    INSDS *instance = create_instance(csound, 1);
    ASSERT_NE(instance, nullptr);
    StringAllocations allocations(csound);
    const cs_float code = csound_encode_sstrcod(0);
    std::vector<const char *> held;

    ATOMIC_SET(csound->performance_epoch, 1L);
    for (size_t i = 0; i < 512; ++i) {
        const std::string text = "snapshot " + std::to_string(i);
        ASSERT_EQ(instance_init_begin(csound, instance), CSOUND_SUCCESS);
        ASSERT_EQ(allocations.replace(instance, text.c_str()), CSOUND_SUCCESS);
        EXPECT_EQ(instance_init_finish(csound, instance), INSTANCE_INIT_COMPLETE);
        held.push_back(lookup(instance, code));
    }
    ASSERT_EQ(512u, allocations.count());
    EXPECT_EQ(512u, allocations.live());
    for (size_t i = 0; i < held.size(); ++i) {
        const std::string text = "snapshot " + std::to_string(i);
        EXPECT_STREQ(held[i], text.c_str());
    }

    /* Deinit after this render can still use every displaced string. */
    ATOMIC_SET(csound->performance_epoch, 2L);
    ASSERT_EQ(allocations.replace(instance, "after render"), CSOUND_SUCCESS);
    EXPECT_EQ(513u, allocations.live());
    EXPECT_STREQ(held.front(), "snapshot 0");
    EXPECT_STREQ(held.back(), "snapshot 511");

    ATOMIC_SET(csound->performance_epoch, 3L);
    ASSERT_EQ(allocations.replace(instance, "next render"), CSOUND_SUCCESS);
    for (size_t i = 0; i < held.size(); ++i)
        EXPECT_TRUE(allocations.freed(i)) << i;
    EXPECT_FALSE(allocations.freed(512));
    EXPECT_FALSE(allocations.freed(513));
    EXPECT_EQ(2u, allocations.live());
    EXPECT_STREQ(lookup(instance, code), "next render");

    free_instance(csound, instance);
    ATOMIC_SET(csound->performance_epoch, 4L);
    instance_process_pending_turnoffs(csound);
    EXPECT_EQ(0u, allocations.live());
}

TEST_F(PfieldStringTests, OuterInitKeepsStringsAcrossRenderEpochs)
{
    ASSERT_EQ(csoundCompileOrc(csound, "instr 1\nendin\n", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    INSDS *instance = create_instance(csound, 1);
    ASSERT_NE(instance, nullptr);
    StringAllocations allocations(csound);
    const cs_float code = csound_encode_sstrcod(0);

    ATOMIC_SET(csound->performance_epoch, 1L);
    ASSERT_EQ(allocations.replace(instance, "outer"), CSOUND_SUCCESS);
    const char *held = lookup(instance, code);
    ASSERT_EQ(instance_init_begin(csound, instance), CSOUND_SUCCESS);
    ASSERT_EQ(allocations.replace(instance, "nested"), CSOUND_SUCCESS);
    ASSERT_EQ(instance_init_begin(csound, instance), CSOUND_SUCCESS);

    ATOMIC_SET(csound->performance_epoch, 3L);
    ASSERT_EQ(allocations.replace(instance, "inner"), CSOUND_SUCCESS);
    EXPECT_EQ(instance_init_finish(csound, instance), INSTANCE_INIT_DEFERRED);
    EXPECT_EQ(3u, allocations.live());
    EXPECT_STREQ(held, "outer");

    ATOMIC_SET(csound->performance_epoch, 5L);
    ASSERT_EQ(allocations.replace(instance, "after nested"), CSOUND_SUCCESS);
    EXPECT_EQ(4u, allocations.live());
    EXPECT_STREQ(held, "outer");
    EXPECT_EQ(instance_init_finish(csound, instance), INSTANCE_INIT_COMPLETE);
    EXPECT_TRUE(allocations.freed(0));
    EXPECT_TRUE(allocations.freed(1));
    EXPECT_FALSE(allocations.freed(2));
    EXPECT_FALSE(allocations.freed(3));
    EXPECT_EQ(2u, allocations.live());
    EXPECT_STREQ(lookup(instance, code), "after nested");

    free_instance(csound, instance);
    ATOMIC_SET(csound->performance_epoch, 6L);
    instance_process_pending_turnoffs(csound);
    EXPECT_EQ(0u, allocations.live());
}

TEST_F(PfieldStringTests, BusyReclamationRetriesWithinTheSameEpoch)
{
    ASSERT_EQ(csoundCompileOrc(csound, "instr 1\nendin\n", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    INSDS *instance = create_instance(csound, 1);
    ASSERT_NE(instance, nullptr);
    StringAllocations allocations(csound);
    const cs_float code = csound_encode_sstrcod(0);

    ATOMIC_SET(csound->performance_epoch, 1L);
    ASSERT_EQ(allocations.replace(instance, "first"), CSOUND_SUCCESS);
    const char *held = lookup(instance, code);
    ASSERT_EQ(allocations.replace(instance, "before busy"), CSOUND_SUCCESS);
    ATOMIC_SET(csound->performance_epoch, 3L);
    ATOMIC_SET(csound->opcode_reclaim_busy, 1);
    ASSERT_EQ(allocations.replace(instance, "busy"), CSOUND_SUCCESS);
    EXPECT_FALSE(allocations.freed(0));
    EXPECT_STREQ(held, "first");

    ATOMIC_SET(csound->opcode_reclaim_busy, 0);
    ASSERT_EQ(allocations.replace(instance, "retry"), CSOUND_SUCCESS);
    EXPECT_TRUE(allocations.freed(0));
    EXPECT_FALSE(allocations.freed(1));
    EXPECT_FALSE(allocations.freed(2));
    EXPECT_FALSE(allocations.freed(3));
    EXPECT_EQ(3u, allocations.live());
    EXPECT_STREQ(lookup(instance, code), "retry");

    free_instance(csound, instance);
    ATOMIC_SET(csound->performance_epoch, 4L);
    instance_process_pending_turnoffs(csound);
    EXPECT_EQ(0u, allocations.live());
}

TEST_F(PfieldStringTests, SubinstrumentReadsItsOwnSecondString)
{
    const char *orc = R"(
nchnls = 1
instr 1
  aChild subinstr 2, "first", "second"
endin
instr 2
  SValue = p5
  chnset SValue, "child"
  aZero = 0
  out aZero
endin
)";
    ASSERT_EQ(csoundCompileOrc(csound, orc, 0), CSOUND_SUCCESS);
    csoundEventString(csound, "i 1 0 1\ne", 0);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    ASSERT_EQ(csoundPerformKsmps(csound), CSOUND_SUCCESS);
    int size = csoundGetChannelDatasize(csound, "child");
    ASSERT_GT(size, 0);
    std::vector<char> child(size);
    csoundGetStringChannel(csound, "child", child.data());
    EXPECT_STREQ(child.data(), "second");
}

} // namespace
