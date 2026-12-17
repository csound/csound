#define __BUILDING_LIBCSOUND
#include "csoundCore.h"
#include "csound_module.h"
#include "gtest/gtest.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include "fixtures/module_abi_layout.h"

extern "C" size_t csound_tracked_block_count(CSOUND *);

static_assert(sizeof(TYPE_POOL) == sizeof(LEGACY_TYPE_POOL));
static_assert(sizeof(CS_VAR_POOL) == sizeof(LEGACY_CS_VAR_POOL));
static_assert(sizeof(INSTRTXT) == sizeof(LEGACY_INSTRTXT));
#define POOL_OFFSET(field) static_assert(offsetof(CS_VAR_POOL, field) == \
                                        offsetof(LEGACY_CS_VAR_POOL, field))
POOL_OFFSET(table); POOL_OFFSET(head); POOL_OFFSET(tail); POOL_OFFSET(poolSize);
POOL_OFFSET(parent); POOL_OFFSET(varCount); POOL_OFFSET(synthArgCount);
#undef POOL_OFFSET
static_assert(alignof(TYPE_POOL) == alignof(LEGACY_TYPE_POOL));
static_assert(alignof(CS_VAR_POOL) == alignof(LEGACY_CS_VAR_POOL));
static_assert(alignof(INSTRTXT) == alignof(LEGACY_INSTRTXT));
#define INSTR_OFFSET(field) static_assert(offsetof(INSTRTXT, field) == \
                                         offsetof(LEGACY_INSTRTXT, field))
INSTR_OFFSET(nxtop); INSTR_OFFSET(t); INSTR_OFFSET(pmax); INSTR_OFFSET(vmax);
INSTR_OFFSET(pextrab); INSTR_OFFSET(varPool); INSTR_OFFSET(muted);
INSTR_OFFSET(opdstot); INSTR_OFFSET(psetdata); INSTR_OFFSET(instance);
INSTR_OFFSET(lst_instance); INSTR_OFFSET(act_instance); INSTR_OFFSET(nxtinstxt);
INSTR_OFFSET(active); INSTR_OFFSET(pending_release); INSTR_OFFSET(maxalloc);
INSTR_OFFSET(turnoff_mode); INSTR_OFFSET(cpuload); INSTR_OFFSET(opcode_info);
INSTR_OFFSET(insname); INSTR_OFFSET(instcnt); INSTR_OFFSET(isNew);
INSTR_OFFSET(nocheckpcnt); INSTR_OFFSET(glbvarcnt);
#undef INSTR_OFFSET


namespace {
struct PublicPointOpcode {
    OPDS h;
    cs_float *result;
    void *point;
};
static int32_t publicPointOpcode(CSOUND *csound, PublicPointOpcode *opcode)
{
    const CS_TYPE *type = csoundGetTypeForArg(opcode->point);
    *opcode->result = strcmp(type->varTypeName, ":Point;") == 0 ? 1 : 0;
    return 0;
}

static CS_VARIABLE *createRegistrationProbe(void *engine, const CS_TYPE *,
                                             const void *, INSDS *)
{
    CSOUND *csound = static_cast<CSOUND *>(engine);
    if (csoundGetTypeWithVarTypeName(csoundGetTypePool(csound), "RegisteredFromConstructor") == nullptr) {
        CSOUND_STRUCT_MEMBER member = {"value", "i"};
        if (csoundRegisterStruct(csound, "RegisteredFromConstructor", &member, 1) == nullptr)
            return nullptr;
    }
    CS_VARIABLE *var = static_cast<CS_VARIABLE *>(csound->Calloc(csound, sizeof(CS_VARIABLE)));
    var->memBlockSize = sizeof(cs_float);
    return var;
}
static const CS_TYPE registrationProbe = {
    const_cast<char *>("RegistrationProbe"), const_cast<char *>("registration test"),
    CS_ARG_TYPE_BOTH, createRegistrationProbe, nullptr, nullptr, nullptr, 0
};

class ModuleSystemTests : public ::testing::Test {
protected:
    CSOUND *csound = nullptr;
    std::filesystem::path directory;
    std::optional<std::string> previousRc;

    void SetUp() override
    {
        csoundInitialize(CSOUNDINIT_NO_SIGNAL_HANDLER | CSOUNDINIT_NO_ATEXIT);
        if (const char *value = csoundGetEnv(nullptr, "CSOUND7RC")) previousRc = value;
        ASSERT_EQ(csoundSetGlobalEnv("CSOUND7RC", ""), 0);
        directory = std::filesystem::temp_directory_path() /
            ("csound-modules-" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
        ASSERT_TRUE(std::filesystem::create_directory(directory));
        csound = csoundCreate(nullptr, directory.string().c_str());
        ASSERT_NE(csound, nullptr);
        csoundCreateMessageBuffer(csound, 0);
        ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), 0);
    }

    void TearDown() override
    {
        if (csound != nullptr) csoundDestroy(csound);
        csoundSetGlobalEnv("CSOUND7RC", previousRc ? previousRc->c_str() : nullptr);
        std::error_code error;
        std::filesystem::remove_all(directory, error);
    }

    void write(const char *name, const std::string &code)
    {
        std::ofstream(directory / name) << code;
    }

    std::string path(const char *name) const
    {
        return "\"" + (directory / name).generic_string() + "\"";
    }

    int compile(const std::string &code)
    {
        return csoundCompileOrc(csound, code.c_str(), 0);
    }

    void initial(const std::string &code = "")
    {
        ASSERT_EQ(compile("sr=44100\nksmps=32\nnchnls=2\n0dbfs=1\n" + code), 0);
    }

    double channel(const char *name)
    {
        int error = 0;
        double value = csoundGetControlChannel(csound, name, &error);
        EXPECT_EQ(error, 0);
        return value;
    }
};

