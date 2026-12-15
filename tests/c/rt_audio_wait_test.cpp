#if defined(CSOUND_TEST_PTHREADS) && !defined(__EMSCRIPTEN__) && !defined(__wasi__)
#define __BUILDING_LIBCSOUND
#include "csoundCore.h"
#include "gtest/gtest.h"

#include <thread>
#include <vector>

namespace {

// API_lock is recursive. Only a different thread can tell if it was released.
bool apiLockFree(CSOUND *csound)
{
  bool free = false;
  std::thread([&] {
    free = csoundLockMutexNoWait(csound->API_lock) == 0;
    if (free)
      csoundUnlockMutex(csound->API_lock);
  }).join();
  return free;
}

class OutputWaitTests : public ::testing::Test {
 protected:
  CSOUND *csound = nullptr;
  std::vector<bool> unlocked;
  // Sleep has no CSOUND argument and runs on the performing thread.
  static inline thread_local OutputWaitTests *performer = nullptr;

  void SetUp() override
  {
    csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    ASSERT_EQ(0, csoundSetOption(csound, "-d -m0 -b48 -B192 -+rtaudio=null"));
    // One millisecond per block. Freeze the clock so a slow CI machine
    // cannot skip the driver's wait, and inspect the lock inside that wait.
    csound->GetRealTime = [](RTCLOCK *) -> cs_double { return 0; };
    performer = this;
    csound->Sleep = [](size_t) {
      performer->unlocked.push_back(apiLockFree(performer->csound));
    };
  }

  void TearDown() override
  {
    if (csound)
      csoundDestroy(csound);
    performer = nullptr;
  }

  void start(const char *options)
  {
    ASSERT_EQ(0, csoundSetOption(csound, options));
    ASSERT_EQ(0, csoundCompileOrc(csound,
        "sr=48000\nksmps=48\nnchnls=1\n0dbfs=1\n", 0));
    ASSERT_EQ(0, csoundStart(csound));
  }
};

TEST_F(OutputWaitTests, DummyDriverReleasesOnlyDuringOutput)
{
  ASSERT_NO_FATAL_FAILURE(start("-iadc -odac"));
  // Check the driver's return before kperf can restore a missing lock.
  auto deliver = csound->spoutran;
  csoundSetHostData(csound, &deliver);
  csound->spoutran = [](CSOUND *cs) {
    auto output = *static_cast<decltype(deliver) *>(csoundGetHostData(cs));
    EXPECT_FALSE(apiLockFree(cs));
    output(cs);
    EXPECT_FALSE(apiLockFree(cs));
  };
  EXPECT_EQ(0, csoundPerformKsmps(csound));
  csound->spoutran = deliver;
  csoundSetHostData(csound, nullptr);
  EXPECT_EQ((std::vector<bool>{false, true}), unlocked);
  EXPECT_TRUE(apiLockFree(csound));
}

TEST_F(OutputWaitTests, DummyDriverStillWaitsWithAnOlderCore)
{
  ASSERT_NO_FATAL_FAILURE(start("-odac"));
  csound->SetOutputWait = nullptr;
  ASSERT_EQ(0, csoundPerformKsmps(csound));
  EXPECT_EQ((std::vector<bool>{false}), unlocked);
}

TEST_F(OutputWaitTests, ParallelOutputKeepsTheLock)
{
  ASSERT_NO_FATAL_FAILURE(start("-odac --num-threads=2"));
  ASSERT_EQ(2, csound->oparms->numThreads);
  ASSERT_EQ(0, csoundPerformKsmps(csound));
  EXPECT_EQ((std::vector<bool>{false}), unlocked);
}

TEST_F(OutputWaitTests, ReplacedPlaybackCallbackKeepsTheLock)
{
  ASSERT_NO_FATAL_FAILURE(start("-odac"));
  // audtran still delivers to the driver that opened the device.
  csoundSetRtplayCallback(csound, [](CSOUND *, const cs_float *, int32_t) {});
  ASSERT_NE(csound->audtran, csound->rtplay_callback);
  ASSERT_EQ(0, csoundPerformKsmps(csound));
  EXPECT_EQ((std::vector<bool>{false}), unlocked);
}

TEST_F(OutputWaitTests, NonDeviceOutputKeepsTheLockEvenWhenCallbacksMatch)
{
  ASSERT_NO_FATAL_FAILURE(start("-onull"));
  // Isolate the device check from the callback identity check.
  auto output = csound->audtran;
  auto playback = csound->rtplay_callback;
  bool called = false;
  csoundSetHostData(csound, &called);
  csound->audtran = csound->rtplay_callback =
      [](CSOUND *cs, const cs_float *, int32_t) {
        *static_cast<bool *>(csoundGetHostData(cs)) = true;
        EXPECT_EQ(0, cs->SetOutputWait(cs, 1));
      };
  EXPECT_EQ(0, csoundPerformKsmps(csound));
  EXPECT_TRUE(called);
  csound->audtran = output;
  csound->rtplay_callback = playback;
  csoundSetHostData(csound, nullptr);
}

#ifdef CSOUND_TEST_ALSA
extern "C" void csound_test_alsa_install_output(CSOUND *);

TEST_F(OutputWaitTests, AlsaPcmWriteReleasesAndReacquiresTheLock)
{
  csound_test_alsa_install_output(csound);
  auto alsaOutput = csound->rtplay_callback;
  ASSERT_NO_FATAL_FAILURE(start("-+rtaudio=host -odac:null"));
  ASSERT_EQ(alsaOutput, csound->audtran);
  // The null PCM accepts writes immediately. Observe both sides of the
  // driver's wait directly instead of racing it from a polling thread.
  struct Probe {
    decltype(CSOUND::SetOutputWait) original;
    std::vector<int32_t> transitions;
  } probe{csound->SetOutputWait, {}};
  csoundSetHostData(csound, &probe);
  csound->SetOutputWait = [](CSOUND *cs, int32_t waiting) -> int32_t {
    auto &p = *static_cast<Probe *>(csoundGetHostData(cs));
    p.transitions.push_back(waiting);
    EXPECT_EQ(waiting == 0, apiLockFree(cs));
    int32_t result = p.original(cs, waiting);
    EXPECT_EQ(1, result);
    EXPECT_EQ(waiting != 0, apiLockFree(cs));
    return result;
  };
  EXPECT_EQ(0, csoundPerformKsmps(csound));
  csound->SetOutputWait = probe.original;
  csoundSetHostData(csound, nullptr);
  EXPECT_EQ((std::vector<int32_t>{1, 0}), probe.transitions);
}
#endif
} // namespace
#endif
