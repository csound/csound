#define __BUILDING_LIBCSOUND
#include "csoundCore.h"
#include "goto_ops.h"
#include "udo.h"
#include "gtest/gtest.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C" void xturnoff_instance(CSOUND *, cs_float, int32_t, INSDS *,
                                  int32_t, int32_t);
extern "C" void message_dequeue(CSOUND *);
extern "C" int32_t csoundKillInstance(CSOUND *, cs_float, char *, int32_t,
                                      int32_t, int32_t);
extern "C" int32_t turnoff2k(CSOUND *, void *);

namespace {

std::vector<INSDS *> collectActanchor(CSOUND *csound)
{
    std::vector<INSDS *> nodes;
    INSDS *ip = csound->actanchor.nxtact;
    size_t steps = 0;
    while (ip != nullptr) {
        EXPECT_LT(steps, 1000u);
        if (steps >= 1000u)
            break;
        nodes.push_back(ip);
        ip = ip->nxtact;
        ++steps;
    }
    return nodes;
}

void expectChainConsistent(CSOUND *csound)
{
    INSDS *prev = &csound->actanchor;
    INSDS *ip = csound->actanchor.nxtact;
    size_t steps = 0;
    while (ip != nullptr) {
        ASSERT_LT(steps, 1000u) << "cycle or runaway on actanchor";
        EXPECT_EQ(ip->prvact, prev) << "broken prvact link on actanchor";
        prev = ip;
        ip = ip->nxtact;
        ++steps;
    }
}

bool isOnActanchor(CSOUND *csound, const INSDS *node)
{
    std::vector<INSDS *> nodes = collectActanchor(csound);
    return std::find(nodes.begin(), nodes.end(), node) != nodes.end();
}

std::vector<int32_t> actanchorInsnos(CSOUND *csound)
{
    std::vector<int32_t> out;
    for (INSDS *ip : collectActanchor(csound))
        out.push_back(static_cast<int32_t>(ip->insno));
    return out;
}

std::vector<cs_float> activeP1s(CSOUND *csound, int32_t insno)
{
    std::vector<cs_float> out;
    for (INSDS *ip : collectActanchor(csound)) {
        if (static_cast<int32_t>(ip->insno) == insno && ip->actflg != 0)
            out.push_back(ip->p1.value);
    }
    std::sort(out.begin(), out.end());
    return out;
}

void relinkActanchor(CSOUND *csound, const std::vector<INSDS *> &order)
{
    std::vector<INSDS *> current = collectActanchor(csound);
    ASSERT_EQ(current.size(), order.size());
    INSDS *prev = &csound->actanchor;
    for (size_t i = 0; i < order.size(); ++i) {
        order[i]->prvact = prev;
        prev->nxtact = order[i];
        prev = order[i];
    }
    if (!order.empty())
        order.back()->nxtact = nullptr;
    else
        csound->actanchor.nxtact = nullptr;
    expectChainConsistent(csound);
}

class ActiveLookupTests : public ::testing::Test {
protected:
    CSOUND *csound = nullptr;

    void SetUp() override
    {
        csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        csoundSetOption(csound, "-n -d -m0");
    }

    void TearDown() override
    {
        if (csound != nullptr) {
            csoundDestroyMessageBuffer(csound);
            csoundDestroy(csound);
        }
    }

    void compileOrchestra(const std::string &orc)
    {
        const std::string csd =
            "<CsoundSynthesizer>\n<CsInstruments>\n"
            "sr = 48000\nksmps = 64\nnchnls = 1\n0dbfs = 1\n" +
            orc +
            "\n</CsInstruments>\n<CsScore>\n</CsScore>\n</CsoundSynthesizer>\n";
        ASSERT_EQ(csoundCompileCSD(csound, csd.c_str(), 1, 0), CSOUND_SUCCESS);
        ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
        ASSERT_EQ(csound->oparms->realtime, 0);
    }

    // csoundEventString appends to the line-event buffer; sense_line then
    // creates an RT EVTNODE via insert_event_at_sample which sensevents
    // dispatches on a subsequent pass. Four ksmps settle both stages.
    void sendScore(const std::string &line)
    {
        csoundEventString(csound, line.c_str(), 0);
        for (int32_t i = 0; i < 4; ++i)
            (void)csoundPerformKsmps(csound);
    }

    void pump(int32_t count)
    {
        for (int32_t i = 0; i < count; ++i)
            (void)csoundPerformKsmps(csound);
    }

    INSDS *findNode(int32_t insno, cs_float p1)
    {
        for (INSDS *ip : collectActanchor(csound)) {
            if (static_cast<int32_t>(ip->insno) == insno && ip->actflg != 0 &&
                ip->p1.value == p1)
                return ip;
        }
        return nullptr;
    }

    INSDS *insertNote(int32_t insno, cs_float p1, cs_float p3 = FL(-1.0),
                      cs_float p4 = FL(0.0))
    {
        cs_float pfields[64];
        std::fill(pfields, pfields + 64, FL(0.0));
        pfields[1] = p1;
        pfields[2] = FL(0.0);
        pfields[3] = p3;
        pfields[4] = p4;
        EVTBLK evt{};
        evt.opcod = 'i';
        evt.p = pfields;
        evt.pcnt = 8;
        evt.p2orig = FL(0.0);
        evt.p3orig = p3;
        evt.strarg = nullptr;
        evt.pinstance = nullptr;
        int32_t ret = insert_event(csound, insno, &evt);
        EXPECT_EQ(ret, 0);
        return findNode(insno, p1);
    }

    cs_float channelValue(const char *name)
    {
        int32_t err = 0;
        cs_float value = csoundGetControlChannel(csound, name, &err);
        EXPECT_EQ(err, 0);
        return value;
    }

    // Builds [1(p1=1.0), 2(p1=2.0), 1(p1=1.5), 1(p1=1.75, finite)] plus instr 99
    void setupMixedTurnoffChain(bool withFinite = true)
    {
        compileOrchestra(R"ORC(
instr 1
endin
instr 2
endin
instr 99
  kP1 chnget "t2p1"
  kMode chnget "t2mode"
  turnoff2 kP1, kMode, 0
endin
)ORC");
        INSDS *n1a = insertNote(1, FL(1.0));
        INSDS *n2 = insertNote(2, FL(2.0));
        INSDS *n1b = insertNote(1, FL(1.5));
        INSDS *n1c = insertNote(1, FL(1.75), withFinite ? FL(10.0) : FL(-1.0));
        ASSERT_NE(n1a, nullptr);
        ASSERT_NE(n2, nullptr);
        ASSERT_NE(n1b, nullptr);
        ASSERT_NE(n1c, nullptr);
        relinkActanchor(csound, {n1a, n2, n1b, n1c});
        EXPECT_EQ(actanchorInsnos(csound),
                  (std::vector<int32_t>{1, 2, 1, 1}));
    }