TEST_F(ModuleSystemTests, LiveImportPreparesAndInitializesNewDefinitions)
{
    write("library.orc", "giValue=11\nopcode ReadValue,i,0\n xout giValue\nendop\n"
                         "instr Voice\n chnset giValue,\"voice\"\nendin\n");
    initial("giValue=99\n");
    ASSERT_EQ(csoundStart(csound), 0);
    ASSERT_EQ(compile("from " + path("library.orc") + " import ReadValue,Voice\n"
                      "iValue=ReadValue()\nchnset iValue,\"result\"\n"
                      "schedule Voice,0,.01\n"), 0);
    EXPECT_EQ(channel("result"), 11);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(channel("voice"), 11);
}

TEST_F(ModuleSystemTests, SearchPathsAndCanonicalPathsShareOneInstance)
{
    write("library.orc", "giValue=11\n");
    ASSERT_EQ(csoundSetOption(csound, ("--env:INCDIR=" + directory.string()).c_str()), 0);
    initial("import \"library.orc\" as first\nimport " + path("./library.orc") +
            " as second\nfirst.giValue=99\nchnset second.giValue,\"result\"\n");
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_EQ(channel("result"), 99);
}

TEST_F(ModuleSystemTests, ParseAndCompileTreeHaveTheSameModuleLifecycle)
{
    write("library.orc", "giValue=42\n");
    std::string code = "sr=44100\nksmps=32\nnchnls=2\nfrom " + path("library.orc") +
        " import giValue\nchnset giValue,\"result\"\n";
    TREE *tree = csoundParseOrc(csound, code.c_str());
    ASSERT_NE(tree, nullptr);
    ASSERT_EQ(csoundCompileTree(csound, tree, 0), 0);
    csoundDeleteTree(csound, tree);
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_EQ(channel("result"), 42);
}

TEST_F(ModuleSystemTests, SeveralCompilationsBeforeStartInitializeEachModuleOnce)
{
    write("library.orc", "iPrevious chnget \"count\"\nchnset iPrevious+1,\"count\"\ngiValue=42\n");
    initial("import " + path("library.orc") + " as first\n");
    ASSERT_EQ(compile("import " + path("./library.orc") +
                      " as second\nchnset second.giValue,\"result\"\n"), 0);
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_EQ(channel("count"), 1);
    EXPECT_EQ(channel("result"), 42);
}

TEST_F(ModuleSystemTests, StartupReportsMixedModuleAndRootInitializationErrors)
{
    write("bad.orc", "prealloc \"AbsentVoice\",1,1\n");
    initial("import " + path("bad.orc") + " as bad\n");
    ASSERT_EQ(compile("prealloc \"AnotherAbsentVoice\",1,1\n"), 0);
    ASSERT_EQ(compile("prealloc \"AnotherAbsentVoice\",1,1\n"), 0);
    EXPECT_NE(csoundStart(csound), 0);
}

TEST_F(ModuleSystemTests, RejectedModuleCompilationCanBeRetried)
{
    initial();
    ASSERT_EQ(csoundStart(csound), 0);
    write("library.orc", "giValue=12\ninstr 99\nendin\n");
    EXPECT_NE(compile("import " + path("library.orc") + "\n"), 0);
    write("library.orc", "giValue=42\n");
    ASSERT_EQ(compile("import " + path("library.orc") +
                      "\nchnset giValue,\"result\"\n"), 0);
    EXPECT_EQ(channel("result"), 42);
}

TEST_F(ModuleSystemTests, RejectedImportDoesNotReplaceExistingBindings)
{
    write("first.orc", "giValue=11\nopcode ReadValue,i,0\n xout giValue\nendop\n");
    write("second.orc", "giValue=22\nopcode ReadValue,i,0\n xout giValue\nendop\n");
    initial("import " + path("first.orc") + " as shared\n");
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_NE(compile("import " + path("second.orc") +
                     " as shared\nUndefinedOpcode\n"), 0);
    ASSERT_EQ(compile("iValue=ReadValue()\nchnset iValue,\"value\"\n"
                      "chnset shared.giValue,\"alias\"\n"), 0);
    EXPECT_EQ(channel("value"), 11);
    EXPECT_EQ(channel("alias"), 11);
}

TEST_F(ModuleSystemTests, LiveUdoRedefinitionStaysWithinItsDefiningModule)
{
    write("library.orc", "opcode ReadValue,i,0\n xout 11\nendop\n");
    initial("import " + path("library.orc") + " as library\n"
            "opcode ReadValue,i,0\n xout 22\nendop\n");
    ASSERT_EQ(csoundStart(csound), 0);
    ASSERT_EQ(compile("opcode ReadValue,i,0\n xout 33\nendop\n"
                      "iLocal=ReadValue()\niModule=library.ReadValue()\n"
                      "chnset iLocal,\"local\"\nchnset iModule,\"module\"\n"), 0);
    EXPECT_EQ(channel("local"), 33);
    EXPECT_EQ(channel("module"), 11);
}
TEST_F(ModuleSystemTests, ImportedInstrumentAliasesWorkWithStringScheduling)
{
    write("library.orc", "instr Voice\n iCount chnget \"voice_count\"\n"
                         " chnset iCount+1,\"voice_count\"\nendin\n");
    initial("from " + path("library.orc") + " import Voice as ImportedVoice\n"
            "schedule \"ImportedVoice\",0,.01\n");
    ASSERT_EQ(csoundStart(csound), 0);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(channel("voice_count"), 1);
}

