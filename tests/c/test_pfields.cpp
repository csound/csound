/*
 * File:   test_pfields.cpp
 * Author: vlazzarini
 *
 * Created on May 10 25
 */

#include <stdio.h>
#include <stdlib.h>
#include <chrono>
#include <vector>
#include "gtest/gtest.h"

#define __BUILDING_LIBCSOUND
#include "csoundCore.h"

class PfieldTests : public ::testing::Test {
public:
    PfieldTests ()
    {
    }

    virtual ~PfieldTests ()
    {
    }

    virtual void SetUp ()
    {
        csound = csoundCreate (NULL,NULL);
        csoundSetOption(csound, "-odac");
    }

    virtual void TearDown ()
    {
        csoundDestroy (csound);
        csound = nullptr;
    }

    CSOUND* csound {nullptr};
};

std::string *long_event(int32_t pcnt, const char* type) {
  int i;
  std::string *event = new std::string(type);
  event->append(" 1 0 0 2");
  for(i = 0; i < pcnt-4; i++)
    event->append(" 1");
  return event;
}

const char *orc = "0dbfs = 1\n"
        "instr 1 \n"
        "ipfields[] passign 1\n"
        "printarray ipfields \n"
        "endin \n";
  
TEST_F (PfieldTests, testScoreStringEvent)
{
  std::string *sco = long_event(4050, "i");
  csoundEventString(csound, sco->c_str(), 0);
  int32_t result = csoundCompileOrc(csound,orc, 0);
  ASSERT_TRUE (result == 0);
  result = csoundStart(csound);
  ASSERT_TRUE (result == 0);
  result = csoundPerformKsmps(csound);
  ASSERT_TRUE (result != 0);
  delete sco;
}

TEST_F (PfieldTests, testRTStringEvent)
{
  std::string *sco = long_event(4050, "i");
  int32_t result = csoundCompileOrc(csound,orc, 0);
  ASSERT_TRUE (result == 0);
  result = csoundStart(csound);
  csoundEventString(csound, sco->c_str(), 0);
  ASSERT_TRUE (result == 0);
  result = csoundPerformKsmps(csound);
  ASSERT_TRUE (result == 0);
  delete sco;
}

TEST_F (PfieldTests, testScoreFTStringEvent)
{
  std::string *sco = long_event(4050, "f");
  int32_t result = csoundCompileOrc(csound,orc, 0);
  ASSERT_TRUE (result == 0);
  result = csoundStart(csound);
  csoundEventString(csound, sco->c_str(), 0);
  ASSERT_TRUE (result == 0);
  result = csoundPerformKsmps(csound);
  ASSERT_TRUE (result == 0);
  delete sco;
}

TEST_F (PfieldTests, testScoreEvent)
{
  cs_float pfields[4050] = {0};
  pfields[0] = 1.0;
  pfields[3] = 1.0;
  int32_t result = csoundCompileOrc(csound,orc, 0);
  ASSERT_TRUE (result == 0);
  result = csoundStart(csound);
  csoundEvent(csound, 0, pfields, 4050, 0);
  ASSERT_TRUE (result == 0);
  result = csoundPerformKsmps(csound);
  ASSERT_TRUE (result == 0);
}
const char *orc1 = "0dbfs = 1\n"
        "alwayson \"Ins\", 2, 3, 4, 5 \n"
        "instr Ins \n"
        "ipfields[] passign 1\n"
        "printarray ipfields \n"
        "endin \n";


TEST_F (PfieldTests, testAlwaysOn)
{
  int32_t result = csoundCompileOrc(csound,orc1, 0);
  ASSERT_TRUE (result == 0);
  result = csoundStart(csound);
  ASSERT_TRUE (result == 0);
  result = csoundPerformKsmps(csound);
  ASSERT_TRUE (result == 0);
}

static void checkStrgetDuringReinit(CSOUND *csound, bool realtime,
                                     bool afterStart)
{
  csoundCreateMessageBuffer(csound, 0);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), 0);
  if (realtime || afterStart)
    ASSERT_EQ(csoundSetOption(csound, "--daemon"), 0);
  if (realtime) {
#if !CSOUND_SPINLOCK_AVAILABLE || (!defined(MSVC) && !defined(HAVE_ATOMIC_BUILTIN))
    GTEST_SKIP() << "Realtime mode requires native spinlocks and atomics";
#endif
    ASSERT_EQ(csoundSetOption(csound, "--realtime"), 0);
  }
  ASSERT_EQ(csoundCompileOrc(csound, R"(
    sr = 1000
    ksmps = 10
    nchnls = 1
    instr 1
      kOnce init 0
      igoto done
      if kOnce == 0 then
        kOnce = 1
        reinit readString
      endif
      kgoto done
    readString:
      SText strget p5
      chnset SText, "reinit"
      SIndexed pindex 6
      chnset SIndexed, "indexed"
      rireturn
    done:
    endin
  )", 0), 0);
  // Only p5 is a direct operand. pindex still needs the original p6.
  const char *event = "i 1 0 .1 \"first\" \"after init\" \"past pmax\"\n"
                      "i 1 1 .1 \"next\" \"other\" \"wrong note\"";
  if (!afterStart)
    csoundEventString(csound, event, 0);
  ASSERT_EQ(csoundStart(csound), 0);
  // A line event sent after start loses its queue storage before reinit.
  if (afterStart)
    csoundEventString(csound, event, 0);

  // Drain the worker queue after note init and again after reinit.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  for (int i = 0; i < 2; ++i) {
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    while (realtime && alloc_queue_has_pending(csound)) {
      ASSERT_LT(std::chrono::steady_clock::now(), deadline);
      csoundSleep(1);
    }
  }
  EXPECT_EQ(csound->inerrcnt, 0);
  EXPECT_EQ(csoundErrCnt(csound), 0);
  const int size = csoundGetChannelDatasize(csound, "reinit");
  ASSERT_GT(size, 0);
  std::vector<char> text(size);
  csoundGetStringChannel(csound, "reinit", text.data());
  EXPECT_STREQ(text.data(), "after init");
  const int indexedSize = csoundGetChannelDatasize(csound, "indexed");
  ASSERT_GT(indexedSize, 0);
  text.resize(indexedSize);
  csoundGetStringChannel(csound, "indexed", text.data());
  EXPECT_STREQ(text.data(), "past pmax");
}

TEST_F(PfieldTests, StrgetReadsSecondStringDuringReinit)
{
  checkStrgetDuringReinit(csound, false, false);
}

TEST_F(PfieldTests, StrgetReadsSecondStringDuringRealtimeReinit)
{
  checkStrgetDuringReinit(csound, true, false);
}

TEST_F(PfieldTests, StrgetAfterStartDuringReinit)
{
  checkStrgetDuringReinit(csound, false, true);
}

TEST_F(PfieldTests, StrgetAfterStartDuringRealtimeReinit)
{
  checkStrgetDuringReinit(csound, true, true);
}