    void runTurnoff2(cs_float p1, cs_float mode)
    {
        csoundSetControlChannel(csound, "t2p1", p1);
        csoundSetControlChannel(csound, "t2mode", mode);
        ASSERT_NE(insertNote(99, FL(99.0)), nullptr);
        ASSERT_EQ(actanchorInsnos(csound),
                  (std::vector<int32_t>{1, 2, 1, 1, 99}));
        ASSERT_EQ(csoundPerformKsmps(csound), CSOUND_SUCCESS);
        EXPECT_EQ(activeP1s(csound, 99), (std::vector<cs_float>{FL(99.0)}));
        expectChainConsistent(csound);
    }
};

TEST_F(ActiveLookupTests, PreallocAndBurstPoolTieAndTurnoff)
{
    compileOrchestra(R"ORC(
prealloc 1, 1536
instr 1
  chnset p4, "lastP4"
endin
)ORC");
    ASSERT_EQ(csound->actanchor.nxtact, nullptr);

    // Keep p1 in [1, 2) with exact binary fractions (k/1024) so i -p1 maps
    // back to insno == 1 and strtod parses the printed value exactly.
    for (int32_t i = 1; i <= 64; ++i) {
        INSDS *ip = insertNote(1, FL(1.0) + FL(i) / FL(1024.0), FL(-1.0),
                               FL(100.0));
        ASSERT_NE(ip, nullptr);
    }
    ASSERT_EQ(activeP1s(csound, 1).size(), 64u);

    const cs_float target = FL(1.0) + FL(17.0) / FL(1024.0);
    INSDS *held = findNode(1, target);
    ASSERT_NE(held, nullptr);

    // Tying reuses the held node in place rather than taking a pool slot.
    INSDS *tied = insertNote(1, target, FL(-1.0), FL(222.0));
    EXPECT_EQ(tied, held);
    EXPECT_TRUE(isOnActanchor(csound, held));
    EXPECT_EQ(activeP1s(csound, 1).size(), 64u);
    EXPECT_EQ(channelValue("lastP4"), 222.0);

    // Negative p1 turns off only the matching held note.
    char line[64];
    std::snprintf(line, sizeof(line), "i -%.10f 0 1\n",
                  target);
    sendScore(line);
    std::vector<cs_float> remaining = activeP1s(csound, 1);
    ASSERT_EQ(remaining.size(), 63u);
    EXPECT_EQ(std::count(remaining.begin(), remaining.end(),
                         target), 0);
    expectChainConsistent(csound);

    // Turning off an untriggered p1 leaves every active note alone.
    sendScore("i -1.5 0 1\n");
    pump(1);
    EXPECT_EQ(activeP1s(csound, 1), remaining);
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, FractionalAndNamedP1)
{
    compileOrchestra(R"ORC(
instr 1
endin
instr 2
endin
instr Foo
endin
)ORC");

    sendScore("i 1.25 0 -1\n");
    ASSERT_NE(findNode(1, FL(1.25)), nullptr);
    sendScore("i 1.25 0 -1\n");
    EXPECT_EQ(activeP1s(csound, 1), (std::vector<cs_float>{1.25}));

    sendScore("i 2 0 -1\n");
    ASSERT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
    sendScore("i -1.25 0 1\n");
    pump(1);
    EXPECT_EQ(activeP1s(csound, 1).size(), 0u);
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));

    sendScore("i \"Foo\" 0 -1\n");
    INSDS *fooNode = nullptr;
    for (INSDS *ip : collectActanchor(csound)) {
        if (static_cast<int32_t>(ip->insno) != 2 && ip->actflg != 0)
            fooNode = ip;
    }
    ASSERT_NE(fooNode, nullptr);

    sendScore("d \"Foo\" 0 0\n");
    pump(1);
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
    EXPECT_FALSE(isOnActanchor(csound, fooNode));
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, UnsortedActanchorStillFound)
{
    compileOrchestra("instr 1\n  chnset p4, \"lastP4\"\nendin\ninstr 2\nendin\n");
    INSDS *firstOne = insertNote(1, FL(1.0), FL(-1.0), FL(111.0));
    INSDS *two = insertNote(2, FL(2.0));
    INSDS *trailingOne = insertNote(1, FL(1.5), FL(-1.0), FL(111.0));
    ASSERT_NE(firstOne, nullptr);
    ASSERT_NE(two, nullptr);
    ASSERT_NE(trailingOne, nullptr);

    relinkActanchor(csound, {firstOne, two, trailingOne});
    EXPECT_EQ(actanchorInsnos(csound), (std::vector<int32_t>{1, 2, 1}));
    EXPECT_EQ(find_held_instance(csound, 1, FL(1.5), nullptr), trailingOne);

    // Tie reaches a held note located past an insno == 2 node.
    sendScore("i 1.5 0 -1 333\n");
    EXPECT_EQ(channelValue("lastP4"), 333.0);
    EXPECT_EQ(activeP1s(csound, 1),
              (std::vector<cs_float>{1.0, 1.5}));

    // i -p1 turns off the matching trailing note and leaves the others.
    sendScore("i -1.5 0 1\n");
    pump(1);
    EXPECT_EQ(activeP1s(csound, 1), (std::vector<cs_float>{1.0}));
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, SubinstrNotTurnedOffExternally)
{
    compileOrchestra(R"ORC(
instr 1
  aOut subinstr 2
endin
instr 2
endin
)ORC");
    sendScore("i 1 0 -1\n");
    INSDS *parent = findNode(1, FL(1.0));
    ASSERT_NE(parent, nullptr);
    SUBINST *sub = static_cast<SUBINST *>(parent->subins_deact);
    ASSERT_NE(sub, nullptr);
    INSDS *inner = sub->ip;
    ASSERT_NE(inner, nullptr);
    ASSERT_NE(inner->actflg, 0);
    ASSERT_FALSE(isOnActanchor(csound, inner));

    // The inner instance is on instrtxtp[2]->instance, so legacy tp->instance
    // lookup did reach it; the actanchor scan must not.
    bool onInstrInstanceList = false;
    for (INSDS *ip = csound->engineState.instrtxtp[2]->instance; ip != nullptr;
         ip = ip->nxtinstance) {
        if (ip == inner)
            onInstrInstanceList = true;
    }
    ASSERT_TRUE(onInstrInstanceList);

    sendScore("i -2 0 1\n");
    pump(2);
    EXPECT_NE(inner->actflg, 0);

    // Turning off the parent still tears down its subinstr instances.
    sendScore("i -1 0 1\n");
    pump(3);
    EXPECT_EQ(activeP1s(csound, 1).size(), 0u);
    EXPECT_EQ(inner->actflg, 0);
}

