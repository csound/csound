/*
 * File:   main.c
 * Author: stevenyi
 *
 * Created on June 7, 2012, 4:03 PM
 */

#define __BUILDING_LIBCSOUND


#include <stdio.h>
#include <stdlib.h>
#include "csoundCore.h"
#include "csound_type_system.h"
#include "ugen.h"
#include "gtest/gtest.h"
#include <cstring>
#include <atomic>
#include <cmath>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>
#if !defined(_WIN32)
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#endif
extern "C" {
#include "str_ops.h"
#include "udo.h"
#include "namedins.h"
#include "pstream.h"
#include "csound_standard_types.h"
#include "inst_ops.h"
#include "interlocks.h"
#include "opcode.h"
#include "aops.h"
#include "csound_orc.h"
int32_t add_udo_definition(CSOUND *csound, bool newStyle, char *opname,
                           char *outtypes, char *intypes, int32_t flags,
                           const TYPE_TABLE *typeTable, OENTRY **pending);
int32_t complete_udo_declaration(CSOUND *csound, OENTRY *opc, bool newStyle,
                                 char *outtypes, char *intypes,
                                 const TYPE_TABLE *typeTable);
OENTRIES *find_opcode2(CSOUND *csound, char *opname);
char *check_annotated_type(CSOUND *csound, OENTRIES *entries, char *outArgTypes);
}

extern "C" size_t csound_tracked_block_count(CSOUND *csound);

#define csoundCompileOrc(a,b) csoundCompileOrc(a,b,0)
#define csoundReadScore(a,b) csoundEventString(a,b,0)

class OrcCompileTests : public ::testing::Test {
public:
    OrcCompileTests ()
    {
    }

    virtual ~OrcCompileTests ()
    {
    }

    virtual void SetUp ()
    {
        csound = csoundCreate (NULL,NULL);
        //csoundCreateMessageBuffer (csound, 0);
        csoundSetOption (csound, "-odac --logfile=null");
    }

    virtual void TearDown ()
    {
        csoundDestroy (csound);
        csound = nullptr;
    }

    CSOUND* csound {nullptr};
};

extern "C" {
    extern int32_t args_required (const char* arrayName);
    extern uint8_t file_to_int (CSOUND *csound, const char *name);
    extern char** split_args (CSOUND* csound, const char* argString);
    extern OENTRY* find_opcode_new (CSOUND* csound, const char* opname,
                                    const char* outArgsFound,
                                    const char* inArgsFound);
}

static OPCODEREF *opcode_definition(CSOUND *csound, const char *name)
{
    CS_VARIABLE *var = csoundFindVariableWithName(
        csound, csound->engineState.varPool, name);
    if (var == nullptr || var->varType != &CS_VAR_TYPE_OPCODEREF ||
        var->memBlock == nullptr)
        return nullptr;
    return reinterpret_cast<OPCODEREF *>(&var->memBlock->value);
}

TEST_F(OrcCompileTests, OpcodeDefinitionsRefreshOnlyAfterRegistryChanges)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundAppendOpcode(
        csound, "RegistryProbe.first", sizeof(OPDS), 0, "", "",
        nullptr, nullptr, nullptr));
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, "instr 1\nendin\n"));
    OPCODEREF *ref = opcode_definition(csound, "_RegistryProbe");
    ASSERT_NE(nullptr, ref);
    ASSERT_NE(nullptr, ref->entries);
    ASSERT_EQ(1, ref->entries->count);
    EXPECT_TRUE(ref->readonly);
    OPCODEREF copy{};
    CS_VAR_TYPE_OPCODEREF.copyValue(csound, &CS_VAR_TYPE_OPCODEREF, &copy, ref,
                                    nullptr);
    EXPECT_EQ(nullptr, opcode_definition(csound, "RegistryProbe"));

    struct Allocations {
        void *(*allocate)(CSOUND *, size_t);
        int count;
        bool fail;
    } allocations{csound->Calloc, 0, false};
    csoundSetHostData(csound, &allocations);
    csound->Calloc = [](CSOUND *cs, size_t size) -> void * {
        auto &probe = *static_cast<Allocations *>(csoundGetHostData(cs));
        ++probe.count;
        if (probe.fail && size == sizeof(OENTRIES) + sizeof(OENTRY *)) {
            probe.fail = false;
            return probe.allocate(cs, SIZE_MAX);
        }
        return probe.allocate(cs, size);
    };
    EXPECT_EQ(CSOUND_SUCCESS, add_opcode_defs(csound));
    EXPECT_EQ(0, allocations.count);

    const int keyCount = csound->opcodes->count;
    EXPECT_EQ(CSOUND_SUCCESS, csoundAppendOpcode(
        csound, "RegistryProbe.second", sizeof(OPDS), 0, "", "",
        nullptr, nullptr, nullptr));
    EXPECT_EQ(keyCount, csound->opcodes->count);
    const long scanned = csound->opcode_def_scanned_generation;
    allocations.fail = true;
    EXPECT_NE(CSOUND_SUCCESS, add_opcode_defs(csound));
    EXPECT_FALSE(allocations.fail);
    EXPECT_EQ(scanned, csound->opcode_def_scanned_generation);
    csound->Calloc = allocations.allocate;
    csoundSetHostData(csound, nullptr);

    TREE *tree = csoundParseOrc(csound, "");
    ASSERT_NE(nullptr, tree);
    csoundDeleteTree(csound, tree);
    ASSERT_EQ(2, ref->entries->count);
    EXPECT_EQ(copy.entries->entries[0], ref->entries->entries[0]);
    EXPECT_STREQ("RegistryProbe.second", ref->entries->entries[1]->opname);

    OENTRY prepended = *ref->entries->entries[1];
    prepended.opname = const_cast<char *>("RegistryProbe.prepended");
    ASSERT_EQ(CSOUND_SUCCESS, csoundPrependOpcodes(csound, &prepended, 1));
    tree = csoundParseOrc(csound, "");
    ASSERT_NE(nullptr, tree);
    csoundDeleteTree(csound, tree);
    ASSERT_EQ(3, ref->entries->count);
    EXPECT_STREQ("RegistryProbe.prepended", ref->entries->entries[0]->opname);
    EXPECT_EQ(copy.entries->entries[0], ref->entries->entries[1]);
    EXPECT_EQ(1, copy.entries->count);
    EXPECT_STREQ("RegistryProbe.first", copy.entries->entries[0]->opname);

    csoundReset(csound);
    tree = csoundParseOrc(csound, "");
    ASSERT_NE(nullptr, tree);
    csoundDeleteTree(csound, tree);
    EXPECT_EQ(nullptr, opcode_definition(csound, "_RegistryProbe"));
    EXPECT_NE(nullptr, opcode_definition(csound, "init"));
}

TEST_F(OrcCompileTests, OpcodeDefinitionSnapshotsSurviveStructRollback)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    TREE *draft = csoundParseOrc(csound, "struct RegistryDraft x:i\n");
    ASSERT_NE(nullptr, draft);
    OPCODEREF *current = opcode_definition(csound, "init");
    ASSERT_NE(nullptr, current);
    ASSERT_NE(nullptr, current->entries);
    const int original = current->entries->count;

    STRINGDAT name{};
    name.data = const_cast<char *>("init.RegistryDraft");
    OPCODEREF dynamic{};
    ASSIGN lookup{};
    lookup.a = reinterpret_cast<cs_float *>(&name);
    lookup.r = reinterpret_cast<cs_float *>(&dynamic);
    ASSERT_EQ(CSOUND_SUCCESS, opcode_ref(csound, &lookup));
    ASSERT_NE(nullptr, dynamic.entries);
    ASSERT_EQ(original + 3, dynamic.entries->count);
    csoundDeleteTree(csound, draft);
    EXPECT_STREQ("init.RegistryDraft", dynamic.entries->entries[original]->opname);

    draft = csoundParseOrc(csound, "struct RegistryNext x:i\n");
    ASSERT_NE(nullptr, draft);
    EXPECT_EQ(original, current->entries->count);
    EXPECT_EQ(nullptr, csoundParseOrc(
        csound, "instr 7\n no_such_opcode 1\nendin\n"));
    ASSERT_EQ(original + 3, current->entries->count);
    OPCODEREF copy{};
    CS_VAR_TYPE_OPCODEREF.copyValue(csound, &CS_VAR_TYPE_OPCODEREF, &copy,
                                    current, nullptr);
    csoundDeleteTree(csound, draft);
    TREE *next = csoundParseOrc(csound, "");
    ASSERT_NE(nullptr, next);
    csoundDeleteTree(csound, next);
    EXPECT_EQ(original, current->entries->count);
    EXPECT_EQ(original + 3, copy.entries->count);
    EXPECT_STREQ("init.RegistryNext", copy.entries->entries[original]->opname);
    EXPECT_STREQ(":RegistryNext;", copy.entries->entries[original]->outypes);
}

TEST_F(OrcCompileTests, StartupPublishesOpcodeDefinitionsAddedAfterFirstCompile)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, "instr 1\nendin\n"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundAppendOpcode(
        csound, "StartupRegistryProbe", sizeof(OPDS), 0, "", "i",
        nullptr, nullptr, nullptr));
    EXPECT_EQ(nullptr, opcode_definition(csound, "StartupRegistryProbe"));

    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    OPCODEREF *definition = opcode_definition(csound, "StartupRegistryProbe");
    ASSERT_NE(nullptr, definition);
    ASSERT_NE(nullptr, definition->entries);
    ASSERT_EQ(1, definition->entries->count);
    EXPECT_STREQ("StartupRegistryProbe", definition->entries->entries[0]->opname);
    EXPECT_EQ(csound->opcode_def_generation, csound->opcode_def_scanned_generation);
}

TEST_F(OrcCompileTests, RejectedGlobalShadowRestoresOpcodeDefinitionOnNextParse)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundAppendOpcode(
        csound, "RegistryShadow", sizeof(OPDS), 0, "", "i",
        nullptr, nullptr, nullptr));
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, "instr 1\nendin\n"));
    ASSERT_NE(nullptr, opcode_definition(csound, "RegistryShadow"));
    EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
RegistryShadow@global:i = 42
instr 2
  no_such_opcode 1
endin
)"));
    EXPECT_EQ(nullptr, opcode_definition(csound, "RegistryShadow"));

    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
instr 2
  saved:OpcodeDef = RegistryShadow
endin
)"));
    ASSERT_NE(nullptr, opcode_definition(csound, "RegistryShadow"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound,
        "RegistryShadow@global:OpcodeDef = opcoderef(\"abs\")\n"));
    OPCODEREF *shadow = opcode_definition(csound, "RegistryShadow");
    ASSERT_NE(nullptr, shadow);
    ASSERT_NE(nullptr, shadow->entries);
    EXPECT_FALSE(shadow->readonly);
    OENTRIES *assigned = shadow->entries;
    ASSERT_EQ(CSOUND_SUCCESS, add_opcode_defs(csound));
    EXPECT_EQ(assigned, shadow->entries);
    EXPECT_FALSE(shadow->readonly);
}

TEST_F(OrcCompileTests, OpcodeDefinitionReplacementPreservesRunningUdo)
{
    for (int async : {0, 1}) {
        SCOPED_TRACE(async);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
sr = 48000
ksmps = 32
nchnls = 1
0dbfs = 1
opcode RegistryTone, a, a
  aIn xin
  xout aIn * 0.25
endop
instr 1
  aIn init 1
  aOut RegistryTone aIn
  out aOut
endin
)"));
        OPCODEREF *definition = opcode_definition(csound, "RegistryTone");
        ASSERT_NE(nullptr, definition);
        OENTRIES *original = definition->entries;
        ASSERT_NE(nullptr, original);
        ASSERT_EQ(1, original->count);
        auto *old = static_cast<OPCODINFO *>(original->entries[0]->useropinfo);
        ASSERT_NE(nullptr, old);
        const int oldSlot = old->instno;
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        csoundReadScore(csound, "i 1 0 10\n");
        ASSERT_EQ(0, csoundPerformKsmps(csound));
        EXPECT_EQ(FL(0.25), csoundGetSpout(csound)[0]);

        // Avoid the test file's two-argument convenience macro.
        ASSERT_EQ(CSOUND_SUCCESS, (csoundCompileOrc)(csound, R"(
opcode RegistryTone, a, a
  aIn xin
  xout aIn * 0.5
endop
instr 2
  aIn init 1
  aOut RegistryTone aIn
  out aOut
endin
)", async));
        ASSERT_EQ(2, definition->entries->count);
        EXPECT_EQ(original->entries[0], definition->entries->entries[1]);
        EXPECT_NE(original->entries[0], definition->entries->entries[0]);
        ASSERT_EQ(0, csoundPerformKsmps(csound));
        EXPECT_EQ(oldSlot, old->instno);
        EXPECT_EQ(old->ip, csound->engineState.instrtxtp[oldSlot]);
        ASSERT_NE(nullptr, old->latest);
        ASSERT_NE(old, old->latest);
        EXPECT_NE(oldSlot, old->latest->instno);
        EXPECT_EQ(old->latest->ip, csound->engineState.instrtxtp[old->latest->instno]);
        EXPECT_EQ(FL(0.25), csoundGetSpout(csound)[0]);
        csoundReadScore(csound, "i 2 0 10\n");
        ASSERT_EQ(0, csoundPerformKsmps(csound));
        EXPECT_EQ(FL(0.75), csoundGetSpout(csound)[0]);
        csoundReset(csound);
    }
}

class UdoLiveCompileTests : public OrcCompileTests,
    public ::testing::WithParamInterface<std::tuple<int, int, bool>> {};

TEST_P(UdoLiveCompileTests, PreservesActiveAndReusableFrames)
{
    const int block = std::get<0>(GetParam());
    const int instrument = std::get<1>(GetParam());
    const bool addUdo = std::get<2>(GetParam());
    csoundSetOption(csound, "-n -d -m0");
    std::string definitions;
    if (instrument == 201) {
        // Existing UDO capacity exceeds the next numbered-instrument range.
        for (int i = 0; i <= MAXINSNO; ++i)
            definitions += "opcode Extra" + std::to_string(i) +
                ",i,i\n iValue xin\n xout iValue\nendop\n";
    }
    const std::string orchestra = definitions + R"(
sr=48000
ksmps=64
nchnls=1
0dbfs=1
opcode Gain,a,ak
)" + std::string("  setksmps ") + std::to_string(block) + R"(
  aSignal,kGain xin
  xout aSignal*kGain
endop
instr 1
  aSignal init 0.5
  aOut Gain aSignal,0.5
  out aOut
endin
)";
    ASSERT_EQ(0, csoundCompileOrc(csound, orchestra.c_str()));
    ASSERT_EQ(0, csoundStart(csound));
    csoundEventString(csound, "i 1 0 .004\ni 1 0 10", 0);
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    INSDS *parent = csound->actanchor.nxtact;
    while (parent != nullptr && (parent->insno != 1 || parent->p3.value < 1))
        parent = parent->nxtact;
    ASSERT_NE(nullptr, parent);
    auto *call = static_cast<UOPCODE *>(parent->opcod_deact);
    ASSERT_NE(nullptr, call);
    ASSERT_NE(nullptr, call->ip);
    INSTRTXT *udo = call->ip->instr;
    std::vector<INSDS *> frames;
    for (INSDS *ip = udo->instance; ip != nullptr; ip = ip->nxtinstance)
        frames.push_back(ip);
    ASSERT_EQ(2u, frames.size());
    for (int i = 0; i < 4; ++i) ASSERT_EQ(0, csoundPerformKsmps(csound));
    ASSERT_EQ(1, udo->active); // One frame is active, one is reusable.
    std::vector<std::pair<OPCODINFO *, int>> slots;
    for (auto *info = csound->opcodeInfo; info; info = info->prv)
        slots.emplace_back(info, info->instno);

    std::string additional = addUdo ? R"(
opcode Added,a,a
  aSignal xin
  xout aSignal
endop
)" : "";
    additional += "instr " + std::to_string(instrument) + "\nkx=(2+3)*4\nendin\n";
    ASSERT_EQ(0, csoundCompileOrc(csound, additional.c_str()));
    // Only slots now occupied by the numbered instrument range may move.
    const auto &state = csound->engineState;
    for (const auto &slot : slots) {
        auto *info = slot.first;
        if (slot.second > state.maxinsno) {
            EXPECT_EQ(slot.second, info->instno);
        }
        ASSERT_GT(info->instno, state.maxinsno);
        ASSERT_LE(info->instno, state.maxopcno);
        EXPECT_EQ(info->ip, state.instrtxtp[info->instno]);
    }
    for (INSDS *ip : frames) {
        EXPECT_EQ(udo->opcode_info->instno, ip->insno);
        EXPECT_EQ(udo, csound->engineState.instrtxtp[ip->insno]);
    }
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    for (int i = 0; i < 64; ++i)
        EXPECT_EQ(FL(0.25), csoundGetSpout(csound)[i]);
    csoundEventString(csound, "i 1 0 10", 0); // Reuse the inactive frame.
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    EXPECT_EQ(2, udo->active);
    for (int i = 0; i < 64; ++i)
        EXPECT_EQ(FL(0.5), csoundGetSpout(csound)[i]);
    // TearDown destroys the engine while both notes and their UDOs are active.
}

INSTANTIATE_TEST_SUITE_P(RegistryChanges, UdoLiveCompileTests,
    ::testing::Combine(::testing::Values(1, 64), ::testing::Values(2, 201, 999),
                       ::testing::Bool()));

/* A plugin can return a string variable whose text it lends: refcount -1,
   the mark the string type keeps for storage it does not own. It is still a
   variable, so a new-style UDO's write reaches it; a literal is told by the
   call's arguments, not by its STRINGDAT. */
namespace {
struct BorrowedStringOut {
    OPDS h;
    STRINGDAT *out;
};

char borrowedText[] = "borrowed text";

int32_t borrowed_string_init (CSOUND *csound, void *dataspace)
{
    auto *p = static_cast<BorrowedStringOut *> (dataspace);
    if (p->out->data != nullptr && p->out->refcount != -1) {
        csound->Free (csound, p->out->data);
    }
    p->out->data = borrowedText;
    p->out->size = sizeof (borrowedText);
    p->out->refcount = -1;
    return 0;
}
}

TEST_F (OrcCompileTests, BorrowedStringVariableIsWrittenByUdo)
{
    ASSERT_EQ (csoundSetOption (csound, "-n"), 0);
    ASSERT_EQ (csoundAppendOpcode (csound, "testborrowed", sizeof (BorrowedStringOut),
                                   0, "S", "", borrowed_string_init, nullptr, nullptr), 0);
    const char *orc =
        "opcode Writer(Sx:S):void\n"
        "  Sx = \"written by the UDO\"\n"
        "endop\n"
        "instr 1\n"
        "  Svar testborrowed\n"
        "  Writer(Svar)\n"
        "  chnset Svar, \"result\"\n"
        "endin\n";
    ASSERT_EQ (csoundCompileOrc (csound, orc), 0);
    ASSERT_EQ (csoundStart (csound), 0);
    csoundEventString (csound, "i 1 0 1", 0);
    ASSERT_EQ (csoundPerformKsmps (csound), 0);
    char result[64] = "";
    csoundGetStringChannel (csound, "result", result);
    ASSERT_STREQ (result, "written by the UDO");
}

TEST_F(OrcCompileTests, RejectedLiveCompilePreservesNamedInstrument)
{
    csoundSetOption(csound, "-n -d -m0");
    ASSERT_EQ(0, csoundCompileOrc(csound, R"(
sr = 48000
ksmps = 32
nchnls = 1
0dbfs = 1
chn_k "kept-result", 3
instr KeepOnError
  chnset 71, "kept-result"
endin
)"));
    ASSERT_EQ(0, csoundStart(csound));
    ASSERT_EQ(0, csoundEvalCode(csound,
                              "schedule KeepOnError, 0, 0.01\nreturn 0"));
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    int32_t error = 0;
    ASSERT_EQ(71, csoundGetControlChannel(csound, "kept-result", &error));
    csoundSetControlChannel(csound, "kept-result", 0);
    ASSERT_NE(0, csoundCompileOrc(csound, R"(
instr KeepOnError
  chnset 99, "kept-result"
endin
instr 98
  Sarr[] fillarray "x", "y"
  kidx init 0
  prints Sarr[kidx]
endin
)"));
    ASSERT_EQ(0, csoundEvalCode(csound,
                              "schedule KeepOnError, 0, 0.01\nreturn 0"));
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    EXPECT_EQ(71, csoundGetControlChannel(csound, "kept-result", &error));
    EXPECT_EQ(0, error);
}

TEST_F(OrcCompileTests, AsyncCompilePublishesNamedReferenceAtMerge)
{
    csoundSetOption(csound, "-n -d -m0");
    ASSERT_EQ(0, csoundCompileOrc(csound, R"(
sr = 48000
ksmps = 32
nchnls = 1
0dbfs = 1
chn_k "merged-result", 3
instr MergeTarget
  chnset 71, "merged-result"
endin
)"));
    ASSERT_EQ(0, csoundStart(csound));
    CS_VARIABLE *variable = csoundFindVariableWithName(
        csound, csound->engineState.varPool, "MergeTarget");
    ASSERT_NE(nullptr, variable);
    INSTREF *reference = reinterpret_cast<INSTREF *>(&variable->memBlock->value);
    INSTRTXT *original = reference->instr;
    int32_t originalNumber = reference->number;
    // The async API compiles now, but performance has not consumed the merge.
    ASSERT_EQ(0, (csoundCompileOrc)(csound, R"(
instr MergeTarget
  chnset 99, "merged-result"
endin
schedule MergeTarget, 0, 0.01
)", 1));
    EXPECT_EQ(original, reference->instr);
    EXPECT_EQ(originalNumber, reference->number);
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    EXPECT_NE(original, reference->instr);
    EXPECT_EQ(originalNumber, reference->number);
    int32_t error = 0;
    for (int block = 0; block < 10 &&
         csoundGetControlChannel(csound, "merged-result", &error) == 0; block++)
      ASSERT_EQ(0, csoundPerformKsmps(csound));
    EXPECT_EQ(99, csoundGetControlChannel(csound, "merged-result", &error));
    EXPECT_EQ(0, error);
}

TEST_F(OrcCompileTests, RealtimeEventWaitsForInstrumentPublication)
{
#if !CSOUND_SPINLOCK_AVAILABLE || \
    (!defined(HAVE_ATOMIC_BUILTIN) && !defined(MSVC))
    GTEST_SKIP() << "Realtime publication requires native atomics";
#endif
    csoundSetOption(csound, "-n -d -m0 --realtime --daemon");
    ASSERT_EQ(0, csoundCompileOrc(csound, R"(
sr = 48000
ksmps = 32
nchnls = 1
0dbfs = 1
chn_k "published-note", 3
instr 2
  chnset 71, "published-note"
endin
)"));
    ASSERT_EQ(0, csoundStart(csound));
    ASSERT_TRUE(csound->realtime_locks_initialized);
    EVTBLK event = {};
    event.opcod = 'i';
    event.pcnt = 3;
    cs_float fields[] = {2, 0, 0.01};
    int32_t error = 0;
    csoundSpinLock(&csound->alloc_spinlock);
    // Reproduce the empty slot inside named_instr_alloc's merge, while the
    // render caller keeps submitting events and advancing the sample clock.
    INSTRTXT *original = csound->engineState.instrtxtp[2];
    csound->engineState.instrtxtp[2] = nullptr;
    int32_t submitted = insert_event_at_sample(csound, &event, fields, 0);
    int64_t before = csoundGetCurrentTimeSamples(csound);
    int32_t performed = csoundPerformKsmps(csound);
    cs_float seen = csoundGetControlChannel(csound, "published-note", &error);
    csound->engineState.instrtxtp[2] = original;
    csoundSpinUnLock(&csound->alloc_spinlock);
    EXPECT_EQ(0, submitted);
    EXPECT_EQ(0, performed);
    EXPECT_EQ(0, seen);
    EXPECT_GT(csoundGetCurrentTimeSamples(csound), before);
    for (int attempt = 0; attempt < 1000 &&
         csoundGetControlChannel(csound, "published-note", &error) == 0; attempt++) {
      ASSERT_EQ(0, csoundPerformKsmps(csound));
      csoundSleep(1);
    }
    EXPECT_EQ(71, csoundGetControlChannel(csound, "published-note", &error));
    EXPECT_EQ(0, error);
}

TEST_F(OrcCompileTests, RealtimeNamedEventsSurviveHashPublication)
{
#if !CSOUND_SPINLOCK_AVAILABLE || \
    (!defined(HAVE_ATOMIC_BUILTIN) && !defined(MSVC))
    GTEST_SKIP() << "Realtime publication requires native atomics";
#endif
    csoundSetOption(csound, "-n -d -m0 --realtime --daemon");
    ASSERT_EQ(0, csoundCompileOrc(csound, R"(
sr = 48000
ksmps = 32
nchnls = 1
0dbfs = 1
chn_k "named-ready", 3
chn_k "named-fire", 3
chn_k "named-count", 3
instr 1
  chnset 1, "named-ready"
  kFire chnget "named-fire"
  if kFire == 1 then
    event "i", "NamedTarget", 0, 0.01
    schedulek "NamedTarget", 0, 0.01
    schedkwhen 1, 0, 4, "NamedTarget", 0, 0.01
    chnset:k(0, "named-fire")
  endif
endin
instr NamedTarget
  iCount chnget "named-count"
  chnset iCount + 1, "named-count"
endin
schedule 1, 0, -1
)"));
    ASSERT_EQ(0, csoundStart(csound));
    ASSERT_TRUE(csound->realtime_locks_initialized);
    int32_t error = 0;
    for (int attempt = 0; attempt < 1000 &&
         csoundGetControlChannel(csound, "named-ready", &error) == 0; attempt++) {
      ASSERT_EQ(0, csoundPerformKsmps(csound));
      csoundSleep(1);
    }
    ASSERT_EQ(1, csoundGetControlChannel(csound, "named-ready", &error));

    // Force several compiler hash-table resizes, then replace the target.
    std::string additions;
    for (int name = 0; name < 160; name++)
      additions += "instr AddedName" + std::to_string(name) + "\nendin\n";
    int32_t oldSize = csound->engineState.instrumentNames->table_size;
    ASSERT_EQ(0, csoundCompileOrc(csound, additions.c_str()));
    ASSERT_GT(csound->engineState.instrumentNames->table_size, oldSize);
    auto number = named_instr_find(csound, const_cast<char *>("NamedTarget"));
    ASSERT_GT(number, 0);
    std::vector<void *> buckets;
    for (auto entry : csound->engineState.instrumentNumbers)
      buckets.push_back(entry);
    ASSERT_EQ(0, csoundCompileOrc(csound, R"(
instr NamedTarget
  iCount chnget "named-count"
  chnset iCount + 1, "named-count"
endin
)"));
    for (int bucket = 0; bucket < 64; bucket++)
      EXPECT_EQ(buckets[bucket], csound->engineState.instrumentNumbers[bucket]);
    EXPECT_EQ(number, named_instr_find(csound, const_cast<char *>("NamedTarget")));

    csoundSetControlChannel(csound, "named-fire", 1);
    csoundSpinLock(&csound->alloc_spinlock);
    // Model a hash/table replacement while the render opcodes submit notes.
    // Lookups must use the published numbers without waiting for this lock.
    CS_HASH_TABLE *names = csound->engineState.instrumentNames;
    INSTRTXT *instrument = csound->engineState.instrtxtp[(int32_t)number];
    csound->engineState.instrumentNames = nullptr;
    csound->engineState.instrtxtp[(int32_t)number] = nullptr;
    cs_float tagged = named_instr_find(csound,
                                      const_cast<char *>("NamedTarget.25"));
    cs_float negative = named_instr_find(csound,
                                       const_cast<char *>("-NamedTarget.25"));
    std::string inverse = named_instr_name(csound, (int32_t)number);
    int64_t before = csoundGetCurrentTimeSamples(csound);
    int32_t performed = csoundPerformKsmps(csound);
    csound->engineState.instrumentNames = names;
    csound->engineState.instrtxtp[(int32_t)number] = instrument;
    csoundSpinUnLock(&csound->alloc_spinlock);
    EXPECT_EQ(number + FL(0.25), tagged);
    EXPECT_EQ(-number - FL(0.25), negative);
    EXPECT_EQ("NamedTarget", inverse);
    EXPECT_EQ(0, performed);
    EXPECT_GT(csoundGetCurrentTimeSamples(csound), before);
    for (int attempt = 0; attempt < 1000 &&
         csoundGetControlChannel(csound, "named-count", &error) < 3; attempt++) {
      ASSERT_EQ(0, csoundPerformKsmps(csound));
      csoundSleep(1);
    }
    EXPECT_EQ(3, csoundGetControlChannel(csound, "named-count", &error));
    EXPECT_EQ(0, error);
    csoundReset(csound);
    for (auto entry : csound->engineState.instrumentNumbers)
      EXPECT_EQ(nullptr, entry);
}

TEST_F (OrcCompileTests, testSpaceTrajectoryGuardPoint)
{
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -d -m0");
    const char *orc = R"(
sr = 48000
ksmps = 1
nchnls = 4
0dbfs = 1
giPos ftgen 1, 0, 4, -2, -1, -1, 1, 1
instr 1
  asig = 1
  a1, a2, a3, a4 space asig, 1, .01, 0, 0, 0
  kdist spdist 1, .01, 0, 0
  chnset kdist, "distance"
  out a1, a2, a3, a4
endin
)";
    ASSERT_EQ(0, csoundCompileOrc(csound, orc));
    csoundReadScore(csound, "i 1 0 .01\n");
    ASSERT_EQ(0, csoundStart(csound));
    cs_float *table = nullptr;
    ASSERT_EQ(4, csoundGetTable(csound, &table, 1));
    // Even a zero interpolation weight must not read beyond the last pair.
    table[4] = std::numeric_limits<cs_float>::quiet_NaN();
    csoundPerformKsmps(csound);
    ASSERT_EQ(0, csoundErrCnt(csound));
    const cs_float *output = csoundGetSpout(csound);
    EXPECT_NEAR(0, output[0], 1e-6);
    EXPECT_NEAR(1, output[1], 1e-6);
    EXPECT_NEAR(0, output[2], 1e-6);
    EXPECT_NEAR(0, output[3], 1e-6);
    int32_t error = 0;
    EXPECT_NEAR(std::sqrt(2.0),
                csoundGetControlChannel(csound, "distance", &error), 1e-6);
    EXPECT_EQ(0, error);
    csoundDestroyMessageBuffer(csound);
}

class SpaceTrajectoryErrorTests : public OrcCompileTests,
    public ::testing::WithParamInterface<std::tuple<const char *, int>> {};

TEST_P(SpaceTrajectoryErrorTests, ReportsInvalidInput)
{
    const char *opcode = std::get<0>(GetParam());
    int invalid = std::get<1>(GetParam());
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -d -m0");
    std::string orc = "sr = 48000\nksmps = 1\nnchnls = 1\n0dbfs = 1\n"
                      "chn_k \"time\", 1\n"
                      "giPos ftgen 1, 0, ";
    orc += invalid == 0 ? "1, -2, 1\n" : "4, -2, -1, -1, 1, 1\n";
    orc += "instr 1\nktime chnget \"time\"\n";
    if (std::strcmp(opcode, "space") == 0)
        orc += "asig = 1\na1, a2, a3, a4 space asig, 1, ktime, 0, 0, 0\n";
    else
        orc += "kdist spdist 1, ktime, 0, 0\n";
    orc += "endin\n";
    ASSERT_EQ(0, csoundCompileOrc(csound, orc.c_str()));
    cs_float time = invalid == 1 ? std::numeric_limits<cs_float>::quiet_NaN() :
                 invalid == 2 ? std::numeric_limits<cs_float>::infinity() : 0;
    csoundSetControlChannel(csound, "time", time);
    csoundReadScore(csound, "i 1 0 .01\n");
    ASSERT_EQ(0, csoundStart(csound));
    csoundPerformKsmps(csound);
    EXPECT_EQ(1, csoundErrCnt(csound));
    std::string messages;
    while (csoundGetMessageCnt(csound)) {
        messages += csoundGetFirstMessage(csound);
        csoundPopFirstMessage(csound);
    }
    EXPECT_NE(std::string::npos, messages.find(invalid == 0 ?
              "trajectory table must contain an xy pair" :
              "trajectory time must be finite"));
    csoundDestroyMessageBuffer(csound);
}

INSTANTIATE_TEST_SUITE_P(
    SpaceAndSpdist, SpaceTrajectoryErrorTests,
    ::testing::Combine(::testing::Values("space", "spdist"),
                       ::testing::Values(0, 1, 2)));

class OLABufferTests : public OrcCompileTests,
                      public ::testing::WithParamInterface<cs_float> {};

TEST_P(OLABufferTests, ValidatesOverlapBeforeIntegerArithmetic)
{
    const cs_float overlap = GetParam();
    const bool valid = overlap == 1 || overlap == 2 || overlap == 4;
    const char *instrument = R"(
sr = 48000
ksmps = 1
nchnls = 1
0dbfs = 1
instr 1
  kFrame[] fillarray 1, 1, 1, 1, 1, 1, 1, 1
  iOverlap chnget "overlap"
  aOut olabuffer kFrame, iOverlap
  out aOut
endin
instr 2
  kCount init 0
  kCount += 1
  chnset kCount, "alive"
endin
schedule(1, 0, 0.001)
schedule(2, 0, 0.001)
)";

    ASSERT_EQ(csoundSetOption(csound, "-n"), CSOUND_SUCCESS);
    csoundCreateMessageBuffer(csound, 0);
    ASSERT_EQ(csoundCompileOrc(csound, instrument), CSOUND_SUCCESS);
    csoundSetControlChannel(csound, "overlap", overlap);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

    if (valid) {
        // Once all frames contain ones, overlap-add must sum to the factor.
        for (int sample = 0; sample < 24; ++sample) {
            ASSERT_EQ(csoundPerformKsmps(csound), CSOUND_SUCCESS);
            if (sample >= 8) {
                EXPECT_EQ(csoundGetSpout(csound)[0], overlap);
            }
        }
    }
    else {
        // Reject this instrument while the other one keeps performing.
        for (int sample = 0; sample < 24; ++sample)
            ASSERT_EQ(csoundPerformKsmps(csound), CSOUND_SUCCESS);
        EXPECT_EQ(csoundErrCnt(csound), 1);
        int error = 0;
        EXPECT_EQ(csoundGetControlChannel(csound, "alive", &error), FL(24.0));
        EXPECT_EQ(error, 0);
        bool reportedOverlapError = false;
        while (csoundGetMessageCnt(csound)) {
            const char *message = csoundGetFirstMessage(csound);
            if (message && strstr(message, "olabuffer: Error,"))
                reportedOverlapError = true;
            csoundPopFirstMessage(csound);
        }
        EXPECT_TRUE(reportedOverlapError);
    }
}

INSTANTIATE_TEST_SUITE_P(
    OverlapFactors, OLABufferTests,
    ::testing::Values(FL(0.0), FL(-1.0), FL(0.5), FL(3.0), FL(8.0),
                      FL(2147483648.0), std::numeric_limits<cs_float>::infinity(),
                      -std::numeric_limits<cs_float>::infinity(),
                      std::numeric_limits<cs_float>::quiet_NaN(),
                      FL(1.0), FL(2.0), FL(4.0)));

struct ScanhammerCase {
    const char *name;
    int source;
    int destination;
    cs_float position;
    cs_float gain;
    bool valid;
    std::vector<cs_float> expected;
};

class ScanhammerTests : public OrcCompileTests,
                       public ::testing::WithParamInterface<ScanhammerCase> {};

TEST_P(ScanhammerTests, CopiesWithinDestinationBounds)
{
    const auto &test = GetParam();
    const char *instrument = R"(
sr = 48000
ksmps = 1
nchnls = 1
giSource ftgen 1, 0, 3, -2, 10, 20, 123
giDestination ftgen 2, 0, 5, -2, 1, 2, 3, 4, 99
instr 1
  iSource chnget "source"
  iDestination chnget "destination"
  iPosition chnget "position"
  iGain chnget "gain"
  scanhammer iSource, iDestination, iPosition, iGain
endin
schedule(1, 0, 0.001)
)";

    ASSERT_EQ(csoundSetOption(csound, "-n"), CSOUND_SUCCESS);
    csoundCreateMessageBuffer(csound, 0);
    ASSERT_EQ(csoundCompileOrc(csound, instrument), CSOUND_SUCCESS);
    csoundSetControlChannel(csound, "source", test.source);
    csoundSetControlChannel(csound, "destination", test.destination);
    csoundSetControlChannel(csound, "position", test.position);
    csoundSetControlChannel(csound, "gain", test.gain);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    ASSERT_EQ(csoundPerformKsmps(csound), CSOUND_SUCCESS);
    EXPECT_EQ(csoundErrCnt(csound), test.valid ? 0 : 1);

    // Check every point, including untouched values and the separate guard.
    // Invalid input must leave the existing destination unchanged.
    cs_float *table = nullptr;
    ASSERT_EQ(csoundGetTable(csound, &table, 2),
              static_cast<int>(test.expected.size()) - 1);
    ASSERT_NE(table, nullptr);
    for (size_t index = 0; index < test.expected.size(); ++index)
        EXPECT_EQ(table[index], test.expected[index]) << "index " << index;
}

INSTANTIATE_TEST_SUITE_P(
    TableCopies, ScanhammerTests,
    ::testing::Values(
        ScanhammerCase{"Wrap", 1, 2, 3, 1, true, {20, 2, 3, 10, 99}},
        ScanhammerCase{"RoundedEnd", 1, 2, FL(3.75), 1, true,
                       {20, 2, 3, 10, 99}},
        ScanhammerCase{"InPlaceWrap", 2, 2, 1, 1, true, {4, 1, 2, 3, 99}},
        ScanhammerCase{"MissingSource", 99, 2, 0, 1, false, {1, 2, 3, 4, 99}},
        ScanhammerCase{"MissingDestination", 1, 99, 0, 1, false, {1, 2, 3, 4, 99}},
        ScanhammerCase{"NegativePosition", 1, 2, -1, 1, false, {1, 2, 3, 4, 99}},
        ScanhammerCase{"PositionAtLength", 1, 2, 4, 1, false, {1, 2, 3, 4, 99}},
        ScanhammerCase{"NaNPosition", 1, 2, std::numeric_limits<cs_float>::quiet_NaN(),
                       1, false, {1, 2, 3, 4, 99}}),
    [](const ::testing::TestParamInfo<ScanhammerCase> &info) {
        return info.param.name;
    });

TEST_F (OrcCompileTests, testArgsRequired)
{
    ASSERT_EQ (1, args_required("a"));
    ASSERT_EQ (2, args_required("ka"));
    ASSERT_EQ (3, args_required("kak"));
    ASSERT_EQ (2, args_required("ak"));
    ASSERT_EQ (3, args_required("a[]ka"));
    ASSERT_EQ (4, args_required("a[]k[]ka"));
    ASSERT_EQ (4, args_required("a[][]k[][]ka"));
    ASSERT_EQ (0, args_required(NULL));
}

TEST_F (OrcCompileTests, testSplitArgs)
{
    char** results = split_args(csound, "kak");

    ASSERT_STREQ ("k", results[0]);
    ASSERT_STREQ ("a", results[1]);
    ASSERT_STREQ ("k", results[2]);
    csound->Free(csound, results);

    results = split_args(csound, "a[]k[]ka");

    ASSERT_STREQ ("[a]", results[0]);
    ASSERT_STREQ ("[k]", results[1]);
    ASSERT_STREQ ("k", results[2]);
    ASSERT_STREQ ("a", results[3]);
    csound->Free(csound, results);

    results = split_args(csound, "a[][]k[][]ka");

    ASSERT_STREQ ("[[a]", results[0]);
    ASSERT_STREQ ("[[k]", results[1]);
    ASSERT_STREQ ("k", results[2]);
    ASSERT_STREQ ("a", results[3]);
    csound->Free(csound, results);
}

TEST_F(OrcCompileTests, ConcurrentUdoDeclarationsKeepArgumentPools)
{
    const char *declaration = "declare SharedDecl(input:i):(i)\n";
    TREE *first = csoundParseOrc(csound, declaration);
    ASSERT_NE(nullptr, first);
    OENTRY *entry = find_opcode_new(csound, "SharedDecl", "i", "i");
    ASSERT_NE(nullptr, entry);
    auto *info = (OPCODINFO *)entry->useropinfo;
    ASSERT_NE(nullptr, info);
    auto *inputs = info->in_arg_pool;
    auto *outputs = info->out_arg_pool;
    csoundDeleteTree(csound, first);

    TREE *trees[2] = {};
    std::atomic<int> ready{0};
    auto parse = [&](int index) {
        ++ready;
        while (ready.load() < 2)
            std::this_thread::yield();
        trees[index] = csoundParseOrc(csound, declaration);
    };
    std::thread worker(parse, 0);
    parse(1);
    worker.join();
    for (TREE *tree : trees) {
        EXPECT_NE(nullptr, tree);
        if (tree != nullptr)
            csoundDeleteTree(csound, tree);
    }
    EXPECT_EQ(inputs, info->in_arg_pool);
    EXPECT_EQ(outputs, info->out_arg_pool);
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound,
        "opcode SharedDecl(input:i):i\n  xout input\nendop\n"));
    EXPECT_NE(nullptr, info->ip);
    EXPECT_EQ(inputs, info->in_arg_pool);
    EXPECT_EQ(outputs, info->out_arg_pool);
}

TEST_F (OrcCompileTests, testMutuallyRecursiveUdoRateInference)
{
    const char* orchestra = R"(
struct RateValue value:i, values:i[]
rateValues@global:RateValue[] init 1

declare RateInitEven(depth:i):(i)
declare RateInitOdd(depth:i):(i)
declare RatePerfEven(depth:i):(i)
declare RatePerfOdd(depth:i):(i)

opcode RateInitEven(depth:i):i
  result:i init 1
  switch depth
    case 0
    default
      result = RateInitOdd(depth - 1)
  endsw
  xout result
endop

opcode RateInitOdd(depth:i):i
  result:i init 1
  if (depth > 0) ithen
    result = RateInitEven(depth - 1)
  endif
  xout result
endop

opcode RateInitRead(index:i):i
  value:RateValue init rateValues[index]
  result:i init value.values[0]
  xout result
endop

opcode RateInitWhile(index:i):i
  result:i init 0
  ; Keep the member read nested so loop expansion must preserve init context.
  while ((rateValues[index].value + 0) < 1) do
    result += 1
    break
  od
  xout result
endop

opcode RatePerfWhile(index:k):i
  result:i init 0
  while ((rateValues[index].value + 0) < 1) do
    result += 1
    break
  od
  xout result
endop

opcode RatePerfEven(depth:i):i
  result:i init 1
  if (depth > 0) ithen
    result = RatePerfOdd(depth - 1)
  endif
  xout result
endop

opcode RatePerfOdd(depth:i):i
  result:i init 1
  printks "", 1
  if (depth > 0) ithen
    result = RatePerfEven(depth - 1)
  endif
  xout result
endop
)";

    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));

    OENTRY* initEven = find_opcode_new(csound, "RateInitEven", "i", "i");
    OENTRY* initOdd = find_opcode_new(csound, "RateInitOdd", "i", "i");
    OENTRY* initRead = find_opcode_new(csound, "RateInitRead", "i", "i");
    OENTRY* initWhile = find_opcode_new(csound, "RateInitWhile", "i", "i");
    OENTRY* perfWhile = find_opcode_new(csound, "RatePerfWhile", "i", "k");
    OENTRY* perfEven = find_opcode_new(csound, "RatePerfEven", "i", "i");
    OENTRY* perfOdd = find_opcode_new(csound, "RatePerfOdd", "i", "i");

    ASSERT_NE(nullptr, initEven);
    ASSERT_NE(nullptr, initOdd);
    ASSERT_NE(nullptr, initRead);
    ASSERT_NE(nullptr, initWhile);
    ASSERT_NE(nullptr, perfWhile);
    ASSERT_NE(nullptr, perfEven);
    ASSERT_NE(nullptr, perfOdd);
    EXPECT_EQ(nullptr, initEven->perf);
    EXPECT_EQ(nullptr, initOdd->perf);
    EXPECT_EQ(nullptr, initRead->perf);
    EXPECT_EQ(nullptr, initWhile->perf);
    EXPECT_NE(nullptr, perfWhile->perf);
    EXPECT_NE(nullptr, perfEven->perf);
    EXPECT_NE(nullptr, perfOdd->perf);
}


TEST_F(OrcCompileTests, UdoRateChainsIgnoreDeclarationOrder)
{
    // A performance-only leaf must reach every caller, in either source order.
    // Without that leaf, the same graph must remain init-only.
    for (bool performance : {false, true}) for (bool callerFirst : {false, true}) {
        csoundReset(csound);
        const int count = 64;
        std::string source;
        for (int index = 0; index < count; ++index) {
            int i = callerFirst ? index : count - 1 - index;
            source += "declare RateChain" + std::to_string(i) + "(input:i):(i)\n";
        }
        for (int index = 0; index < count; ++index) {
            int i = callerFirst ? index : count - 1 - index;
            source += "opcode RateChain" + std::to_string(i) + "(input:i):i\n";
            if (i + 1 < count) {
                // Two calls to the same definition must not enqueue it twice.
                source += "left:i = RateChain" + std::to_string(i+1) + "(input)\n";
                source += "right:i = RateChain" + std::to_string(i+1) + "(input)\n";
                source += "xout left + right\n";
            } else {
                if (performance) source += "printks \"\", 1\n";
                source += "xout input\n";
            }
            source += "endop\n";
        }
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, source.c_str()));
        std::vector<OENTRY *> entries;
        for (int i = 0; i < count; ++i) {
            auto name = "RateChain" + std::to_string(i);
            OENTRY *entry = find_opcode_new(csound, name.c_str(), "i", "i");
            ASSERT_NE(nullptr, entry) << name;
            EXPECT_EQ(performance, entry->perf != nullptr) << name;
            entries.push_back(entry);
        }
        if (!performance) {
            // A later merge must reach the same callers, including the old leaf entry.
            const std::string edit = "opcode RateChain" + std::to_string(count - 1) +
                "(input:i):i\nprintks \"\", 1\nxout input\nendop\n";
            ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, edit.c_str()));
            for (auto *entry : entries)
                EXPECT_NE(nullptr, entry->perf) << entry->opname;
        }
    }
}

TEST_F(OrcCompileTests, UdoRatesUseResolvedOverloadsAndEarlierDefinitions)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
opcode EarlierInit(input:i):i
  xout input
endop
opcode EarlierPerf(input:i):i
  printks "", 1
  xout input
endop
)"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
opcode RateOverload(input:i):i
  xout input
endop
opcode RateOverload(input:S):i
  printks "", 1
  xout strlen(input)
endop
opcode LocalInitCaller(input:i):i
  xout RateOverload(input)
endop
opcode LocalPerfCaller(input:i):i
  xout RateOverload("hello")
endop
opcode EarlierInitCaller(input:i):i
  xout EarlierInit(input)
endop
opcode EarlierPerfCaller(input:i):i
  xout EarlierPerf(input)
endop
)"));
    for (const char *name : {"LocalInitCaller", "EarlierInitCaller"}) {
        OENTRY *entry = find_opcode_new(csound, name, "i", "i");
        ASSERT_NE(nullptr, entry);
        EXPECT_EQ(nullptr, entry->perf) << name;
    }
    for (const char *name : {"LocalPerfCaller", "EarlierPerfCaller"}) {
        OENTRY *entry = find_opcode_new(csound, name, "i", "i");
        ASSERT_NE(nullptr, entry);
        EXPECT_NE(nullptr, entry->perf) << name;
    }
    // The allocation-free single-definition case also sees earlier callees.
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound,
        "opcode SingleCaller(input:i):i\nxout EarlierPerf(input)\nendop\n"));
    OENTRY *single = find_opcode_new(csound, "SingleCaller", "i", "i");
    ASSERT_NE(nullptr, single);
    EXPECT_NE(nullptr, single->perf);
}

TEST_F(OrcCompileTests, UdoRatesReachCallersOfTheirOverloadOnly)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
declare Helper0(input:i):(i)
declare Helper1(input:i):(i)
declare Leaf(input:i):(i)
; An overload must not take the entry of the void one registered before it.
opcode Shared,0,0
  value:i = Helper0(1)
endop
opcode Shared(input:i):i
  xout input
endop
opcode Outer(input:i):i
  xout Shared(input)
endop
opcode Helper0(input:i):i
  xout Helper1(input)
endop
opcode Helper1(input:i):i
  xout Leaf(input)
endop
opcode Leaf(input:i):i
  printks "", 1
  xout input
endop
)"));
    // the newest definition comes first
    std::vector<OPCODINFO *> shared;
    for (OPCODINFO *info = csound->opcodeInfo; info != nullptr; info = info->prv)
        if (strcmp(info->name, "Shared") == 0) shared.push_back(info);
    ASSERT_EQ(2u, shared.size());
    ASSERT_NE(shared[0]->ip, shared[1]->ip);
    ASSERT_NE(shared[0]->oentry, shared[1]->oentry);
    EXPECT_NE(nullptr, shared[1]->oentry->perf);
    for (const char *name : {"Helper0", "Helper1"}) {
        OENTRY *entry = find_opcode_new(csound, name, "i", "i");
        ASSERT_NE(nullptr, entry);
        EXPECT_NE(nullptr, entry->perf) << name;
    }
    for (const char *name : {"Shared", "Outer"}) {
        OENTRY *entry = find_opcode_new(csound, name, "i", "i");
        ASSERT_NE(nullptr, entry);
        EXPECT_EQ(nullptr, entry->perf) << name;
    }
}

TEST_F(OrcCompileTests, UdoRatesKeepIntrinsicWorkOfEachOverload)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
opcode Shared,0,0
  printks "", 1
endop
opcode Shared(input:i):i
  xout input
endop
opcode Outer(input:i):i
  xout Shared(input)
endop
)"));
    // The second body's init-only work must not erase the first body's
    // performance-time work, nor take it on. The newest definition comes first.
    std::vector<OPCODINFO *> shared;
    for (OPCODINFO *info = csound->opcodeInfo; info != nullptr; info = info->prv)
        if (strcmp(info->name, "Shared") == 0) shared.push_back(info);
    ASSERT_EQ(2u, shared.size());
    ASSERT_NE(shared[0]->ip, shared[1]->ip);
    ASSERT_NE(shared[0]->oentry, shared[1]->oentry);
    EXPECT_EQ(nullptr, shared[0]->oentry->perf);
    EXPECT_NE(nullptr, shared[1]->oentry->perf);
    OENTRY *outer = find_opcode_new(csound, "Outer", "i", "i");
    ASSERT_NE(nullptr, outer);
    EXPECT_EQ(nullptr, outer->perf);
}


TEST_F(OrcCompileTests, UdoCycleReclassifiesAfterGetterSpecialization)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
words@global:S[] fillarray "hello"
declare ReadCycle(depth:i):(i)
declare CallCycle(depth:i):(i)
opcode InitLength(input:S):i
  xout strlen(input)
endop
opcode ReadCycle(depth:i):i
  ; This getter starts with a perf callback. Its only consumer runs at init.
  result:i = InitLength(words[0])
  if (depth > 0) ithen
    result += CallCycle(depth - 1)
  endif
  xout result
endop
opcode CallCycle(depth:i):i
  xout ReadCycle(depth)
endop
)"));
    for (const char *name : {"ReadCycle", "CallCycle"}) {
        OENTRY *entry = find_opcode_new(csound, name, "i", "i");
        ASSERT_NE(nullptr, entry);
        EXPECT_EQ(nullptr, entry->perf) << name;
    }
}


class AudioMemberAssignmentTests
    : public OrcCompileTests,
      public ::testing::WithParamInterface<std::tuple<const char *,
                                                      const char *>> {};

TEST_P (AudioMemberAssignmentTests, matchesPlainAudioAssignment)
{
    const std::string member = std::get<0>(GetParam());
    const std::string source = std::get<1>(GetParam());
    const std::string orchestra = R"(
sr = 1000
ksmps = 10
nchnls = 2
0dbfs = 1
struct AudioBox value:a
struct WrappedAudio box:AudioBox
instr 1
  box:AudioBox init
  boxes:AudioBox[] init 2
  wrapped:WrappedAudio init
  wrappers:WrappedAudio[] init 2
  iIndex init 1
  kIndex = timeinstk() % 2
  iValue init 0.5
  kValue = timeinstk() * 0.125
  aValue = kValue + 0.25
)" + member + " = " + source + "\n"
    + "  aExpected = " + source + "\n"
    + "  aActual = " + member + "\n"
    + "  outs aActual, aExpected\nendin\n";
    ASSERT_EQ(0, csoundSetOption(csound, "-n -d -m0"));
    ASSERT_EQ(0, csoundCompileOrc(csound, orchestra.c_str()));
    ASSERT_EQ(0, csoundStart(csound));
    csoundEventString(csound, "i 1 0 1 0.75", 0);
    for (int block = 1; block <= 4; ++block) {
        ASSERT_EQ(0, csoundPerformKsmps(csound));
        const cs_float *output = csoundGetSpout(csound);
        const cs_float expected = source == "0.25" ? 0.25 :
            source == "iValue" ? 0.5 : source == "p4" ? 0.75 :
            source == "kValue" ? block * 0.125 :
            source == "aValue" ? block * 0.125 + 0.25 :
            (block > 1 ? 1 : 0);
        for (int sample = 0; sample < 10; ++sample) {
            EXPECT_EQ(expected, output[2 * sample + 1]) << block << ":" << sample;
            EXPECT_EQ(output[2 * sample + 1], output[2 * sample])
                << block << ":" << sample;
        }
    }
}

INSTANTIATE_TEST_SUITE_P(
    Members, AudioMemberAssignmentTests,
    ::testing::Combine(
        ::testing::Values("box.value", "boxes[0].value", "boxes[iIndex].value",
                          "boxes[kIndex].value", "wrapped.box.value",
                          "wrappers[iIndex].box.value",
                          "wrappers[kIndex].box.value"),
        ::testing::Values("0.25", "iValue", "kValue", "p4", "aValue",
                          "kValue > 0.2")));

TEST_F (OrcCompileTests, testAudioMemberAssignmentEvaluatesIndexBeforeValue)
{
    const char *orchestra = R"(
sr = 1000
ksmps = 10
nchnls = 1
0dbfs = 1
struct AudioBox value:a
gkSeen init 0
opcode Index():k
  gkSeen chnget "wanted"
  xout 0
endop
opcode Value():k
  xout gkSeen
endop
instr 1
  boxes:AudioBox[] init 1
  boxes[Index()].value = Value()
  aActual = boxes[0].value
  out aActual
endin
)";
    ASSERT_EQ(0, csoundSetOption(csound, "-n -d -m0"));
    ASSERT_EQ(0, csoundCompileOrc(csound, orchestra));
    ASSERT_EQ(0, csoundStart(csound));
    csoundEventString(csound, "i 1 0 1", 0);
    for (int block = 1; block <= 4; ++block) {
        csoundSetControlChannel(csound, "wanted", block * 0.125);
        ASSERT_EQ(0, csoundPerformKsmps(csound));
        const cs_float *output = csoundGetSpout(csound);
        for (int sample = 0; sample < 10; ++sample)
            EXPECT_EQ(block * 0.125, output[sample]) << block << ":" << sample;
    }
}

TEST_F (OrcCompileTests, testStructArrayMemberAssignmentRates)
{
    const char* orchestra = R"(
struct Field value:i, enabled:b, level:k, active:B
struct Record field:Field
fields@global:Field[] init 1
records@global:Record[] init 1

opcode WriteFlat(index:i):void
  fields[index].value = 7
endop
opcode WriteNested(index:i):void
  records[index].field.value = 9
endop
opcode WriteBoolean(index:i):void
  records[index].field.enabled = (index == 0)
endop
opcode WriteWithPerformance(index:i):void
  fields[index].value = 7
  printks "", 1
endop
opcode WriteKValue(input:i):void
  value:k init input
  fields[0].level = value
endop
opcode WriteKBoolean(input:i):void
  value:k init input
  fields[0].active = (value > 0)
endop
opcode WriteFromKIndex(input:i):void
  index:k init input
  fields[0].level = fields[index].value
endop
opcode WriteToKIndex(input:i):void
  index:k init input
  fields[index].value = 7
endop
)";

    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    for (const char* name : {"WriteFlat", "WriteNested", "WriteBoolean"}) {
        OENTRY* entry = find_opcode_new(csound, name, "", "i");
        ASSERT_NE(nullptr, entry) << name;
        EXPECT_EQ(nullptr, entry->perf) << name;
    }
    OENTRY* perf = find_opcode_new(csound, "WriteWithPerformance", "", "i");
    ASSERT_NE(nullptr, perf);
    EXPECT_NE(nullptr, perf->perf);
    for (const char* name : {"WriteKValue", "WriteKBoolean",
                             "WriteFromKIndex", "WriteToKIndex"}) {
        OENTRY* entry = find_opcode_new(csound, name, "", "i");
        ASSERT_NE(nullptr, entry) << name;
        EXPECT_NE(nullptr, entry->perf) << name;
    }
}

/* A scalar member, or an array of scalars, written in each cycle is
   written in place: neither the element's copy out (##array_get_struct...)
   nor its copy back (##array_set_struct...) is left in the UDO. */
TEST_F (OrcCompileTests, testStructArrayMemberWritesInPlace)
{
    const char* orchestra = R"(
struct Field level:k, on:B, name:S, values:k[]
struct Record field:Field
fields@global:Field[] init 2
records@global:Record[] init 2

opcode WriteAtI(index:i):void
  fields[index].level = 0.5
endop
opcode WriteBooleanAtI(input:i):void
  value:k init input
  fields[1].on = value > 0
endop
opcode WriteAtK(input:i):void
  index:k init input
  fields[index].level = 0.5
endop
opcode WriteStringAtK(input:i):void
  index:k init input
  fields[index].name = "text"
endop
opcode WriteNested(index:i):void
  records[index].field.level = 0.5
endop
opcode WriteArrayAtI(index:i):void
  values:k[] init 2
  fields[index].values = values
endop
opcode CopyStructAtK(input:i):void
  index:k init input
  field:Field init
  records[index].field = field
endop
opcode CopyThroughIArray(input:i):void
  slots:i[] fillarray 0, 1
  index:k init input
  fields[slots[index]].level = 0.5
endop
)";

    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    for (const char* name : {"WriteAtI", "WriteBooleanAtI", "WriteAtK",
                             "WriteStringAtK", "WriteNested",
                             "WriteArrayAtI"}) {
        OENTRY* entry = find_opcode_new(csound, name, "", "i");
        ASSERT_NE(nullptr, entry) << name;
        OPCODINFO* info = (OPCODINFO*)entry->useropinfo;
        ASSERT_NE(nullptr, info) << name;
        int inPlace = 0, copies = 0;
        for (OPTXT* op = info->ip->nxtop; op != nullptr; op = op->nxtop) {
            const char* opname =
              op->t.oentry != nullptr ? op->t.oentry->opname : "";
            inPlace += !strcmp(opname, "##array_member_set");
            copies += !strncmp(opname, "##array_get_struct", 18) ||
                      !strncmp(opname, "##array_set_struct", 18);
        }
        EXPECT_EQ(1, inPlace) << name;
        EXPECT_EQ(0, copies) << name;
    }
    /* a struct member keeps the copy, and so does an i index that reads an
       array at a k index, at the rate it had */
    for (const char* name : {"CopyStructAtK", "CopyThroughIArray"}) {
        OENTRY* entry = find_opcode_new(csound, name, "", "i");
        ASSERT_NE(nullptr, entry) << name;
        OPCODINFO* info = (OPCODINFO*)entry->useropinfo;
        ASSERT_NE(nullptr, info) << name;
        int inPlace = 0;
        for (OPTXT* op = info->ip->nxtop; op != nullptr; op = op->nxtop) {
            inPlace += op->t.oentry != nullptr &&
                       !strcmp(op->t.oentry->opname, "##array_member_set");
        }
        EXPECT_EQ(0, inPlace) << name;
    }
}

namespace {
std::vector<std::string> instrument_opcodes(CSOUND *csound, int32_t instr)
{
    std::vector<std::string> names;
    INSTRTXT *instrument = csound->engineState.instrtxtp[instr];
    if (instrument == nullptr) return names;
    for (const OPTXT *opcode = instrument->nxtop; opcode;
         opcode = opcode->nxtop) {
        const OENTRY *entry = opcode->t.oentry;
        if (entry != nullptr && entry->opname != nullptr)
            names.emplace_back(entry->opname);
    }
    return names;
}

int32_t count_opcode(const std::vector<std::string> &names,
                     const char *prefix, size_t prefixLength)
{
    int32_t found = 0;
    for (const std::string &name : names)
        found += name.compare(0, prefixLength, prefix, prefixLength) == 0;
    return found;
}
} // namespace

TEST_F (OrcCompileTests, RangeForLoopLowersToCounterWithoutArray)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    const char *orchestra = R"(
instr 1
  for i in [0 ... 5] do
    prints "%d\n", i
  od
endin
instr 2
  for i in [0 ... 5, 2] do
    prints "%d\n", i
  od
endin
instr 3
  for i in [5 ... 0, -1] do
    prints "%d\n", i
  od
endin
instr 4
  for idx, v in [0 ... 5] do
    prints "%d %d\n", idx, v
  od
endin
instr 5
  for k:k in [0 ... 5] do
  od
endin
instr 6
  for v in genarray(1, 3) do
    prints "%d\n", v
  od
endin
instr 7
  for v in [1, 2, 3] do
    prints "%d\n", v
  od
endin
instr 8
  for kidx in [0 ... 5] do
  od
endin
instr 9
  for iidx in [0 ... 5] do
  od
endin
instr 10
  for i in [0 ... 20, 2147483648] do
  od
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));

    struct Case { int32_t instr; const char *loopOp; };
    /* instr 8 takes control rate from its name prefix, though the range holds
       i values; instr 9 takes init rate from its prefix. Instr 10's large
       integer step keeps its sign and stays on the ascending counter path. */
    const Case counterCases[] = {{1, "loople.i"}, {2, "loople.i"},
                                 {3, "loopge.i"}, {4, "loople.i"},
                                 {5, "loople.k"}, {8, "loople.k"},
                                 {9, "loople.i"}, {10, "loople.i"}};
    for (const Case &c : counterCases) {
        SCOPED_TRACE(c.instr);
        const auto names = instrument_opcodes(csound, c.instr);
        ASSERT_FALSE(names.empty());
        EXPECT_EQ(0, count_opcode(names, "genarray", 8));
        EXPECT_EQ(0, count_opcode(names, "lenarray", 8));
        EXPECT_EQ(0, count_opcode(names, "##array_get", 11));
        EXPECT_EQ(1, count_opcode(names, c.loopOp, std::strlen(c.loopOp)));
    }

    /* An explicit genarray call and a static array keep the array path. */
    for (int32_t instr : {6, 7}) {
        SCOPED_TRACE(instr);
        const auto names = instrument_opcodes(csound, instr);
        EXPECT_EQ(1, count_opcode(names, instr == 6 ? "genarray" : "##array_get",
                                  instr == 6 ? 8 : 11));
        EXPECT_EQ(0, count_opcode(names, "loople", 6));
        EXPECT_EQ(0, count_opcode(names, "loopge", 6));
    }
}

TEST_F (OrcCompileTests, RangeForLoopMatchesWhileLoopAtControlRate)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    const char *orchestra = R"(
sr = 44100
ksmps = 1
nchnls = 1
0dbfs = 1
instr 1
  kUp:k = 0
  for k:k in [0 ... 4] do
    kUp += k
  od
  kPrefix:k = 0
  for kidx in [0 ... 4] do
    kPrefix += kidx
  od
  kStep:k = 0
  for k:k in [0 ... 6, 2] do
    kStep += k
  od
  kDown:k = 0
  for k:k in [3 ... 0, -1] do
    kDown += k
  od
  kEmpty:k = -1
  for k:k in [3 ... 2] do
    kEmpty += k
  od
  kPair:k = 0
  for v:k, idx:k in [10 ... 20, 5] do
    kPair += v + idx
  od
  kWhile:k = 0
  kk:k = 0
  while kk <= 4 do
    kWhile += kk
    kk += 1
  od
  chnset kUp, "up"
  chnset kPrefix, "prefix"
  chnset kStep, "step"
  chnset kDown, "down"
  chnset kEmpty, "empty"
  chnset kPair, "pair"
  chnset kWhile, "while"
  turnoff
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    csoundEventString(csound, "i1 0 0.05", 0);
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));

    EXPECT_EQ(10, csoundGetControlChannel(csound, "up", nullptr));
    /* an unannotated k-prefixed loop variable runs at control rate */
    EXPECT_EQ(10, csoundGetControlChannel(csound, "prefix", nullptr));
    EXPECT_EQ(12, csoundGetControlChannel(csound, "step", nullptr));
    EXPECT_EQ(6, csoundGetControlChannel(csound, "down", nullptr));
    EXPECT_EQ(-1, csoundGetControlChannel(csound, "empty", nullptr));
    EXPECT_EQ(48, csoundGetControlChannel(csound, "pair", nullptr));
    EXPECT_EQ(csoundGetControlChannel(csound, "while", nullptr),
              csoundGetControlChannel(csound, "up", nullptr));
}

TEST_F (OrcCompileTests, RangeForLoopBoundsAndStepFallbacks)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    const char *orchestra = R"(
instr 1
  foo:i = 5
  for i in [0 ... foo - 1] do
  od
endin
instr 2
  a:i[] fillarray 1, 2, 3
  for i in [0 ... lenarray(a) - 1] do
  od
endin
instr 3
  for i in [0 ... 4, (2)] do
  od
endin
instr 4
  for i in [0 ... 4, +2] do
  od
endin
instr 5
  step:i = 2
  for i in [0 ... 4, step] do
  od
endin
instr 6
  for i in [0 ... 4, p4] do
  od
endin
instr 7
  for i in [0 ... 4, 2*1] do
  od
endin
instr 8
  for iv:i, kidx in [0 ... 2] do
  od
endin
instr 9
  for iv:i, idx in [0 ... 2] do
  od
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));

    /* Bounds may be expressions: the range still needs no array. The end
       expression is evaluated once, so lenarray appears but genarray does
       not. */
    for (int32_t instr : {1, 2}) {
        SCOPED_TRACE(instr);
        const auto names = instrument_opcodes(csound, instr);
        EXPECT_EQ(0, count_opcode(names, "genarray", 8));
        EXPECT_EQ(0, count_opcode(names, "##array_get", 11));
        EXPECT_EQ(1, count_opcode(names, "loople.i", 8));
    }

    /* Parenthesised and explicitly signed literal steps are literals. */
    for (int32_t instr : {3, 4}) {
        SCOPED_TRACE(instr);
        const auto names = instrument_opcodes(csound, instr);
        EXPECT_EQ(0, count_opcode(names, "genarray", 8));
        EXPECT_EQ(1, count_opcode(names, "loople.i", 8));
    }

    /* Anything else in the step keeps the array lowering, which owns the rate
       handling and the diagnostics. */
    for (int32_t instr : {5, 6, 7}) {
        SCOPED_TRACE(instr);
        const auto names = instrument_opcodes(csound, instr);
        EXPECT_EQ(1, count_opcode(names, "genarray", 8));
        EXPECT_EQ(0, count_opcode(names, "loople", 6));
        EXPECT_EQ(0, count_opcode(names, "loopge", 6));
    }

    /* A k-prefixed index name asks for control rate even when the value
       variable is i-rate, so the mixed loop keeps the array lowering. */
    {
        const auto names = instrument_opcodes(csound, 8);
        EXPECT_EQ(1, count_opcode(names, "genarray", 8));
        EXPECT_EQ(0, count_opcode(names, "loople", 6));
        EXPECT_EQ(1, count_opcode(names, "looplt.k", 8));
    }
    {
        const auto names = instrument_opcodes(csound, 9);
        EXPECT_EQ(0, count_opcode(names, "genarray", 8));
        EXPECT_EQ(1, count_opcode(names, "loople.i", 8));
    }
}

TEST_F (OrcCompileTests, testInitOnlyGeneratedGetterConsumers)
{
    const char* orchestra = R"(
struct GetterValue text:S, children:GetterValue[]
getterValues@global:GetterValue[] init 1
getterStrings@global:S[] fillarray "hello"
getterNumbers@global:k[] init 1

opcode GetterLength(input:S):i
  xout strlen(input)
endop
opcode GetterDiscard(input:S):void
  length:i = strlen(input)
endop
opcode GetterMember(index:i):i
  result:i = GetterLength(getterValues[index].text)
  xout result
endop
opcode GetterString(index:i):void
  GetterDiscard(getterStrings[index])
endop
opcode GetterChild(index:i):GetterValue
  xout getterValues[index].children[0]
endop
opcode GetterChildExplicit(index:i):GetterValue
  result:GetterValue init getterValues[index].children[0]
  xout result
endop
opcode GetterPerf(input:S):k
  result:k = strlenk(input)
  xout result
endop
opcode GetterPerfMember(index:i):k
  result:k = GetterPerf(getterValues[index].text)
  xout result
endop
opcode GetterPerfString(index:i):k
  result:k = GetterPerf(getterStrings[index])
  xout result
endop
opcode GetterPerfNumber(index:i):k
  xout getterNumbers[index]
endop
opcode GetterOutput(index:i):S
  xout getterValues[index].text
endop
)";

    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    const char* initNames[] = {"GetterMember", "GetterString", "GetterChild",
                              "GetterChildExplicit"};
    const char* initOutputs[] = {"i", "", ":GetterValue;", ":GetterValue;"};
    for (int i = 0; i < 4; ++i) {
        OENTRY* entry = find_opcode_new(csound, initNames[i], initOutputs[i], "i");
        ASSERT_NE(nullptr, entry) << initNames[i];
        EXPECT_EQ(nullptr, entry->perf) << initNames[i];
    }
    const char* perfNames[] = {"GetterPerfMember", "GetterPerfString",
                              "GetterPerfNumber", "GetterOutput"};
    for (int i = 0; i < 4; ++i) {
        OENTRY* entry = find_opcode_new(csound, perfNames[i], i == 3 ? "S" : "k", "i");
        ASSERT_NE(nullptr, entry) << perfNames[i];
        EXPECT_NE(nullptr, entry->perf) << perfNames[i];
    }
}

TEST_F (OrcCompileTests, testInitGetterRecursiveFrameReuse)
{
    const char* orchestra = R"(
struct BranchValue text:S
branchValues@global:BranchValue[] init 1
branch:BranchValue init "hello"
branchValues[0] init branch

opcode BranchLength(input:S):i
  xout strlen(input)
endop
opcode BranchRead():i
  result:i = BranchLength(branchValues[0].text)
  xout result
endop
opcode CountGetterBranches(depth:i):i
  length:i = BranchRead()
  result:i = length
  if (depth > 0) then
    left:i = CountGetterBranches(depth - 1)
    right:i = CountGetterBranches(depth - 1)
    result = left + right
  endif
  xout result
endop
instr 1
  result:i = CountGetterBranches(12)
  chnset result, "branch-result"
endin
)";

    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "i 1 0 1\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    int32_t error = 0;
    EXPECT_EQ(20480, csoundGetControlChannel(csound, "branch-result", &error));
    EXPECT_EQ(CSOUND_SUCCESS, error);

    OENTRY* entry = find_opcode_new(csound, "CountGetterBranches", "i", "i");
    ASSERT_NE(nullptr, entry);
    OPCODINFO* info = (OPCODINFO*)entry->useropinfo;
    ASSERT_NE(nullptr, info);
    int instances = 0;
    for (INSDS* frame = info->ip->instance; frame != nullptr;
         frame = frame->nxtinstance) {
        ++instances;
    }
    // Completed branches reuse frames; only recursion depth sets the bound.
    EXPECT_LE(instances, 16);
}

TEST_F (OrcCompileTests, testInitOnlyUdoWithLiteralOrGlobalCondition)
{
    const char* orchestra = R"(
yes@global:b = 1 < 2
on@global:B init 1

opcode CountWhileTrue(depth:i):i
  result:i = 1
  while true do
    if depth > 0 then
      left:i = CountWhileTrue(depth - 1)
      right:i = CountWhileTrue(depth - 1)
      result = left + right
    endif
    break
  od
  xout result
endop
opcode CountWhileFlag(depth:i):i
  result:i = 1
  flag:b = true
  while flag do
    if depth > 0 then
      left:i = CountWhileFlag(depth - 1)
      right:i = CountWhileFlag(depth - 1)
      result = left + right
    endif
    break
  od
  xout result
endop
opcode CountIfTrue(depth:i):i
  result:i = 1
  if true then
    if depth > 0 then
      left:i = CountIfTrue(depth - 1)
      right:i = CountIfTrue(depth - 1)
      result = left + right
    endif
  endif
  xout result
endop
opcode CountIfGlobal(depth:i):i
  result:i = 1
  if yes then
    if depth > 0 then
      left:i = CountIfGlobal(depth - 1)
      right:i = CountIfGlobal(depth - 1)
      result = left + right
    endif
  endif
  xout result
endop
opcode WhileTruek(depth:i):i
  result:i = depth
  while truek do
    break
  od
  xout result
endop
opcode IfGlobalB(depth:i):i
  result:i = depth
  if on then
    result = depth + 1
  endif
  xout result
endop
instr 1
  chnset CountWhileTrue(8), "while-true"
  chnset CountWhileFlag(8), "while-flag"
  chnset CountIfTrue(8), "if-true"
  chnset CountIfGlobal(8), "if-global"
endin
)";

    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "i 1 0 1\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));

    // A b condition, a literal or a global as much as a local, is read at
    // init: the UDO stays init-only, and a recursion reuses its frames.
    const char* initOnly[][2] = {{"CountWhileTrue", "while-true"},
                                 {"CountWhileFlag", "while-flag"},
                                 {"CountIfTrue", "if-true"},
                                 {"CountIfGlobal", "if-global"}};
    for (auto& udo : initOnly) {
        SCOPED_TRACE(udo[0]);
        int32_t error = 0;
        EXPECT_EQ(256, csoundGetControlChannel(csound, udo[1], &error));
        EXPECT_EQ(CSOUND_SUCCESS, error);
        OENTRY* entry = find_opcode_new(csound, udo[0], "i", "i");
        ASSERT_NE(nullptr, entry);
        EXPECT_EQ(nullptr, entry->perf);
        OPCODINFO* info = (OPCODINFO*)entry->useropinfo;
        ASSERT_NE(nullptr, info);
        int instances = 0;
        for (INSDS* frame = info->ip->instance; frame != nullptr;
             frame = frame->nxtinstance) {
            ++instances;
        }
        EXPECT_LE(instances, 16);
    }

    // A B condition, truek or a global, is read at performance.
    OENTRY* truek = find_opcode_new(csound, "WhileTruek", "i", "i");
    OENTRY* globalB = find_opcode_new(csound, "IfGlobalB", "i", "i");
    ASSERT_NE(nullptr, truek);
    ASSERT_NE(nullptr, globalB);
    EXPECT_NE(nullptr, truek->perf);
    EXPECT_NE(nullptr, globalB->perf);
}

TEST_F (OrcCompileTests, UdosAtParentSampleRateDoNotAllocateConverters)
{
    const char* orchestra = R"(
sr = 64
ksmps = 8
nchnls = 1
0dbfs = 1
opcode SameRate(signal:a):a
  xout signal * 2
endop
opcode SmallerBlock(signal:a):a
  setksmps 2
  xout signal * 2
endop
instr 1
  input:a = 0.25
  out SameRate(input) + SmallerBlock(input)
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "i 1 0 1\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    EXPECT_EQ(FL(1.0), csoundGetSpout(csound)[0]);

    for (const char* name : {"SameRate", "SmallerBlock"}) {
        SCOPED_TRACE(name);
        OENTRY* entry = find_opcode_new(csound, name, "a", "a");
        ASSERT_NE(nullptr, entry);
        OPCODINFO* info = (OPCODINFO*)entry->useropinfo;
        ASSERT_NE(nullptr, info->ip->instance);
        OPCOD_IOBUFS* buffers = (OPCOD_IOBUFS*)info->ip->instance->opcod_iobufs;
        ASSERT_NE(nullptr, buffers);
        UOPCODE* call = (UOPCODE*)buffers->uopcode_struct;
        ASSERT_NE(nullptr, call);
        EXPECT_EQ(nullptr, call->cvt_in);
        EXPECT_EQ(nullptr, call->cvt_out);
    }
}

TEST_F (OrcCompileTests, UdoConvertersFollowRateChangesAndTurnoff)
{
    const char* orchestra = R"(
sr = 64
ksmps = 8
nchnls = 1
0dbfs = 1
opcode ResampledGain(signal:a, factor:i):a
  oversample factor, 3, 3
  xout signal * 2
endop
instr 1
  cycle:k timeinstk
  factor:k init 2
  if cycle == 4 then
    factor = 1
    reinit SET_RATE
  elseif cycle == 7 then
    factor = 2
    reinit SET_RATE
  elseif cycle == 10 then
    turnoff
  endif
  input:a = 0.25
SET_RATE:
  result:a = ResampledGain(input, i(factor))
  rireturn
  out result
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "i 1 0 2\nf 0 2\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));

    UOPCODE* call = nullptr;
    for (int cycle = 1; cycle <= 10; ++cycle) {
        SCOPED_TRACE(cycle);
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
        if (call == nullptr) {
            OENTRY* entry = find_opcode_new(csound, "ResampledGain", "a", "ai");
            ASSERT_NE(nullptr, entry);
            OPCODINFO* info = (OPCODINFO*)entry->useropinfo;
            ASSERT_NE(nullptr, info->ip->instance);
            OPCOD_IOBUFS* buffers = (OPCOD_IOBUFS*)info->ip->instance->opcod_iobufs;
            ASSERT_NE(nullptr, buffers);
            call = (UOPCODE*)buffers->uopcode_struct;
            ASSERT_NE(nullptr, call);
        }
        if ((cycle >= 4 && cycle <= 6) || cycle == 10) {
            EXPECT_EQ(nullptr, call->cvt_in);
            EXPECT_EQ(nullptr, call->cvt_out);
        } else {
            ASSERT_NE(nullptr, call->cvt_in);
            ASSERT_NE(nullptr, call->cvt_out);
            EXPECT_NE(nullptr, call->cvt_in[0]);
            EXPECT_NE(nullptr, call->cvt_out[0]);
        }
        // Each converter has settled by the third block after initialization.
        if (cycle % 3 == 0)
            EXPECT_NEAR(0.5, csoundGetSpout(csound)[0], 1e-6);
    }
    EXPECT_EQ(0, csoundErrCnt(csound));
}

/* A reinit that runs xout or xin again makes that argument's converters
   anew. The ones it replaces were kept until a reset: a converter's blocks
   for every reinit, and libsamplerate's state outside them. */
TEST_F (OrcCompileTests, UdoReinitFreesTheConvertersItReplaces)
{
    const char* orchestra = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
giMode init 0
opcode OutAgain, a, a
  oversample 2, giMode
  aIn xin
  aOut = aIn * 0.5
  kCycle timeinstk
  if kCycle % 2 == 0 then
    reinit Again
  endif
Again:
  chnset chnget:i("passes") + 1, "passes"
  xout aOut
  rireturn
endop
opcode InAgain, a, a
  oversample 2, giMode
Again:
  chnset chnget:i("passes") + 1, "passes"
  aIn xin
  rireturn
  kCycle timeinstk
  if kCycle % 2 == 0 then
    reinit Again
  endif
  xout aIn * 0.5
endop
instr 1
  giMode = p4
  aSig poscil 0.1, 440
  if p5 == 0 then
    aOut OutAgain aSig
  else
    aOut InAgain aSig
  endif
  out aOut
endin
)";
    /* Converter 0 is libsamplerate's, 4 Csound's linear one. */
    for (const char* side : {"xout", "xin"}) {
        for (int mode : {0, 4}) {
            SCOPED_TRACE(std::string(side) + ", converter " +
                         std::to_string(mode));
            CSOUND* cs = csoundCreate(NULL, NULL);
            ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(cs, "-n -d -m0"));
            ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(cs, orchestra));
            const std::string note = "i 1 0 1 " + std::to_string(mode) +
                (strcmp(side, "xout") == 0 ? " 0" : " 1");
            csoundReadScore(cs, note.c_str());
            ASSERT_EQ(CSOUND_SUCCESS, csoundStart(cs));
            for (int i = 0; i < 4; ++i)
                ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(cs));
            int32_t error = 0;
            const cs_float passes = csoundGetControlChannel(cs, "passes",
                                                            &error);
            const size_t blocks = csound_tracked_block_count(cs);
            for (int i = 0; i < 20; ++i)
                ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(cs));
            /* One reinit for each caller k-period. */
            EXPECT_EQ(passes + 20, csoundGetControlChannel(cs, "passes",
                                                           &error));
            EXPECT_EQ(blocks, csound_tracked_block_count(cs));
            EXPECT_EQ(0, csoundErrCnt(cs));
            csoundDestroy(cs);
        }
    }
}

TEST_F (OrcCompileTests, testCompile)
{
    int32_t result, compile_again = 0;
    const char* instrument =
        "instr 1 \n"
        "k1 expon p4, p3, p4*0.001 \n"
        "a1 randi  k1, p5   \n"
        "out  a1   \n"
        "endin \n";

    const char* instrument2 =
        "instr 2 \n"
        "k1 expon p4, p3, p4*0.001 \n"
        "a1 vco2  k1, p5   \n"
        "out  a1   \n"
        "endin \n"
        "event_i \"i\",2, 0.5, 2, 10000, 800 \n";

    result = csoundCompileOrc(csound, instrument);
    ASSERT_TRUE (result == 0);
    csoundReadScore(csound,  "i 1 0  1 10000 5000\n i 1 3 1 10000 1000\n");
    result = csoundStart(csound);
    ASSERT_TRUE (result == 0);

    while(!result)
    {
        result = csoundPerformKsmps(csound);

        if(!compile_again)
        {
            /* new compilation */
            csoundCompileOrc(csound, instrument2);
            /* schedule an event on instr2 */
            csoundReadScore(csound, "i2 1 1 10000 110 \n i2 + 1 1000 660");
            compile_again = 1;
        }
    }
}

TEST_F (OrcCompileTests, testNestedExpressionFailurePropagates)
{
    const char *instrument =
        "instr 1\n"
        "  iresult = abs(missing[0] + 1)\n"
        "endin\n";

    ASSERT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, instrument));
}

TEST_F (OrcCompileTests, testRejectsKRateIndexStructAggregateInit)
{
    const char *instrument = R"(
struct Box value:i

instr 1
  first:Box init 10
  second:Box init 20
  boxes:Box[] fillarray first, second
  index:k = 1
  copy:Box init boxes[index]
endin
)";

    ASSERT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, instrument));
}

TEST_F (OrcCompileTests, testRejectsKRateExpressionStructAggregateInit)
{
    const char *instrument = R"(
struct Box value:i

instr 1
  box:Box init 37
  boxes:Box[] fillarray box
  index:k init 0
  copy:Box init boxes[index + 0]
endin
)";

    ASSERT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, instrument));
}

TEST_F (OrcCompileTests, testRejectsKInitializedOutputStructAggregateInit)
{
    const char *instrument = R"(
struct Box value:i

opcode InitializedIndex, K, 0
  index:k init 1
  xout index
endop

instr 1
  first:Box init 10
  second:Box init 20
  boxes:Box[] fillarray first, second
  copy:Box init boxes[InitializedIndex()]
endin
)";

    ASSERT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, instrument));
}

TEST_F (OrcCompileTests, testRejectsKRateStructMemberAggregateInit)
{
    const char *instrument = R"(
struct Box value:i
struct Selection index:k

instr 1
  box:Box init 37
  boxes:Box[] fillarray box
  selection:Selection init 0
  copy:Box init boxes[selection.index]
endin
)";

    ASSERT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, instrument));
}

TEST_F (OrcCompileTests, testRejectsKArrayElementStructAggregateInit)
{
    const char *instrument = R"(
struct Box value:i

instr 1
  box:Box init 37
  boxes:Box[] fillarray box
  indices:k[] fillarray 0
  index:i init 0
  copy:Box init boxes[indices[index]]
endin
)";

    ASSERT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, instrument));
}

TEST_F (OrcCompileTests, testRejectsKRateIndexNestedStructAggregateInit)
{
    const char *instrument = R"(
struct Inner value:i
struct Outer inner:Inner

instr 1
  inner:Inner init 37
  outer:Outer init inner
  outers:Outer[] fillarray outer
  index:k init 0
  copy:Inner init outers[index].inner
endin
)";

    ASSERT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, instrument));
}

TEST_F (OrcCompileTests, testRejectsKRateIndexInitConsumer)
{
    const char *instrument = R"(
struct Box value:i

opcode PrintAt(items:Box[], index:k):void
  printfi "VALUE=%f\n", 1, items[index].value
endop

instr 1
  box:Box init 37
  boxes:Box[] fillarray box
  index:k init 0
  PrintAt(boxes, index)
endin
)";

    ASSERT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, instrument));
}

class StructInitConditionTests
    : public OrcCompileTests,
      public ::testing::WithParamInterface<const char *> {};

TEST_P (StructInitConditionTests, rejectsPerformanceRead)
{
    std::string orchestra = R"(
struct Box value:i
instr 1
  box:Box init 37
  boxes:Box[] fillarray box
  index:k init 0
)";
    orchestra += GetParam();
    orchestra += "\nendin\n";
    csoundCreateMessageBuffer(csound, 0);
    EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra.c_str()));
    std::string messages;
    while (csoundGetMessageCnt(csound) > 0) {
        messages += csoundGetFirstMessage(csound);
        csoundPopFirstMessage(csound);
    }
    EXPECT_NE(std::string::npos,
              messages.find("struct array index must be i-rate during init"));
    csoundDestroyMessageBuffer(csound);
}

TEST_P (StructInitConditionTests, acceptsInitRead)
{
    std::string orchestra = R"(
struct Box value:i
instr 1
  box:Box init 37
  boxes:Box[] fillarray box
  index:i init 0
)";
    orchestra += GetParam();
    orchestra += "\nendin\n";
    EXPECT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra.c_str()));
}

INSTANTIATE_TEST_SUITE_P(
    Expressions, StructInitConditionTests,
    ::testing::Values(
        "if ((boxes[index].value + 0) > 0) ithen\n prints \"yes\"\n endif",
        "if (0 < (boxes[index].value + 0)) ithen\n prints \"yes\"\n endif",
        "if (((boxes[index].value + 0) > 0) && (1 < 2)) ithen\n"
        " prints \"yes\"\n endif",
        "if ((1 < 2) && ((boxes[index].value + 0) > 0)) ithen\n"
        " prints \"yes\"\n endif",
        "value:i = (((boxes[index].value + 0) > 0) ? 1 : 2)",
        "if ((boxes[index].value + 0) > 0) igoto done\n done:",
        "if (1 > 2) ithen\n prints \"no\"\n"
        " elseif ((boxes[index].value + 0) > 0) ithen\n prints \"yes\"\n endif"));

TEST_F (OrcCompileTests, testRejectsPerformanceStructReadByInitUdo)
{
    const char *orchestra = R"(
struct Box value:i
declare PrintBox(item:Box):()

instr 1
  box:Box init 37
  boxes:Box[] fillarray box
  index:k init 0
  PrintBox boxes[index]
endin

opcode PrintBox(item:Box):void
  printfi "VALUE=%f\n", 1, item.value
endop
)";

    csoundCreateMessageBuffer(csound, 0);
    EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    std::string messages;
    while (csoundGetMessageCnt(csound) > 0) {
        messages += csoundGetFirstMessage(csound);
        csoundPopFirstMessage(csound);
    }
    EXPECT_NE(std::string::npos,
              messages.find("init-only UDO PrintBox cannot take a "
                            "performance-only struct array read"));
    csoundDestroyMessageBuffer(csound);
}

TEST_F (OrcCompileTests, testRejectsNestedPerformanceStructReadByInitUdo)
{
    const char *orchestra = R"(
struct Box value:i
struct Holder item:Box
opcode PrintBox(item:Box):void
  printfi "VALUE=%f\n", 1, item.value
endop

instr 1
  box:Box init 37
  holder:Holder init box
  holders:Holder[] fillarray holder
  index:k init 0
  PrintBox holders[index].item
endin
)";

    EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
}

class StringArrayInitConsumerTests
    : public OrcCompileTests,
      public ::testing::WithParamInterface<const char *> {};

TEST_P (StringArrayInitConsumerTests, rejectsPerformanceRead)
{
    std::string orchestra =
        "declare PrintWord(word:S):()\n"
        "instr 1\n"
        "  Swords[] fillarray \"first\", \"changed\"\n"
        "  kIndex init 1\n"
        "  ";
    orchestra += GetParam();
    orchestra += "\nendin\n"
                 "opcode PrintWord(word:S):void\n"
                 "  prints \"%s\", word\n"
                 "endop\n";
    csoundCreateMessageBuffer(csound, 0);
    EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra.c_str()));
    std::string messages;
    while (csoundGetMessageCnt(csound) > 0) {
        messages += csoundGetFirstMessage(csound);
        csoundPopFirstMessage(csound);
    }
    EXPECT_NE(std::string::npos, messages.find("performance-only string array read"));
    EXPECT_NE(std::string::npos, messages.find("i(kIndex)"));
    EXPECT_NE(std::string::npos, messages.find("performance-time consumer"));
    EXPECT_NE(std::string::npos, messages.find("line 5"));
    csoundDestroyMessageBuffer(csound);
}

TEST_P (StringArrayInitConsumerTests, acceptsExplicitInitRead)
{
    std::string statement = GetParam();
    size_t index = statement.find("[kIndex]");
    ASSERT_NE(std::string::npos, index);
    statement.replace(index, strlen("[kIndex]"), "[i(kIndex)]");
    std::string orchestra =
        "declare PrintWord(word:S):()\n"
        "instr 1\n"
        "  Swords[] fillarray \"first\", \"changed\"\n"
        "  kIndex init 1\n" + statement + "\nendin\n"
        "opcode PrintWord(word:S):void\n"
        "  prints \"%s\", word\n"
        "endop\n";
    EXPECT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra.c_str()));
}

INSTANTIATE_TEST_SUITE_P(
    StringArrays, StringArrayInitConsumerTests,
    ::testing::Values(
        "prints \"INIT=[%s]\\n\", Swords[kIndex]",
        "printfi \"INIT=[%s]\\n\", 1, Swords[kIndex]",
        "Scopy strcpy Swords[kIndex]",
        "Scopy = strcpy(Swords[kIndex])",
        "Scopy init Swords[kIndex]",
        "printf \"LENGTH=%d\\n\", 1, strlen(Swords[kIndex])",
        "PrintWord Swords[kIndex]"));

/* = between two types it has no entry for resolves to =.generic, which
   copies a value into a variable of its own type. Such an = stopped each note
   that reached it at init, and now fails the compile, even in an instrument
   no note reaches. */
class AssignmentTypeTests
    : public OrcCompileTests,
      public ::testing::WithParamInterface<std::tuple<const char *,
                                                      const char *>> {};

TEST_P (AssignmentTypeTests, rejectsTypesItCannotCopy)
{
    std::string orchestra = R"(
struct Flag on:b
struct Holder flags:b[]
struct Box value:i
struct AudioValue value:a

instr 2
  kValue:k init 1
  held:B = kValue > 0
  flags:b[] fillarray false, true
  kIndex:k init 1
  flag:Flag init
  holder:Holder init
  boxes:Box[] init 2
  flagArray:Flag[] init 2
  sound:AudioValue init
  sounds:AudioValue[] init 2
  )";
    orchestra += std::get<0>(GetParam());
    orchestra += "\nendin\n";
    csoundCreateMessageBuffer(csound, 0);
    EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra.c_str()));
    std::string messages;
    while (csoundGetMessageCnt(csound) > 0) {
        messages += csoundGetFirstMessage(csound);
        csoundPopFirstMessage(csound);
    }
    EXPECT_NE(std::string::npos, messages.find(std::get<1>(GetParam())))
        << messages;
    csoundDestroyMessageBuffer(csound);
}

INSTANTIATE_TEST_SUITE_P(
    Assignments, AssignmentTypeTests,
    ::testing::Values(
        std::make_tuple("x:b = held", "cannot assign B to x, which is b"),
        std::make_tuple("i1:i = kValue", "cannot assign k to i1, which is i"),
        std::make_tuple("S1:S = held", "cannot assign B to S1, which is S"),
        std::make_tuple("a1:a = \"text\"", "cannot assign S to a1, which is a"),
        std::make_tuple("value:b = flags[kIndex]",
                        "cannot assign B to value, which is b"),
        std::make_tuple("value:b = (p4 > 0) ? flags[kIndex] : false",
                        "cannot assign k to value, which is b"),
        std::make_tuple("flags[kIndex] = kValue > 0",
                        "cannot assign B to b, line"),
        std::make_tuple("holder.flags[kIndex] = kValue > 0",
                        "cannot assign B to b, line"),
        std::make_tuple("flag.on = kValue > 0",
                        "cannot assign B to b, line"),
        std::make_tuple("boxes[1].value = kValue",
                        "cannot assign k to i, line"),
        std::make_tuple("boxes[1].value = boxes[kIndex].value",
                        "struct array index must be i-rate during init"),
        std::make_tuple("flagArray[1].on = kValue > 0",
                        "cannot assign B to b, line"),
        std::make_tuple("sound.value = \"text\"",
                        "cannot assign S to a, line"),
        std::make_tuple("sounds[1].value = \"text\"",
                        "cannot assign S to a, line"),
        std::make_tuple("sounds[kIndex].value = \"text\"",
                        "cannot assign S to a, line")));

/* What =.generic copies still compiles: two values of one type, and a
   boolean for an a, which is read as a number first. */
TEST_F (OrcCompileTests, testAcceptsAssignmentsItCanCopy)
{
    const char *orchestra = R"(
struct Point x:k, y:k

instr 1
  kValue:k init 1
  held:B = kValue > 0
  copy:B = held
  first:Point init 1, 2
  second:Point = first
  a1 = true
  a2 = held
endin
)";

    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
}

/* A statement is verified again once its expressions are expanded, or a
   boolean argument is converted to a number, and warned each time that its
   opcode is deprecated. */
TEST_F (OrcCompileTests, testDeprecatedOpcodeWarnsOnce)
{
    for (const char *statement : {"  values:i[] array 1 + 2, 3\n",
                                  "  flag:b = 1 < 2\n"
                                  "  values:i[] array flag, 3\n"}) {
        CSOUND *instance = csoundCreate(NULL, NULL);
        std::string orchestra = std::string("instr 1\n") + statement +
                                "endin\n";
        std::string messages;
        size_t count = 0, at = 0;
        csoundSetOption(instance, "-n");
        csoundCreateMessageBuffer(instance, 0);
        EXPECT_EQ(CSOUND_SUCCESS,
                  csoundCompileOrc(instance, orchestra.c_str()));
        while (csoundGetMessageCnt(instance) > 0) {
            messages += csoundGetFirstMessage(instance);
            csoundPopFirstMessage(instance);
        }
        while ((at = messages.find("opcode array is deprecated", at)) !=
               std::string::npos) {
            count++;
            at++;
        }
        EXPECT_EQ(1u, count) << statement << messages;
        csoundDestroyMessageBuffer(instance);
        csoundDestroy(instance);
    }
}

TEST_F (OrcCompileTests, testStringArrayInitAndPerformanceValues)
{
    const char *orchestra = R"(
sr = 48000
ksmps = 32
nchnls = 1
opcode PrintWord(word:S):void
  printf "UDO=[%s]\n", 1, word
endop
instr 1
  Swords[] fillarray "first", "changed"
  kIndex init 1
  prints "INIT=[%s]\n", Swords[i(kIndex)]
  Scopy strcpy Swords[i(kIndex)]
  prints "COPY=[%s]\n", Scopy
  Svalue = Swords[kIndex]
  printf "PERF=[%s]\n", kIndex + 1, Swords[kIndex]
  printf "ASSIGN=[%s]\n", kIndex + 1, Svalue
  PrintWord Swords[kIndex]
  printtype Swords[kIndex]
  kIndex = 0
endin
)";
    csoundCreateMessageBuffer(csound, 0);
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "i 1 0 0.01\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    std::string messages;
    while (csoundGetMessageCnt(csound) > 0) {
        messages += csoundGetFirstMessage(csound);
        csoundPopFirstMessage(csound);
    }
    for (const char *expected : {"INIT=[changed]", "COPY=[changed]",
                                "PERF=[changed]", "PERF=[first]",
                                "ASSIGN=[changed]", "ASSIGN=[first]",
                                "UDO=[changed]"}) {
        EXPECT_NE(std::string::npos, messages.find(expected)) << expected;
    }
    csoundDestroyMessageBuffer(csound);
}

TEST_F (OrcCompileTests, testReuse)
{
    int32_t result;
    const char* instrument =
        "instr 1 \n"
        "k1 expon p4, p3, p4*0.001 \n"
        "a1 randi  k1, p5   \n"
        "out  a1   \n"
        "endin \n";

    result = csoundCompileOrc(csound, instrument);
    ASSERT_TRUE(result == 0);
    csoundReadScore(csound,  "i 1 0  1 10000 5000\n");
    result = csoundStart(csound);
    ASSERT_TRUE(result == 0);
    while(csoundPerformKsmps(csound) == 0);
    csoundReset(csound);
    result = csoundCompileOrc(csound, instrument);
    csoundRewindScore(csound);
    csoundReadScore(csound,  "i 1 0  1 10000 5000\n");

    while(csoundPerformKsmps(csound) == 0);
    csoundReset(csound);
    result = csoundCompileOrc(csound, instrument);
    csoundRewindScore(csound);
    csoundReadScore(csound,  "i 1 0  1 10000 5000\n i 1 3 1 10000 1000\n");

    while(csoundPerformKsmps(csound) == 0);
}

TEST_F (OrcCompileTests, testLineNumber)
{
    const char* instrument =
        "instr 1 \n"
        "k1 expon p4, p3, p4*0.001 \n"
        "a1 randi  k1, p5   \n"
        "out  a1   \n"
        "endin \n";

    TREE *tree = csoundParseOrc(csound, instrument);
    ASSERT_TRUE(tree != NULL);
}
#if 0
// Helper to dump AST tree for debugging column number tests
static void dump_tree(TREE *t, int depth) {
    if (!t) return;
    for (int i = 0; i < depth; i++) printf("  ");
    printf("type=%d line=%d", t->type, t->line);
    if (t->value) {
        printf(" lexeme=\"%s\" cols=%u-%u",
               t->value->lexeme ? t->value->lexeme : "(null)",
               t->value->first_column, t->value->last_column);
    }
    printf("\n");
    if (t->left) {
        for (int i = 0; i < depth; i++) printf("  ");
        printf(" LEFT:\n");
        dump_tree(t->left, depth + 1);
    }
    if (t->right) {
        for (int i = 0; i < depth; i++) printf("  ");
        printf(" RIGHT:\n");
        dump_tree(t->right, depth + 1);
    }
    if (t->next) {
        dump_tree(t->next, depth);
    }
}
#endif

// Test basic column number tracking on tokens
TEST_F (OrcCompileTests, testColumnNumbers)
{
    //          col: 123456789
    const char *orc = "instr 1\n"        // line 1: "1" at col 7
                      "k1 = 440\n"       // line 2: "k1" cols 1-2, "440" cols 6-8
                      "endin\n";

    TREE *tree = csoundParseOrc(csound, orc);
    ASSERT_TRUE(tree != NULL);

    // csoundParseOrc returns a root node (type=0);
    // the instr block is linked via ->next
    TREE *instr = tree->next;
    ASSERT_TRUE(instr != NULL);

    // LEFT child: instrument number "1"
    ASSERT_TRUE(instr->left != NULL);
    ASSERT_TRUE(instr->left->value != NULL);
    ASSERT_STREQ("1", instr->left->value->lexeme);
    ASSERT_EQ(7u, instr->left->value->first_column);
    ASSERT_EQ(7u, instr->left->value->last_column);

    // RIGHT child: the body "k1 = 440"
    TREE *body = instr->right;
    ASSERT_TRUE(body != NULL);

    // body LEFT: "k1" identifier
    ASSERT_TRUE(body->left != NULL);
    ASSERT_TRUE(body->left->value != NULL);
    ASSERT_STREQ("k1", body->left->value->lexeme);
    ASSERT_EQ(1u, body->left->value->first_column);
    ASSERT_EQ(2u, body->left->value->last_column);

    // body RIGHT: "440" number
    ASSERT_TRUE(body->right != NULL);
    ASSERT_TRUE(body->right->value != NULL);
    ASSERT_STREQ("440", body->right->value->lexeme);
    ASSERT_EQ(6u, body->right->value->first_column);
    ASSERT_EQ(8u, body->right->value->last_column);

    csoundDeleteTree(csound, tree);
}

TEST_F(OrcCompileTests, DeletingAnUncompiledTreeReleasesParserState)
{
    TREE* tree = csoundParseOrc(csound,
        "opcode AddOne, k, k\n"
        "  kx xin\n"
        "  xout kx + 1\n"
        "endop\n"
        "instr 1\n"
        "  kLocal = AddOne(1)\n"
        "endin\n");
    ASSERT_NE(nullptr, tree);
    ASSERT_NE(nullptr, tree->markup);
    ASSERT_NE(nullptr, tree->next);
    ASSERT_NE(nullptr, tree->next->markup);
    ASSERT_NE(nullptr, tree->next->next);
    ASSERT_NE(nullptr, tree->next->next->markup);
    struct Allocations {
        decltype(CSOUND::Free) free;
        void* typeTable;
        void* udoPool;
        void* instrumentPool;
    } allocations{csound->Free, tree->markup, tree->next->markup,
                  tree->next->next->markup};
    csoundSetHostData(csound, &allocations);
    csound->Free = [](CSOUND* cs, void* pointer) {
        auto* state = static_cast<Allocations*>(csoundGetHostData(cs));
        if (pointer == state->typeTable)
            state->typeTable = nullptr;
        if (pointer == state->udoPool)
            state->udoPool = nullptr;
        if (pointer == state->instrumentPool)
            state->instrumentPool = nullptr;
        state->free(cs, pointer);
    };
    csoundDeleteTree(csound, tree);
    csound->Free = allocations.free;
    csoundSetHostData(csound, nullptr);
    EXPECT_EQ(nullptr, allocations.typeTable);
    EXPECT_EQ(nullptr, allocations.udoPool);
    EXPECT_EQ(nullptr, allocations.instrumentPool);
}

// Test that column numbers reset correctly across multiple lines
TEST_F (OrcCompileTests, testColumnNumbersMultiLine)
{
    //          col: 123456789012345
    const char *orc = "instr 1\n"
                      "k1 = 100\n"       // line 2: "k1" cols 1-2
                      "k2 = 200\n"       // line 3: "k2" cols 1-2 (reset from prev line)
                      "endin\n";

    TREE *tree = csoundParseOrc(csound, orc);
    ASSERT_TRUE(tree != NULL);

    TREE *instr = tree->next;
    ASSERT_TRUE(instr != NULL);
    ASSERT_TRUE(instr->right != NULL);

    // First statement: k1
    TREE *stmt1 = instr->right;
    ASSERT_TRUE(stmt1->left != NULL && stmt1->left->value != NULL);
    ASSERT_STREQ("k1", stmt1->left->value->lexeme);
    ASSERT_EQ(1u, stmt1->left->value->first_column);
    ASSERT_EQ(2u, stmt1->left->value->last_column);

    // Second statement: k2 (via stmt1->next)
    TREE *stmt2 = stmt1->next;
    ASSERT_TRUE(stmt2 != NULL);
    ASSERT_TRUE(stmt2->left != NULL && stmt2->left->value != NULL);
    ASSERT_STREQ("k2", stmt2->left->value->lexeme);
    ASSERT_EQ(1u, stmt2->left->value->first_column);
    ASSERT_EQ(2u, stmt2->left->value->last_column);

    // Verify the values too
    ASSERT_TRUE(stmt1->right != NULL && stmt1->right->value != NULL);
    ASSERT_STREQ("100", stmt1->right->value->lexeme);
    ASSERT_EQ(6u, stmt1->right->value->first_column);
    ASSERT_EQ(8u, stmt1->right->value->last_column);

    ASSERT_TRUE(stmt2->right != NULL && stmt2->right->value != NULL);
    ASSERT_STREQ("200", stmt2->right->value->lexeme);
    ASSERT_EQ(6u, stmt2->right->value->first_column);
    ASSERT_EQ(8u, stmt2->right->value->last_column);

    csoundDeleteTree(csound, tree);
}

// Test column tracking through xstr ({{ }}) multi-line strings
// BUG: <xstr> newline rule does not reset yycolumn, so the column
// reported for the STRING_TOKEN (at the closing }}) is wrong.
TEST_F (OrcCompileTests, testColumnNumbersXstr)
{
    const char *orc = "instr 1\n"                 // line 1
                      "Sval = {{\n"                // line 2: Sval col 1-4
                      "hello\n"                    // line 3: inside string
                      "}}\n"                       // line 4: }} at cols 1-2
                      "k1 = 440\n"                 // line 5
                      "endin\n";

    TREE *tree = csoundParseOrc(csound, orc);
    ASSERT_TRUE(tree != NULL);

    TREE *instr = tree->next;
    ASSERT_TRUE(instr != NULL);
    ASSERT_TRUE(instr->right != NULL);

    // First statement: Sval = {{ ... }}
    TREE *stmt1 = instr->right;
    ASSERT_TRUE(stmt1->left != NULL && stmt1->left->value != NULL);
    ASSERT_STREQ("Sval", stmt1->left->value->lexeme);
    ASSERT_EQ(1u, stmt1->left->value->first_column);
    ASSERT_EQ(4u, stmt1->left->value->last_column);

    // The STRING_TOKEN (right child) should have columns of the
    // closing }} which is at columns 1-2 on its line.
    // BUG: without yycolumn reset in <xstr> newline, this will be 17-18
    ASSERT_TRUE(stmt1->right != NULL && stmt1->right->value != NULL);
    ASSERT_EQ(1u, stmt1->right->value->first_column);
    ASSERT_EQ(2u, stmt1->right->value->last_column);

    // Second statement: k1 = 440 (should be correct regardless,
    // since the newline after }} hits the INITIAL rule)
    TREE *stmt2 = stmt1->next;
    ASSERT_TRUE(stmt2 != NULL);
    ASSERT_TRUE(stmt2->left != NULL && stmt2->left->value != NULL);
    ASSERT_STREQ("k1", stmt2->left->value->lexeme);
    ASSERT_EQ(1u, stmt2->left->value->first_column);
    ASSERT_EQ(2u, stmt2->left->value->last_column);

    csoundDeleteTree(csound, tree);
}

// Test column tracking through rstr (R{ }R) multi-line strings.
// The <rstr> newline rule was already fixed with yycolumn = 1.
TEST_F (OrcCompileTests, testColumnNumbersRstr)
{
    //                                        R{ starts rstr
    const char *orc = "instr 1\n"                 // line 1
                      "Sval = R{\n"                // line 2: Sval col 1-4
                      "hello\n"                    // line 3: inside string
                      "}R\n"                       // line 4: }R at cols 1-2
                      "k1 = 440\n"                 // line 5
                      "endin\n";

    TREE *tree = csoundParseOrc(csound, orc);
    ASSERT_TRUE(tree != NULL);

    TREE *instr = tree->next;
    ASSERT_TRUE(instr != NULL);
    ASSERT_TRUE(instr->right != NULL);

    // First statement: Sval = R{ ... }R
    TREE *stmt1 = instr->right;
    ASSERT_TRUE(stmt1->left != NULL && stmt1->left->value != NULL);
    ASSERT_STREQ("Sval", stmt1->left->value->lexeme);

    // The STRING_TOKEN for rstr: }R at cols 1-2 on its line
    ASSERT_TRUE(stmt1->right != NULL && stmt1->right->value != NULL);
    ASSERT_EQ(1u, stmt1->right->value->first_column);
    ASSERT_EQ(2u, stmt1->right->value->last_column);

    // k1 after the rstr
    TREE *stmt2 = stmt1->next;
    ASSERT_TRUE(stmt2 != NULL);
    ASSERT_TRUE(stmt2->left != NULL && stmt2->left->value != NULL);
    ASSERT_STREQ("k1", stmt2->left->value->lexeme);
    ASSERT_EQ(1u, stmt2->left->value->first_column);
    ASSERT_EQ(2u, stmt2->left->value->last_column);

    csoundDeleteTree(csound, tree);
}

// Test that error messages contain column information
TEST_F (OrcCompileTests, testColumnNumbersInErrors)
{
    csoundCreateMessageBuffer(csound, 0);

    // Deliberate error: unknown opcode at a known column position
    //          col: 1234567890123456
    const char *orc = "instr 1\n"
                      "k1 badopcode 440\n"  // "badopcode" at cols 4-12
                      "endin\n";

    csoundCompileOrc(csound, orc);

    // Scan message buffer for column info
    bool found_column = false;
    while (csoundGetMessageCnt(csound)) {
        const char *msg = csoundGetFirstMessage(csound);
        if (msg && strstr(msg, "columns")) {
            found_column = true;
            printf("Error message with columns: %s\n", msg);
        }
        csoundPopFirstMessage(csound);
    }
    ASSERT_TRUE(found_column);
}

// Test that "unable to find opcode" error includes correct column range
TEST_F (OrcCompileTests, testErrorMsgUnknownOpcodeColumns)
{
    csoundCreateMessageBuffer(csound, 0);

    //          col: 1234567890123456
    const char *orc = "instr 1\n"
                      "k1 badopcode 440\n"  // "badopcode" at cols 4-12
                      "endin\n";

    csoundCompileOrc(csound, orc);

    // Collect all messages into one string for easier matching
    std::string allMessages;
    while (csoundGetMessageCnt(csound)) {
        const char *msg = csoundGetFirstMessage(csound);
        if (msg) allMessages += msg;
        csoundPopFirstMessage(csound);
    }

    // verify_opcode emits "columns %d-%d" with the opcode token columns
    // "badopcode" starts at col 4, ends at col 12
    ASSERT_TRUE(allMessages.find("columns 4-12") != std::string::npos)
        << "Expected 'columns 4-12' in error output, got:\n" << allMessages;
}

// Test that syntax errors (parser-level) include column info
TEST_F (OrcCompileTests, testErrorMsgSyntaxErrorColumns)
{
    csoundCreateMessageBuffer(csound, 0);

    //          col: 123456789
    const char *orc = "instr 1\n"
                      "k1 = +\n"  // syntax error: unexpected +
                      "endin\n";

    csoundCompileOrc(csound, orc);

    // Collect all messages
    std::string allMessages;
    while (csoundGetMessageCnt(csound)) {
        const char *msg = csoundGetFirstMessage(csound);
        if (msg) allMessages += msg;
        csoundPopFirstMessage(csound);
    }

    // csound_orcerror emits "columns %d,%d" (note: comma separator)
    ASSERT_TRUE(allMessages.find("columns") != std::string::npos)
        << "Expected 'columns' in syntax error output, got:\n" << allMessages;
}

// Test that error for wrong argument types includes column info
TEST_F (OrcCompileTests, testErrorMsgWrongArgsColumns)
{
    csoundCreateMessageBuffer(csound, 0);

    //          col: 123456789012345678
    const char *orc = "instr 1\n"
                      "k1 oscil \"bad\"\n"  // wrong arg type for oscil
                      "endin\n";

    csoundCompileOrc(csound, orc);

    // Collect all messages
    std::string allMessages;
    while (csoundGetMessageCnt(csound)) {
        const char *msg = csoundGetFirstMessage(csound);
        if (msg) allMessages += msg;
        csoundPopFirstMessage(csound);
    }

    // Should contain column info from verify_opcode error path
    ASSERT_TRUE(allMessages.find("columns") != std::string::npos)
        << "Expected 'columns' in arg-mismatch error output, got:\n" << allMessages;
    // "oscil" at cols 4-8
    ASSERT_TRUE(allMessages.find("columns 4-8") != std::string::npos)
        << "Expected 'columns 4-8' for 'oscil' in error output, got:\n" << allMessages;
}

// Test that error columns work correctly with leading whitespace
TEST_F (OrcCompileTests, testErrorMsgColumnsWithIndentation)
{
    csoundCreateMessageBuffer(csound, 0);

    //          col: 1234567890123456789012
    const char *orc = "instr 1\n"
                      "    k1 badopcode 440\n"  // "badopcode" at cols 8-16
                      "endin\n";

    csoundCompileOrc(csound, orc);

    // Collect all messages
    std::string allMessages;
    while (csoundGetMessageCnt(csound)) {
        const char *msg = csoundGetFirstMessage(csound);
        if (msg) allMessages += msg;
        csoundPopFirstMessage(csound);
    }

    // "badopcode" at cols 8-16 (4 spaces + "k1 " = 7, then badopcode at 8)
    ASSERT_TRUE(allMessages.find("columns 8-16") != std::string::npos)
        << "Expected 'columns 8-16' for indented 'badopcode', got:\n" << allMessages;
}

// Test that errors at different column offsets report the correct positions
TEST_F (OrcCompileTests, testErrorMsgDifferentColumnOffsets)
{
    csoundCreateMessageBuffer(csound, 0);

    //          col: 123456789012345678
    const char *orc = "instr 1\n"
                      "k1 bad1 440\n"       // "bad1" at cols 4-7
                      "endin\n";

    csoundCompileOrc(csound, orc);

    std::string allMessages;
    while (csoundGetMessageCnt(csound)) {
        const char *msg = csoundGetFirstMessage(csound);
        if (msg) allMessages += msg;
        csoundPopFirstMessage(csound);
    }

    // "bad1" at cols 4-7
    ASSERT_TRUE(allMessages.find("columns 4-7") != std::string::npos)
        << "Expected 'columns 4-7' for 'bad1', got:\n" << allMessages;

    // Now try a different column offset in a fresh instance
    csoundReset(csound);
    csoundCreateMessageBuffer(csound, 0);

    //          col: 123456789012345678901
    const char *orc2 = "instr 1\n"
                       "k1 = 1\n"
                       "   k2 badop2 440\n"  // "badop2" at cols 7-12
                       "endin\n";

    csoundCompileOrc(csound, orc2);

    std::string allMessages2;
    while (csoundGetMessageCnt(csound)) {
        const char *msg = csoundGetFirstMessage(csound);
        if (msg) allMessages2 += msg;
        csoundPopFirstMessage(csound);
    }

    // "badop2" at cols 7-12
    ASSERT_TRUE(allMessages2.find("columns 7-12") != std::string::npos)
        << "Expected 'columns 7-12' for 'badop2', got:\n" << allMessages2;
}

// Test column tracking across line continuation (\)
// Preprocessor converts \<LF> to inline #sline N directive;
// the <sline> rule must reset yycolumn so subsequent tokens
// get correct source columns.
TEST_F (OrcCompileTests, testColumnNumbersContinuation)
{
    //                   col: 12345678
    const char *orc = "instr 1\n"
                      "k1 = \\\n"           // line 2: k1 cols 1-2, \ joins next line
                      "     440\n"           // line 3: 440 at cols 6-8
                      "endin\n";

    TREE *tree = csoundParseOrc(csound, orc);
    ASSERT_TRUE(tree != NULL);

    TREE *instr = tree->next;
    ASSERT_TRUE(instr != NULL);
    ASSERT_TRUE(instr->right != NULL);

    TREE *stmt1 = instr->right;
    ASSERT_TRUE(stmt1->left != NULL && stmt1->left->value != NULL);
    ASSERT_STREQ("k1", stmt1->left->value->lexeme);
    ASSERT_EQ(1u, stmt1->left->value->first_column);
    ASSERT_EQ(2u, stmt1->left->value->last_column);

    // After \, the preprocessor emits #sline which resets yycolumn.
    // Five spaces of source indentation then advance to col 6.
    // "440" should be at columns 6-8.
    ASSERT_TRUE(stmt1->right != NULL && stmt1->right->value != NULL);
    ASSERT_STREQ("440", stmt1->right->value->lexeme);
    ASSERT_EQ(6u, stmt1->right->value->first_column);
    ASSERT_EQ(8u, stmt1->right->value->last_column);

    csoundDeleteTree(csound, tree);
}

// Test column tracking inside parentheses (parenthesis depth)
// Newlines inside parens should reset yycolumn but not return NEWLINE.
// Note: the parser expands (100 + 200) into an implicit ##add node
// with a temp #i0 variable, so the AST has 3 statements:
//   ##add(100, 200) -> #i0, k1 = #i0, k2 = 300
TEST_F (OrcCompileTests, testColumnNumbersIgnoreNewline)
{
    const char *orc = "instr 1\n"
                      "k1 = (100 +\n"      // line 2: ( increments parenthesis depth
                      " 200)\n"             // line 3: 200 at cols 2-4
                      "k2 = 300\n"          // line 4: k2 at cols 1-2
                      "endin\n";

    TREE *tree = csoundParseOrc(csound, orc);
    ASSERT_TRUE(tree != NULL);

    TREE *instr = tree->next;
    ASSERT_TRUE(instr != NULL);
    ASSERT_TRUE(instr->right != NULL);

    // First node is the implicit ##add operation.
    // Its right children contain the operands:
    //   100 at cols 7-9 (line 2), 200 at cols 2-4 (line 3, after newline)
    TREE *add_node = instr->right;
    ASSERT_TRUE(add_node->right != NULL && add_node->right->value != NULL);
    ASSERT_STREQ("100", add_node->right->value->lexeme);
    ASSERT_EQ(7u, add_node->right->value->first_column);
    ASSERT_EQ(9u, add_node->right->value->last_column);

    // "200" is the next operand of ##add
    ASSERT_TRUE(add_node->right->next != NULL && add_node->right->next->value != NULL);
    ASSERT_STREQ("200", add_node->right->next->value->lexeme);
    ASSERT_EQ(2u, add_node->right->next->value->first_column);
    ASSERT_EQ(4u, add_node->right->next->value->last_column);

    // Third statement: k2 = 300
    TREE *k2_stmt = add_node->next->next;
    ASSERT_TRUE(k2_stmt != NULL);
    ASSERT_TRUE(k2_stmt->left != NULL && k2_stmt->left->value != NULL);
    ASSERT_STREQ("k2", k2_stmt->left->value->lexeme);
    ASSERT_EQ(1u, k2_stmt->left->value->first_column);
    ASSERT_EQ(2u, k2_stmt->left->value->last_column);

    csoundDeleteTree(csound, tree);
}

// Test column tracking for regular quoted strings ("...")
// Note: flex input() used for string scanning bypasses YY_USER_ACTION,
// so the token columns reflect the opening quote position only.
// Next-line tokens are still correct because newline resets yycolumn.
TEST_F (OrcCompileTests, testColumnNumbersQuotedString)
{
    const char *orc = "instr 1\n"
                      "S1 = \"hello\"\n"     // line 2: S1 cols 1-2, "hello" starts at col 6
                      "k1 = 440\n"            // line 3: k1 at cols 1-2 (after newline reset)
                      "endin\n";

    TREE *tree = csoundParseOrc(csound, orc);
    ASSERT_TRUE(tree != NULL);

    TREE *instr = tree->next;
    ASSERT_TRUE(instr != NULL);
    ASSERT_TRUE(instr->right != NULL);

    // S1 = "hello"
    TREE *stmt1 = instr->right;
    ASSERT_TRUE(stmt1->left != NULL && stmt1->left->value != NULL);
    ASSERT_STREQ("S1", stmt1->left->value->lexeme);
    ASSERT_EQ(1u, stmt1->left->value->first_column);
    ASSERT_EQ(2u, stmt1->left->value->last_column);

    // The STRING_TOKEN first_column points to the opening quote
    ASSERT_TRUE(stmt1->right != NULL && stmt1->right->value != NULL);
    ASSERT_EQ(6u, stmt1->right->value->first_column);

    // k1 on the next line should have correct columns (newline resets yycolumn)
    TREE *stmt2 = stmt1->next;
    ASSERT_TRUE(stmt2 != NULL);
    ASSERT_TRUE(stmt2->left != NULL && stmt2->left->value != NULL);
    ASSERT_STREQ("k1", stmt2->left->value->lexeme);
    ASSERT_EQ(1u, stmt2->left->value->first_column);
    ASSERT_EQ(2u, stmt2->left->value->last_column);

    csoundDeleteTree(csound, tree);
}

TEST_F (OrcCompileTests, testStringsInEvent)
{
    const char* instrument = R"(
instr One
 S1 = p4
 S2 = p5
 i1 strcmp S1, "Three"
 i2 strcmp S2, "Two"
 if i1 != 0 && i2 != 0 then
  exitnow(-1)
 endif
endin
     )";

const char* event = R"(
    i "One" 0 1 "Three" "Two"
   )";

   int32_t result = csoundCompileOrc(csound, instrument);
   ASSERT_TRUE(result == 0);
   result = csoundStart(csound);
   ASSERT_TRUE(result == 0);
   csoundEventString(csound, event, 0);
   result = csoundPerformKsmps(csound);
   ASSERT_TRUE(result == 0);
}

TEST_F (OrcCompileTests, testMaxTableSize)
{
    const char* instrument = R"(
instr 1
a1 oscil 0,0,1
endin
     )";

const char* event = R"(
 f 1 0 [2^30-1] 2 0 [2^30-1] 0
 i1 0 1
   )";

   csoundEventString(csound, event, 0);
   int32_t result =
     csoundCompileOrc(csound, instrument);
     ASSERT_TRUE(result == 0);
     result = csoundStart(csound);
     ASSERT_TRUE(result == 0);
     result = csoundPerformKsmps(csound);
    if(sizeof(cs_float) > 4) {
    ASSERT_TRUE(result == 0);
    ASSERT_TRUE(csoundTableLength(csound,1) == pow(2,30)-1);
   }
   else
    ASSERT_FALSE(result == 0);
}

TEST_F (OrcCompileTests, test0dbfs)
{
  const char* instrument = R"(
   0dbfs = 1
     )";

  int result = csoundCompileOrc(csound, instrument);
  ASSERT_TRUE(result == 0);
  cs_float val = csoundGet0dBFS(csound);
  ASSERT_TRUE(val == 1.0);
}

TEST_F (OrcCompileTests, testReCompileCSD)
{
  const char* instrument = R"(
<CsoundSynthesizer>
<CsInstruments>

instr 1
endin

</CsInstruments>
<CsScore>
i 1 0 1000
</CsScore>
</CsoundSynthesizer>
     )";

  int32_t result = csoundCompileCSD(csound,instrument,1,0);
  ASSERT_TRUE(result == 0);
  result = csoundStart(csound);
  ASSERT_TRUE(result == 0);
  result = csoundPerformKsmps(csound);
  result = csoundCompileCSD(csound,instrument,1,0);
  ASSERT_TRUE(result == 0);
  result = csoundPerformKsmps(csound);
  ASSERT_TRUE(result == 0);
 }

TEST_F (OrcCompileTests, testSampleAccurate)
{
  const char* instrument = R"(
instr 1
a1 oscili 1, 440, -1, 0.25
out a1
endin
schedule(1,6/sr,0.5)
     )";


  int32_t result = csoundSetOption(csound, "--sample-accurate");
  ASSERT_TRUE(result == 0);
  result = csoundCompileOrc(csound, instrument);
  ASSERT_TRUE(result == 0);
  result = csoundStart(csound);
  ASSERT_TRUE(result == 0);
  result = csoundPerformKsmps(csound);
  const cs_float *spout = csoundGetSpout(csound);
  ASSERT_TRUE(spout[5] == 0.0);
  ASSERT_TRUE(spout[6] == 1.0);


}

TEST_F (OrcCompileTests, testSampleAccurateLocalKsmpsUdoOutputTail)
{
  const char* instrument = R"(
sr = 64
ksmps = 64
nchnls = 2
0dbfs = 1

opcode passa, a, a
  aIn xin
  setksmps 32
  xout aIn
endop

instr 1
  aConst = 1
  aOut passa aConst
  outch p4, aOut
endin

schedule(1, 0, 24 / sr, 1)
schedule(1, 0, 40 / sr, 2)
)";

  ASSERT_EQ(csoundSetOption(csound, "-n"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundSetOption(csound, "--sample-accurate"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound, instrument), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
  ASSERT_EQ(csoundPerformKsmps(csound), CSOUND_SUCCESS);

  const cs_float *spout = csoundGetSpout(csound);
  ASSERT_NE(spout, nullptr);
  constexpr int32_t blockSize = 64;
  constexpr int32_t channelCount = 2;
  constexpr int32_t endSamples[] = {24, 40};
  for (int32_t sample = 0; sample < blockSize; ++sample) {
    for (int32_t channel = 0; channel < channelCount; ++channel) {
      const cs_float expected =
        sample < endSamples[channel] ? FL(1.0) : FL(0.0);
      EXPECT_EQ(expected, spout[sample * channelCount + channel])
        << "sample " << sample << ", channel " << channel + 1;
    }
  }
}

static const OENTRY *first_compiled_output(const INSTRTXT *instrument)
{
  for (const OPTXT *opcode = instrument->nxtop; opcode; opcode = opcode->nxtop) {
    const OENTRY *entry = opcode->t.oentry;
    if (entry != nullptr && std::strcmp(entry->opname, "out.a") == 0)
      return entry;
  }
  return nullptr;
}

TEST_F(OrcCompileTests, CompactOutputUsesOnlyOneVariadicInput)
{
  ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
  const int arities[] = {1, 2, 8, VARGMAX - 1};
  std::string orchestra = "sr=48000\nksmps=32\nnchnls=2\n0dbfs=1\n";
  for (unsigned int i = 0; i < sizeof(arities) / sizeof(arities[0]); ++i) {
    orchestra += "instr " + std::to_string(i + 1) +
                 "\n aLeft init 0.125\n aRight init 0.25\n out aLeft";
    for (int j = 1; j < arities[i]; ++j)
      orchestra += ", aRight";
    orchestra += "\nendin\n";
  }
  orchestra += R"(
instr 5
  aLeft init 0.125
  aRight init 0.25
  writer:Opcode = create(opcoderef("out"))
  run writer, aLeft, aRight
endin
)";
  ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra.c_str()));
  const OENTRY *builtin = csound->builtin_variadic_out;
  ASSERT_NE(nullptr, builtin);
  ASSERT_EQ(sizeof(OUTX), builtin->dsblksiz);
  const OENTRY *compact = first_compiled_output(csound->engineState.instrtxtp[1]);
  ASSERT_NE(nullptr, compact);
  EXPECT_NE(builtin, compact);
  EXPECT_EQ(sizeof(OUTM), compact->dsblksiz);
  for (int i = 2; i <= 4; ++i)
    EXPECT_EQ(builtin, first_compiled_output(csound->engineState.instrtxtp[i]));

  UGEN_FACTORY *factory = csoundUgenFactoryNew(csound);
  ASSERT_NE(nullptr, factory);
  UGEN_OPCODE_INFO *list = nullptr;
  int32_t count = 0;
  int outEntries = 0;
  EXPECT_EQ(CSOUND_SUCCESS, csoundUgenListOpcodes(factory, &list, &count));
  for (int32_t i = 0; i < count; ++i) {
    if (std::strcmp(list[i].opname, "out.a") == 0) {
      ++outEntries;
      EXPECT_EQ(sizeof(OUTX), list[i].dsblksiz);
    }
  }
  EXPECT_EQ(1, outEntries);
  csoundUgenFreeOpcodeList(factory, list);
  csoundUgenFactoryDelete(factory);

  ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
  for (int i = 1; i <= 5; ++i) {
    SCOPED_TRACE(i);
    const cs_float params[] = {static_cast<cs_float>(i), FL(0.0),
                               FL(32.0 / 48000.0)};
    csoundEvent(csound, CS_INSTR_EVENT, params, 3, 0);
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    for (int sample = 0; sample < 32; ++sample) {
      EXPECT_EQ(FL(0.125), csoundGetSpout(csound)[sample * 2]);
      EXPECT_EQ(i == 1 ? FL(0.0) : FL(0.25),
                csoundGetSpout(csound)[sample * 2 + 1]);
    }
  }
}

TEST_F(OrcCompileTests, CompactOutputDoesNotReplaceHostOverride)
{
  ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
  ASSERT_NE(nullptr, csound->builtin_variadic_out);
  OENTRY override = *csound->builtin_variadic_out;
  override.dsblksiz += sizeof(void *);
  override.perf = [](CSOUND *, void *data) -> int32_t {
    auto *output = static_cast<OUTX *>(data);
    output->h.insdshead->spout[0] += FL(0.75);
    return OK;
  };
  ASSERT_EQ(CSOUND_SUCCESS, csoundPrependOpcodes(csound, &override, 1));
  ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
nchnls = 1
0dbfs = 1
instr 1
  aIn init 0.125
  out aIn
endin
)"));
  const auto *compiled = first_compiled_output(csound->engineState.instrtxtp[1]);
  ASSERT_NE(nullptr, compiled);
  EXPECT_EQ(override.dsblksiz, compiled->dsblksiz);
  EXPECT_EQ(override.perf, compiled->perf);
  ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
  csoundReadScore(csound, "i 1 0 1\n");
  ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
  EXPECT_EQ(FL(0.75), csoundGetSpout(csound)[0]);
}

TEST_F(OrcCompileTests, CompactOutputPreservesLabelsAndUdoRecycledFrames)
{
  ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0 --sample-accurate"));
  ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
sr = 64
ksmps = 64
nchnls = 1
0dbfs = 1

opcode WriteLocal(aIn:a):a
  setksmps 16
  out aIn
  aResult = aIn * 2
  xout aResult
endop

opcode WriteRef(aIn:a):a
  out aIn
  kgoto Done
  out aIn
Done:
  aLocal WriteLocal aIn
  aResult = aLocal * 2
  xout aResult
endop

instr 1
  aIn = p4
  aRef WriteRef aIn
  out aRef
endin

instr 2
  aIn init 0.125
  out aIn
  kPass timeinstk
  if kPass == 2 then
    reinit Update
  endif
Update:
  chnset i(kPass), "outReinitPass"
  rireturn
endin

schedule(1, 3 / sr, 41 / sr, 0.125)
schedule(1, 1 + 3 / sr, 41 / sr, 0.0625)
schedule(2, 2, 3)
)"));
  ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
  INSDS *first = nullptr;
  for (int block = 0; block < 2; ++block) {
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    INSDS *instance = csound->engineState.instrtxtp[1]->instance;
    ASSERT_NE(nullptr, instance);
    if (block == 0)
      first = instance;
    else
      EXPECT_EQ(first, instance);

    for (int sample = 0; sample < 64; ++sample) {
      const cs_float expected = sample >= 3 && sample < 44
        ? (block == 0 ? FL(0.75) : FL(0.375)) : FL(0.0);
      EXPECT_EQ(expected, csoundGetSpout(csound)[sample]) << sample;
    }
  }
  ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
  ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
  EXPECT_EQ(FL(2.0), csoundGetControlChannel(csound, "outReinitPass", nullptr));
}

TEST_F (OrcCompileTests, testCompileCSD)
{
  const char* instrument = R"(
<CsoundSynthesizer>
<CsInstruments>

instr 1
endin

</CsInstruments>
<CsScore>
i 1 0 -1
</CsScore>
</CsoundSynthesizer>
     )";

  int32_t result = csoundCompileCSD(csound,instrument,1,0);
  ASSERT_TRUE(result == 0);
  result = csoundStart(csound);
  ASSERT_TRUE(result == 0);
  result = csoundPerformKsmps(csound);
}

TEST_F (OrcCompileTests, testEmptyOrchestraCreatesInstr0)
{
  /* main.c compiles an empty string at startup so that instr0 exists and the
     system constants are initialised even with no orchestra. */
  ASSERT_EQ (nullptr, csound->instr0);
  ASSERT_EQ (CSOUND_SUCCESS, csoundCompileOrc(csound, ""));
  ASSERT_NE (nullptr, csound->instr0);

  /* instr0 must be usable afterwards, so a later real orchestra still works. */
  const char* instrument = R"(
instr 1
  aOut = 1
  out aOut
endin
)";
  ASSERT_EQ (CSOUND_SUCCESS, csoundCompileOrc(csound, instrument));
}

TEST_F (OrcCompileTests, testEmptyOrchestraInitialisesSystemConstants)
{
  ASSERT_EQ (CSOUND_SUCCESS, csoundCompileOrc(csound, ""));
  ASSERT_NE (nullptr, csound->instr0);

  /* create_instrument0() registers these globals in the engine state pool;
     finding them back proves they were created and given memory. */
  static const char* constants[] = {"sr",     "kr",         "ksmps",
                                    "nchnls", "nchnls_i",   "0dbfs",
                                    "A4",     "$sr",        "$kr",
                                    "$ksmps"};
  for (const char* name : constants) {
    CS_VARIABLE *var = csoundFindVariableWithName(csound,
                                                 csound->engineState.varPool,
                                                 (char *) name);
    EXPECT_NE(nullptr, var) << "missing system constant " << name;
    if (var != nullptr)
      EXPECT_NE(nullptr, var->memBlock) << "unallocated constant " << name;
  }

  /* A real orchestra must still compile against those globals. */
  const char* instrument = R"(
instr 1
  aOut = sr
  out aOut
endin
)";
  ASSERT_EQ (CSOUND_SUCCESS, csoundCompileOrc(csound, instrument));
}

TEST_F (OrcCompileTests, testMalformedOrchestraStillFails)
{
  /* Empty input is legal, but that must not make real syntax errors pass:
     the parser signals failure by returning no tree. */
  const char* instrument = R"(
instr 1
  a1 =
endin
)";
  EXPECT_EQ (CSOUND_ERROR, csoundCompileOrc(csound, instrument));
}

TEST (ScoreCompileTests, testUnmatchedScoreParenthesis)
{
  CSOUND *csound = csoundCreate(NULL, NULL);
  const char* csd = R"(
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
instr 1
endin
</CsInstruments>
<CsScore>
i1 0 1 [1)
</CsScore>
</CsoundSynthesizer>
  )";
  EXPECT_EQ(CSOUND_ERROR, csoundCompileCSD(csound, csd, 1, 0));
  csoundDestroy(csound);
}

TEST (ScoreCompileTests, testUnmatchedScoreBracket)
{
  CSOUND *csound = csoundCreate(NULL, NULL);
  const char* csd = R"(
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
instr 1
endin
</CsInstruments>
<CsScore>
i1 0 1 [(1+2]
</CsScore>
</CsoundSynthesizer>
  )";
  EXPECT_EQ(CSOUND_ERROR, csoundCompileCSD(csound, csd, 1, 0));
  csoundDestroy(csound);
}

TEST_F (OrcCompileTests, testAssert)
{
    int32_t result;
    const char* instrument =
        "instr 1 \n"
        "assert(0) \n"
        "assert(0) \n"
        "assert(0) \n"
        "assert(0) \n"
        "assert(0) \n"
        "assert(0) \n"
        "assert(1) \n"
        "endin \n";

    result = csoundSetOption(csound, "--run-unit-tests");
    ASSERT_TRUE(result == 0);
    result = csoundCompileOrc(csound, instrument);
    ASSERT_TRUE(result == 0);
    csoundReadScore(csound,  "i 1 0 0\n");
    result = csoundStart(csound);
    ASSERT_TRUE(result == 0);
    // Perform one k-cycle to execute the instrument
    csoundPerformKsmps(csound);
    ASSERT_EQ (6, csoundErrCnt(csound));
}

TEST_F (OrcCompileTests, StrcatDoesNotCopyUnusedInputCapacity)
{
    char firstData[128]{};
    char outputData[128];
    char suffixData[] = "[]";
    std::strcpy(firstData, "i");
    std::memset(outputData, 'x', sizeof(outputData));
    outputData[0] = '\0';
    STRINGDAT first{};
    STRINGDAT suffix{};
    STRINGDAT output{};
    first.data = firstData;
    first.size = sizeof(firstData);
    suffix.data = suffixData;
    suffix.size = sizeof(suffixData);
    output.data = outputData;
    output.size = 8;
    STRCAT_OP op{};
    INSDS context{};
    op.h.insdshead = &context;
    op.r = &output;
    op.str1 = &first;
    op.str2 = &suffix;

    ASSERT_EQ(OK, strcat_opcode(csound, &op));
    EXPECT_STREQ("i[]", output.data);
    for (size_t i = output.size; i < sizeof(outputData); i++) {
        EXPECT_EQ('x', outputData[i]) << "write beyond output capacity at " << i;
    }
}

TEST_F (OrcCompileTests, StrsubAllocatesForSubstringLength)
{
    char inputData[65536]{};
    std::memset(inputData, 'x', sizeof(inputData) - 1);
    STRINGDAT input{};
    input.data = inputData;
    input.size = sizeof(inputData);
    STRINGDAT output{};
    cs_float start = 0;
    cs_float end = 1;
    STRSUB_OP op{};
    op.Ssrc = &input;
    op.Sdst = &output;
    op.istart = &start;
    op.iend = &end;

    ASSERT_EQ(OK, strsub_opcode(csound, &op));
    EXPECT_STREQ("x", output.data);
    EXPECT_EQ(2, output.size);
    csound->Free(csound, output.data);
}

TEST_F (OrcCompileTests, StrsubReusesThenGrowsOutputBuffer)
{
    char inputData[128] = "abcdef";
    STRINGDAT input{};
    input.data = inputData;
    input.size = sizeof(inputData);
    STRINGDAT output{};
    output.data = static_cast<char *>(csound->Calloc(csound, 4));
    output.size = 4;
    char *originalBuffer = output.data;
    cs_float start = 1;
    cs_float end = 3;
    STRSUB_OP op{};
    op.Ssrc = &input;
    op.Sdst = &output;
    op.istart = &start;
    op.iend = &end;

    ASSERT_EQ(OK, strsub_opcode(csound, &op));
    EXPECT_STREQ("bc", output.data);
    EXPECT_EQ(originalBuffer, output.data);
    EXPECT_EQ(4, output.size);

    start = 6;
    end = 0;
    ASSERT_EQ(OK, strsub_opcode(csound, &op));
    EXPECT_STREQ("fedcba", output.data);
    EXPECT_EQ(7, output.size);
    csound->Free(csound, output.data);
}

TEST_F (OrcCompileTests, StrsubAllocatesEmptyOutputTerminator)
{
    char inputData[128] = "abc";
    STRINGDAT input{};
    input.data = inputData;
    input.size = sizeof(inputData);
    STRINGDAT output{};
    cs_float start = 1;
    cs_float end = 1;
    STRSUB_OP op{};
    op.Ssrc = &input;
    op.Sdst = &output;
    op.istart = &start;
    op.iend = &end;

    ASSERT_EQ(OK, strsub_opcode(csound, &op));
    ASSERT_NE(nullptr, output.data);
    EXPECT_STREQ("", output.data);
    EXPECT_EQ(1, output.size);
    csound->Free(csound, output.data);
}

/* Functional init(-1) used to fail: unary minus is an expression, so
   convert_statement_to_opcall type-checked init in isolation and matched a
   multi-out overload ("out-args != 1"). Positive init(1) never hit that path. */
TEST_F (OrcCompileTests, testFunctionalInitUnaryNumericLiteral)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    const char *orchestra = R"(
instr 1
  k_neg = init(-1)
  k_pos = init(1)
  k_uplus = init(+1)
  i_neg = init(-2)
  k_classic init -3
  chnset k_neg, "k_neg"
  chnset k_pos, "k_pos"
  chnset k_uplus, "k_uplus"
  chnset i_neg, "i_neg"
  chnset k_classic, "k_classic"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "i 1 0 1\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    int32_t error = 0;
    EXPECT_EQ(-1, csoundGetControlChannel(csound, "k_neg", &error));
    EXPECT_EQ(CSOUND_SUCCESS, error);
    EXPECT_EQ(1, csoundGetControlChannel(csound, "k_pos", &error));
    EXPECT_EQ(1, csoundGetControlChannel(csound, "k_uplus", &error));
    EXPECT_EQ(-2, csoundGetControlChannel(csound, "i_neg", &error));
    EXPECT_EQ(-3, csoundGetControlChannel(csound, "k_classic", &error));
}

/* Functional init of a computed value used to fail the same way: any expression
   argument had convert_statement_to_opcall ask what the call returns, and init's
   multi-out overload answered with an error. The value must also keep state, as
   the same call with a constant does. */
TEST_F (OrcCompileTests, testFunctionalInitComputedValue)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    const char *orchestra = R"(
instr 1
  values:i[] = fillarray(3, 4)
  sum:k = init(1 + 2)
  k_named = init(1 + 2)
  called:k = init(random:i(3, 3))
  field:k = init(p4 + 1)
  element:k = init(values[0])
  once:i = init(1 + 2)
  sum += 1
  k_named += 1
  called += 1
  field += 1
  element += 1
  chnset sum, "sum"
  chnset k_named, "k_named"
  chnset called, "called"
  chnset field, "field"
  chnset element, "element"
  chnset once, "once"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "i 1 0 1 2\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    int32_t error = 0;
    for (int32_t period = 1; period <= 3; period++) {
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
        EXPECT_EQ(3 + period, csoundGetControlChannel(csound, "sum", &error));
        EXPECT_EQ(CSOUND_SUCCESS, error);
        EXPECT_EQ(3 + period, csoundGetControlChannel(csound, "k_named", &error));
        EXPECT_EQ(3 + period, csoundGetControlChannel(csound, "called", &error));
        EXPECT_EQ(3 + period, csoundGetControlChannel(csound, "field", &error));
        EXPECT_EQ(3 + period, csoundGetControlChannel(csound, "element", &error));
        EXPECT_EQ(3, csoundGetControlChannel(csound, "once", &error));
    }
}

TEST_F(OrcCompileTests, UnterminatedQuotedStringAtEofFailsCleanly)
{
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -d");
    const char* orchestra = "instr 1\nSfoo = \"unterminated";
    EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    std::string messages;
    while (csoundGetMessageCnt(csound)) {
        messages += csoundGetFirstMessage(csound);
        csoundPopFirstMessage(csound);
    }
    csoundDestroyMessageBuffer(csound);
    EXPECT_NE(std::string::npos, messages.find("unexpected EOF!")) << messages;
}

/* Neither returned: the comment was read on past the end of its text. */
TEST_F(OrcCompileTests, UnclosedCommentAtEofFailsCleanly)
{
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -d");
    EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, "gi1 = 1 /* x"));
    std::string messages;
    while (csoundGetMessageCnt(csound)) {
        messages += csoundGetFirstMessage(csound);
        csoundPopFirstMessage(csound);
    }
    csoundDestroyMessageBuffer(csound);
    EXPECT_NE(std::string::npos, messages.find("unexpected EOF!")) << messages;
}

TEST_F(OrcCompileTests, UnclosedCommentInMacroEndsWithItsText)
{
    csoundSetOption(csound, "-n -d");
    EXPECT_EQ(CSOUND_SUCCESS,
              csoundCompileOrc(csound, "#define M #/* x#\ngi1 = 1 $M\ngi2 = 2\n"));
}

TEST_F(OrcCompileTests, UnterminatedMultiLineStringAtEofFailsCleanly)
{
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -d");
    const char* orchestra = "instr 1\nSfoo = {{\nunclosed";
    EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    std::string messages;
    while (csoundGetMessageCnt(csound)) {
        messages += csoundGetFirstMessage(csound);
        csoundPopFirstMessage(csound);
    }
    csoundDestroyMessageBuffer(csound);
    EXPECT_NE(std::string::npos,
              messages.find("unterminated string at end of input")) << messages;
}

TEST_F(OrcCompileTests, UnterminatedRawStringAtEofFailsCleanly)
{
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -d");
    const char* orchestra = "instr 1\nSfoo = R{\nunclosed";
    EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    std::string messages;
    while (csoundGetMessageCnt(csound)) {
        messages += csoundGetFirstMessage(csound);
        csoundPopFirstMessage(csound);
    }
    csoundDestroyMessageBuffer(csound);
    EXPECT_NE(std::string::npos,
              messages.find("unterminated string at end of input")) << messages;
}

TEST_F(OrcCompileTests, RawStringPreservesSpecialSyntaxAndNesting)
{
    csoundSetOption(csound, "-n -d -m0");
    const char* orchestra = R"csound(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
#define FOO #EXPANDED#
instr 1
  Sraw = R{semi; slash// block/* quote" #define BAR #1# $FOO nested R{ok}R end}R
  chnset Sraw, "rawOut"
endin
)csound";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "i 1 0 0.1\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    char buf[256] = {0};
    csoundGetStringChannel(csound, "rawOut", buf);
    EXPECT_STREQ("semi; slash// block/* quote\" #define BAR #1# $FOO nested R{ok}R end", buf);
}

TEST_F(OrcCompileTests, AtAtPowerOfTwoInstrumentNumber)
{
    csoundSetOption(csound, "-n -d -m0");
    const char* orchestra = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
instr @@10
  chnset 1, "atInstr"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "i 17 0 0.1\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    int32_t error = 0;
    EXPECT_EQ(1, csoundGetControlChannel(csound, "atInstr", &error));
    EXPECT_EQ(CSOUND_SUCCESS, error);
}

TEST_F(OrcCompileTests, InvalidMacroOptionReleasesRegistryMutex)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "--omacro:=1"));
    EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, "instr 1\nendin\n"));
    // The API mutex is recursive, so probe it from a different thread.
    bool available = false;
    std::thread([&] {
        available = csoundLockMutexNoWait(csound->API_lock) == 0;
        if (available)
            csoundUnlockMutex(csound->API_lock);
    }).join();
    EXPECT_TRUE(available);
}

namespace {
void *(*systemCalloc)(CSOUND *, size_t);
long allocationsLeft;

void *callocThatFails(CSOUND *csound, size_t size)
{
    if (allocationsLeft > 0 && --allocationsLeft == 0)
        size = SIZE_MAX; // the allocator's own error, and its jump
    return systemCalloc(csound, size);
}
}

// Out of memory under the registry mutex: the compile fails, and leaves the
// mutex to the other threads and the engine fit for the next compile.
TEST_F(OrcCompileTests, FailedAllocationReleasesRegistryMutex)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -m0 -d"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, "0dbfs = 1\n"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    systemCalloc = csound->Calloc;
    int id = 0, failures = 0;
    for (const char *orc : {"struct Mem@ one:i, two:i\nstruct Two@ a:Mem@, b:k\n",
                            "#define MEM #1#\n#undef MEM\n", "instr Mem@\nendin\n"}) {
        for (long allocation = 1;; ++allocation) {
            ASSERT_LT(allocation, 5000) << orc;
            std::string text = orc;
            ++id;
            for (size_t at; (at = text.find('@')) != std::string::npos;)
                text.replace(at, 1, std::to_string(id));
            allocationsLeft = allocation;
            csound->Calloc = callocThatFails;
            csoundCompileOrc(csound, text.c_str());
            csound->Calloc = systemCalloc;
            const bool failed = allocationsLeft == 0;
            allocationsLeft = 0;
            if (!failed)
                break;
            ++failures;
            bool available = false;
            std::thread([&] {
                available = csoundLockMutexNoWait(csound->API_lock) == 0;
                if (available)
                    csoundUnlockMutex(csound->API_lock);
            }).join();
            ASSERT_TRUE(available) << text << " allocation " << allocation;
        }
        ASSERT_EQ(5, csoundEvalCode(csound, "return 2 + 3\n")) << orc;
    }
    EXPECT_GT(failures, 50);
}

// A parse that ends in a jump frees its copy of the macros and its buffers.
TEST_F(OrcCompileTests, FailedPreprocessingKeepsNoMemory)
{
    std::string macros;
    for (int i = 0; i < 100; ++i)
        macros += "#define MACRO" + std::to_string(i) + "(A'B) #$A+$B#\n";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, macros.c_str()));
    for (const char *bad : {"#undef UNKNOWN_MACRO\n", "#define BAD(x #1#\n",
                            "#include \"no_such_file.inc\"\n",
                            "#ifdef MACRO1\ngi1 = 1\n"}) {
        for (int i = 0; i < 2; ++i) // settles one-time tables
            ASSERT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, bad));
        const size_t blocks = csound_tracked_block_count(csound);
        for (int i = 0; i < 10; ++i)
            ASSERT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, bad));
        EXPECT_EQ(blocks, csound_tracked_block_count(csound)) << bad;
    }
    EXPECT_EQ(5, csoundEvalCode(csound, "return $MACRO7(2'3)\n"));
}

// A host may compile on another instance while this one reports to it.
TEST_F(OrcCompileTests, NestedCompileOnAnotherInstanceKeepsItsErrors)
{
    struct Nested {
        CSOUND *other;
        int calls, result;
        bool jump;
    } nested{};
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> other(
        csoundCreate(nullptr, nullptr), csoundDestroy);
    ASSERT_NE(nullptr, other);
    csoundCreateMessageBuffer(other.get(), 0);
    nested.other = other.get();
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, "opcode dup,0,0\nendop\n"));
    csoundSetHostData(csound, &nested);
    csoundSetMessageStringCallback(csound, [](CSOUND *cs, int32_t, const char *msg) {
        auto &data = *static_cast<Nested *>(csoundGetHostData(cs));
        if (strstr(msg, "redefined opcode")) {
            ++data.calls;
            data.result = csoundCompileOrc(data.other, data.jump
                ? "#undef UNKNOWN_MACRO\n"
                : "instr 1\n k1 = kUndeclared\nendin\n");
        }
    });
    for (const bool jump : {false, true}) {
        nested.jump = jump;
        nested.result = CSOUND_SUCCESS;
        EXPECT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound,
            "opcode dup,0,0\nendop\n")) << jump;
        EXPECT_NE(CSOUND_SUCCESS, nested.result);
    }
    csoundSetMessageCallback(csound, nullptr);
    csoundSetHostData(csound, nullptr);
    EXPECT_EQ(2, nested.calls);
}

// A parse finds a struct that another defines, and is over before the other
// fails: the struct stays for it, in its tree or once it is compiled.
TEST_F(OrcCompileTests, StructOutlivesTheFailedParseThatDefinedIt)
{
    struct Nested {
        bool compile;
        int calls, result;
        TREE *tree;
    } nested{};
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -m0 -d"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, "ksmps = 16\n0dbfs = 1\n"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    csoundSetHostData(csound, &nested);
    int id = 0;
    for (const bool compile : {true, false}) {
        for (const bool use : {true, false}) {
            nested = {compile, 0, CSOUND_SUCCESS, nullptr};
            static std::string text;
            const std::string name = "Shared" + std::to_string(++id);
            text = use ? "instr 2\n f:" + name + " init 3, 4\n"
                         " chnset f.two, \"two\"\nendin\n"
                       : "instr 2\nendin\n";
            // the report of its first error
            csoundSetMessageStringCallback(csound,
                                           [](CSOUND *cs, int32_t, const char *) {
                auto &data = *static_cast<Nested *>(csoundGetHostData(cs));
                if (data.calls++ > 0)
                    return;
                if (data.compile)
                    data.result = csoundCompileOrc(cs, text.c_str());
                else
                    data.tree = csoundParseOrc(cs, text.c_str());
            });
            const std::string failing = "struct " + name + " one:i, two:i\n"
                "instr 1\n k1 = kUndeclared\nendin\n";
            EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, failing.c_str()));
            csoundSetMessageCallback(csound, nullptr);
            ASSERT_GT(nested.calls, 0);
            EXPECT_EQ(CSOUND_SUCCESS, nested.result);
            if (!compile) {
                ASSERT_NE(nullptr, nested.tree);
                EXPECT_EQ(CSOUND_SUCCESS,
                          csoundCompileTree(csound, nested.tree, 0));
                csoundDeleteTree(csound, nested.tree);
            }
            if (use) {
                csoundSetControlChannel(csound, "two", 0);
                csoundEventString(csound, "i 2 0 0.01", 0);
                for (int i = 0; i < 10; ++i)
                    csoundPerformKsmps(csound);
                EXPECT_EQ(4, csoundGetControlChannel(csound, "two", nullptr));
            } else {
                // nobody has it, so the name is free for another definition
                EXPECT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound,
                    ("struct " + name + " other:S\n").c_str()));
            }
        }
    }
    csoundSetHostData(csound, nullptr);
}

TEST_F(OrcCompileTests, OverlappingMacroDefinitionsHaveOneUndef)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -m7"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, "#define TRIGGER #1#\n"));
    // Start another parse after the outer parse copied the macros and
    // before it publishes them. Neither snapshot contains SHARED.
    bool nested = false;
    csoundSetHostData(csound, &nested);
    csoundSetMessageStringCallback(csound, [](CSOUND *cs, int32_t, const char *msg) {
        auto &called = *static_cast<bool *>(csoundGetHostData(cs));
        if (!called && strstr(msg, "TRIGGER")) {
            called = true;
            EXPECT_EQ(CSOUND_SUCCESS, csoundCompileOrc(cs, "#define SHARED #1#\n"));
        }
    });
    EXPECT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound,
        "#undef TRIGGER\n#define SHARED #2#\n"));
    csoundSetMessageCallback(csound, nullptr);
    csoundSetHostData(csound, nullptr);
    ASSERT_TRUE(nested);
    EXPECT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, "#undef SHARED\n"));
    EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, "giValue init $SHARED\n"));
}

TEST_F(OrcCompileTests, MacroArgumentOver98CharsExpands)
{
    csoundSetOption(csound, "-n -d -m0");
    const std::string longArg(120, 'x');
    const std::string orchestra =
        "sr = 48000\nksmps = 64\nnchnls = 1\n0dbfs = 1\n"
        "#define MAKE_STR(A) #\"$A\"#\n"
        "instr 1\n"
        "  Sval = $MAKE_STR(" + longArg + ")\n"
        "  chnset Sval, \"macroOut\"\n"
        "endin\n";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra.c_str()));
    csoundReadScore(csound, "i 1 0 0.1\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    char buf[256] = {0};
    csoundGetStringChannel(csound, "macroOut", buf);
    EXPECT_EQ(longArg, std::string(buf));
}

TEST_F(OrcCompileTests, MultiNamedInstrCreatesInstrDefVariablesAndRuns)
{
    csoundSetOption(csound, "-n -d -m0");
    const char* orchestra = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
instr Foo, Bar
  kCount chnget "multiInstrCount"
  chnset kCount + 1, "multiInstrCount"
  turnoff
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    CS_VARIABLE* fooVar = csoundFindVariableWithName(
        csound, csound->engineState.varPool, "Foo");
    CS_VARIABLE* barVar = csoundFindVariableWithName(
        csound, csound->engineState.varPool, "Bar");
    ASSERT_NE(nullptr, fooVar);
    ASSERT_NE(nullptr, barVar);
    EXPECT_EQ(&CS_VAR_TYPE_INSTR, fooVar->varType);
    EXPECT_EQ(&CS_VAR_TYPE_INSTR, barVar->varType);
    csoundReadScore(csound, "i \"Foo\" 0 0.1\ni \"Bar\" 0 0.1\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    int32_t error = 0;
    EXPECT_EQ(2, csoundGetControlChannel(csound, "multiInstrCount", &error));
    EXPECT_EQ(CSOUND_SUCCESS, error);
}

TEST_F(OrcCompileTests, ForLoopWithTypedVariables)
{
    csoundSetOption(csound, "-n -d -m0");
    const char* orchestra = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
instr 1
  kArr[] = fillarray(10, 20, 30)
  kSum = 0
  kIdxSum = 0
  kUntypedIdxSum = 0
  for x:k in kArr do
    kSum += x
  od
  for y:k, idx:k in kArr do
    kIdxSum += y * idx
  od
  for z:k, idx2 in kArr do
    kUntypedIdxSum += z * idx2
  od
  chnset kSum, "sum"
  chnset kIdxSum, "idxSum"
  chnset kUntypedIdxSum, "untypedIdxSum"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "i 1 0 0.1\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    int32_t error = 0;
    EXPECT_EQ(60, csoundGetControlChannel(csound, "sum", &error));
    EXPECT_EQ(80, csoundGetControlChannel(csound, "idxSum", &error));
    EXPECT_EQ(80, csoundGetControlChannel(csound, "untypedIdxSum", &error));
    EXPECT_EQ(CSOUND_SUCCESS, error);
}

TEST_F(OrcCompileTests, UndefinedVarInExpressionArgFailsCleanly)
{
    csoundSetOption(csound, "-n -d -m0");
    const char* orchestra = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
instr 1
  chnset 1 + (iMissingVar * 2), "out"
endin
)";
    EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
}

TEST_F(OrcCompileTests, Instr0IfAfterInstrBlockRunsAtInitTime)
{
    csoundSetOption(csound, "-n -d -m0");
    const char* orchestra = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
instr 1
endin
giFlag = 1
if giFlag == 1 then
  chnset 42, "instr0After"
endif
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "e 0.05\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    int32_t error = 0;
    EXPECT_EQ(42, csoundGetControlChannel(csound, "instr0After", &error));
    EXPECT_EQ(CSOUND_SUCCESS, error);
}

TEST_F(OrcCompileTests, UdoOver12ArgsAndArrayBeforeKArg)
{
    csoundSetOption(csound, "-n -d -m0");
    const char* orchestra = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
opcode ManyArgs, kk, kkkkkkkkkkkkkk
  k1, k2, k3, k4, k5, k6, k7, k8, k9, k10, k11, k12, k13, k14 xin
  xout k1 + k13, k12 + k14
endop
opcode ArrBeforeK, k[]K, k[]K
  kArr[], kVal xin
  kOut[] init 1
  kOut[0] = kArr[0] + kVal
  xout kOut, kVal * 2
endop
instr 1
  kA, kB ManyArgs 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14
  kIn[] = fillarray(5)
  kScaled init 7
  kOutArr[], kOutK ArrBeforeK kIn, kScaled
  chnset kA, "manyA"
  chnset kB, "manyB"
  chnset kOutArr[0], "arrOut"
  chnset kOutK, "kOut"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "i 1 0 0.1\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    int32_t error = 0;
    EXPECT_EQ(14, csoundGetControlChannel(csound, "manyA", &error));
    EXPECT_EQ(26, csoundGetControlChannel(csound, "manyB", &error));
    EXPECT_EQ(12, csoundGetControlChannel(csound, "arrOut", &error));
    EXPECT_EQ(14, csoundGetControlChannel(csound, "kOut", &error));
    EXPECT_EQ(CSOUND_SUCCESS, error);
}

TEST_F(OrcCompileTests, CopyUninitializedFsigDoesNotCrash)
{
    PVSDAT src{};
    PVSDAT dest{};
    CS_VAR_TYPE_F.copyValue(csound, &CS_VAR_TYPE_F, &dest, &src, nullptr);
    EXPECT_EQ(nullptr, dest.frame.auxp);

    char dummyBuf[16];
    memset(dummyBuf, 0x5A, sizeof(dummyBuf));
    dest.frame.auxp = dummyBuf;
    dest.frame.size = sizeof(dummyBuf);
    CS_VAR_TYPE_F.copyValue(csound, &CS_VAR_TYPE_F, &dest, &src, nullptr);
    for (char c : dummyBuf) {
        EXPECT_EQ(0, c);
    }

    csoundSetOption(csound, "-n -d -m0");
    const char* orchestra = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
opcode PassF, f, f
  fIn xin
  xout fIn
endop
instr 1
  if 0 == 1 then
    aZero = 0
    fUninit pvsanal aZero, 256, 64, 256, 1
  endif
  fOut PassF fUninit
  chnset 1, "fsigDone"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "i 1 0 0.1\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    int32_t error = 0;
    EXPECT_EQ(1, csoundGetControlChannel(csound, "fsigDone", &error));
    EXPECT_EQ(CSOUND_SUCCESS, error);
}

TEST_F(OrcCompileTests, MissingNumberedInstrReturnsNotAnInstrument)
{
    csoundSetOption(csound, "-n -d -m0");
    const char* orchestra = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
instr 1
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    cs_float missing = 99.0;
    EXPECT_EQ(NOT_AN_INSTRUMENT, csoundStringArg2Insno(csound, &missing, 0));
    cs_float present = 1.0;
    EXPECT_EQ(1, csoundStringArg2Insno(csound, &present, 0));
}

typedef struct {
    OPDS h;
    cs_float *out;
    cs_float *in1;
    cs_float *optArg;
} OPT_QUESTION_TEST_OP;

static int32_t opt_question_test_init(CSOUND *csound, OPT_QUESTION_TEST_OP *p)
{
    IGN(csound);
    *p->out = *p->in1 + *p->optArg;
    return OK;
}

TEST_F(OrcCompileTests, OpcodeObjectOptionalQuestionArgReadsProvidedValue)
{
    csoundSetOption(csound, "-n -d -m0");
    OENTRY entry = {
        const_cast<char*>("optqtest"),
        sizeof(OPT_QUESTION_TEST_OP),
        0,
        const_cast<char*>("i"),
        const_cast<char*>("i?"),
        (SUBR)opt_question_test_init,
        NULL,
        NULL,
        NULL,
        0
    };
    ASSERT_EQ(CSOUND_SUCCESS, csoundAppendOpcodes(csound, &entry, 1));
    const char* orchestra = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
instr 1
  obj1:Opcode create opcoderef("optqtest")
  iDefault run obj1, 10
  obj2:Opcode create opcoderef("optqtest")
  iProvided run obj2, 10, 5
  chnset iDefault, "optDefault"
  chnset iProvided, "optProvided"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "i 1 0 0.1\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    int32_t error = 0;
    EXPECT_EQ(10, csoundGetControlChannel(csound, "optDefault", &error));
    EXPECT_EQ(15, csoundGetControlChannel(csound, "optProvided", &error));
    EXPECT_EQ(CSOUND_SUCCESS, error);
}

TEST_F(OrcCompileTests, EvalCodeExitNowBeforeStartReturnsCleanly)
{
    csoundSetOption(csound, "-n -d -m0");
    EXPECT_EQ(FL(0.0), csoundEvalCode(csound, "exitnow 3\n"));
}

static bool replace_opcode_lexeme(CSOUND *csound, TREE *node,
                                  const char *from, const char *to)
{
    if (node == nullptr) return false;
    if (node->value != nullptr && node->value->lexeme != nullptr &&
        strcmp(node->value->lexeme, from) == 0) {
        csound->Free(csound, node->value->lexeme);
        node->value->lexeme = csoundStrdup(csound, to);
        node->markup = nullptr;
        return true;
    }
    return replace_opcode_lexeme(csound, node->left, from, to) ||
           replace_opcode_lexeme(csound, node->right, from, to) ||
           replace_opcode_lexeme(csound, node->next, from, to);
}

TEST(OrcCompileRecoveryTests, RecoverAfterFailedInitialCompileOrcTreeAndCsd)
{
    const char *validOrc = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
instr 1
  chnset 42, "recovered"
endin
)";
    // 1. Failed initial csoundCompileOrc -> valid csoundCompileOrc
    {
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, cs);
        csoundSetOption(cs, "-n -d -m0 --logfile=null");
        EXPECT_NE(CSOUND_SUCCESS,
                  csoundCompileOrc(cs, "instr 1\n  unknown_op_xyz 1\nendin\n"));
        EXPECT_EQ(nullptr, cs->instr0);
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(cs, validOrc));
        csoundReadScore(cs, "i 1 0 0.1\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(cs));
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(cs));
        int32_t err = 0;
        EXPECT_EQ(42, csoundGetControlChannel(cs, "recovered", &err));
        EXPECT_EQ(CSOUND_SUCCESS, err);
        csoundDestroy(cs);
    }

    // 2. Failed initial csoundCompileTree -> valid csoundCompileTree
    {
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, cs);
        csoundSetOption(cs, "-n -d -m0 --logfile=null");
        TREE *badTree = csoundParseOrc(cs, "instr 1\n  prints \"hi\"\nendin\n");
        ASSERT_NE(nullptr, badTree);
        ASSERT_TRUE(replace_opcode_lexeme(cs, badTree, "prints", "nonexistent_op_xyz"));
        EXPECT_NE(CSOUND_SUCCESS, csoundCompileTree(cs, badTree, 0));
        csoundDeleteTree(cs, badTree);
        EXPECT_EQ(nullptr, cs->instr0);
        EXPECT_EQ(nullptr, cs->engineState.instrtxtp);
        EXPECT_EQ(0, cs->synterrcnt);

        TREE *okTree = csoundParseOrc(cs, validOrc);
        ASSERT_NE(nullptr, okTree);
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileTree(cs, okTree, 0));
        csoundDeleteTree(cs, okTree);
        csoundReadScore(cs, "i 1 0 0.1\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(cs));
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(cs));
        int32_t err = 0;
        EXPECT_EQ(42, csoundGetControlChannel(cs, "recovered", &err));
        EXPECT_EQ(CSOUND_SUCCESS, err);
        csoundDestroy(cs);
    }

    // 4. Failed initial csoundCompileTree with named instrument RetryMe ->
    //    valid csoundCompileTree of RetryMe without --allow-redefinition
    {
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, cs);
        csoundSetOption(cs, "-n -d -m0 --logfile=null");
        TREE *badTree = csoundParseOrc(cs, "instr RetryMe\n  prints \"hi\"\nendin\n");
        ASSERT_NE(nullptr, badTree);
        ASSERT_TRUE(replace_opcode_lexeme(cs, badTree, "prints", "nonexistent_op_xyz"));
        EXPECT_NE(CSOUND_SUCCESS, csoundCompileTree(cs, badTree, 0));
        csoundDeleteTree(cs, badTree);
        EXPECT_EQ(nullptr, cs->instr0);
        EXPECT_EQ(nullptr, cs->engineState.instrtxtp);
        EXPECT_EQ(nullptr, cs->engineState.instrumentNames);
        EXPECT_EQ(0, cs->synterrcnt);

        const char *retryOrc = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
instr RetryMe
  chnset 42, "recoveredNamed"
endin
)";
        TREE *okTree = csoundParseOrc(cs, retryOrc);
        ASSERT_NE(nullptr, okTree);
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileTree(cs, okTree, 0));
        csoundDeleteTree(cs, okTree);
        csoundReadScore(cs, "i \"RetryMe\" 0 0.1\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(cs));
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(cs));
        int32_t err = 0;
        EXPECT_EQ(42, csoundGetControlChannel(cs, "recoveredNamed", &err));
        EXPECT_EQ(CSOUND_SUCCESS, err);
        csoundDestroy(cs);
    }

    // 3. Failed initial csoundCompileCSD -> valid csoundCompileCSD
    {
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, cs);
        csoundSetOption(cs, "-n -d -m0 --logfile=null");
        const char *badCsd = R"(
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
instr 1
  unknown_csd_op_xyz 1
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
</CsScore>
</CsoundSynthesizer>
)";
        EXPECT_NE(CSOUND_SUCCESS, csoundCompileCSD(cs, badCsd, 1, 0));
        EXPECT_EQ(nullptr, cs->scorestr);
        EXPECT_EQ(nullptr, cs->instr0);

        const char *goodCsd = R"(
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
instr 1
  chnset 42, "recovered"
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
</CsScore>
</CsoundSynthesizer>
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileCSD(cs, goodCsd, 1, 0));
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(cs));
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(cs));
        int32_t err = 0;
        EXPECT_EQ(42, csoundGetControlChannel(cs, "recovered", &err));
        EXPECT_EQ(CSOUND_SUCCESS, err);
        csoundDestroy(cs);
    }
}

TEST_F(OrcCompileTests, GlobalStructMemberAccessCodegen)
{
    csoundSetOption(csound, "-n -d -m0");
    const char *orchestra = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1

struct GlobalPair a:i, b:i
pair@global:GlobalPair init 10, 32

instr 1
  iSum = pair.a + pair.b
  chnset iSum, "structSum"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "i 1 0 0.1\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    int32_t error = 0;
    EXPECT_EQ(42, csoundGetControlChannel(csound, "structSum", &error));
    EXPECT_EQ(CSOUND_SUCCESS, error);
}

TEST_F(OrcCompileTests, RejectsConflictingStructRedefinitionAndKeepsOriginalConstructor)
{
    csoundSetOption(csound, "-n -d -m0");
    // Conflicting redefinition within a single compile is rejected
    {
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, cs);
        csoundSetOption(cs, "-n -d -m0 --logfile=null");
        const char *conflicting = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
struct Record first:i
struct Record first:i, second:i
instr 1
endin
)";
        EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(cs, conflicting));
        csoundDestroy(cs);
    }

    // Completed struct resists conflicting live redefinition and keeps its constructor intact
    const char *baseOrc = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
struct Record first:i
instr 1
  val:Record init 7
  chnset val.first, "firstVal"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, baseOrc));
    EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, "struct Record first:i, second:i\n"));
    const char *identicalLive = R"(
struct Record first:i
instr 2
  val:Record init 11
  chnset val.first, "secondVal"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, identicalLive));
    csoundReadScore(csound, "i 1 0 0.05\ni 2 0 0.05\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    int32_t error = 0;
    EXPECT_EQ(7, csoundGetControlChannel(csound, "firstVal", &error));
    EXPECT_EQ(11, csoundGetControlChannel(csound, "secondVal", &error));
    EXPECT_EQ(CSOUND_SUCCESS, error);
}

TEST_F(OrcCompileTests, RejectsScalarStructCyclesWhileAllowingForwardRefsAndArrayRecursion)
{
    // Direct scalar self-cycle
    {
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, cs);
        csoundSetOption(cs, "-n -d -m0 --logfile=null");
        EXPECT_NE(CSOUND_SUCCESS,
                  csoundCompileOrc(cs, "struct SelfLoop next:SelfLoop\ninstr 1\nendin\n"));
        csoundDestroy(cs);
    }
    // Mutual scalar cycle (and recovery to non-cyclic definitions in the same instance)
    {
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, cs);
        csoundSetOption(cs, "-n -d -m0 --logfile=null");
        const char *mutual = R"(
struct Parent child:Child
struct Child parent:Parent
instr 1
endin
)";
        EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(cs, mutual));
        const char *validAfterCycle = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
struct Parent x:i
instr 1
  p:Parent init 9
  chnset p.x, "recoveredParent"
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(cs, validAfterCycle));
        csoundReadScore(cs, "i 1 0 0.05\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(cs));
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(cs));
        int32_t err = 0;
        EXPECT_EQ(9, csoundGetControlChannel(cs, "recoveredParent", &err));
        EXPECT_EQ(CSOUND_SUCCESS, err);
        csoundDestroy(cs);
    }
    // Forward reference + diamond DAG + recursive array member all succeed
    csoundSetOption(csound, "-n -d -m0");
    const char *validComplex = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
struct Forward leaf:Leaf
struct Leaf val:i
struct Diamond left:Leaf, right:Leaf
struct Node val:i, children:Node[]
instr 1
  l1:Leaf init 10
  l2:Leaf init 32
  d:Diamond init l1, l2
  f:Forward init l1
  ch:Node[] init 0
  n:Node init 5, ch
  chnset d.left.val + d.right.val, "diamondSum"
  chnset f.leaf.val + n.val, "forwardAndNode"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, validComplex));
    csoundReadScore(csound, "i 1 0 0.05\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    int32_t err = 0;
    EXPECT_EQ(42, csoundGetControlChannel(csound, "diamondSum", &err));
    EXPECT_EQ(15, csoundGetControlChannel(csound, "forwardAndNode", &err));
    EXPECT_EQ(CSOUND_SUCCESS, err);
}

TEST_F(OrcCompileTests, RollsBackNewStructDefinitionsOnCompileFailure)
{
    // Fresh engine: semantic/compile failure must roll back newly registered struct
    {
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, cs);
        csoundSetOption(cs, "-n -d -m0");
        const char *failingInitial = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
struct Box x:i
gVal@global:Box init 1
instr 1
  unknownOpcodeForRollbackTest
endin
)";
        EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(cs, failingInitial));
        EXPECT_EQ(nullptr, csoundGetTypeWithVarTypeName(csoundGetTypePool(cs), "Box"));

        const char *retryInitial = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
struct Box x:i, y:i
gVal@global:Box init 7, 11
instr 1
  chnset gVal.x + gVal.y, "freshRetrySum"
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(cs, retryInitial));
        csoundEventString(cs, "i 1 0 0.05\n", 0);
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(cs));
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(cs));
        int32_t err = 0;
        EXPECT_EQ(FL(18.0), csoundGetControlChannel(cs, "freshRetrySum", &err));
        EXPECT_EQ(CSOUND_SUCCESS, err);
        csoundDestroy(cs);
    }

    // Parse-only discard must roll back structs registered during parse
    {
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, cs);
        csoundSetOption(cs, "-n -d -m0");
        TREE *parsed = csoundParseOrc(cs, "struct ParsedBox x:i\n");
        ASSERT_NE(nullptr, parsed);
        csoundDeleteTree(cs, parsed);
        EXPECT_EQ(nullptr,
                  csoundGetTypeWithVarTypeName(csoundGetTypePool(cs), "ParsedBox"));
        const char *validOrc = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
struct ParsedBox x:i, y:i
instr 1
  b:ParsedBox init 3, 4
  chnset b.x + b.y, "parsedRetrySum"
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(cs, validOrc));
        csoundEventString(cs, "i 1 0 0.05\n", 0);
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(cs));
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(cs));
        int32_t err = 0;
        EXPECT_EQ(FL(7.0), csoundGetControlChannel(cs, "parsedRetrySum", &err));
        EXPECT_EQ(CSOUND_SUCCESS, err);
        csoundDestroy(cs);
    }

    // Live edit on running engine: failed compile allows redefining struct layout
    {
        csoundSetOption(csound, "-n -d -m0");
        const char *baseOrc = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
struct ExistingBox v:i
instr 1
  eb:ExistingBox init 5
  chnset eb.v, "existingBox"
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, baseOrc));
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        csoundReadScore(csound, "i 1 0 0.05\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));

        const char *badLive = R"(
struct ExistingBox v:i
struct LiveBox a:i
instr 2
  b:LiveBox init 1
  unknownLiveOpcode
endin
)";
        EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, badLive));
        EXPECT_NE(nullptr,
                  csoundGetTypeWithVarTypeName(csoundGetTypePool(csound), "ExistingBox"));
        EXPECT_EQ(nullptr,
                  csoundGetTypeWithVarTypeName(csoundGetTypePool(csound), "LiveBox"));

        const char *fixedLive = R"(
struct LiveBox a:i, b:i
instr 2
  lb:LiveBox init 20, 22
  chnset lb.a + lb.b, "liveRetrySum"
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, fixedLive));
        csoundReadScore(csound, "i 2 0 0.05\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
        int32_t err = 0;
        EXPECT_EQ(FL(5.0), csoundGetControlChannel(csound, "existingBox", &err));
        EXPECT_EQ(FL(42.0), csoundGetControlChannel(csound, "liveRetrySum", &err));
        EXPECT_EQ(CSOUND_SUCCESS, err);
    }
}

TEST_F(OrcCompileTests, DeletingParsedTreeKeepsStructsAdoptedByLaterCompile)
{
    // Parsing registers a struct with the engine at once, and a compile that
    // re-declares it records nothing of its own. The first tree's list is
    // then the only bookkeeping of a type that compile's instruments use:
    // deleting the tree must not roll it back out from under them.
    const char *decl = "struct Foo x:i\n";
    const char *use =
        "gShared@global:Foo init 42\n"
        "instr 1\n"
        "  lFoo:Foo init 7\n"
        "  chnset gShared.x + lFoo.x, \"adoptedSum\"\n"
        "endin\n";
    std::string orchestra = std::string(decl) + use;
    const char *laterUse =
        "instr 2\n"
        "  lFoo:Foo init 7\n"
        "  chnset lFoo.x, \"adoptedAgain\"\n"
        "endin\n";

    // Deleted after the compile: the instruments run, and the engine tears
    // down around them.
    {
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, cs);
        csoundSetOption(cs, "-n -d -m0");
        TREE *parsed = csoundParseOrc(cs, decl);
        ASSERT_NE(nullptr, parsed);
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(cs, orchestra.c_str()));
        csoundDeleteTree(cs, parsed);
        csoundEventString(cs, "i 1 0 0.05\n", 0);
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(cs));
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(cs));
        int32_t err = 0;
        EXPECT_EQ(FL(49.0), csoundGetControlChannel(cs, "adoptedSum", &err));
        EXPECT_EQ(CSOUND_SUCCESS, err);
        csoundDestroy(cs);
    }

    // Deleted before the engine is used, as a host that parses ahead may:
    // the type is still there to start with and to compile with.
    {
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, cs);
        csoundSetOption(cs, "-n -d -m0");
        TREE *parsed = csoundParseOrc(cs, decl);
        ASSERT_NE(nullptr, parsed);
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(cs, orchestra.c_str()));
        csoundDeleteTree(cs, parsed);
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(cs, laterUse));
        csoundEventString(cs, "i 1 0 0.05\ni 2 0 0.05\n", 0);
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(cs));
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(cs));
        int32_t err = 0;
        EXPECT_EQ(FL(49.0), csoundGetControlChannel(cs, "adoptedSum", &err));
        EXPECT_EQ(CSOUND_SUCCESS, err);
        EXPECT_EQ(FL(7.0), csoundGetControlChannel(cs, "adoptedAgain", &err));
        EXPECT_EQ(CSOUND_SUCCESS, err);
        csoundDestroy(cs);
    }

    // With no compile in between, the types are still the parse's own.
    {
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, cs);
        csoundSetOption(cs, "-n -d -m0");
        TREE *parsed = csoundParseOrc(cs, decl);
        ASSERT_NE(nullptr, parsed);
        csoundDeleteTree(cs, parsed);
        EXPECT_EQ(nullptr,
                  csoundGetTypeWithVarTypeName(csoundGetTypePool(cs), "Foo"));
        csoundDestroy(cs);
    }
}

TEST_F(OrcCompileTests, DeletingParsedTreeKeepsStructsAdoptedByLaterParse)
{
    // Exact two-tree sequence: treeB adopts Draft during csoundParseOrc,
    // treeA is deleted before treeB is compiled, and treeB must still compile
    // without touching freed CS_TYPE or init.Draft OENTRY storage.
    {
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, cs);
        csoundSetOption(cs, "-n -d -m0");
        TREE *treeA = csoundParseOrc(cs, "struct Draft x:i\n");
        ASSERT_NE(nullptr, treeA);
        TREE *treeB = csoundParseOrc(
            cs,
            "instr 1\n"
            "  box:Draft init 41\n"
            "  chnset box.x + 1, \"draftOut\"\n"
            "endin\n");
        ASSERT_NE(nullptr, treeB);

        csoundDeleteTree(cs, treeA);
        ASSERT_NE(nullptr,
                  csoundGetTypeWithVarTypeName(csoundGetTypePool(cs), "Draft"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileTree(cs, treeB, 0));
        csoundDeleteTree(cs, treeB);

        csoundEventString(cs, "i 1 0 0.05\n", 0);
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(cs));
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(cs));
        int32_t err = 0;
        EXPECT_EQ(FL(42.0), csoundGetControlChannel(cs, "draftOut", &err));
        EXPECT_EQ(CSOUND_SUCCESS, err);
        csoundDestroy(cs);
    }

    // Transitive nested structs across separate parsed trees: treeD only uses
    // Outer, whose member references Inner from treeA. Deleting A and B before
    // compiling D must keep both Outer and Inner alive.
    {
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, cs);
        csoundSetOption(cs, "-n -d -m0");
        TREE *treeA = csoundParseOrc(cs, "struct Inner v:i\n");
        ASSERT_NE(nullptr, treeA);
        TREE *treeB = csoundParseOrc(cs, "struct Outer in:Inner\n");
        ASSERT_NE(nullptr, treeB);
        TREE *treeC = csoundParseOrc(
            cs,
            "instr 1\n"
            "  iSub:Inner init 9\n"
            "  oBox:Outer init iSub\n"
            "  chnset oBox.in.v, \"nestedOut\"\n"
            "endin\n");
        ASSERT_NE(nullptr, treeC);
        TREE *treeD = csoundParseOrc(
            cs,
            "opcode PassOuter(o:Outer):Outer\n"
            "  xout o\n"
            "endop\n"
            "instr 2\n"
            "  oA:Outer init\n"
            "  oB:Outer = PassOuter(oA)\n"
            "  chnset oB.in.v, \"udoNestedOut\"\n"
            "endin\n");
        ASSERT_NE(nullptr, treeD);

        csoundDeleteTree(cs, treeA);
        csoundDeleteTree(cs, treeB);
        csoundDeleteTree(cs, treeC);
        ASSERT_NE(nullptr,
                  csoundGetTypeWithVarTypeName(csoundGetTypePool(cs), "Inner"));
        ASSERT_NE(nullptr,
                  csoundGetTypeWithVarTypeName(csoundGetTypePool(cs), "Outer"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileTree(cs, treeD, 0));
        csoundDeleteTree(cs, treeD);

        csoundEventString(cs, "i 2 0 0.05\n", 0);
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(cs));
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(cs));
        int32_t err = 0;
        EXPECT_EQ(FL(0.0), csoundGetControlChannel(cs, "udoNestedOut", &err));
        EXPECT_EQ(CSOUND_SUCCESS, err);
        csoundDestroy(cs);
    }

    // Deleting both adopting trees without compiling either rolls the struct
    // back cleanly, allowing a different definition afterwards.
    {
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, cs);
        csoundSetOption(cs, "-n -d -m0");
        TREE *treeA = csoundParseOrc(cs, "struct Draft x:i\n");
        ASSERT_NE(nullptr, treeA);
        TREE *treeB = csoundParseOrc(
            cs,
            "instr 1\n"
            "  box:Draft init 1\n"
            "endin\n");
        ASSERT_NE(nullptr, treeB);

        csoundDeleteTree(cs, treeA);
        EXPECT_NE(nullptr,
                  csoundGetTypeWithVarTypeName(csoundGetTypePool(cs), "Draft"));
        csoundDeleteTree(cs, treeB);
        EXPECT_EQ(nullptr,
                  csoundGetTypeWithVarTypeName(csoundGetTypePool(cs), "Draft"));

        ASSERT_EQ(CSOUND_SUCCESS,
                  csoundCompileOrc(cs,
                                   "struct Draft x:i, y:i\n"
                                   "instr 1\n"
                                   "  box:Draft init 3, 4\n"
                                   "  chnset box.x + box.y, \"redefined\"\n"
                                   "endin\n"));
        csoundEventString(cs, "i 1 0 0.05\n", 0);
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(cs));
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(cs));
        int32_t err = 0;
        EXPECT_EQ(FL(7.0), csoundGetControlChannel(cs, "redefined", &err));
        EXPECT_EQ(CSOUND_SUCCESS, err);
        csoundDestroy(cs);
    }

    // A failed or unrelated second parse must not prevent treeA rollback.
    {
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, cs);
        csoundSetOption(cs, "-n -d -m0");
        TREE *treeA = csoundParseOrc(cs, "struct Draft x:i\n");
        ASSERT_NE(nullptr, treeA);
        TREE *bad = csoundParseOrc(cs, "instr 1\n  bad =\nendin\n");
        EXPECT_EQ(nullptr, bad);
        TREE *unrelated = csoundParseOrc(cs, "instr 1\n  k1 = 1\nendin\n");
        ASSERT_NE(nullptr, unrelated);

        csoundDeleteTree(cs, treeA);
        EXPECT_EQ(nullptr,
                  csoundGetTypeWithVarTypeName(csoundGetTypePool(cs), "Draft"));
        csoundDeleteTree(cs, unrelated);
        csoundDestroy(cs);
    }
}

TEST_F(OrcCompileTests, NamedInstrRedefinitionWithAllowRedefAndLiveMerge)
{
    csoundSetOption(csound, "-n -d -m0 --allow-redefinition");
    const char *initialOrc = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1

instr TestNamed
  kOut init 10
  chnset kOut, "namedVal"
endin

instr TestNamed
  kOut init 25
  chnset kOut, "namedVal"
endin

instr LiveNamed
  kVal init 1
  chnset kVal, "liveVal"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, initialOrc));
    csoundReadScore(csound, "i \"TestNamed\" 0 0.05\ni \"LiveNamed\" 0 0.2\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));

    int32_t err = 0;
    EXPECT_EQ(25, csoundGetControlChannel(csound, "namedVal", &err));
    EXPECT_EQ(1, csoundGetControlChannel(csound, "liveVal", &err));

    // Redefine LiveNamed while an instance is still active (deadpool + merge)
    const char *liveUpdate = R"(
instr LiveNamed
  kVal init 99
  chnset kVal, "liveVal"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, liveUpdate));
    csoundReadScore(csound, "i \"LiveNamed\" 0 0.05\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    EXPECT_EQ(99, csoundGetControlChannel(csound, "liveVal", &err));
}

TEST_F(OrcCompileTests, NamedInstrLiveDoesNotOverwriteOccupiedSlots)
{
    csoundSetOption(csound, "-n -d -m0 --allow-redefinition");
    const char *baseOrc = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1

instr 1
  chnset 1, "n1"
endin

instr 2
  chnset 2, "n2"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, baseOrc));
    const char *liveOrc = R"(
instr 1
  chnset 10, "n1"
endin

instr LiveNamed
  chnset 99, "liveNamed"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, liveOrc));
    csoundReadScore(csound, "i 1 0 0.05\ni 2 0 0.05\ni \"LiveNamed\" 0 0.05\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    int32_t err = 0;
    EXPECT_EQ(10, csoundGetControlChannel(csound, "n1", &err));
    EXPECT_EQ(2, csoundGetControlChannel(csound, "n2", &err));
    EXPECT_EQ(99, csoundGetControlChannel(csound, "liveNamed", &err));
    EXPECT_EQ(CSOUND_SUCCESS, err);
}

TEST_F(OrcCompileTests, FileToIntExceeds255AndResetsCleanly)
{
    for (int i = 0; i < 270; ++i) {
        char name[32];
        snprintf(name, sizeof(name), "inc_%d.orc", i);
        uint8_t idx = file_to_int(csound, name);
        if (i < 254) {
            EXPECT_EQ(static_cast<uint8_t>(i), idx);
        } else {
            EXPECT_EQ(254, idx);
        }
    }
    EXPECT_NE(nullptr, csound->filedir[254]);
    EXPECT_EQ(nullptr, csound->filedir[255]);
    EXPECT_EQ(254, file_to_int(csound, "another_overflow_file.orc"));
    csoundReset(csound);
}

TEST_F(OrcCompileTests, CsobjDestroyThenDeleteAndUninitializedGuards)
{
    csoundSetOption(csound, "-n -d -m0");
    const char *orchestra = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1

instr 1
  obj:Csound create
  iOk compilestr obj, "sr = 48000\nksmps = 64\nnchnls = 1\n0dbfs = 1\ninstr 1\nendin\n"
  chnset iOk, "compiledOk"
  destroy obj
  chnset 1, "destroyedOk"
endin

instr 2
  if 0 == 1 then
    uninitObj:Csound create
  endif
  iRes compilestr uninitObj, "instr 1\nendin\n"
  chnset 1, "shouldNotReach2"
endin

instr 3
  obj:Csound create
  destroy obj
  iRes setoption obj, "-n"
  chnset 1, "shouldNotReach3"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "i 1 0 0.01\ni 2 0 0.01\ni 3 0 0.01\ne 0.05\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    // Run long enough for instr 1's deinit (`delete`) to execute too
    for (int i = 0; i < 20; ++i) {
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    }
    int32_t err = 0;
    EXPECT_EQ(0, csoundGetControlChannel(csound, "compiledOk", &err));
    EXPECT_EQ(0, err);
    EXPECT_EQ(1, csoundGetControlChannel(csound, "destroyedOk", &err));
    EXPECT_EQ(0, err);
    EXPECT_EQ(0, csoundGetControlChannel(csound, "shouldNotReach2", &err));
    EXPECT_EQ(0, err);
    EXPECT_EQ(0, csoundGetControlChannel(csound, "shouldNotReach3", &err));
    EXPECT_EQ(0, err);
}

TEST_F(OrcCompileTests, CsobjSharedLifetimeAcrossCopies)
{
    csoundSetOption(csound, "-n -d -m0");
    const char *orchestra = R"(
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1

instr 1
  objA:Csound create
  objB:Csound = objA
  destroy objB
  chnset 1, "copyDestroyOk"
  iRes setoption objA, "-n"
  chnset 1, "shouldNotReach1"
endin

instr 2
  objA:Csound create
  objB:Csound = objA
  objA create
  iOkB compilestr objB, "sr = 48000\nksmps = 64\nnchnls = 1\n0dbfs = 1\ninstr 1\nendin\n"
  iOkA compilestr objA, "sr = 48000\nksmps = 64\nnchnls = 1\n0dbfs = 1\ninstr 1\nendin\n"
  destroy objA
  destroy objB
  if iOkB == 0 && iOkA == 0 then
    chnset 1, "recreatePreservesCopy"
  endif
endin

instr 3
  objB:Csound create
  iOkOld compilestr objB, "sr = 48000\nksmps = 64\nnchnls = 1\n0dbfs = 1\ninstr 1\nendin\n"
  objA:Csound create
  objB = objA
  objB = objB
  iOkNew compilestr objB, "sr = 48000\nksmps = 64\nnchnls = 1\n0dbfs = 1\ninstr 1\nendin\n"
  destroy objB
  if iOkOld == 0 && iOkNew == 0 then
    chnset 1, "overwriteAndSelfAssignOk"
  endif
endin

instr 4
  objA:Csound create
  objB:Csound = objA
  if p4 == 1 then
    destroy objB
    chnset 1, "reuseDestroyedOk"
  else
    iOkReuse compilestr objA, "sr = 48000\nksmps = 64\nnchnls = 1\n0dbfs = 1\ninstr 1\nendin\n"
    if iOkReuse == 0 then
      chnset 1, "reuseRecreateOk"
    endif
  endif
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound,
                    "i 1 0 0.005\n"
                    "i 2 0 0.005\n"
                    "i 3 0 0.005\n"
                    "i 4 0 0.005 1\n"
                    "i 4 0.01 0.005 0\n"
                    "e 0.03\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    while (csoundPerformKsmps(csound) == 0) {
    }
    int32_t err = 0;
    EXPECT_EQ(1, csoundGetControlChannel(csound, "copyDestroyOk", &err));
    EXPECT_EQ(0, csoundGetControlChannel(csound, "shouldNotReach1", &err));
    EXPECT_EQ(1, csoundGetControlChannel(csound, "recreatePreservesCopy", &err));
    EXPECT_EQ(1, csoundGetControlChannel(csound, "overwriteAndSelfAssignOk", &err));
    EXPECT_EQ(1, csoundGetControlChannel(csound, "reuseDestroyedOk", &err));
    EXPECT_EQ(1, csoundGetControlChannel(csound, "reuseRecreateOk", &err));
}

namespace {
struct ExecutionProbeState {
    explicit ExecutionProbeState(bool parallel) : parallel(parallel) {}
    bool parallel;
    std::atomic<bool> reinitEntered{false};
    std::atomic<bool> nestedFinished{false};
    std::atomic<bool> synchronizationFailed{false};
    std::atomic<bool> wrongOwner{false};
    std::mutex messagesMutex;
    std::string messages;
};

struct ExecutionProbe {
    OPDS h;
    AUXCH auxiliary;
};

void waitForExecutionProbe(ExecutionProbeState &state,
                           const std::atomic<bool> &ready)
{
    if (!state.parallel)
        return;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!ready.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    if (!ready.load())
        state.synchronizationFailed = true;
}

int32_t executionProbeReinit(CSOUND *csound, void *)
{
    auto &state = *static_cast<ExecutionProbeState *>(csoundGetHostData(csound));
    state.reinitEntered = true;
    waitForExecutionProbe(state, state.nestedFinished);
    if (csound->GetReinitFlag(csound) != 1)
        state.wrongOwner = true;
    return OK;
}

int32_t executionProbeNested(CSOUND *csound, void *data)
{
    auto &probe = *static_cast<ExecutionProbe *>(data);
    auto &state = *static_cast<ExecutionProbeState *>(csoundGetHostData(csound));
    waitForExecutionProbe(state, state.reinitEntered);
    csound->AuxAlloc(csound, 64, &probe.auxiliary);
    if (probe.h.insdshead->auxchp != &probe.auxiliary ||
        csound->GetReinitFlag(csound) != 0)
        state.wrongOwner = true;
    int32_t result = csound->PerfError(csound, &probe.h, "nested failure\n");
    state.nestedFinished = true;
    return result;
}

int32_t executionProbeReportedInitError(CSOUND *csound, void *)
{
    auto &state = *static_cast<ExecutionProbeState *>(csoundGetHostData(csound));
    csound->InitError(csound, "error reported from reinit\n");
    state.reinitEntered = true;
    return OK;
}

int32_t executionProbeAfterReinit(CSOUND *csound, void *)
{
    auto &state = *static_cast<ExecutionProbeState *>(csoundGetHostData(csound));
    state.nestedFinished = true;
    return OK;
}

int32_t executionProbeOuter(CSOUND *csound, void *data)
{
    return csound->PerfError(csound, static_cast<OPDS *>(data), "outer failure\n");
}

void executionProbeMessage(CSOUND *csound, int32_t, const char *message)
{
    auto &state = *static_cast<ExecutionProbeState *>(csoundGetHostData(csound));
    const std::lock_guard<std::mutex> lock(state.messagesMutex);
    state.messages += message;
}
}

TEST(ParcsTests, NestedReinitAndPerfErrorsUseTheirOwnExecutionContexts)
{
#ifdef PARCS
    const int threadCounts[] = {1, 2, 4};
#else
    const int threadCounts[] = {1};
#endif
    for (const int threads : threadCounts) {
        SCOPED_TRACE(threads);
        ExecutionProbeState state(threads > 1);
        auto engine = std::unique_ptr<CSOUND, decltype(&csoundDestroy)>(
            csoundCreate(&state, nullptr), csoundDestroy);
        CSOUND *csound = engine.get();
        ASSERT_NE(nullptr, csound);
        csoundSetMessageStringCallback(csound, executionProbeMessage);
        const std::string options = threads == 1 ? "-n -d -m0"
            : "-n -d -m0 -j " + std::to_string(threads);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, options.c_str()));
        ASSERT_EQ(OK, csoundAppendOpcode(csound, "scoped_reinit_probe", sizeof(OPDS),
                                        0, "", "", executionProbeReinit, nullptr, nullptr));
        ASSERT_EQ(OK, csoundAppendOpcode(csound, "scoped_nested_error", sizeof(ExecutionProbe),
                                        0, "", "", nullptr, executionProbeNested, nullptr));
        ASSERT_EQ(OK, csoundAppendOpcode(csound, "scoped_outer_error", sizeof(OPDS),
                                        0, "", "", nullptr, executionProbeOuter, nullptr));
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
sr = 48000
ksmps = 32
nchnls = 1
0dbfs = 1

opcode NestedFailure():void
  setksmps 8
  scoped_nested_error
  printks "continued inside failed UDO\n", 0
endop
instr 1
  igoto done
  reinit again
  scoped_outer_error
  kgoto done
again:
  scoped_reinit_probe
  rireturn
done:
endin
instr 2
  NestedFailure
  printks "continued after failed UDO\n", 0
endin
instr 3
  aSignal init 0.25
  out aSignal
endin
)")) << state.messages;
        csoundReadScore(csound, "i 1 0 0.01\ni 2 0 0.01\ni 3 0 0.01\ne\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        ASSERT_EQ(0, csoundPerformKsmps(csound));
        EXPECT_EQ(FL(0.25), csoundGetSpout(csound)[0]);
        EXPECT_EQ(2, csoundErrCnt(csound));
        EXPECT_TRUE(state.reinitEntered);
        EXPECT_TRUE(state.nestedFinished);
        EXPECT_FALSE(state.synchronizationFailed);
        EXPECT_FALSE(state.wrongOwner);
        const std::lock_guard<std::mutex> lock(state.messagesMutex);
        size_t outer = state.messages.find(
            "PERF ERROR in instr 1 (opcode scoped_outer_error)");
        size_t nested = state.messages.find(
            "PERF ERROR in instr 2 (opcode NestedFailure)");
        ASSERT_NE(std::string::npos, outer);
        ASSERT_NE(std::string::npos, nested);
        EXPECT_LT(state.messages.find("outer failure", outer),
                  state.messages.find('\n', outer));
        EXPECT_LT(state.messages.find("nested failure", nested),
                  state.messages.find('\n', nested));
        EXPECT_NE(std::string::npos, state.messages.find("scoped_nested_error"));
        EXPECT_EQ(std::string::npos, state.messages.find("wrong mode"));
        EXPECT_EQ(std::string::npos, state.messages.find("continued"));
    }
}

TEST(ParcsTests, ReinitReportsAnErrorEvenWhenTheOpcodeReturnsSuccess)
{
    for (const bool realtime : {false, true}) {
        SCOPED_TRACE(realtime);
        ExecutionProbeState state(false);
        auto engine = std::unique_ptr<CSOUND, decltype(&csoundDestroy)>(
            csoundCreate(&state, nullptr), csoundDestroy);
        CSOUND *csound = engine.get();
        ASSERT_NE(nullptr, csound);
        csoundSetMessageStringCallback(csound, executionProbeMessage);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m7"));
        if (realtime) {
#if !CSOUND_SPINLOCK_AVAILABLE || (!defined(HAVE_ATOMIC_BUILTIN) && !defined(MSVC))
            continue;
#else
            ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "--realtime"));
#ifdef PARCS
            ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-j2"));
#endif
#endif
        }
        ASSERT_EQ(OK, csoundAppendOpcode(csound, "scoped_reinit_error", sizeof(OPDS),
                                        0, "", "", executionProbeReportedInitError,
                                        nullptr, nullptr));
        ASSERT_EQ(OK, csoundAppendOpcode(csound, "scoped_after_reinit", sizeof(OPDS),
                                        0, "", "", nullptr, executionProbeAfterReinit, nullptr));
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
sr = 48000
ksmps = 32
nchnls = 1

opcode NestedInit():void
  prints "nested reinit ran\n"
endop
instr 1
  kDid init 0
  igoto done
  if kDid == 0 then
    kDid = 1
    reinit again
  endif
  scoped_after_reinit
  kgoto done
again:
  NestedInit
  scoped_reinit_error
  rireturn
done:
endin
)")) << state.messages;
        // Keep rendering after a deferred failure turns off the only note.
        csoundReadScore(csound, "i 1 0 0.2\nf 0 1\ne\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        for (int blocks = 0; blocks < 60 && !state.reinitEntered; ++blocks) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            if (realtime)
                csoundSleep(1);
        }
        ASSERT_TRUE(state.reinitEntered);
        if (realtime) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (alloc_queue_has_pending(csound) &&
                   std::chrono::steady_clock::now() < deadline)
                csoundSleep(1);
            ASSERT_FALSE(alloc_queue_has_pending(csound));
        }
        for (int blocks = 0; blocks < 5; ++blocks)
            ASSERT_EQ(0, csoundPerformKsmps(csound));
        EXPECT_EQ(!realtime, state.nestedFinished);
        EXPECT_EQ(0, csoundErrCnt(csound));
        engine.reset();
        EXPECT_NE(std::string::npos, state.messages.find("nested reinit ran"));
        EXPECT_NE(std::string::npos, state.messages.find(
            "INIT ERROR in instr 1 (opcode scoped_reinit_error)"));
        EXPECT_EQ(std::string::npos, state.messages.find("wrong mode"));
    }
}

TEST(ParcsTests, SingleVertexContinuesAcrossWorkerDispatchAndHandlesErrors)
{
#ifndef PARCS
    GTEST_SKIP() << "Requires PARCS";
#else
    for (const int threads : {2, 4}) {
        SCOPED_TRACE(threads);
        auto engine = std::unique_ptr<CSOUND, decltype(&csoundDestroy)>(
            csoundCreate(nullptr, nullptr), csoundDestroy);
        CSOUND *csound = engine.get();
        ASSERT_NE(nullptr, csound);
        const std::string options = "-n -d -m0 -j " + std::to_string(threads);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, options.c_str()));
        csoundSetHostAudioIO(csound);
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
sr = 8192
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  setksmps 8
  kCycles init 0
  kValues[] init 1
  kBadIndex init 2
  kCycles += 1
  if kCycles == 49 then
    kValue = kValues[kBadIndex]
  endif
  aSignal init 0.25
  out aSignal
endin

instr 2
  aSignal init 0.125
  out aSignal
endin

instr 3
  exitnowk -1
endin
)"));
        csoundReadScore(csound,
            "i 1 0 0.0625\ni 2 0.015625 0.015625\ni 3 0.0625 0.015625\ne\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));

        for (int block = 0; block < 16; ++block) {
            SCOPED_TRACE(block);
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            const cs_float expected = block >= 12 ? FL(0.0) :
                block >= 4 && block < 8 ? FL(0.375) : FL(0.25);
            EXPECT_EQ(block >= 12 ? 1 : 0, csoundErrCnt(csound));
            const cs_float *spout = csoundGetSpout(csound);
            for (int sample = 0; sample < 32; ++sample)
                EXPECT_EQ(expected, spout[sample]) << "sample " << sample;
        }
        EXPECT_LT(csoundPerformKsmps(csound), 0);
    }
#endif
}

TEST(ParcsTests, MultiInstrumentListAndNamedInstruments)
{
    for (int threads : {2, 4}) {
        CSOUND* csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, csound);
        std::string jOpt = "-j " + std::to_string(threads);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, jOpt.c_str()));

        const char* orchestra = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

gkSum init 0

instr 1, 2
  kOnce init 0
  if kOnce == 0 then
    gkSum += p1
    kOnce = 1
  endif
endin

instr Foo, Bar
  kOnce init 0
  if kOnce == 0 then
    gkSum += p4
    kOnce = 1
  endif
  chnset gkSum, "sum"
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
        csoundReadScore(csound,
                        "i 1 0 0.02\n"
                        "i 2 0 0.02\n"
                        "i \"Foo\" 0 0.02 10\n"
                        "i \"Bar\" 0 0.02 20\n"
                        "e 0.03\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        int perfStatus = 0;
        while ((perfStatus = csoundPerformKsmps(csound)) == 0) {
        }
        EXPECT_GT(perfStatus, 0);
        int32_t err = 0;
        EXPECT_DOUBLE_EQ(33.0, (cs_float64)csoundGetControlChannel(csound, "sum", &err));
        EXPECT_EQ(0, err);
        csoundReset(csound);
        csoundDestroy(csound);
    }
}

TEST(ParcsTests, SharedWritersWaitForAllPredecessorsAcrossBlocks)
{
#ifndef PARCS
    GTEST_SKIP() << "Requires PARCS";
#else
    auto engine = std::unique_ptr<CSOUND, decltype(&csoundDestroy)>(
        csoundCreate(nullptr, nullptr), csoundDestroy);
    CSOUND *csound = engine.get();
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    ASSERT_EQ(csoundSetOption(csound, "-n -d -m0 -j4"), 0);
    ASSERT_EQ(csoundCompileOrc(csound, R"(
        ksmps = 32
        gkFirst init 0
        gkSecond init 0
        instr 1
          gkFirst += 1
        endin
        instr 2
          gkSecond += 1
        endin
        instr 3
          chnset gkFirst + gkSecond, "sum"
        endin
    )"), CSOUND_SUCCESS);
    ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
    std::string score;
    for (int i = 0; i < 128; ++i)
        score += "i1 0 1\ni2 0 1\n";
    csoundEventString(csound, (score + "i3 0 1\n").c_str(), 0);
    for (int block = 1; block <= 16; ++block) {
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
        EXPECT_EQ(csoundGetControlChannel(csound, "sum", nullptr), block * 256);
    }
#endif
}

TEST(ParcsTests, SharedGlobalsTablesAndChannelsDeterministic)
{
    struct Case {
        const char* name;
        std::string orchestra;
    };
    const std::string globalSetup = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
gkShared init 0
)";
    const char* globalReader = R"(
instr 2
  kExp init 0
  kBad init 0
  kExp += 1
  if gkShared != kExp then
    kBad += 1
  endif
  chnset kBad, "bad"
  chnset gkShared, "seen"
endin
)";
    std::string nestedUdos = "opcode Deep17, 0, 0\ngkShared += 1\nendop\n";
    for (int i = 16; i >= 0; --i) {
        nestedUdos += "opcode Deep" + std::to_string(i) + ", 0, 0\nDeep" +
                      std::to_string(i + 1) + "\nendop\n";
    }
    const Case cases[] = {
        {"GlobalVar", globalSetup + "instr 1\ngkShared += 1\nendin\n" +
                      globalReader},
        {"Subinstrument", globalSetup + R"(
instr 3
  gkShared += 1
endin
instr 1
  aOut subinstr 3
endin
)" + globalReader},
        {"SubinstrInitReinit", globalSetup + R"(
instr 3
  iNext = i(gkShared) + 1
  gkShared init iNext
endin
instr 1
  reinit doInit
  igoto done
doInit:
  subinstrinit 3
done:
  rireturn
endin
)" + globalReader},
        {"NestedUdos", globalSetup + nestedUdos + "instr 1\nDeep0\nendin\n" +
                       globalReader},
        {"OpcodeObjectRun", globalSetup + R"(
opcode SharedBump(kInc:k):k
  gkShared += kInc
  xout gkShared
endop
instr 1
  obj:Opcode create opcoderef("SharedBump")
  kRes run obj, 1
endin
)" + globalReader},
        {"OpcodeObjectPerf", globalSetup + R"(
opcode SharedBump(kInc:k):k
  gkShared += kInc
  xout gkShared
endop
instr 1
  obj:Opcode create opcoderef("SharedBump")
  kZero = 0
  kRes init obj, kZero
  kRes perf obj, 1
endin
)" + globalReader},
        {"OpcodeArrayRun", globalSetup + R"(
opcode SharedBump(kInc:k):k
  gkShared += kInc
  xout gkShared
endop
instr 1
  objs:Opcode[] = create(opcoderef("SharedBump"), 1)
  incs:k[] fillarray 1
  outs:k[] init 1
  outs = run(objs, incs)
endin
)" + globalReader},
        {"ByRefUdoWrite", globalSetup + R"(
opcode BumpRef(kVal):void
  kVal += 1
endop
instr 1
  BumpRef gkShared
endin
)" + globalReader},
        {"TableReadWrite", R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
giTbl ftgen 0, 0, 8, -2, 0

instr 1
  kCnt init 0
  kCnt += 1
  tablew kCnt, 0, giTbl
endin

instr 2
  kExp init 0
  kBad init 0
  kExp += 1
  kV table 0, giTbl
  if kV != kExp then
    kBad += 1
  endif
  chnset kBad, "bad"
  chnset kV, "seen"
endin
)"},
        {"ChannelReadWrite", R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  kCnt init 0
  kCnt += 1
  chnset kCnt, "pipe"
endin

instr 2
  kExp init 0
  kBad init 0
  kExp += 1
  kV chnget "pipe"
  if kV != kExp then
    kBad += 1
  endif
  chnset kBad, "bad"
  chnset kV, "seen"
endin
)"},
    };

    CSOUND* csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(nullptr, csound);
    for (const auto& tc : cases) {
        SCOPED_TRACE(tc.name);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-j 4"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, tc.orchestra.c_str()));
        csoundReadScore(csound, "i 1 0 0.05\ni 2 0 0.05\ne 0.06\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        int perfStatus = 0;
        while ((perfStatus = csoundPerformKsmps(csound)) == 0) {
        }
        EXPECT_GT(perfStatus, 0);
        int32_t err = 0;
        EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "bad", &err));
        EXPECT_EQ(0, err);
        EXPECT_GE(csoundGetControlChannel(csound, "seen", &err), FL(50.0));
        EXPECT_EQ(0, err);
        csoundReset(csound);
    }
    csoundDestroy(csound);
}

TEST(ParcsTests, GlobalArrayElementWriteOrdering)
{
    for (int threads : {2, 4}) {
        SCOPED_TRACE(threads);
        CSOUND* csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, csound);
        std::string jOpt = "-j " + std::to_string(threads);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, jOpt.c_str()));

        const char* orchestra = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
gkArr@global:k[] init 4

instr 1
  kCnt init 0
  kCnt += 1
  gkArr[0] = kCnt
endin

instr 2
  kExp init 0
  kBad init 0
  kExp += 1
  kV = gkArr[0]
  if kV != kExp then
    kBad += 1
  endif
  chnset kBad, "bad"
  chnset kV, "seen"
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
        csoundReadScore(csound, "i 1 0 0.05\ni 2 0 0.05\ne 0.06\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        int perfStatus = 0;
        while ((perfStatus = csoundPerformKsmps(csound)) == 0) {
        }
        EXPECT_GT(perfStatus, 0);
        int32_t err = 0;
        EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "bad", &err));
        EXPECT_EQ(0, err);
        EXPECT_GE(csoundGetControlChannel(csound, "seen", &err), FL(50.0));
        EXPECT_EQ(0, err);
        csoundDestroy(csound);
    }
}

/* A note started after a UDO was redefined runs the new body, called from an
   instrument compiled against the old one. */
class UdoRedefinitionTests : public ::testing::Test {
protected:
    // For arguments 3 and 5 the bodies give 15, 19 and 25. SwappedBody has the
    // opcodes of ShortBody, with other arguments.
    static constexpr const char *ShortBody = R"(
opcode Body(kx:k, kg:k):k
  ky = kx * kg
  xout ky
endop
)";
    static constexpr const char *LongBody = R"(
opcode Body(kx:k, kg:k):k
  ka = kx + kg
  kb = ka * tablei:k(kx, giThree, 0)
  kc = kb - kg
  xout kc
endop
)";
    static constexpr const char *SwappedBody = R"(
opcode Body(kx:k, kg:k):k
  ky = kg * kg
  xout ky
endop
)";
    CSOUND *csound = nullptr;

    void SetUp() override
    {
        csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, csound);
        for (const char *option : {"-n", "-d", "-m0"})
            ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, option));
    }

    void TearDown() override { csoundDestroy(csound); }

    void start(const std::string &body, const std::string &instrument)
    {
        const std::string orc =
            "sr = 48000\nksmps = 32\nnchnls = 1\n0dbfs = 1\n"
            "giThree ftgen 1, 0, 8, -2, 3, 3, 3, 3, 3, 3, 3, 3\n" +
            body + instrument;
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orc.c_str()));
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    }

    void event(const char *text)
    {
        csoundEventString(csound, text, 0);
        run(4);
    }

    void run(int cycles)
    {
        for (int i = 0; i < cycles; i++)
            ASSERT_EQ(0, csoundPerformKsmps(csound));
    }

    cs_float channel(const char *name)
    {
        int32_t err = 0;
        const cs_float value = csoundGetControlChannel(csound, name, &err);
        EXPECT_EQ(0, err) << name;
        return value;
    }

    void redefineUnderNotes(const char *before, cs_float beforeValue,
                            const char *after, cs_float afterValue)
    {
        ASSERT_NO_FATAL_FAILURE(start(before, R"(
instr 1
  Sout sprintf "out%d", p4
  kx init 3
  kg init 5
  ky Body kx, kg
  chnset ky, Sout
  chnset kx, "x"
  chnset kg, "g"
endin
)"));
        ASSERT_NO_FATAL_FAILURE(event("i 1.1 0 -1 1"));
        EXPECT_EQ(beforeValue, channel("out1"));

        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, after));
        ASSERT_NO_FATAL_FAILURE(event("i 1.2 0 -1 2"));
        EXPECT_EQ(afterValue, channel("out2"));
        // The held note keeps the body it started with.
        csoundSetControlChannel(csound, "out1", FL(0.0));
        ASSERT_NO_FATAL_FAILURE(run(2));
        EXPECT_EQ(beforeValue, channel("out1"));

        // Both notes end. The next two reuse their instances.
        ASSERT_NO_FATAL_FAILURE(event("i -1.1 0 0 1"));
        ASSERT_NO_FATAL_FAILURE(event("i -1.2 0 0 2"));
        ASSERT_NO_FATAL_FAILURE(event("i 1.3 0 -1 3"));
        ASSERT_NO_FATAL_FAILURE(event("i 1.4 0 -1 4"));
        EXPECT_EQ(afterValue, channel("out3"));
        EXPECT_EQ(afterValue, channel("out4"));
        EXPECT_EQ(FL(3.0), channel("x"));
        EXPECT_EQ(FL(5.0), channel("g"));
    }
};

TEST_F(UdoRedefinitionTests, LongerBody)
{
    redefineUnderNotes(ShortBody, FL(15.0), LongBody, FL(19.0));
}

TEST_F(UdoRedefinitionTests, ShorterBody)
{
    redefineUnderNotes(LongBody, FL(19.0), ShortBody, FL(15.0));
}

TEST_F(UdoRedefinitionTests, SameOpcodesOtherArguments)
{
    redefineUnderNotes(ShortBody, FL(15.0), SwappedBody, FL(25.0));
}

TEST_F(UdoRedefinitionTests, FailedRankChangeKeepsForwardDeclaration)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, "declare RetryRank(x:i[]):i\n"));
    // Both forms omit xout. A body with the original rank can also fail
    // inside xout, before the compiler checks the rest of the definition.
    for (const char *body : {"opcode RetryRank(x:i[][]):i\nendop\n",
                             "opcode RetryRank, i, i[][]\n  iGrid[][] xin\nendop\n",
                             "opcode RetryRank(x:i[]):i\n  xout \"wrong type\"\nendop\n"}) {
        SCOPED_TRACE(body);
        ASSERT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, body));
        OENTRY *entry = find_opcode_new(csound, "RetryRank", "i", "i[]");
        ASSERT_NE(nullptr, entry);
        EXPECT_TRUE(entry->flags & UNDEFINED);
        EXPECT_STREQ("i[]", entry->intypes);
        auto *info = static_cast<OPCODINFO *>(entry->useropinfo);
        ASSERT_NE(nullptr, info);
        EXPECT_STREQ("i[]", info->intypes);
    }

    ASSERT_NO_FATAL_FAILURE(start(R"(
opcode RetryRank(x:i[]):i
  xout x[0]
endop
)", R"(
instr 1
  values:i[] fillarray 42
  chnset RetryRank(values), "out"
endin
)"));
    ASSERT_NO_FATAL_FAILURE(event("i 1 0 0.001"));
    EXPECT_EQ(FL(42.0), channel("out"));
}

TEST_F(UdoRedefinitionTests, ArrayRankAloneCannotRedefineAnOpcode)
{
    // Completing a declaration may change rank. Later replacements must
    // match the definition, even when the declaration used another rank.
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, "declare Extent(x:i[][]):i\n"));
    ASSERT_NO_FATAL_FAILURE(start(R"(
opcode Extent(x:i[]):i
  xout lenarray(x, 1)
endop
)", R"(
instr 1
  matrix:i[][] init 2, 3
  chnset Extent(matrix), "out"
endin
)"));
    ASSERT_NO_FATAL_FAILURE(event("i 1 0 0.001"));
    EXPECT_EQ(FL(2.0), channel("out"));

    ASSERT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
opcode Extent(x:i[][]):i
  xout lenarray(x, 2)
endop
)"));
    csoundSetControlChannel(csound, "out", FL(0.0));
    ASSERT_NO_FATAL_FAILURE(event("i 1 0 0.001"));
    EXPECT_EQ(FL(2.0), channel("out"));

    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
opcode Extent(x:i[]):i
  xout lenarray(x, 2)
endop
)"));
    ASSERT_NO_FATAL_FAILURE(event("i 1 0 0.001"));
    EXPECT_EQ(FL(3.0), channel("out"));
}

/* Two threads can verify a body for the same declaration at once. The first one
   done completes it; the other replaces that, if its rank agrees. */
TEST_F(UdoRedefinitionTests, OnlyOneOfTwoParsesCompletesADeclaration)
{
    char out[] = "i", declared[] = "i[]", grid[] = "i[][]", name[] = "Shared";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, "declare Shared(x:i[]):i\n"));
    OENTRY *declaration = find_opcode_new(csound, name, out, declared);
    ASSERT_NE(nullptr, declaration);
    auto *info = static_cast<OPCODINFO *>(declaration->useropinfo);
    const std::string signature = declaration->intypes;
    const char *before = declaration->intypes;

    TYPE_TABLE parses[3] = {};
    OENTRY *pending[3] = {};
    for (int i = 0; i < 3; i++) {
        parses[i].parse = ATOMIC_INCR(csound->parses);
        ASSERT_EQ(0, add_udo_definition(csound, true, name, out, i < 2 ? grid : declared,
                                        0, &parses[i], &pending[i]));
        ASSERT_EQ(declaration, pending[i]);
        // A recursive call is one of the parse, which has not claimed it yet.
        EXPECT_FALSE(is_udo_of_parse(&parses[i], declaration));
        parses[i].pendingUdo = pending[i];
        EXPECT_TRUE(is_udo_of_parse(&parses[i], declaration));
        EXPECT_TRUE(declaration->flags & UNDEFINED);
    }

    ASSERT_EQ(0, complete_udo_declaration(csound, declaration, true, out, grid, &parses[0]));
    EXPECT_FALSE(declaration->flags & UNDEFINED);
    EXPECT_STREQ(grid, declaration->intypes);
    EXPECT_STREQ(grid, info->intypes);
    EXPECT_EQ(parses[0].parse, info->parse);
    EXPECT_EQ(signature, before);              // another thread may still read it

    ASSERT_EQ(0, complete_udo_declaration(csound, declaration, true, out, grid, &parses[1]));
    EXPECT_EQ(parses[0].parse, info->parse);
    ASSERT_NE(info, csound->opcodeInfo);
    EXPECT_EQ(parses[1].parse, csound->opcodeInfo->parse);
    EXPECT_STREQ(grid, csound->opcodeInfo->intypes);

    OPCODINFO *newest = csound->opcodeInfo;
    EXPECT_NE(0, complete_udo_declaration(csound, declaration, true, out, declared, &parses[2]));
    EXPECT_EQ(newest, csound->opcodeInfo);
    EXPECT_STREQ(grid, declaration->intypes);
}

/* Either parse can be first, but the other must see what it registered. The
   threads start up to a few microseconds apart, to meet at the registration. */
TEST_F(UdoRedefinitionTests, ParsesAtOnceCannotOverloadByArrayRankAlone)
{
    int32_t accepted[3] = {};
    for (int i = 0; i < 1000; i++) {
        const std::string keyword = i % 4 < 2 ? "opcode " : "declare ";
        const std::string body = i % 4 < 2 ? "  xout 1\nendop\n" : "";
        const std::string name = keyword + "RaceRank" + std::to_string(i);
        const std::string texts[] = {name + "(x:i[]):i\n" + body,
                                     name + "(x:i[][]):i\n" + body};
        TREE *trees[2] = {};
        std::atomic<int> ready{0};
        auto parse = [&](int index) {
            ready++;
            while (ready < 2) {}
            if (index == i % 2)
                for (std::atomic<int> spin{0}; spin < i / 4 % 50 * 20; spin++) {}
            trees[index] = csoundParseOrc(csound, texts[index].c_str());
        };
        std::thread other(parse, 1);
        parse(0);
        other.join();
        accepted[(trees[0] != nullptr) + (trees[1] != nullptr)]++;
        for (TREE *tree : trees)
            if (tree != nullptr) csoundDeleteTree(csound, tree);
    }
    EXPECT_EQ(1000, accepted[1]) << accepted[0] << " pairs rejected, "
                                 << accepted[2] << " pairs accepted";
}

/* An annotated call checks the signature while a definition of another rank
   completes the declaration. ThreadSanitizer reports a plain read there. */
TEST_F(UdoRedefinitionTests, AnnotatedCallDuringARankChangingCompletion)
{
    char out[] = "i", grid[] = "i[][]";
    for (int i = 0; i < 100; i++) {
        std::string name = "Typed" + std::to_string(i);
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound,
            ("declare " + name + "(x:i[]):i\n").c_str()));
        OENTRIES *entries = find_opcode2(csound, name.data());
        ASSERT_EQ(1, entries->count);
        TYPE_TABLE table = {};
        table.parse = ATOMIC_INCR(csound->parses);
        std::atomic<bool> reading{false}, completed{false};
        int32_t missed = 0;
        std::thread caller([&] {
            do {
                missed += check_annotated_type(csound, entries, out) == nullptr;
                reading = true;
            } while (!completed);
        });
        while (!reading) {}
        EXPECT_EQ(0, complete_udo_declaration(csound, entries->entries[0], true,
                                              out, grid, &table));
        completed = true;
        caller.join();
        EXPECT_EQ(0, missed);
        EXPECT_STREQ(grid, entries->entries[0]->intypes);
        csound->Free(csound, entries);
    }
}

/* A reinit keeps the UDO instance, and so the body it was made from, whatever
   was compiled before or after it. */
TEST_F(UdoRedefinitionTests, ReinitKeepsTheBodyOfTheInstance)
{
    ASSERT_NO_FATAL_FAILURE(start(ShortBody, R"(
instr 1
  kx init 3
  kg init 5
  if chnget:k("again") == 1 then
    chnset k(0), "again"
    reinit again
  endif
again:
  ky Body kx, kg
  ires = p16
  rireturn
  chnset ky, "out"
endin
)"));
    // The count has no init, so a reinit that leaves it alone keeps it.
    csoundSetControlChannel(csound, "fresh", FL(1.0));
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
opcode Body(kx:k, kg:k):k
  if chnget:k("fresh") == 1 then
    kcount = 0
    chnset k(0), "fresh"
  endif
  kcount = kcount + 1
  chnset kcount, "count"
  ka = kx + kg
  kb = ka * tablei:k(kx, giThree, 0)
  kc = kb - kg
  xout kc
endop
)"));
    ASSERT_NO_FATAL_FAILURE(
        event("i 1 0 -1 4 5 6 7 8 9 10 11 12 13 14 15 16"));
    EXPECT_EQ(FL(19.0), channel("out"));
    const cs_float count = channel("count");

    // More p-fields than the running body has room for.
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
opcode Body(kx:k, kg:k):k
  ky = kx * kg + p16
  xout ky
endop
)"));
    csoundSetControlChannel(csound, "again", FL(1.0));
    csoundSetControlChannel(csound, "out", FL(0.0));
    ASSERT_NO_FATAL_FAILURE(run(4));
    EXPECT_EQ(FL(0.0), channel("again"));
    EXPECT_EQ(FL(19.0), channel("out"));
    EXPECT_EQ(count + FL(4.0), channel("count"));
}

/* A UDO inherits p-fields from the caller's instance, which keeps the ones of
   the definition it was made from. Here the call first runs in a reinit, after
   the caller was redefined with another number of p-fields. */
TEST_F(UdoRedefinitionTests, InheritsThePFieldsOfTheCallersInstance)
{
    const std::string caller = R"(
instr 1
  kbound init 0
  if chnget:k("bind") == 1 && kbound == 0 then
    kbound = 1
    reinit bind
  endif
  igoto skip
  if kbound == 0 kgoto skip
bind:
  ky Inherit 1
  chnset ky, "out"
  chnset k(1), "ran"
  rireturn
skip:
endin
)";
    const std::string callerWithP8 =
        std::string(caller).replace(caller.find("  kbound init 0"), 0,
                                    "  ilast = p8\n");
    const std::string udo = R"(
opcode Inherit(kx:k):k
  ky = kx * (abs(p4) + abs(p5) + abs(p6) + abs(p7) + abs(p8))
  xout ky
endop
)";
    struct { const std::string &before, &after; const char *note; cs_float sum; }
    cases[] = {
        {callerWithP8, caller, "i 1 0 -1 4 5 6 7 8", FL(30.0)},
        {caller, callerWithP8, "i 1 0 -1", FL(0.0)},
    };
    for (const auto &c : cases) {
        SCOPED_TRACE(c.note);
        if (&c != cases) {
            csoundDestroy(csound);
            SetUp();
        }
        ASSERT_NO_FATAL_FAILURE(start(udo, c.before));
        ASSERT_NO_FATAL_FAILURE(event(c.note));
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, c.after.c_str()));
        csoundSetControlChannel(csound, "bind", FL(1.0));
        ASSERT_NO_FATAL_FAILURE(run(4));
        EXPECT_EQ(FL(1.0), channel("ran"));
        EXPECT_EQ(c.sum, channel("out"));
    }
}

TEST(ParcsTests, LiveRedefinedUdoBoundTemplateOrdering)
{
    for (int threads : {2, 4}) {
        SCOPED_TRACE(threads);
        CSOUND* csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, csound);
        std::string jOpt = "-j " + std::to_string(threads);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, jOpt.c_str()));

        const char* initialOrc = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
gkShared init 0

opcode BumpShared():void
  ; Initial definition does not write gkShared.
  kNoop = 0
endop

instr 1
  BumpShared
endin

instr 2
  kExp init 0
  kBad init 0
  kExp += 1
  if gkShared != kExp then
    kBad += 1
  endif
  chnset kBad, "bad"
  chnset gkShared, "seen"
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, initialOrc));
        csoundReadScore(csound, "i 1 0 0.1\ne 0.2\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        // Keep an older note bound to BumpShared v1 while redefining v2
        ASSERT_EQ(0, csoundPerformKsmps(csound));

        const char* redefinedUdo = R"(
opcode BumpShared():void
  gkShared += 1
endop
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, redefinedUdo));
        csoundReadScore(csound, "i 1.1 0 0.05\ni 2 0 0.05\n");
        int perfStatus = 0;
        while ((perfStatus = csoundPerformKsmps(csound)) == 0) {
        }
        EXPECT_GT(perfStatus, 0);
        int32_t err = 0;
        EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "bad", &err));
        EXPECT_EQ(0, err);
        EXPECT_GE(csoundGetControlChannel(csound, "seen", &err), FL(50.0));
        EXPECT_EQ(0, err);
        csoundDestroy(csound);
    }
}

TEST(ParcsTests, LiveRedefinedUdoDeferredReinitOrdering)
{
    for (int threads : {2, 4}) {
        SCOPED_TRACE(threads);
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, csound);
        std::string jOpt = "-j" + std::to_string(threads);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, jOpt.c_str()));

        const char *initialOrc = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
gkShared init 0

opcode BumpShared():void
  kNoop = 0
endop

instr 1
  kTrig chnget "trig"
  kBound init 0
  if kTrig == 1 && kBound == 0 then
    kBound = 1
    reinit bindNow
  endif
  igoto skipInit
  if kBound == 0 kgoto skipInit
bindNow:
  BumpShared
  rireturn
skipInit:
endin

instr 2
  kTrig chnget "trig"
  kExp init 0
  kBad init 0
  if kTrig == 1 then
    kExp += 1
    if gkShared != kExp then
      kBad += 1
    endif
  endif
  chnset kBad, "bad"
  chnset gkShared, "seen"
  chnset kExp, "checked"
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, initialOrc));
        csoundReadScore(csound, "i 1 0 1\ni 2 0 1\ne 2\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        csoundSetControlChannel(csound, "trig", FL(0.0));
        // Build the initial DAG while instr 1 has opcod_deact == NULL.
        for (int i = 0; i < 8; i++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
        }

        const char *redefinedUdo = R"(
opcode BumpShared():void
  gkShared += 1
endop
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, redefinedUdo));
        // Trigger deferred reinit on the next k-cycle, keeping instr 1 and 2 running.
        csoundSetControlChannel(csound, "trig", FL(1.0));
        for (int i = 0; i < 64; i++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
        }

        int32_t err = 0;
        EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "bad", &err));
        EXPECT_EQ(0, err);
        EXPECT_EQ(FL(64.0), csoundGetControlChannel(csound, "checked", &err));
        EXPECT_EQ(0, err);
        EXPECT_EQ(FL(64.0), csoundGetControlChannel(csound, "seen", &err));
        EXPECT_EQ(0, err);
        csoundDestroy(csound);
    }
}

TEST(ParcsTests, LiveRedefinedUdoRealtimeInitAndReinitOrdering)
{
#if !CSOUND_SPINLOCK_AVAILABLE || \
    (!defined(HAVE_ATOMIC_BUILTIN) && !defined(MSVC))
    GTEST_SKIP() << "Realtime publication requires native atomics";
#endif
    for (int threads : {2, 4}) {
        SCOPED_TRACE(threads);
        // Subcase 1: realtime note init with UDO redefined after initial DAG build.
        {
            CSOUND *csound = csoundCreate(nullptr, nullptr);
            ASSERT_NE(nullptr, csound);
            std::string jOpt = "-j" + std::to_string(threads);
            ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
            ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
            ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
            ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "--realtime"));
            ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, jOpt.c_str()));

            const char *orc = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
gkShared init 0

opcode BumpShared():void
  kNoop = 0
endop

instr 1
  kReady = 1
  chnset kReady, "i1Ready"
  kGo chnget "go"
  if kGo == 1 then
    BumpShared
  endif
endin

instr 2
  kReady = 1
  chnset kReady, "i2Ready"
  kGo chnget "go"
  kExp init 0
  kBad init 0
  if kGo == 1 then
    kExp += 1
    if gkShared != kExp then
      kBad += 1
    endif
  endif
  chnset kBad, "bad"
  chnset gkShared, "seen"
  chnset kExp, "checked"
endin

instr 3
  ; Keep the engine alive before instr 1 and 2 are scheduled.
  kKeepAlive = 0
endin
)";
            ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orc));
            csoundReadScore(csound, "i 3 0 10\ne 11\n");
            ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
            for (int i = 0; i < 4; i++) {
                ASSERT_EQ(0, csoundPerformKsmps(csound));
            }

            const char *redefinedUdo = R"(
opcode BumpShared():void
  gkShared += 1
endop
)";
            ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, redefinedUdo));
            csoundReadScore(csound, "i 1 0 10\ni 2 0 10\n");

            int32_t err = 0;
            for (int step = 0; step < 2000; step++) {
                ASSERT_EQ(0, csoundPerformKsmps(csound));
                if (csoundGetControlChannel(csound, "i1Ready", &err) == FL(1.0) &&
                    csoundGetControlChannel(csound, "i2Ready", &err) == FL(1.0)) {
                    break;
                }
                csoundSleep(1);
            }
            ASSERT_EQ(FL(1.0), csoundGetControlChannel(csound, "i1Ready", &err));
            ASSERT_EQ(FL(1.0), csoundGetControlChannel(csound, "i2Ready", &err));

            csoundSetControlChannel(csound, "go", FL(1.0));
            for (int i = 0; i < 64; i++) {
                ASSERT_EQ(0, csoundPerformKsmps(csound));
            }

            EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "bad", &err));
            EXPECT_EQ(0, err);
            EXPECT_EQ(FL(64.0), csoundGetControlChannel(csound, "checked", &err));
            EXPECT_EQ(0, err);
            EXPECT_EQ(FL(64.0), csoundGetControlChannel(csound, "seen", &err));
            EXPECT_EQ(0, err);
            csoundDestroy(csound);
        }

        // Subcase 2: realtime deferred reinit binding after initial DAG build.
        {
            CSOUND *csound = csoundCreate(nullptr, nullptr);
            ASSERT_NE(nullptr, csound);
            std::string jOpt = "-j" + std::to_string(threads);
            ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
            ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
            ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
            ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "--realtime"));
            ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, jOpt.c_str()));

            const char *orc = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
gkShared init 0

opcode BumpShared():void
  kNoop = 0
endop

instr 1
  kReady = 1
  chnset kReady, "i1Ready"
  kTrig chnget "trig"
  kGo chnget "go"
  kBound init 0
  iBound init 0
  if kTrig == 1 && kBound == 0 then
    kBound = 1
    reinit bindNow
  endif
  igoto skipInit
  if kGo == 0 kgoto skipInit
bindNow:
  BumpShared
  iBound = 1
  rireturn
skipInit:
  kReinitDone = iBound
  chnset kReinitDone, "i1Bound"
endin

instr 2
  kReady = 1
  chnset kReady, "i2Ready"
  kGo chnget "go"
  kExp init 0
  kBad init 0
  if kGo == 1 then
    kExp += 1
    if gkShared != kExp then
      kBad += 1
    endif
  endif
  chnset kBad, "bad"
  chnset gkShared, "seen"
  chnset kExp, "checked"
endin
)";
            ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orc));
            csoundReadScore(csound, "i 1 0 10\ni 2 0 10\ne 11\n");
            ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));

            int32_t err = 0;
            for (int step = 0; step < 2000; step++) {
                ASSERT_EQ(0, csoundPerformKsmps(csound));
                if (csoundGetControlChannel(csound, "i1Ready", &err) == FL(1.0) &&
                    csoundGetControlChannel(csound, "i2Ready", &err) == FL(1.0)) {
                    break;
                }
                csoundSleep(1);
            }
            ASSERT_EQ(FL(1.0), csoundGetControlChannel(csound, "i1Ready", &err));
            ASSERT_EQ(FL(1.0), csoundGetControlChannel(csound, "i2Ready", &err));

            const char *redefinedUdo = R"(
opcode BumpShared():void
  gkShared += 1
endop
)";
            ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, redefinedUdo));
            csoundSetControlChannel(csound, "trig", FL(1.0));
            for (int step = 0; step < 2000; step++) {
                ASSERT_EQ(0, csoundPerformKsmps(csound));
                if (csoundGetControlChannel(csound, "i1Bound", &err) == FL(1.0)) {
                    break;
                }
                csoundSleep(1);
            }
            ASSERT_EQ(FL(1.0), csoundGetControlChannel(csound, "i1Bound", &err));

            csoundSetControlChannel(csound, "go", FL(1.0));
            for (int i = 0; i < 64; i++) {
                ASSERT_EQ(0, csoundPerformKsmps(csound));
            }

            EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "bad", &err));
            EXPECT_EQ(0, err);
            EXPECT_EQ(FL(64.0), csoundGetControlChannel(csound, "checked", &err));
            EXPECT_EQ(0, err);
            EXPECT_EQ(FL(64.0), csoundGetControlChannel(csound, "seen", &err));
            EXPECT_EQ(0, err);
            csoundDestroy(csound);
        }
    }
}

namespace {

int32_t parcsAtomicLoadInt32(int32_t *p)
{
#if defined(MSVC)
    static_assert(sizeof(int32_t) == sizeof(long),
                  "MSVC long must be 32-bit");
    return static_cast<int32_t>(
        _InterlockedExchangeAdd(reinterpret_cast<volatile long *>(p), 0));
#elif defined(HAVE_ATOMIC_BUILTIN)
    return __atomic_load_n(p, __ATOMIC_SEQ_CST);
#else
    return *p;
#endif
}

uint64_t parcsAtomicLoadUint64(uint64_t *p)
{
#if defined(MSVC)
    static_assert(sizeof(uint64_t) == sizeof(__int64),
                  "MSVC __int64 must be 64-bit");
    return static_cast<uint64_t>(
        _InterlockedCompareExchange64(
            reinterpret_cast<volatile __int64 *>(p), 0, 0));
#elif defined(HAVE_ATOMIC_BUILTIN)
    return __atomic_load_n(p, __ATOMIC_SEQ_CST);
#else
    return *p;
#endif
}

struct ParcsHoldInitState {
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false;
    bool released = false;
};

int32_t parcsHoldInitOpcode(CSOUND *csound, void *)
{
    auto *state = static_cast<ParcsHoldInitState *>(csoundGetHostData(csound));
    if (state == nullptr) {
        return CSOUND_ERROR;
    }
    std::unique_lock<std::mutex> lock(state->mutex);
    state->entered = true;
    state->cv.notify_all();
    return state->cv.wait_for(lock, std::chrono::seconds(10),
                              [state] { return state->released; })
        ? CSOUND_SUCCESS
        : CSOUND_ERROR;
}

}  // namespace

TEST(ParcsTests, DirtyDagLockContentionSerializesActiveNotes)
{
#if !CSOUND_SPINLOCK_AVAILABLE || \
    (!defined(HAVE_ATOMIC_BUILTIN) && !defined(MSVC))
    GTEST_SKIP() << "Realtime publication requires native atomics";
#else
    struct SpinLockGuardThread {
        spin_lock_t *lock;
        std::atomic<bool> acquired{false};
        std::atomic<bool> release{false};
        std::thread worker;

        explicit SpinLockGuardThread(spin_lock_t *l) : lock(l) {
            worker = std::thread([this]() {
                csoundSpinLock(lock);
                acquired.store(true, std::memory_order_release);
                while (!release.load(std::memory_order_acquire)) {
                    csoundSleep(1);
                }
                csoundSpinUnLock(lock);
            });
            while (!acquired.load(std::memory_order_acquire)) {
                csoundSleep(1);
            }
        }

        void unlockAndJoin() {
            if (worker.joinable()) {
                release.store(true, std::memory_order_release);
                worker.join();
            }
        }

        ~SpinLockGuardThread() {
            unlockAndJoin();
        }
    };

    for (int threads : {2, 4}) {
        SCOPED_TRACE(threads);
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, csound);
        std::string jOpt = "-j" + std::to_string(threads);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "--realtime"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, jOpt.c_str()));

        // instr 1 uses no channels so instr 1 and instr 2 initially share no
        // DAG dependencies (dag_task_dep[1] == nullptr), while instr 3 reads
        // gkChain so dag_task_dep[2] != nullptr.
        const char *orc = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
gkShared init 0
gkChain init 0
gkTrig1 init 0
gkGo init 0

opcode BumpShared():void
  kNoop = 0
endop

instr 1
  kBound init 0
  if gkTrig1 == 1 && kBound == 0 then
    kBound = 1
    reinit bindNow
  endif
  if gkGo == 1 then
    gkChain += 1
  endif
  igoto skipInit
  if gkGo == 0 kgoto skipInit
bindNow:
  BumpShared
  rireturn
skipInit:
endin

instr 2
  kExp init 0
  kBad init 0
  if gkGo == 1 then
    kExp += 1
    if gkShared != kExp then
      kBad += 1
    endif
  endif
  chnset kBad, "bad"
  chnset gkShared, "seen"
  chnset kExp, "checked"
endin

instr 3
  kExp3 init 0
  kBad3 init 0
  if gkGo == 1 then
    kExp3 += 1
    if gkChain != kExp3 then
      kBad3 += 1
    endif
  endif
  chnset kBad3, "bad3"
  chnset kExp3, "checked3"
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orc));
        csoundReadScore(csound, "i 1 0 10\ni 2 0 10\ni 3 0 10\ne 11\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        ASSERT_TRUE(csound->realtime_locks_initialized);

        bool allReady = false;
        for (int step = 0; step < 2000; step++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            if (csound->dag_num_active == 3 &&
                parcsAtomicLoadInt32(&csound->dag_changed) == 0 &&
                csound->dag_task_map != nullptr &&
                csound->dag_task_map[0]->insno == 1 &&
                csound->dag_task_map[1]->insno == 2 &&
                csound->dag_task_map[2]->insno == 3 &&
                parcsAtomicLoadInt32(&csound->dag_task_map[0]->init_done) == 1 &&
                parcsAtomicLoadInt32(&csound->dag_task_map[1]->init_done) == 1 &&
                parcsAtomicLoadInt32(&csound->dag_task_map[2]->init_done) == 1) {
                allReady = true;
                break;
            }
            csoundSleep(1);
        }
        ASSERT_TRUE(allReady);
        ASSERT_EQ(nullptr, csound->dag_task_dep[1]);
        ASSERT_NE(nullptr, csound->dag_task_dep[2]);
        INSDS *instr1Ip = csound->dag_task_map[0];

        // Redefine BumpShared to write gkShared and request deferred reinit.
        const char *redefineOrc = R"(
opcode BumpShared():void
  gkShared += 1
endop
gkTrig1 init 1
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, redefineOrc));
        ASSERT_GT(parcsAtomicLoadInt32(&csound->dag_changed), 0);

        {
            SpinLockGuardThread holder(&csound->alloc_spinlock);
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            EXPECT_EQ(nullptr, csound->dag_task_dep[1]);
            EXPECT_GT(parcsAtomicLoadInt32(&csound->dag_changed), 0);
            holder.unlockAndJoin();
        }

        // Wait for async ALLOC_DATA_REINIT_PASS to complete without rebuilding
        // the parallel DAG via csoundPerformKsmps.
        bool bound = false;
        for (int step = 0; step < 2000; step++) {
            if (parcsAtomicLoadInt32(&instr1Ip->init_done) == 1 &&
                parcsAtomicLoadUint64(&instr1Ip->init_pass) >= 2) {
                bound = true;
                break;
            }
            csoundSleep(1);
        }
        ASSERT_TRUE(bound);
        ASSERT_EQ(nullptr, csound->dag_task_dep[1]);
        ASSERT_GT(parcsAtomicLoadInt32(&csound->dag_changed), 0);

        // Enable shared writes/checks, then run 32 control blocks with
        // alloc_spinlock continuously held on another thread so dag_build()
        // must take its dirty-DAG fallback on every block.
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, "gkGo init 1\n"));
        {
            SpinLockGuardThread holder(&csound->alloc_spinlock);
            for (int i = 0; i < 32; i++) {
                ASSERT_EQ(0, csoundPerformKsmps(csound));
                EXPECT_GT(parcsAtomicLoadInt32(&csound->dag_changed), 0);
                EXPECT_EQ(nullptr, csound->dag_task_dep[1]);
            }
            holder.unlockAndJoin();
        }

        int32_t err = 0;
        EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "bad", &err));
        EXPECT_EQ(0, err);
        EXPECT_EQ(FL(32.0), csoundGetControlChannel(csound, "checked", &err));
        EXPECT_EQ(0, err);
        EXPECT_EQ(FL(32.0), csoundGetControlChannel(csound, "seen", &err));
        EXPECT_EQ(0, err);
        EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "bad3", &err));
        EXPECT_EQ(0, err);
        EXPECT_EQ(FL(32.0), csoundGetControlChannel(csound, "checked3", &err));
        EXPECT_EQ(0, err);

        // Once the lock is released, the next k-cycle rebuilds the DAG with
        // the new instr 1 -> instr 2 dependency edge.
        for (int i = 0; i < 32; i++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
        }
        EXPECT_EQ(0, parcsAtomicLoadInt32(&csound->dag_changed));
        ASSERT_NE(nullptr, csound->dag_task_dep[1]);
        EXPECT_NE(0, csound->dag_task_dep[1][0]);
        EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "bad", &err));
        EXPECT_EQ(0, err);
        EXPECT_EQ(FL(64.0), csoundGetControlChannel(csound, "checked", &err));
        EXPECT_EQ(0, err);
        EXPECT_EQ(FL(64.0), csoundGetControlChannel(csound, "seen", &err));
        EXPECT_EQ(0, err);
        EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "bad3", &err));
        EXPECT_EQ(0, err);
        EXPECT_EQ(FL(64.0), csoundGetControlChannel(csound, "checked3", &err));
        EXPECT_EQ(0, err);

        csoundDestroy(csound);
    }
#endif
}

TEST(ParcsTests, DirtyDagLockContentionRunsNewlyReadyNote)
{
#if !CSOUND_SPINLOCK_AVAILABLE || \
    (!defined(HAVE_ATOMIC_BUILTIN) && !defined(MSVC))
    GTEST_SKIP() << "Realtime publication requires native atomics";
#else
    struct SpinLockGuardThread {
        spin_lock_t *lock;
        std::atomic<bool> acquired{false};
        std::atomic<bool> release{false};
        std::thread worker;

        explicit SpinLockGuardThread(spin_lock_t *l) : lock(l) {
            worker = std::thread([this]() {
                csoundSpinLock(lock);
                acquired.store(true, std::memory_order_release);
                while (!release.load(std::memory_order_acquire)) {
                    csoundSleep(1);
                }
                csoundSpinUnLock(lock);
            });
            while (!acquired.load(std::memory_order_acquire)) {
                csoundSleep(1);
            }
        }

        void unlockAndJoin() {
            if (worker.joinable()) {
                release.store(true, std::memory_order_release);
                worker.join();
            }
        }

        ~SpinLockGuardThread() {
            unlockAndJoin();
        }
    };

    for (int threads : {2, 4}) {
        SCOPED_TRACE(threads);
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, csound);
        std::string jOpt = "-j" + std::to_string(threads);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "--realtime"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, jOpt.c_str()));

        const char *orc = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  kCount init 0
  kCount += 1
  chnset kCount, "i1"
endin

instr 2
  kCount init 0
  kCount += 1
  chnset kCount, "i2"
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orc));
        csoundReadScore(csound, "i 1 0 10\ne 11\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        ASSERT_TRUE(csound->realtime_locks_initialized);

        bool instr1Ready = false;
        for (int step = 0; step < 2000; step++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            if (csound->dag_num_active == 1 &&
                parcsAtomicLoadInt32(&csound->dag_changed) == 0 &&
                csound->dag_task_map != nullptr &&
                csound->dag_task_map[0]->insno == 1 &&
                parcsAtomicLoadInt32(&csound->dag_task_map[0]->init_done) == 1) {
                instr1Ready = true;
                break;
            }
            csoundSleep(1);
        }
        ASSERT_TRUE(instr1Ready);
        ASSERT_EQ(1, csound->dag_num_active);

        // Queue instr 2 and run one control block so sense_events pushes it
        // into alloc_queue while the DAG still only knows instr 1.
        csoundReadScore(csound, "i 2 0 10\n");
        ASSERT_EQ(0, csoundPerformKsmps(csound));
        ASSERT_EQ(1, csound->dag_num_active);

        // Wait without calling csoundPerformKsmps so the DAG stays stale
        // (dag_num_active == 1, dag_changed > 0) while instr 2 is linked in
        // actanchor with init_done == 1.
        bool instr2LinkedAndReady = false;
        for (int step = 0; step < 2000; step++) {
            csoundSpinLock(&csound->alloc_spinlock);
            for (INSDS *ip = csound->actanchor.nxtact; ip != nullptr;
                 ip = ip->nxtact) {
                if (ip->insno == 2 &&
                    parcsAtomicLoadInt32(&ip->init_done) == 1 &&
                    parcsAtomicLoadInt32(&csound->dag_changed) > 0) {
                    instr2LinkedAndReady = true;
                    break;
                }
            }
            csoundSpinUnLock(&csound->alloc_spinlock);
            if (instr2LinkedAndReady) {
                break;
            }
            csoundSleep(1);
        }
        ASSERT_TRUE(instr2LinkedAndReady);
        ASSERT_EQ(1, csound->dag_num_active);
        int32_t err = 0;
        ASSERT_EQ(FL(0.0), csoundGetControlChannel(csound, "i2", &err));

        // Hold alloc_spinlock across csoundPerformKsmps: dag_build cannot take
        // the lock, so kperf must walk actanchor serially and run ready instr 2.
        {
            SpinLockGuardThread holder(&csound->alloc_spinlock);
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            EXPECT_GT(parcsAtomicLoadInt32(&csound->dag_changed), 0);
            EXPECT_EQ(1, csound->dag_num_active);
            EXPECT_EQ(FL(1.0), csoundGetControlChannel(csound, "i2", &err));
            EXPECT_EQ(0, err);
            holder.unlockAndJoin();
        }

        // Next block rebuilds the DAG for both active instruments.
        ASSERT_EQ(0, csoundPerformKsmps(csound));
        EXPECT_EQ(0, parcsAtomicLoadInt32(&csound->dag_changed));
        EXPECT_EQ(2, csound->dag_num_active);
        EXPECT_EQ(FL(2.0), csoundGetControlChannel(csound, "i2", &err));
        EXPECT_EQ(0, err);

        csoundDestroy(csound);
    }
#endif
}

TEST(ParcsTests, DeferredUdoInitPreservesConcurrentRelease)
{
#if !defined(PARCS) || !CSOUND_SPINLOCK_AVAILABLE || \
    (!defined(HAVE_ATOMIC_BUILTIN) && !defined(MSVC))
    GTEST_SKIP() << "Requires realtime PARCS";
#else
    ParcsHoldInitState state;
    auto engine = std::unique_ptr<CSOUND, decltype(&csoundDestroy)>(
        csoundCreate(&state, nullptr), csoundDestroy);
    CSOUND *csound = engine.get();
    ASSERT_NE(nullptr, csound);

    struct ReleaseInit {
        ParcsHoldInitState &state;
        void resume() {
            {
                std::lock_guard<std::mutex> lock(state.mutex);
                state.released = true;
            }
            state.cv.notify_all();
        }
        ~ReleaseInit() { resume(); }
    } releaseInit{state};

    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0 --realtime -j2"));
    ASSERT_EQ(OK, csoundAppendOpcode(csound, "test_nested_release_gate", sizeof(OPDS),
                                     0, "", "", parcsHoldInitOpcode, nullptr, nullptr));
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
sr = 8192
ksmps = 32
nchnls = 1

opcode NestedTiming():void
  test_nested_release_gate
  xtratim 2
endop

instr 1
  xtratim 1
  kDid init 0
  igoto done
  if kDid == 0 then
    kDid = 1
    reinit again
  endif
  kgoto done
again:
  NestedTiming
  rireturn
done:
endin
)"));
    csoundReadScore(csound, "i 1 0 0.25\nf 0 3\ne\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));

    auto entered = [&] {
        std::lock_guard<std::mutex> lock(state.mutex);
        return state.entered;
    };
    for (int block = 0; block < 16 && !entered(); ++block) {
        ASSERT_EQ(0, csoundPerformKsmps(csound));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!entered() && alloc_queue_has_pending(csound) &&
               std::chrono::steady_clock::now() < deadline)
            csoundSleep(1);
    }
    ASSERT_TRUE(entered());

    auto readTiming = [&] {
        csoundSpinLock(&csound->alloc_spinlock);
        INSDS *note = csound->frstoff;
        auto timing = note != nullptr
            ? std::make_tuple(note, note->relesing != 0, note->offtim, note->offbet, note->xtratim)
            : std::make_tuple(note, false, cs_double{}, cs_double{}, int32_t{});
        csoundSpinUnLock(&csound->alloc_spinlock);
        return timing;
    };
    const auto [note, releasing, nominalEnd, nominalBeatEnd, nominalExtra] = readTiming();
    ASSERT_NE(nullptr, note);
    ASSERT_FALSE(releasing);
    ASSERT_EQ(256, nominalExtra);

    for (int block = 0; block < 128 && !std::get<1>(readTiming()); ++block)
        ASSERT_EQ(0, csoundPerformKsmps(csound));
    const auto [releasingNote, inRelease, releaseEnd, releaseBeatEnd, oldExtra] = readTiming();
    ASSERT_EQ(note, releasingNote);
    ASSERT_TRUE(inRelease);
    ASSERT_GT(releaseEnd, nominalEnd);
    ASSERT_GT(releaseBeatEnd, nominalBeatEnd);
    ASSERT_EQ(256, oldExtra);

    releaseInit.resume();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (alloc_queue_has_pending(csound) &&
           std::chrono::steady_clock::now() < deadline)
        csoundSleep(1);
    ASSERT_FALSE(alloc_queue_has_pending(csound));

    ASSERT_EQ(0, csoundPerformKsmps(csound));
    const auto [finished, stillReleasing, finalEnd, finalBeatEnd, extra] = readTiming();
    EXPECT_EQ(note, finished);
    EXPECT_TRUE(stillReleasing);
    EXPECT_EQ(releaseEnd, finalEnd);
    EXPECT_EQ(releaseBeatEnd, finalBeatEnd);
    EXPECT_EQ(512, extra);
    EXPECT_EQ(0, csoundErrCnt(csound));
#endif
}

TEST(ParcsTests, ChildUdoRealtimeReinitKeepsRootOrdered)
{
#if !CSOUND_SPINLOCK_AVAILABLE || \
    (!defined(HAVE_ATOMIC_BUILTIN) && !defined(MSVC))
    GTEST_SKIP() << "Realtime publication requires native atomics";
#else
    // Part A: when a child UDO is paused inside realtime reinit (root ready,
    // child not init_done), dag_build() must keep the root note ordered.
    {
        ParcsHoldInitState holdState;
        CSOUND *csound = csoundCreate(&holdState, nullptr);
        ASSERT_NE(nullptr, csound);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "--realtime"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-j2"));
        ASSERT_EQ(0, csoundAppendOpcode(csound, "test_parcs_hold_init",
                                        sizeof(OPDS), 0, "", "",
                                        parcsHoldInitOpcode, nullptr, nullptr));

        const char *orc = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
gkTrig init 0
gkOneRunning init 0
gkTwoRunning init 0

opcode ChildReinit():void
  kDid init 0
  if gkTrig == 1 && kDid == 0 then
    kDid = 1
    reinit pauseHere
  endif
  igoto afterPause
pauseHere:
  test_parcs_hold_init
  rireturn
afterPause:
endop

instr 1
  gkOneRunning = 1
  ChildReinit
endin

instr 2
  gkTwoRunning = 1
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orc));
        csoundReadScore(csound, "i 1 0 10\ni 2 0 10\ne 11\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        ASSERT_TRUE(csound->realtime_locks_initialized);

        bool ready = false;
        for (int step = 0; step < 2000; step++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            if (csound->dag_num_active == 2 &&
                parcsAtomicLoadInt32(&csound->dag_changed) == 0 &&
                csound->dag_task_map != nullptr &&
                csound->dag_task_map[0]->insno == 1 &&
                csound->dag_task_map[1]->insno == 2 &&
                parcsAtomicLoadInt32(&csound->dag_task_map[0]->init_done) == 1 &&
                parcsAtomicLoadInt32(&csound->dag_task_map[1]->init_done) == 1) {
                ready = true;
                break;
            }
            csoundSleep(1);
        }
        ASSERT_TRUE(ready);
        ASSERT_EQ(nullptr, csound->dag_task_dep[1]);
        INSDS *rootIp = csound->dag_task_map[0];
        ASSERT_NE(nullptr, rootIp->opcod_deact);
        INSDS *childIp = static_cast<UOPCODE *>(rootIp->opcod_deact)->ip;
        ASSERT_NE(nullptr, childIp);

        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, "gkTrig init 1\n"));
        bool testedInReinit = false;
        for (int step = 0; step < 2000; step++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            bool entered = false;
            {
                std::lock_guard<std::mutex> lock(holdState.mutex);
                entered = holdState.entered;
            }
            if (entered) {
                if (parcsAtomicLoadInt32(&csound->dag_changed) > 0) {
                    ASSERT_EQ(0, csoundPerformKsmps(csound));
                }
                EXPECT_EQ(1, parcsAtomicLoadInt32(&rootIp->init_done));
                EXPECT_EQ(0, parcsAtomicLoadInt32(&childIp->init_done));
                EXPECT_EQ(0, parcsAtomicLoadInt32(&csound->dag_changed));
                ASSERT_NE(nullptr, csound->dag_task_dep[1]);
                EXPECT_NE(0, csound->dag_task_dep[1][0]);
                testedInReinit = true;
                break;
            }
            csoundSleep(1);
        }
        ASSERT_TRUE(testedInReinit);

        {
            std::lock_guard<std::mutex> lock(holdState.mutex);
            holdState.released = true;
        }
        holdState.cv.notify_all();
        for (int step = 0; step < 2000; step++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            if (parcsAtomicLoadInt32(&childIp->init_done) == 1 &&
                parcsAtomicLoadInt32(&csound->dag_changed) == 0) {
                break;
            }
            csoundSleep(1);
        }
        EXPECT_EQ(1, parcsAtomicLoadInt32(&childIp->init_done));
        csoundSetHostData(csound, nullptr);
        csoundDestroy(csound);
    }

    // Part B: live redefined nested UDO bound by a child UDO's realtime reinit.
    for (int threads : {2, 4}) {
        SCOPED_TRACE(threads);
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, csound);
        std::string jOpt = "-j" + std::to_string(threads);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "--realtime"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, jOpt.c_str()));

        const char *orc = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
gkShared init 0

opcode BumpShared():void
  kNoop = 0
endop

opcode ChildCaller():void
  kTrig chnget "trig"
  kGo chnget "go"
  kBound init 0
  iBound init 0
  if kTrig == 1 && kBound == 0 then
    kBound = 1
    reinit bindChild
  endif
  igoto skipChildInit
  if kGo == 0 kgoto skipChildInit
bindChild:
  BumpShared
  iBound = 1
  rireturn
skipChildInit:
  kDone = iBound
  chnset kDone, "childBound"
endop

instr 1
  kReady = 1
  chnset kReady, "i1Ready"
  ChildCaller
endin

instr 2
  kReady = 1
  chnset kReady, "i2Ready"
  kGo chnget "go"
  kExp init 0
  kBad init 0
  if kGo == 1 then
    kExp += 1
    if gkShared != kExp then
      kBad += 1
    endif
  endif
  chnset kBad, "bad"
  chnset gkShared, "seen"
  chnset kExp, "checked"
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orc));
        csoundReadScore(csound, "i 1 0 10\ni 2 0 10\ne 11\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));

        int32_t err = 0;
        for (int step = 0; step < 2000; step++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            if (csoundGetControlChannel(csound, "i1Ready", &err) == FL(1.0) &&
                csoundGetControlChannel(csound, "i2Ready", &err) == FL(1.0)) {
                break;
            }
            csoundSleep(1);
        }
        ASSERT_EQ(FL(1.0), csoundGetControlChannel(csound, "i1Ready", &err));
        ASSERT_EQ(FL(1.0), csoundGetControlChannel(csound, "i2Ready", &err));

        const char *redefinedUdo = R"(
opcode BumpShared():void
  gkShared += 1
endop
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, redefinedUdo));
        csoundSetControlChannel(csound, "trig", FL(1.0));
        for (int step = 0; step < 2000; step++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            if (csoundGetControlChannel(csound, "childBound", &err) == FL(1.0)) {
                break;
            }
            csoundSleep(1);
        }
        ASSERT_EQ(FL(1.0), csoundGetControlChannel(csound, "childBound", &err));

        csoundSetControlChannel(csound, "go", FL(1.0));
        for (int i = 0; i < 64; i++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
        }

        EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "bad", &err));
        EXPECT_EQ(0, err);
        EXPECT_EQ(FL(64.0), csoundGetControlChannel(csound, "checked", &err));
        EXPECT_EQ(0, err);
        EXPECT_EQ(FL(64.0), csoundGetControlChannel(csound, "seen", &err));
        EXPECT_EQ(0, err);
        csoundDestroy(csound);
    }
#endif
}

TEST(ParcsTests, DirtyDagFallbackWithConcurrentNoteInserts)
{
#if !CSOUND_SPINLOCK_AVAILABLE || \
    (!defined(HAVE_ATOMIC_BUILTIN) && !defined(MSVC))
    GTEST_SKIP() << "Realtime publication requires native atomics";
#else
    struct SpinLockGuardThread {
        spin_lock_t *lock;
        std::atomic<bool> acquired{false};
        std::atomic<bool> release{false};
        std::thread worker;

        explicit SpinLockGuardThread(spin_lock_t *l) : lock(l) {
            worker = std::thread([this]() {
                csoundSpinLock(lock);
                acquired.store(true, std::memory_order_release);
                while (!release.load(std::memory_order_acquire)) {
                    csoundSleep(1);
                }
                csoundSpinUnLock(lock);
            });
            while (!acquired.load(std::memory_order_acquire)) {
                csoundSleep(1);
            }
        }

        void unlockAndJoin() {
            if (worker.joinable()) {
                release.store(true, std::memory_order_release);
                worker.join();
            }
        }

        ~SpinLockGuardThread() {
            unlockAndJoin();
        }
    };

    for (int threads : {2, 4}) {
        SCOPED_TRACE(threads);
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, csound);
        std::string jOpt = "-j" + std::to_string(threads);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "--realtime"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, jOpt.c_str()));

        const char *orc = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
gkHeadSeen init 0
gkTailSeen init 0

instr 1
  gkHeadSeen += 1
  chnset gkHeadSeen, "headSeen"
endin

instr 2
  kCount init 0
  kCount += 1
  chnset kCount, "steady"
endin

instr 3
  kCount init 0
  kCount += 1
  chnset kCount, "newlyReady"
endin

instr 4
  gkTailSeen += 1
  chnset gkTailSeen, "tailSeen"
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orc));
        csoundReadScore(csound, "i 2 0 10\ne 11\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        ASSERT_TRUE(csound->realtime_locks_initialized);

        bool steadyReady = false;
        for (int step = 0; step < 2000; step++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            if (csound->dag_num_active == 1 &&
                parcsAtomicLoadInt32(&csound->dag_changed) == 0 &&
                csound->dag_task_map != nullptr &&
                csound->dag_task_map[0]->insno == 2 &&
                parcsAtomicLoadInt32(&csound->dag_task_map[0]->init_done) == 1) {
                steadyReady = true;
                break;
            }
            csoundSleep(1);
        }
        ASSERT_TRUE(steadyReady);

        // Queue instr 3 and wait until linked + init_done while DAG still has
        // only instr 2, then run under alloc_spinlock contention.
        csoundReadScore(csound, "i 3 0 10\n");
        ASSERT_EQ(0, csoundPerformKsmps(csound));
        bool instr3Ready = false;
        for (int step = 0; step < 2000; step++) {
            csoundSpinLock(&csound->alloc_spinlock);
            for (INSDS *ip = csound->actanchor.nxtact; ip != nullptr;
                 ip = ip->nxtact) {
                if (ip->insno == 3 &&
                    parcsAtomicLoadInt32(&ip->init_done) == 1 &&
                    parcsAtomicLoadInt32(&csound->dag_changed) > 0) {
                    instr3Ready = true;
                    break;
                }
            }
            csoundSpinUnLock(&csound->alloc_spinlock);
            if (instr3Ready) {
                break;
            }
            csoundSleep(1);
        }
        ASSERT_TRUE(instr3Ready);

        int32_t err = 0;
        cs_float steadyBefore = csoundGetControlChannel(csound, "steady", &err);
        ASSERT_EQ(FL(0.0), csoundGetControlChannel(csound, "newlyReady", &err));
        {
            SpinLockGuardThread holder(&csound->alloc_spinlock);
            ASSERT_NE(nullptr, csound->dag_active_snapshot);
            EXPECT_GE(csound->dag_active_snapshot->count, 2);
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            EXPECT_GT(csoundGetControlChannel(csound, "steady", &err), steadyBefore);
            EXPECT_EQ(FL(1.0), csoundGetControlChannel(csound, "newlyReady", &err));
            holder.unlockAndJoin();
        }

        // Repeatedly insert short notes splicing at both head (instr 1) and
        // tail (instr 4) of actanchor concurrently with kperf()/dag_build().
        for (int iter = 0; iter < 64; iter++) {
            if ((iter % 8) == 0) {
                csoundReadScore(csound, "i 1 0 0.02\ni 4 0 0.02\n");
            }
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            csoundSleep(1);
        }

        // Wait for queued short notes to initialize and run cleanly.
        bool sawHeadAndTail = false;
        for (int step = 0; step < 2000; step++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            if (csoundGetControlChannel(csound, "headSeen", &err) > FL(0.0) &&
                csoundGetControlChannel(csound, "tailSeen", &err) > FL(0.0)) {
                sawHeadAndTail = true;
                break;
            }
            csoundSleep(1);
        }

        EXPECT_TRUE(sawHeadAndTail);
        EXPECT_GT(csoundGetControlChannel(csound, "headSeen", &err), FL(0.0));
        EXPECT_EQ(0, err);
        EXPECT_GT(csoundGetControlChannel(csound, "tailSeen", &err), FL(0.0));
        EXPECT_EQ(0, err);
        EXPECT_GT(csoundGetControlChannel(csound, "newlyReady", &err), FL(60.0));
        EXPECT_EQ(0, err);
        EXPECT_EQ(0, csoundErrCnt(csound));
        csoundDestroy(csound);
    }
#endif
}

namespace {
struct DagCallocFailHook {
    void *(*origCalloc)(CSOUND *, size_t) = nullptr;
    CSOUND *target = nullptr;
    std::thread::id perfThread{};
    size_t minBytes = 0;
    std::atomic<bool> armed{false};
    std::atomic<bool> tripped{false};
};

DagCallocFailHook &getDagCallocFailHook()
{
    static DagCallocFailHook hook;
    return hook;
}

void *dagFailOnceCalloc(CSOUND *cs, size_t nbytes)
{
    DagCallocFailHook &hook = getDagCallocFailHook();
    if (cs == hook.target &&
        nbytes >= hook.minBytes &&
        std::this_thread::get_id() == hook.perfThread &&
        hook.armed.exchange(false, std::memory_order_acq_rel)) {
        hook.tripped.store(true, std::memory_order_release);
        return hook.origCalloc(cs, SIZE_MAX);
    }
    return hook.origCalloc(cs, nbytes);
}
}  // namespace

TEST(ParcsTests, DagBuildAllocationFailureReleasesAllocSpinlock)
{
#if !CSOUND_SPINLOCK_AVAILABLE || \
    (!defined(HAVE_ATOMIC_BUILTIN) && !defined(MSVC))
    GTEST_SKIP() << "Realtime publication requires native atomics";
#else
    // A queued note can still be publishing under alloc_spinlock when the
    // render thread returns. Wait for the worker before changing its Calloc
    // hook or checking whether the render thread left the lock held.
    auto initFinished = [](CSOUND *csound) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (alloc_queue_has_pending(csound) &&
               std::chrono::steady_clock::now() < deadline)
            csoundSleep(1);
        return !alloc_queue_has_pending(csound);
    };

    // Subcase A: task_deps Calloc failure on rebuild leaves alloc_spinlock unlocked
    // and allows subsequent DAG rebuild + realtime teardown without hanging.
    {
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, csound);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "--realtime"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-j2"));

        const char *orc = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  kA = 1
endin

instr 2
  kB = 2
endin

instr 3
  kC = 3
  chnset 1, "i3Ran"
endin

instr 4
  chnset 42, "i4Recovered"
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orc));
        csoundReadScore(csound, "i 1 0 10\ni 2 0 10\ne 11\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        ASSERT_TRUE(csound->realtime_locks_initialized);

        bool builtTwo = false;
        for (int step = 0; step < 2000; step++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            if (csound->dag_num_active == 2 &&
                parcsAtomicLoadInt32(&csound->dag_changed) == 0 &&
                csound->dag_task_status != nullptr) {
                builtTwo = true;
                break;
            }
            csoundSleep(1);
        }
        ASSERT_TRUE(builtTwo);

        csoundReadScore(csound, "i 3 0 10\n");
        ASSERT_EQ(0, csoundPerformKsmps(csound));
        bool instr3Linked = false;
        for (int step = 0; step < 2000; step++) {
            csoundSpinLock(&csound->alloc_spinlock);
            for (INSDS *ip = csound->actanchor.nxtact; ip != nullptr;
                 ip = ip->nxtact) {
                if (ip->insno == 3 &&
                    parcsAtomicLoadInt32(&csound->dag_changed) > 0) {
                    instr3Linked = true;
                    break;
                }
            }
            csoundSpinUnLock(&csound->alloc_spinlock);
            if (instr3Linked) {
                break;
            }
            csoundSleep(1);
        }
        ASSERT_TRUE(instr3Linked);
        ASSERT_TRUE(initFinished(csound));

        DagCallocFailHook &hook = getDagCallocFailHook();
        hook.origCalloc = csound->Calloc;
        hook.target = csound;
        hook.perfThread = std::this_thread::get_id();
        hook.minBytes = 0;
        hook.tripped.store(false, std::memory_order_release);
        hook.armed.store(true, std::memory_order_release);
        csound->Calloc = dagFailOnceCalloc;

        int32_t perfRes = csoundPerformKsmps(csound);
        csound->Calloc = hook.origCalloc;
        hook.armed.store(false, std::memory_order_release);
        hook.target = nullptr;

        EXPECT_TRUE(hook.tripped.load(std::memory_order_acquire));
        EXPECT_EQ(CSOUND_MEMORY, perfRes);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSpinTryLock(&csound->alloc_spinlock));
        csoundSpinUnLock(&csound->alloc_spinlock);
        EXPECT_GT(parcsAtomicLoadInt32(&csound->dag_changed), 0);

        // Next k-cycle recovers cleanly and rebuilds the 3-node DAG, and
        // subsequent realtime event insertion does not block on alloc_spinlock.
        csoundReadScore(csound, "i 4 0 0.2\n");
        bool recovered = false;
        int32_t err = 0;
        for (int step = 0; step < 2000; step++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            if (csound->dag_num_active >= 3 &&
                csoundGetControlChannel(csound, "i4Recovered", &err) == FL(42.0)) {
                recovered = true;
                break;
            }
            csoundSleep(1);
        }
        EXPECT_TRUE(recovered);
        csoundDestroy(csound);
    }

    // Subcase B: create_dag() Calloc failure on first dirty build also leaves
    // alloc_spinlock unlocked and tears down cleanly.
    {
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, csound);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "--realtime"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-j2"));

        const char *orc = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  kOut = 1
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orc));
        csoundReadScore(csound, "i 1 0 10\ne 11\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        ASSERT_TRUE(csound->realtime_locks_initialized);
        ASSERT_EQ(nullptr, csound->dag_task_status);

        // Fail once create_dag() allocates its task arrays (> 1 KiB), leaving
        // sense_events() score queuing intact.
        DagCallocFailHook &hook = getDagCallocFailHook();
        hook.origCalloc = csound->Calloc;
        hook.target = csound;
        hook.perfThread = std::this_thread::get_id();
        hook.minBytes = 1024;
        hook.tripped.store(false, std::memory_order_release);
        hook.armed.store(true, std::memory_order_release);
        csound->Calloc = dagFailOnceCalloc;

        int32_t perfRes = 0;
        for (int step = 0; step < 2000; step++) {
            perfRes = csoundPerformKsmps(csound);
            if (hook.tripped.load(std::memory_order_acquire)) {
                break;
            }
            ASSERT_EQ(0, perfRes);
            csoundSleep(1);
        }
        const bool finished = initFinished(csound);
        csound->Calloc = hook.origCalloc;
        hook.armed.store(false, std::memory_order_release);
        hook.target = nullptr;
        hook.minBytes = 0;

        ASSERT_TRUE(finished);
        EXPECT_TRUE(hook.tripped.load(std::memory_order_acquire));
        EXPECT_EQ(CSOUND_MEMORY, perfRes);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSpinTryLock(&csound->alloc_spinlock));
        csoundSpinUnLock(&csound->alloc_spinlock);
        EXPECT_GT(parcsAtomicLoadInt32(&csound->dag_changed), 0);
        csoundDestroy(csound);
    }
#endif
}

TEST(ParcsTests, SpliceReordersSnapshotAndSynchronizesConcurrentPublish)
{
#if !CSOUND_SPINLOCK_AVAILABLE || \
    (!defined(HAVE_ATOMIC_BUILTIN) && !defined(MSVC))
    GTEST_SKIP() << "Realtime publication requires native atomics";
#else
    struct SpinLockGuardThread {
        spin_lock_t *lock;
        std::atomic<bool> acquired{false};
        std::atomic<bool> release{false};
        std::thread worker;

        explicit SpinLockGuardThread(spin_lock_t *l) : lock(l) {
            worker = std::thread([this]() {
                csoundSpinLock(lock);
                acquired.store(true, std::memory_order_release);
                while (!release.load(std::memory_order_acquire)) {
                    csoundSleep(1);
                }
                csoundSpinUnLock(lock);
            });
            while (!acquired.load(std::memory_order_acquire)) {
                csoundSleep(1);
            }
        }

        void unlockAndJoin() {
            if (worker.joinable()) {
                release.store(true, std::memory_order_release);
                worker.join();
            }
        }

        ~SpinLockGuardThread() {
            unlockAndJoin();
        }
    };

    // Part A: splice() updates the published active snapshot and marks the DAG
    // dirty so contended serial fallback immediately observes the new order.
    for (int threads : {2, 4}) {
        SCOPED_TRACE(threads);
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, csound);
        std::string jOpt = "-j" + std::to_string(threads);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "--realtime"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, jOpt.c_str()));

        const char *orc = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
gkWriter init 0

instr 1
  first@global:Instr = this
  gkWriter = 1
endin

instr 2
  second@global:Instr = this
  gkWriter = 2
endin

instr 3
  chnset gkWriter, "lastWriter"
endin

instr 4
  iRes = splice(second, first, p4)
  chnset iRes, "spliceRes"
  chnset p5, "spliceSeq"
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orc));
        csoundReadScore(csound, "i 1 0 10\ni 2 0 10\ni 3 0 10\ne 11\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        ASSERT_TRUE(csound->realtime_locks_initialized);

        int32_t err = 0;
        bool builtThree = false;
        for (int step = 0; step < 2000; step++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            if (csound->dag_num_active == 3 &&
                parcsAtomicLoadInt32(&csound->dag_changed) == 0 &&
                csound->dag_task_map != nullptr &&
                csound->dag_task_map[0]->insno == 1 &&
                csound->dag_task_map[1]->insno == 2 &&
                csound->dag_task_map[2]->insno == 3 &&
                parcsAtomicLoadInt32(&csound->dag_task_map[0]->init_done) == 1 &&
                parcsAtomicLoadInt32(&csound->dag_task_map[1]->init_done) == 1 &&
                parcsAtomicLoadInt32(&csound->dag_task_map[2]->init_done) == 1 &&
                csoundGetControlChannel(csound, "lastWriter", &err) == FL(2.0)) {
                builtThree = true;
                break;
            }
            csoundSleep(1);
        }
        ASSERT_TRUE(builtThree);

        // Queue splice(second, first, 0): reorders live chain to 2 1 3.
        csoundReadScore(csound, "i 4 0 0 0 1\n");
        ASSERT_EQ(0, csoundPerformKsmps(csound));
        bool splicedOne = false;
        for (int step = 0; step < 2000; step++) {
            if (csoundGetControlChannel(csound, "spliceSeq", &err) == FL(1.0) &&
                parcsAtomicLoadInt32(&csound->dag_changed) > 0) {
                splicedOne = true;
                break;
            }
            csoundSleep(1);
        }
        ASSERT_TRUE(splicedOne);
        EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "spliceRes", &err));

        // Hold alloc_spinlock across csoundPerformKsmps so dag_build cannot take
        // it: serial fallback must read the updated snapshot (2 1 3 -> 1).
        {
            SpinLockGuardThread holder(&csound->alloc_spinlock);
            ASSERT_NE(nullptr, csound->dag_active_snapshot);
            ASSERT_GE(csound->dag_active_snapshot->count, 3);
            EXPECT_EQ(2, csound->dag_active_snapshot->items[0]->insno);
            EXPECT_EQ(1, csound->dag_active_snapshot->items[1]->insno);
            EXPECT_EQ(3, csound->dag_active_snapshot->items[2]->insno);
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            EXPECT_GT(parcsAtomicLoadInt32(&csound->dag_changed), 0);
            EXPECT_EQ(FL(1.0), csoundGetControlChannel(csound, "lastWriter", &err));
            holder.unlockAndJoin();
        }

        // Next cycle rebuilds the DAG in 2 1 3 order cleanly.
        ASSERT_EQ(0, csoundPerformKsmps(csound));
        EXPECT_EQ(0, parcsAtomicLoadInt32(&csound->dag_changed));
        ASSERT_EQ(3, csound->dag_num_active);
        EXPECT_EQ(2, csound->dag_task_map[0]->insno);
        EXPECT_EQ(1, csound->dag_task_map[1]->insno);
        EXPECT_EQ(3, csound->dag_task_map[2]->insno);
        EXPECT_EQ(FL(1.0), csoundGetControlChannel(csound, "lastWriter", &err));

        // Queue splice(second, first, 1): restores live chain and snapshot to 1 2 3.
        csoundReadScore(csound, "i 4 0 0 1 2\n");
        ASSERT_EQ(0, csoundPerformKsmps(csound));
        bool splicedTwo = false;
        for (int step = 0; step < 2000; step++) {
            if (csoundGetControlChannel(csound, "spliceSeq", &err) == FL(2.0) &&
                parcsAtomicLoadInt32(&csound->dag_changed) > 0) {
                splicedTwo = true;
                break;
            }
            csoundSleep(1);
        }
        ASSERT_TRUE(splicedTwo);
        EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "spliceRes", &err));

        {
            SpinLockGuardThread holder(&csound->alloc_spinlock);
            ASSERT_NE(nullptr, csound->dag_active_snapshot);
            ASSERT_GE(csound->dag_active_snapshot->count, 3);
            EXPECT_EQ(1, csound->dag_active_snapshot->items[0]->insno);
            EXPECT_EQ(2, csound->dag_active_snapshot->items[1]->insno);
            EXPECT_EQ(3, csound->dag_active_snapshot->items[2]->insno);
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            EXPECT_EQ(FL(2.0), csoundGetControlChannel(csound, "lastWriter", &err));
            holder.unlockAndJoin();
        }

        csoundDestroy(csound);
    }

    // Part B: concurrent splice_instance() + active-snapshot publication +
    // short-note insertion under --realtime -j2.
    {
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, csound);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "--realtime"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-j2"));

        const char *orc = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  kA = 1
endin

instr 2
  kB = 2
endin

instr 3
  kC = 3
endin

instr 5
  kS init 1
  kS += 1
endin
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orc));
        csoundReadScore(csound, "i 1 0 10\ni 2 0 10\ni 3 0 10\ne 11\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        ASSERT_TRUE(csound->realtime_locks_initialized);

        bool ready = false;
        for (int step = 0; step < 2000; step++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            if (csound->dag_num_active == 3 &&
                parcsAtomicLoadInt32(&csound->dag_changed) == 0 &&
                csound->dag_task_map != nullptr &&
                csound->dag_task_map[0]->insno == 1 &&
                csound->dag_task_map[1]->insno == 2 &&
                parcsAtomicLoadInt32(&csound->dag_task_map[0]->init_done) == 1 &&
                parcsAtomicLoadInt32(&csound->dag_task_map[1]->init_done) == 1 &&
                parcsAtomicLoadInt32(&csound->dag_task_map[2]->init_done) == 1) {
                ready = true;
                break;
            }
            csoundSleep(1);
        }
        ASSERT_TRUE(ready);
        INSDS *first = csound->dag_task_map[0];
        INSDS *second = csound->dag_task_map[1];

        std::atomic<bool> startFlag{false};
        std::atomic<int> spliceFailures{0};
        std::thread splicer([&]() {
            INSTANCEREF srcRef = {second, 0};
            INSTANCEREF dstRef = {first, 0};
            cs_float outVal = 0;
            cs_float modeVal = 0;
            SPLICE_INSTR op = {};
            op.in = &srcRef;
            op.nxt = &dstRef;
            op.out = &outVal;
            op.mode = &modeVal;
            while (!startFlag.load(std::memory_order_acquire)) {
                csoundSleep(1);
            }
            for (int iter = 0; iter < 200; iter++) {
                modeVal = (iter & 1) ? FL(1.0) : FL(0.0);
                outVal = FL(-1.0);
                if (splice_instance(csound, &op) != OK ||
                    outVal != FL(0.0)) {
                    spliceFailures.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });

        startFlag.store(true, std::memory_order_release);
        for (int iter = 0; iter < 64; iter++) {
            if ((iter % 4) == 0) {
                csoundReadScore(csound, "i 5 0 0.01\n");
            }
            ASSERT_EQ(0, csoundPerformKsmps(csound));
        }
        splicer.join();
        EXPECT_EQ(0, spliceFailures.load(std::memory_order_relaxed));

        for (int step = 0; step < 32; step++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
        }
        EXPECT_EQ(0, csoundErrCnt(csound));
        csoundDestroy(csound);
    }
#endif
}

namespace {
struct SnapshotAllocFailState {
    size_t targetSize = 0;
    std::atomic<int> failRemaining{0};
    std::atomic<bool> failAlways{false};
    std::atomic<int> failCount{0};
};

SnapshotAllocFailState &getSnapshotAllocFailState()
{
    static SnapshotAllocFailState state;
    return state;
}

void *snapshotFailAllocHook(size_t sz)
{
    SnapshotAllocFailState &state = getSnapshotAllocFailState();
    if (sz == state.targetSize) {
        if (state.failAlways.load(std::memory_order_acquire)) {
            state.failCount.fetch_add(1, std::memory_order_acq_rel);
            return nullptr;
        }
        int expected = state.failRemaining.load(std::memory_order_acquire);
        while (expected > 0 &&
               !state.failRemaining.compare_exchange_weak(
                   expected, expected - 1, std::memory_order_acq_rel)) {
        }
        if (expected > 0) {
            state.failCount.fetch_add(1, std::memory_order_acq_rel);
            return nullptr;
        }
    }
    return malloc(sz);
}

struct SnapshotAllocHookGuard {
    explicit SnapshotAllocHookGuard(size_t targetBytes, int onceCount, bool always) {
        SnapshotAllocFailState &state = getSnapshotAllocFailState();
        state.targetSize = targetBytes;
        state.failCount.store(0, std::memory_order_release);
        state.failRemaining.store(onceCount, std::memory_order_release);
        state.failAlways.store(always, std::memory_order_release);
#ifdef PARCS
        dag_set_snapshot_alloc_for_test(snapshotFailAllocHook);
#endif
    }
    ~SnapshotAllocHookGuard() {
#ifdef PARCS
        dag_set_snapshot_alloc_for_test(nullptr);
#endif
        SnapshotAllocFailState &state = getSnapshotAllocFailState();
        state.failAlways.store(false, std::memory_order_release);
        state.failRemaining.store(0, std::memory_order_release);
    }
};
}  // namespace

TEST(ParcsTests, SnapshotAllocationFailureDoesNotSkipReadyNoteUnderContention)
{
#if !defined(PARCS) || !CSOUND_SPINLOCK_AVAILABLE || \
    (!defined(HAVE_ATOMIC_BUILTIN) && !defined(MSVC))
    GTEST_SKIP() << "PARCS realtime snapshot requires native atomics";
#else
    struct SpinLockGuardThread {
        spin_lock_t *lock;
        std::atomic<bool> acquired{false};
        std::atomic<bool> release{false};
        std::thread worker;

        explicit SpinLockGuardThread(spin_lock_t *l) : lock(l) {
            worker = std::thread([this]() {
                csoundSpinLock(lock);
                acquired.store(true, std::memory_order_release);
                while (!release.load(std::memory_order_acquire)) {
                    csoundSleep(1);
                }
                csoundSpinUnLock(lock);
            });
            while (!acquired.load(std::memory_order_acquire)) {
                csoundSleep(1);
            }
        }

        void unlockAndJoin() {
            if (worker.joinable()) {
                release.store(true, std::memory_order_release);
                worker.join();
            }
        }

        ~SpinLockGuardThread() {
            unlockAndJoin();
        }
    };

    const size_t twoItemSnapBytes =
        offsetof(DAG_ACTIVE_SNAPSHOT, items) + sizeof(INSDS *) * 2;
    const char *orc = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  kCount init 0
  kCount += 1
  chnset kCount, "i1"
endin

instr 2
  kCount init 0
  kCount += 1
  chnset kCount, "i2"
endin
)";

    // Subcase A: 1-shot dag_alloc_snapshot(2) failure at splice time recovers
    // before instance_publish_ready(), so note 2 is included in the snapshot
    // and runs on every contended period.
    {
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, csound);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "--realtime"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-j2"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orc));
        csoundReadScore(csound, "i 1 0 10\ne 11\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        ASSERT_TRUE(csound->realtime_locks_initialized);

        bool instr1Ready = false;
        for (int step = 0; step < 2000; step++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            if (csound->dag_num_active == 1 &&
                parcsAtomicLoadInt32(&csound->dag_changed) == 0 &&
                csound->dag_task_map != nullptr &&
                csound->dag_task_map[0]->insno == 1 &&
                parcsAtomicLoadInt32(&csound->dag_task_map[0]->init_done) == 1) {
                instr1Ready = true;
                break;
            }
            csoundSleep(1);
        }
        ASSERT_TRUE(instr1Ready);

        int32_t err = 0;
        {
            SnapshotAllocHookGuard guard(twoItemSnapBytes, 1, false);
            csoundReadScore(csound, "i 2 0 10\n");
            ASSERT_EQ(0, csoundPerformKsmps(csound));

            bool instr2Ready = false;
            for (int step = 0; step < 2000; step++) {
                csoundSpinLock(&csound->alloc_spinlock);
                for (INSDS *ip = csound->actanchor.nxtact; ip != nullptr;
                     ip = ip->nxtact) {
                    if (ip->insno == 2 &&
                        parcsAtomicLoadInt32(&ip->init_done) == 1 &&
                        parcsAtomicLoadInt32(&csound->dag_changed) > 0) {
                        instr2Ready = true;
                        break;
                    }
                }
                csoundSpinUnLock(&csound->alloc_spinlock);
                if (instr2Ready) {
                    break;
                }
                csoundSleep(1);
            }
            ASSERT_TRUE(instr2Ready);
            EXPECT_EQ(1, getSnapshotAllocFailState().failCount.load(
                             std::memory_order_acquire));
            EXPECT_EQ(1, csound->dag_num_active);
            const DAG_ACTIVE_SNAPSHOT *snap = dag_load_active_snapshot(csound);
            ASSERT_NE(nullptr, snap);
            EXPECT_EQ(2, snap->count);

            cs_float i1Before = csoundGetControlChannel(csound, "i1", &err);
            ASSERT_EQ(FL(0.0), csoundGetControlChannel(csound, "i2", &err));
            {
                SpinLockGuardThread holder(&csound->alloc_spinlock);
                for (int k = 0; k < 5; k++) {
                    ASSERT_EQ(0, csoundPerformKsmps(csound));
                }
                holder.unlockAndJoin();
            }
            EXPECT_EQ(i1Before + FL(5.0), csoundGetControlChannel(csound, "i1", &err));
            EXPECT_EQ(FL(5.0), csoundGetControlChannel(csound, "i2", &err));
        }

        csoundDestroy(csound);
    }

    // Subcase B: persistent dag_alloc_snapshot(2) failure rejects note 2
    // instead of publishing init_done = 1 while leaving it out of the
    // fallback snapshot.
    {
        CSOUND *csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, csound);
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-d"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-m0"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "--realtime"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-j2"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orc));
        csoundReadScore(csound, "i 1 0 10\ne 11\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        ASSERT_TRUE(csound->realtime_locks_initialized);

        bool instr1Ready = false;
        for (int step = 0; step < 2000; step++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            if (csound->dag_num_active == 1 &&
                parcsAtomicLoadInt32(&csound->dag_changed) == 0 &&
                csound->dag_task_map != nullptr &&
                csound->dag_task_map[0]->insno == 1 &&
                parcsAtomicLoadInt32(&csound->dag_task_map[0]->init_done) == 1) {
                instr1Ready = true;
                break;
            }
            csoundSleep(1);
        }
        ASSERT_TRUE(instr1Ready);

        int32_t err = 0;
        {
            SnapshotAllocHookGuard guard(twoItemSnapBytes, 0, true);
            csoundReadScore(csound, "i 2 0 10\n");
            ASSERT_EQ(0, csoundPerformKsmps(csound));

            bool sawPersistentFail = false;
            for (int step = 0; step < 2000; step++) {
                if (getSnapshotAllocFailState().failCount.load(
                        std::memory_order_acquire) >= 2) {
                    sawPersistentFail = true;
                    break;
                }
                csoundSleep(1);
            }
            ASSERT_TRUE(sawPersistentFail);

            // Synchronize on alloc_spinlock so insert_new() has returned and
            // confirm no instr 2 node was marked ready outside the snapshot.
            csoundSpinLock(&csound->alloc_spinlock);
            for (INSDS *ip = csound->actanchor.nxtact; ip != nullptr;
                 ip = ip->nxtact) {
                if (ip->insno == 2) {
                    EXPECT_EQ(0, parcsAtomicLoadInt32(&ip->init_done));
                }
            }
            csoundSpinUnLock(&csound->alloc_spinlock);

            cs_float i1Before = csoundGetControlChannel(csound, "i1", &err);
            {
                SpinLockGuardThread holder(&csound->alloc_spinlock);
                for (int k = 0; k < 5; k++) {
                    ASSERT_EQ(0, csoundPerformKsmps(csound));
                }
                holder.unlockAndJoin();
            }
            EXPECT_EQ(i1Before + FL(5.0), csoundGetControlChannel(csound, "i1", &err));
            EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "i2", &err));
        }

        // Disarmed: drain turnoff and verify a subsequent instr 2 starts and runs.
        for (int k = 0; k < 4; k++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
        }
        csoundReadScore(csound, "i 2 0 10\n");
        bool recovered = false;
        for (int step = 0; step < 2000; step++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
            if (csoundGetControlChannel(csound, "i2", &err) >= FL(5.0)) {
                recovered = true;
                break;
            }
            csoundSleep(1);
        }
        EXPECT_TRUE(recovered);
        csoundDestroy(csound);
    }
#endif
}

#if !defined(_WIN32)
TEST_F(OrcCompileTests, LineventPipeDoesNotBlockWhileProducerIsOpen)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-L\"/dev/null\""));
    const char *orchestra = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  chnset 1, "pipeEventSeen"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));

    int fds[2] = {-1, -1};
    ASSERT_EQ(0, pipe(fds));
    const char msg[] = "i 1 0 0\n";
    ASSERT_EQ((ssize_t)sizeof(msg) - 1, write(fds[1], msg, sizeof(msg) - 1));
    int32_t oldFd = csound->Linefd;
    csound->Linefd = fds[0];

    auto start = std::chrono::steady_clock::now();
    int32_t seen = 0;
    for (int i = 0; i < 10 && !seen; i++) {
        ASSERT_EQ(0, csoundPerformKsmps(csound));
        int32_t err = 0;
        seen = (int32_t)csoundGetControlChannel(csound, "pipeEventSeen", &err);
    }
    auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();

    csound->Linefd = oldFd;
    close(fds[0]);
    close(fds[1]);
    EXPECT_EQ(1, seen);
    EXPECT_LT(elapsedMs, 250);
}
#endif

TEST_F(OrcCompileTests, LineventDiscardsEntireOversizedLineThroughNewline)
{
    std::string tmpPath = ::testing::TempDir() + "/csound-linevent-oversize.sco";
    FILE *fp = std::fopen(tmpPath.c_str(), "wb");
    ASSERT_NE(nullptr, fp);
    std::string hugePrefix(1048576, ';');
    std::fwrite(hugePrefix.data(), 1, hugePrefix.size(), fp);
    const char *tail = "i 1 0 0\ni 2 0 0\n";
    std::fwrite(tail, 1, std::strlen(tail), fp);
    std::fclose(fp);

    std::string opt = std::string("-L\"") + tmpPath + "\"";
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, opt.c_str()));
    const char *orchestra = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  chnset 1, "oversizedSuffixRan"
endin

instr 2
  chnset 1, "followingLineRan"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    for (int i = 0; i < 64; i++) {
        ASSERT_EQ(0, csoundPerformKsmps(csound));
    }
    int32_t err = 0;
    EXPECT_EQ(FL(0.0),
              csoundGetControlChannel(csound, "oversizedSuffixRan", &err));
    EXPECT_EQ(FL(1.0),
              csoundGetControlChannel(csound, "followingLineRan", &err));
    csoundReset(csound);
    std::remove(tmpPath.c_str());
}

#if !defined(_WIN32)
TEST_F(OrcCompileTests, LineventKeepsWhatFollowsDiscardedLineWhenBufferIsFull)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-L\"/dev/null\""));
    const char *orchestra = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  chnset 1, "afterDiscardedLineRan"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));

    int fds[2] = {-1, -1};
    ASSERT_EQ(0, pipe(fds));
    ASSERT_EQ(0, fcntl(fds[1], F_SETFL, O_NONBLOCK));
    int32_t oldFd = csound->Linefd;
    csound->Linefd = fds[0];

    // A line past what the line buffer grows to, 1 MB, without its newline.
    // It goes in pieces, a k-cycle draining each, so that no write blocks.
    const std::string piece(4096, ';');
    const size_t oversized = (size_t)1048576 + 4 * piece.size();
    size_t sent = 0;
    int cycles = 0;
    while (sent < oversized) {
        ASSERT_LT(++cycles, 4096);
        ASSERT_EQ(0, csoundPerformKsmps(csound));
        ssize_t written = write(fds[1], piece.data(),
                                std::min(piece.size(), oversized - sent));
        if (written < 0) {
            ASSERT_EQ(EAGAIN, errno);
            continue;
        }
        sent += (size_t) written;
    }
    // The line is dropped, and what was still to come of it discarded: the
    // discard now waits for the line's end, with the buffer emptied.
    for (int i = 0; i < 8; i++) {
        ASSERT_EQ(0, csoundPerformKsmps(csound));
    }
    ASSERT_EQ(1, csound->lineventDiscardLine);
    ASSERT_EQ(csound->lineventStatics.Linebuf,
              csound->lineventStatics.Linep);

    // Host lines queue behind it until almost no room is left.
    const char blanks[] = "           \n";
    for (int i = 0; i < 90000; i++) {
        csound->InputMessage(csound, blanks);
    }
    ASSERT_GT(40, csound->lineventStatics.Linebufend -
                      csound->lineventStatics.Linep);

    // The end of the discarded line, and the next line read with it: that
    // one is kept, room or no room.
    const char tail[] = "\ni 1 0 0.01 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n";
    ASSERT_EQ((ssize_t)(sizeof(tail) - 1), write(fds[1], tail, sizeof(tail) - 1));
    for (int i = 0; i < 64; i++) {
        ASSERT_EQ(0, csoundPerformKsmps(csound));
    }
    csound->Linefd = oldFd;
    close(fds[0]);
    close(fds[1]);
    int32_t err = 0;
    EXPECT_EQ(FL(1.0),
              csoundGetControlChannel(csound, "afterDiscardedLineRan", &err));
    EXPECT_EQ(0, err);
}
#endif

TEST_F(OrcCompileTests, ScannerSkipsDefineMacroBodyInCsdAndLiveInput)
{
    // CSD <CsInstruments> with unused macro whose body opens R{ / {{ / /*
    {
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, cs);
        csoundSetOption(cs, "-n -d -m0");
        const char *csd = R"(
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
#define RAW_OPEN #R{#
#define WITH_ARGS(A#B) #$A + $B R{ /* {{ \# #
instr 1
  chnset 42, "csdMacroOk"
endin
</CsInstruments>
<CsScore>
i 1 0 0.01
e
</CsScore>
</CsoundSynthesizer>
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileCSD(cs, csd, 1, 0));
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(cs));
        while (csoundPerformKsmps(cs) == 0) {
        }
        int32_t err = 0;
        EXPECT_EQ(FL(42.0), csoundGetControlChannel(cs, "csdMacroOk", &err));
        EXPECT_EQ(0, err);
        csoundDestroy(cs);
    }

    // Live orchestra block with unused macro containing R{ must still close on }
    {
        csoundSetOption(csound, "-n -d -m0");
        const char *baseOrc = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
)";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, baseOrc));
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        csound->InputMessage(csound,
            "{\n"
            "#define RAW_OPEN #R{#\n"
            "instr 1\n"
            "  chnset 77, \"liveMacroOk\"\n"
            "endin\n"
            "}\n"
            "i 1 0 0\n");
        for (int i = 0; i < 16; i++) {
            ASSERT_EQ(0, csoundPerformKsmps(csound));
        }
        int32_t err = 0;
        EXPECT_EQ(FL(77.0), csoundGetControlChannel(csound, "liveMacroOk", &err));
        EXPECT_EQ(0, err);
    }
}

TEST_F(OrcCompileTests, ScannerFollowsThePreprocessorsDirectives)
{
    const char *instrument =
        "instr 1\n"
        "  chnset 42, \"directiveOk\"\n"
        "endin\n";
    // What a CSD comes to when its orchestra is this: CSOUND_ERROR if the
    // end tag was not found, else what instrument 1 wrote.
    cs_float written = FL(-1.0);
    auto csdResult = [&](const std::string &orchestra) {
        std::string csd =
            "<CsoundSynthesizer>\n<CsOptions>\n-n -d -m0\n</CsOptions>\n"
            "<CsInstruments>\n" + orchestra +
            "</CsInstruments>\n<CsScore>\ni 1 0 0.01\ne\n</CsScore>\n"
            "</CsoundSynthesizer>\n";
        CSOUND *cs = csoundCreate(nullptr, nullptr);
        csoundSetOption(cs, "-n -d -m0");
        int32_t result = csoundCompileCSD(cs, csd.c_str(), 1, 0);
        if (result == CSOUND_SUCCESS) {
            EXPECT_EQ(CSOUND_SUCCESS, csoundStart(cs));
            while (csoundPerformKsmps(cs) == 0) {
            }
            int32_t err = 0;
            written = csoundGetControlChannel(cs, "directiveOk", &err);
        }
        csoundDestroy(cs);
        return result;
    };

    // The lexer's #define needs no blank after its keyword.
    ASSERT_EQ(CSOUND_SUCCESS,
              csdResult("#defineRAW_OPEN #R{#\n" + std::string(instrument)));
    EXPECT_EQ(FL(42.0), written);

    // A conditional's skipped branch is plain lines to the preprocessor, so
    // what looks left open there hides nothing that follows it.
    ASSERT_EQ(CSOUND_SUCCESS, csdResult(
        "#ifdef NEVER_DEFINED\n"
        "Sunused = R{\n"
        "#endif\n" + std::string(instrument)));
    EXPECT_EQ(FL(42.0), written);

    ASSERT_EQ(CSOUND_SUCCESS, csdResult(
        "#ifndef NEVER_DEFINED\n"
        "#else\n"
        "Sunused = R{\n"
        "#endif\n" + std::string(instrument)));
    EXPECT_EQ(FL(42.0), written);

    ASSERT_EQ(CSOUND_SUCCESS, csdResult(
        "#ifdef NEVER_DEFINED\n"
        "Sunused = R{\n"
        "#ifdef ALSO_NEVER_DEFINED\n"
        "Sunused2 = {{\n"
        "#endif\n"
        "#endif\n" + std::string(instrument)));
    EXPECT_EQ(FL(42.0), written);

    ASSERT_EQ(CSOUND_SUCCESS, csdResult(
        "#ifdef NEVER_DEFINED\n"
        "/* never closed\n"
        "#endif\n" + std::string(instrument)));
    EXPECT_EQ(FL(42.0), written);

    // A string that is compiled keeps what it holds: its own #endif line
    // and an end tag are text, and the orchestra ends at the real one.
    ASSERT_EQ(CSOUND_SUCCESS, csdResult(
        "#define TAKEN #1#\n"
        "#ifdef TAKEN\n"
        "Sdoc = R{\n"
        "#endif is quoted here, and so is\n"
        "</CsInstruments>\n"
        "}R\n"
        "#endif\n" + std::string(instrument)));
    EXPECT_EQ(FL(42.0), written);

    // The same, in live orchestra blocks.
    csoundSetOption(csound, "-n -d -m0");
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound,
        "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    csound->InputMessage(csound,
        "{\n"
        "#defineRAW_OPEN #R{#\n"
        "instr 1\n"
        "  chnset 77, \"liveNoBlankDefine\"\n"
        "endin\n"
        "}\n"
        "i 1 0 0\n"
        "{\n"
        "#ifdef NEVER_DEFINED\n"
        "Sunused = R{\n"
        "#endif\n"
        "instr 2\n"
        "  chnset 88, \"liveSkippedBranch\"\n"
        "endin\n"
        "}\n"
        "i 2 0 0\n"
        "{\n"
        "#ifdef NEVER_DEFINED\n"
        "}\n"
        "#endif\n"
        "instr 3\n"
        "  chnset 41, \"seen\"\n"
        "endin\n"
        "}\n"
        "i 3 0 0\n"
        "{\n"
        "#ifndef NEVER_DEFINED\n"
        "#else\n"
        "  #ifdef ALSO_NEVER_DEFINED\n"
        "  }\n"
        "  #endif\n"
        "}\n"
        "#endif\n"
        "instr 4\n"
        "  chnset 99, \"nestedConditionalBrace\"\n"
        "endin\n"
        "}\n"
        "i 4 0 0\n");
    for (int i = 0; i < 16; i++) {
        ASSERT_EQ(0, csoundPerformKsmps(csound));
    }
    int32_t err = 0;
    EXPECT_EQ(FL(77.0),
              csoundGetControlChannel(csound, "liveNoBlankDefine", &err));
    EXPECT_EQ(0, err);
    EXPECT_EQ(FL(88.0),
              csoundGetControlChannel(csound, "liveSkippedBranch", &err));
    EXPECT_EQ(0, err);
    EXPECT_EQ(FL(41.0), csoundGetControlChannel(csound, "seen", &err));
    EXPECT_EQ(0, err);
    EXPECT_EQ(FL(99.0),
              csoundGetControlChannel(csound, "nestedConditionalBrace", &err));
    EXPECT_EQ(0, err);
    EXPECT_EQ(0, csoundErrCnt(csound));
}

namespace {
void *freedValue = nullptr;
void freeProbeValue(void *, void *value) { freedValue = value; }
CS_VARIABLE *createProbeVariable(void *cs, const CS_TYPE *, const void *, INSDS *)
{
    CS_VARIABLE *var = (CS_VARIABLE *)((CSOUND *)cs)->Calloc(
        (CSOUND *)cs, sizeof(CS_VARIABLE));
    var->memBlockSize = sizeof(cs_float);
    return var;
}
char probeTypeName[] = "Probe";
const CS_TYPE probeType = {
    probeTypeName, probeTypeName, CS_ARG_TYPE_BOTH, createProbeVariable,
    nullptr, freeProbeValue, nullptr, 0
};
}

TEST_F(OrcCompileTests, DeleteVarPoolMemoryFreesTheValueAndEmptiesThePool)
{
    CS_VAR_POOL *pool = csoundCreateVarPool(csound);
    ASSERT_NE(nullptr, pool);
    CS_VARIABLE *var =
        csoundCreateVariableForType(csound, &probeType, nullptr, nullptr);
    ASSERT_NE(nullptr, var);
    var->varName = csoundStrdup(csound, "probe");
    var->memBlock = (CS_VAR_MEM *)csound->Calloc(
        csound, CS_VAR_TYPE_OFFSET + var->memBlockSize);
    var->memBlock->varType = &probeType;
    void *value = &var->memBlock->value;
    ASSERT_EQ(0, csoundAddVariable(csound, pool, var));
    ASSERT_EQ(var, csoundFindVariableWithName(csound, pool, "probe"));

    freedValue = nullptr;
    csoundDeleteVarPoolMemory(csound, pool);

    // The callback was given the value, not the header in front of it.
    EXPECT_EQ(value, freedValue);
    // The pool no longer stands for what was freed, so freeing it frees
    // each variable once.
    EXPECT_EQ(nullptr, pool->head);
    EXPECT_EQ(nullptr, csoundFindVariableWithName(csound, pool, "probe"));
    csoundFreeVarPool(csound, pool);
}

TEST_F(OrcCompileTests, GlobalAnnotatedVariableAcceptedInArgCheck)
{
    csoundSetOption(csound, "-n -d -m0");
    const char *orchestra = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

iCount@global:i init 5

instr 1
  if iCount@global == 5 then
    chnset iCount@global + 1, "globalAnnotated"
  endif
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "i 1 0 0.01\ne 0.02\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    int perfStatus = 0;
    while ((perfStatus = csoundPerformKsmps(csound)) == 0) {
    }
    EXPECT_GT(perfStatus, 0);
    int32_t err = 0;
    EXPECT_EQ(FL(6.0), csoundGetControlChannel(csound, "globalAnnotated", &err));
    EXPECT_EQ(0, err);
}

TEST_F(OrcCompileTests, MultiDimensionalArrayRankPreservedInExpressionTemporaries)
{
    csoundSetOption(csound, "-n -d -m0");
    const char *orchestra = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

struct Cell value:i
struct Holder grid:i[][]

opcode MakeI2D, i[][], 0
  iOut[][] init 2, 2
  iOut[0][0] = 1
  iOut[0][1] = 2
  iOut[1][0] = 3
  iOut[1][1] = 4
  xout iOut
endop

opcode SumI2D(iArr[][]):i
  xout iArr[0][0] + iArr[0][1] + iArr[1][0] + iArr[1][1]
endop

opcode ScaleK2D(kArr[][], kScale:k):k[][]
  kOut[][] init 2, 2
  kOut = kArr * kScale
  xout kOut
endop

opcode SumK2D(kArr[][]):k
  xout kArr[0][0] + kArr[0][1] + kArr[1][0] + kArr[1][1]
endop

opcode MakeCellGrid():Cell[][]
  grid:Cell[][] init 2, 2
  cell:Cell init 19
  grid[1][1] = cell
  xout grid
endop

opcode ReadCell11(grid:Cell[][]):i
  out:Cell = grid[1][1]
  val:i init out.value
  xout val
endop

instr 1
  iSumExpr = SumI2D(MakeI2D())
  iCellExpr = ReadCell11(MakeCellGrid())

  iGrid[][] init 2, 2
  iGrid[0][0] = 5
  iGrid[0][1] = 6
  iGrid[1][0] = 7
  iGrid[1][1] = 8
  holder:Holder init iGrid
  iMemberSumExpr = SumI2D(holder.grid)

  kA[][] init 2, 2
  kA = 2
  kScaledSum = SumK2D(ScaleK2D(kA, 3))

  chnset iSumExpr, "iSumExpr"
  chnset iCellExpr, "iCellExpr"
  chnset iMemberSumExpr, "iMemberSumExpr"
  chnset kScaledSum, "kScaledSum"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra));
    csoundReadScore(csound, "i 1 0 0.01\ne 0.02\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    int perfStatus = 0;
    while ((perfStatus = csoundPerformKsmps(csound)) == 0) {
    }
    EXPECT_GT(perfStatus, 0);
    int32_t err = 0;
    EXPECT_EQ(FL(10.0), csoundGetControlChannel(csound, "iSumExpr", &err));
    EXPECT_EQ(0, err);
    EXPECT_EQ(FL(19.0), csoundGetControlChannel(csound, "iCellExpr", &err));
    EXPECT_EQ(0, err);
    EXPECT_EQ(FL(26.0), csoundGetControlChannel(csound, "iMemberSumExpr", &err));
    EXPECT_EQ(0, err);
    EXPECT_EQ(FL(24.0), csoundGetControlChannel(csound, "kScaledSum", &err));
    EXPECT_EQ(0, err);
}

TEST_F(OrcCompileTests, VerifyTreeFailureCleansOriginalAstAndPriorInstrPools)
{
    csoundSetOption(csound, "-n -d -m0");
    const char *badWithUdoAndInstr = R"(
opcode GoodHelper(iIn:i):i
  iLocal = iIn * 2
  xout iLocal + 1
endop

instr 1
  iRes = GoodHelper(3)
  chnset iRes, "priorInstrOk"
endin

instr 2
  iBad nonexistentOpcodeForVerifyCleanup 1
endin
)";
    const char *badWithInstr0ExprFirst = R"(
giFirstExpr = 1 + 2

instr 1
  iX init giFirstExpr + 4
endin

instr 2
  iBad nonexistentOpcodeForVerifyCleanup 2
endin
)";

    for (int i = 0; i < 5; i++) {
        EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, badWithUdoAndInstr));
        EXPECT_NE(CSOUND_SUCCESS,
                  csoundCompileOrc(csound, badWithInstr0ExprFirst));
    }

    const char *validAfterFailures = R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  chnset 42, "afterVerifyFailure"
endin
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, validAfterFailures));
    csoundReadScore(csound, "i 1 0 0.01\ne 0.02\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    int perfStatus = 0;
    while ((perfStatus = csoundPerformKsmps(csound)) == 0) {
    }
    EXPECT_GT(perfStatus, 0);
    int32_t err = 0;
    EXPECT_EQ(FL(42.0), csoundGetControlChannel(csound, "afterVerifyFailure", &err));
    EXPECT_EQ(0, err);
}

#if !defined(_WIN32)
TEST_F(OrcCompileTests, ExternalScoreRemovesTempDirectoriesImmediately)
{
    csoundSetOption(csound, "-n -d -m0");
    const char *csd = R"(
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  chnset 7, "exScoreRan"
endin
</CsInstruments>
<CsScore bin="/bin/cp">
i 1 0 0.01
e 0.02
</CsScore>
</CsoundSynthesizer>
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileCSD(csound, csd, 1, 0));
    EXPECT_EQ(nullptr, csound->onefileStatics.toremove);
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    int perfStatus = 0;
    while ((perfStatus = csoundPerformKsmps(csound)) == 0) {
    }
    EXPECT_GT(perfStatus, 0);
    int32_t err = 0;
    EXPECT_EQ(FL(7.0), csoundGetControlChannel(csound, "exScoreRan", &err));
    EXPECT_EQ(0, err);
}
#endif

TEST_F(OrcCompileTests, RejectedCommaInstrumentAliasDoesNotLeakIntoVarPool)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  kDummy = 0
endin
)"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(0, csoundPerformKsmps(csound));

    // A rejected comma-separated instrument header must not leave its alias in
    // engineState.varPool as an InstrDef.
    EXPECT_NE(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
instr 2, gkExtra
  no_such_opcode 1
endin
)"));
    EXPECT_EQ(nullptr, csoundFindVariableWithName(
        csound, csound->engineState.varPool, "gkExtra"));

    // Deleting an uncompiled parsed tree must not leak its staged alias either.
    TREE *parsedOnly = csoundParseOrc(csound, R"(
instr 3, gkParsedOnly
  kOk = 1
endin
)");
    ASSERT_NE(nullptr, parsedOnly);
    csoundDeleteTree(csound, parsedOnly);
    EXPECT_EQ(nullptr, csoundFindVariableWithName(
        csound, csound->engineState.varPool, "gkParsedOnly"));

    // Subsequent valid global definitions using those names must succeed.
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
gkExtra = 7
gkParsedOnly = 9
)"));

    // Valid live comma-named instruments still bind :InstrDef cleanly.
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
instr 4, LiveNamed
  gkExtra = 7
  gkParsedOnly = 9
  chnset gkExtra, "extraVal"
  chnset gkParsedOnly, "parsedVal"
  chnset 11, "liveNamedRan"
endin
schedule LiveNamed, 0, 0.05
)"));

    for (int i = 0; i < 8; i++) {
        ASSERT_EQ(0, csoundPerformKsmps(csound));
    }
    int32_t err = 0;
    EXPECT_EQ(FL(7.0), csoundGetControlChannel(csound, "extraVal", &err));
    EXPECT_EQ(0, err);
    EXPECT_EQ(FL(9.0), csoundGetControlChannel(csound, "parsedVal", &err));
    EXPECT_EQ(0, err);
    EXPECT_EQ(FL(11.0), csoundGetControlChannel(csound, "liveNamedRan", &err));
    EXPECT_EQ(0, err);
}

TEST_F(OrcCompileTests, FailedStructDeclareParseAllowsLaterValidUdoDefinition)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));

    // Parse struct + UDO declaration alongside an invalid instrument: parsing
    // fails and rolls back the provisional struct, leaving an UNDEFINED
    // opcodeInfo declaration whose argument pool was pruned.
    TREE *failedTree = csoundParseOrc(csound, R"(
struct Box x:i
declare PassBox(first:i, item:Box):i

instr 1
  no_such_opcode 1
endin
)");
    EXPECT_EQ(nullptr, failedTree);

    // Defining the struct and UDO afterwards must rebuild the UNDEFINED UDO's
    // argument pool and run cleanly without failing note init.
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

struct Box x:i

opcode PassBox(first:i, item:Box):i
  xout first + item.x
endop

instr 1
  b:Box init 30
  iRes = PassBox(12, b)
  chnset iRes, "passBoxOut"
endin
)"));
    csoundReadScore(csound, "i 1 0 0.05\ne 0.1\n");
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    int perfStatus = 0;
    while ((perfStatus = csoundPerformKsmps(csound)) == 0) {
    }
    EXPECT_GT(perfStatus, 0);
    int32_t err = 0;
    EXPECT_EQ(FL(42.0), csoundGetControlChannel(csound, "passBoxOut", &err));
    EXPECT_EQ(0, err);
}

TEST_F(OrcCompileTests, RepeatedVarPoolCleanupAndStructRollbackDoNotLeakKeys)
{
    for (int iter = 0; iter < 50; iter++) {
        CS_VAR_POOL *pool = csoundCreateVarPool(csound);
        ASSERT_NE(nullptr, pool);
        for (int v = 0; v < 4; v++) {
            char name[32];
            snprintf(name, sizeof(name), "iv_%d_%d", iter, v);
            CS_VARIABLE *var = csoundCreateVariable(
                csound, csound->typePool, &CS_VAR_TYPE_I, name, nullptr);
            ASSERT_NE(nullptr, var);
            ASSERT_EQ(0, csoundAddVariable(csound, pool, var));
        }
        ASSERT_EQ(4, pool->table->count);
        csoundDeleteVarPoolMemory(csound, pool);
        EXPECT_EQ(nullptr, pool->head);
        EXPECT_EQ(nullptr, pool->tail);
        EXPECT_EQ(0, pool->varCount);
        EXPECT_EQ(0, pool->table->count);
        csoundFreeVarPool(csound, pool);
    }

    CS_HASH_TABLE *table = cs_hash_table_create(csound);
    ASSERT_NE(nullptr, table);
    for (int iter = 0; iter < 50; iter++) {
        cs_hash_table_put(csound, table, const_cast<char *>("init"),
                          reinterpret_cast<void *>(static_cast<uintptr_t>(iter + 1)));
    }
    EXPECT_EQ(1, table->count);
    cs_hash_table_free(csound, table);

    for (int iter = 0; iter < 50; iter++) {
        TREE *failed = csoundParseOrc(csound, R"(
struct RollTmp x:i
gkTmp:RollTmp init 1
instr 1
  no_such_opcode 1
endin
)");
        EXPECT_EQ(nullptr, failed);
        EXPECT_EQ(nullptr,
                  csoundGetTypeWithVarTypeName(csound->typePool, ":RollTmp;"));
        EXPECT_EQ(nullptr,
                  csoundFindVariableWithName(csound, csound->engineState.varPool,
                                             "gkTmp"));
    }
}

TEST_F(OrcCompileTests, ParseAheadNamedInstrumentVisibleAcrossTreesAndRolledBackOnDelete)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));

    // 1. Two-tree parse-ahead: parse Named first, parse a caller referencing Named
    // before compiling either, then compile and run both.
    {
        TREE *treeA = csoundParseOrc(csound, R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr Named
  chnset 7, "named"
endin
)");
        ASSERT_NE(nullptr, treeA);

        TREE *treeB = csoundParseOrc(csound, R"(
instr 10
  schedule Named, 0, 0.01
endin
)");
        ASSERT_NE(nullptr, treeB);

        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileTree(csound, treeA, 0));
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileTree(csound, treeB, 0));
        csoundDeleteTree(csound, treeA);
        csoundDeleteTree(csound, treeB);
        EXPECT_EQ(nullptr, csound->provisionalInstrs);

        csoundReadScore(csound, "i 10 0 0.02\ne 0.05\n");
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        int perfStatus = 0;
        while ((perfStatus = csoundPerformKsmps(csound)) == 0) {
        }
        EXPECT_GT(perfStatus, 0);
        int32_t err = 0;
        EXPECT_EQ(FL(7.0), csoundGetControlChannel(csound, "named", &err));
        EXPECT_EQ(0, err);
    }

    // 2. Delete rollback: deleting uncompiled parsed trees rolls back provisional
    // instrument visibility and does not pollute engineState.varPool.
    csoundReset(csound);
    ASSERT_EQ(CSOUND_SUCCESS, csoundSetOption(csound, "-n -d -m0"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, R"(
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  kDummy = 0
endin
)"));
    {
        TREE *treeA = csoundParseOrc(csound, R"(
instr 3, gkParsedOnly
  kOk = 1
endin
)");
        ASSERT_NE(nullptr, treeA);

        TREE *treeB = csoundParseOrc(csound, R"(
instr 11
  schedule gkParsedOnly, 0, 0.01
endin
)");
        ASSERT_NE(nullptr, treeB);

        csoundDeleteTree(csound, treeA);
        csoundDeleteTree(csound, treeB);

        EXPECT_EQ(nullptr, csoundFindVariableWithName(
            csound, csound->engineState.varPool, "gkParsedOnly"));
        EXPECT_EQ(nullptr, csound->provisionalInstrs);

        EXPECT_EQ(nullptr, csoundParseOrc(csound, R"(
instr 12
  schedule gkParsedOnly, 0, 0.01
endin
)"));
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, "gkParsedOnly = 9\n"));
    }

    // 3. Overlapping definitions stay visible while at least one tree retains them.
    {
        TREE *tree1 = csoundParseOrc(csound, R"(
instr SharedParsed
  kA = 1
endin
)");
        ASSERT_NE(nullptr, tree1);

        TREE *tree2 = csoundParseOrc(csound, R"(
instr SharedParsed
  kA = 2
endin
)");
        ASSERT_NE(nullptr, tree2);

        csoundDeleteTree(csound, tree1);
        TREE *treeRef = csoundParseOrc(csound, R"(
instr 13
  schedule SharedParsed, 0, 0.01
endin
)");
        ASSERT_NE(nullptr, treeRef);

        csoundDeleteTree(csound, treeRef);
        csoundDeleteTree(csound, tree2);
        EXPECT_EQ(nullptr, csound->provisionalInstrs);
        EXPECT_EQ(nullptr, csoundParseOrc(csound, R"(
instr 14
  schedule SharedParsed, 0, 0.01
endin
)"));
    }
}

TEST_F(OrcCompileTests, InstrumentWithNoOpcodesPlays)
{
    const char *orc = R"(
opcode Nothing,0,0
endop
instr 1
endin
instr 2
lonely:
endin
instr 3
  Nothing
endin
)";
    csoundSetOption(csound, "-n");
    ASSERT_EQ(0, csoundCompileOrc(csound, orc));
    ASSERT_EQ(0, csoundStart(csound));
    /* twice: the second notes reuse the instances of the first */
    for (int32_t round = 0; round < 2; round++) {
        csoundEventString(csound, "i1 0 .001\ni2 0 .001\ni3 0 .001\n", 0);
        for (int32_t block = 0; block < 100; block++)
            ASSERT_EQ(0, csoundPerformKsmps(csound));
        for (int32_t instr = 1; instr <= 3; instr++)
            EXPECT_EQ(0, csound->engineState.instrtxtp[instr]->active);
    }
}
