#define __BUILDING_LIBCSOUND
#include "csoundCore.h"
extern "C" {
#include "corfile.h"
#include "extract.h"
}
#include "gtest/gtest.h"
#include <cstdio>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {
void checkExpression(const std::string& expression, cs_float expected,
                     const char* error = nullptr, int mode = 1)
{
    SCOPED_TRACE(expression);
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
      csoundCreate(nullptr, nullptr), csoundDestroy);
    CSOUND* csound = engine.get();
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -d -m0");
    std::string csd =
      "<CsoundSynthesizer>\n<CsInstruments>\n"
      "sr=44100\nksmps=32\nnchnls=1\n"
      "instr 1\nchnset p4,\"result\"\nendin\n"
      "</CsInstruments>\n<CsScore>\ni 1 0 .01 [" + expression +
      "]\n</CsScore>\n</CsoundSynthesizer>\n";
    std::string path;
    if (mode == 0) {
#ifdef _WIN32
        int processId = _getpid();
#else
        int processId = getpid();
#endif
        path = ::testing::TempDir() + "csound-score-expression-" +
               std::to_string(processId) + ".csd";
        std::ofstream file(path, std::ios::binary);
        ASSERT_TRUE(file.is_open());
        file << csd;
        file.close();
        ASSERT_TRUE(file.good());
    }
    int result = csoundCompileCSD(csound,
                                 mode == 0 ? path.c_str() : csd.c_str(), mode, 0);
    if (!path.empty()) {
        EXPECT_EQ(0, std::remove(path.c_str()));
    }
    if (error) {
        EXPECT_NE(CSOUND_SUCCESS, result);
        std::string messages;
        while (csoundGetMessageCnt(csound)) {
            messages += csoundGetFirstMessage(csound);
            csoundPopFirstMessage(csound);
        }
        EXPECT_NE(std::string::npos, messages.find(error)) << messages;
    }
    else {
        ASSERT_EQ(CSOUND_SUCCESS, result);
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
        int channelError = 0;
        EXPECT_EQ(expected, csoundGetControlChannel(csound, "result", &channelError));
        EXPECT_EQ(0, channelError);
    }
}

TEST(ScoreExpressionTests, PreservesArithmeticAndGrouping)
{
    for (const auto& item : {
      std::pair<const char*, cs_float>{"110+220", 330},
      {"330-55", 275}, {"44*10", 440}, {"1100/2", 550},
      {"5^4", 625}, {"5660%1000", 660}, {"110&220", 76},
      {"110|220", 254}, {"110#220", 178}, {"8/2*3", 12},
      {"4+3-2+1", 6}, {"4+3*2+1", 11}, {"(4+3)*(2+1)", 21},
      {"2*2&3", 4}, {"3&2*2", 0}, {"1&1+2", 3}, {"4|3*3", 13},
      {"2^3^2", 512}, {"-2+3", 1}, {"1e+2/4", 25},
      {"@11", 16}, {"@@11", 17}, {"[2+3]*[4-1]", 15},
      {"~*0+1", 1}}) {
        checkExpression(item.first, item.second);
    }
}

namespace {
/* A repeat count is an expression too, and one the score preprocessor reads
   rather than the reader of p-fields: the two must give it one value. Each
   note ends a section, so that the count is taken one note at a time. */
void checkRepeatCount(const std::string& expression, cs_float expectedNotes)
{
    SCOPED_TRACE(expression);
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
      csoundCreate(nullptr, nullptr), csoundDestroy);
    CSOUND* csound = engine.get();
    csoundSetOption(csound, "-n -d -m0");
    std::string csd =
      "<CsoundSynthesizer>\n<CsInstruments>\n"
      "sr=44100\nksmps=32\nnchnls=1\n"
      "gkCount init 0\n"
      "instr 1\n"
      "gkCount = i(gkCount) + 1\n"
      "chnset gkCount, \"count\"\n"
      "endin\n"
      "</CsInstruments>\n<CsScore>\n"
      "{ [" + expression + "]\n"
      "i 1 0 0.01\n"
      "s\n"
      "}\n"
      "e\n"
      "</CsScore>\n</CsoundSynthesizer>\n";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileCSD(csound, csd.c_str(), 1, 0));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    int perfStatus = 0;
    while ((perfStatus = csoundPerformKsmps(csound)) == 0) {
    }
    EXPECT_GT(perfStatus, 0);
    int channelError = 0;
    EXPECT_EQ(expectedNotes,
              csoundGetControlChannel(csound, "count", &channelError));
    EXPECT_EQ(0, channelError);
}
}

