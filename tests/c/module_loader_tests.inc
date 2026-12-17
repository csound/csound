#include <cstdio>

namespace {
class ModuleWorkingDirectory {
public:
    explicit ModuleWorkingDirectory(const std::filesystem::path &directory)
        : previous(std::filesystem::current_path())
    {
        std::filesystem::current_path(directory);
    }

    ~ModuleWorkingDirectory()
    {
        std::error_code error;
        std::filesystem::current_path(previous, error);
    }

private:
    std::filesystem::path previous;
};

std::string moduleTestCsd(const std::string &orchestra)
{
    return "<CsoundSynthesizer>\n<CsOptions>\n-n -d -m0\n</CsOptions>\n"
           "<CsInstruments>\nsr=44100\nksmps=32\nnchnls=2\n0dbfs=1\n" +
           orchestra + "\n</CsInstruments>\n<CsScore>\ne\n</CsScore>\n"
           "</CsoundSynthesizer>\n";
}

TEST_F(ModuleSystemTests, BareCsdPathUsesRootDirectoryForNestedImports)
{
    ModuleWorkingDirectory cwd(directory);
    std::filesystem::create_directory(directory / "lib");
    std::filesystem::create_directory(directory / "inc");
    write("lib/library.orc", "import \"module_dep\"\n");
    write("module_dep.orc", "giChoice=42\n");
    write("inc/module_dep.orc", "giChoice=13\n");
    write("main.csd", moduleTestCsd("import \"lib/library\" as lib\n"
                                    "chnset lib.giChoice,\"result\"\n"));

    std::string incdir = "--env:INCDIR=" + (directory / "inc").string();
    const char *args[] = {"csound", incdir.c_str(), "main.csd"};
    ASSERT_EQ(csoundCompile(csound, 3, args), 0);
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_EQ(channel("result"), 42);
}

TEST_F(ModuleSystemTests, HostCsdOriginChangesOnlyAfterSuccessfulCompilation)
{
    ModuleWorkingDirectory cwd(directory);
    std::filesystem::create_directory(directory / "good");
    std::filesystem::create_directory(directory / "bad");
    write("good/main.csd", moduleTestCsd(""));
    write("bad/main.csd", moduleTestCsd("UnknownOpcode"));
    write("good/module_origin.orc", "giChoice=11\n");
    write("bad/module_origin.orc", "giChoice=29\n");
    write("good/module_after_text.orc", "giChoice=13\n");
    write("module_after_text.orc", "giChoice=47\n");

    ASSERT_EQ(csoundCompileCSD(csound, "good/main.csd", 0, 0), 0);
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_NE(csoundCompileCSD(csound, "bad/main.csd", 0, 0), 0);
    {
        ModuleWorkingDirectory changed(directory / "bad");
        ASSERT_EQ(compile("import \"module_origin\" as origin\n"
                          "chnset origin.giChoice,\"file\"\n"), 0);
        EXPECT_EQ(channel("file"), 11);
    }

    std::string csd = moduleTestCsd("import \"module_after_text\" as fresh\n"
                                    "chnset fresh.giChoice,\"text\"\n");
    ASSERT_EQ(csoundCompileCSD(csound, csd.c_str(), 1, 0), 0);
    EXPECT_EQ(channel("text"), 47);
}

TEST_F(ModuleSystemTests, ModulesIsolateMacrosAndInheritHostOptions)
{
    ASSERT_EQ(csoundSetOption(csound, "--omacro:MODULE_HOST_VALUE=5"), 0);
    write("flags.orc", "#define MODULE_CONFIG #19#\n"
                       "giValue=$MODULE_CONFIG\n");
    write("first.orc", "#ifdef MODULE_CONFIG\ngiFlag=$MODULE_CONFIG\n"
                       "#else\ngiFlag=7\n#endif\n"
                       "#include \"module_flags.inc\"\n"
                       "giValue=giFlag+$MODULE_INCLUDED+$MODULE_HOST_VALUE\n");
    write("second.orc", "#ifdef MODULE_CONFIG\ngiFlag=$MODULE_CONFIG\n"
                        "#else\ngiFlag=7\n#endif\n"
                        "giValue=giFlag+$MODULE_HOST_VALUE\n");
    write("module_flags.inc", "#define MODULE_INCLUDED #2#\n");

    initial("#define MODULE_CONFIG #23#\n"
            "import " + path("first.orc") + " as first\n"
            "import " + path("flags.orc") + " as flags\n"
            "import " + path("second.orc") + " as second\n"
            "chnset first.giValue,\"first\"\n"
            "chnset second.giValue,\"second\"\n"
            "chnset flags.giValue,\"flags\"\n");
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_EQ(channel("first"), 14);
    EXPECT_EQ(channel("second"), 12);
    EXPECT_EQ(channel("flags"), 19);

    write("rejected.orc", "#define MODULE_CONFIG #99#\n"
                           "#include \"missing_module_header.inc\"\n");
    EXPECT_NE(compile("import " + path("rejected.orc") + "\n"), 0);
    ASSERT_EQ(compile("chnset $MODULE_CONFIG,\"root\"\n"), 0);
    EXPECT_EQ(channel("root"), 23);
}

TEST_F(ModuleSystemTests, NestedIncludesUseTheDirectoryWhereTheirParentWasOpened)
{
    ModuleWorkingDirectory cwd(directory);
    std::filesystem::create_directories(directory / "lib");
    std::filesystem::create_directories(directory / "headers" / "fragments");
    std::filesystem::create_directories(directory / "fragments");
    write("lib/library.orc", "#include \"fragments/head.inc\"\n");
    write("headers/fragments/head.inc", "#includestr \"value.inc\"\n");
    write("headers/fragments/value.inc", "giChoice=42\n");
    write("fragments/value.inc", "giChoice=13\n");
    ASSERT_EQ(csoundSetOption(csound,
            ("--env:INCDIR=" + (directory / "headers").string()).c_str()), 0);
    initial("import " + path("lib/library.orc") + " as lib\n"
            "chnset lib.giChoice,\"result\"\n");
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_EQ(channel("result"), 42);
}

TEST_F(ModuleSystemTests, ModuleSearchSkipsADirectoryWithTheRequestedName)
{
    std::filesystem::create_directories(directory / "lib" / "module_pick.orc");
    std::filesystem::create_directory(directory / "inc");
    write("lib/library.orc", "import \"module_pick\"\n");
    write("inc/module_pick.orc", "giChoice=42\n");
    ASSERT_EQ(csoundSetOption(csound,
            ("--env:INCDIR=" + (directory / "inc").string()).c_str()), 0);
    initial("import " + path("lib/library.orc") + " as lib\n"
            "chnset lib.giChoice,\"result\"\n");
    ASSERT_EQ(csoundStart(csound), 0);
    EXPECT_EQ(channel("result"), 42);
}

struct ModuleOpenCalls {
    int diskOpens = 0, virtualOpens = 0;
    int diskNotices = 0, virtualNotices = 0;
};

TEST_F(ModuleSystemTests, HostCallbacksOpenAndObserveModuleSources)
{
    initial();
    ASSERT_EQ(csoundStart(csound), 0);
    write("disk.orc", "giChoice=11\n");
    ModuleOpenCalls calls;
    csoundSetHostData(csound, &calls);
    csoundSetOpenFileCallback(csound, [](CSOUND *engine, const char *file,
                                          const char *) -> FILE * {
        auto &calls = *static_cast<ModuleOpenCalls *>(csoundGetHostData(engine));
        const auto base = std::filesystem::path(file).filename();
        if (base == "disk.orc") ++calls.diskOpens;
        if (base != "virtual.orc") return nullptr;
        ++calls.virtualOpens;
        FILE *stream = std::tmpfile();
        if (stream != nullptr) {
            std::fputs("giChoice=31\n", stream);
            std::rewind(stream);
        }
        return stream;
    });
    csoundSetFileOpenCallback(csound, [](CSOUND *engine, const char *file,
                                         int32_t type, int32_t writing, int32_t temporary) {
        if (type != CSFTYPE_ORCHESTRA || writing || temporary) return;
        auto &calls = *static_cast<ModuleOpenCalls *>(csoundGetHostData(engine));
        const auto base = std::filesystem::path(file).filename();
        if (base == "disk.orc") ++calls.diskNotices;
        if (base == "virtual.orc") ++calls.virtualNotices;
    });

    int result = compile("import " + path("disk.orc") + " as disk\n"
                         "import " + path("virtual.orc") + " as memory\n"
                         "import " + path("./virtual.orc") + " as same\n"
                         "chnset disk.giChoice+memory.giChoice,\"result\"\n");
    csoundSetOpenFileCallback(csound, nullptr);
    csoundSetFileOpenCallback(csound, nullptr);
    csoundSetHostData(csound, nullptr);

    ASSERT_EQ(result, 0);
    EXPECT_EQ(channel("result"), 42);
    EXPECT_EQ(calls.diskOpens, 1);
    EXPECT_EQ(calls.diskNotices, 1);
    EXPECT_EQ(calls.virtualOpens, 1);
    EXPECT_EQ(calls.virtualNotices, 1);
}
}
