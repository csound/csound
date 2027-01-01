#define __BUILDING_LIBCSOUND
#include "csoundCore.h"
#include "gtest/gtest.h"
extern "C" {
#include "csound_orc.h"
#include "csound_orc_compile.h"
#include "inst_ops.h"
int32_t csoundKillInstance(CSOUND *, cs_float, char *, int32_t, int32_t, int32_t);
}
#include <string>
#include <initializer_list>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace {
class ActiveChainTests : public ::testing::Test {
protected:
    CSOUND *csound = nullptr;
    void SetUp() override
    {
        csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), 0);
    }
    void TearDown() override { if (csound) csoundDestroy(csound); }
    void start(const char *action, const char *condition = "kdone == 0")
    {
        const std::string source =
            "<CsoundSynthesizer>\n<CsInstruments>\n"
            "sr=48000\nksmps=64\nnchnls=1\n"
            "instr 1\nkdone init 0\nktrigger chnget \"trigger\"\nif " +
            std::string(condition) + " then\n" +
            std::string(action) + "\nkdone=1\nendif\nendin\n"
            "instr 2\nkcount init 0\nkcount += 1\nendin\n"
            "instr 3\nkcount init 0\nkcount += 1\n"
            "chnset kcount, \"cycles\"\nendin\n"
            "</CsInstruments>\n<CsScore>\n"
            "i1 0 1\ni2 0 1\ni3 0 1\ne\n"
            "</CsScore>\n</CsoundSynthesizer>\n";
        ASSERT_EQ(csoundCompileCSD(csound, source.c_str(), 1, 0), 0);
        ASSERT_EQ(csoundStart(csound), 0);
    }
};

class NoteChainTests : public ActiveChainTests {
protected:
    void SetUp() override
    {
        ActiveChainTests::SetUp();
        ASSERT_FALSE(HasFatalFailure());
        ASSERT_EQ(csoundCompileOrc(csound,
            "instr 1\nendin\ninstr 2\nendin\n", 0), CSOUND_SUCCESS);
        ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    }

    INSDS *note(cs_float p1, int order = 0, cs_float duration = 10)
    {
        INSDS *ip = nullptr;
        cs_float fields[] = {0, p1, 0, duration};
        EVTBLK event{};
        event.p = fields;
        event.pcnt = 3;
        event.opcod = 'i';
        event.p3orig = duration;
        event.pinstance = &ip;
        EXPECT_EQ(insert_new(csound, static_cast<int32_t>(p1), &event, order), 0);
        EXPECT_NE(ip, nullptr);
        return ip;
    }

    void expectChain(std::initializer_list<INSDS *> notes)
    {
        INSDS *prev = &csound->actanchor;
        for (auto *ip : notes) {
            ASSERT_NE(ip, nullptr);
            ASSERT_EQ(prev->nxtact, ip);
            EXPECT_EQ(ip->prvact, prev);
            EXPECT_TRUE(ip->actflg);
            prev = ip;
        }
        EXPECT_EQ(prev->nxtact, nullptr);
    }
};

TEST_F(NoteChainTests, AppendBypassesSortedInsertion)
{
    auto *last = note(2);
    auto *middle = note(FL(1.5));
    auto *first = note(FL(1.25));
    expectChain({first, middle, last});
    auto *tail = note(1, 1);
    expectChain({first, middle, last, tail});
}

TEST_F(NoteChainTests, PrependUpdatesEmptyAndNonemptyHead)
{
    auto *first = note(1, 2);
    expectChain({first});
    auto *head = note(2, 2);
    expectChain({head, first});
    xturnoff_now(csound, head);
    expectChain({first});
}

TEST_F(NoteChainTests, SynchronousKillVisitsAllMatchesAcrossGap)
{
    note(1);
    auto *gap = note(2);
    note(FL(1.25), 1);
    ASSERT_EQ(csoundKillInstance(csound, 1, nullptr, 0, 0, 0), CSOUND_SUCCESS);
    expectChain({gap});
    EXPECT_EQ(csound->engineState.instrtxtp[1]->active, 0);
}

TEST_F(NoteChainTests, QueuedKillAppliesBothFiltersAfterGap)
{
    auto *finite = note(FL(1.25));
    auto *gap = note(2);
    auto *other = note(FL(1.5), 1, -1);
    auto *target = note(FL(1.25), 1, -1);
    ASSERT_EQ(csoundKillInstance(csound, FL(1.25), nullptr, 4 | 8, 0, 1), 0);
    expectChain({finite, gap, other, target});
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    expectChain({finite, gap, other});
}