/* A count of 0 is not a repeat: these all give at least one. */
TEST(ScoreExpressionTests, RepeatCountHasThePrecedenceOfPFields)
{
    for (const auto& item : {
      std::pair<const char*, cs_float>{"3", 3}, {"[3]", 3},
      {"[1&1+2]", 3}, {"[2*2&3]", 4}, {"[2+3*4]", 14}, {"[1|6]", 7},
      {"[(1&1)+2]", 3}, {"[7&3]", 3}, {"[4|3*3]", 13}}) {
        checkRepeatCount(item.first, item.second);
    }
}

TEST(ScoreExpressionTests, HandlesFileInputAndScoreErrors)
{
    checkExpression("2+3", 5, nullptr, 0);
    checkExpression("2^", 0, "missing operand before closing bracket", 0);
}

TEST(ScoreExpressionTests, AcceptsNumberBufferBoundary)
{
    checkExpression(std::string(98, '0') + "1", 1);
    checkExpression("-" + std::string(97, '0') + "1", -1);
    checkExpression("1e+" + std::string(95, '0') + "1", 10);
}

TEST(ScoreExpressionTests, RejectsNumbersBeyondBufferCapacity)
{
    for (const auto& number : {
      std::string(99, '0') + "1",
      "0." + std::string(97, '0') + "1",
      "1e" + std::string(97, '0') + "1",
      "1e+" + std::string(96, '0') + "1"}) {
        checkExpression(number, 0, "number too long in score expression");
    }
}

TEST(ScoreExpressionTests, ChecksOperatorStackCapacity)
{
    checkExpression(std::string(29, '(') + "1" + std::string(29, ')'), 1);
    checkExpression(std::string(30, '(') + "1" + std::string(30, ')'), 0,
                    "score expression operator stack full");
    std::string powers = "1";
    for (int i = 0; i < 29; ++i) powers += "^1";
    checkExpression(powers, 1);
    checkExpression(powers + "^1", 0, "score expression operator stack full");
}

TEST(ScoreExpressionTests, BoundsNestedSquareBrackets)
{
    checkExpression(std::string(29, '[') + "1" + std::string(29, ']'), 1);
    checkExpression(std::string(30, '[') + "1" + std::string(30, ']'), 0,
                    "score expression nested too deeply");
}

TEST(ScoreExpressionTests, RejectsMissingPowerOperands)
{
    for (const char* expression : {"^2", "1^^2", "(^2)", "1+(^2)"})
        checkExpression(expression, 0, "missing operand before '^'");
    checkExpression("2^", 0, "missing operand before closing bracket");
}

TEST(ScoreExpressionTests, BoundsPowerOfTwoIntegerAccumulation)
{
    checkExpression("@2147483647", 67108864);
    checkExpression("@@2147483647", FL(67108865.0));
    checkExpression("@2147483648", 0, "integer overflow in @ expression");
    checkExpression("@@2147483648", 0, "integer overflow in @ expression");
}