TEST_F(ModuleSystemTests, RejectedUdoRedefinitionLeavesRunningDefinitionUsable)
{
    initial("opcode ReadValue,i,0\n xout 11\nendop\n");
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_NE(compile("opcode ReadValue,i,0\n xout 99\nendop\nUndefinedOpcode\n"), 0);
    ASSERT_EQ(compile("iValue=ReadValue()\nchnset iValue,\"result\"\n"), 0);
    EXPECT_EQ(channel("result"), 11);
}

TEST_F(ModuleSystemTests, RebindingAnImportedInstrumentDoesNotRetireItsSource)
{
    write("first.orc", "instr Voice\n chnset 11,\"first\"\nendin\n");
    write("second.orc", "instr Voice\n chnset 22,\"second\"\nendin\n");
    initial("import " + path("first.orc") + " as first\n");
    ASSERT_EQ(csoundStart(csound), 0);
    ASSERT_EQ(compile("import " + path("second.orc") +
                      " as second\nschedule \"Voice\",0,.01\n"
                      "schedule first.Voice,0,.01\n"), 0);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(channel("first"), 11);
    EXPECT_EQ(channel("second"), 22);
}

TEST_F(ModuleSystemTests, OrchestraFileImportsResolveFromTheirOwnDirectory)
{
    write("library.orc", "giValue=42\n");
    write("main.orc", "sr=44100\nksmps=32\nnchnls=2\n"
                      "from \"library.orc\" import giValue\n"
                      "chnset giValue,\"result\"\n");
    write("main.sco", "f0 .01\ne\n");
    const std::string orchestra = (directory / "main.orc").string();
    const std::string score = (directory / "main.sco").string();
    const char *arguments[] = {"csound", orchestra.c_str(), score.c_str()};
    ASSERT_EQ(csoundCompile(csound, 3, arguments), 0);
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_EQ(channel("result"), 42);
}

TEST_F(ModuleSystemTests, AsyncImportsWaitForPublicationBeforeInitialization)
{
    write("library.orc", "giValue=42\nchnset 1,\"initialized\"\n"
                         "opcode ReadValue,i,0\n xout giValue\nendop\n");
    initial("chn_k \"result\",3\nchn_k \"initialized\",3\n");
    ASSERT_EQ(csoundStart(csound), 0);
    const std::string edit = "import " + path("library.orc") +
        "\niValue=ReadValue()\nchnset iValue,\"result\"\n";
    ASSERT_EQ(csoundCompileOrc(csound, edit.c_str(), 1), 0);
    EXPECT_EQ(channel("result"), 0);
    EXPECT_EQ(channel("initialized"), 0);
    for (int block=0; block<10 && channel("result")==0; block++)
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(channel("result"), 42);
    EXPECT_EQ(channel("initialized"), 1);
}

TEST_F(ModuleSystemTests, SynchronousUsesWaitForQueuedModulePublication)
{
    write("value.orc", "giValue=42\nchnset 1,\"initialized\"\n"
          "opcode ReadValue():i\n xout giValue\nendop\n");
    write("wrapper.orc", "import \"value.orc\" as v\ngiWrapper=v.giValue\n");
    initial("chn_k \"initialized\",3\nchn_k \"second\",3\n");
    ASSERT_EQ(csoundStart(csound), 0);
    const std::string source = "import " + path("value.orc") + " as lib\n";
    const std::string use = "chnset lib.giValue+1,\"second\"\n";
    ASSERT_EQ(csoundCompileOrc(csound, (source+"chnset giValue,\"first\"\n").c_str(), 1), 0);
    EXPECT_EQ(compile(use), CSOUND_ERROR);
    EXPECT_EQ(compile(source+use), CSOUND_ERROR);
    EXPECT_NE(compile("chnset giValue+1,\"second\"\n"), 0);
    EXPECT_NE(compile("iX=ReadValue()\nchnset iX,\"second\"\n"), 0);
    EXPECT_NE(compile("import " + path("wrapper.orc") + "\n"), 0);
    ASSERT_EQ(compile("chnset 17,\"unrelated\"\n"), 0);
    EXPECT_EQ(channel("unrelated"), 17);
    EXPECT_EQ(channel("initialized"), 0);
    EXPECT_EQ(channel("second"), 0);
    ASSERT_EQ(csoundCompileOrc(csound, "chnset lib.giValue+2,\"queued\"\n", 1), 0);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(channel("first"), 42);
    EXPECT_EQ(channel("queued"), 44);
    EXPECT_EQ(channel("initialized"), 1);
    ASSERT_EQ(compile(use), 0);
    EXPECT_EQ(channel("second"), 43);
    ASSERT_EQ(compile("import " + path("wrapper.orc") +
                      "\nchnset giWrapper,\"wrapper\"\n"), 0);
    EXPECT_EQ(channel("wrapper"), 42);
}

TEST_F(ModuleSystemTests, RootUdoCallsTrackDependenciesByOverload)
{
    write("value.orc", "giValue=42\n");
    initial("chn_k \"result\",3\nopcode Wrap,i,i\n iX xin\n xout iX+10\nendop\n");
    ASSERT_EQ(csoundStart(csound), 0);
    const auto source = "import " + path("value.orc") + " as lib\n"
                        "opcode Wrap,i,0\n xout lib.giValue\nendop\n"
                        "opcode Indirect,i,0\n xout Wrap()+1\nendop\n";
    ASSERT_EQ(csoundCompileOrc(csound, source.c_str(), 1), 0);
    EXPECT_EQ(compile("iX=Wrap()\nchnset iX+1,\"result\"\n"), CSOUND_ERROR);
    const std::string indirect = "iX=Indirect()\nchnset iX,\"result\"\n";
    EXPECT_EQ(compile(indirect), CSOUND_ERROR);
    EXPECT_EQ(channel("result"), 0);
    ASSERT_EQ(compile("iX=Wrap(7)\nchnset iX,\"unrelated\"\n"), 0);
    EXPECT_EQ(channel("unrelated"), 17);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    ASSERT_EQ(compile(indirect), 0);
    EXPECT_EQ(channel("result"), 43);
}

