#define __BUILDING_LIBCSOUND
#include "csoundCore.h"
#include "rendered_note.h"
#include "gtest/gtest.h"
#include <array>
#include <cctype>
#include <climits>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C" void allocate_message_queue(CSOUND *csound);
extern "C" size_t csound_tracked_block_count(CSOUND *csound);
extern "C" void message_dequeue(CSOUND *csound);
extern "C" void input_message_async(CSOUND *, const char *);
extern "C" void read_score_async(CSOUND *, const char *);
extern "C" void score_event_async(CSOUND *, char, const cs_float *, long);
extern "C" int32_t csoundKillInstance(CSOUND *, cs_float, char *, int32_t,
                                      int32_t, int32_t);
extern "C" void free_inactive_instances(CSOUND *csound);
extern "C" int32_t csound_cleanup(CSOUND *csound);

TEST(ApiMessageQueueStorageTests, SetupUsesTwoTrackedBlocksAfterReset)
{
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
        csoundCreate(nullptr, nullptr), csoundDestroy);
    ASSERT_NE(engine, nullptr);
    CSOUND *csound = engine.get();
    ASSERT_NE(csound->msg_queue, nullptr);
    input_message_async(csound, "i 1 0 1");
    ASSERT_EQ(csoundGetAsyncStatus(csound), CSOUND_SUCCESS);

    csoundReset(csound);
    ASSERT_EQ(csound->msg_queue, nullptr);
    const size_t before = csound_tracked_block_count(csound);
    allocate_message_queue(csound);
    EXPECT_EQ(csound_tracked_block_count(csound), before + 2);
    allocate_message_queue(csound);
    EXPECT_EQ(csound_tracked_block_count(csound), before + 2);
    EXPECT_NE(csound->msg_queue, nullptr);
    EXPECT_EQ(csound->msg_queue_write, 0);
    EXPECT_EQ(csound->msg_queue_read, 0);
}

#if defined(CSOUND_TEST_PTHREADS)
namespace {
using namespace std::chrono_literals;
constexpr int queueCapacity = 1024;

int32_t noteCount(const int32_t &counter)
{
#ifdef MSVC
    return InterlockedCompareExchange((volatile LONG *)&counter, 0, 0);
#else
    return PERF_ATOMIC_GET(counter);
#endif
}

bool initPending(CSOUND *csound)
{
    return csound->realtime_locks_initialized && alloc_queue_has_pending(csound);
}

int linkedNotes(CSOUND *csound, int number)
{
    int count = 0;
    instance_list_lock(csound);
    for (INSDS *ip = csound->actanchor.nxtact; ip; ip = ip->nxtact)
        count += ip->insno == number;
    instance_list_unlock(csound);
    return count;
}

class ApiMessageQueueTests : public ::testing::Test {
protected:
    void SetUp() override
    {
        csound = csoundCreate(this, nullptr);
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        ASSERT_EQ(csoundSetOption(csound, "-n"), CSOUND_SUCCESS);
        ASSERT_EQ(csoundCompileOrc(csound,
            "sr=48000\nksmps=32\nnchnls=1\ngiTable ftgen 1, 0, -1, -2, 1\n", 0),
            CSOUND_SUCCESS);
        ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
        originalFree = csound->Free;
        originalCalloc = csound->Calloc;
    }

    void TearDown() override
    {
        csound->Free = originalFree;
        csound->Calloc = originalCalloc;
        csoundDestroy(csound);
    }

    static void stalledFree(CSOUND *csound, void *ptr)
    {
        auto *self = static_cast<ApiMessageQueueTests *>(csoundGetHostData(csound));
        if (stallThisProducer) {
            std::unique_lock<std::mutex> lock(self->mutex);
            self->entered = true;
            self->changed.notify_all();
            self->changed.wait(lock, [&] { return self->released; });
            stallThisProducer = false;
        }
        self->originalFree(csound, ptr);
    }

    static void *stalledCalloc(CSOUND *csound, size_t size)
    {
        auto *self = static_cast<ApiMessageQueueTests *>(csoundGetHostData(csound));
        if (stallAllocation) {
            std::unique_lock<std::mutex> lock(self->mutex);
            ++self->allocationWaiters;
            self->changed.notify_all();
            self->changed.wait(lock, [&] { return self->released; });
            stallAllocation = false;
        }
        return self->originalCalloc(csound, size);
    }

    CSOUND *csound = nullptr;
    void (*originalFree)(CSOUND *, void *) = nullptr;
    void *(*originalCalloc)(CSOUND *, size_t) = nullptr;
    static thread_local bool stallThisProducer;
    static thread_local bool stallAllocation;
    int allocationWaiters = 0;
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false;
    bool released = false;
};
thread_local bool ApiMessageQueueTests::stallThisProducer = false;
thread_local bool ApiMessageQueueTests::stallAllocation = false;

TEST_F(ApiMessageQueueTests, FullQueueReturnsAndAsyncCompileReportsFailure)
{
    std::array<cs_float, queueCapacity> copies{};
    for (auto &copy : copies)
        csoundTableCopyOut(csound, 1, &copy, 1);

    std::atomic<bool> finished{false};
    int result = CSOUND_SUCCESS;
    cs_float overflow = 0;
    std::thread producer([&] {
        csoundTableCopyOut(csound, 1, &overflow, 1);
        result = csoundCompileOrc(csound, "instr 10\nendin\n", 1);
        finished.store(true);
        changed.notify_all();
    });
    bool returned;
    {
        std::unique_lock<std::mutex> lock(mutex);
        returned = changed.wait_for(lock, 1s, [&] { return finished.load(); });
    }
    // Let the old busy-wait implementation exit, so a regression fails safely.
    if (!returned)
        message_dequeue(csound);
    producer.join();
    EXPECT_TRUE(returned);
    EXPECT_EQ(result, CSOUND_ERROR);
    message_dequeue(csound);
    EXPECT_EQ(overflow, 0);
    for (const auto copy : copies)
        EXPECT_EQ(copy, 1);
}

/* An async compile leaves its merge to the performance. What the merge does
   there must not grow with the code of the new instruments: the compiling
   thread has prepared their arguments and variable offsets. */
class AsyncMergeTests : public ::testing::Test {
protected:
    void SetUp() override
    {
        csound = csoundCreate(this, nullptr);
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        ASSERT_EQ(csoundSetOption(csound, "-n -m0 -d"), CSOUND_SUCCESS);
        ASSERT_EQ(csoundCompileOrc(csound,
            "sr=48000\nksmps=32\nnchnls=1\n0dbfs=1\n"
            "gkShared init 5\ngSname = \"first\"\n", 0), CSOUND_SUCCESS);
        ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
        originalCalloc = csound->Calloc;
    }
    void TearDown() override
    {
        csound->Calloc = originalCalloc;
        csoundDestroy(csound);
    }
    static void *countedCalloc(CSOUND *csound, size_t size)
    {
        auto *self = static_cast<AsyncMergeTests *>(csoundGetHostData(csound));
        ++self->allocations;
        return self->originalCalloc(csound, size);
    }
    // The merge's own allocations for one instrument of this many statements.
    int mergeAllocations(int number, int statements)
    {
        std::string orc = "instr " + std::to_string(number) + "\n kA init 1\n";
        for (int i = 0; i < statements; ++i)
            orc += " kB = kA\n kA = kB\n";
        EXPECT_EQ(csoundCompileOrc(csound, (orc + "endin\n").c_str(), 1),
                  CSOUND_SUCCESS);
        EXPECT_NE(csound->engineState.instrtxtp, nullptr);
        allocations = 0;
        csound->Calloc = countedCalloc;
        message_dequeue(csound);
        csound->Calloc = originalCalloc;
        return allocations;
    }
    cs_float channel(const char *name)
    {
        int32_t error = CSOUND_SUCCESS;
        cs_float value = csoundGetControlChannel(csound, name, &error);
        EXPECT_EQ(error, CSOUND_SUCCESS) << name;
        return value;
    }
    void perform(const char *event)
    {
        csoundEventString(csound, event, 1);
        for (int i = 0; i < 4; ++i)
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
    }

    CSOUND *csound = nullptr;
    void *(*originalCalloc)(CSOUND *, size_t) = nullptr;
    int allocations = 0;
};

TEST_F(AsyncMergeTests, MergeWorkDoesNotGrowWithTheInstrument)
{
    mergeAllocations(10, 1);  // settles one-time tables
    const int small = mergeAllocations(11, 2);
    const int large = mergeAllocations(12, 200);
    EXPECT_EQ(small, large);
}

// A caller that already played was built when the call did nothing at k-rate.
TEST_F(AsyncMergeTests, ReusedCallersPerformARedefinedUdo)
{
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        opcode reusedLeaf, 0, 0
          chnset 1, "leafInit"
        endop
        opcode reusedMiddle, 0, 0
          reusedLeaf
        endop
        instr 1
          reusedLeaf
        endin
        instr 2
          reusedMiddle
        endin
    )", 0), CSOUND_SUCCESS);
    perform("i1 0 0.001");
    perform("i2 0 0.001");
    ASSERT_EQ(channel("leafInit"), 1);
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        opcode reusedLeaf, 0, 0
          kCount chnget "leafCount"
          chnset kCount + 1, "leafCount"
        endop
    )", 1), CSOUND_SUCCESS);
    for (const char *note : {"i1 0 0.001", "i2 0 0.001"}) {
        csoundSetControlChannel(csound, "leafCount", 0);
        perform(note);
        EXPECT_GT(channel("leafCount"), 0) << note;
    }
    // compiled after the redefinition, but calling a body from before it
    ASSERT_EQ(csoundCompileOrc(csound,
        "instr 3\n reusedMiddle\nendin\n", 1), CSOUND_SUCCESS);
    csoundSetControlChannel(csound, "leafCount", 0);
    perform("i3 0 0.001");
    EXPECT_GT(channel("leafCount"), 0);
}

// Compiled for a UDO that needed its argument at init only.
TEST_F(AsyncMergeTests, CallersPassARedefinedUdoTheCurrentString)
{
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        gSnames[] init 1
        gSnames[0] = "a"
        opcode namedLeaf(Sname:S):void
          prints Sname
        endop
        opcode namedMiddle():void
          namedLeaf gSnames[0]
        endop
        instr 1
          namedLeaf gSnames[0]
        endin
        instr 2
          namedMiddle
        endin
        instr 3
          kLength init 1
          kLength += 1
          gSnames[0] = sprintfk("%d", 10 ^ kLength)
        endin
    )", 0), CSOUND_SUCCESS);
    perform("i1 0 0.001");
    perform("i2 0 0.001");
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        opcode namedLeaf(Sname:S):void
          chnset strlenk(Sname), "length"
        endop
    )", 1), CSOUND_SUCCESS);
    // This caller is compiled while the replacement is still queued.
    ASSERT_EQ(csoundCompileOrc(csound,
        "instr 4\n namedLeaf gSnames[0]\nendin\n", 1), CSOUND_SUCCESS);
    // A note that adds a digit to the string in each cycle, beside each caller.
    for (const char *note : {"i1 0 0.005", "i2 0 0.005", "i4 0 0.005"}) {
        csoundEventString(csound, "i3 0 0.005", 1);
        perform(note);
        const cs_float length = channel("length");
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
        EXPECT_EQ(channel("length"), length + 1) << note;
        for (int i = 0; i < 10; ++i)
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
    }
}

// A nested read needs both the UDO taking its value and the enclosing
// statement to run at performance time. They may change in separate merges.
TEST_F(AsyncMergeTests, GettersFollowTheirOwnConsumersAcrossMerges)
{
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        struct Book title:S
        struct Shelf book:Book
        shelves@global:Shelf[] init 1
        gSwords[] init 2
        opcode CopyName(Sname:S):S
          xout Sname
        endop
        opcode ShowName(Sname:S):void
          iLen = strlen(Sname)
        endop
        opcode OtherName(Sname:S):void
          iLen = strlen(Sname)
        endop
        instr 5, 6
          ShowName CopyName(shelves[0].book.title)
          OtherName CopyName(gSwords[0])
          OtherName gSwords[1]
          iLen = strlen(CopyName(gSwords[0]))
          kChoose init 0
          ShowName (kChoose == 1 ? CopyName(gSwords[0]) : CopyName(gSwords[1]))
          ShowName (p4 == 1 ? CopyName(gSwords[0]) : CopyName(gSwords[1]))
        endin
    )", 0), CSOUND_SUCCESS);
    const auto initReads = [&] {
        int count = 0;
        for (auto *op = csound->engineState.instrtxtp[5]->nxtop; op; op = op->nxtop) {
            const char *name = op->t.oentry->opname;
            if (!strcmp(name, "##member_get_init") || !strcmp(name, "##array_get_init"))
                ++count;
        }
        return count;
    };
    ASSERT_EQ(initReads(), 9);
    const auto merge = [&](const char *source) {
        ASSERT_EQ(csoundCompileOrc(csound, source, 1), CSOUND_SUCCESS);
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
    };
    merge("opcode OtherName(Sname:S):void\n kLen = strlenk(Sname)\nendop\n");
    EXPECT_EQ(initReads(), 8);
    merge("opcode CopyName(Sname:S):S\n kLen = strlenk(Sname)\n xout Sname\nendop\n");
    EXPECT_EQ(initReads(), 7); // both branches still feed an init-only statement
    merge("opcode ShowName(Sname:S):void\n kLen = strlenk(Sname)\nendop\n");
    EXPECT_EQ(initReads(), 1); // strlen still runs only at init
}

// Between a reader's parse and its merge, the UDO that it calls performs and
// then does not any more. The entry it was parsed with keeps that performance
// pass, but its reads must stay at init, where the body in service takes them.
TEST_F(AsyncMergeTests, GettersStayAtInitForAnInitOnlyBody)
{
    const std::string initOnly =
        "opcode Take(Sname:S):void\n chnset strlen(Sname), \"length\"\nendop\n";
    ASSERT_EQ(csoundCompileOrc(csound,
        ("gSwords[] fillarray \"one\", \"three\"\n" + initOnly).c_str(), 0),
        CSOUND_SUCCESS);
    ASSERT_EQ(csoundCompileOrc(csound,
        "opcode Wrap(Sname:S):void\n Take Sname\nendop\n"
        "instr 4\n Take gSwords[1]\nendin\n"
        "instr 5\n Wrap gSwords[1]\nendin\n", 1), CSOUND_SUCCESS);
    ASSERT_EQ(csoundCompileOrc(csound,
        "opcode Take(Sname:S):void\n kLen = strlenk(Sname)\nendop\n", 0),
        CSOUND_SUCCESS);
    ASSERT_EQ(csoundCompileOrc(csound, initOnly.c_str(), 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    // another UDO that gets a performance pass has all the callers looked at
    for (const char *body : {" i1 = 1\n", " k1 = 1\n printk 1, k1\n"})
        ASSERT_EQ(csoundCompileOrc(csound,
            (std::string("opcode Other():void\n") + body + "endop\n").c_str(), 0),
            CSOUND_SUCCESS);
    for (int number : {4, 5}) {
        SCOPED_TRACE(number);
        ASSERT_TRUE(instr_is_defined(csound, number));
        int reads = 0;
        for (auto *op = csound->engineState.instrtxtp[number]->nxtop; op;
             op = op->nxtop)
            reads += !strcmp(op->t.oentry->opname, "##array_get_init");
        EXPECT_EQ(reads, 1);
        csoundSetControlChannel(csound, "length", 0);
        perform(number == 4 ? "i4 0 0.001" : "i5 0 0.001");
        EXPECT_EQ(channel("length"), 5);
    }
}

// The notes of the old definition count as the new one's until they end.
TEST_F(AsyncMergeTests, RedefinitionKeepsTheCountsOfItsNotes)
{
    for (const std::string name : {"4", "counted"}) {
        const std::string id = name == "4" ? name : "\"" + name + "\"";
        const std::string orc = "instr " + name + "\n xtratim 0.01\nendin\n";
        ASSERT_EQ(csoundCompileOrc(csound, orc.c_str(), 0), CSOUND_SUCCESS);
        std::string lookup = name;
        const int number = name == "4"
            ? 4 : csound->StringArg2Insno(csound, lookup.data(), 1);
        const auto counts = [&] {
            const INSTRTXT *tp = csound->engineState.instrtxtp[number];
            return std::make_pair(static_cast<int>(tp->active),
                                  static_cast<int>(tp->pending_release));
        };
        ASSERT_GT(number, 0);
        csoundEventString(csound, ("i" + id + " 0 0.002\ni" + id +
                                   " 0 0.02").c_str(), 0);
        for (int i = 0; i < 6; ++i)
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
        ASSERT_EQ(counts(), std::make_pair(2, 1)) << name;
        ASSERT_EQ(csoundCompileOrc(csound, orc.c_str(), 1), CSOUND_SUCCESS);
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
        EXPECT_EQ(counts(), std::make_pair(2, 1)) << name;
        for (int i = 0; i < 100; ++i)
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
        EXPECT_EQ(counts(), std::make_pair(0, 0)) << name;
    }
}

// The parse of the UDO puts a reference to it into the live globals, and that
// is smaller than the memory the global needs.
TEST_F(AsyncMergeTests, GlobalTakesTheNameOfAUdoParsedMeanwhile)
{
    const struct { const char *type, *init, *before, *after; } kinds[] = {
        {"a", "init 0", " ", " = a(3)\n kValue downsamp "},
        {"k[]", "init 40", " ", "[39] = 3\n kValue = 0 + "},
        {"S", "init \"\"", " ", " = \"abc\"\n kValue strlenk "},
    };
    int number = 20;
    for (const auto &kind : kinds) {
        const std::string insno = std::to_string(++number);
        const std::string name = "shadowed" + insno;
        const std::string element = kind.type[0] == 'k' ? "[39]" : "";
        TREE *tree = csoundParseOrc(csound, (name + "@global:" + kind.type +
            " " + kind.init + "\ninstr " + insno + "\n" + kind.before + name +
            kind.after + name + element +
            "\n chnset kValue, \"shadowed\"\nendin\n").c_str());
        ASSERT_NE(tree, nullptr);
        ASSERT_EQ(csoundCompileOrc(csound, ("opcode " + name +
            ", i, i\n iIn xin\n xout iIn\nendop\n").c_str(), 0),
            CSOUND_SUCCESS);
        ASSERT_EQ(csoundCompileTree(csound, tree, 0), CSOUND_SUCCESS);
        csoundDeleteTree(csound, tree);
        const CS_VARIABLE *live = csoundFindVariableWithName(
            csound, csound->engineState.varPool, name.c_str());
        ASSERT_NE(live, nullptr);
        ASSERT_STRNE(live->varType->varTypeName, "OpcodeDef") << kind.type;
        csoundSetControlChannel(csound, "shadowed", 0);
        perform(("i" + insno + " 0 0.01").c_str());
        EXPECT_EQ(channel("shadowed"), 3) << kind.type;
    }
}

TEST_F(AsyncMergeTests, OverloadLeavesCallersOfAUdoWithoutArgumentsAlone)
{
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        opcode overloaded, 0, 0
          chnset k(1), "plain"
        endop
        instr 1
          overloaded
        endin
    )", 0), CSOUND_SUCCESS);
    perform("i1 0 0.001");
    ASSERT_EQ(channel("plain"), 1);
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        opcode overloaded, 0, iiiiiiii
          i1, i2, i3, i4, i5, i6, i7, i8 xin
          chnset k(i8), "full"
        endop
    )", 1), CSOUND_SUCCESS);
    // two at once, so that one of them needs a new instance
    csoundSetControlChannel(csound, "plain", 0);
    csoundEventString(csound, "i1 0 0.001", 1);
    perform("i1 0 0.001");
    EXPECT_EQ(channel("plain"), 1);
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        instr 2
          overloaded
          overloaded 1, 2, 3, 4, 5, 6, 7, 8
        endin
    )", 1), CSOUND_SUCCESS);
    csoundSetControlChannel(csound, "plain", 0);
    perform("i2 0 0.001");
    EXPECT_EQ(channel("plain"), 1);
    EXPECT_EQ(channel("full"), 8);
}