TEST_F(NoteChainTests, QueuedKillVisitsMatchesBeforeSplicedTarget)
{
    auto *target = note(FL(1.25));
    auto *other = note(FL(1.75));
    auto *gap = note(2);
    ASSERT_NE(target, nullptr);
    ASSERT_NE(gap, nullptr);
    ASSERT_EQ(csoundKillInstance(csound, 1, nullptr, 0, 0, 1), CSOUND_SUCCESS);

    // Splice the captured note past the other matching note before the drain.
    link_active_after(csound, target, gap);
    expectChain({other, gap, target});
    ASSERT_EQ(csoundPerformKsmps(csound), CSOUND_SUCCESS);
    expectChain({gap});
}

class QueuedKillTests : public NoteChainTests,
                        public ::testing::WithParamInterface<cs_float> {};

TEST_P(QueuedKillTests, IgnoresReusedSlotAcrossGap)
{
    auto *first = note(FL(1.25));
    auto *gap = note(2);
    auto *last = note(FL(1.75), 1);
    ASSERT_NE(first, nullptr);
    ASSERT_EQ(csoundKillInstance(csound, 1, nullptr, 0, 0, 1), CSOUND_SUCCESS);

    // Reuse the slot before the queue drains, with either the same or a new p1.
    xturnoff_now(csound, first);
    auto *replacement = note(GetParam());
    ASSERT_EQ(replacement, first);
    expectChain({replacement, gap, last});
    ASSERT_EQ(csoundPerformKsmps(csound), CSOUND_SUCCESS);
    expectChain({replacement, gap, last});

    // A fresh request must still reach both voices across the gap.
    ASSERT_EQ(csoundKillInstance(csound, 1, nullptr, 0, 0, 1), CSOUND_SUCCESS);
    ASSERT_EQ(csoundPerformKsmps(csound), CSOUND_SUCCESS);
    expectChain({gap});
}

INSTANTIATE_TEST_SUITE_P(SameOrDifferentP1, QueuedKillTests,
                         ::testing::Values(FL(1.25), FL(1.50)));

TEST_F(NoteChainTests, ReusedSlotGetsANewAgeEvenWithinOneControlPeriod)
{
    auto *slot = note(1);
    auto *older = note(FL(1.5));
    xturnoff_now(csound, slot);
    ASSERT_EQ(note(FL(1.25)), slot);
    expectChain({slot, older});
    ASSERT_EQ(csoundKillInstance(csound, 1, nullptr, 2, 0, 0), 0);
    expectChain({older});
}

TEST_F(NoteChainTests, AllowReleaseSkipsReleasingNotesAcrossGap)
{
    auto *first = note(1);
    auto *gap = note(2);
    auto *last = note(FL(1.25), 1);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(last, nullptr);
    first->xtratim = last->xtratim = 10;
    xturnoff(csound, first);
    ASSERT_TRUE(first->relesing);
    ASSERT_EQ(csoundKillInstance(csound, 1, nullptr, 1, 1, 0), 0);
    expectChain({first, gap, last});
    EXPECT_TRUE(last->relesing);
    EXPECT_EQ(csound->engineState.instrtxtp[1]->pending_release, 2);
    ASSERT_EQ(csoundKillInstance(csound, 1, nullptr, 0, 0, 0), 0);
    expectChain({gap});
    EXPECT_EQ(csound->engineState.instrtxtp[1]->pending_release, 0);
}

TEST_F(NoteChainTests, MaxallocSkipsPlayButExplicitKillCanStopIt)
{
    ASSERT_EQ(csoundCompileOrc(csound,
        "instr 3\nref:InstrDef init 1\nvoice:Instr = play(ref)\nendin\n", 0), 0);
    auto *tp = csound->engineState.instrtxtp[1];
    tp->maxalloc = 1;
    tp->turnoff_mode = 2;
    note(FL(1.25));
    auto *owner = note(3);
    ASSERT_NE(owner, nullptr);
    auto *played = owner->nxtact;
    ASSERT_NE(played, nullptr);
    ASSERT_FALSE(played->linked);
    auto *replacement = note(FL(1.5));
    expectChain({replacement, owner, played});
    EXPECT_EQ(tp->active, 1);
    ASSERT_EQ(csoundKillInstance(csound, 1, nullptr, 0, 0, 0), 0);
    expectChain({owner});
    EXPECT_EQ(tp->active, 0);
}