TEST_F(ActiveLookupTests, PlayInstanceTieAndTurnoff)
{
    compileOrchestra(R"ORC(
instr 1
  chnset p4, "lastP4"
endin
instr PlayIt
  ref:InstrDef init 1
  myInst@global:Instr = play(ref)
endin
)ORC");
    sendScore("i \"PlayIt\" 0 1\n");
    INSDS *played = findNode(1, FL(1.0));
    ASSERT_NE(played, nullptr);
    EXPECT_LT(played->offtim, 0.0);
    EXPECT_EQ(played->linked, 0);
    EXPECT_TRUE(isOnActanchor(csound, played));

    // i 1 ties the play instance in place instead of allocating a second note.
    sendScore("i 1 0 -1 555\n");
    EXPECT_EQ(activeP1s(csound, 1), (std::vector<cs_float>{1.0}));
    EXPECT_TRUE(isOnActanchor(csound, played));
    EXPECT_EQ(channelValue("lastP4"), 555.0);

    // i -1 turns off the play instance and detaches it from actanchor.
    sendScore("i -1 0 1\n");
    pump(1);
    EXPECT_EQ(activeP1s(csound, 1).size(), 0u);
    EXPECT_FALSE(isOnActanchor(csound, played));
    expectChainConsistent(csound);
    EXPECT_EQ(csound->engineState.instrtxtp[1]->active, 0);
}

TEST_F(ActiveLookupTests, PlayInstanceActiveCountAccounting)
{
    compileOrchestra(R"ORC(
instr 1
endin
instr PlayIt
  ref:InstrDef init 1
  myInst@global:Instr = play(ref)
endin
)ORC");
    INSTRTXT *tp = csound->engineState.instrtxtp[1];
    ASSERT_NE(tp, nullptr);
    ASSERT_EQ(csound->engineState.instrtxtp[1]->active, 0);

    // Direct turnoff of an uncounted play instance must not decrement active.
    sendScore("i \"PlayIt\" 0 1\n");
    INSDS *played = findNode(1, FL(1.0));
    ASSERT_NE(played, nullptr);
    EXPECT_EQ(played->linked, 0);
    EXPECT_EQ(tp->active, 0);

    sendScore("i -1 0 1\n");
    pump(2);
    EXPECT_EQ(activeP1s(csound, 1).size(), 0u);
    EXPECT_EQ(tp->active, 0);

    // A finite score tie adopting a play instance must also leave active
    // unchanged both at tie time and when the tied note later expires.
    sendScore("i \"PlayIt\" 0 1\n");
    INSDS *playedAgain = findNode(1, FL(1.0));
    ASSERT_NE(playedAgain, nullptr);
    INSDS *tied = insertNote(1, FL(1.0), FL(0.05), FL(777.0));
    ASSERT_EQ(tied, playedAgain);
    EXPECT_TRUE(isOnActanchor(csound, tied));
    EXPECT_EQ(activeP1s(csound, 1).size(), 1u);
    EXPECT_EQ(tp->active, 0);

    pump(100);  // well past p3 = 0.05s at sr=48000, ksmps=64
    EXPECT_EQ(activeP1s(csound, 1).size(), 0u);
    EXPECT_EQ(tp->active, 0);
    expectChainConsistent(csound);

    // maxalloc sees a clean zero baseline and admits one note at a time.
    tp->maxalloc = 1;
    tp->turnoff_mode = 2;
    ASSERT_NE(insertNote(1, FL(1.0), FL(10.0)), nullptr);
    ASSERT_NE(insertNote(1, FL(1.0), FL(10.0)), nullptr);
    EXPECT_EQ(activeP1s(csound, 1).size(), 1u);
    EXPECT_EQ(tp->active, 1);
}