TEST(ScorePipelineTests, BareCInScorePreservesMAndHex)
{
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
      csoundCreate(nullptr, nullptr), csoundDestroy);
    CSOUND* csound = engine.get();
    csoundSetOption(csound, "-n -d -m0");
    const char* csd =
      "<CsoundSynthesizer>\n<CsInstruments>\n"
      "sr=44100\nksmps=32\nnchnls=1\n"
      "gkCount init 0\n"
      "instr 1\n"
      "gkCount = i(gkCount) + 1\n"
      "chnset gkCount, \"count\"\n"
      "endin\n"
      "instr 2\n"
      "Sval strget p4\n"
      "chnset Sval, \"hexstr\"\n"
      "endin\n"
      "</CsInstruments>\n<CsScore>\n"
      "c column-1 comment should be ignored\n"
      "  c indented c comment should be ignored\n"
      "m chorus\n"
      "i 1 0 0.01\n"
      "s\n"
      "n chorus\n"
      "i 2 0 0.01 \"0x1c\"\n"
      "e\n"
      "</CsScore>\n</CsoundSynthesizer>\n";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileCSD(csound, csd, 1, 0));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    while (csoundPerformKsmps(csound) == 0) {
    }
    int err = 0;
    EXPECT_EQ(FL(2.0), csoundGetControlChannel(csound, "count", &err));
    EXPECT_EQ(0, err);
    char strbuf[32] = {};
    csoundGetStringChannel(csound, "hexstr", strbuf);
    EXPECT_STREQ("0x1c", strbuf);
}

TEST(ScorePipelineTests, RampAndExprampMismatchedPFieldsDoNotCrash)
{
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
      csoundCreate(nullptr, nullptr), csoundDestroy);
    CSOUND* csound = engine.get();
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -d -m0");
    const char* csd =
      "<CsoundSynthesizer>\n<CsInstruments>\n"
      "sr=44100\nksmps=32\nnchnls=1\n"
      "instr 1\n"
      "chnset p5, \"r5\"\n"
      "endin\n"
      "</CsInstruments>\n<CsScore>\n"
      "i 1 0 0.01 1\n"
      "i 1 0.02 0.01 1 >\n"
      "i 1 0.04 0.01 2\n"
      "i 1 0.06 0.01 2 (\n"
      "i 1 0.08 0.01 3\n"
      "i 1 0.10 0.01 3 ~\n"
      "i 1 0.12 0.01 4\n"
      "e\n"
      "</CsScore>\n</CsoundSynthesizer>\n";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileCSD(csound, csd, 1, 0));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    while (csoundPerformKsmps(csound) == 0) {
    }
    int err = 0;
    EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "r5", &err));
    EXPECT_EQ(0, err);
}

TEST(ScorePipelineTests, ExtractPreservesOnbeatOffbeatAndRejectsOutOfRangeInsno)
{
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
      csoundCreate(nullptr, nullptr), csoundDestroy);
    CSOUND* csound = engine.get();
#ifdef _WIN32
    int processId = _getpid();
#else
    int processId = getpid();
