#include "csoundCore.h"
#include "gtest/gtest.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace {

enum class GrowPath { LiveRegistry, PendingOutputs };

void *(*real_calloc)(CSOUND *, size_t) = nullptr;
std::atomic<bool> failure_injected{false};
std::atomic<bool> finished{false};
CSOUND *engine = nullptr;
size_t fail_size = 0;
uint32_t *fail_cap_field = nullptr;
uint32_t fail_cap = 0;

void *failing_calloc(CSOUND *c, size_t size)
{
  if (size == fail_size && fail_cap_field != nullptr &&
      *fail_cap_field == fail_cap && !failure_injected.exchange(true)) {
    c->Calloc = real_calloc;
    c->LongJmp(c, CSOUND_MEMORY);
  }
  return real_calloc(c, size);
}

int run_alloc_failure_case(const char *orc, GrowPath path)
{
  failure_injected = false;
  finished = false;
  engine = csoundCreate(nullptr, nullptr);
  csoundCreateMessageBuffer(engine, 0);
  csoundSetOption(engine, "-n -d -m0 -j2");
  if (csoundCompileOrc(engine, orc, 0) != CSOUND_SUCCESS ||
      csoundStart(engine) != CSOUND_SUCCESS) {
    csoundDestroy(engine);
    engine = nullptr;
    return 2;
  }
  real_calloc = engine->Calloc;
  fail_cap = 64;
  if (path == GrowPath::LiveRegistry) {
    fail_size = 128 * sizeof(INSDS *);
    fail_cap_field = &engine->live_instances_cap;
  }
  else {
    fail_size = 2 * 128 * sizeof(INSTANCE_OUTPUT *);
    fail_cap_field = &engine->pending_output_handles_cap;
  }
  engine->Calloc = failing_calloc;

  std::thread watchdog([] {
    for (int i = 0; i < 250 && !finished.load(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (!finished.load()) {
      std::printf("registry oom watchdog: lock held during cleanup\n");
      std::fflush(stdout);
      std::_Exit(4);
    }
  });

  csoundEventString(engine, "i1 0 0.1", 0);
  int perform_result = 0;
  for (int i = 0; i < 2000; ++i) {
    perform_result = csoundPerformKsmps(engine);
    if (perform_result != 0)
      break;
    if (csoundGetControlChannel(engine, "made", nullptr) == 1)
      break;
    csoundSleep(1);
  }
  engine->Calloc = real_calloc;

  const int32_t try_lock = csoundSpinTryLock(&engine->instance_spinlock);
  std::printf("alloc failure: injected=%d perform=%d try-lock=%d\n",
              failure_injected.load(), perform_result, try_lock);
  std::fflush(stdout);
  if (try_lock != CSOUND_SUCCESS) {
    std::_Exit(5);
  }
  csoundSpinUnLock(&engine->instance_spinlock);
  csoundDestroy(engine);
  finished = true;
  watchdog.join();
  engine = nullptr;
  return try_lock;
}

TEST(RegistryOomTest, LiveInstanceGrowFailureReleasesInstanceLock)
{
  const char *orc = R"(
sr=48000
ksmps=32
nchnls=1
0dbfs=1
instr Voice
endin
instr 1
 refs:Instr[] init 60
 iCount=0
 while iCount<60 do
   refs[iCount] = create(Voice)
   iCount += 1
 od
 chnset 1, "made"
endin
)";
  ASSERT_EQ(CSOUND_SUCCESS, run_alloc_failure_case(orc,
      GrowPath::LiveRegistry));
  EXPECT_TRUE(failure_injected.load());
}

TEST(RegistryOomTest, PendingOutputTablesGrowFailureReleasesInstanceLock)
{
  const char *orc = R"(
sr=48000
ksmps=32
nchnls=1
0dbfs=1
instr Voice
endin
instr 1
 iCount=0
 while iCount<60 do
   h:Instr = schedule(Voice, 10 + iCount*0.01, 0.01)
   iCount += 1
 od
 chnset 1, "made"
endin
)";
  ASSERT_EQ(CSOUND_SUCCESS, run_alloc_failure_case(orc,
      GrowPath::PendingOutputs));
  EXPECT_TRUE(failure_injected.load());
}

}  // namespace