TEST_F(ActiveLookupTests, Turnoff2Mode0SelfTurnoffAdvancesOpcodeCursor)
{
    compileOrchestra(R"ORC(
instr 1
  kA chnget "c1"
  kB chnget "c1"
endin
instr 2
endin
)ORC");
    INSDS *n1a = insertNote(1, FL(1.5));
    INSDS *n2 = insertNote(2, FL(2.0));
    INSDS *caller = insertNote(1, FL(1.0));
    ASSERT_NE(n1a, nullptr);
    ASSERT_NE(n2, nullptr);
    ASSERT_NE(caller, nullptr);
    relinkActanchor(csound, {n1a, n2, caller});
    EXPECT_EQ(actanchorInsnos(csound), (std::vector<int32_t>{1, 2, 1}));

    OPDS *firstOp = reinterpret_cast<OPDS *>(caller)->nxtp;
    ASSERT_NE(firstOp, nullptr);
    ASSERT_NE(firstOp->nxtp, nullptr);
    OPDS *savedPds = caller->pds;
    caller->pds = firstOp;

    cs_float kInsNo = FL(1.0);
    cs_float kFlags = FL(0.0);
    cs_float kRelease = FL(0.0);
    TURNOFF2 t2{};
    t2.h.insdshead = caller;
    t2.kInsNo = &kInsNo;
    t2.kFlags = &kFlags;
    t2.kRelease = &kRelease;
    ASSERT_EQ(turnoff2k(csound, &t2), OK);

    EXPECT_EQ(caller->actflg, 0);
    EXPECT_EQ(n1a->actflg, 0);
    // Parallel performance loops on opstart->nxtp after returning from perf;
    // reaching NULL here means no opcode after turnoff2 can execute.
    ASSERT_NE(caller->pds, nullptr);
    EXPECT_EQ(caller->pds->nxtp, nullptr);

    caller->pds = savedPds;
    EXPECT_TRUE(isOnActanchor(csound, n2));
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{FL(2.0)}));
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, Turnoff2IOnPlayInitWithNullCursorIsSafe)
{
    compileOrchestra(R"ORC(
instr 1
  turnoff2i 3
  chnset(1, "turnoff2iRan")
endin
instr PlayInit
  ref:InstrDef init 1
  inst@global:Instr = play(ref)
endin
instr 3
endin
)ORC");
    // play() runs init_pass via init_instance with actflg == 0 and pds == NULL.
    // The unmatched i-time turnoff2 (instr 3 exists but has no instances) must
    // not walk the null performance cursor.
    sendScore("i \"PlayInit\" 0 1\n");
    EXPECT_EQ(channelValue("turnoff2iRan"), FL(1.0));
    INSDS *node = findNode(1, FL(1.0));
    ASSERT_NE(node, nullptr);
    EXPECT_EQ(node->linked, 0);
    EXPECT_NE(node->actflg, 0);
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, MaxallocTurnoffSkipsUncountedPlayInstance)
{
    compileOrchestra(R"ORC(
instr 1
endin
instr PlayIt
  ref:InstrDef init 1
  inst@global:Instr = play(ref)
endin
)ORC");
    INSTRTXT *tp = csound->engineState.instrtxtp[1];
    ASSERT_NE(tp, nullptr);

    // scoreA has a different p1 from the play instance so it is not a tie
    // candidate for played, while maxalloc still matches on insno alone.
    INSDS *scoreA = insertNote(1, FL(2.0), FL(10.0));
    ASSERT_NE(scoreA, nullptr);
    EXPECT_EQ(scoreA->linked, 1);
    sendScore("i \"PlayIt\" 0 1\n");
    INSDS *played = nullptr;
    std::vector<INSDS *> nodes = collectActanchor(csound);
    std::vector<INSDS *> rest;
    for (INSDS *ip : nodes) {
        if (ip == scoreA)
            continue;
        if (ip->insno == 1 && ip->actflg != 0 && ip->linked == 0 &&
            played == nullptr) {
            played = ip;
            continue;
        }
        rest.push_back(ip);
    }
    ASSERT_NE(played, nullptr);
    std::vector<INSDS *> order = {scoreA, played};
    order.insert(order.end(), rest.begin(), rest.end());
    // Put [scoreA, played] at the front of actanchor so mode 2 (newest) would
    // otherwise pick the trailing uncounted play instance.
    relinkActanchor(csound, order);

    tp->maxalloc = 1;
    tp->turnoff_mode = 2;
    EXPECT_EQ(tp->active, 1);

    cs_float pfields[64];
    std::fill(pfields, pfields + 64, FL(0.0));
    pfields[1] = FL(2.0);
    pfields[3] = FL(10.0);
    EVTBLK evt{};
    evt.opcod = 'i';
    evt.p = pfields;
    evt.pcnt = 8;
    evt.p2orig = FL(0.0);
    evt.p3orig = FL(10.0);
    INSDS *created = nullptr;
    evt.pinstance = &created;

    ASSERT_EQ(insert_event(csound, 1, &evt), 0);
    ASSERT_NE(created, nullptr);
    EXPECT_NE(created, played);
    EXPECT_EQ(created->linked, 1);
    EXPECT_NE(created->actflg, 0);
    EXPECT_TRUE(isOnActanchor(csound, created));
    EXPECT_TRUE(isOnActanchor(csound, played));
    EXPECT_NE(played->actflg, 0);
    EXPECT_EQ(tp->active, 1);
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, TieClaimSkipsInstanceWithInFlightTurnoff)
{
    compileOrchestra(R"ORC(
instr 1
endin
instr PlayIt
  ref:InstrDef init 1
  inst@global:Instr = play(ref)
endin
)ORC");
    INSTRTXT *tp = csound->engineState.instrtxtp[1];
    sendScore("i \"PlayIt\" 0 1\n");
    INSDS *playA = nullptr;
    std::vector<INSDS *> nodes = collectActanchor(csound);
    std::vector<INSDS *> rest;
    for (INSDS *ip : nodes) {
        if (ip->insno == 1 && ip->actflg != 0 && ip->linked == 0 &&
            playA == nullptr) {
            playA = ip;
            continue;
        }
        rest.push_back(ip);
    }
    ASSERT_NE(playA, nullptr);
    std::vector<INSDS *> front = {playA};
    front.insert(front.end(), rest.begin(), rest.end());
    relinkActanchor(csound, front);
    ASSERT_LT(playA->offtim, FL(0.0));

    // Finite incoming notes never become held tie candidates themselves.
    auto tryTieInsert = [&](INSDS **out) -> int32_t {
        cs_float pfields[64];
        std::fill(pfields, pfields + 64, FL(0.0));
        pfields[1] = FL(1.0);
        pfields[3] = FL(10.0);
        EVTBLK evt{};
        evt.opcod = 'i';
        evt.p = pfields;
        evt.pcnt = 8;
        evt.p2orig = FL(0.0);
        evt.p3orig = FL(10.0);
        *out = nullptr;
        evt.pinstance = out;
        return insert_event(csound, 1, &evt);
    };

    // Turnoff already claimed this instance (instance_turnoff_claim set
    // FINALIZING before deact_internal unlinks it and clears actflg).
    playA->turnoff_pending = INSTANCE_TURNOFF_FINALIZING;
    INSDS *firstNew = nullptr;
    ASSERT_EQ(tryTieInsert(&firstNew), 0);
    ASSERT_NE(firstNew, nullptr);
    EXPECT_NE(firstNew, playA);
    EXPECT_EQ(firstNew->linked, 1);
    EXPECT_EQ(playA->init_running, 0);
    EXPECT_TRUE(isOnActanchor(csound, playA));
    EXPECT_NE(firstNew->actflg, 0);
    playA->turnoff_pending = INSTANCE_TURNOFF_NONE;

    // Queued turnoff request on an instance not yet running init must also
    // be skipped rather than failing tie selection with InitError.
    playA->turnoff_pending = INSTANCE_TURNOFF_REQUESTED;
    INSDS *secondNew = nullptr;
    ASSERT_EQ(tryTieInsert(&secondNew), 0);
    ASSERT_NE(secondNew, nullptr);
    EXPECT_NE(secondNew, playA);
    EXPECT_NE(secondNew, firstNew);
    EXPECT_EQ(secondNew->linked, 1);
    EXPECT_EQ(playA->init_running, 0);
    playA->turnoff_pending = INSTANCE_TURNOFF_NONE;

    // Once no turnoff is pending, the held play instance still ties normally.
    int32_t activeBeforeTie = tp->active;
    INSDS *tied = nullptr;
    ASSERT_EQ(tryTieInsert(&tied), 0);
    ASSERT_NE(tied, nullptr);
    EXPECT_EQ(tied, playA);
    EXPECT_EQ(tied->init_running, 0);
    EXPECT_NE(tied->init_done, 0);
    EXPECT_EQ(tp->active, activeBeforeTie);
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, IndefOffTurnsOffSingleMatch)
{
    compileOrchestra(R"ORC(
instr 1
endin
instr PlayA
  refA:InstrDef init 1
  instA@global:Instr = play(refA)
endin
instr PlayB
  refB:InstrDef init 1
  instB@global:Instr = play(refB)
endin
)ORC");
    sendScore("i \"PlayA\" 0 1\n");
    sendScore("i \"PlayB\" 0 1\n");
    ASSERT_EQ(activeP1s(csound, 1), (std::vector<cs_float>{1.0, 1.0}));

    sendScore("i -1 0 1\n");
    pump(1);
    EXPECT_EQ(activeP1s(csound, 1), (std::vector<cs_float>{1.0}));
    expectChainConsistent(csound);

    sendScore("i -1 0 1\n");
    pump(1);
    EXPECT_EQ(activeP1s(csound, 1).size(), 0u);
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, RedefineWhileHeldTurnoffVsTie)
{
    compileOrchestra("instr 1\n  chnset p4, \"oldP4\"\nendin\n");
    sendScore("i 1 0 -1 100\n");
    INSDS *oldNode = findNode(1, FL(1.0));
    ASSERT_NE(oldNode, nullptr);
    INSTRTXT *oldTp = csound->engineState.instrtxtp[1];
    ASSERT_EQ(oldNode->instr, oldTp);
    EXPECT_EQ(channelValue("oldP4"), 100.0);

    const char *redefined = R"ORC(
instr 1
  chnset p7, "newP7"
endin
)ORC";
    ASSERT_EQ(csoundCompileOrc(csound, redefined, 0), CSOUND_SUCCESS);
    INSTRTXT *newTp = csound->engineState.instrtxtp[1];
    ASSERT_NE(newTp, oldTp);
    ASSERT_GT(newTp->pmax, oldTp->pmax);

    // A tie must not reinitialize an old-layout instance with the new pmax.
    sendScore("i 1 0 -1 100 0 0 777\n");
    pump(3);
    std::vector<INSDS *> instrOneNodes;
    for (INSDS *ip : collectActanchor(csound)) {
        if (static_cast<int32_t>(ip->insno) == 1 && ip->actflg != 0)
            instrOneNodes.push_back(ip);
    }
    ASSERT_EQ(instrOneNodes.size(), 2u);
    EXPECT_TRUE(isOnActanchor(csound, oldNode));
    EXPECT_EQ(oldNode->instr, oldTp);
    EXPECT_NE(instrOneNodes[0], instrOneNodes[1]);

    // i -1 turns off one held note regardless of layout: the first on actanchor.
    sendScore("i -1 0 1\n");
    pump(2);
    expectChainConsistent(csound);
    std::vector<INSDS *> afterOne;
    for (INSDS *ip : collectActanchor(csound)) {
        if (static_cast<int32_t>(ip->insno) == 1 && ip->actflg != 0)
            afterOne.push_back(ip);
    }
    ASSERT_EQ(afterOne.size(), 1u);
    EXPECT_FALSE(isOnActanchor(csound, oldNode));
    EXPECT_EQ(afterOne[0]->instr, newTp);

    sendScore("i -1 0 1\n");
    pump(2);
    EXPECT_EQ(activeP1s(csound, 1).size(), 0u);
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, Turnoff2NonContiguousMode0)
{
    setupMixedTurnoffChain();
    runTurnoff2(FL(1.0), 0.0);
    EXPECT_EQ(activeP1s(csound, 1).size(), 0u);
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
}