TEST_F(ModuleSystemTests, RootUdoRetainsSkippedModuleAfterAnInitializerFailure)
{
    write("bad.orc", "prealloc \"AbsentVoice\",1,1\n");
    write("good.orc", "giValue=73\n");
    initial();
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_EQ(compile("import " + path("bad.orc") + "\nimport " + path("good.orc") +
                      "\nopcode ReadGood,i,0\n xout giValue\nendop\n"),
              CSOUND_INITIALIZATION);
    ASSERT_EQ(compile("iX=ReadGood()\nchnset iX+1,\"result\"\n"), 0);
    EXPECT_EQ(channel("result"), 74);
}

TEST_F(ModuleSystemTests, SavedTreeKeepsBorrowedValuesAfterQueuedScopesAreCollected)
{
    write("a.orc", "giValue=11\n");
    write("b.orc", "giValue=22\n");
    initial();
    ASSERT_EQ(csoundStart(csound), 0);
    const auto first = "import " + path("a.orc") + " as lib\n";
    ASSERT_EQ(csoundCompileOrc(csound, first.c_str(), 1), 0);
    ASSERT_EQ(csoundCompileOrc(csound, "chnset 1,\"other\"\n", 1), 0);
    TREE *held = csoundParseOrc(csound, "chnset giValue+lib.giValue,\"saved\"\n");
    ASSERT_NE(held, nullptr);
    EXPECT_NE(compile("chnset giValue,\"early\"\n"), 0);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    ASSERT_EQ(compile("import " + path("b.orc") + " as lib\n"), 0);
    ASSERT_EQ(csoundCompileTree(csound, held, 0), 0);
    csoundDeleteTree(csound, held);
    EXPECT_EQ(channel("saved"), 22);
    ASSERT_EQ(compile("chnset giValue+lib.giValue,\"current\"\n"), 0);
    EXPECT_EQ(channel("current"), 44);
}

TEST_F(ModuleSystemTests, FailedQueuedModuleDoesNotRunDependentEdits)
{
    write("bad.orc", "giBad=9\nprealloc \"AbsentVoice\",1,1\n");
    initial("chn_k \"dependent\",3\n");
    ASSERT_EQ(csoundStart(csound), 0);
    const auto source = "import " + path("bad.orc") + " as b\n";
    ASSERT_EQ(csoundCompileOrc(csound, source.c_str(), 1), 0);
    ASSERT_EQ(csoundCompileOrc(csound, "chnset b.giBad,\"dependent\"\n", 1), 0);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(channel("dependent"), 0);
    EXPECT_EQ(compile("chnset b.giBad,\"dependent\"\n"), CSOUND_INITIALIZATION);
    ASSERT_EQ(compile("chnset 17,\"unrelated\"\n"), 0);
    EXPECT_EQ(channel("unrelated"), 17);
}

TEST_F(ModuleSystemTests, SkippedDependencyInitializesOnFirstSuccessfulUse)
{
    write("before.orc", "iOld chnget \"count\"\nchnset iOld+1,\"count\"\n");
    write("bad.orc", "iOld chnget \"attempts\"\nchnset iOld+1,\"attempts\"\n"
          "prealloc \"AbsentVoice\",1,1\n");
    write("good.orc", "giValue=73\niOld chnget \"runs\"\nchnset iOld+1,\"runs\"\n");
    write("wrapper.orc", "import \"good.orc\" as g\ngiWrapped=g.giValue+1\n");
    initial("chn_k \"root\",3\nchn_k \"runs\",3\n");
    ASSERT_EQ(csoundStart(csound), 0);
    const std::string before = "import " + path("before.orc") + "\n";
    const std::string bad = "import " + path("bad.orc") + "\n";
    const std::string good = "import " + path("wrapper.orc") + " as w\n";
    EXPECT_EQ(compile(before+bad+good+"chnset 1,\"root\"\n"), CSOUND_INITIALIZATION);
    EXPECT_EQ(channel("count"), 1);
    EXPECT_EQ(channel("attempts"), 1);
    EXPECT_EQ(channel("root"), 0);
    EXPECT_EQ(channel("runs"), 0);
    ASSERT_EQ(compile(before+good+"chnset w.giWrapped,\"result\"\n"), 0);
    EXPECT_EQ(channel("result"), 74);
    ASSERT_EQ(compile(good), 0);
    EXPECT_EQ(channel("count"), 1);
    EXPECT_EQ(channel("runs"), 1);
    EXPECT_NE(compile(bad+"chnset 2,\"root\"\n"), 0);
    EXPECT_EQ(channel("attempts"), 1);
    EXPECT_EQ(channel("root"), 0);
}

TEST_F(ModuleSystemTests, QueuedCompilationsPrepareWithTheirOwnAliasBindings)
{
    write("first.orc", "giValue=11\n");
    write("second.orc", "giValue=22\n");
    initial("chn_k \"first\",3\nchn_k \"second\",3\n");
    ASSERT_EQ(csoundStart(csound), 0);
    const std::string first = "import " + path("first.orc") +
        " as shared\nchnset shared.giValue,\"first\"\n";
    const std::string second = "import " + path("second.orc") +
        " as shared\nchnset shared.giValue,\"second\"\n";
    ASSERT_EQ(csoundCompileOrc(csound, first.c_str(), 1), 0);
    ASSERT_EQ(csoundCompileOrc(csound, second.c_str(), 1), 0);
    for (int block=0; block<10 && channel("second")==0; block++)
        ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(channel("first"), 11);
    EXPECT_EQ(channel("second"), 22);
}