#endif
    std::string xfile = ::testing::TempDir() + "csound-extract-" +
                        std::to_string(processId) + ".xtr";
    {
        std::ofstream f(xfile, std::ios::binary);
        ASSERT_TRUE(f.is_open());
        f << "f 2:2.0\nt 2:5.0\ni 1\n";
    }
    EXTRACT_STATICS ex{};
    FILE* xfp = std::fopen(xfile.c_str(), "r");
    ASSERT_NE(nullptr, xfp);
    readxfil(csound, &ex, xfp);
    std::fclose(xfp);
    EXPECT_EQ(0, std::remove(xfile.c_str()));

    EXPECT_EQ(FL(2.0), ex.a0.p3val);
    EXPECT_EQ(FL(5.0), ex.f0.p2val);

    SRTBLK s1End{};
    s1End.text[0] = 's';
    s1End.text[1] = '\n';
    csound->frstbp = &s1End;
    extract(csound, &ex);
    EXPECT_EQ(FL(2.0), ex.a0.p3val);
    EXPECT_EQ(FL(5.0), ex.f0.p2val);

    SRTBLK blkNeg{};
    blkNeg.insno = -1;
    blkNeg.p2val = blkNeg.newp2 = FL(2.5);
    blkNeg.p3val = blkNeg.newp3 = FL(1.0);
    blkNeg.text[0] = 'i';
    SRTBLK blkBig{};
    blkBig.insno = INSMAX + 5;
    blkBig.p2val = blkBig.newp2 = FL(2.5);
    blkBig.p3val = blkBig.newp3 = FL(1.0);
    blkBig.text[0] = 'i';
    SRTBLK blkValid{};
    blkValid.insno = 1;
    blkValid.p2val = blkValid.newp2 = FL(2.5);
    blkValid.p3val = blkValid.newp3 = FL(1.0);
    blkValid.text[0] = 'i';
    SRTBLK blkEnd{};
    blkEnd.text[0] = 'e';

    blkNeg.nxtblk = &blkBig;
    blkBig.prvblk = &blkNeg;
    blkBig.nxtblk = &blkValid;
    blkValid.prvblk = &blkBig;
    blkValid.nxtblk = &blkEnd;
    blkEnd.prvblk = &blkValid;
    csound->frstbp = &blkNeg;

    extract(csound, &ex);
    bool sawNeg = false, sawBig = false, sawValid = false;
    for (SRTBLK* cur = csound->frstbp; cur != nullptr; cur = cur->nxtblk) {
        if (cur == &blkNeg) sawNeg = true;
        if (cur == &blkBig) sawBig = true;
        if (cur == &blkValid) sawValid = true;
    }
    EXPECT_FALSE(sawNeg);
    EXPECT_FALSE(sawBig);
    EXPECT_TRUE(sawValid);
    EXPECT_EQ(FL(2.0), ex.a0.p3val);
    EXPECT_EQ(FL(5.0), ex.f0.p2val);
    csound->frstbp = nullptr;
}

TEST(ScorePipelineTests, ShortScoreEventBoundsPAtInitAndControlRate)
{
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
      csoundCreate(nullptr, nullptr), csoundDestroy);
    CSOUND* csound = engine.get();
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -d -m0");
    const char* csd = R"(<CsoundSynthesizer>