TEST_F(ActiveLookupTests, Turnoff2NonContiguousMode1)
{
    setupMixedTurnoffChain();
    runTurnoff2(FL(1.0), 1.0);
    EXPECT_EQ(activeP1s(csound, 1),
              (std::vector<cs_float>{1.5, 1.75}));
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
}

TEST_F(ActiveLookupTests, Turnoff2NonContiguousMode2)
{
    compileOrchestra("instr 1\nendin\ninstr 2\nendin\n"
                     "instr 99\n  kP1 chnget \"t2p1\"\n"
                     "  kMode chnget \"t2mode\"\n"
                     "  turnoff2 kP1, kMode, 0\nendin\n");
    INSDS *n1a = insertNote(1, FL(1.0));
    INSDS *n2 = insertNote(2, FL(2.0));
    INSDS *n1b = insertNote(1, FL(1.5));
    ASSERT_NE(n1a, nullptr);
    ASSERT_NE(n2, nullptr);
    ASSERT_NE(n1b, nullptr);
    relinkActanchor(csound, {n1a, n2, n1b});

    csoundSetControlChannel(csound, "t2p1", 1.0);
    csoundSetControlChannel(csound, "t2mode", 2.0);
    ASSERT_NE(insertNote(99, FL(99.0)), nullptr);
    ASSERT_EQ(csoundPerformKsmps(csound), CSOUND_SUCCESS);
    EXPECT_TRUE(isOnActanchor(csound, n1a));
    EXPECT_TRUE(isOnActanchor(csound, n2));
    EXPECT_FALSE(isOnActanchor(csound, n1b));
    EXPECT_EQ(activeP1s(csound, 1), (std::vector<cs_float>{1.0}));
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
}

TEST_F(ActiveLookupTests, Turnoff2NonContiguousP1Filter)
{
    compileOrchestra("instr 1\nendin\ninstr 2\nendin\n"
                     "instr 99\n  kP1 chnget \"t2p1\"\n"
                     "  kMode chnget \"t2mode\"\n"
                     "  turnoff2 kP1, kMode, 0\nendin\n");
    INSDS *n1a = insertNote(1, FL(1.0));
    INSDS *n2 = insertNote(2, FL(2.0));
    INSDS *n1b = insertNote(1, FL(1.5));
    ASSERT_NE(n1a, nullptr);
    ASSERT_NE(n2, nullptr);
    ASSERT_NE(n1b, nullptr);
    relinkActanchor(csound, {n1a, n2, n1b});

    csoundSetControlChannel(csound, "t2p1", 1.5);
    csoundSetControlChannel(csound, "t2mode", 4.0);
    ASSERT_NE(insertNote(99, FL(99.0)), nullptr);
    ASSERT_EQ(csoundPerformKsmps(csound), CSOUND_SUCCESS);
    EXPECT_TRUE(isOnActanchor(csound, n1a));
    EXPECT_TRUE(isOnActanchor(csound, n2));
    EXPECT_FALSE(isOnActanchor(csound, n1b));
    EXPECT_EQ(activeP1s(csound, 1), (std::vector<cs_float>{1.0}));
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
}

TEST_F(ActiveLookupTests, Turnoff2NonContiguousIndefOnly)
{
    setupMixedTurnoffChain(true);
    runTurnoff2(FL(1.0), 8.0);
    EXPECT_EQ(activeP1s(csound, 1), (std::vector<cs_float>{1.75}));
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
}