TEST_F(NoteChainTests, LiveAndReuseListsStaySeparateAcrossMiddleRemoval)
{
    auto *tp = csound->engineState.instrtxtp[1];
    auto *def = reinterpret_cast<COMPILED_INSTR *>(tp);
    auto *oldest = note(FL(1.25), 0, -1);
    auto *middle = note(FL(1.5), 0, -1);
    auto *newest = note(FL(1.75), 0, -1);
    xturnoff_now(csound, middle);
    ASSERT_EQ(tp->act_instance, middle);
    EXPECT_EQ(middle->nxtinactive, nullptr);
    EXPECT_EQ(find_held_instance(csound, tp, 1, FL(1.25), nullptr), oldest);
    EXPECT_EQ(find_held_instance(csound, tp, 1, FL(1.75), nullptr), newest);

    xturnoff_now(csound, newest);
    ASSERT_EQ(tp->act_instance, newest);
    EXPECT_EQ(newest->nxtinactive, middle);
    EXPECT_EQ(def->live_instances, oldest);
    ASSERT_EQ(note(FL(1.875), 0, -1), newest);
    EXPECT_EQ(tp->act_instance, middle);
    EXPECT_EQ(find_held_instance(csound, tp, 1, FL(1.25), nullptr), oldest);
    xturnoff_now(csound, oldest);
    xturnoff_now(csound, newest);
    EXPECT_EQ(def->live_instances, nullptr);
}

TEST_F(ActiveChainTests, HeldLookupKeepsAllocationOrderAcrossMidiReuse)
{
    ASSERT_EQ(csoundCompileOrc(csound, "instr 1\nendin\n", 0), 0);
    ASSERT_EQ(csoundStart(csound), 0);
    auto *tp = csound->engineState.instrtxtp[1];
    auto *def = reinterpret_cast<COMPILED_INSTR *>(tp);
    MCHNBLK channel{};
    MEVENT note{};
    note.dat2 = 100;
    auto startKey = [&](int key) {
        note.dat1 = key;
        EXPECT_EQ(insert_midi_event(csound, 1, &channel, &note), 0);
        return channel.kinsptr[key];
    };
    auto *first = startKey(60);
    auto *second = startKey(61);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    EXPECT_EQ(def->live_instances, second);
    EXPECT_EQ(find_held_instance(csound, tp, 1, 1, nullptr), first);
    xturnoff_now(csound, first);
    EXPECT_EQ(find_held_instance(csound, tp, 1, 1, nullptr), second);
    ASSERT_EQ(startKey(62), first);
    EXPECT_EQ(find_held_instance(csound, tp, 1, 1, nullptr), first);
    xturnoff_now(csound, first);
    xturnoff_now(csound, second);
    EXPECT_EQ(def->live_instances, nullptr);
    EXPECT_EQ(tp->instance, first);
    EXPECT_EQ(tp->lst_instance, second);
}

TEST_F(ActiveChainTests, PausedHeldNoteSurvivesReclamationAndRedefinition)
{
    ASSERT_EQ(csoundCompileOrc(csound, "prealloc 1, 16\ninstr 1\nendin\n", 0), 0);
    ASSERT_EQ(csoundStart(csound), 0);
    auto *original = csound->engineState.instrtxtp[1];
    auto *def = reinterpret_cast<COMPILED_INSTR *>(original);
    ASSERT_NE(original->instance, nullptr);
    EXPECT_EQ(def->live_instances, nullptr);
    csoundEventString(csound, "i 1 0 -1", 0);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    INSDS *held = def->live_instances;
    ASSERT_NE(held, nullptr);
    ATOMIC_SET8(held->actflg, 0);
    EXPECT_EQ(find_held_instance(csound, original, 1, 1, nullptr), nullptr);
    ASSERT_FALSE(instance_is_reclaimable(csound, held));
    free_inactive_instances(csound);
    ASSERT_EQ(original->instance, held);
    EXPECT_EQ(original->act_instance, nullptr);
    ASSERT_EQ(csoundCompileOrc(csound, "instr 1\nkval init 1\nendin\n", 0), 0);
    auto *replacement = csound->engineState.instrtxtp[1];
    ASSERT_NE(original, replacement);
    ATOMIC_SET8(held->actflg, 1);
    EXPECT_EQ(find_held_instance(csound, original, 1, 1, nullptr), held);
    EXPECT_EQ(find_held_instance(csound, replacement, 1, 1, nullptr), nullptr);
    xturnoff_now(csound, held);
    EXPECT_EQ(def->live_instances, nullptr);
    EXPECT_EQ(replacement->act_instance, nullptr);
}