TEST_F(ModuleSystemTests, RejectedNamedInstrumentDoesNotLeakIntoLaterEdits)
{
    initial();
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_NE(compile("instr RejectedVoice\nendin\nUndefinedOpcode\n"), 0);
    TREE *tree = csoundParseOrc(csound, "schedule RejectedVoice,0,.01\n");
    EXPECT_EQ(tree, nullptr);
    if (tree != nullptr) csoundDeleteTree(csound, tree);
}

TEST_F(ModuleSystemTests, DiscardingParsedImportRestoresPreviousBindings)
{
    write("first.orc", "giValue=11\nopcode ReadValue,i,0\n xout giValue\nendop\n");
    write("second.orc", "giValue=22\nopcode ReadValue,i,0\n xout giValue\nendop\n");
    initial("import " + path("first.orc") + " as shared\n");
    ASSERT_EQ(csoundStart(csound), 0);
    std::string edit = "import " + path("second.orc") + " as shared\n";
    TREE *tree = csoundParseOrc(csound, edit.c_str());
    ASSERT_NE(tree, nullptr);
    csoundDeleteTree(csound, tree);
    ASSERT_EQ(compile("iValue=ReadValue()\nchnset iValue,\"value\"\n"
                      "chnset shared.giValue,\"alias\"\n"), 0);
    EXPECT_EQ(channel("value"), 11);
    EXPECT_EQ(channel("alias"), 11);
}

TEST_F(ModuleSystemTests, StructAliasesPreserveModuleTypeIdentity)
{
    write("first.orc", "struct Point x:i,y:i\n"
          "opcode Make():Point\n p:Point init 11,12\n xout p\nendop\n");
    write("second.orc", "struct Point z:i\n"
          "opcode Make():Point\n p:Point init 22\n xout p\nendop\n");
    initial("from " + path("first.orc") + " import Point as First,Make as MakeFirst\n"
            "from " + path("second.orc") + " import Point as Second,Make as MakeSecond\n"
            "struct Wrapper point:First\n"
            "p:First=MakeFirst()\nq:Second=MakeSecond()\n"
            "w:Wrapper init p\nchnset w.point.y,\"first\"\n"
            "chnset q.z,\"second\"\n");
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_EQ(channel("first"), 12);
    EXPECT_EQ(channel("second"), 22);
}

TEST_F(ModuleSystemTests, SelectiveImportsDoNotExposePrivateStructTypes)
{
    write("library.orc", "struct Hidden x:i\ngiValue=1\n");
    initial("from " + path("library.orc") + " import giValue\n");
    TREE *tree = csoundParseOrc(csound, "value:Hidden init 1\n");
    EXPECT_EQ(tree, nullptr);
    if (tree != nullptr) csoundDeleteTree(csound, tree);
}

TEST_F(ModuleSystemTests, RejectedStructRedefinitionKeepsExistingLayout)
{
    initial("struct Point x:i,y:i\n");
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_NE(compile("struct Point x:i,y:i,z:i\nUndefinedOpcode\n"), 0);
    ASSERT_EQ(compile("p:Point init 11,22\nchnset p.y,\"result\"\n"), 0);
    EXPECT_EQ(channel("result"), 22);
}

TEST_F(ModuleSystemTests, DiscardedScopesReturnToSteadyState)
{
    initial();
    ASSERT_EQ(csoundStart(csound), 0);
    write("value.orc", "giValue=42\n");
    const std::string source = "from " + path("value.orc") + " import giValue as giAlias\n";
    auto check = [&](const std::string &code) {
        TREE *tree = csoundParseOrc(csound, code.c_str());
        ASSERT_NE(tree, nullptr);
        csoundDeleteTree(csound, tree);
        const size_t before = csound_tracked_block_count(csound);
        for (int i=0; i<100; ++i) {
            tree = csoundParseOrc(csound, code.c_str());
            ASSERT_NE(tree, nullptr);
            csoundDeleteTree(csound, tree);
        }
        EXPECT_EQ(csound_tracked_block_count(csound), before);
    };
    check("instr 1\nendin\n");
    for (int i=0; i<16; ++i)
        ASSERT_EQ(compile("import " + path("value.orc") + " as v"+std::to_string(i)+"\n"), 0);
    check("instr 1\nendin\n");
    check(source);
    for (int i=0; i<32; ++i) ASSERT_EQ(compile(source), 0);
    EXPECT_EQ(csound->module_state->root_module->import_count, 1);
    ASSERT_EQ(compile("chnset v0.giValue+v15.giValue+giAlias,\"value\"\n"), 0);
    EXPECT_EQ(channel("value"), 126);
}

TEST_F(ModuleSystemTests, OlderTreePublishesOnlyItsOwnChanges)
{
    write("first.orc", "giFirst=11\n");
    write("second.orc", "giSecond=22\nstruct Pair x:i,y:i\n"
          "opcode ReadSecond():i\n xout giSecond\nendop\n");
    initial();
    ASSERT_EQ(csoundStart(csound), 0);
    const std::string older = "import " + path("first.orc") + " as first\n"
        "chnset first.giFirst,\"old\"\n";
    TREE *tree = csoundParseOrc(csound, older.c_str());
    ASSERT_NE(tree, nullptr);
    ASSERT_EQ(compile("import " + path("second.orc") + " as second\n"), 0);
    ASSERT_EQ(csoundCompileTree(csound, tree, 0), 0);
    csoundDeleteTree(csound, tree);
    EXPECT_EQ(channel("old"), 11);
    ASSERT_EQ(compile("p:Pair init first.giFirst,second.giSecond\n"
                      "iV=ReadSecond()\nchnset p.x+p.y+iV+giSecond,\"new\"\n"), 0);
    EXPECT_EQ(channel("new"), 77);
    EXPECT_EQ(csound->module_state->root_module->import_count, 2);
}