TEST_F(ActiveLookupTests, Turnoff2NonContiguousInstrRef)
{
    compileOrchestra(R"ORC(
instr 1
endin
instr 2
endin
instr 99
  ref:InstrDef init 1
  kMode chnget "t2mode"
  kRel init 0
  turnoff2 ref, kMode, kRel
endin
)ORC");
    INSDS *n1a = insertNote(1, FL(1.0));
    INSDS *n2 = insertNote(2, FL(2.0));
    INSDS *n1b = insertNote(1, FL(1.5));
    ASSERT_NE(n1a, nullptr);
    ASSERT_NE(n2, nullptr);
    ASSERT_NE(n1b, nullptr);
    relinkActanchor(csound, {n1a, n2, n1b});

    csoundSetControlChannel(csound, "t2mode", 0.0);
    ASSERT_NE(insertNote(99, FL(99.0)), nullptr);
    ASSERT_EQ(csoundPerformKsmps(csound), CSOUND_SUCCESS);
    EXPECT_FALSE(isOnActanchor(csound, n1a));
    EXPECT_TRUE(isOnActanchor(csound, n2));
    EXPECT_FALSE(isOnActanchor(csound, n1b));
    EXPECT_EQ(activeP1s(csound, 1).size(), 0u);
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
}

TEST_F(ActiveLookupTests, XturnoffInstanceNonContiguousMode0)
{
    setupMixedTurnoffChain();
    INSDS *ip = csound->actanchor.nxtact;
    ASSERT_EQ(static_cast<int32_t>(ip->insno), 1);
    xturnoff_instance(csound, FL(1.0), 1, ip, 0, 0);
    EXPECT_EQ(activeP1s(csound, 1).size(), 0u);
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, XturnoffInstanceNonContiguousP1Filter)
{
    setupMixedTurnoffChain();
    xturnoff_instance(csound, FL(1.5), 1, csound->actanchor.nxtact, 4, 0);
    EXPECT_EQ(activeP1s(csound, 1),
              (std::vector<cs_float>{1.0, 1.75}));
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, XturnoffInstanceNonContiguousMode1)
{
    setupMixedTurnoffChain();
    INSDS *firstOne = csound->actanchor.nxtact;
    xturnoff_instance(csound, FL(1.0), 1, firstOne, 1, 0);
    EXPECT_FALSE(isOnActanchor(csound, firstOne));
    EXPECT_EQ(activeP1s(csound, 1),
              (std::vector<cs_float>{1.5, 1.75}));
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, XturnoffInstanceNonContiguousMode2)
{
    setupMixedTurnoffChain();
    xturnoff_instance(csound, FL(1.0), 1, csound->actanchor.nxtact, 2, 0);
    EXPECT_EQ(activeP1s(csound, 1),
              (std::vector<cs_float>{1.0, 1.5}));
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, XturnoffInstanceNonContiguousIndefOnly)
{
    setupMixedTurnoffChain();
    xturnoff_instance(csound, FL(1.0), 1, csound->actanchor.nxtact, 8, 0);
    EXPECT_EQ(activeP1s(csound, 1), (std::vector<cs_float>{1.75}));
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, XturnoffInstanceNonContiguousFromNonMatchingIp)
{
    setupMixedTurnoffChain();
    INSDS *nodes = nullptr;
    for (INSDS *ip = csound->actanchor.nxtact; ip != nullptr; ip = ip->nxtact) {
        if (static_cast<int32_t>(ip->insno) == 2) {
            nodes = ip;
            break;
        }
    }
    ASSERT_NE(nodes, nullptr);
    xturnoff_instance(csound, FL(1.0), 1, nodes, 0, 0);
    EXPECT_TRUE(isOnActanchor(csound, nodes));
    EXPECT_EQ(activeP1s(csound, 1), (std::vector<cs_float>{1.0}));
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, CsoundKillInstanceNonContiguousSync)
{
    setupMixedTurnoffChain();
    ASSERT_EQ(csoundKillInstance(csound, FL(1.0), nullptr, 0, 0, 0),
              CSOUND_SUCCESS);
    pump(1);
    EXPECT_EQ(activeP1s(csound, 1).size(), 0u);
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, CsoundKillInstanceNonContiguousAsync)
{
    setupMixedTurnoffChain();
    ASSERT_EQ(csoundKillInstance(csound, FL(1.0), nullptr, 0, 0, 1),
              CSOUND_SUCCESS);
    message_dequeue(csound);
    pump(1);
    EXPECT_EQ(activeP1s(csound, 1).size(), 0u);
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, MaxallocTurnoffNonContiguousMode2)
{
    compileOrchestra("instr 1\nendin\ninstr 2\nendin\n");
    INSDS *n1a = insertNote(1, FL(1.0));
    INSDS *n2 = insertNote(2, FL(2.0));
    INSDS *n1b = insertNote(1, FL(3.0));
    ASSERT_NE(n1a, nullptr);
    ASSERT_NE(n2, nullptr);
    ASSERT_NE(n1b, nullptr);
    relinkActanchor(csound, {n1a, n2, n1b});

    csound->engineState.instrtxtp[1]->maxalloc = 2;
    csound->engineState.instrtxtp[1]->turnoff_mode = 2;

    // After this insert the recycled block may be reused: check multisets only.
    INSDS *n1c = insertNote(1, FL(4.0));
    ASSERT_NE(n1c, nullptr);
    EXPECT_EQ(activeP1s(csound, 1), (std::vector<cs_float>{1.0, 4.0}));
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, MaxallocTurnoffNonContiguousMode1)
{
    compileOrchestra("instr 1\nendin\ninstr 2\nendin\n");
    csound->engineState.instrtxtp[1]->maxalloc = 2;
    csound->engineState.instrtxtp[1]->turnoff_mode = 1;

    INSDS *n1a = insertNote(1, FL(1.0));
    INSDS *n2 = insertNote(2, FL(2.0));
    INSDS *n1b = insertNote(1, FL(3.0));
    ASSERT_NE(n1a, nullptr);
    ASSERT_NE(n2, nullptr);
    ASSERT_NE(n1b, nullptr);
    relinkActanchor(csound, {n1a, n2, n1b});

    INSDS *n1c = insertNote(1, FL(4.0));
    ASSERT_NE(n1c, nullptr);
    EXPECT_EQ(activeP1s(csound, 1), (std::vector<cs_float>{3.0, 4.0}));
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
    expectChainConsistent(csound);
}

