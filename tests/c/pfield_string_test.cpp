#define __BUILDING_LIBCSOUND
#include "csoundCore.h"
#include "gtest/gtest.h"
#include <limits>
#include <vector>

namespace {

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