<CsInstruments>
sr = 48000
ksmps = 32
instr 1
  iMissing = p(16)
  iLast = p(3)
  iZero = p(0)
  iNeg = p(-1)
  iHuge = p(1e20)
  kIndex init 16
  kValue = p(kIndex)
  chnset iMissing, "missing"
  chnset iLast, "last"
  chnset iZero, "zero"
  chnset iNeg, "neg"
  chnset iHuge, "huge"
  chnset i(kValue), "initial"
  chnset kValue, "current"
  if kIndex == 16 then
    kIndex = 3
  elseif kIndex == 3 then
    kIndex = 4
  elseif kIndex == 4 then
    kIndex = 0
  else
    kIndex = -1
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 1
</CsScore>
</CsoundSynthesizer>)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileCSD(csound, csd, 1, 0));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    auto read = [csound](const char* name) {
        int error = 0;
        cs_float value = csoundGetControlChannel(csound, name, &error);
        EXPECT_EQ(0, error) << name;
        return value;
    };
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    EXPECT_EQ(FL(0.0), read("missing"));
    EXPECT_EQ(FL(1.0), read("last"));
    EXPECT_EQ(FL(0.0), read("zero"));
    EXPECT_EQ(FL(0.0), read("neg"));
    EXPECT_EQ(FL(0.0), read("huge"));
    EXPECT_EQ(FL(0.0), read("initial"));
    EXPECT_EQ(FL(0.0), read("current"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    EXPECT_EQ(FL(1.0), read("current"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    EXPECT_EQ(FL(0.0), read("current"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    EXPECT_EQ(FL(0.0), read("current"));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    EXPECT_EQ(FL(0.0), read("current"));
}

TEST(ScorePipelineTests, WideThenShortScoreEventsBoundPAndReuseAux)
{
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
      csoundCreate(nullptr, nullptr), csoundDestroy);
    CSOUND* csound = engine.get();
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -d -m0");
    constexpr int wideIndex = PMAX + 4;
    const std::string wideIdxStr = std::to_string(wideIndex);
    const std::string pastWideIdxStr = std::to_string(wideIndex + 1);
    std::string csd =
      "<CsoundSynthesizer>\n<CsInstruments>\n"
      "sr = 48000\nksmps = 32\n"
      "gkNote init 0\n"
      "prealloc 1, 1\n"
      "instr 1\n"
      "  gkNote = i(gkNote) + 1\n"
      "  chnset gkNote, \"note\"\n"
      "  iP3 = p(3)\n"
      "  iP4 = p(4)\n"
      "  iP16 = p(16)\n"
      "  iWide = p(" + wideIdxStr + ")\n"
      "  iPastWide = p(" + pastWideIdxStr + ")\n"
      "  kP3Idx init 3\n"
      "  kP4Idx init 4\n"
      "  kP16Idx init 16\n"
      "  kWideIdx init " + wideIdxStr + "\n"
      "  kPastWideIdx init " + pastWideIdxStr + "\n"
      "  kP3 = p(kP3Idx)\n"
      "  kP4 = p(kP4Idx)\n"
      "  kP16 = p(kP16Idx)\n"
      "  kWide = p(kWideIdx)\n"
      "  kPastWide = p(kPastWideIdx)\n"
      "  chnset iP3, \"ip3\"\n"
      "  chnset iP4, \"ip4\"\n"
      "  chnset iP16, \"ip16\"\n"
      "  chnset iWide, \"iwide\"\n"
      "  chnset iPastWide, \"ipast\"\n"
      "  chnset kP3, \"kp3\"\n"
      "  chnset kP4, \"kp4\"\n"
      "  chnset kP16, \"kp16\"\n"
      "  chnset kWide, \"kwide\"\n"
      "  chnset kPastWide, \"kpast\"\n"
      "endin\n"
      "</CsInstruments>\n<CsScore>\n"
      "C 0\n"
      "i 1 0 0.015625";
    for (int i = 4; i < wideIndex; ++i)
        csd += " 1";
    csd += " 42.5\ni 1 0.03125 0.015625\ne\n</CsScore>\n</CsoundSynthesizer>\n";

    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileCSD(csound, csd.c_str(), 1, 0));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    auto read = [csound](const char* name) {
        int error = 0;
        cs_float value = csoundGetControlChannel(csound, name, &error);
        EXPECT_EQ(0, error) << name;
        return value;
    };

    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    ASSERT_EQ(FL(1.0), read("note"));
    EXPECT_EQ(FL(42.5), read("iwide"));
    EXPECT_EQ(FL(42.5), read("kwide"));
    EXPECT_EQ(FL(0.0), read("ipast"));
    EXPECT_EQ(FL(0.0), read("kpast"));

    int status = CSOUND_SUCCESS;
    for (int cycle = 0; cycle < 100 && read("note") < FL(2.0); ++cycle) {
        status = csoundPerformKsmps(csound);
        ASSERT_EQ(CSOUND_SUCCESS, status);
    }
    ASSERT_EQ(FL(2.0), read("note"));
    EXPECT_EQ(FL(0.015625), read("ip3"));
    EXPECT_EQ(FL(0.015625), read("kp3"));
    EXPECT_EQ(FL(0.0), read("ip4"));
    EXPECT_EQ(FL(0.0), read("kp4"));
    EXPECT_EQ(FL(0.0), read("ip16"));
    EXPECT_EQ(FL(0.0), read("kp16"));
    EXPECT_EQ(FL(0.0), read("iwide"));
    EXPECT_EQ(FL(0.0), read("kwide"));
}

TEST(ScorePipelineTests, ScorePerformanceReusesPFields)
{
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
      csoundCreate(nullptr, nullptr), csoundDestroy);
    CSOUND* csound = engine.get();
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -d -m0");
    std::string csd =
      "<CsoundSynthesizer>\n<CsInstruments>\n"
      "sr=48000\nksmps=32\nnchnls=1\n"
      "gkCount init 0\n"
      "prealloc 1, 2\n"
      "instr 1\n"
      "gkCount = i(gkCount) + 1\n"
      "chnset gkCount, \"count\"\n"
      "endin\n"
      "</CsInstruments>\n<CsScore>\n";
    constexpr int notes = 64;
    for (int i = 0; i < notes; ++i)
        csd += "i 1 " + std::to_string(i * 0.01) + " 0.005\n";
    csd += "e\n</CsScore>\n</CsoundSynthesizer>\n";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileCSD(csound, csd.c_str(), 1, 0));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    const cs_float* buffer = csound->evt.p;
    ASSERT_NE(nullptr, buffer);
    const size_t blocks = csound_tracked_block_count(csound);
    for (int cycle = 0; cycle < 200; ++cycle)
        ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    EXPECT_EQ(buffer, csound->evt.p);
    EXPECT_EQ(blocks, csound_tracked_block_count(csound));
    int err = 0;
    const cs_float before_rewind = csoundGetControlChannel(csound, "count", &err);
    EXPECT_EQ(0, err);
    EXPECT_GT(before_rewind, FL(1.0));
    EXPECT_LT(before_rewind, cs_float(notes));
    csoundRewindScore(csound);
    int status = 0;
    for (int cycle = 0; cycle < 1100 && status == 0; ++cycle)
        status = csoundPerformKsmps(csound);
    EXPECT_GT(status, 0);
    EXPECT_EQ(before_rewind + notes,
              csoundGetControlChannel(csound, "count", &err));
    EXPECT_EQ(0, err);
    EXPECT_EQ(buffer, csound->evt.p);
    EXPECT_LE(csound_tracked_block_count(csound), blocks);
}

TEST(ScorePipelineTests, RdscorReusesWidePFieldsAndClearsMissingFields)
{
    for (const bool warped : {false, true}) {
        SCOPED_TRACE(warped);
        std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
          csoundCreate(nullptr, nullptr), csoundDestroy);
        CSOUND* csound = engine.get();
        csoundCreateMessageBuffer(csound, 0);
        csound->warped = warped;
        std::string score = warped ? "i 1 0 0 1 1" : "i 1 0 1";
        constexpr int fields = PMAX + 64;
        for (int i = 4; i <= fields; ++i)
            score += " " + std::to_string(i);
        score += warped ? "\nf 0 2 2\ne\n" : "\nf 0 2\ne\n";
        csound->scstr = corfile_create_r(csound, score.c_str());

        EVTBLK* event = &csound->evt;
        const size_t blocks = csound_tracked_block_count(csound);
        ASSERT_EQ(1, rdscor(csound, event));
        ASSERT_EQ(fields, event->pcnt);
        EXPECT_EQ(cs_float(fields), event->p[fields]);
        EXPECT_EQ(blocks + 1, csound_tracked_block_count(csound));
        const cs_float* buffer = event->p;
        ASSERT_EQ(1, rdscor(csound, event));
        EXPECT_EQ('f', event->opcod);
        EXPECT_EQ(2, event->pcnt);
        EXPECT_EQ(FL(2.0), event->p[2]);
        EXPECT_EQ(FL(0.0), event->p[3]);
        ASSERT_EQ(buffer, event->p);
        EXPECT_EQ(FL(0.0), event->p[fields]);
        ASSERT_EQ(1, rdscor(csound, event));
        EXPECT_EQ('e', event->opcod);
        EXPECT_EQ(buffer, event->p);
        EXPECT_EQ(blocks + 1, csound_tracked_block_count(csound));

        corfile_rm(csound, &csound->scstr);
        ASSERT_EQ(1, rdscor(csound, event));
        EXPECT_EQ('f', event->opcod);
        EXPECT_EQ(buffer, event->p);
        EXPECT_EQ(FL(INF), event->p[2]);
    }
}