// The rule that a sequential compile applies.
TEST_F(AsyncMergeTests, QueuedArrayKeepsTheDeclaredDimensions)
{
    for (int async : {0, 1}) {
        const std::string name = "bus" + std::to_string(async);
        const auto compile = [&](const char *type, const char *result) {
            csoundCompileOrc(csound, (name + "@global:" + type +
                "\nchnset 1, \"" + result + name + "\"\n").c_str(), async);
        };
        compile("i[] init 4", "first");
        compile("i[][] init 2, 2", "other");
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
        compile("i[] init 5", "same");
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
        EXPECT_EQ(channel(("first" + name).c_str()), 1);
        EXPECT_EQ(csoundGetControlChannel(csound, ("other" + name).c_str(),
                                          nullptr), 0);
        EXPECT_EQ(channel(("same" + name).c_str()), 1);
    }
    // with no declared type the number of dimensions may change
    csoundCompileOrc(csound, "giGrid[] init 4\n", 1);
    csoundCompileOrc(csound,
        "giGrid[][] init 2, 3\nchnset lenarray(giGrid, 2), \"grid\"\n", 1);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(channel("grid"), 3);
}

TEST_F(AsyncMergeTests, AnnotationOfAnImplicitArrayAlsoRequiresItsRank)
{
    ASSERT_EQ(csoundCompileOrc(csound,
        "giBus@global:i[][] init 2, 3\n", 1), CSOUND_SUCCESS);
    ASSERT_EQ(csoundCompileOrc(csound,
        "giBus[] init 2\ngiBus@global:i[] init 2\n"
        "chnset 1, \"changed\"\n", 1), CSOUND_SUCCESS);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(csoundGetControlChannel(csound, "changed", nullptr), 0);
    ASSERT_EQ(csoundCompileOrc(csound,
        "chnset lenarray(giBus, 2), \"columns\"\n", 0), CSOUND_SUCCESS);
    EXPECT_EQ(channel("columns"), 3);
}

TEST_F(AsyncMergeTests, StructOfARefusedCompileCanBeDefinedAgain)
{
    for (int async : {0, 1}) {
        const std::string name = "Refused" + std::to_string(async);
        const std::string global = "gRefused" + std::to_string(async);
        // both parsed before either is merged, so the merge finds the conflict
        TREE *first = csoundParseOrc(csound, (global + "@global:a init 0\n").c_str());
        TREE *second = csoundParseOrc(csound, ("struct " + name + " one:i\n" +
            global + "@global:i init 1\ninstr 5\n value:" + name +
            " init 1\nendin\n").c_str());
        ASSERT_NE(first, nullptr);
        ASSERT_NE(second, nullptr);
        EXPECT_EQ(csoundCompileTree(csound, first, async), CSOUND_SUCCESS);
        EXPECT_EQ(csoundCompileTree(csound, second, async),
                  async ? CSOUND_SUCCESS : CSOUND_ERROR);
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
        csoundDeleteTree(csound, first);
        csoundDeleteTree(csound, second);
        ASSERT_EQ(csoundCompileOrc(csound, ("struct " + name +
            " one:i, two:i\ninstr 6\n value:" + name +
            " init 3, 4\n chnset value.two, \"two\"\nendin\n").c_str(), 0),
            CSOUND_SUCCESS);
        csoundSetControlChannel(csound, "two", 0);
        perform("i6 0 0.001");
        EXPECT_EQ(channel("two"), 4);
    }
}

// The callbacks run at a moment when another thread could look.
TEST(PublicationTests, NotesAndStructsAreCompleteWhenFound)
{
    struct State {
        int warnings = 0, incomplete = 0, errors = 0, halfDefined = 0;
    } state;
    CSOUND *csound = csoundCreate(&state, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundSetMessageStringCallback(csound,
        [](CSOUND *csound, int32_t, const char *text) {
            auto *state = static_cast<State *>(csoundGetHostData(csound));
            if (strstr(text, "p-fields") != nullptr) {
                ++state->warnings;
                for (INSDS *ip = csound->actanchor.nxtact; ip; ip = ip->nxtact)
                    if (ip->insno == 1 && ip->p1.value != 1)
                        ++state->incomplete;
            }
            if (strstr(text, "unknown type") != nullptr) {
                ++state->errors;
                if (csoundGetTypeWithVarTypeName(csound->typePool, ":Half;"))
                    ++state->halfDefined;
            }
        });
    csoundSetOption(csound, "-n -m135 -d");
    ASSERT_EQ(csoundCompileOrc(csound, "instr 1\n iUnused = p5\nendin\n", 0),
              CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    csoundEventString(csound, "i1 0 1", 0);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_NE(csoundCompileOrc(csound,
        "struct Half next:Half[], bad:NoSuchType\n", 0), CSOUND_SUCCESS);
    EXPECT_GT(state.warnings, 0);
    EXPECT_EQ(state.incomplete, 0);
    EXPECT_GT(state.errors, 0);
    EXPECT_EQ(state.halfDefined, 0);
    EXPECT_EQ(csoundCompileOrc(csound, "struct Half one:i\n", 0),
              CSOUND_SUCCESS);
    csoundDestroy(csound);
}

// turnoff2 unlinks notes on the audio thread, beside those that the init
// thread links. None of the others may leave the chain with them.
TEST(PublicationTests, TurnoffsLoseNoNotesThatStartBesideThem)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d --realtime");
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        ksmps = 16
        instr 1
        endin
        instr 2
          chnset chnget:i("started") + 1, "started"
        endin
        instr 3
          turnoff2 1, 0, 0
        endin
    )", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    const auto started = [&] {
        return static_cast<int>(csoundGetControlChannel(csound, "started", nullptr));
    };
    csoundEventString(csound, "i3 0 -1", 0);
    constexpr int notes = 3000;
    for (int i = 0; i < notes; ++i) {
        // each goes before the last, so next to one that is turned off
        const std::string fraction = std::to_string(9000 - i);
        for (const char *note : {"i1.", "i2."})
            csoundEventString(csound, (note + fraction + "1 0 -1").c_str(), 0);
        // keep the queue of events short, and the two threads busy at once
        do {
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
        } while (started() < i - 20 &&
                 std::chrono::steady_clock::now() < deadline);
    }
    while ((started() < notes || initPending(csound)) &&
           std::chrono::steady_clock::now() < deadline)
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
    ASSERT_EQ(started(), notes);
    EXPECT_EQ(linkedNotes(csound, 2), notes);
    csoundDestroy(csound);
}

TEST(PublicationTests, NotesTurnedOffAsTheyStartLeaveTheEndList)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d --realtime");
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        ksmps = 16
        instr 1
          chnset chnget:i("started") + 1, "started"
          xtratim p4
        endin
        instr 2
          turnoff2 1, 0, 1
        endin
    )", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    const auto started = [&] {
        return static_cast<int>(csoundGetControlChannel(csound, "started", nullptr));
    };
    csoundEventString(csound, "i2 0 -1", 0);
    constexpr int notes = 3000;
    for (int i = 0; i < notes; ++i) {
        // long enough that only the turnoff ends it; every other one releases
        csoundEventString(csound, i % 2 ? "i1 0 1000 0" : "i1 0 1000 0.001", 0);
        do {
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
        } while (started() < i - 20 &&
                 std::chrono::steady_clock::now() < deadline);
    }
    while ((started() < notes || initPending(csound) || linkedNotes(csound, 1)) &&
           std::chrono::steady_clock::now() < deadline)
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
    ASSERT_FALSE(initPending(csound));
    EXPECT_EQ(started(), notes);
    EXPECT_EQ(linkedNotes(csound, 1), 0);
    // a note left there would be linked again when its instance is reused
    EXPECT_EQ(csound->frstoff, nullptr);
    csoundDestroy(csound);
}

TEST(PublicationTests, HeldNotesStartAgainAsTheyAreTurnedOff)
{
    for (const std::string release : {"0", "0.001"}) {
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        csoundSetOption(csound, "-n -m0 -d --realtime");
        ASSERT_EQ(csoundCompileOrc(csound, (R"(
            ksmps = 16
            instr 1
              xtratim )" + release + R"(
              chnset chnget:i("started") + 1, "started"
              ; an event may not go on with a note that is over
              if active:i(1) < 1 then
                chnset chnget:i("lost") + 1, "lost"
              endif
            endin
            instr 2
              turnoff2 1, 0, 1
            endin
        )").c_str(), 0), CSOUND_SUCCESS);
        ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
        const auto deadline = std::chrono::steady_clock::now() + 20s;
        const auto waiting = [&] {
            return std::chrono::steady_clock::now() < deadline;
        };
        const auto channel = [&](const char *name) {
            return static_cast<int>(csoundGetControlChannel(csound, name, nullptr));
        };
        csoundEventString(csound, "i2 0 -1", 0);
        constexpr int notes = 3000;
        for (int i = 0; i < notes; ++i) {
            csoundEventString(csound, "i1 0 -1", 0);
            do {
                ASSERT_EQ(csoundPerformKsmps(csound), 0);
            } while (channel("started") < i - 20 && waiting());
        }
        const INSTRTXT *tp = csound->engineState.instrtxtp[1];
        while ((channel("started") < notes || initPending(csound) ||
                noteCount(tp->active) > 0) && waiting())
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
        EXPECT_EQ(channel("started"), notes) << release;
        EXPECT_EQ(channel("lost"), 0) << release;
        EXPECT_EQ(tp->active, 0) << release;
        EXPECT_EQ(tp->pending_release, 0) << release;
        csoundDestroy(csound);
    }
}

// An event that finds a held note waits while a thread renders it. This lets the
// note be paused before it goes on.
struct HeldNotePause {
    bool enabled = false;
    INSDS *note = nullptr;
    bool paused = false;
    int midiBytes = 0;

    static int32_t openMidi(CSOUND *, void **data, const char *)
    {
        *data = nullptr;
        return 0;
    }
    static int32_t readMidi(CSOUND *csound, void *, unsigned char *buffer, int32_t)
    {
        auto *self = static_cast<HeldNotePause *>(csoundGetHostData(csound));
        const unsigned char keys[] = {0x90, 60, 100, 0x90, 64, 100};
        const int count = self->midiBytes;
        std::memcpy(buffer, keys, count);
        self->midiBytes = 0;
        return count;
    }
    static void pause(CSOUND *csound, const char *, void *value, const void *)
    {
        auto *self = static_cast<HeldNotePause *>(csoundGetHostData(csound));
        *static_cast<cs_float *>(value) = 0;
        if (!self->enabled || rendered_note_get(csound, 0) != self->note)
            return;
        self->enabled = false;
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        while (ATOMIC_GET(self->note->init_done) &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(100us);
        self->paused = !ATOMIC_GET(self->note->init_done);
        *static_cast<cs_float *>(value) = 1;
    }
};

TEST(PublicationTests, PausedNoteSoundsInItsRelease)
{
    HeldNotePause pause;
    CSOUND *csound = csoundCreate(&pause, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d --realtime -M0");
    csoundSetHostMIDIIO(csound);
    csoundSetExternalMidiInOpenCallback(csound, HeldNotePause::openMidi);
    csoundSetExternalMidiReadCallback(csound, HeldNotePause::readMidi);
    csoundSetInputChannelCallback(csound, HeldNotePause::pause);
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        ksmps = 48
        kr = 1000
        instr 1
          xtratim 0.03
          chnset chnget:k("released") + release(), "released"
          kPaused invalue "pause"
          if kPaused == 1 then
            turnoff2 1, 1, 1
          endif
        endin
    )", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    pause.midiBytes = 6;
    const INSTRTXT *tp = csound->engineState.instrtxtp[1];
    const auto ready = [&] {
        int found = 0;
        instance_list_lock(csound);
        for (INSDS *ip = tp->instance; ip != nullptr; ip = ip->nxtinstance)
            if (ATOMIC_GET(ip->init_done) && found++ == 0)
                pause.note = ip;
        instance_list_unlock(csound);
        return found == 2;
    };
    for (int i = 0; i < 2000 && !ready(); ++i) {
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_TRUE(ready());
    // the event is for the older one, and once that is released for the other
    pause.enabled = true;
    csoundEventString(csound, "i1 0 0.01", 0);
    for (int i = 0; i < 80; ++i) {
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
        std::this_thread::sleep_for(500us);
    }
    EXPECT_TRUE(pause.paused);
    EXPECT_GT(csoundGetControlChannel(csound, "released", nullptr), 35);
    csoundDestroy(csound);
}

TEST(PublicationTests, FailedTieEndsThePerformanceOfItsNote)
{
    HeldNotePause pause;
    CSOUND *csound = csoundCreate(&pause, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d --realtime");
    csoundSetInputChannelCallback(csound, HeldNotePause::pause);
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        ksmps = 48
        kr = 1000
        instr 1
          if p4 == 2 then
            event_i "i", "nosuch", 0, 1
            chnset 1, "failed"
          endif
          chnset chnget:k("blocks") + 1, "blocks"
          kPaused invalue "pause"
        endin
    )", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    csoundEventString(csound, "i1 0 -1 1", 0);
    const auto blocks = [&] {
        return static_cast<int>(csoundGetControlChannel(csound, "blocks", nullptr));
    };
    for (int i = 0; i < 2000 && blocks() < 3; ++i) {
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_GE(blocks(), 3);
    pause.note = csound->engineState.instrtxtp[1]->instance;
    pause.enabled = true;
    csoundEventString(csound, "i1 0 -1 2", 0);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_TRUE(pause.paused);
    const auto perform = [&] {
        for (int i = 0; i < 30; ++i) {
            EXPECT_EQ(csoundPerformKsmps(csound), 0);
            std::this_thread::sleep_for(500us);
        }
        return blocks();
    };
    const int before = perform();
    EXPECT_EQ(perform(), before);
    csoundDestroy(csound);
}

// The ties come faster than the init worker could wait for a block each.
TEST(PublicationTests, ScoreEndsBesideFrequentTies)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d --realtime");
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        ksmps = 48
        kr = 1000
        instr 1
          chnset chnget:i("ties") + 1, "ties"
          a1 oscili 0.1, 300
        endin
        instr 2
          if timeinstk() % 10 == 0 then
            event "i", 1, 0, -1
          endif
        endin
    )", 0), CSOUND_SUCCESS);
    csoundEventString(csound, "i1 0 -1\ni2 0 -1\ne 1", 0);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    bool ended = false;
    while (!ended && std::chrono::steady_clock::now() < deadline) {
        ended = csoundPerformKsmps(csound) != 0;
        // let the notes start before the score is over
        if (csoundGetControlChannel(csound, "ties", nullptr) < 2)
            std::this_thread::sleep_for(200us);
    }
    EXPECT_TRUE(ended);
    csoundDestroy(csound);
}

// The performance and the init worker turn the same notes off.
TEST(PublicationTests, NotesTurnedOffByTwoThreadsEndOnce)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d --realtime");
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        ksmps = 16
        instr 1
        endin
        instr 2
          turnoff2_i 1, 0, 0
        endin
        instr 3
          turnoff2 1, 0, 0
        endin
    )", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    const INSTRTXT *tp = csound->engineState.instrtxtp[1];
    const auto performUntil = [&](const auto &done) {
        const auto deadline = std::chrono::steady_clock::now() + 20s;
        while (!done() && std::chrono::steady_clock::now() < deadline) {
            EXPECT_EQ(csoundPerformKsmps(csound), 0);
            std::this_thread::yield();
        }
        return done();
    };
    for (int round = 0; round < 150; ++round) {
        for (int i = 0; i < 10; ++i)
            csoundEventString(csound,
                ("i1." + std::to_string(100 + i) + " 0 -1").c_str(), 0);
        ASSERT_TRUE(performUntil([&] { return noteCount(tp->active) == 10; })) << round;
        csoundEventString(csound, "i3 0 0.001", 0);
        csoundEventString(csound, "i2 0 0.001", 0);
        ASSERT_TRUE(performUntil([&] {
            return !alloc_queue_has_pending(csound) &&
                   csound->actanchor.nxtact == nullptr;
        })) << round;
        ASSERT_EQ(tp->active, 0) << round;
    }
    csoundDestroy(csound);
}

TEST(PublicationTests, HeldNoteSoundsInAReleaseThatComesInItsTie)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d --realtime");
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        ksmps = 48
        kr = 1000
        instr 1
          xtratim 0.02
          if p4 == 2 then
            chnset 1, "inside"
            while chnget:i("go") < 1 do
            od
          endif
          chnset chnget:k("blocks") + 1, "blocks"
          chnset chnget:k("released") + release(), "released"
        endin
        instr 2
          turnoff2 1, 0, 1
        endin
    )", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    const auto performUntil = [&](const char *name, int value) {
        for (int i = 0; i < 2000 &&
             csoundGetControlChannel(csound, name, nullptr) < value; ++i) {
            EXPECT_EQ(csoundPerformKsmps(csound), 0);
            std::this_thread::sleep_for(500us);
        }
        EXPECT_GE(csoundGetControlChannel(csound, name, nullptr), value);
    };
    csoundEventString(csound, "i1 0 -1 1", 0);
    performUntil("blocks", 3);
    csoundEventString(csound, "i1 0 -1 2", 0);
    performUntil("inside", 1);
    // the init worker is busy with the tie: the turnoff comes from here
    INSDS *note = csound->engineState.instrtxtp[1]->instance;
    ASSERT_NE(note, nullptr);
    xturnoff(csound, note);
    csoundSetControlChannel(csound, "go", 1);
    performUntil("released", 15);
    for (int i = 0; i < 2000 && csound->actanchor.nxtact != nullptr; ++i)
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(csound->engineState.instrtxtp[1]->active, 0);
    csoundDestroy(csound);
}

