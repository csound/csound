#define __BUILDING_LIBCSOUND
#include "csoundCore.h"
#include "gtest/gtest.h"
#include <cstdio>
#include <string>

namespace {
/* Notes of instr 1, played one after another on one instance, and the blocks
   Csound holds between them. */
class Notes {
public:
    explicit Notes(const std::string &body)
    {
        csound = csoundCreate(nullptr, nullptr);
        csoundSetMessageCallback(csound,
                                 [](CSOUND *, int32_t, const char *, va_list) {});
        csoundSetOption(csound, "-n");
        csoundSetOption(csound, "-d");
        const std::string orchestra =
            "sr=1024\nksmps=32\nnchnls=1\n0dbfs=1\ninstr 1\n" + body + "\nendin\n";
        EXPECT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra.c_str(), 0));
        EXPECT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    }
    ~Notes() { csoundDestroy(csound); }

    /* A note of one k-cycle, played to its end. */
    void play()
    {
        csoundEventString(csound, "i 1 0 0.03", 0);
        for (int i = 0; i < 3; i++)
            ASSERT_EQ(0, csoundPerformKsmps(csound));
    }

    /* The blocks Csound holds after another 20 notes, less those it held
       after the first two. */
    long kept()
    {
        play();
        play();
        const size_t before = csound_tracked_block_count(csound);
        for (int i = 0; i < 20; i++)
            play();
        EXPECT_EQ(0, csoundErrCnt(csound));
        return (long) csound_tracked_block_count(csound) - (long) before;
    }

    CSOUND *csound;
};

struct AllocationProbe {
    explicit AllocationProbe(CSOUND *cs)
        : csound(cs), hostData(csoundGetHostData(cs)),
          allocate(cs->Malloc), allocateCleared(cs->Calloc),
          reallocate(cs->ReAlloc)
    {
        csoundSetHostData(cs, this);
        cs->Malloc = [](CSOUND *engine, size_t bytes) {
            auto &probe = *static_cast<AllocationProbe *>(csoundGetHostData(engine));
            ++probe.count;
            return probe.allocate(engine, bytes);
        };
        cs->Calloc = [](CSOUND *engine, size_t bytes) {
            auto &probe = *static_cast<AllocationProbe *>(csoundGetHostData(engine));
            ++probe.count;
            return probe.allocateCleared(engine, bytes);
        };
        cs->ReAlloc = [](CSOUND *engine, void *old, size_t bytes) {
            auto &probe = *static_cast<AllocationProbe *>(csoundGetHostData(engine));
            ++probe.count;
            return probe.reallocate(engine, old, bytes);
        };
    }

    ~AllocationProbe()
    {
        csound->Malloc = allocate;
        csound->Calloc = allocateCleared;
        csound->ReAlloc = reallocate;
        csoundSetHostData(csound, hostData);
    }

    CSOUND *csound;
    void *hostData;
    decltype(CSOUND::Malloc) allocate;
    decltype(CSOUND::Calloc) allocateCleared;
    decltype(CSOUND::ReAlloc) reallocate;
    size_t count = 0;
};

void expectFormatted(CSOUND *csound, const std::string &expected)
{
    const auto capacity = csoundGetChannelDatasize(csound, "formatted");
    ASSERT_GT(capacity, 0);
    std::string output(static_cast<size_t>(capacity), '\0');
    csoundGetStringChannel(csound, "formatted", output.data());
    EXPECT_EQ(expected, output.c_str());
}
}

/* prints copied its format for printks' use at every call, and never freed
   the copy: one block more for every note. */
TEST(PrintsFormat, KeepsNoCopyOfTheFormat)
{
    Notes notes("prints \"value %d\\n\", 1");
    EXPECT_EQ(0, notes.kept());
}

/* printks copies its format at init, to see when it changes, and each note
   of an instance replaced the copy an earlier note made without freeing it. */
TEST(PrintksFormat, FreesTheCopyAnEarlierNoteMade)
{
    Notes notes("printks \"value %d\\n\", 0, 1");
    EXPECT_EQ(0, notes.kept());
}

/* ... and so did a reinit, here one at every k-cycle of one note. */
TEST(PrintksFormat, FreesTheCopyAReinitReplaces)
{
    Notes notes("again:\nprintks \"value %d\\n\", 0, 1\nrireturn\n"
                "reinit again");
    csoundEventString(notes.csound, "i 1 0 10", 0);
    for (int i = 0; i < 3; i++)
        ASSERT_EQ(0, csoundPerformKsmps(notes.csound));
    const size_t before = csound_tracked_block_count(notes.csound);
    for (int i = 0; i < 20; i++)
        ASSERT_EQ(0, csoundPerformKsmps(notes.csound));
    EXPECT_EQ(0, (long) csound_tracked_block_count(notes.csound) - (long) before);
    EXPECT_EQ(0, csoundErrCnt(notes.csound));
}

/* At an s boundary, inactive instances are reclaimed without another init,
   which was the only place that freed a printks instance's format copy. */