TEST_F(ActiveChainTests, SubinstrumentStaysLinkedOnceAcrossParentTie)
{
    ASSERT_EQ(csoundCompileOrc(csound,
        "instr 1\naChild subinstr 2\nendin\n"
        "instr 2\naZero init 0\nout aZero\nendin\n", 0), 0);
    ASSERT_EQ(csoundStart(csound), 0);
    auto *tp = csound->engineState.instrtxtp[2];
    csoundEventString(csound, "i 1 0 -1", 0);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    ASSERT_NE(csound->actanchor.nxtact, nullptr);
    ASSERT_EQ(csound->actanchor.nxtact->nxtact, nullptr);
    auto *child = find_held_instance(csound, tp, 2, 2, nullptr);
    ASSERT_NE(child, nullptr);
    csoundEventString(csound, "i 1 0 -1", 0);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    xturnoff_now(csound, csound->actanchor.nxtact);
    EXPECT_EQ(reinterpret_cast<COMPILED_INSTR *>(tp)->live_instances, nullptr);
    EXPECT_EQ(tp->act_instance, child);
}

TEST_F(ActiveChainTests, RealtimeTurnoffPollDefersWhileInstanceListIsBusy)
{
#if !CSOUND_SPINLOCK_AVAILABLE || \
    (!defined(MSVC) && !defined(HAVE_ATOMIC_BUILTIN))
    GTEST_SKIP() << "Realtime mode requires native spinlocks and atomics";
#endif
    ASSERT_EQ(csoundSetOption(csound, "--realtime"), 0);
    ASSERT_EQ(csoundCompileOrc(csound, "instr 1\nendin\n", 0), 0);
    ASSERT_EQ(csoundStart(csound), 0);
    ASSERT_TRUE(csound->realtime_locks_initialized);
    auto *tp = csound->engineState.instrtxtp[1];
    int32_t defer = 0;
    csoundSpinLock(&csound->instance_spinlock);
    INSDS *match = find_held_instance(csound, tp, 0, 1, &defer);
    csoundSpinUnLock(&csound->instance_spinlock);
    EXPECT_EQ(match, nullptr);
    EXPECT_TRUE(defer);
    EXPECT_EQ(find_held_instance(csound, tp, 0, 1, &defer), nullptr);
    EXPECT_FALSE(defer);
}

TEST_F(ActiveChainTests, TurningOffNextInstanceKeepsItsSuccessor)
{
    start("turnoff2 2, 0, 0");
    ASSERT_FALSE(HasFatalFailure());
    for (int cycle = 1; cycle <= 3; ++cycle) {
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
        int error = 0;
        EXPECT_EQ(csoundGetControlChannel(csound, "cycles", &error), cycle);
        EXPECT_EQ(error, 0);
    }
}

TEST_F(ActiveChainTests, TurningOffCurrentAndNextKeepsLaterInstances)
{
    start("turnoff2 2, 0, 0\nturnoff");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    int error = 0;
    EXPECT_EQ(csoundGetControlChannel(csound, "cycles", &error), 1);
    EXPECT_EQ(error, 0);
}


class SpliceChainTests : public ActiveChainTests {
protected:
    void checkSplice(const char *call, std::initializer_list<int32_t> order)
    {
        const std::string source =
            "<CsoundSynthesizer>\n<CsInstruments>\n"
            "sr=48000\nksmps=64\nnchnls=1\n"
            "instr 1\nfirst@global:Instr = this\nendin\n"
            "instr 2\nsecond@global:Instr = this\nendin\n"
            "instr 3\nthird@global:Instr = this\nendin\n"
            "instr 4\nresult:i = " + std::string(call) + "\nendin\n"
            "</CsInstruments>\n<CsScore>\n"
            "i1 0 1\ni2 0 1\ni3 0 1\ni4 0 1\ne\n"
            "</CsScore>\n</CsoundSynthesizer>\n";
        ASSERT_EQ(csoundCompileCSD(csound, source.c_str(), 1, 0), 0);
        ASSERT_EQ(csoundStart(csound), 0);
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
        INSDS *previous = &csound->actanchor;
        INSDS *current = previous->nxtact;
        for (int32_t insno : order) {
            EXPECT_NE(current, nullptr);
            if (current == nullptr)
                break;
            EXPECT_EQ(current->insno, insno);
            EXPECT_EQ(current->prvact, previous);
            // Repair after checking so a bad backlink cannot trap cleanup.
            current->prvact = previous;
            previous = current;
            current = current->nxtact;
        }
        EXPECT_EQ(current, nullptr);
    }
};