TEST_F(ModuleSystemTests, OlderUseDoesNotRebindALaterAlias)
{
    write("a.orc", "giValue=11\n");
    write("b.orc", "giValue=22\n");
    initial("import " + path("a.orc") + " as lib\n");
    ASSERT_EQ(csoundStart(csound), 0);
    TREE *tree = csoundParseOrc(csound,"chnset lib.giValue,\"captured\"\n");
    ASSERT_NE(tree, nullptr);
    ASSERT_EQ(compile("import " + path("b.orc") + " as lib\n"), 0);
    ASSERT_EQ(csoundCompileTree(csound, tree, 0), 0);
    csoundDeleteTree(csound, tree);
    EXPECT_EQ(channel("captured"), 11);
    ASSERT_EQ(compile("chnset lib.giValue,\"current\"\n"), 0);
    EXPECT_EQ(channel("current"), 22);
}

TEST_F(ModuleSystemTests, ParsedDefinitionsKeepTheirOwnNamespace)
{
    initial();
    ASSERT_EQ(csoundStart(csound), 0);
    TREE *first = csoundParseOrc(csound,
        "opcode ReadValue,i,0\n xout 11\nendop\n"
        "iValue=ReadValue()\nchnset iValue,\"first\"\n");
    ASSERT_NE(first, nullptr);
    TREE *second = csoundParseOrc(csound,
        "opcode ReadValue,i,0\n xout 22\nendop\n"
        "iValue=ReadValue()\nchnset iValue,\"second\"\n");
    ASSERT_NE(second, nullptr);
    ASSERT_EQ(csoundCompileTree(csound, second, 0), 0);
    csoundDeleteTree(csound, second);
    ASSERT_EQ(csoundCompileTree(csound, first, 0), 0);
    csoundDeleteTree(csound, first);
    EXPECT_EQ(channel("first"), 11);
    EXPECT_EQ(channel("second"), 22);
}

TEST_F(ModuleSystemTests, SynchronousEditDoesNotPublishQueuedUdos)
{
    initial("opcode ReadValue,i,0\n xout 11\nendop\n");
    ASSERT_EQ(csoundStart(csound), 0);
    ASSERT_EQ(csoundCompileOrc(csound,
        "opcode ReadValue,i,0\n xout 22\nendop\n", 1), 0);
    // The queued definition is bound to its template only at publication.
    OPCODINFO *pending = csound->opcodeInfo;
    ASSERT_NE(pending, nullptr);
    ASSERT_EQ(pending->ip, nullptr);
    ASSERT_EQ(compile("chnset 1,\"unrelated\"\n"), 0);
    EXPECT_EQ(pending->ip, nullptr);
    EXPECT_EQ(pending->publication, 0u);
    for (int number = 1; number <= csound->engineState.maxopcno; number++) {
        INSTRTXT *instrument = csound->engineState.instrtxtp[number];
        if (instrument != nullptr) EXPECT_NE(instrument->opcode_info, pending);
    }
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    ASSERT_NE(pending->ip, nullptr);
    EXPECT_NE(pending->publication, 0u);
    ASSERT_EQ(compile("iValue=ReadValue()\nchnset iValue,\"result\"\n"), 0);
    EXPECT_EQ(channel("result"), 22);
}

TEST_F(ModuleSystemTests, ModuleIncludesResolveFromTheModuleDirectory)
{
    ASSERT_TRUE(std::filesystem::create_directory(directory / "nested"));
    write("nested/header.orc", "#include \"sibling.inc\"\n");
    write("nested/sibling.inc", "giValue=42\n");
    initial("from " + path("nested/header.orc") + " import giValue\n"
            "chnset giValue,\"result\"\n");
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_EQ(channel("result"), 42);
}

TEST_F(ModuleSystemTests, PreprocessorFailureDoesNotLeakAnEditNamespace)
{
    initial("opcode ReadValue,i,0\n xout 11\nendop\n");
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_NE(compile("#include \"csound-missing-module-header.inc\"\n"), 0);
    EXPECT_EQ(csoundGetModuleState(csound)->current_module,
              csoundGetModuleState(csound)->root_module);
    ASSERT_EQ(compile("iValue=ReadValue()\nchnset iValue,\"result\"\n"), 0);
    EXPECT_EQ(channel("result"), 11);
}

TEST_F(ModuleSystemTests, CachedModuleSurvivesRejectedImporter)
{
    write("library.orc", "struct Point x:i\n"
          "opcode ReadValue,i,0\n p:Point init 42\n xout p.x\nendop\n");
    initial();
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_NE(compile("import " + path("library.orc") + "\nUndefinedOpcode\n"), 0);
    ASSERT_EQ(compile("import " + path("library.orc") + "\niValue=ReadValue()\n"
                      "chnset iValue,\"result\"\n"), 0);
    EXPECT_EQ(channel("result"), 42);
}