TEST_F(ActiveLookupTests, MaxallocTurnoffNonContiguousExactBudget)
{
    compileOrchestra("instr 1\nendin\ninstr 2\nendin\n");
    csound->engineState.instrtxtp[1]->maxalloc = 3;
    csound->engineState.instrtxtp[1]->turnoff_mode = 2;

    INSDS *n1a = insertNote(1, FL(1.0));
    INSDS *n2 = insertNote(2, FL(2.0));
    INSDS *n1b = insertNote(1, FL(3.0));
    INSDS *n1c = insertNote(1, FL(4.0));
    ASSERT_NE(n1a, nullptr);
    ASSERT_NE(n2, nullptr);
    ASSERT_NE(n1b, nullptr);
    ASSERT_NE(n1c, nullptr);
    relinkActanchor(csound, {n1a, n2, n1b, n1c});

    INSDS *n1d = insertNote(1, FL(5.0));
    ASSERT_NE(n1d, nullptr);
    EXPECT_EQ(activeP1s(csound, 1),
              (std::vector<cs_float>{1.0, 3.0, 5.0}));
    EXPECT_EQ(activeP1s(csound, 2), (std::vector<cs_float>{2.0}));
    expectChainConsistent(csound);
}

class InsertNewOrderTests : public ActiveLookupTests {
protected:
    void SetUp() override
    {
        ActiveLookupTests::SetUp();
        compileOrchestra("instr 1\nendin\n");
        ASSERT_EQ(csound->actanchor.nxtact, nullptr);
    }

    INSDS *callInsertNew(cs_float p1, int32_t order)
    {
        cs_float pfields[64];
        std::fill(pfields, pfields + 64, FL(0.0));
        pfields[1] = p1;
        pfields[2] = FL(0.0);
        pfields[3] = FL(-1.0);
        EVTBLK evt{};
        evt.opcod = 'i';
        evt.p = pfields;
        evt.pcnt = 8;
        evt.p2orig = FL(0.0);
        evt.p3orig = FL(-1.0);
        evt.strarg = nullptr;
        evt.pinstance = nullptr;
        int32_t ret = insert_new(csound, 1, &evt, order);
        EXPECT_EQ(ret, 0);
        return csound->actanchor.nxtact;
    }

    std::vector<cs_float> chainP1s()
    {
        std::vector<cs_float> out;
        for (INSDS *ip : collectActanchor(csound)) {
            EXPECT_NE(ip->actflg, 0);
            out.push_back(ip->p1.value);
        }
        return out;
    }
};

TEST_F(InsertNewOrderTests, Order0SortedInsert)
{
    callInsertNew(FL(20.0), 0);
    callInsertNew(FL(10.0), 0);
    callInsertNew(FL(30.0), 0);
    EXPECT_EQ(chainP1s(), (std::vector<cs_float>{10.0, 20.0, 30.0}));
    expectChainConsistent(csound);
}

TEST_F(InsertNewOrderTests, Order1AppendsToEndWithoutDefaultResplice)
{
    callInsertNew(FL(10.0), 0);
    callInsertNew(FL(20.0), 0);
    callInsertNew(FL(5.0), 1);
    EXPECT_EQ(chainP1s(), (std::vector<cs_float>{10.0, 20.0, 5.0}));
    expectChainConsistent(csound);

    callInsertNew(FL(15.0), 1);
    EXPECT_EQ(chainP1s(), (std::vector<cs_float>{10.0, 20.0, 5.0, 15.0}));
    expectChainConsistent(csound);
}

TEST_F(InsertNewOrderTests, Order2PushFrontEmptyAndNonEmpty)
{
    ASSERT_EQ(csound->actanchor.nxtact, nullptr);
    callInsertNew(FL(50.0), 2);
    ASSERT_NE(csound->actanchor.nxtact, nullptr);
    INSDS *head = csound->actanchor.nxtact;
    EXPECT_EQ(head->p1.value, FL(50.0));
    EXPECT_EQ(head->prvact, &csound->actanchor);
    EXPECT_EQ(head->nxtact, nullptr);
    EXPECT_NE(head->actflg, 0);
    expectChainConsistent(csound);

    callInsertNew(FL(10.0), 0);
    EXPECT_EQ(chainP1s(), (std::vector<cs_float>{10.0, 50.0}));

    callInsertNew(FL(30.0), 2);
    EXPECT_EQ(chainP1s(), (std::vector<cs_float>{30.0, 10.0, 50.0}));
    expectChainConsistent(csound);
}

struct UnlinkGateState {
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false;
    bool released = false;
    bool leftDeinit = false;
};

int32_t unlinkGateDeinit(CSOUND *csound, void *)
{
    auto *state = static_cast<UnlinkGateState *>(csoundGetHostData(csound));
    if (state == nullptr)
        return CSOUND_SUCCESS;
    std::unique_lock<std::mutex> lock(state->mutex);
    state->entered = true;
    state->cv.notify_all();
    if (!state->cv.wait_for(lock, std::chrono::seconds(10),
                            [state] { return state->released; }))
        return CSOUND_ERROR;
    state->leftDeinit = true;
    state->cv.notify_all();
    return CSOUND_SUCCESS;
}

struct ParcsInstanceLocksGuard {
    CSOUND *csound;
    int32_t previous;
    bool initializedLocks = false;

    explicit ParcsInstanceLocksGuard(CSOUND *c)
        : csound(c), previous(c->parcs_instance_lock)
    {
        if (!csound->realtime_locks_initialized && CSOUND_SPINLOCK_AVAILABLE) {
            EXPECT_EQ(CSOUND_SUCCESS,
                      realtime_spin_lock_init(&csound->async_ref_spinlock));
            EXPECT_EQ(CSOUND_SUCCESS,
                      realtime_spin_lock_init(&csound->instance_spinlock));
            EXPECT_EQ(CSOUND_SUCCESS,
                      realtime_spin_lock_init(&csound->rt_event_spinlock));
            initializedLocks = true;
        }
        csound->parcs_instance_lock = 1;
    }

    ~ParcsInstanceLocksGuard()
    {
        csound->parcs_instance_lock = previous;
        if (initializedLocks) {
            realtime_spin_lock_destroy(&csound->rt_event_spinlock);
            realtime_spin_lock_destroy(&csound->instance_spinlock);
            realtime_spin_lock_destroy(&csound->async_ref_spinlock);
        }
    }
};

struct HostDataGuard {
    CSOUND *csound;
    void *previous;

    HostDataGuard(CSOUND *c, void *data)
        : csound(c), previous(csoundGetHostData(c))
    {
        csoundSetHostData(csound, data);
    }

    ~HostDataGuard() { csoundSetHostData(csound, previous); }
};

