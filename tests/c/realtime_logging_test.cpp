#if defined(CSOUND_TEST_PTHREADS) && !defined(__EMSCRIPTEN__) && !defined(__wasi__)
#define __BUILDING_LIBCSOUND
#include "csoundCore.h"
#include "gtest/gtest.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
class RealtimeLoggingTests : public ::testing::Test {
 protected:
  CSOUND *csound = nullptr;
  std::mutex gateMutex, messagesMutex;
  std::condition_variable gateChanged;
  bool entered = false, released = false;
  std::atomic<bool> logFromCallback{false};
  std::atomic<long> droppedFromCallback{0};
  std::vector<std::string> messages;

  // Runs in csoundReset, once the worker has exited and before the queue stops.
  static CSOUND *joining;
  static std::function<void()> afterWorkerExit;
  static uintptr_t joinThread(void *thread)
  {
    const bool worker = thread == joining->event_insert_thread;
    const uintptr_t result = csoundJoinThread(thread);
    if (worker) afterWorkerExit();
    return result;
  }
  void onWorkerExit(std::function<void()> action)
  {
    joining = csound;
    afterWorkerExit = std::move(action);
    csound->JoinThread = joinThread;
  }

  static RealtimeLoggingTests &host(CSOUND *cs)
  { return *static_cast<RealtimeLoggingTests *>(csoundGetHostData(cs)); }
  static int32_t holdInit(CSOUND *cs, void *)
  {
    auto &self = host(cs);
    std::unique_lock<std::mutex> lock(self.gateMutex);
    self.entered = true;
    self.gateChanged.notify_all();
    return self.gateChanged.wait_for(lock, std::chrono::seconds(10),
                                    [&self] { return self.released; }) ? 0 : -1;
  }
  static void message(CSOUND *cs, int32_t, const char *str)
  {
    auto &self = host(cs);
    if (std::string(str).find("queue-test ") == 0) {
      {
        std::lock_guard<std::mutex> lock(self.messagesMutex);
        self.messages.emplace_back(str);
      }
      if (self.logFromCallback.exchange(false)) {
        long before = ATOMIC_GET(cs->message_string_queue_dropped);
        csoundMessage(cs, "queue-test reentrant 1\n");
        csoundMessage(cs, "queue-test reentrant 2\n");
        self.droppedFromCallback =
          ATOMIC_GET(cs->message_string_queue_dropped) - before;
      }
    }
  }
  void SetUp() override
  {
#if !CSOUND_SPINLOCK_AVAILABLE || \
    (!defined(MSVC) && !defined(HAVE_ATOMIC_BUILTIN))
    GTEST_SKIP() << "Realtime mode requires native atomics and a spinlock backend";
#endif
    csound = csoundCreate(this, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundSetMessageStringCallback(csound, message);
    ASSERT_EQ(csoundSetOption(csound, "-n -d --daemon --realtime"), 0);
    ASSERT_EQ(csoundAppendOpcode(csound, "test_queue_wait", sizeof(OPDS), 0,
                                "", "", holdInit, nullptr, nullptr), 0);
    ASSERT_EQ(csoundCompileOrc(csound, R"(
      sr = 48000
      ksmps = 16
      nchnls = 1
      0dbfs = 1
      instr 9
        test_queue_wait
      endin
    )", 0), 0);
    ASSERT_EQ(csoundStart(csound), 0);
    csoundEventString(csound, "i9 0 0", 0);
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
    std::unique_lock<std::mutex> lock(gateMutex);
    ASSERT_TRUE(gateChanged.wait_for(lock, std::chrono::seconds(5),
                                    [this] { return entered; }));
  }
  void release()
  {
    std::lock_guard<std::mutex> lock(gateMutex);
    released = true;
    gateChanged.notify_all();
  }
  void TearDown() override
  {
    release();
    if (csound != nullptr) csoundDestroy(csound);
  }
  bool drain()
  {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (alloc_queue_has_pending(csound)) {
      if (std::chrono::steady_clock::now() > deadline) return false;
      csoundSleep(1);
    }
    return true;
  }
};

CSOUND *RealtimeLoggingTests::joining = nullptr;
std::function<void()> RealtimeLoggingTests::afterWorkerExit;

TEST_F(RealtimeLoggingTests, PendingInitDoesNotPrintPollingSegments)
{
  // The worker stays inside holdInit while performance polls the score end.
  // Those control cycles are not score boundaries and must not fill the log.
  csound->oparms->daemon = 0;
  csound->evt.opcod = 'e';
  csound->cyclesRemaining = 0;
  csound->musmonStatics.segamps = 1;
  csound->musmonStatics.sormsg = 1;
  const long queued = csound->message_string_queue_items;
  const long dropped = ATOMIC_GET(csound->message_string_queue_dropped);
  csound->maxamp[0] = FL(0.75);
  csound->rngflg = 1;
  csound->rngcnt[0] = 2;
  for (int cycle = 0; cycle < 128; ++cycle)
    ASSERT_EQ(csoundPerformKsmps(csound), 0);
  EXPECT_EQ(csound->message_string_queue_items, queued);
  EXPECT_EQ(ATOMIC_GET(csound->message_string_queue_dropped), dropped);
  EXPECT_EQ(csound->smaxamp[0], FL(0.75));
  EXPECT_EQ(csound->musmonStatics.srngcnt[0], 2);
}

TEST_F(RealtimeLoggingTests, RealScoreBoundaryStillPrintsAmplitude)
{
  csound->oparms->daemon = 0;
  csound->evt.opcod = 'e';
  csound->cyclesRemaining = 1;
  csound->musmonStatics.segamps = 1;
  const long queued = csound->message_string_queue_items;
  const long wp = csound->message_string_queue_wp;
  csound->maxamp[0] = FL(0.5);
  ASSERT_EQ(csoundPerformKsmps(csound), 0);
  EXPECT_GT(csound->message_string_queue_items, queued);
  EXPECT_EQ(csound->message_string_queue->messages[wp].str[0], 'B');
  EXPECT_EQ(csound->smaxamp[0], FL(0.5));
}

TEST_F(RealtimeLoggingTests, FullLogQueueDoesNotOverwriteOrReplayMessages)
{
  for (int i = 0; i < 128; ++i) csoundMessage(csound, "queue-test %d\n", i);
  release();
  ASSERT_TRUE(drain());
  csoundReset(csound); // Join and flush the worker before checking its output.
  std::lock_guard<std::mutex> lock(messagesMutex);
  ASSERT_FALSE(messages.empty());
  EXPECT_LE(messages.size(), 64u);
  std::sort(messages.begin(), messages.end());
  EXPECT_EQ(std::adjacent_find(messages.begin(), messages.end()), messages.end());
}

TEST_F(RealtimeLoggingTests, ConcurrentLogWritersPublishWholeMessages)
{
  std::vector<std::thread> writers;
  for (int writer = 0; writer < 4; ++writer)
    writers.emplace_back([this, writer] {
      for (int i = 0; i < 32; ++i)
        csoundMessage(csound, "queue-test %d:%d:%d\n", writer, i, writer * 32 + i);
    });
  for (auto &writer : writers) writer.join();
  release();
  ASSERT_TRUE(drain());
  csoundReset(csound);
  std::lock_guard<std::mutex> lock(messagesMutex);
  ASSERT_FALSE(messages.empty());
  EXPECT_LE(messages.size(), 64u);
  for (const auto &line : messages) {
    int writer = -1, index = -1, combined = -1;
    ASSERT_EQ(std::sscanf(line.c_str(), "queue-test %d:%d:%d", &writer, &index, &combined), 3);
    EXPECT_EQ(combined, writer * 32 + index);
  }
  std::sort(messages.begin(), messages.end());
  EXPECT_EQ(std::adjacent_find(messages.begin(), messages.end()), messages.end());
}

TEST_F(RealtimeLoggingTests, NothingIsDroppedWhileTheQueueHasRoom)
{
  // The worker prints while these write. Each waits for room first, so a
  // message can only be lost because of what the other threads are doing.
  constexpr int writers = 4, count = 1500;
  release();
  ASSERT_TRUE(drain());
  std::vector<std::thread> threads;
  std::atomic<bool> stuck{false};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  for (int writer = 0; writer < writers; ++writer)
    threads.emplace_back([this, writer, deadline, &stuck] {
      for (int i = 0; i < count && !stuck; ++i) {
        while (ATOMIC_GET(csound->message_string_queue_items) >
               MAX_MESSAGE_QUEUE / 2) {
          if (std::chrono::steady_clock::now() > deadline) {
            stuck = true;
            return;
          }
          std::this_thread::yield();
        }
        csoundMessage(csound, "queue-test %d:%d\n", writer, i);
      }
    });
  for (auto &thread : threads) thread.join();
  EXPECT_FALSE(stuck);
  EXPECT_EQ(ATOMIC_GET(csound->message_string_queue_dropped), 0);
  csoundReset(csound);
  std::lock_guard<std::mutex> lock(messagesMutex);
  EXPECT_EQ(messages.size(), static_cast<size_t>(writers * count));
  int next[writers] = {0};
  for (const auto &line : messages) {
    int writer = -1, index = -1;
    ASSERT_EQ(std::sscanf(line.c_str(), "queue-test %d:%d", &writer, &index), 2);
    ASSERT_TRUE(writer >= 0 && writer < writers);
    ASSERT_EQ(index, next[writer]++) << "writer " << writer;
  }
}

TEST_F(RealtimeLoggingTests, WholeMessagesArriveWhileTheQueueOverflows)
{
  // Nobody waits for room here, so slots are reused as soon as they are free.
  constexpr int writers = 4, count = 5000;
  release();
  ASSERT_TRUE(drain());
  std::vector<std::thread> threads;
  for (int writer = 0; writer < writers; ++writer)
    threads.emplace_back([this, writer] {
      for (int i = 0; i < count; ++i) {
        const std::string text(100 + i % 700, static_cast<char>('a' + writer));
        csoundMessage(csound, "queue-test %d:%d:%s\n", writer, i, text.c_str());
      }
    });
  for (auto &thread : threads) thread.join();
  const long dropped = ATOMIC_GET(csound->message_string_queue_dropped);
  csoundReset(csound);
  std::lock_guard<std::mutex> lock(messagesMutex);
  EXPECT_EQ(static_cast<long>(messages.size()) + dropped, writers * count);
  int last[writers] = {-1, -1, -1, -1};
  for (const auto &line : messages) {
    int writer = -1, index = -1, start = 0;
    ASSERT_EQ(std::sscanf(line.c_str(), "queue-test %d:%d:%n", &writer, &index, &start), 2);
    ASSERT_TRUE(writer >= 0 && writer < writers);
    ASSERT_GT(index, last[writer]);
    last[writer] = index;
    ASSERT_EQ(line.substr(start),
              std::string(100 + index % 700, static_cast<char>('a' + writer)) + "\n");
  }
}

TEST_F(RealtimeLoggingTests, CallbackMessagesDuringTheFinalDrainArePrinted)
{
  csoundMessage(csound, "queue-test final\n");
  logFromCallback = true;
  std::thread stop([this] { csoundReset(csound); });
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (ATOMIC_GET(csound->event_insert_loop) &&
         std::chrono::steady_clock::now() < deadline)
    csoundSleep(1);
  EXPECT_EQ(ATOMIC_GET(csound->event_insert_loop), 0);
  release();
  stop.join();
  ASSERT_EQ(messages.size(), 3u);
  EXPECT_EQ(messages[0], "queue-test final\n");
  EXPECT_EQ(messages[1], "queue-test reentrant 1\n");
  EXPECT_EQ(messages[2], "queue-test reentrant 2\n");
  EXPECT_EQ(droppedFromCallback, 0);
}

TEST_F(RealtimeLoggingTests, MessagesAfterTheWorkerStopsArePrinted)
{
  release();
  ASSERT_TRUE(drain());
  onWorkerExit([this] {
    csoundMessage(csound, "queue-test late 1\n");
    csoundMessage(csound, "queue-test late 2\n");
    std::lock_guard<std::mutex> lock(messagesMutex);
    EXPECT_TRUE(messages.empty());
    EXPECT_EQ(ATOMIC_GET(csound->message_string_queue_dropped), 0);
  });
  csoundReset(csound);
  ASSERT_EQ(messages.size(), 2u);
  EXPECT_EQ(messages[0], "queue-test late 1\n");
  EXPECT_EQ(messages[1], "queue-test late 2\n");
}

TEST_F(RealtimeLoggingTests, StopWaitsForAMessageBeingCopied)
{
  const long wp = csound->message_string_queue_wp;
  message_string_queue_t *queue = csound->message_string_queue;
  csoundMessage(csound, "queue-test first\n");
  csoundMessage(csound, "queue-test second\n");
  // Stand in for a producer that is preempted halfway through the first.
  ATOMIC_INCR(csound->message_string_queue_lock);
  ATOMIC_SET(queue->published[wp], 0);
  std::atomic<bool> workerExited{false};
  onWorkerExit([&workerExited] { workerExited = true; });
  std::thread stop([this] { csoundReset(csound); });
  release();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!workerExited && std::chrono::steady_clock::now() < deadline)
    csoundSleep(1);
  EXPECT_TRUE(workerExited);
  csoundSleep(20);  // only the producer can be holding cleanup back now
  {
    std::lock_guard<std::mutex> lock(messagesMutex);
    EXPECT_TRUE(messages.empty());
  }
  ATOMIC_SET(queue->published[wp], 1);
  ATOMIC_DECR(csound->message_string_queue_lock);
  stop.join();
  ASSERT_EQ(messages.size(), 2u);
  EXPECT_EQ(messages[0], "queue-test first\n");
  EXPECT_EQ(messages[1], "queue-test second\n");
}

TEST(MessageFormattingTests, RealtimePreservesTheHostMessageCallback)
{
#if !CSOUND_SPINLOCK_AVAILABLE || \
    (!defined(MSVC) && !defined(HAVE_ATOMIC_BUILTIN))
  GTEST_SKIP() << "Realtime mode requires native atomics and a spinlock backend";
#endif
  struct Capture {
    std::mutex mutex;
    std::string text;
  } capture;
  CSOUND *csound = csoundCreate(&capture, nullptr);
  ASSERT_NE(csound, nullptr);
  csoundSetMessageCallback(csound,
      [](CSOUND *cs, int32_t, const char *format, va_list args) {
        char buffer[1024];
        std::vsnprintf(buffer, sizeof(buffer), format, args);
        auto &state = *static_cast<Capture *>(csoundGetHostData(cs));
        std::lock_guard<std::mutex> lock(state.mutex);
        state.text += buffer;
      });
  ASSERT_EQ(csoundSetOption(csound, "-n -d --realtime"), 0);
  ASSERT_EQ(csoundCompileOrc(csound, "instr 1\nendin", 0), 0);
  ASSERT_EQ(csoundStart(csound), 0);
  // The queued strings are already formatted. Percent signs must stay literal.
  csoundMessage(csound, "callback columns:");
  csoundMessage(csound, "\t%d%%", 25);
  csoundMessage(csound, "\t%d%%\n", 50);
  csoundDestroy(csound); // Join and drain before reading the captured output.
  EXPECT_NE(capture.text.find("callback columns:\t25%\t50%\n"), std::string::npos);
}

TEST(MessageFormattingTests, ConcurrentStringCallbacksKeepTheirOwnText)
{
  struct Capture {
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false, released = false;
    std::string first, second;
  } capture;
  CSOUND *csound = csoundCreate(&capture, nullptr);
  ASSERT_NE(csound, nullptr);
  csoundSetMessageStringCallback(csound, [](CSOUND *cs, int32_t, const char *str) {
    auto &state = *static_cast<Capture *>(csoundGetHostData(cs));
    const std::string entry(str);
    if (entry == "queue-format first") {
      std::unique_lock<std::mutex> lock(state.mutex);
      state.entered = true;
      state.changed.notify_all();
      state.changed.wait_for(lock, std::chrono::seconds(5),
                             [&state] { return state.released; });
      state.first = str;
    }
    else if (entry == "queue-format second") {
      state.second = str;
    }
  });
  std::thread first([csound] { csoundMessage(csound, "queue-format first"); });
  bool entered;
  {
    std::unique_lock<std::mutex> lock(capture.mutex);
    entered = capture.changed.wait_for(lock, std::chrono::seconds(5),
                                      [&capture] { return capture.entered; });
  }
  if (entered) csoundMessage(csound, "queue-format second");
  {
    std::lock_guard<std::mutex> lock(capture.mutex);
    capture.released = true;
    capture.changed.notify_all();
  }
  first.join();
  EXPECT_TRUE(entered);
  EXPECT_EQ(capture.first, "queue-format first");
  EXPECT_EQ(capture.second, "queue-format second");
  csoundDestroy(csound);
}
} // namespace

#endif