TEST_F(ModuleSystemTests, PublicPoolAndRootTypeInterfacesRetainDevelopBehavior)
{
    TYPE_POOL empty = {0};
    EXPECT_EQ(csoundGetTypeWithVarTypeName(&empty, "Missing"), nullptr);
    CS_VAR_POOL *pool = csoundCreateVarPool(csound);
    const CS_TYPE *number = csoundGetTypeWithVarTypeName(csoundGetTypePool(csound), "i");
    CS_VARIABLE *value = csoundCreateVariable(csound, csoundGetTypePool(csound),
                                              number, const_cast<char *>("giValue"), nullptr);
    ASSERT_NE(value, nullptr);
    ASSERT_EQ(csoundAddVariable(csound, pool, value), 0);
    EXPECT_EQ(pool->head, value);
    EXPECT_EQ(pool->tail, value);
    EXPECT_EQ(pool->varCount, 1);
    csoundFreeVarPool(csound, pool);

    initial("struct Point x:i,y:i\n"
            "opcode EchoPoint(p:Point):Point\n xout p\nendop\n");
    const CS_TYPE *point = csoundGetTypeWithVarTypeName(csoundGetTypePool(csound), "Point");
    ASSERT_NE(point, nullptr);
    EXPECT_STREQ(point->varTypeName, ":Point;");
    char constructor[] = "init.Point", output[] = ":Point;", fields[] = "ii";
    const OENTRY *entry = csound->FindOpcode(csound, 1, constructor, output, fields);
    ASSERT_NE(entry, nullptr);
    EXPECT_STREQ(entry->opname, constructor);
    EXPECT_STREQ(entry->outypes, output);
    EXPECT_STREQ(entry->intypes, fields);
    char opcode[] = "EchoPoint";
    entry = csound->FindOpcode(csound, 1, opcode, output, output);
    ASSERT_NE(entry, nullptr);
    EXPECT_STREQ(entry->outypes, output);
    EXPECT_STREQ(entry->intypes, output);
}

TEST_F(ModuleSystemTests, IdenticalRootStructRedeclarationKeepsExistingUdoCallable)
{
    initial("struct Point x:i,y:i\n"
            "opcode ReadPoint(p:Point):i\n xout p.x\nendop\n");
    const CS_TYPE *point = csoundGetTypeWithVarTypeName(csoundGetTypePool(csound), "Point");
    ASSERT_NE(point, nullptr);
    ASSERT_EQ(csoundStart(csound), 0);
    ASSERT_EQ(compile("struct Point x:i,y:i\n"
                      "p:Point init 6,7\niValue=ReadPoint(p)\nchnset iValue,\"result\"\n"), 0);
    EXPECT_EQ(channel("result"), 6);
    EXPECT_EQ(csoundGetTypeWithVarTypeName(csoundGetTypePool(csound), "Point"), point);
}

TEST_F(ModuleSystemTests, RecursiveRootLayoutsReuseOnlyUnchangedMemberTypes)
{
    initial("struct Parent child:Child\nstruct Child parents:Parent[],value:i\n"
            "opcode ReadParent(p:Parent):i\n xout p.child.value\nendop\n");
    TYPE_POOL *types = csoundGetTypePool(csound);
    const CS_TYPE *parent = csoundGetTypeWithVarTypeName(types, "Parent");
    const CS_TYPE *child = csoundGetTypeWithVarTypeName(types, "Child");
    ASSERT_NE(parent, nullptr);
    ASSERT_NE(child, nullptr);
    ASSERT_EQ(csoundStart(csound), 0);
    ASSERT_EQ(compile("struct Child parents:Parent[],value:i\nstruct Parent child:Child\n"
                      "struct Envelope parent:Parent\n"
                      "c:Child init\nc.value = 42\np:Parent init c\ne:Envelope init p\n"
                      "iValue=ReadParent(e.parent)\nchnset iValue,\"result\"\n"), 0);
    EXPECT_EQ(channel("result"), 42);
    EXPECT_EQ(csoundGetTypeWithVarTypeName(types, "Parent"), parent);
    EXPECT_EQ(csoundGetTypeWithVarTypeName(types, "Child"), child);

    const std::string changed =
        "struct Parent child:Child\nstruct Child parents:Parent[][],value:i\n";
    int previousEdit = csoundModuleTypeOwner(csound, parent)->id;
    int attemptedEdit = csoundGetModuleState(csound)->next_module_id;
    EXPECT_NE(compile(changed + "p:Parent init\niValue=ReadParent(p)\n"), 0);
    std::string messages;
    while (csoundGetMessageCnt(csound) != 0) {
        messages += csoundGetFirstMessage(csound);
        csoundPopFirstMessage(csound);
    }
    EXPECT_NE(messages.find("Parent from root edit " + std::to_string(previousEdit) + "\n"),
              std::string::npos);
    EXPECT_NE(messages.find("Parent from root edit " + std::to_string(attemptedEdit) + "\n"),
              std::string::npos);
    EXPECT_EQ(csoundGetTypeWithVarTypeName(types, "Parent"), parent);
    EXPECT_EQ(csoundGetTypeWithVarTypeName(types, "Child"), child);
    ASSERT_EQ(compile(changed), 0);
    EXPECT_NE(csoundGetTypeWithVarTypeName(types, "Parent"), parent);
    EXPECT_NE(csoundGetTypeWithVarTypeName(types, "Child"), child);
}

TEST_F(ModuleSystemTests, RedeclarationKeepsIdenticallyNamedImportedMemberTypesDistinct)
{
    write("first.orc", "struct Point x:i\n");
    write("second.orc", "struct Point x:i\n");
    const std::string first = "from " + path("first.orc") + " import Point\n";
    const std::string second = "from " + path("second.orc") + " import Point\n";
    const std::string wrapper = "struct Wrapper point:Point\n";
    initial(first + wrapper + "opcode ReadWrapper(w:Wrapper):i\n xout w.point.x\nendop\n");
    TYPE_POOL *types = csoundGetTypePool(csound);
    const CS_TYPE *old = csoundGetTypeWithVarTypeName(types, "Wrapper");
    ASSERT_NE(old, nullptr);
    ASSERT_EQ(csoundStart(csound), 0);
    ASSERT_EQ(compile(first + wrapper + "p:Point init 11\nw:Wrapper init p\n"
                      "iValue=ReadWrapper(w)\nchnset iValue,\"result\"\n"), 0);
    EXPECT_EQ(channel("result"), 11);
    EXPECT_EQ(csoundGetTypeWithVarTypeName(types, "Wrapper"), old);
    EXPECT_NE(compile(second + wrapper + "w:Wrapper init\niValue=ReadWrapper(w)\n"), 0);
    ASSERT_EQ(compile(second + wrapper), 0);
    EXPECT_NE(csoundGetTypeWithVarTypeName(types, "Wrapper"), old);
}