TEST_F(ActiveLookupTests, TurnoffUnlinkSharesAsyncInstanceLock)
{
#if !CSOUND_SPINLOCK_AVAILABLE
    GTEST_SKIP() << "Requires spinlock support";
#else
    UnlinkGateState state;
    ASSERT_EQ(CSOUND_SUCCESS,
              csoundAppendOpcode(csound, "test_unlink_gate", sizeof(OPDS), 0,
                                 "", "", nullptr, nullptr, unlinkGateDeinit));
    ParcsInstanceLocksGuard parcsGuard(csound);
    HostDataGuard hostGuard(csound, &state);
    compileOrchestra(R"ORC(
instr 1
  test_unlink_gate
endin
instr 2
endin
)ORC");

    INSDS *target = insertNote(1, FL(1.0), FL(-1.0));
    INSDS *neighbor = insertNote(2, FL(2.0), FL(-1.0));
    ASSERT_NE(target, nullptr);
    ASSERT_NE(neighbor, nullptr);
    relinkActanchor(csound, {target, neighbor});
    ASSERT_LT(target->offtim, FL(0.0));

    std::thread worker([&]() { xturnoff_now(csound, target); });
    // Non-fatal checks only after thread creation until worker has been joined.
    std::unique_lock<std::mutex> lock(state.mutex);
    bool sawEntered = state.cv.wait_for(
        lock, std::chrono::seconds(10), [&] { return state.entered; });
    lock.unlock();

    // Worker is parked in deinit_pass after instance_turnoff_claim published
    // FINALIZING and does not hold async_ref_spinlock. Holding that lock here
    // means an unlink synchronized on async_instance_lock must not proceed.
    csoundSpinLock(&csound->async_ref_spinlock);
    {
        std::lock_guard<std::mutex> relLock(state.mutex);
        state.released = true;
    }
    state.cv.notify_all();
    lock.lock();
    bool sawLeftDeinit = state.cv.wait_for(
        lock, std::chrono::seconds(10), [&] { return state.leftDeinit; });
    lock.unlock();

    // The worker has now returned from deinit_pass and is at the unlink
    // attempt; give it ample time to reach async_instance_lock while held.
    bool unlinkedWhileLocked = false;
    for (int32_t i = 0; i < 200; ++i) {
        if (target->prvact == nullptr || csound->actanchor.nxtact != target) {
            unlinkedWhileLocked = true;
            break;
        }
        csoundSleep(1);
    }
    INSDS *observedPrev = target->prvact;
    INSDS *observedHead = csound->actanchor.nxtact;
    INSDS *observedNeighborPrev = neighbor->prvact;
    csoundSpinUnLock(&csound->async_ref_spinlock);

    worker.join();

    EXPECT_TRUE(sawEntered);
    EXPECT_TRUE(sawLeftDeinit);
    EXPECT_FALSE(unlinkedWhileLocked);
    EXPECT_EQ(observedPrev, &csound->actanchor);
    EXPECT_EQ(observedHead, target);
    EXPECT_EQ(observedNeighborPrev, target);
    EXPECT_EQ(target->actflg, 0);
    EXPECT_EQ(target->prvact, nullptr);
    EXPECT_FALSE(isOnActanchor(csound, target));
    EXPECT_TRUE(isOnActanchor(csound, neighbor));
    expectChainConsistent(csound);
#endif
}

TEST_F(ActiveLookupTests, TieClaimConcurrentWithTurnoffStress)
{
#if !CSOUND_SPINLOCK_AVAILABLE
    GTEST_SKIP() << "Requires spinlock support";
#else
    compileOrchestra(R"ORC(
instr 1
endin
instr PlayIt
  ref:InstrDef init 1
  inst@global:Instr = play(ref)
endin
)ORC");
    for (int32_t i = 0; i < 24; ++i)
        sendScore("i \"PlayIt\" 0 1\n");

    std::vector<INSDS *> playNodes;
    for (INSDS *ip : collectActanchor(csound)) {
        if (ip->insno == 1 && ip->linked == 0 && ip->actflg != 0)
            playNodes.push_back(ip);
    }
    ASSERT_EQ(playNodes.size(), 24u);
    for (INSDS *ip : playNodes) {
        ASSERT_LT(ip->offtim, FL(0.0));
        ASSERT_EQ(ip->p1.value, FL(1.0));
    }

    INSTRTXT *tp = csound->engineState.instrtxtp[1];
    ASSERT_NE(tp, nullptr);
    ParcsInstanceLocksGuard parcsGuard(csound);
    std::atomic<bool> inserterDone{false};
    std::atomic<int32_t> insertErrors{0};

    std::thread inserter([&]() {
        cs_float pfields[64];
        std::fill(pfields, pfields + 64, FL(0.0));
        pfields[1] = FL(1.0);
        pfields[3] = FL(-1.0);
        EVTBLK evt{};
        evt.opcod = 'i';
        evt.p = pfields;
        evt.pcnt = 8;
        evt.p2orig = FL(0.0);
        evt.p3orig = FL(-1.0);
        evt.pinstance = nullptr;
        for (int32_t i = 0; i < 4000; ++i) {
            if (insert_event(csound, 1, &evt) != 0)
                insertErrors.fetch_add(1, std::memory_order_relaxed);
        }
        inserterDone.store(true, std::memory_order_release);
    });

    std::vector<std::thread> turnoffers;
    for (int32_t t = 0; t < 2; ++t) {
        turnoffers.emplace_back([&, t]() {
            for (int32_t i = 0; i < 500000; ++i) {
                if (inserterDone.load(std::memory_order_acquire) && i >= 200)
                    break;
                INSDS *victim = playNodes[(i + t) % playNodes.size()];
                xturnoff_now(csound, victim);
            }
        });
    }
    inserter.join();
    for (std::thread &th : turnoffers)
        th.join();
    csound->init_event = nullptr;

    // Drain turnoff requests queued by instance_init_finish after thread exit.
    instance_process_pending_turnoffs(csound);
    instance_process_pending_turnoffs(csound);

    EXPECT_EQ(insertErrors.load(), 0);
    EXPECT_EQ(csound->inerrcnt, 0);
    expectChainConsistent(csound);
    int32_t linkedActive = 0;
    for (INSDS *ip : collectActanchor(csound)) {
        EXPECT_NE(ip->actflg, 0);
        EXPECT_EQ(ip->init_running, 0);
        if (ip->insno == 1 && ip->linked != 0)
            ++linkedActive;
    }
    EXPECT_EQ(tp->active, linkedActive);
#endif
}

}  // namespace