TEST(ScorePipelineTests, RdscorUnterminatedStringDoesNotHang)
{
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
      csoundCreate(nullptr, nullptr), csoundDestroy);
    CSOUND* csound = engine.get();
    csoundCreateMessageBuffer(csound, 0);
    csound->scstr = corfile_create_r(csound, "i 1 0 1 \"unterminated");
    EVTBLK evt{};
    int32_t rc = rdscor(csound, &evt);
    EXPECT_EQ(1, rc);
    EXPECT_EQ('i', evt.opcod);
    EXPECT_GE(evt.pcnt, 3);
    std::string messages;
    while (csoundGetMessageCnt(csound)) {
        messages += csoundGetFirstMessage(csound);
        csoundPopFirstMessage(csound);
    }
    EXPECT_NE(std::string::npos, messages.find("unterminated string in scoreline"))
      << messages;
    csound->Free(csound, evt.p);
    csound->Free(csound, evt.strarg);

    EVTBLK evt2{};
    EXPECT_EQ(0, rdscor(csound, &evt2));
    csound->Free(csound, evt2.p);
}

TEST(ScorePipelineTests, CorfileGetFltAtEofAndWithoutTrailingSpace)
{
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
      csoundCreate(nullptr, nullptr), csoundDestroy);
    CSOUND* csound = engine.get();
    CORFIL* cf = corfile_create_r(csound, "42.5");
    ASSERT_NE(nullptr, cf);
    EXPECT_DOUBLE_EQ(42.5, (cs_float64)corfile_get_flt(cf));
    EXPECT_EQ(FL(0.0), corfile_get_flt(cf));
    corfile_rm(csound, &cf);
}