#ifdef PARCS
// Forty notes that reinit in each block, turned off by another one on another
// thread, all have their release, and leave the counts as they were.
TEST(PublicationTests, NotesInReinitAreReleasedByAnotherThread)
{
    for (const char *mode : {"-j4", "--realtime -j4"}) {
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        csoundSetOption(csound, "-n -m0 -d");
        csoundSetOption(csound, mode);
        ASSERT_EQ(csoundCompileOrc(csound, R"(
            ksmps = 48
            kr = 1000
            giReleased ftgen 1, 0, -40, -2, 0
            opcode Work, i, i
              ix xin
              ii = 0
              while ii < 30 do
                ii += 1
              od
              xout ix + ii
            endop
            instr 1
              xtratim 0.012
              kReleased init 0
              kReleased += release()
              tablew kReleased, p4, 1
              reinit again
            again:
              ix Work 1
              rireturn
            endin
            instr 2
              turnoff2 1, 0, 1
            endin
        )", 0), CSOUND_SUCCESS);
        ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
        const INSTRTXT *tp = csound->engineState.instrtxtp[1];
        const auto perform = [&](int blocks) {
            for (int i = 0; i < blocks; ++i) {
                ASSERT_EQ(csoundPerformKsmps(csound), 0);
                std::this_thread::sleep_for(200us);
            }
        };
        int cut = 0;
        for (int round = 0; round < 10; ++round) {
            for (int i = 0; i < 40; ++i) {
                const std::string note = "i1." + std::to_string(100 + i) +
                                         " 0 -1 " + std::to_string(i);
                csoundEventString(csound, note.c_str(), 0);
            }
            for (int i = 0; i < 2000 && noteCount(tp->active) < 40; ++i)
                perform(1);
            ASSERT_EQ(noteCount(tp->active), 40);
            perform(3);
            csoundEventString(csound, "i2 0 0.002", 0);
            // Race turnoff against reinit as above. During release, give
            // the worker time to finish before consuming another block.
            for (int i = 0; i < 2000 && noteCount(tp->active) > 0; ++i) {
                perform(1);
                if (noteCount(tp->pending_release) > 0) {
                    const auto deadline = std::chrono::steady_clock::now() + 2s;
                    while (initPending(csound) &&
                           std::chrono::steady_clock::now() < deadline)
                        std::this_thread::sleep_for(100us);
                    ASSERT_FALSE(initPending(csound));
                }
            }
            ASSERT_EQ(noteCount(tp->active), 0);
            cs_float *released = nullptr;
            ASSERT_EQ(csoundGetTable(csound, &released, 1), 40);
            // a block can go by while a reinit is queued
            for (int i = 0; i < 40; ++i)
                cut += released[i] < 2;
        }
        EXPECT_EQ(cut, 0) << mode;
        EXPECT_EQ(tp->pending_release, 0) << mode;
        csoundDestroy(csound);
    }
}
#endif

// A muted MIDI channel has the instrument number -1.
TEST(PublicationTests, InstrumentsOutsideTheTableHaveNoName)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d");
    ASSERT_EQ(csoundCompileOrc(csound, "instr named\nendin\n", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    char name[16];
    instr_copy_name(csound, 1, name, sizeof(name));
    EXPECT_STREQ(name, "named");
    for (const int number : {-1, 1 << 24}) {
        name[0] = 'x';
        instr_copy_name(csound, number, name, sizeof(name));
        EXPECT_STREQ(name, "");
        instr_set_muted(csound, number, 1);
    }
    csoundDestroy(csound);
}

#ifdef PARCS
// One thread turns a note off while another one renders it and reports an error.
TEST(PublicationTests, NoteThatEndedBeforeItsErrorEndsOnce)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d -j2");
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        ksmps = 48
        instr 1
          k1 oscil 1, 1
        endin
    )", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    csoundEventString(csound, "i1 0 -1", 0);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    const INSTRTXT *tp = csound->engineState.instrtxtp[1];
    ASSERT_EQ(tp->active, 1);
    INSDS *note = tp->instance;
    xturnoff_now(csound, note);
    ASSERT_EQ(tp->active, 0);
    csoundPerfError(csound, note->nxtp, "late");
    csoundPerformKsmps(csound);
    EXPECT_EQ(tp->active, 0);
    csoundDestroy(csound);
}

static int32_t pauseAndFail(CSOUND *csound, void *data)
{
    OPDS *h = static_cast<OPDS *>(data);
    ATOMIC_SET8(h->insdshead->actflg, 0);
    return csound->PerfError(csound, h, "%s", "fails while paused");
}

TEST(PublicationTests, PausedNoteEndsWithItsError)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d -j2");
    ASSERT_EQ(csoundAppendOpcode(csound, "test_pause_and_fail", sizeof(OPDS), 0,
                                 "", "", nullptr, pauseAndFail, nullptr), 0);
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        ksmps = 64
        instr 1
          kIndex init 0
          kIndex += 1
          if kIndex == 3 then
            test_pause_and_fail
          endif
        endin
    )", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    csoundEventString(csound, "i1 0 -1", 0);
    for (int i = 0; i < 50; ++i)
        csoundPerformKsmps(csound);
    EXPECT_EQ(csound->engineState.instrtxtp[1]->active, 0);
    int errors = 0;
    for (; csoundGetMessageCnt(csound) > 0; csoundPopFirstMessage(csound))
        errors += strstr(csoundGetFirstMessage(csound), "PERF ERROR") != nullptr;
    EXPECT_EQ(errors, 1);
    csoundDestroy(csound);
}
#endif