TEST(PrintksFormat, FreesTheCopyWhenSectionsReclaimInstances)
{
    const char *csd =
        "<CsoundSynthesizer>\n<CsOptions>\n-n -d -m0\n</CsOptions>\n"
        "<CsInstruments>\nsr=48000\nksmps=32\nnchnls=1\n0dbfs=1\n"
        "instr 1\n"
        "iN chnget \"hits\"\nchnset iN+1, \"hits\"\n"
        "printks \"born=%d\\n\", 1, p4\n"
        "endin\n</CsInstruments>\n<CsScore>\n"
        "r 200\ni 1 0 0.010 7\nf 0 0.020\ns\ne\n"
        "</CsScore>\n</CsoundSynthesizer>\n";
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(nullptr, csound);
    csoundSetMessageCallback(csound,
                             [](CSOUND *, int32_t, const char *, va_list) {});
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileCSD(csound, csd, 1, 0));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));

    size_t at16 = 0, at200 = 0;
    for (int i = 0; i < 20000; i++) {
        if (csoundPerformKsmps(csound) != 0)
            break;
        const cs_float hits = csoundGetControlChannel(csound, "hits", nullptr);
        if (at16 == 0 && hits >= FL(16.0))
            at16 = csound_tracked_block_count(csound);
        if (hits >= FL(200.0)) {
            at200 = csound_tracked_block_count(csound);
            break;
        }
    }
    EXPECT_EQ(FL(200.0), csoundGetControlChannel(csound, "hits", nullptr));
    EXPECT_GT(at16, (size_t) 0);
    EXPECT_EQ((long) at16, (long) at200);
    EXPECT_EQ(0, csoundErrCnt(csound));
    csoundDestroy(csound);
}

/* A format's changes during performance that fit the space reserved for its
   copy need not allocate a new one. */
TEST(PrintksFormat, ReusesFormatCopySpaceWithinItsSize)
{
    Notes notes("SFormat init \"value %d|\\n\"\n"
                "kCycle timeinstk\n"
                "if kCycle % 2 == 0 then\n"
                "  SFormat = strcpyk(\"even value %d|\\n\")\n"
                "else\n"
                "  SFormat = strcpyk(\"odd value %d|\\n\")\n"
                "endif\n"
                "printks SFormat, 0, kCycle");
    auto *csound = notes.csound;
    csoundEventString(csound, "i 1 0 10", 0);
    for (int i = 0; i < 4; i++)
        ASSERT_EQ(0, csoundPerformKsmps(csound));
    AllocationProbe allocations(csound);
    for (int i = 0; i < 20; i++)
        ASSERT_EQ(0, csoundPerformKsmps(csound));
    EXPECT_EQ(0u, allocations.count);
    EXPECT_EQ(0, csoundErrCnt(csound));
}

/* Growing the format copy past its initial 256-byte reservation and then
   shrinking it back must still print each format cleanly. */
TEST(PrintksFormat, ReusesGrownFormatCopyAfterShrinking)
{
    std::string output;
    CSOUND *csound = csoundCreate(&output, nullptr);
    ASSERT_NE(nullptr, csound);
    csoundSetMessageCallback(csound,
                             [](CSOUND *cs, int32_t, const char *format,
                                va_list args) {
                                 char buffer[16384];
                                 std::vsnprintf(buffer, sizeof(buffer),
                                                format, args);
                                 *static_cast<std::string *>(
                                     csoundGetHostData(cs)) += buffer;
                             });
    csoundSetOption(csound, "-n");
    csoundSetOption(csound, "-d");
    csoundSetOption(csound, "-m0");
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound,
                  "sr=1024\nksmps=32\nnchnls=1\n0dbfs=1\ninstr 1\n"
                  "SFormat chnget \"format\"\n"
                  "printks SFormat, 0, 7\n"
                  "endin\n", 0));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    csoundEventString(csound, "i 1 0 10", 0);

    const std::string shortFormat("short %d\n");
    const std::string expectedShort("short 7\n");
    const std::string longFormat = std::string(300, 'x') + " %d\n";
    const std::string expectedLong = std::string(300, 'x') + " 7\n";
    const std::string formats[] = {
        "start %d\n", longFormat, shortFormat, longFormat,
        shortFormat, longFormat, shortFormat
    };
    for (int i = 0; i < 7; i++) {
        csoundSetStringChannel(csound, "format", formats[i].c_str());
        output.clear();
        ASSERT_EQ(0, csoundPerformKsmps(csound));
        const std::string expected =
            i == 0 ? "start 7\n" :
            (formats[i] == longFormat ? expectedLong : expectedShort);
        EXPECT_EQ(expected, output);
    }
    EXPECT_EQ(0, csoundErrCnt(csound));
    csoundDestroy(csound);
}

TEST(SprintfkFormat, CommonFormatsNeedNoAllocationAfterOutputGrowth)
{
    Notes notes("SFormat chnget \"format\"\n"
                "kCycle timeinstk\n"
                "SResult sprintfk SFormat, kCycle\n"
                "chnset SResult, \"formatted\"");
    auto *csound = notes.csound;
    csoundSetStringChannel(csound, "format", "%0300d/%%/end");
    csoundEventString(csound, "i 1 0 10", 0);
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    expectFormatted(csound, std::string(299, '0') + "1/%/end");

    csoundSetStringChannel(csound, "format", "%03d/%%/short");
    AllocationProbe allocations(csound);
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    expectFormatted(csound, "002/%/short");
    for (int i = 0; i < 20; ++i)
        ASSERT_EQ(0, csoundPerformKsmps(csound));
    EXPECT_EQ(0u, allocations.count);
    EXPECT_EQ(0, csoundErrCnt(csound));
}

TEST(SprintfkFormat, FormatsLongLiteralWithHeapScratch)
{
    const std::string prefix(1024, 'x');
    Notes notes("kCycle timeinstk\n"
                "SResult sprintfk \"" + prefix + "=%03d/%%/end\", kCycle\n"
                "chnset SResult, \"formatted\"");
    auto *csound = notes.csound;
    csoundEventString(csound, "i 1 0 10", 0);
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    expectFormatted(csound, prefix + "=001/%/end");
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    expectFormatted(csound, prefix + "=002/%/end");
    EXPECT_EQ(0, csoundErrCnt(csound));
}