TEST(ScorePipelineTests, SrtScoreFileLoading)
{
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
      csoundCreate(nullptr, nullptr), csoundDestroy);
    CSOUND* csound = engine.get();
    csoundSetOption(csound, "-n -d -m0");
#ifdef _WIN32
    int processId = _getpid();
#else
    int processId = getpid();
#endif
    std::string orcPath = ::testing::TempDir() + "csound-srt-test-" +
                          std::to_string(processId) + ".orc";
    std::string srtPath = ::testing::TempDir() + "csound-srt-test-" +
                          std::to_string(processId) + ".srt";
    {
        std::ofstream orc(orcPath, std::ios::binary);
        ASSERT_TRUE(orc.is_open());
        orc << "sr=44100\nksmps=32\nnchnls=1\n"
               "instr 1\nchnset p4, \"srtval\"\nendin\n";
    }
    {
        std::ofstream srt(srtPath, std::ios::binary);
        ASSERT_TRUE(srt.is_open());
        srt << "w 0 60\ni 1 0 0 0.05 0.05 77\ne\n";
    }
    const char* argv[] = {"csound", orcPath.c_str(), srtPath.c_str()};
    int rc = csoundCompile(csound, 3, argv);
    EXPECT_EQ(0, std::remove(orcPath.c_str()));
    EXPECT_EQ(0, std::remove(srtPath.c_str()));
    ASSERT_EQ(CSOUND_SUCCESS, rc);
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(CSOUND_SUCCESS, csoundPerformKsmps(csound));
    int err = 0;
    EXPECT_EQ(FL(77.0), csoundGetControlChannel(csound, "srtval", &err));
    EXPECT_EQ(0, err);
}

TEST(ScorePipelineTests, CheckVersionAcceptsCurrentVersion)
{
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> engine(
      csoundCreate(nullptr, nullptr), csoundDestroy);
    CSOUND* csound = engine.get();
    csoundSetOption(csound, "-n -d -m0");
    const char* csd =
      "<CsoundSynthesizer>\n"
      "<CsVersion>\n7.00\nLater 7.00\nAfter 1.00\nBefore 99.00\n</CsVersion>\n"
      "<CsInstruments>\nsr=44100\nksmps=32\nnchnls=1\n</CsInstruments>\n"
      "<CsScore>\ne\n</CsScore>\n</CsoundSynthesizer>\n";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileCSD(csound, csd, 1, 0));
}
} // namespace