// The slot stands for a thread that renders the note. It may not lose what it
// uses, but the note counts no more and nothing else can pick it.
TEST(PublicationTests, NoteThatAnotherThreadRendersEndsBetweenBlocks)
{
    for (const char *mode : {"--realtime",
#ifdef PARCS
                             "-j2",
#endif
                             }) {
        SCOPED_TRACE(mode);
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        csoundSetOption(csound, (std::string("-n -m0 -d ") + mode).c_str());
        ASSERT_EQ(csoundCompileOrc(csound, R"(
            ksmps = 48
            maxalloc 1, 2, 1
            instr 1
              kEnv linsegr 1, 1, 1, 100, 0
            endin
        )", 0), CSOUND_SUCCESS);
        ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
        const INSTRTXT *tp = csound->engineState.instrtxtp[1];
        const auto start = [&](const char *event) {
            const int before = noteCount(tp->instcnt);
            csoundEventString(csound, event, 0);
            for (int i = 0; i < 2000; ++i) {
                if (noteCount(tp->instcnt) != before &&
                    !initPending(csound))
                    break;
                ASSERT_EQ(csoundPerformKsmps(csound), 0);
                csoundSleep(1);
            }
            for (int i = 0; i < 20; ++i)
                ASSERT_EQ(csoundPerformKsmps(csound), 0);
        };
        start("i1.1 0 -1");
        start("i1.2 0 -1");
        ASSERT_EQ(tp->active, 2);
        INSDS *note = csound->actanchor.nxtact;
        ASSERT_NE(note, nullptr);
        INSDS *other = note->nxtact;
        ASSERT_NE(other, nullptr);
        ASSERT_NE(csound->renderedNotes, nullptr);
        xturnoff(csound, note);
        ASSERT_EQ(tp->pending_release, 1);
        const int duration = note->xtratim;
        ASSERT_GT(duration, 0);
        const long epoch = csound->performance_epoch;
        csound->performance_epoch = epoch | 1L;
        rendered_note_set(csound, 0, note);
        xturnoff_now(csound, note);
        EXPECT_EQ(note->actflg, 1);
        EXPECT_EQ(note->init_done, 0);
        EXPECT_EQ(note->xtratim, duration);
        EXPECT_EQ(note->relesing, 1);
        EXPECT_EQ(csound->actanchor.nxtact, note);
        EXPECT_EQ(tp->active, 1);
        EXPECT_EQ(tp->pending_release, 0);
        EXPECT_FALSE(turnoff_selects(csound, note, 1, 1, 0, 0));
        EXPECT_TRUE(turnoff_selects(csound, other, 1, 1, 0, 0));
        xturnoff_now(csound, note);
        EXPECT_EQ(tp->active, 1);
        rendered_note_set(csound, 0, nullptr);
        csound->performance_epoch = epoch;
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
        EXPECT_EQ(note->actflg, 0);
        EXPECT_EQ(note->xtratim, 0);
        EXPECT_EQ(note->relesing, 0);
        EXPECT_EQ(csound->actanchor.nxtact, other);
        EXPECT_EQ(tp->active, 1);
        EXPECT_EQ(tp->pending_release, 0);
        start("i1.3 0 -1");                    // takes its instance
        EXPECT_EQ(tp->active, 2);
        EXPECT_EQ(other->actflg, 1);
        start("i1.4 0 -1");                    // and this ends the oldest
        EXPECT_EQ(tp->active, 2);
        csoundDestroy(csound);
    }
}

TEST(PublicationTests, NotesEndBesideTheThreadThatRendersThem)
{
    for (const char *mode : {"--realtime --sample-accurate",
#ifdef PARCS
                             "-j4", "--realtime -j4",
#endif
                             }) {
        SCOPED_TRACE(mode);
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        csoundSetOption(csound, (std::string("-n -m0 -d ") + mode).c_str());
        const std::string calls = " kEnv linsegr 1, 1, 1, 0.1, 0\n"
            " a1 Tone 1\n a2 Tone 1\n a3 Tone 1\n"
            " a4 Tone 1\nendin\n";
        ASSERT_EQ(csoundCompileOrc(csound, ("ksmps = 16\nmaxalloc 2, 6, 1\n"
            "opcode Tone, a, k\n kIn xin\n aOut oscili kIn, 200\n"
            " xout aOut\nendop\n"
            "instr 1\n" + calls + "instr 2\n" + calls +
            "instr 3\n turnoff2_i 1, 0, 0\nendin\n"
            "instr 4\n turnoff2 1, 0, 0\nendin\n").c_str(), 0),
            CSOUND_SUCCESS);
        ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
        for (int round = 0; round < 3000; ++round) {
            if (ATOMIC_GET(csound->alloc_queue_items) < 100) {
                for (int i = 1; i <= 12; ++i) {
                    const std::string p1 = "." + std::to_string(i) + " 0 -1";
                    csoundEventString(csound, ("i1" + p1).c_str(), 0);
                    if (i <= 7)
                        csoundEventString(csound, ("i2" + p1).c_str(), 0);
                }
                csoundEventString(csound, "i3 0 0.001", 0);
                csoundEventString(csound, "i4 0 0.001", 0);
            }
            for (int i = 0; i < 12; ++i)
                ASSERT_EQ(csoundPerformKsmps(csound), 0);
            ASSERT_LE(noteCount(csound->engineState.instrtxtp[2]->active), 6);
        }
        for (int i = 0; i < 2000; ++i) {
            if (i >= 50 && !initPending(csound) && linkedNotes(csound, 1) == 0)
                break;
            if (i % 10 == 0) csoundEventString(csound, "i3 0 0.001", 0);
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
            csoundSleep(1);
        }
        ASSERT_FALSE(initPending(csound));
        EXPECT_EQ(csound->engineState.instrtxtp[1]->active, 0);
        EXPECT_EQ(linkedNotes(csound, 1), 0);
        EXPECT_EQ(csound->engineState.instrtxtp[2]->active, linkedNotes(csound, 2));
        EXPECT_EQ(csound->perferrcnt, 0);
        csoundDestroy(csound);
    }
}

// Both parses find the reference to the opcode, and one of them removes it.
TEST(PublicationTests, TwoParsesTakeTheNameOfAnOpcode)
{
    std::string opcodes = "ksmps = 48\n", globals;
    for (int i = 0; i < 400; ++i) {
        const std::string name = "taken" + std::to_string(i);
        opcodes += "opcode " + name + ", 0, i\n iIn xin\nendop\n";
        globals += name + "@global:i = 1\n";
    }
    for (int round = 0; round < 8; ++round) {
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        csoundSetOption(csound, "-n -m0 -d");
        ASSERT_EQ(csoundCompileOrc(csound, opcodes.c_str(), 0), CSOUND_SUCCESS);
        ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
        std::atomic<int> ready{0};
        TREE *trees[2] = {nullptr, nullptr};
        std::vector<std::thread> parsers;
        for (TREE *&tree : trees)
            parsers.emplace_back([&] {
                ++ready;
                while (ready < 2) {}
                tree = csoundParseOrc(csound, globals.c_str());
            });
        for (std::thread &parser : parsers) parser.join();
        for (TREE *tree : trees) {
            EXPECT_NE(tree, nullptr);
            if (tree != nullptr) csoundDeleteTree(csound, tree);
        }
        csoundDestroy(csound);
    }
}

// Each parse is done before the other compile merges its global.
TEST(PublicationTests, OpcodeReferenceDoesNotTakeTheMemoryOfAnotherGlobal)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d");
    ASSERT_EQ(csoundCompileOrc(csound, "ksmps = 48\n", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    TREE *value = csoundParseOrc(csound, "both@global:i = 5\n"
        "instr 1\n chnset both, \"both\"\nendin\n");
    TREE *reference = csoundParseOrc(csound,
        "both@global:OpcodeDef = opcoderef(\"abs\")\n");
    ASSERT_NE(value, nullptr);
    ASSERT_NE(reference, nullptr);
    EXPECT_EQ(csoundCompileTree(csound, value, 0), CSOUND_SUCCESS);
    EXPECT_NE(csoundCompileTree(csound, reference, 0), CSOUND_SUCCESS);
    csoundDeleteTree(csound, value);
    csoundDeleteTree(csound, reference);
    csoundEventString(csound, "i1 0 0.01", 0);
    for (int i = 0; i < 4; ++i)
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(csoundGetControlChannel(csound, "both", nullptr), 5);
    csoundDestroy(csound);
}

// Its caller reads an array for init only, until a redefinition is merged that
// performs. One that was only parsed, or did not compile, changes nothing.
TEST(PublicationTests, AbandonedUdoLeavesTheRateOfTheOneInService)
{
    const std::string performing = "opcode Show, 0, S\n SText xin\n"
        " kCount init 0\n kCount += strlenk(SText)\n"
        " chnset kCount, \"count\"\nendop\n";
    const char *reader = "instr 2\n STexts[] init 2\n STexts[1] = \"text\"\n"
        " kIndex = 1\n Show STexts[kIndex]\nendin\n";
    for (int kind = 0; kind < 3; ++kind) {
        SCOPED_TRACE(kind);
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        csoundSetOption(csound, "-n -m0 -d");
        ASSERT_EQ(csoundCompileOrc(csound, "ksmps = 48\nopcode Show, 0, S\n"
            " SText xin\n chnset strlen(SText), \"length\"\nendop\n", 0),
            CSOUND_SUCCESS);
        ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
        if (kind == 1) {
            TREE *tree = csoundParseOrc(csound, performing.c_str());
            ASSERT_NE(tree, nullptr);
            csoundDeleteTree(csound, tree);
        }
        else if (kind == 2) {
            ASSERT_NE(csoundCompileOrc(csound, (performing +
                "instr 3\n a1 nosuch 1\nendin\n").c_str(), 0), CSOUND_SUCCESS);
        }
        EXPECT_NE(csoundCompileOrc(csound, reader, 0), CSOUND_SUCCESS);
        ASSERT_EQ(csoundCompileOrc(csound, "instr 1\n STexts[] init 2\n"
            " STexts[1] = \"text\"\n Show STexts[1]\nendin\n", 0),
            CSOUND_SUCCESS);
        csoundEventString(csound, "i1 0 0.01", 0);
        for (int i = 0; i < 20; ++i)
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
        EXPECT_EQ(csoundGetControlChannel(csound, "length", nullptr), 4);
        ASSERT_EQ(csoundCompileOrc(csound, performing.c_str(), 0),
                  CSOUND_SUCCESS);
        csoundEventString(csound, "i1 0 0.01", 0);
        for (int i = 0; i < 20; ++i)
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
        EXPECT_GT(csoundGetControlChannel(csound, "count", nullptr), 4);
        EXPECT_EQ(csoundCompileOrc(csound, reader, 0), CSOUND_SUCCESS);
        csoundDestroy(csound);
    }
}

TEST_F(AsyncMergeTests, QueuedReaderRequiresTheMergedUdoToPerform)
{
    const char *performing =
        "opcode Show, 0, S\n SText xin\n kLen = strlenk(SText)\nendop\n";
    const char *reader =
        "instr 2\n STexts[] init 2\n kIndex = 1\n Show STexts[kIndex]\nendin\n"
        "chnset 1, \"published\"\n";
    ASSERT_EQ(csoundCompileOrc(csound, performing, 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundCompileOrc(csound,
        "opcode Show, 0, S\n SText xin\n iLen = strlen(SText)\nendop\n", 1),
        CSOUND_SUCCESS);
    // Both calls are accepted before the init-only body enters service.
    ASSERT_EQ(csoundCompileOrc(csound, reader, 1), CSOUND_SUCCESS);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(csoundGetControlChannel(csound, "published", nullptr), 0);
    EXPECT_FALSE(instr_is_defined(csound, 2));
    ASSERT_EQ(csoundCompileOrc(csound, performing, 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundCompileOrc(csound, reader, 1), CSOUND_SUCCESS);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(channel("published"), 1);
}

// The queued UDO calls the entry of the body that performed, which keeps its
// performance pass for held notes. A new note runs the init-only body.
TEST_F(AsyncMergeTests, QueuedReaderRequiresTheUdoItsWrapperCallsToPerform)
{
    const char *performing =
        "opcode Show, 0, S\n SText xin\n kLen = strlenk(SText)\nendop\n";
    const char *initOnly =
        "opcode Show, 0, S\n SText xin\n iLen = strlen(SText)\nendop\n";
    const char *reader =
        "opcode Wrap, 0, S\n SText xin\n Show SText\nendop\n"
        "instr 2\n STexts[] init 2\n kIndex = 1\n Wrap STexts[kIndex]\nendin\n"
        "chnset 1, \"published\"\n";
    ASSERT_EQ(csoundCompileOrc(csound, performing, 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundCompileOrc(csound, reader, 1), CSOUND_SUCCESS);
    // in service before the queued one, which was parsed first
    ASSERT_EQ(csoundCompileOrc(csound, initOnly, 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(csoundGetControlChannel(csound, "published", nullptr), 0);
    EXPECT_FALSE(instr_is_defined(csound, 2));
    ASSERT_EQ(csoundCompileOrc(csound, performing, 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundCompileOrc(csound, reader, 1), CSOUND_SUCCESS);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(channel("published"), 1);
}

// Another parse defines the same UDO, init-only, after this one defined its own
// that performs, and before this one's calls are resolved.
TEST_F(AsyncMergeTests, CallsTakeTheUdoOfTheirOwnParse)
{
    static const char *const initOnly =
        "opcode Show, 0, S\n SText xin\n iLen = strlen(SText)\nendop\n";
    static TREE *other;
    other = nullptr;
    ASSERT_EQ(csoundCompileOrc(csound, "gSTexts[] init 2\n", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundCompileOrc(csound, initOnly, 0), CSOUND_SUCCESS);
    csoundSetMessageLevel(csound, 135); // the warning below is said
    csoundSetMessageCallback(csound, [](CSOUND *csound, int32_t,
                                        const char *format, va_list args) {
        char text[1024];
        vsnprintf(text, sizeof text, format, args);
        if (other == nullptr && strstr(text, "ignoring annotation") != nullptr)
            other = csoundParseOrc(csound, initOnly);
    });
    EXPECT_EQ(csoundCompileOrc(csound,
        "opcode Show, 0, S\n SText xin\n kLen = strlenk(SText)\n"
        " chnset kLen, \"length\"\nendop\n"
        "instr 3\n prints:i(\"x\")\nendin\n"
        "instr 2\n gSTexts[1] = \"four\"\n kIndex = 1\n Show gSTexts[kIndex]\n"
        "endin\n", 0), CSOUND_SUCCESS);
    csoundSetMessageCallback(csound, nullptr);
    ASSERT_NE(other, nullptr) << "the other parse did not come in between";
    perform("i2 0 0.01");
    EXPECT_EQ(channel("length"), 4);
    csoundDeleteTree(csound, other);
}

// A definition with several numbers or names is replaced under all of them,
// and freed: at once, or when its last note has ended.
TEST_F(AsyncMergeTests, ReplacedDefinitionsWithSeveralNumbersAreFreed)
{
    for (const char *header : {"1", "1, 2", "1, 2, 3", "foo", "foo, bar",
                               "foo, bar, baz"}) {
        SCOPED_TRACE(header);
        std::string orc = std::string("instr ") + header + "\n";
        for (int i = 0; i < 20; ++i)
            orc += " k" + std::to_string(i + 1) + " = gkShared + 1\n";
        orc += "endin\n";
        for (int i = 0; i < 4; ++i)
            ASSERT_EQ(csoundCompileOrc(csound, orc.c_str(), 0), CSOUND_SUCCESS);
        const size_t before = csound_tracked_block_count(csound);
        for (int i = 0; i < 10; ++i)
            ASSERT_EQ(csoundCompileOrc(csound, orc.c_str(), 0), CSOUND_SUCCESS);
        // a compile keeps its instr 0 and a few blocks, not the 20 statements
        EXPECT_LT(csound_tracked_block_count(csound) - before, 10 * 40);
    }
}

TEST_F(AsyncMergeTests, AHeldNoteKeepsItsReplacedDefinitionWithTwoNumbers)
{
    const char *orc = "instr 1, 2\n"
        " chnset chnget:k(\"blocks\") + 1, \"blocks\"\nendin\n";
    ASSERT_EQ(csoundCompileOrc(csound, orc, 0), CSOUND_SUCCESS);
    const INSTRTXT *old = csound->engineState.instrtxtp[1];
    auto retired = [&] {
        int count = 0;
        for (int i = 0; i < csound->dead_instr_no; ++i)
            count += csound->dead_instr_pool[i] == old;
        return count;
    };
    perform("i2 0 0.02");
    const cs_float blocks = channel("blocks");
    ASSERT_GT(blocks, 0);
    ASSERT_EQ(csoundCompileOrc(csound, orc, 0), CSOUND_SUCCESS);
    EXPECT_NE(csound->engineState.instrtxtp[1], old);
    EXPECT_EQ(csound->engineState.instrtxtp[1], csound->engineState.instrtxtp[2]);
    EXPECT_EQ(retired(), 1);
    EXPECT_EQ(csound->engineState.instrtxtp[2]->active, 1);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_GT(channel("blocks"), blocks);
    for (int i = 0; i < 40; ++i)
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(csound->engineState.instrtxtp[2]->active, 0);
    // the next definition to be retired sweeps the pool
    perform("i1 0 -1");
    ASSERT_EQ(csoundCompileOrc(csound, orc, 0), CSOUND_SUCCESS);
    EXPECT_EQ(retired(), 0);
}

// What still names the replaced definition has to follow before it is freed.
TEST(PublicationTests, OtherNamesFollowAReplacedDefinition)
{
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
        csoundCreate(nullptr, nullptr), csoundDestroy);
    CSOUND *csound = engine.get();
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d");
    auto played = [&](const char *event, const char *name) {
        csoundEventString(csound, event, 0);
        for (int i = 0; i < 4; ++i)
            EXPECT_EQ(csoundPerformKsmps(csound), 0);
        return csoundGetControlChannel(csound, name, nullptr);
    };
    // only the first compile gives an instrument all its names
    ASSERT_EQ(csoundCompileOrc(csound,
        "instr foo, bar\n chnset 1, \"ran\"\nendin\n"
        "instr 9\n Sname = str(bar)\n chnset strlen(Sname), \"name\"\nendin\n",
        0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    const char *names[] = {"foo", "bar"};
    for (int i = 0; i < 6; ++i) {
        SCOPED_TRACE(i);
        std::string orc = std::string("instr ") + names[i % 2] + "\n chnset " +
            std::to_string(i + 2) + ", \"ran\"\nendin\n";
        ASSERT_EQ(csoundCompileOrc(csound, orc.c_str(), 0), CSOUND_SUCCESS);
        for (const char *name : names) {
            auto *record = static_cast<INSTRNAME *>(cs_hash_table_get(
                csound, csound->engineState.instrumentNames,
                const_cast<char *>(name)));
            ASSERT_NE(record, nullptr);
            EXPECT_EQ(record->ip, csound->engineState.instrtxtp[record->instno]);
            const CS_VARIABLE *var = csoundFindVariableWithName(
                csound, csound->engineState.varPool, name);
            ASSERT_NE(var, nullptr);
            EXPECT_EQ(reinterpret_cast<INSTREF *>(&var->memBlock->value)->instr,
                      record->ip);
        }
        EXPECT_EQ(played("i9 0 0.01", "name"), 3);
        EXPECT_EQ(played("i\"bar\" 0 0.01", "ran"), i + 2);
    }
}

// A named definition replaced by its number, or deleted, is not read or written
// when its name is defined again.
TEST(PublicationTests, NamesFollowADefinitionReplacedByNumber)
{
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
        csoundCreate(nullptr, nullptr), csoundDestroy);
    CSOUND *csound = engine.get();
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d");
    const char *named = "instr foo\n chnset p4, \"foo\"\nendin\n";
    ASSERT_EQ(csoundCompileOrc(csound, (std::string(named) +
        "instr 9\n remove \"foo\"\nendin\n").c_str(), 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    const int number = csound->StringArg2Insno(csound, (void *) "foo", 1);
    ASSERT_GT(number, 0);
    for (int i = 1; i <= 3; ++i) {
        SCOPED_TRACE(i);
        ASSERT_EQ(csoundCompileOrc(csound, ("instr " + std::to_string(number) +
            "\nendin\n").c_str(), 0), CSOUND_SUCCESS);
        const auto *record = static_cast<INSTRNAME *>(cs_hash_table_get(
            csound, csound->engineState.instrumentNames,
            const_cast<char *>("foo")));
        ASSERT_NE(record, nullptr);
        EXPECT_EQ(record->ip, csound->engineState.instrtxtp[number]);
        ASSERT_EQ(csoundCompileOrc(csound, named, 0), CSOUND_SUCCESS);
        csoundEventString(csound, ("i\"foo\" 0 0 " + std::to_string(i)).c_str(),
                          0);
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
        EXPECT_EQ(csoundGetControlChannel(csound, "foo", nullptr), i);
        // deleted
        csoundEventString(csound, "i9 0 0", 0);
        for (int k = 0; k < 3; ++k)
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
        ASSERT_EQ(csound->engineState.instrtxtp[number], nullptr);
        ASSERT_EQ(csoundCompileOrc(csound, named, 0), CSOUND_SUCCESS);
        ASSERT_NE(csound->engineState.instrtxtp[number], nullptr);
    }
}

// Copies of an instrument's reference, wherever they are, outlive its definition.
TEST(PublicationTests, CopiedReferencesOutliveTheirDefinition)
{
    const std::string longName(300, 'L');
    for (const std::string &name : {std::string("Foo"), longName}) {
        for (const std::string &header : {name, name + ", Bar"}) {
            SCOPED_TRACE(header);
            std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
                csoundCreate(nullptr, nullptr), csoundDestroy);
            CSOUND *csound = engine.get();
            ASSERT_NE(csound, nullptr);
            csoundCreateMessageBuffer(csound, 0);
            csoundSetOption(csound, "-n -m0 -d");
            ASSERT_EQ(csoundCompileOrc(csound, ("struct Held ref:InstrDef\n"
                "gRefs@global:InstrDef[] init 1\n"
                "instr " + header + "\nendin\n"
                "gRefs[0] = " + name + "\n"
                "instr 9\n"
                " ref:InstrDef = " + name + "\n"
                " held:Held init " + name + "\n"
                " iResult = compilestr(\"instr " + name + "\\nendin\\n\")\n"
                " chnset iResult, \"result\"\n"
                " chnset str(ref), \"local\"\n"
                " chnset str(gRefs[0]), \"array\"\n"
                " chnset str(held.ref), \"member\"\n"
                "endin\n").c_str(), 0), CSOUND_SUCCESS);
            ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
            csoundEventString(csound, "i9 0 0.01", 0);
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
            EXPECT_EQ(csoundGetControlChannel(csound, "result", nullptr), 0);
            for (const char *copy : {"local", "array", "member"}) {
                SCOPED_TRACE(copy);
                std::vector<char> text(
                    csoundGetChannelDatasize(csound, copy) + 1);
                csoundGetStringChannel(csound, copy, text.data());
                EXPECT_EQ(text.data(), name);
            }
        }
    }
}

// A UDO's slot moves when the numbered instruments grow past it: a reference to
// the UDO stays its own, whatever the old slot then has.
TEST(PublicationTests, UdoReferencesFollowTheirMovedSlot)
{
    for (const char *added : {"instr %d, Replacement\nendin\n",
                              "; was %d\ninstr 10000\nendin\n"}) {
        SCOPED_TRACE(added);
        std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
            csoundCreate(nullptr, nullptr), csoundDestroy);
        CSOUND *csound = engine.get();
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        csoundSetOption(csound, "-n -m0 -d");
        ASSERT_EQ(csoundCompileOrc(csound, R"(
            gCopy@global:InstrDef[] init 1
            opcode UdoName, 0, 0
              ref:InstrDef = this_instr
              gCopy[0] = this_instr
              chnset nstrnum(ref), "before"
              Snew sprintf chnget:S("added"), nstrnum(ref)
              chnset compilestr(Snew), "result"
              chnset str(ref), "local"
              chnset str(this_instr), "own"
              chnset str(gCopy[0]), "global"
              chnset nstrnum(ref), "after"
              remove ref
            endop
            instr 9
              UdoName
            endin
        )", 0), CSOUND_SUCCESS);
        ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
        csoundSetStringChannel(csound, "added", added);
        csoundEventString(csound, "i9 0 0.01", 0);
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
        EXPECT_EQ(csoundGetControlChannel(csound, "result", nullptr), 0);
        for (const char *copy : {"local", "own", "global"}) {
            SCOPED_TRACE(copy);
            std::vector<char> text(csoundGetChannelDatasize(csound, copy) + 1);
            csoundGetStringChannel(csound, copy, text.data());
            EXPECT_STREQ(text.data(), "UdoName");
        }
        const ENGINE_STATE &state = csound->engineState;
        const int before = (int) csoundGetControlChannel(csound, "before",
                                                         nullptr);
        const int after = (int) csoundGetControlChannel(csound, "after",
                                                        nullptr);
        EXPECT_LE(before, state.maxinsno) << "the slot has not moved";
        ASSERT_GT(after, state.maxinsno);
        EXPECT_STREQ(state.instrtxtp[after]->insname, "UdoName");
        // one that another thread has half overwritten: no definition is read
        INSTREF half = {nullptr, 0, INSTREF_UDO(csound->opcodeInfo)};
        EXPECT_EQ(instr_num(csound, &half), after);
        char name[16];
        EXPECT_EQ(instr_ref_copy_name(csound, &half, name, sizeof(name)), 7u);
        EXPECT_STREQ(name, "UdoName");
        // what has the old slot is not what was to be removed
        EXPECT_EQ(state.instrtxtp[before] != nullptr,
                  strstr(added, "Replacement") != nullptr);
    }
}

// For ThreadSanitizer: a note copies a reference as its instrument is replaced.
TEST(PublicationTests, ReferencesAreCopiedBesideTheirReplacement)
{
    for (const char *mode : {"-n -m0 -d", "-n -m0 -d --realtime"}) {
        SCOPED_TRACE(mode);
        std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
            csoundCreate(nullptr, nullptr), csoundDestroy);
        CSOUND *csound = engine.get();
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        csoundSetOption(csound, mode);
        ASSERT_EQ(csoundCompileOrc(csound, R"(
            ksmps = 32
            instr foo
            endin
            instr 200
              ref:InstrDef = foo
              chnset ref, "copy"
              kBlocks init 0
              kBlocks += 1
              chnset kBlocks, "blocks"
            endin
        )", 0), CSOUND_SUCCESS);
        ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
        const int number = csound->StringArg2Insno(csound, (void *) "foo", 1);
        ASSERT_GT(number, 0);
        csoundEventString(csound, "i200 0 -1", 0);
        std::atomic<bool> running{true};
        std::thread render([&] {
            while (running.load())
                csoundPerformKsmps(csound);
        });
        for (int i = 0; i < 5000 &&
             csoundGetControlChannel(csound, "blocks", nullptr) < 10; ++i)
            csoundSleep(1);
        EXPECT_GE(csoundGetControlChannel(csound, "blocks", nullptr), 10);
        for (int i = 0; i < 20; ++i) {
            const std::string header = i % 2 ? "foo" : std::to_string(number);
            EXPECT_EQ(csoundCompileOrc(csound,
                ("instr " + header + "\nendin\n").c_str(), 0), CSOUND_SUCCESS);
        }
        running.store(false);
        render.join();
    }
}

// The numbers and names of a shared definition can be defined apart again.
class SplitInstrumentTests : public ::testing::TestWithParam<const char *> {
protected:
    void SetUp() override
    {
        csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        csoundSetOption(csound, "-n -m0 -d");
        csoundSetOption(csound, GetParam());
    }
    void TearDown() override { csoundDestroy(csound); }
    void start(const std::string &orc)
    {
        compile("sr=48000\nksmps=32\nnchnls=1\n0dbfs=1\n" + orc);
        ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    }
    void compile(const std::string &orc)
    {
        ASSERT_EQ(csoundCompileOrc(csound, orc.c_str(), 0), CSOUND_SUCCESS);
    }
    // --realtime starts and ends notes on another thread
    template <typename Condition> bool performUntil(Condition condition)
    {
        const auto end = std::chrono::steady_clock::now() + 5s;
        while (!condition()) {
            if (csoundPerformKsmps(csound) != 0 ||
                std::chrono::steady_clock::now() > end)
                return false;
            if (csound->oparms->realtime)
                std::this_thread::sleep_for(100us);
        }
        return true;
    }
    static std::string body(const std::string &header, int value)
    {
        return "instr " + header + "\n chnset " + std::to_string(value) +
            ", \"ran\"\nendin\n";
    }
    // Which body the event plays
    int played(const std::string &event)
    {
        csoundSetControlChannel(csound, "ran", 0);
        csoundEventString(csound, event.c_str(), 0);
        EXPECT_TRUE(performUntil([&] { return channel("ran") != 0; })) << event;
        return channel("ran");
    }
    int channel(const char *name)
    {
        return static_cast<int>(csoundGetControlChannel(csound, name, nullptr));
    }
    int number(std::string name)
    {
        return std::isdigit(name[0])
            ? std::stoi(name) : csound->StringArg2Insno(csound, name.data(), 1);
    }
    std::pair<int, int> counts(const std::string &name)
    {
        const INSTRTXT *tp = csound->engineState.instrtxtp[number(name)];
        return {PERF_ATOMIC_GET(tp->active), PERF_ATOMIC_GET(tp->pending_release)};
    }

    CSOUND *csound = nullptr;
};

INSTANTIATE_TEST_SUITE_P(Modes, SplitInstrumentTests,
                         ::testing::Values("-j1", "-j4", "--realtime",
                                           "--realtime -j4"));

TEST_P(SplitInstrumentTests, NumbersPlayTheirOwnDefinitions)
{
    start(body("1, 2", 1));
    compile(body("1", 11) + body("2", 12));
    EXPECT_EQ(played("i1 0 0.01"), 11);
    EXPECT_EQ(played("i2 0 0.01"), 12);
    compile(body("1, 2", 3));
    compile(body("2", 22) + body("1", 21));
    EXPECT_EQ(played("i1 0 0.01"), 21);
    EXPECT_EQ(played("i2 0 0.01"), 22);
}

TEST_P(SplitInstrumentTests, NamesAndReferencesPlayTheirOwnDefinitions)
{
    // instr 20 to 22 play what the references of the names hold
    start(body("foo, bar, baz", 1) +
          "instr 20\n schedule(foo, 0, 0.01)\nendin\n"
          "instr 21\n schedule(bar, 0, 0.01)\nendin\n"
          "instr 22\n schedule(baz, 0, 0.01)\nendin\n");
    compile(body("foo", 11) + body("bar", 12));
    EXPECT_EQ(played("i\"foo\" 0 0.01"), 11);
    EXPECT_EQ(played("i\"bar\" 0 0.01"), 12);
    EXPECT_EQ(played("i20 0 0.01"), 11);
    EXPECT_EQ(played("i21 0 0.01"), 12);
    // baz is not redefined, and follows the last that is
    EXPECT_EQ(played("i\"baz\" 0 0.01"), 12);
    EXPECT_EQ(played("i22 0 0.01"), 12);
    for (const char *name : {"foo", "bar", "baz"}) {
        const auto *record = static_cast<INSTRNAME *>(cs_hash_table_get(
            csound, csound->engineState.instrumentNames,
            const_cast<char *>(name)));
        ASSERT_NE(record, nullptr);
        EXPECT_EQ(record->ip, csound->engineState.instrtxtp[record->instno]);
        const CS_VARIABLE *var = csoundFindVariableWithName(
            csound, csound->engineState.varPool, name);
        ASSERT_NE(var, nullptr);
        const auto *ref = reinterpret_cast<INSTREF *>(&var->memBlock->value);
        EXPECT_EQ(ref->instr, record->ip) << name;
        EXPECT_EQ(ref->number, record->instno) << name;
    }
}

// Any two of three numbers are defined apart; the other follows the last.
TEST_P(SplitInstrumentTests, AnotherNumberFollowsTheLastDefinition)
{
    start(body("1, 2, 3", 1));
    for (int other = 1; other <= 3; ++other) {
        SCOPED_TRACE(other);
        compile(body("1, 2, 3", 1));
        std::string orc;
        for (int i = 1; i <= 3; ++i)
            if (i != other) orc += body(std::to_string(i), 10 + i);
        compile(orc);
        for (int i = 1; i <= 3; ++i)
            EXPECT_EQ(played("i" + std::to_string(i) + " 0 0.01"),
                      i != other ? 10 + i : other == 3 ? 12 : 13) << i;
    }
    // alone, it takes the numbers it shares with it
    compile(body("1, 2, 3", 1));
    compile(body("2", 5));
    for (const char *event : {"i1 0 0.01", "i2 0 0.01", "i3 0 0.01"})
        EXPECT_EQ(played(event), 5) << event;
}

// Notes count for their own number, whichever definition they were started by.
TEST_P(SplitInstrumentTests, HeldNotesCountForTheirOwnNumber)
{
    using Counts = std::pair<int, int>;
    for (const bool named : {false, true}) {
        const std::vector<std::string> ids = named
            ? std::vector<std::string>{"foo", "bar", "baz"}
            : std::vector<std::string>{"1", "2", "3"};
        const auto event = [&](int i, const std::string &rest,
                               const std::string &tag = "") {
            const std::string id = named ? "\"" + ids[i] + tag + "\""
                                         : ids[i] + tag;
            csoundEventString(csound, ("i" + id + rest).c_str(), 0);
        };
        const auto shared = "instr " + ids[0] + ", " + ids[1] + ", " + ids[2] +
            "\n xtratim 0.5\nendin\n";
        const auto total = [&] { return counts(ids[0]); };
        const auto all = [&](Counts a, Counts b, Counts c) {
            EXPECT_EQ(counts(ids[0]), a);
            EXPECT_EQ(counts(ids[1]), b);
            EXPECT_EQ(counts(ids[2]), c);
        };
        SCOPED_TRACE(ids[0]);
        if (!named)
            start(shared + "instr foo, bar, baz\n xtratim 0.5\nendin\n");
        // a note in its release, and a held one of each of two definitions
        event(0, " 0 0.001");
        event(1, " 0 -1");
        ASSERT_TRUE(performUntil([&] { return total() == Counts(2, 1); }));
        if (!named) compile(shared);  // only a first compile shares names
        event(1, " 0 20", ".1");  // not tied to the held one
        event(2, " 0 20");
        event(2, " 0 20");
        ASSERT_TRUE(performUntil([&] { return total() == Counts(5, 1); }));
        compile("instr " + ids[0] + "\nendin\ninstr " + ids[1] +
                "\nendin\ninstr " + ids[2] + "\nendin\n");
        all({1, 1}, {2, 0}, {2, 0});
        // one that is held through a second redefinition stays with its number
        compile("instr " + ids[1] + "\nendin\n");
        all({1, 1}, {2, 0}, {2, 0});
        for (const auto &id : ids)
            csoundKillInstance(csound, number(id), nullptr, 0, 0, 0);
        ASSERT_TRUE(performUntil([&] {
            return counts(ids[0]).first + counts(ids[1]).first +
                counts(ids[2]).first <= 0;
        }));
        all({0, 0}, {0, 0}, {0, 0});
    }
}

// A limit counts the held notes of its own number only.
TEST_P(SplitInstrumentTests, MaxallocIsInheritedAndCountsItsOwnNotes)
{
    start("maxalloc 1, 2\n" + body("1, 2", 1));
    csoundEventString(csound, "i1 0 20\ni1 0 20", 0);
    ASSERT_TRUE(performUntil([&] { return counts("1").first == 2; }));
    compile(body("1", 11) + body("2", 12));
    EXPECT_EQ(csound->engineState.instrtxtp[1]->maxalloc, 2);
    EXPECT_EQ(csound->engineState.instrtxtp[2]->maxalloc, 2);
    EXPECT_EQ(played("i2 0 20"), 12);
    csoundEventString(csound, "i1 0 20\ni2 0 20\ni2 0 20", 0);
    ASSERT_TRUE(performUntil([&] { return counts("2").first == 2; }));
    for (int i = 0; i < 20; ++i)
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(counts("1").first, 2);
    EXPECT_EQ(counts("2").first, 2);
}

// A note's own init can split its definition, and so can its subinstrument.
TEST_P(SplitInstrumentTests, NotesInInitCountForTheirOwnNumber)
{
    start("instr 1, 2\n"
          " if p1 == 1 then\n  subinstrinit 2\n"
          "  iRes compilestr {{\n instr 1\n endin\n instr 2\n endin\n }}\n"
          "  chnset 1, \"ran\"\n endif\nendin\n");
    EXPECT_EQ(played("i1 0 0.1"), 1);
    EXPECT_EQ(counts("1").first, 1);
    EXPECT_EQ(counts("2").first, 1);
    ASSERT_TRUE(performUntil([&] {
        return counts("1").first + counts("2").first <= 0; }));
    EXPECT_EQ(counts("1").first, 0);
    EXPECT_EQ(counts("2").first, 0);
}

// Each split divides the counts beside the thread that ends the notes.
TEST_P(SplitInstrumentTests, NotesStartAndEndBesideSplits)
{
    const auto release = [](const char *header) {
        return std::string("instr ") + header + "\n xtratim 0.002\nendin\n";
    };
    start(release("1, 2, 3"));
    std::atomic<bool> done{false};
    std::thread compiler([&] {
        for (int i = 0; i < 60; ++i) {
            EXPECT_EQ(csoundCompileOrc(csound, release("1, 2, 3").c_str(), 0),
                      CSOUND_SUCCESS);
            EXPECT_EQ(csoundCompileOrc(csound,
                          (release("1") + release("2")).c_str(), 0),
                      CSOUND_SUCCESS);
        }
        done = true;
    });
    while (!done) {
        csoundEventString(csound, "i1 0 0.002\ni2 0 0.003\ni3 0 0.001", 0);
        if (csoundPerformKsmps(csound) != 0) break;
    }
    compiler.join();
    ASSERT_TRUE(done);
    compile(release("1") + release("2") + release("3"));
    EXPECT_TRUE(performUntil([&] {
        return (!csound->oparms->realtime || !alloc_queue_has_pending(csound)) &&
            counts("1").first + counts("2").first + counts("3").first <= 0;
    }));
    for (const char *id : {"1", "2", "3"})
        EXPECT_EQ(counts(id), std::make_pair(0, 0)) << id;
    EXPECT_NE(csound->engineState.instrtxtp[1], csound->engineState.instrtxtp[2]);
    EXPECT_NE(csound->engineState.instrtxtp[2], csound->engineState.instrtxtp[3]);
}

TEST_P(SplitInstrumentTests, RepeatedSplitsFreeTheirDefinitions)
{
    std::string statements;
    for (int i = 0; i < 20; ++i)
        statements += " k" + std::to_string(i + 1) + " = gkShared + 1\n";
    const auto instr = [&](const char *header) {
        return std::string("instr ") + header + "\n" + statements + "endin\n";
    };
    start("gkShared init 5\n" + instr("1, 2, 3") + instr("foo, bar"));
    const auto split = [&] {
        compile(instr("1, 2, 3") + instr("foo, bar"));
        compile(instr("1") + instr("2") + instr("foo") + instr("bar"));
    };
    for (int i = 0; i < 4; ++i) split();
    const size_t before = csound_tracked_block_count(csound);
    for (int i = 0; i < 10; ++i) split();
    // a compile keeps its instr 0 and a few blocks, not the statements
    EXPECT_LT(csound_tracked_block_count(csound), before + 20 * 40);
}

TEST_F(AsyncMergeTests, FailedPlayReleasesItsDefinition)
{
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        instr Played
          chnset 1, "attempt"
          iValue table 0, 98765
        endin
        instr 9
          iNote:Instr = play(Played, -1)
        endin
        instr 10
          remove "Played"
        endin
    )", 0), CSOUND_SUCCESS);
    int number = csound->StringArg2Insno(csound, (void *) "Played", 1);
    ASSERT_GT(number, 0);
    perform("i9 0 0.01");
    ASSERT_EQ(channel("attempt"), 1);
    EXPECT_EQ(csound->engineState.instrtxtp[number]->active, 0);
    perform("i10 0 0.01");
    EXPECT_FALSE(instr_is_defined(csound, number));
}

TEST(PublicationTests, PlayedInstanceKeepsItsDefinition)
{
    for (const char *mode : {"-n", "-n --realtime", "-n -j2"}) {
        SCOPED_TRACE(mode);
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        csoundSetOption(csound, (std::string(mode) + " -m0 -d").c_str());
        const std::string played = "instr Played\n"
            " chnset chnget:k(\"blocks\") + 1, \"blocks\"\nendin\n";
        ASSERT_EQ(csoundCompileOrc(csound, ("ksmps = 48\n" + played +
            "instr 9\n iNote:Instr = play(Played, -1)\nendin\n"
            "instr 10\n remove \"Played\"\nendin\n").c_str(), 0),
            CSOUND_SUCCESS);
        ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
        const int number = csound->StringArg2Insno(csound, (void *) "Played", 1);
        csoundEventString(csound, "i9 0 -1", 0);
        for (int i = 0; i < 2000 &&
             csoundGetControlChannel(csound, "blocks", nullptr) == 0; ++i) {
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
            csoundSleep(1);
        }
        ASSERT_GT(csoundGetControlChannel(csound, "blocks", nullptr), 0);
        // it cannot be deleted either
        const INSTRTXT *old = csound->engineState.instrtxtp[number];
        csoundEventString(csound, "i10 0 0.01", 0);
        for (int i = 0; i < 50; ++i) {
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
            csoundSleep(1);
        }
        EXPECT_EQ(csound->engineState.instrtxtp[number], old);
        for (int i = 0; i < 3; ++i) {
            ASSERT_EQ(csoundCompileOrc(csound, played.c_str(), 0),
                      CSOUND_SUCCESS);
            for (int k = 0; k < 50; ++k)
                ASSERT_EQ(csoundPerformKsmps(csound), 0);
        }
        int retired = 0;
        for (int i = 0; i < csound->dead_instr_no; ++i)
            retired += csound->dead_instr_pool[i] == old;
        EXPECT_EQ(retired, 1);
        csoundDestroy(csound);
    }
}

TEST(PublicationTests, EventsFindNamesBesideCompiles)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d");
    const std::string named = "instr named\n"
        "chnset chnget:i(\"started\") + 1, \"started\"\nendin\n";
    ASSERT_EQ(csoundCompileOrc(csound, named.c_str(), 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    std::atomic<bool> done{false};
    std::thread compiler([&] {
        for (int i = 0; i < 1500; ++i) {
            // the table of names and that of numbers both grow
            const std::string number = std::to_string(i);
            EXPECT_EQ(csoundCompileOrc(csound, (named + "instr n" + number +
                      "\nendin\ninstr " + std::to_string(5000 + 8 * i) +
                      "\nendin\n").c_str(), 0), CSOUND_SUCCESS);
        }
        done = true;
    });
    int events = 0;
    while (!done) {
        for (int i = 0; i < 20; ++i, ++events)
            csoundEventString(csound, "i \"named\" 0 0.001", 0);
        EXPECT_EQ(csoundPerformKsmps(csound), 0);
    }
    compiler.join();
    for (int i = 0; i < 10; ++i)
        EXPECT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(csoundGetControlChannel(csound, "started", nullptr), events);
    csoundDestroy(csound);
}

// Global code from before the start runs once, on the thread that evaluates.
TEST(PublicationTests, SeveralThreadsEvaluateBeforeTheStart)
{
    for (int round = 0; round < 30; ++round) {
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        csoundSetOption(csound, "-n -m0 -d");
        std::atomic<int> wrong{0};
        std::vector<std::thread> threads;
        for (int thread = 0; thread < 4; ++thread)
            threads.emplace_back([&, thread] {
                for (int i = 0; i < 12; ++i) {
                    const int value = thread * 100 + i + 1;
                    const std::string code = "chnset chnget:i(\"ran" +
                        std::to_string(value) + "\") + 1, \"ran" +
                        std::to_string(value) + "\"\n";
                    if (thread == 3)
                        wrong += csoundCompileOrc(csound, code.c_str(), 0) != 0;
                    else
                        wrong += csoundEvalCode(csound, (code + "return " +
                            std::to_string(value) + "\n").c_str()) != value;
                }
            });
        for (auto &thread : threads)
            thread.join();
        EXPECT_EQ(wrong, 0);
        EXPECT_EQ(csoundStart(csound), CSOUND_SUCCESS);
        for (int thread = 0; thread < 4; ++thread)
            for (int i = 0; i < 12; ++i)
                EXPECT_EQ(csoundGetControlChannel(csound, ("ran" +
                    std::to_string(thread * 100 + i + 1)).c_str(), nullptr), 1);
        csoundDestroy(csound);
    }
}

// The global code of an earlier compile ends in a jump. What waits after it is
// still run one thread at a time, and the caller's own hold on the lock stays.
TEST(PublicationTests, GlobalCodeThatExitsBeforeTheStartKeepsTheLock)
{
    for (int round = 0; round < 12; ++round) {
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        csoundSetOption(csound, "-n -m0 -d");
        ASSERT_EQ(csoundCompileOrc(csound, "gi0 = 1\n", 0), CSOUND_SUCCESS);
        ASSERT_EQ(csoundCompileOrc(csound, "exitnow 3\n", 0), CSOUND_SUCCESS);
        for (int i = 1; i <= 200; ++i)
            ASSERT_EQ(csoundCompileOrc(csound, ("gi" + std::to_string(i) +
                                                " = 1\n").c_str(), 0),
                      CSOUND_SUCCESS);
        std::atomic<bool> stop{false};
        std::atomic<int> ready{0};
        std::vector<std::thread> compilers;
        for (int thread = 0; thread < 3; ++thread)
            compilers.emplace_back([&, thread] {
                for (int i = 0; !stop; ++i) {
                    const std::string code = "gk" + std::to_string(thread) +
                        "_" + std::to_string(i) + " = 1\n";
                    csoundCompileOrc(csound, code.c_str(), 0);
                    if (i == 0)
                        ++ready;
                }
            });
        while (ready < 3)
            std::this_thread::yield();
        csoundEvalCode(csound, "return 5\n");
        stop = true;
        for (auto &compiler : compilers)
            compiler.join();
        csoundLockMutex(csound->API_lock);
        csoundEvalCode(csound, "exitnow 3\n");
        bool taken = false;
        std::thread([&] {
            taken = csoundLockMutexNoWait(csound->API_lock) == 0;
            if (taken)
                csoundUnlockMutex(csound->API_lock);
        }).join();
        EXPECT_FALSE(taken);
        csoundUnlockMutex(csound->API_lock);
        csoundDestroy(csound);
    }
}

// The body merged last has no performance pass. It is parsed first, or before the
// instrument that calls the UDO and after the body with one.
TEST(PublicationTests, HeldNoteKeepsPerformingItsUdoInATie)
{
    const std::string counting = R"(
        opcode Count, i, i
          ix xin
          chnset chnget:k("count") + 1, "count"
          xout ix
        endop
    )";
    const std::string caller = R"(
        instr 1
          ix Count 1
          chnset chnget:i("started") + 1, "started"
        endin
    )";
    for (const char *mode : {"-d", "--realtime"})
    for (const bool parsedFirst : {true, false}) {
        SCOPED_TRACE(std::string(mode) + (parsedFirst ? " first" : " between"));
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        csoundSetOption(csound, "-n -m0 -d");
        csoundSetOption(csound, mode);
        ASSERT_EQ(csoundCompileOrc(csound, "ksmps = 48\n", 0), CSOUND_SUCCESS);
        ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
        if (!parsedFirst)
            ASSERT_EQ(csoundCompileOrc(csound, counting.c_str(), 0),
                      CSOUND_SUCCESS);
        TREE *silent = csoundParseOrc(csound, R"(
            opcode Count, i, i
              ix xin
              xout ix
            endop
        )");
        ASSERT_NE(silent, nullptr);
        ASSERT_EQ(csoundCompileOrc(csound, parsedFirst ?
                      (counting + caller).c_str() : caller.c_str(), 0),
                  CSOUND_SUCCESS);
        const auto channel = [&](const char *name) {
            return csoundGetControlChannel(csound, name, nullptr);
        };
        const auto counts = [&](int started) {
            for (int i = 0; i < 2000 && channel("started") < started; ++i) {
                EXPECT_EQ(csoundPerformKsmps(csound), 0);
                std::this_thread::sleep_for(500us);
            }
            EXPECT_EQ(channel("started"), started);
            const auto before = channel("count");
            for (int i = 0; i < 20; ++i) {
                EXPECT_EQ(csoundPerformKsmps(csound), 0);
                std::this_thread::sleep_for(500us);
            }
            return channel("count") > before;
        };
        csoundEventString(csound, "i1 0 -1", 0);
        EXPECT_TRUE(counts(1));
        ASSERT_EQ(csoundCompileTree(csound, silent, 0), CSOUND_SUCCESS);
        csoundDeleteTree(csound, silent);
        EXPECT_TRUE(counts(1));
        csoundEventString(csound, "i1 0 -1", 0);
        EXPECT_TRUE(counts(2));
        // a new note runs the body merged last
        csoundEventString(csound, "i-1 0 0", 0);
        for (int i = 0; i < 2000 && csound->actanchor.nxtact != nullptr; ++i) {
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
            std::this_thread::sleep_for(500us);
        }
        csoundEventString(csound, "i1 0 -1", 0);
        EXPECT_FALSE(counts(3));
        csoundDestroy(csound);
    }
}

// Its instance ends after the last call, and a declaration is none.
TEST(PublicationTests, DeclarationsStayInTheSpaceOfTheGlobalCode)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d");
    ASSERT_EQ(csoundCompileOrc(csound, "ksmps = 48\n", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    std::vector<std::thread> hosts;
    std::atomic<int> compiled{0};
    for (int host = 0; host < 3; ++host)
        hosts.emplace_back([&, host] {
            for (int i = 0; i < 600; ++i) {
                const std::string code = "declare Later" + std::to_string(host) +
                    "_" + std::to_string(i) + "(i:i):i\n";
                if (csoundCompileOrc(csound, code.c_str(), 0) == CSOUND_SUCCESS)
                    ++compiled;
            }
        });
    for (auto &host : hosts)
        host.join();
    EXPECT_EQ(compiled, 1800);
    csoundDestroy(csound);
}

// The global code of a queued compile jumps out of the merge.
TEST(PublicationTests, QueuedGlobalCodeThatExitsIsMergedOnce)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d");
    ASSERT_EQ(csoundCompileOrc(csound, "ksmps = 48\n", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    csoundCompileOrc(csound,
                     "chnset chnget:i(\"merges\") + 1, \"merges\"\n"
                     "exitnow 3\n", 1);
    int result = 0;
    for (int i = 0; i < 10 && result == 0; ++i)
        result = csoundPerformKsmps(csound);
    EXPECT_NE(result, 0);
    csoundPerformKsmps(csound);
    EXPECT_EQ(csoundGetControlChannel(csound, "merges", nullptr), 1);
    csoundDestroy(csound);
}

TEST(PublicationTests, EvaluatedCodeReturnsItsOwnValue)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d");
    ASSERT_EQ(csoundCompileOrc(csound, "ksmps = 16\n", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    std::atomic<int> running{3}, wrong{0};
    std::vector<std::thread> threads;
    for (int thread = 0; thread < 3; ++thread)
        threads.emplace_back([&, thread] {
            for (int i = 0; i < 300; ++i) {
                const int value = thread * 1000 + i;
                const std::string code = "return " + std::to_string(value) + "\n";
                if (csoundEvalCode(csound, code.c_str()) != value)
                    ++wrong;
            }
            --running;
        });
    while (running > 0) {
        EXPECT_EQ(csoundPerformKsmps(csound), 0);
        std::this_thread::yield();
    }
    for (auto &thread : threads)
        thread.join();
    EXPECT_EQ(wrong, 0);
    csoundDestroy(csound);
}

// turnoff2 and active look up instruments that merges are moving.
TEST(PublicationTests, NotesEndBesideMergesThatGrowTheInstrumentTable)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d --realtime");
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        ksmps = 16
        opcode called, 0, 0
          kCount init 0
        endop
        instr 1
          called
        endin
        instr 2
          kActive active 1
          turnoff2 1, 0, 0
        endin
    )", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    csoundEventString(csound, "i2 0 -1", 0);
    std::atomic<bool> compiling{true};
    std::atomic<int> refused{0};
    std::thread compiler([&] {
        for (int i = 1; i <= 150; ++i) {
            const std::string number = std::to_string(i * 200);
            refused += csoundCompileOrc(csound, ("opcode called" + number +
                ", 0, 0\nendop\ninstr " + number + "\nendin\ninstr 1\n called\n"
                "endin\n").c_str(), 0) != CSOUND_SUCCESS;
        }
        compiling = false;
    });
    while (compiling) {
        csoundEventString(csound, "i1 0 1000", 0);
        EXPECT_EQ(csoundPerformKsmps(csound), 0);
    }
    compiler.join();
    EXPECT_EQ(refused, 0);
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    const auto notes = [&] {
        return linkedNotes(csound, 1) +
               noteCount(csound->engineState.instrtxtp[1]->active);
    };
    // the notes that are still in the queue as well
    int quiet = 0;
    while (quiet < 200 && std::chrono::steady_clock::now() < deadline) {
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
        std::this_thread::sleep_for(100us);
        quiet = notes() == 0 ? quiet + 1 : 0;
    }
    EXPECT_EQ(notes(), 0);
    csoundDestroy(csound);
}

// Every kind of argument, whichever thread connects it.
TEST_F(AsyncMergeTests, PreparedArgumentsReachTheirValues)
{
    const char *orc = R"(
        struct AsyncPair one:k, two:k
        gkNew init 7
        giNew init 3
        opcode asyncScale(kin, ifactor:i):(k)
          kout = kin * ifactor
          xout kout
        endop
        instr 20
          pset 0, 0, 0, 41, 42
          ipf = p4
          imissing = p5
          kloc init 11
          Pair:AsyncPair init 13, 17
          kindex = 0
        again:
          kindex += 1
          if kindex < 4 kgoto again
          chnset ipf, "pfield"
          chnset imissing, "pset"
          chnset k(ipf) + kloc, "local"
          chnset Pair.two, "member"
          chnset gkShared, "liveglobal"
          chnset gkNew + giNew, "newglobal"
          chnset kindex, "label"
          chnset asyncScale(kloc, 2.5), "udo"
          chnset strcmpk(gSname, "first") + 100, "string"
          chnset k(ksmps) + 0dbfs, "header"
          gkShared@global:k = 6
        endin
    )";
    for (int round = 0; round < 3; ++round) { // later rounds redefine it
        ASSERT_EQ(csoundCompileOrc(csound, orc, 1), CSOUND_SUCCESS);
        ASSERT_NO_FATAL_FAILURE(perform("i 20 0 0.1 19"));
        EXPECT_EQ(channel("pfield"), 19);
        EXPECT_EQ(channel("pset"), 42);
        EXPECT_EQ(channel("local"), 30);
        EXPECT_EQ(channel("member"), 17);
        EXPECT_EQ(channel("liveglobal"), 6);
        EXPECT_EQ(channel("newglobal"), 10);
        EXPECT_EQ(channel("label"), 4);
        EXPECT_EQ(channel("udo"), 27.5);
        EXPECT_EQ(channel("string"), 100);
        EXPECT_EQ(channel("header"), 33);
    }
}

// Compiled one after the other before either is merged: the second has to
// find the first one's variable, not the copy it was compiled against.
TEST_F(AsyncMergeTests, CompilesQueuedTogetherShareTheirGlobals)
{
    ASSERT_EQ(csoundCompileOrc(csound,
        "gkBoth init 21\ninstr 30\n gkBoth = 22\nendin\n", 1), CSOUND_SUCCESS);
    ASSERT_EQ(csoundCompileOrc(csound,
        "gkBoth init 21\ninstr 31\n chnset gkBoth, \"both\"\nendin\n", 1),
        CSOUND_SUCCESS);
    csoundEventString(csound, "i 30 0 0.1", 1);
    ASSERT_NO_FATAL_FAILURE(perform("i 31 0 0.1"));
    EXPECT_EQ(channel("both"), 22);
}

// An instrument and the event that needs it, in the order they were sent, and
// a replacement under a note that goes on.
TEST_F(AsyncMergeTests, RedefinitionLeavesTheRunningNoteAlone)
{
    ASSERT_EQ(csoundCompileOrc(csound,
        "instr 40\n kn init 0\n kn += 1\n chnset kn, \"old\"\nendin\n", 1),
        CSOUND_SUCCESS);
    ASSERT_NO_FATAL_FAILURE(perform("i 40 0 -1"));
    const cs_float before = channel("old");
    EXPECT_GT(before, 0);
    ASSERT_EQ(csoundCompileOrc(csound,
        "instr 40\n ka init 2\n kb init 3\n chnset ka * kb, \"new\"\nendin\n",
        1), CSOUND_SUCCESS);
    ASSERT_NO_FATAL_FAILURE(perform("i 40.1 0 0.1"));
    EXPECT_EQ(channel("new"), 6);
    EXPECT_GT(channel("old"), before);
}

// The parser registers a definition before it is compiled, let alone merged.
// Until then a new note runs the one in service, also if the compile never
// comes. A UDO without outputs shares one opcode entry with its redefinition.
TEST_F(AsyncMergeTests, NoteRunsTheMergedUdoUntilTheNextIsMerged)
{
    auto orc = [](int value) {
        const std::string number = std::to_string(value);
        return "opcode twoWay,i,i\n ix xin\n xout ix + " + number +
            "\nendop\nopcode twoWay,0,k\n kx xin\n chnset kx + " + number +
            ", \"void\"\nendop\ninstr 60\n ix twoWay p4\n"
            " chnset k(ix), \"value\"\n kx init 0\n twoWay kx\nendin\n";
    };
    auto note = [this](int value) {
        csoundSetControlChannel(csound, "value", 0);
        csoundSetControlChannel(csound, "void", 0);
        ASSERT_NO_FATAL_FAILURE(perform("i 60 0 0.001 1"));
        EXPECT_EQ(channel("value"), value + 1);
        EXPECT_EQ(channel("void"), value);
    };
    ASSERT_EQ(csoundCompileOrc(csound, orc(10).c_str(), 1), CSOUND_SUCCESS);
    ASSERT_NO_FATAL_FAILURE(note(10));
    TREE *abandoned = csoundParseOrc(csound, orc(20).c_str());
    ASSERT_NE(abandoned, nullptr);
    ASSERT_NO_FATAL_FAILURE(note(10));
    TREE *next = csoundParseOrc(csound, orc(30).c_str());
    ASSERT_NE(next, nullptr);
    ASSERT_NO_FATAL_FAILURE(note(10));
    ASSERT_EQ(csoundCompileTree(csound, next, 1), CSOUND_SUCCESS);
    csoundDeleteTree(csound, next);
    ASSERT_NO_FATAL_FAILURE(note(30));
    csoundDeleteTree(csound, abandoned);

    // Merge in reverse parse order. The last merge wins for both signatures,
    // including after another compilation that defines neither of them.
    TREE *first = csoundParseOrc(csound, orc(40).c_str());
    TREE *second = csoundParseOrc(csound, orc(50).c_str());
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    ASSERT_EQ(csoundCompileTree(csound, second, 1), CSOUND_SUCCESS);
    csoundDeleteTree(csound, second);
    ASSERT_NO_FATAL_FAILURE(note(50));
    ASSERT_EQ(csoundCompileTree(csound, first, 1), CSOUND_SUCCESS);
    csoundDeleteTree(csound, first);
    ASSERT_NO_FATAL_FAILURE(note(40));
    ASSERT_EQ(csoundCompileOrc(csound, "instr 63\nendin\n", 1), CSOUND_SUCCESS);
    ASSERT_NO_FATAL_FAILURE(note(40));
}

// The entry a new caller finds is the last one parsed. It has to run at the
// rate of the body it gets, which is the last one merged.
TEST_F(AsyncMergeTests, NewCallerRunsAtTheRateOfTheMergedUdo)
{
    const char *perf = "opcode reversed,0,0\n"
        " kn chnget \"blocks\"\n chnset kn + 1, \"blocks\"\nendop\n";
    const char *init = "opcode reversed,0,0\n"
        " chnset 1, \"inits\"\nendop\n";
    for (const bool perfLast : {true, false}) {
        TREE *first = csoundParseOrc(csound, perfLast ? perf : init);
        TREE *second = csoundParseOrc(csound, perfLast ? init : perf);
        ASSERT_NE(first, nullptr);
        ASSERT_NE(second, nullptr);
        ASSERT_EQ(csoundCompileTree(csound, second, 1), CSOUND_SUCCESS);
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
        ASSERT_EQ(csoundCompileTree(csound, first, 1), CSOUND_SUCCESS);
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
        csoundDeleteTree(csound, first);
        csoundDeleteTree(csound, second);
        csoundSetControlChannel(csound, "blocks", 0);
        csoundSetControlChannel(csound, "inits", 0);
        ASSERT_EQ(csoundCompileOrc(csound,
            "instr 65\n reversed\nendin\n", 1), CSOUND_SUCCESS);
        ASSERT_NO_FATAL_FAILURE(perform("i 65 0 -1"));
        for (int i = 0; i < 10; ++i)
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
        if (perfLast)
            EXPECT_GE(channel("blocks"), 10);
        else
            EXPECT_EQ(channel("blocks"), 0);
        EXPECT_EQ(channel("inits"), perfLast ? 0 : 1);
        csoundEventString(csound, "i -65 0 0", 0);
    }
}

// Both compile before either is merged, so neither sees the other's type. The
// second cannot join: its instrument would write a number into the first's
// audio buffer.
TEST_F(AsyncMergeTests, CompileWithAConflictingGlobalIsNotMerged)
{
    ASSERT_EQ(csoundCompileOrc(csound,
        "gBus@global:a init 0\ninstr 66\n gBus = a(3)\n"
        " chnset k(gBus), \"audio\"\nendin\n", 1), CSOUND_SUCCESS);
    ASSERT_EQ(csoundCompileOrc(csound,
        "gBus@global:i init 5\ninstr 67\n gBus init 6\n"
        " chnset gBus, \"number\"\nendin\n", 1), CSOUND_SUCCESS);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    csoundEventString(csound, "i 67 0 0.1", 0);
    ASSERT_NO_FATAL_FAILURE(perform("i 66 0 0.1"));
    EXPECT_EQ(channel("audio"), 3);
    EXPECT_EQ(channel("number"), 0);
    // and its instruments can still be sent again
    ASSERT_EQ(csoundCompileOrc(csound,
        "instr 67\n chnset 7, \"number\"\nendin\n", 1), CSOUND_SUCCESS);
    ASSERT_NO_FATAL_FAILURE(perform("i 67 0 0.1"));
    EXPECT_EQ(channel("number"), 7);
}

// A new caller can bind to the entry that a discarded parse prepended.
TEST_F(AsyncMergeTests, NewCallerUsesTheMergedUdoAfterAnAbandonedParse)
{
    ASSERT_EQ(csoundCompileOrc(csound,
        "opcode pendingBody,i,i\n ix xin\n xout ix + 10\nendop\n", 0),
        CSOUND_SUCCESS);
    TREE *abandoned = csoundParseOrc(csound,
        "opcode pendingBody,i,i\n ix xin\n xout ix + 20\nendop\n");
    ASSERT_NE(abandoned, nullptr);
    csoundDeleteTree(csound, abandoned);
    ASSERT_EQ(csoundCompileOrc(csound,
        "instr 64\n ix pendingBody p4\n chnset k(ix), \"value\"\nendin\n", 1),
        CSOUND_SUCCESS);
    ASSERT_NO_FATAL_FAILURE(perform("i 64 0 0.001 1"));
    EXPECT_EQ(channel("value"), 11);
}

// Each parse of a definition is compiled into its own: a second one, still to
// be merged, must not change the body that notes are running.
TEST_F(AsyncMergeTests, OverlappingCompilesKeepTheirOwnUdoBodies)
{
    auto orc = [](int number, int value) {
        std::string body = "opcode overlap(kx):(k)\n ky = kx\n";
        for (int i = 0; i < value; ++i) // bodies of different sizes
            body += " kz" + std::to_string(i) + " = ky + 1\n ky = kz" +
                std::to_string(i) + "\n";
        const std::string n = std::to_string(number);
        return body + " xout ky\nendop\ninstr " + n + "\n ka init 100\n"
            " if chnget:k(\"again\") == 1 then\n reinit again\n endif\n"
            "again:\n kout = overlap(ka)\n rireturn\n"
            " chnset kout, \"out" + n + "\"\nendin\n";
    };
    TREE *first = csoundParseOrc(csound, orc(61, 3).c_str());
    TREE *second = csoundParseOrc(csound, orc(62, 9).c_str());
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    auto *pending = csound->opcodeInfo;
    ASSERT_EQ(csoundCompileTree(csound, first, 1), CSOUND_SUCCESS);
    ASSERT_NO_FATAL_FAILURE(perform("i 61 0 -1"));
    // The later parse has a slot but cannot publish its body yet.
    const int reserved = pending->instno;
    ASSERT_GT(reserved, csound->engineState.maxinsno);
    ASSERT_LE(reserved, csound->engineState.maxopcno);
    EXPECT_EQ(csound->engineState.instrtxtp[reserved], nullptr);
    EXPECT_EQ(channel("out61"), 103);
    ASSERT_EQ(csoundCompileTree(csound, second, 1), CSOUND_SUCCESS);
    ASSERT_NO_FATAL_FAILURE(perform("i 62 0 0.1"));
    EXPECT_EQ(channel("out62"), 109);
    EXPECT_EQ(pending->instno, reserved);
    ASSERT_NE(pending->ip, nullptr);
    EXPECT_EQ(csound->engineState.instrtxtp[reserved], pending->ip);
    // a reinit wires the running body to its caller again
    csoundSetControlChannel(csound, "out61", 0);
    csoundSetControlChannel(csound, "again", 1);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(channel("out61"), 103);
    csoundDeleteTree(csound, first);
    csoundDeleteTree(csound, second);
}

// With -m0 --realtime messages go nowhere, so these tests cannot use it. The
// amplitude reports would fill the queue: only warnings and errors are wanted.
constexpr const char *asyncCompileOptions[] = {"-n -m4 -d",
                                               "-n -m4 -d --realtime"};

// The log can lose messages, so the notes also count themselves in a channel.
// Performs until the merges and notes accepted so far are done, and then ends
// the performance: that joins the init thread, once it has done and reported
// all it took.
void finishPerformance(CSOUND *csound)
{
    auto waiting = [csound] {
        return ATOMIC_GET(csound->msg_queue_read) != ATOMIC_GET(csound->msg_queue_write) ||
               initPending(csound) ||
               csound->OrcTrigEvts != nullptr; // the init thread was busy
    };
    for (int i = 0; i < 5000 && waiting(); ++i) {
        csoundPerformKsmps(csound);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_FALSE(waiting());
    csound_cleanup(csound);
}

// Notes start while two hosts' threads take turns to redefine a UDO. A merge
// must not put the body that the next compile is working on into service.
TEST(AsyncCompileTests, NotesStartWhileUdosAreRedefined)
{
    // the last thing that a note's init does
    const std::string counts =
        " chnset chnget:i(\"notes\") + 1, \"notes\"\n";
    for (const char *options : asyncCompileOptions) {
        std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
            csoundCreate(nullptr, nullptr), csoundDestroy);
        CSOUND *csound = engine.get();
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        ASSERT_EQ(csoundSetOption(csound, options), CSOUND_SUCCESS);
        ASSERT_EQ(csoundCompileOrc(csound,
                                   ("ksmps = 16\n0dbfs = 1\n"
                                   "instr 70, 71\n" + counts + "endin\n").c_str(), 0),
                  CSOUND_SUCCESS);
        ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

        std::mutex turn;
        std::atomic<int> working{2}, failed{0};
        auto redefine = [&](int thread) {
            for (int i = 0; i < 40; ++i) {
                const std::string orc =
                    "opcode raceUdo,k,k\n kx xin\n ky init 1\n" +
                    std::string(i % 2 ? " ky += kx\n" : "") +
                    " xout ky\nendop\ninstr " + std::to_string(70 + thread) +
                    "\n kx init 0.5\n ky raceUdo kx\n out a(ky)\n" + counts + "endin\n";
                int tries = 0;
                for (; tries < 1000; ++tries) { // the queue can be full
                    {
                        std::lock_guard<std::mutex> lock(turn);
                        if (csoundCompileOrc(csound, orc.c_str(), 1) ==
                            CSOUND_SUCCESS)
                            break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                if (tries == 1000)
                    ++failed;
            }
            --working;
        };
        std::thread first(redefine, 0), second(redefine, 1);
        int notes = 0;
        for (int i = 0; working > 0 || i < 20; ++i) {
            // the init thread can refuse notes when it has too many to do
            if (i % 10 == 0 && ATOMIC_GET(csound->alloc_queue_items) < 16 &&
                csound->OrcTrigEvts == nullptr) {
                csoundEventString(csound, i % 20 ? "i 70 0 0.01" : "i 71 0 0.01",
                                  0);
                ++notes;
            }
            csoundPerformKsmps(csound);
        }
        first.join();
        second.join();
        EXPECT_EQ(failed, 0);
        ASSERT_NO_FATAL_FAILURE(finishPerformance(csound));
        EXPECT_EQ(csoundGetControlChannel(csound, "notes", nullptr), notes);
        for (; csoundGetMessageCnt(csound) > 0; csoundPopFirstMessage(csound)) {
            const std::string message = csoundGetFirstMessage(csound);
            EXPECT_EQ(message.find("INIT ERROR"), std::string::npos) << message;
        }
    }
}

// Threads compile at the same moment on one instance. Each parse has its own
// text, macros and error count, so none may see another's.
TEST(AsyncCompileTests, ThreadsCompileAtTheSameTime)
{
    constexpr int threads = 3, rounds = 15;
    for (const char *options : asyncCompileOptions) {
        std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
            csoundCreate(nullptr, nullptr), csoundDestroy);
        CSOUND *csound = engine.get();
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        ASSERT_EQ(csoundSetOption(csound, options), CSOUND_SUCCESS);
        ASSERT_EQ(csoundCompileOrc(csound,
                                   "ksmps = 16\n0dbfs = 1\n#define BASE #7#\n",
                                   0),
                  CSOUND_SUCCESS);
        ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

        std::atomic<int> working{threads + 1}, refused{0}, accepted{0};
        auto compile = [&](int thread) {
            const std::string t = std::to_string(thread);
            for (int i = 0; i < rounds; ++i) {
                const std::string r = std::to_string(i), id = t + "_" + r;
                // LOCAL has another value in every parse
                const std::string orc =
                    "#define LOCAL #" + t + r + "#\n"
                    "#define ADD(A'B) #($A+$B)#\n"
                    "struct Pair" + id + " one:i, two:i\n"
                    "giNew" + id + " init $LOCAL\n"
                    "gSname" + id + " = \"text" + id + "\"\n"
                    "opcode sameTime(kin, ifac:i):(k)\n"
                    " kout = kin * ifac\n"
                    " if kout > 100000 then\n  kout = 0\n"
                    " else\n  kout += 1\n endif\n xout kout\nendop\n"
                    "instr Named" + id + "\n"
                    " P:Pair" + id + " init $BASE, " + t + r + "\n"
                    " iSum = $ADD(3'4) + P.one\n"
                    " iSame strcmp gSname" + id + ", \"text" + id + "\"\n"
                    " if !true || false || iSum != 14 || iSame != 0 || P.two != $LOCAL || "
                    "giNew" + id + " != P.two then\n"
                    "  prints \"WRONG " + id + "\\n\"\n"
                    "  chnset 1, \"wrong\"\n endif\n"
                    " k1 = sameTime($LOCAL, 2)\n"
                    " if !truek || falsek || k1 != 2 * " + t + r + " + 1 then\n"
                    "  printks \"WRONG k " + id + "\\n\", 0\n"
                    "  chnset k(1), \"wrong\"\n endif\n"
                    " chnset chnget:i(\"notes\") + 1, \"notes\"\n"
                    "endin\n"
                    "schedule \"Named" + id + "\", 0, 0.002\n"
                    "chnset " + r + ", \"done" + t + "\"\n";
                int tries = 0;
                while (tries < 1000 && csoundCompileOrc(csound, orc.c_str(), 1) !=
                                           CSOUND_SUCCESS) {
                    ++tries; // the queue can be full
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                if (tries == 1000)
                    ++refused;
            }
            --working;
        };
        // its errors are its own
        auto fail = [&] {
            for (int i = 0; i < rounds; ++i) {
                if (csoundCompileOrc(csound, "instr Broken\n k1 = = 2\nendin\n",
                                     1) == CSOUND_SUCCESS)
                    ++accepted;
            }
            --working;
        };
        std::vector<std::thread> hosts;
        for (int t = 1; t <= threads; ++t)
            hosts.emplace_back(compile, t);
        hosts.emplace_back(fail);
        auto finished = [&] {
            for (int t = 1; t <= threads; ++t) {
                const std::string name = "done" + std::to_string(t);
                if (csoundGetControlChannel(csound, name.c_str(), nullptr) !=
                    rounds - 1)
                    return false;
            }
            return true;
        };
        while (working > 0)
            csoundPerformKsmps(csound);
        for (auto &host : hosts)
            host.join();
        for (int i = 0; i < 5000 && !finished(); ++i) {
            csoundPerformKsmps(csound);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        for (int i = 0; i < 50; ++i)
            csoundPerformKsmps(csound);
        EXPECT_TRUE(finished());
        ASSERT_NO_FATAL_FAILURE(finishPerformance(csound));
        // each note got through its init, and found its own values
        EXPECT_EQ(csoundGetControlChannel(csound, "notes", nullptr),
                  threads * rounds);
        EXPECT_EQ(csoundGetControlChannel(csound, "wrong", nullptr), 0);
        EXPECT_EQ(refused, 0);
        EXPECT_EQ(accepted, 0);
        for (; csoundGetMessageCnt(csound) > 0; csoundPopFirstMessage(csound)) {
            const std::string message = csoundGetFirstMessage(csound);
            EXPECT_EQ(message.find("WRONG"), std::string::npos) << message;
            EXPECT_EQ(message.find("INIT ERROR"), std::string::npos) << message;
        }
    }
}

// Named instruments get their numbers as they are merged. Compiles that end at
// the same moment must not give the same one to two.
TEST(AsyncCompileTests, NamedInstrumentsGetTheirOwnNumbers)
{
    constexpr int threads = 3, rounds = 60;
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
        csoundCreate(nullptr, nullptr), csoundDestroy);
    CSOUND *csound = engine.get();
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    ASSERT_EQ(csoundSetOption(csound, "-n -m0 -d"), CSOUND_SUCCESS);
    ASSERT_EQ(csoundCompileOrc(csound, "ksmps = 16\n0dbfs = 1\n", 0),
              CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    for (int round = 0; round < rounds; ++round) {
        std::vector<TREE *> trees;
        std::atomic<int> ready{0}, failed{0};
        std::vector<std::thread> hosts;
        std::vector<std::string> names;
        for (int t = 0; t < threads; ++t) {
            names.push_back("Own" + std::to_string(t) + "_" +
                            std::to_string(round));
            trees.push_back(csoundParseOrc(csound,
                ("instr " + names.back() + "\n k1 = 1\nendin\n").c_str()));
            ASSERT_NE(trees.back(), nullptr);
        }
        for (int t = 0; t < threads; ++t)
            hosts.emplace_back([&, t] {
                for (++ready; ready < threads;)
                    std::this_thread::yield();
                if (csoundCompileTree(csound, trees[t], 0) != CSOUND_SUCCESS)
                    ++failed;
            });
        for (auto &host : hosts)
            host.join();
        EXPECT_EQ(failed, 0);
        std::vector<cs_float> numbers;
        for (int t = 0; t < threads; ++t) {
            csoundDeleteTree(csound, trees[t]);
            const cs_float number = csoundEvalCode(csound,
                ("return nstrnum(\"" + names[t] + "\")\n").c_str());
            for (const cs_float other : numbers)
                ASSERT_NE(number, other) << names[t];
            numbers.push_back(number);
        }
    }
}

// A parse works on its own macros, but what it defines and undefines lasts.
TEST(AsyncCompileTests, MacrosLastFromOneCompileToTheNext)
{
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
        csoundCreate(nullptr, nullptr), csoundDestroy);
    CSOUND *csound = engine.get();
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    ASSERT_EQ(csoundSetOption(csound, "-n -m0 -d"), CSOUND_SUCCESS);
    ASSERT_EQ(csoundCompileOrc(csound,
                               "#define KEEP #3#\n#define TWICE(N) #(2*$N)#\n",
                               0),
              CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    EXPECT_EQ(csoundEvalCode(csound, "return $KEEP + $TWICE(5)\n"), 13);
    EXPECT_EQ(csoundEvalCode(csound, "#define KEEP #4#\nreturn $KEEP\n"), 4);
    EXPECT_EQ(csoundEvalCode(csound, "return $KEEP\n"), 4);
    EXPECT_EQ(csoundCompileOrc(csound, "#undef KEEP\n#define NEXT #6#\n", 0),
              CSOUND_SUCCESS);
    EXPECT_NE(csoundCompileOrc(csound, "giKeep init $KEEP\n", 0),
              CSOUND_SUCCESS);
    EXPECT_EQ(csoundEvalCode(csound, "return $NEXT + $TWICE(1)\n"), 8);
}

// A refused compile gives back what it prepared.
TEST_F(AsyncMergeTests, RefusedCompileKeepsNoPreparedArguments)
{
    auto compile = [this](int statements) {
        std::string orc = "instr 50\n kA init 1\nagain:\n";
        for (int i = 0; i < statements; ++i)
            orc += " kB = kA\n kA = kB\n kgoto again\n";
        return csoundCompileOrc(csound, (orc + "endin\n").c_str(), 1);
    };
    std::array<cs_float, queueCapacity> copies{};
    for (auto &copy : copies)
        csoundTableCopyOut(csound, 1, &copy, 1);
    ASSERT_EQ(compile(1), CSOUND_ERROR);  // settles one-time tables
    size_t blocks = csound_tracked_block_count(csound);
    ASSERT_EQ(compile(1), CSOUND_ERROR);
    const size_t small = csound_tracked_block_count(csound) - blocks;
    blocks = csound_tracked_block_count(csound);
    ASSERT_EQ(compile(100), CSOUND_ERROR);
    EXPECT_EQ(csound_tracked_block_count(csound) - blocks, small);
}

// Destroyed with the merge still waiting.
TEST_F(AsyncMergeTests, UnmergedCompileIsReleasedWithTheEngine)
{
    ASSERT_EQ(csoundCompileOrc(csound, "instr 60\n kA = p4\nendin\n", 1),
              CSOUND_SUCCESS);
}

class ApiQueueRejectionTests : public ApiMessageQueueTests,
                               public ::testing::WithParamInterface<int> {
protected:
    void fillQueue()
    {
        for (int i = 0; i < queueCapacity; ++i)
            csoundTableCopyOut(csound, 1, &output, 1);
    }

    void rejectRequest(int api)
    {
        const cs_float fields[] = { 1, 0, 1 };
        switch (api) {
        case 0: csoundTableCopyOut(csound, 1, &output, 1); break;
        case 1: csoundTableCopyIn(csound, 1, input, 1); break;
        case 2: csoundEvent(csound, CS_INSTR_EVENT, fields, 3, 1); break;
        case 3: csoundEventString(csound, "i 1 0 1", 1); break;
        case 4: input_message_async(csound, "i 1 0 1"); break;
        case 5: read_score_async(csound, "i 1 0 1"); break;
        case 6: score_event_async(csound, 'i', fields, 3); break;
        }
    }

    int takeWarnings()
    {
        int count = 0;
        while (csoundGetMessageCnt(csound) > 0) {
            if (std::strstr(csoundGetFirstMessage(csound),
                            "async API request could not be queued") != nullptr) {
                EXPECT_EQ(csoundGetFirstMessageAttr(csound), CSOUNDMSG_WARNING);
                ++count;
            }
            csoundPopFirstMessage(csound);
        }
        return count;
    }

    static void reenterFromWarning(CSOUND *csound, int32_t, const char *message)
    {
        if (std::strstr(message, "async API request could not be queued") == nullptr)
            return;
        auto *self = static_cast<ApiQueueRejectionTests *>(csoundGetHostData(csound));
        // Bound a broken implementation's recursion so the assertion can fail.
        if (++self->callbackWarnings < 3)
            input_message_async(csound, "i 1 0 1");
    }

    static void takeAnotherFromWarning(CSOUND *csound, int32_t, const char *message)
    {
        if (std::strstr(message, "async API request could not be queued") == nullptr)
            return;
        auto *self = static_cast<ApiQueueRejectionTests *>(csoundGetHostData(csound));
        self->reportedStatus = csoundGetAsyncStatus(csound);
        message_dequeue(csound);
        csoundEventString(csound, "i 1 0 1", 1);
        self->innerStatus = csoundGetAsyncStatus(csound);
    }

    cs_float output = 0;
    cs_float input[2] = { 2, 3 };
    int callbackWarnings = 0;
    int32_t innerStatus = -99;
    int32_t reportedStatus = -99;
};

TEST_P(ApiQueueRejectionTests, VoidApiWarnsOnceUntilReset)
{
    fillQueue();
    EXPECT_EQ(takeWarnings(), 0);
    rejectRequest(GetParam());
    EXPECT_EQ(takeWarnings(), 1);
    for (int api = 0; api < 7; ++api)
        rejectRequest(api);
    EXPECT_EQ(takeWarnings(), 0);

    message_dequeue(csound);
    EXPECT_EQ(output, 1);
    fillQueue();
    rejectRequest(GetParam());
    EXPECT_EQ(takeWarnings(), 0);
    message_dequeue(csound);
}

INSTANTIATE_TEST_SUITE_P(EachVoidApi, ApiQueueRejectionTests,
                        ::testing::Range(0, 7));

TEST_F(ApiQueueRejectionTests, AsyncStatusSaysWhetherTheQueueTookIt)
{
    // rejectRequest makes the request; with room, the queue takes it. The
    // four public calls, and input_message_async, csoundCompileCSD's score.
    for (int api = 0; api < 5; ++api) {
        SCOPED_TRACE(api);
        fillQueue();
        EXPECT_EQ(csoundGetAsyncStatus(csound), CSOUND_SUCCESS);
        rejectRequest(api);
        EXPECT_EQ(csoundGetAsyncStatus(csound), CSOUND_ERROR);
        message_dequeue(csound);
        rejectRequest(api);
        EXPECT_EQ(csoundGetAsyncStatus(csound), CSOUND_SUCCESS);
        message_dequeue(csound);
    }
}

TEST_F(ApiQueueRejectionTests, AsyncStatusIsTheLastAsyncRequests)
{
    cs_float copy = 0;
    const cs_float fields[] = { 1, 0, 1 };
    fillQueue();
    rejectRequest(0);
    csoundTableCopyOut(csound, 1, &copy, 0);
    csoundTableCopyIn(csound, 1, input, 0);
    csoundEvent(csound, CS_INSTR_EVENT, fields, 3, 0);
    csoundEventString(csound, "i 1 0 1", 0);
    EXPECT_EQ(copy, 1);
    EXPECT_EQ(csoundGetAsyncStatus(csound), CSOUND_ERROR);
    message_dequeue(csound);
    // From a success, each synchronous call - an unknown type among them -
    // leaves it, and an async one of an unknown type is a drop.
    rejectRequest(0);
    ASSERT_EQ(csoundGetAsyncStatus(csound), CSOUND_SUCCESS);
    csoundTableCopyOut(csound, 1, &copy, 0);
    csoundTableCopyIn(csound, 1, input, 0);
    csoundEvent(csound, CS_INSTR_EVENT, fields, 3, 0);
    csoundEvent(csound, 99, fields, 3, 0);
    csoundEventString(csound, "i 1 0 1", 0);
    EXPECT_EQ(csoundGetAsyncStatus(csound), CSOUND_SUCCESS);
    csoundEvent(csound, 99, fields, 3, 1);
    EXPECT_EQ(csoundGetAsyncStatus(csound), CSOUND_ERROR);
    message_dequeue(csound);
}

TEST_F(ApiQueueRejectionTests, AsyncStatusIsEachCallersOwn)
{
    fillQueue();
    csoundDestroyMessageBuffer(csound);
    csoundSetMessageStringCallback(csound, takeAnotherFromWarning);
    rejectRequest(0);
    EXPECT_EQ(reportedStatus, CSOUND_ERROR);
    EXPECT_EQ(innerStatus, CSOUND_SUCCESS);
    EXPECT_EQ(csoundGetAsyncStatus(csound), CSOUND_ERROR);
    message_dequeue(csound);
}

TEST_F(ApiQueueRejectionTests, AsyncStatusIsSuccessAfterAReset)
{
    fillQueue();
    rejectRequest(0);
    ASSERT_EQ(csoundGetAsyncStatus(csound), CSOUND_ERROR);
    message_dequeue(csound);
    csoundDestroyMessageBuffer(csound);
    csoundReset(csound);
    csoundCreateMessageBuffer(csound, 0);
    EXPECT_EQ(csoundGetAsyncStatus(csound), CSOUND_SUCCESS);
    // No queue until the start: a request dropped.
    rejectRequest(0);
    EXPECT_EQ(csoundGetAsyncStatus(csound), CSOUND_ERROR);
}

TEST_F(ApiQueueRejectionTests, AsyncStatusOfAMalformedRequestIsADrop)
{
    // Each a drop with no warning, which stays the queue's: the first real
    // overflow after them is still told.
    const cs_float fields[] = { 1, 0, 1 };
    csoundEvent(csound, 99, fields, 3, 1);
    EXPECT_EQ(csoundGetAsyncStatus(csound), CSOUND_ERROR);
    rejectRequest(0);
    ASSERT_EQ(csoundGetAsyncStatus(csound), CSOUND_SUCCESS);
    csoundEvent(csound, CS_INSTR_EVENT, fields, -1, 1);
    EXPECT_EQ(csoundGetAsyncStatus(csound), CSOUND_ERROR);
    rejectRequest(0);
    ASSERT_EQ(csoundGetAsyncStatus(csound), CSOUND_SUCCESS);
    score_event_async(csound, 'i', fields, LONG_MAX);
    EXPECT_EQ(csoundGetAsyncStatus(csound), CSOUND_ERROR);
    EXPECT_EQ(takeWarnings(), 0);
    message_dequeue(csound);
    fillQueue();
    rejectRequest(0);
    EXPECT_EQ(takeWarnings(), 1);
    message_dequeue(csound);
}

TEST_F(ApiQueueRejectionTests, AsyncStatusOfACompiledScore)
{
    // The orchestra takes the queue's last place, so its score finds none.
    const char *csd =
        "<CsoundSynthesizer>\n<CsInstruments>\ninstr 2\nendin\n</CsInstruments>\n"
        "<CsScore>\ni 2 0 1\n</CsScore>\n</CsoundSynthesizer>\n";
    for (int i = 0; i < queueCapacity - 1; ++i)
        csoundTableCopyOut(csound, 1, &output, 1);
    ASSERT_EQ(csoundGetAsyncStatus(csound), CSOUND_SUCCESS);
    csoundCompileCSD(csound, csd, 1, 1);
    EXPECT_EQ(csoundGetAsyncStatus(csound), CSOUND_ERROR);
    message_dequeue(csound);
    csoundCompileCSD(csound, csd, 1, 1);
    EXPECT_EQ(csoundGetAsyncStatus(csound), CSOUND_SUCCESS);
    message_dequeue(csound);
    // The queue full, the orchestra is refused and no score is queued: the
    // status is left as it was, the fill's success.
    fillQueue();
    ASSERT_EQ(csoundGetAsyncStatus(csound), CSOUND_SUCCESS);
    EXPECT_NE(csoundCompileCSD(csound, csd, 1, 1), CSOUND_SUCCESS);
    EXPECT_EQ(csoundGetAsyncStatus(csound), CSOUND_SUCCESS);
    rejectRequest(0);
    ASSERT_EQ(csoundGetAsyncStatus(csound), CSOUND_ERROR);
    EXPECT_NE(csoundCompileCSD(csound, csd, 1, 1), CSOUND_SUCCESS);
    EXPECT_EQ(csoundGetAsyncStatus(csound), CSOUND_ERROR);
    message_dequeue(csound);
}

TEST_F(ApiQueueRejectionTests, WarningCallbackCanRejectAnotherRequest)
{
    fillQueue();
    csoundDestroyMessageBuffer(csound);
    csoundSetMessageStringCallback(csound, reenterFromWarning);
    rejectRequest(0);
    EXPECT_EQ(callbackWarnings, 1);
    message_dequeue(csound);
    EXPECT_EQ(output, 1);
}

TEST_F(ApiQueueRejectionTests, ResetAllowsAnotherWarning)
{
    fillQueue();
    rejectRequest(0);
    EXPECT_EQ(takeWarnings(), 1);
    message_dequeue(csound);

    csoundDestroyMessageBuffer(csound);
    csoundReset(csound);
    csoundCreateMessageBuffer(csound, 0);
    // The queue does not exist yet. Start must not re-arm this reset's warning.
    rejectRequest(0);
    EXPECT_EQ(takeWarnings(), 1);
    ASSERT_EQ(csoundSetOption(csound, "-n"), CSOUND_SUCCESS);
    ASSERT_EQ(csoundCompileOrc(csound,
        "sr=48000\nksmps=32\nnchnls=1\ngiTable ftgen 1, 0, -1, -2, 1\n", 0),
        CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    fillQueue();
    EXPECT_EQ(takeWarnings(), 0);
    rejectRequest(0);
    EXPECT_EQ(takeWarnings(), 0);
    message_dequeue(csound);
}

TEST_F(ApiQueueRejectionTests, DisabledWarningsDoNotConsumeLimit)
{
    fillQueue();
    csoundSetMessageLevel(csound, 0); // Same warning level as -m0.
    rejectRequest(0);
    EXPECT_EQ(takeWarnings(), 0);

    csoundSetMessageLevel(csound, CS_WARNMSG);
    rejectRequest(0);
    EXPECT_EQ(takeWarnings(), 1);
    rejectRequest(1);
    EXPECT_EQ(takeWarnings(), 0);
    message_dequeue(csound);
}

TEST_F(ApiQueueRejectionTests, ConcurrentRejectionsWarnOnce)
{
#if !defined(MSVC) && !defined(HAVE_ATOMIC_BUILTIN)
    GTEST_SKIP() << "Concurrent API calls require native atomics";
#endif
    fillQueue();
    std::array<std::thread, 4> producers;
    std::atomic<bool> start{false};
    for (auto &producer : producers) {
        producer = std::thread([&] {
            while (!start.load())
                std::this_thread::yield();
            for (int i = 0; i < 16; ++i)
                rejectRequest(0);
        });
    }
    start.store(true);
    for (auto &producer : producers)
        producer.join();
    EXPECT_EQ(takeWarnings(), 1);
    message_dequeue(csound);
}

TEST_F(ApiMessageQueueTests, UnpublishedHeadKeepsLaterProducerPending)
{
#if !defined(MSVC) && !defined(HAVE_ATOMIC_BUILTIN)
    GTEST_SKIP() << "Concurrent API calls require native atomics";
#endif
    std::array<cs_float, queueCapacity> warmup{};
    for (auto &copy : warmup)
        csoundTableCopyOut(csound, 1, &copy, 1);
    message_dequeue(csound);

    // Reuse makes the producer call Free after reserving its slot. Pause there
    // to exercise publication order without relying on thread scheduling.
    csound->Free = stalledFree;
    cs_float first = 0, second = 0;
    std::thread producer([&] {
        stallThisProducer = true;
        csoundTableCopyOut(csound, 1, &first, 1);
    });
    bool paused;
    {
        std::unique_lock<std::mutex> lock(mutex);
        paused = changed.wait_for(lock, 1s, [&] { return entered; });
    }
    if (paused) {
        csoundTableCopyOut(csound, 1, &second, 1);
        message_dequeue(csound);
        EXPECT_EQ(first, 0);
        EXPECT_EQ(second, 0);
    }
    {
        std::lock_guard<std::mutex> lock(mutex);
        released = true;
    }
    changed.notify_all();
    producer.join();
    csound->Free = originalFree;
    ASSERT_TRUE(paused);
    message_dequeue(csound);
    EXPECT_EQ(first, 1);
    EXPECT_EQ(second, 1);
}

TEST_F(ApiMessageQueueTests, ConcurrentProducersAndConsumerReuseSlots)
{
#if !defined(MSVC) && !defined(HAVE_ATOMIC_BUILTIN)
    GTEST_SKIP() << "Concurrent API calls require native atomics";
#endif
    constexpr int producers = 4, perProducer = 64, rounds = 24;
    std::array<cs_float, producers * perProducer> copies{};
    std::atomic<int> currentRound{0}, finished{0};
    std::array<std::thread, producers> threads;
    for (int p = 0; p < producers; ++p) {
        threads[p] = std::thread([&, p] {
            for (int round = 0; round < rounds; ++round) {
                while (currentRound.load() != round)
                    std::this_thread::yield();
                for (int i = 0; i < perProducer; ++i)
                    csoundTableCopyOut(csound, 1, &copies[p * perProducer + i], 1);
                finished.fetch_add(1);
            }
        });
    }
    for (int round = 0; round < rounds; ++round) {
        while (finished.load() != producers) {
            message_dequeue(csound);
            std::this_thread::yield();
        }
        message_dequeue(csound);
        for (const auto copy : copies)
            EXPECT_EQ(copy, 1) << "round " << round;
        copies.fill(0);
        finished.store(0);
        currentRound.store(round + 1);
    }
    for (auto &thread : threads)
        thread.join();
}

TEST_F(ApiMessageQueueTests, TwoProducersCannotClaimTheLastSlot)
{
#if !defined(MSVC) && !defined(HAVE_ATOMIC_BUILTIN)
    GTEST_SKIP() << "Concurrent API calls require native atomics";
#endif
    ASSERT_EQ(csoundCompileOrc(csound, "instr 1\nendin\n", 0), CSOUND_SUCCESS);
    const cs_float fields[] = { 1, 0, -1 };
    csoundEvent(csound, CS_INSTR_EVENT, fields, 3, 0);
    ASSERT_EQ(csoundPerformKsmps(csound), CSOUND_SUCCESS);
    ASSERT_NE(csound->actanchor.nxtact, nullptr);
    std::array<cs_float, queueCapacity - 1> copies{};
    for (auto &copy : copies)
        csoundTableCopyOut(csound, 1, &copy, 1);

    csound->Calloc = stalledCalloc;
    std::array<int, 2> results{};
    std::array<std::thread, 2> producers;
    for (int i = 0; i < 2; ++i) {
        producers[i] = std::thread([&, i] {
            stallAllocation = true;
            results[i] = csoundKillInstance(csound, 1, nullptr, 0, 0, 1);
        });
    }
    bool bothPrepared;
    {
        std::unique_lock<std::mutex> lock(mutex);
        bothPrepared = changed.wait_for(lock, 1s,
                                        [&] { return allocationWaiters == 2; });
        released = true;
    }
    changed.notify_all();
    for (auto &producer : producers)
        producer.join();
    csound->Calloc = originalCalloc;
    ASSERT_TRUE(bothPrepared);
    EXPECT_EQ((results[0] == CSOUND_SUCCESS) + (results[1] == CSOUND_SUCCESS), 1);
    EXPECT_EQ((results[0] == CSOUND_ERROR) + (results[1] == CSOUND_ERROR), 1);
    message_dequeue(csound);
    for (const auto copy : copies)
        EXPECT_EQ(copy, 1);
    EXPECT_EQ(csound->actanchor.nxtact, nullptr);
}

TEST_F(ApiMessageQueueTests, PositionCountersWrapWithoutLosingMessages)
{
    // Exercise both the unsigned rollover and the signed storage conversion.
    csound->msg_queue_write = -4;
    csound->msg_queue_read = -4;
    std::array<cs_float, 8> copies{};
    for (auto &copy : copies)
        csoundTableCopyOut(csound, 1, &copy, 1);
    message_dequeue(csound);
    for (const auto copy : copies)
        EXPECT_EQ(copy, 1);
    EXPECT_EQ(csound->msg_queue_write, 4);
    EXPECT_EQ(csound->msg_queue_read, 4);
}
// Instruments can share a definition, before or after the redefinition.
TEST(PublicationTests, RedefinitionCountsNotesOfSeveralNumbers)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d");
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        instr one, two, three
        endin
        instr 11, 12, 13
        endin
        instr 14
        endin
        instr 15
        endin
    )", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    const auto active = [&](std::string name) {
        const int number = name[0] == '1'
            ? std::stoi(name) : csound->StringArg2Insno(csound, name.data(), 1);
        return static_cast<int>(csound->engineState.instrtxtp[number]->active);
    };
    csoundEventString(csound, R"(
        i"one" 0 0.05
        i"three" 0 0.05
        i11 0 0.05
        i13 0 0.05
        i14 0 0.05
        i14 0 0.05
        i15 0 0.05
    )", 0);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    for (const char *name : {"one", "11", "14"})
        ASSERT_EQ(active(name), 2) << name;
    // each name of a shared definition gets the new one; 14 and 15 join
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        instr one
        endin
        instr 11
        endin
        instr 14, 15
        endin
    )", 1), CSOUND_SUCCESS);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    for (const char *name : {"one", "two", "three", "11", "12", "13"})
        EXPECT_EQ(active(name), 2) << name;
    EXPECT_EQ(active("14"), 3);
    EXPECT_EQ(active("15"), 3);
    for (int i = 0; i < 300; ++i)
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
    for (const char *name : {"one", "two", "three", "11", "12", "13", "14", "15"})
        EXPECT_EQ(active(name), 0) << name;
    csoundDestroy(csound);
}

// The first compile works on the engine's own state, not on a copy.
TEST(PublicationTests, FirstCompilesOfSeveralThreads)
{
    for (int round = 0; round < 40; ++round) {
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        csoundSetOption(csound, "-n -m0 -d");
        std::atomic<int> ready{0};
        std::array<int32_t, 4> results{};
        std::vector<std::thread> threads;
        for (int i = 0; i < 4; ++i)
            threads.emplace_back([&, i] {
                const std::string n = std::to_string(i + 1);
                const std::string orc = "giValue" + n + " init " + n +
                    "\ninstr " + n + "\n iValue = giValue" + n +
                    "\nendin\ninstr named" + n + "\nendin\n";
                ++ready;
                while (ready < 4)
                    std::this_thread::yield();
                results[i] = csoundCompileOrc(csound, orc.c_str(), 0);
            });
        for (auto &thread : threads)
            thread.join();
        for (int32_t result : results)
            EXPECT_EQ(result, CSOUND_SUCCESS);
        EXPECT_EQ(csoundStart(csound), CSOUND_SUCCESS);
        for (int i = 1; i <= 4; ++i) {
            std::string name = "named" + std::to_string(i);
            EXPECT_NE(csound->engineState.instrtxtp[i], nullptr);
            EXPECT_GT(csound->StringArg2Insno(csound, name.data(), 1), 0);
        }
        csoundDestroy(csound);
    }
}

// The init thread cannot start the reinit while the test holds its mutex.
TEST(PublicationTests, NotesEndAfterTheirReinit)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d --realtime");
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        ksmps = 48
        kr = 1000
        instr 1
          kReinit chnget "reinit"
          kDone init 0
          if kReinit > 0 && kDone == 0 then
            kDone = 1
            reinit again
          endif
          again:
          chnset p4, "pass"
          rireturn
          chnset chnget:k("blocks") + 1, "blocks"
        endin
        instr 2
          xtratim 0.02
          kReinit chnget "reinit"
          kDone init 0
          if kReinit > 0 && kDone == 0 then
            kDone = 1
            reinit again
          endif
          again:
          chnset p4, "pass"
          rireturn
          chnset chnget:k("blocks") + 1, "blocks"
          chnset chnget:k("released") + release(), "released"
        endin
        instr 3
          if chnget:k("off") > 0 then
            turnoff2 1, 0, 0
            turnoff2 2, 0, 1
          endif
        endin
    )", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    csoundEventString(csound, "i3 0 -1", 0);
    const auto channel = [&](const char *name) {
        return static_cast<int>(csoundGetControlChannel(csound, name, nullptr));
    };
    // its end comes; it is turned off; it is turned off and has a release
    for (const char *note : {"i1 0 0.03", "i1 0 -1", "i2 0 -1"}) {
        const int number = note[1] - '0';
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        const auto waiting = [&] {
            return std::chrono::steady_clock::now() < deadline;
        };
        const auto active = [&] {
            const INSTRTXT *tp = csound->engineState.instrtxtp[number];
            return noteCount(tp->active);
        };
        for (const char *name : {"reinit", "off", "blocks", "released"})
            csoundSetControlChannel(csound, name, 0);
        csoundEventString(csound, note, 0);
        while (channel("blocks") < 3 && waiting())
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
        ASSERT_EQ(active(), 1) << note;
        csoundLockMutex(csound->init_pass_threadlock);
        csoundSetControlChannel(csound, "reinit", 1);
        for (int i = 0; i < 3; ++i)
            EXPECT_EQ(csoundPerformKsmps(csound), 0);
        const int blocks = channel("blocks");
        csoundSetControlChannel(csound, "off", note[5] == '-');
        for (int i = 0; i < 40; ++i)
            EXPECT_EQ(csoundPerformKsmps(csound), 0);
        EXPECT_EQ(channel("blocks"), blocks) << note;   // in reinit
        csoundUnlockMutex(csound->init_pass_threadlock);
        while (active() > 0 && waiting())
            ASSERT_EQ(csoundPerformKsmps(csound), 0);
        EXPECT_EQ(active(), 0) << note;
        if (number == 2)
            EXPECT_GT(channel("released"), 10);
        else
            EXPECT_LE(channel("blocks"), blocks + 1) << note;
    }
    csoundDestroy(csound);
}

TEST(PublicationTests, NotesEndDuringTheReinitOfAUdo)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -m0 -d --realtime");
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        ksmps = 48
        kr = 1000
        opcode restarted, 0, k
          kReinit xin
          kDone init 0
          if kReinit > 0 && kDone == 0 then
            kDone = 1
            reinit again
          endif
          again:
          iPass = 1
          rireturn
        endop
        instr 1
          restarted chnget:k("reinit")
          chnset chnget:k("blocks") + 1, "blocks"
        endin
    )", 0), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    INSTRTXT *udo = csound->opcodeInfo->ip;
    ASSERT_NE(udo, nullptr);
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    const auto waiting = [&] {
        return std::chrono::steady_clock::now() < deadline;
    };
    csoundEventString(csound, "i1 0 0.02", 0);
    while (csoundGetControlChannel(csound, "blocks", nullptr) < 3 && waiting())
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
    ASSERT_EQ(udo->active, 1);
    csoundLockMutex(csound->init_pass_threadlock);
    csoundSetControlChannel(csound, "reinit", 1);
    for (int i = 0; i < 40; ++i)
        EXPECT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(csound->engineState.instrtxtp[1]->active, 0);
    csoundUnlockMutex(csound->init_pass_threadlock);
    while (udo->active > 0 && waiting())
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(udo->active, 0);
    csoundDestroy(csound);
}

TEST_F(ApiMessageQueueTests, AsyncKillPreservesFractionalInstrumentNumber)
{
    ASSERT_EQ(csoundCompileOrc(csound, "instr 1\nendin\n", 0), CSOUND_SUCCESS);
    const cs_float fields[] = { FL(1.25), 0, -1 };
    csoundEvent(csound, CS_INSTR_EVENT, fields, 3, 0);
    ASSERT_EQ(csoundPerformKsmps(csound), CSOUND_SUCCESS);
    ASSERT_NE(csound->actanchor.nxtact, nullptr);
    ASSERT_EQ(csoundKillInstance(csound, FL(1.25), nullptr, 4, 0, 1),
              CSOUND_SUCCESS);
    message_dequeue(csound);
    EXPECT_EQ(csound->actanchor.nxtact, nullptr);
}

TEST_F(ApiMessageQueueTests, AsyncKillIgnoresTargetRemovedBeforeDrain)
{
    ASSERT_EQ(csoundCompileOrc(csound, "instr 1\nendin\n", 0), CSOUND_SUCCESS);
    const cs_float fields[] = { 1, 0, -1 };
    csoundEvent(csound, CS_INSTR_EVENT, fields, 3, 0);
    ASSERT_EQ(csoundPerformKsmps(csound), CSOUND_SUCCESS);
    ASSERT_NE(csound->actanchor.nxtact, nullptr);
    ASSERT_EQ(csoundKillInstance(csound, 1, nullptr, 0, 0, 1), CSOUND_SUCCESS);
    ASSERT_EQ(csoundKillInstance(csound, 1, nullptr, 0, 0, 0), CSOUND_SUCCESS);
    ASSERT_EQ(csound->actanchor.nxtact, nullptr);
    free_inactive_instances(csound);
    message_dequeue(csound);
    EXPECT_EQ(csound->actanchor.nxtact, nullptr);
    EXPECT_EQ(csound->engineState.instrtxtp[1]->active, 0);
}

TEST_F(ApiMessageQueueTests, BusyInitMutexDoesNotDelayOrderedTableCopies)
{
    void *initMutex = csoundCreateMutex(1);
    ASSERT_NE(initMutex, nullptr);
    csound->init_pass_threadlock = initMutex;
    csound->oparms->realtime = 1;
    std::thread holder([&] {
        csoundLockMutex(initMutex);
        std::unique_lock<std::mutex> lock(mutex);
        entered = true;
        changed.notify_all();
        changed.wait(lock, [&] { return released; });
        csoundUnlockMutex(initMutex);
    });
    {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&] { return entered; });
    }
    cs_float input[] = { 2, 3 };
    cs_float output = 0;
    csoundTableCopyIn(csound, 1, input, 1);
    csoundTableCopyOut(csound, 1, &output, 1);
    std::atomic<bool> finished{false};
    std::thread consumer([&] {
        message_dequeue(csound);
        finished.store(true);
        changed.notify_all();
    });
    bool returned;
    {
        std::unique_lock<std::mutex> lock(mutex);
        returned = changed.wait_for(lock, 1s, [&] { return finished.load(); });
        released = true;
    }
    if (returned)
        EXPECT_EQ(output, 2);
    changed.notify_all();
    holder.join();
    consumer.join();
    EXPECT_TRUE(returned);
    message_dequeue(csound);
    EXPECT_EQ(output, 2);
    csound->oparms->realtime = 0;
    csound->init_pass_threadlock = nullptr;
    csoundDestroyMutex(initMutex);
}

struct NestedMessage {
    int calls = 0;
    bool enqueue = true;
};
void enqueueFromMessage(CSOUND *csound, int32_t, const char *)
{
    auto *state = static_cast<NestedMessage *>(csoundGetHostData(csound));
    if (!state->enqueue)
        return;
    ++state->calls;
    const cs_float fields[] = { 1, 0, 1 };
    if (state->calls < 3)
        csoundEvent(csound, CS_INSTR_EVENT, fields, 3, 1);
}

TEST(ApiMessageQueueCallbackTests, NestedEnqueueWaitsForNextDrain)
{
    NestedMessage state;
    CSOUND *csound = csoundCreate(&state, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundSetMessageStringCallback(csound, enqueueFromMessage);
    const cs_float fields[] = { 1, 0, 1 };
    // An event before Start emits a message; its host callback queues another.
    csoundEvent(csound, CS_INSTR_EVENT, fields, 3, 1);
    for (int calls = 1; calls <= 3; ++calls) {
        message_dequeue(csound);
        EXPECT_EQ(state.calls, calls);
    }
    state.enqueue = false;
    csoundDestroy(csound);
}
} // namespace
#endif