TEST_F(ModuleSystemTests, PublishedStructRedefinitionKeepsExistingInstancesTyped)
{
    initial("struct Point x:i,y:i\n"
            "instr OldPoint\n p:Point init 11,22\n chnset p.y,\"old\"\nendin\n");
    const CS_TYPE *oldType = csoundGetTypeWithVarTypeName(csoundGetTypePool(csound), "Point");
    ASSERT_EQ(csoundStart(csound), 0);
    ASSERT_EQ(compile("struct Point z:i\n"
        "instr NewPoint\n p:Point init 33\n chnset p.z,\"new\"\nendin\n"
        "schedule OldPoint,0,.01\nschedule NewPoint,0,.01\n"), 0);
    const CS_TYPE *newType = csoundGetTypeWithVarTypeName(csoundGetTypePool(csound), "Point");
    ASSERT_NE(oldType, newType);
    EXPECT_STREQ(oldType->varTypeName, ":Point;");
    EXPECT_STREQ(newType->varTypeName, ":Point;");
    EXPECT_EQ(cs_cons_length(oldType->members), 2);
    EXPECT_EQ(cs_cons_length(newType->members), 1);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    EXPECT_EQ(channel("old"), 22);
    EXPECT_EQ(channel("new"), 33);
}

TEST_F(ModuleSystemTests, ResetDiscardsPrivateBindingsAndTypeMetadata)
{
    for (int iteration = 0; iteration < 2; ++iteration) {
        if (iteration != 0) {
            csoundReset(csound);
            ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), 0);
        }
        write("library.orc", "struct Point x:i\n"
              "gPoint@global:Point init " + std::to_string(11 + iteration) + "\n");
        initial("from " + path("library.orc") + " import gPoint\n"
                "chnset gPoint.x,\"result\"\n");
        ASSERT_EQ(csoundStart(csound), 0);
        EXPECT_EQ(channel("result"), 11 + iteration);
    }
}

TEST_F(ModuleSystemTests, PluginOpcodeDeclarationsRetainPublicRootTypeSignatures)
{
    ASSERT_EQ(csoundAppendOpcode(csound, "PublicPoint", sizeof(PublicPointOpcode), 0,
        "i", ":Point;", reinterpret_cast<SUBR>(publicPointOpcode), nullptr, nullptr), 0);
    initial("struct Point x:i,y:i\np:Point init 11,22\n"
            "iValue=PublicPoint(p)\nchnset iValue,\"result\"\n");
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_EQ(channel("result"), 1);
}

TEST_F(ModuleSystemTests, ModuleSearchUsesExistingIncludePathPriority)
{
    ASSERT_TRUE(std::filesystem::create_directory(directory / "first"));
    ASSERT_TRUE(std::filesystem::create_directory(directory / "second"));
    write("first/library.orc", "giValue=11\n");
    write("second/library.orc", "giValue=22\n");
    std::string option = "--env:INCDIR=" + (directory / "first").string() + ";" +
                         (directory / "second").string();
    ASSERT_EQ(csoundSetOption(csound, option.c_str()), 0);
    initial("from \"library.orc\" import giValue\nchnset giValue,\"result\"\n");
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_EQ(channel("result"), 22);
}

TEST_F(ModuleSystemTests, PublicStructRegistrationIsIndependentOfParserScope)
{
    ASSERT_EQ(csoundAddVariableType(csound, csoundGetTypePool(csound), &registrationProbe), 1);
    write("library.orc", "struct Container field:RegistrationProbe\n");
    initial("import " + path("library.orc") + "\n"
            "probe:RegisteredFromConstructor init 17\nchnset probe.value,\"result\"\n");
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_EQ(channel("result"), 17);
    const CS_TYPE *type = csoundGetTypeWithVarTypeName(csoundGetTypePool(csound),
                                                     "RegisteredFromConstructor");
    ASSERT_NE(type, nullptr);
    EXPECT_STREQ(type->varTypeName, ":RegisteredFromConstructor;");
    EXPECT_TRUE(type->userDefinedType & CS_TYPE_PLUGIN_DEFINED);
}

TEST_F(ModuleSystemTests, DirectlyRegisteredLegacyStructTypesRemainGlobal)
{
    CSOUND_STRUCT_MEMBER member = {"value", "i"};
    const CS_TYPE *source = csoundRegisterStruct(csound, "LegacyPrototype", &member, 1);
    ASSERT_NE(source, nullptr);
    CS_TYPE *legacy = static_cast<CS_TYPE *>(csound->Malloc(csound, sizeof(CS_TYPE)));
    *legacy = *source;
    legacy->varTypeName = const_cast<char *>(":LegacyRegistered;");
    legacy->userDefinedType = CS_TYPE_USER_DEFINED;
    ASSERT_EQ(csoundAddVariableType(csound, csoundGetTypePool(csound), legacy), 1);
    char name[] = "init.LegacyPrototype", output[] = ":LegacyPrototype;", input[] = "i";
    const OENTRY *original = csound->FindOpcode(csound, 1, name, output, input);
    ASSERT_NE(original, nullptr);
    OENTRY constructor = *original;
    constructor.opname = const_cast<char *>("init.LegacyRegistered");
    constructor.outypes = legacy->varTypeName;
    ASSERT_EQ(csoundAppendOpcodes(csound, &constructor, 1), 0);
    initial("value:LegacyRegistered init 42\nchnset value.value,\"result\"\n");
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_EQ(channel("result"), 42);
}

}

#include "module_loader_tests.inc"