TEST_F(SpliceChainTests, SplicingBeforeRepairsBothDirections)
{
    checkSplice("splice(third, first, 0)", {3, 1, 2, 4});
}

TEST_F(SpliceChainTests, SplicingAfterRepairsBothDirections)
{
    checkSplice("splice(first, second, 1)", {2, 1, 3, 4});
}

class SpliceTargetTests : public ActiveChainTests,
                          public ::testing::WithParamInterface<int> {
protected:
    INSDS nodes[3] = {};
    INSDS detached = {};

    void SetUp() override
    {
        ActiveChainTests::SetUp();
        ASSERT_FALSE(HasFatalFailure());
        INSDS *previous = &csound->actanchor;
        for (int i = 0; i < 3; ++i) {
            nodes[i].insno = i + 1;
            nodes[i].prvact = previous;
            previous->nxtact = &nodes[i];
            previous = &nodes[i];
        }
    }

    void TearDown() override
    {
        // These test instances are not engine allocations.
        if (csound != nullptr)
            csound->actanchor.nxtact = nullptr;
        ActiveChainTests::TearDown();
    }

    void splice(INSDS *source, INSDS *target, int expected)
    {
        INSTANCEREF input = {source, 0}, next = {target, 0};
        cs_float result = 1, mode = GetParam();
        SPLICE_INSTR opcode = {};
        opcode.out = &result;
        opcode.in = &input;
        opcode.nxt = &next;
        opcode.mode = &mode;
        EXPECT_EQ(splice_instance(csound, &opcode), CSOUND_SUCCESS);
        EXPECT_EQ(result, expected);
    }

    void expectUnchanged()
    {
        INSDS *previous = &csound->actanchor;
        for (INSDS &node : nodes) {
            EXPECT_EQ(previous->nxtact, &node);
            EXPECT_EQ(node.prvact, previous);
            previous = &node;
        }
        EXPECT_EQ(previous->nxtact, nullptr);
    }
};

TEST_P(SpliceTargetTests, MissingTargetKeepsBothDirections)
{
    splice(&nodes[1], &detached, CSOUND_ERROR);
    expectUnchanged();
    EXPECT_EQ(detached.prvact, nullptr);
    EXPECT_EQ(detached.nxtact, nullptr);
}

TEST_P(SpliceTargetTests, SelfSpliceLeavesOrderUnchanged)
{
    splice(&nodes[1], &nodes[1], CSOUND_SUCCESS);
    expectUnchanged();
}

TEST_P(SpliceTargetTests, AdjacentSpliceLeavesOrderUnchanged)
{
    splice(&nodes[GetParam()], &nodes[1 - GetParam()], CSOUND_SUCCESS);
    expectUnchanged();
}

TEST_P(SpliceTargetTests, DetachedSelfSpliceFailsWithoutJoiningChain)
{
    splice(&detached, &detached, CSOUND_ERROR);
    expectUnchanged();
    EXPECT_EQ(detached.prvact, nullptr);
    EXPECT_EQ(detached.nxtact, nullptr);
}

INSTANTIATE_TEST_SUITE_P(BeforeAndAfter, SpliceTargetTests,
                         ::testing::Values(0, 1));

#if defined(CSOUND_TEST_PTHREADS)
struct RenderGate {
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false;
    bool released = false;
};

int32_t holdRender(CSOUND *csound, void *)
{
    auto *gate = static_cast<RenderGate *>(csoundGetHostData(csound));
    std::unique_lock<std::mutex> lock(gate->mutex);
    gate->entered = true;
    gate->changed.notify_all();
    return gate->changed.wait_for(lock, std::chrono::seconds(2),
                                  [&] { return gate->released; })
        ? CSOUND_SUCCESS : CSOUND_ERROR;
}

TEST_F(ActiveChainTests, RetiredSuccessorCannotBeReusedDuringRender)
{
#if !CSOUND_SPINLOCK_AVAILABLE || \
    (!defined(MSVC) && !defined(HAVE_ATOMIC_BUILTIN))
    GTEST_SKIP() << "Realtime mode requires native spinlocks and atomics";
#endif
    using namespace std::chrono_literals;
    RenderGate gate;
    csoundSetHostData(csound, &gate);
    ASSERT_EQ(csoundSetOption(csound, "--realtime"), 0);
    ASSERT_EQ(csoundAppendOpcode(csound, "test_hold_render", sizeof(OPDS),
                                0, "", "", nullptr, holdRender, nullptr), 0);
    start("turnoff2 2, 0, 0\ntest_hold_render",
          "kdone == 0 && ktrigger > 0");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (alloc_queue_has_pending(csound) &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(1ms);
    ASSERT_FALSE(alloc_queue_has_pending(csound));

    INSDS *retired = csound->actanchor.nxtact;
    while (retired != nullptr && retired->insno != 2)
        retired = retired->nxtact;
    ASSERT_NE(retired, nullptr);
    INSTRTXT *instrument = retired->instr;
    csoundSetControlChannel(csound, "trigger", 1);
    int result = CSOUND_ERROR;
    std::thread renderer([&] { result = csoundPerformKsmps(csound); });
    bool paused;
    {
        std::unique_lock<std::mutex> lock(gate.mutex);
        paused = gate.changed.wait_for(lock, 2s, [&] { return gate.entered; });
    }
    INSDS *fresh = nullptr;
    if (paused) {
        EXPECT_EQ(retired->actflg, 0);
        // Use the same free-list admission as the init worker. A render
        // callback still has this retired successor in its local traversal.
        fresh = allocate_or_take_instance(csound, instrument, 2);
        EXPECT_NE(fresh, nullptr);
        EXPECT_NE(fresh, retired);
    }
    {
        std::lock_guard<std::mutex> lock(gate.mutex);
        gate.released = true;
    }
    gate.changed.notify_all();
    renderer.join();
    EXPECT_TRUE(paused);
    EXPECT_EQ(result, 0);
    if (fresh != nullptr && fresh != retired) {
        INSDS *reused = allocate_or_take_instance(csound, instrument, 2);
        EXPECT_EQ(reused, retired);
        if (reused != nullptr)
            recycle_inactive_instance(csound, reused);
    }
    if (fresh != nullptr)
        recycle_inactive_instance(csound, fresh);
    csoundSetHostData(csound, nullptr);
}
#endif

struct NestedEntry {
    int32_t result = CSOUND_SUCCESS;
    long during = 0;
};

int32_t nestedPerformance(CSOUND *csound, void *)
{
    auto *entry = static_cast<NestedEntry *>(csoundGetHostData(csound));
    entry->during = ATOMIC_GET(csound->performance_epoch);
    entry->result = csoundPerformKsmps(csound);
    return CSOUND_SUCCESS;
}

int32_t exitPerformance(CSOUND *csound, void *)
{
    csoundLongJmp(csound, 1);
    return CSOUND_ERROR;
}

TEST_F(ActiveChainTests, NestedPerformanceCannotCloseTheOuterInterval)
{
    NestedEntry entry;
    csoundSetHostData(csound, &entry);
    ASSERT_EQ(csoundAppendOpcode(csound, "test_nested_performance", sizeof(OPDS),
                                0, "", "", nullptr, nestedPerformance, nullptr), 0);
    start("test_nested_performance");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(entry.during & 1L, 1);
    EXPECT_EQ(entry.result, CSOUND_ERROR);
    EXPECT_EQ(ATOMIC_GET(csound->performance_epoch), entry.during + 1);
    EXPECT_EQ(csound->global_kcounter, 1);
    csoundSetHostData(csound, nullptr);
}

TEST_F(ActiveChainTests, LongJumpClosesTheRenderInterval)
{
    ASSERT_EQ(csoundAppendOpcode(csound, "test_exit_performance", sizeof(OPDS),
                                0, "", "", nullptr, exitPerformance, nullptr), 0);
    start("test_exit_performance");
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_NE(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(ATOMIC_GET(csound->performance_epoch) & 1L, 0);
    csoundReset(csound);
    EXPECT_EQ(ATOMIC_GET(csound->performance_epoch), 0);
}
} // namespace
