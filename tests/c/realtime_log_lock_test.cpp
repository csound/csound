#ifndef __BUILDING_LIBCSOUND
#define __BUILDING_LIBCSOUND
#endif
#include "csoundCore.h"
#include "gtest/gtest.h"
#include <cstdio>
#include <string>
#include <vector>

extern "C" {
void csound_test_realtime_locks_begin(void);
void csound_test_realtime_after_log_format(void (*)(void *), void *);
void csound_test_realtime_locks_end(int32_t *, int32_t *, int32_t *);
void csound_test_realtime_before_log_lock(void (*)(void *), void *);
void csound_test_realtime_on_log_wait(void (*)(void *), void *);
int32_t csound_test_realtime_log_dequeue(CSOUND *, unsigned long *,
                                        message_string_t *);
}

namespace {
class RealtimeLogLockTests : public ::testing::Test {
 protected:
  CSOUND *csound = nullptr;
  std::vector<std::string> messages;
  std::vector<int32_t> attributes;
  bool reenterOnReport = false;

  void SetUp() override
  {
    csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundSetMessageStringCallback(csound, [](CSOUND *, int32_t, const char *) {});
  }
  void TearDown() override
  {
    csound_test_realtime_before_log_lock(nullptr, nullptr);
    csound_test_realtime_on_log_wait(nullptr, nullptr);
    if (csound != nullptr) {
      realtime_message_queue_stop(csound);
      csoundDestroy(csound);
    }
  }
  void expectNoPlatformLocks()
  {
    int32_t locks, tries, unlocks;
    csound_test_realtime_locks_end(&locks, &tries, &unlocks);
    EXPECT_EQ(locks, 0);
    EXPECT_EQ(tries, 0);
    EXPECT_EQ(unlocks, 0);
  }
  static void recordMessage(CSOUND *cs, int32_t attr, const char *message)
  {
    auto &test = *static_cast<RealtimeLogLockTests *>(csoundGetHostData(cs));
    test.messages.emplace_back(message);
    test.attributes.push_back(attr);
    if (test.reenterOnReport) {
      test.reenterOnReport = false;
      EXPECT_EQ(cs->message_string_queue, nullptr);
      csoundMessage(cs, "message from restored callback\n");
      realtime_message_queue_stop(cs);
    }
  }
  void captureMessages(bool useStringCallback = true)
  {
    csoundSetHostData(csound, this);
    if (useStringCallback) {
      csoundSetMessageStringCallback(csound, recordMessage);
    } else {
      csound->csoundMessageStringCallback = nullptr;
      csoundSetMessageCallback(csound,
          [](CSOUND *cs, int32_t attr, const char *format, va_list args) {
        char message[MAX_MESSAGE_STR];
        vsnprintf(message, sizeof(message), format, args);
        recordMessage(cs, attr, message);
      });
    }
  }
  void dropMessageWhileClosed()
  {
    ATOMIC_SET(csound->message_string_queue_lock, -1);
    csoundMessage(csound, "late log message\n");
    ATOMIC_SET(csound->message_string_queue_lock, 0);
  }
};

TEST_F(RealtimeLogLockTests, StopDoesNotReportWhenNoMessagesWereDropped)
{
  captureMessages();
  csound->oparms_.msglevel = CS_WARNMSG;
  ASSERT_EQ(realtime_message_queue_start(csound), CSOUND_SUCCESS);
  realtime_message_queue_stop(csound);
  EXPECT_TRUE(messages.empty());
}

TEST_F(RealtimeLogLockTests, StopReportsFullAndClosedDropsOnce)
{
  captureMessages();
  csound->oparms_.msglevel = CS_WARNMSG;
  ASSERT_EQ(realtime_message_queue_start(csound), CSOUND_SUCCESS);
  for (int i = 0; i < MAX_MESSAGE_QUEUE + 3; ++i)
    csoundMessage(csound, "queued log message\n");
  dropMessageWhileClosed();
  dropMessageWhileClosed();
  EXPECT_TRUE(messages.empty());
  EXPECT_EQ(ATOMIC_GET(csound->message_string_queue_dropped), 5);
  realtime_message_queue_stop(csound);
  // What was queued comes first, then the report.
  ASSERT_EQ(messages.size(), MAX_MESSAGE_QUEUE + 1u);
  EXPECT_EQ(messages.front(), "queued log message\n");
  EXPECT_EQ(messages.back(), "5 realtime messages dropped\n");
  EXPECT_EQ(attributes.back(), CSOUNDMSG_WARNING);
  realtime_message_queue_stop(csound);
  EXPECT_EQ(messages.size(), MAX_MESSAGE_QUEUE + 1u);
}

TEST_F(RealtimeLogLockTests, StopPrintsWhatTheWorkerLeft)
{
  for (bool useStringCallback : {true, false}) {
    SCOPED_TRACE(useStringCallback);
    captureMessages(useStringCallback);
    messages.clear();
    attributes.clear();
    csound->oparms_.msglevel = 1;
    ASSERT_EQ(realtime_message_queue_start(csound), CSOUND_SUCCESS);
    unsigned long rp = 0;
    message_string_t message;
    // Leave messages on both sides of the end of the ring.
    for (int i = 0; i < MAX_MESSAGE_QUEUE - 2; ++i) {
      csoundMessage(csound, "printed by the worker\n");
      ASSERT_EQ(csound_test_realtime_log_dequeue(csound, &rp, &message), 1);
    }
    for (int i = 0; i < 5; ++i)
      csoundMessageS(csound, CSOUNDMSG_REALTIME, "100%% late %d\n", i);
    EXPECT_TRUE(messages.empty());
    realtime_message_queue_stop(csound);
    ASSERT_EQ(messages.size(), 5u);
    for (int i = 0; i < 5; ++i) {
      EXPECT_EQ(messages[i], "100% late " + std::to_string(i) + "\n");
      EXPECT_EQ(attributes[i], CSOUNDMSG_REALTIME);
    }
  }
}

TEST_F(RealtimeLogLockTests, DropReportHonorsWarningMessageLevel)
{
  captureMessages();
  csound->oparms_.msglevel = 1;
  ASSERT_EQ(realtime_message_queue_start(csound), CSOUND_SUCCESS);
  dropMessageWhileClosed();
  realtime_message_queue_stop(csound);
  EXPECT_EQ(ATOMIC_GET(csound->message_string_queue_dropped), 1);
  EXPECT_TRUE(messages.empty());
}

TEST_F(RealtimeLogLockTests, RestoredCallbacksCanLogAndStopAgain)
{
  for (bool useStringCallback : {true, false}) {
    SCOPED_TRACE(useStringCallback);
    captureMessages(useStringCallback);
    csound->oparms_.msglevel = CS_WARNMSG;
    messages.clear();
    attributes.clear();
    auto stringCallback = csound->csoundMessageStringCallback;
    auto callback = csound->csoundMessageCallback_;
    ASSERT_EQ(realtime_message_queue_start(csound), CSOUND_SUCCESS);
    dropMessageWhileClosed();
    reenterOnReport = true;
    realtime_message_queue_stop(csound);
    ASSERT_EQ(messages.size(), 2u);
    EXPECT_EQ(messages[0], "1 realtime messages dropped\n");
    EXPECT_EQ(attributes[0], CSOUNDMSG_WARNING);
    EXPECT_EQ(messages[1], "message from restored callback\n");
    EXPECT_EQ(csound->csoundMessageStringCallback, stringCallback);
    EXPECT_EQ(csound->csoundMessageCallback_, callback);
  }
}

TEST_F(RealtimeLogLockTests, LogPublicationAvoidsPlatformLocks)
{
  csound->oparms_.msglevel = 1;
  ASSERT_EQ(realtime_message_queue_start(csound), CSOUND_SUCCESS);
  csound_test_realtime_locks_begin();
  csoundMessage(csound, "queued log message\n");
  expectNoPlatformLocks();
  EXPECT_EQ(csound->message_string_queue_items, 1);
  EXPECT_EQ(ATOMIC_GET(csound->message_string_queue_dropped), 0);
}

TEST_F(RealtimeLogLockTests, OtherProducersDoNotCauseDrops)
{
  // Another producer gets in just before each of the three updates this one
  // makes: to the producer count, the number of messages and the write
  // position. Each update has to fail once and be tried again.
  struct OtherProducers {
    CSOUND *csound;
    int updates = 0;
    static void beforeUpdate(void *data)
    {
      auto &self = *static_cast<OtherProducers *>(data);
      switch (++self.updates) {
      case 1:
        ATOMIC_INCR(self.csound->message_string_queue_lock);
        break;
      case 3:
        csoundMessage(self.csound, "first log message\n");
        break;
      case 5:
        csoundMessage(self.csound, "second log message\n");
        break;
      }
      csound_test_realtime_before_log_lock(beforeUpdate, data);
    }
  } others{csound};
  csound->oparms_.msglevel = 1;
  ASSERT_EQ(realtime_message_queue_start(csound), CSOUND_SUCCESS);
  csound_test_realtime_before_log_lock(OtherProducers::beforeUpdate, &others);
  csound_test_realtime_locks_begin();
  csoundMessage(csound, "third log message\n");
  expectNoPlatformLocks();
  csound_test_realtime_before_log_lock(nullptr, nullptr);
  EXPECT_EQ(others.updates, 6);
  EXPECT_EQ(ATOMIC_GET(csound->message_string_queue_dropped), 0);
  EXPECT_EQ(csound->message_string_queue_items, 3);
  EXPECT_EQ(ATOMIC_GET(csound->message_string_queue_lock), 1);
  ATOMIC_SET(csound->message_string_queue_lock, 0);
  const auto *queued = csound->message_string_queue->messages;
  EXPECT_STREQ(queued[0].str, "first log message\n");
  EXPECT_STREQ(queued[1].str, "second log message\n");
  EXPECT_STREQ(queued[2].str, "third log message\n");
}

TEST_F(RealtimeLogLockTests, QueueBeingReplacedDropsWithoutWaiting)
{
  csound->oparms_.msglevel = 1;
  ASSERT_EQ(realtime_message_queue_start(csound), CSOUND_SUCCESS);
  ATOMIC_SET(csound->message_string_queue_lock, -1);
  csound_test_realtime_locks_begin();
  csoundMessage(csound, "late log message\n");
  expectNoPlatformLocks();
  EXPECT_EQ(csound->message_string_queue_items, 0);
  EXPECT_EQ(ATOMIC_GET(csound->message_string_queue_dropped), 1);
  EXPECT_EQ(ATOMIC_GET(csound->message_string_queue_lock), -1);
  ATOMIC_SET(csound->message_string_queue_lock, 0);
}

TEST_F(RealtimeLogLockTests, CallbackSelectedBeforeStopCanRunAfterStop)
{
  csound->oparms_.msglevel = 1;
  ASSERT_EQ(realtime_message_queue_start(csound), CSOUND_SUCCESS);
  auto enqueue = csound->csoundMessageStringCallback;
  realtime_message_queue_stop(csound);
  ASSERT_EQ(csound->message_string_queue, nullptr);
  csound_test_realtime_locks_begin();
  enqueue(csound, 0, "late log message\n");
  expectNoPlatformLocks();
  EXPECT_EQ(ATOMIC_GET(csound->message_string_queue_dropped), 1);
}

TEST_F(RealtimeLogLockTests, StopBeforePublicationDropsPendingMessage)
{
  csound->oparms_.msglevel = 1;
  ASSERT_EQ(realtime_message_queue_start(csound), CSOUND_SUCCESS);
  auto enqueue = csound->csoundMessageStringCallback;
  // Stop at the CAS boundary, after the callback has entered but before
  // it can acquire the queue. The hook runs once, including nested calls.
  csound_test_realtime_before_log_lock([](void *data) {
    realtime_message_queue_stop(static_cast<CSOUND *>(data));
  }, csound);
  enqueue(csound, 0, "interrupted log message\n");
  EXPECT_EQ(csound->message_string_queue, nullptr);
  EXPECT_EQ(ATOMIC_GET(csound->message_string_queue_dropped), 1);
}

TEST_F(RealtimeLogLockTests, StopYieldsWhileAProducerIsInTheQueue)
{
  struct WaitingProducer {
    CSOUND *csound;
    int waits = 0;
  } producer{csound};
  csound->oparms_.msglevel = 1;
  ASSERT_EQ(realtime_message_queue_start(csound), CSOUND_SUCCESS);
  ATOMIC_SET(csound->message_string_queue_lock, 1);
  csound_test_realtime_on_log_wait([](void *data) {
    auto &producer = *static_cast<WaitingProducer *>(data);
    ++producer.waits;
    EXPECT_NE(producer.csound->message_string_queue, nullptr);
    ATOMIC_SET(producer.csound->message_string_queue_lock, 0);
  }, &producer);
  realtime_message_queue_stop(csound);
  EXPECT_EQ(producer.waits, 1);
  EXPECT_EQ(csound->message_string_queue, nullptr);
}

TEST_F(RealtimeLogLockTests, MessageBeingCopiedHoldsBackLaterOnes)
{
  csound->oparms_.msglevel = 1;
  ASSERT_EQ(realtime_message_queue_start(csound), CSOUND_SUCCESS);
  csoundMessage(csound, "first log message\n");
  csoundMessage(csound, "second log message\n");
  message_string_queue_t *queue = csound->message_string_queue;
  unsigned long rp = 0;
  message_string_t message;
  ATOMIC_SET(queue->published[0], 0);
  EXPECT_EQ(csound_test_realtime_log_dequeue(csound, &rp, &message), 0);
  EXPECT_EQ(csound->message_string_queue_items, 2);
  ATOMIC_SET(queue->published[0], 1);
  EXPECT_EQ(csound_test_realtime_log_dequeue(csound, &rp, &message), 1);
  EXPECT_STREQ(message.str, "first log message\n");
  EXPECT_EQ(csound_test_realtime_log_dequeue(csound, &rp, &message), 1);
  EXPECT_STREQ(message.str, "second log message\n");
  EXPECT_EQ(csound_test_realtime_log_dequeue(csound, &rp, &message), 0);
  EXPECT_EQ(csound->message_string_queue_items, 0);
}

TEST_F(RealtimeLogLockTests, SlotsAreReusedInOrder)
{
  csound->oparms_.msglevel = 1;
  ASSERT_EQ(realtime_message_queue_start(csound), CSOUND_SUCCESS);
  unsigned long rp = 0;
  message_string_t message;
  int written = 0, read = 0;
  while (read < 5 * MAX_MESSAGE_QUEUE) {
    while (csound->message_string_queue_items < MAX_MESSAGE_QUEUE)
      csoundMessage(csound, "log message %d\n", written++);
    for (int i = 0; i < 7; ++i) {
      ASSERT_EQ(csound_test_realtime_log_dequeue(csound, &rp, &message), 1);
      ASSERT_EQ(std::string(message.str),
                "log message " + std::to_string(read++) + "\n");
    }
  }
  EXPECT_EQ(ATOMIC_GET(csound->message_string_queue_dropped), 0);
}

TEST_F(RealtimeLogLockTests, QueueCanRestartAfterStop)
{
  csound->oparms_.msglevel = 1;
  for (int run = 0; run < 3; ++run) {
    ASSERT_EQ(realtime_message_queue_start(csound), CSOUND_SUCCESS);
    EXPECT_EQ(csound->message_string_queue_items, 0);
    EXPECT_EQ(ATOMIC_GET(csound->message_string_queue_dropped), 0);
    csoundMessage(csound, "new performance log message\n");
    EXPECT_EQ(csound->message_string_queue_items, 1);
    realtime_message_queue_stop(csound);
    EXPECT_EQ(csound->message_string_queue, nullptr);
  }
}

TEST_F(RealtimeLogLockTests, StopDuringFormattingDropsPendingMessage)
{
  // A fresh instance has only the variadic callback; stop restores NULL
  // in the string slot while a producer may still be formatting its text.
  csoundSetMessageCallback(csound, [](CSOUND *, int32_t, const char *, va_list) {});
  csound->csoundMessageStringCallback = nullptr;
  csound->oparms_.msglevel = 1;
  for (int api = 0; api < 3; ++api) {
    ASSERT_EQ(realtime_message_queue_start(csound), CSOUND_SUCCESS);
    csound_test_realtime_after_log_format([](void *data) {
      realtime_message_queue_stop(static_cast<CSOUND *>(data));
    }, csound);
    if (api == 0)
      csoundMessage(csound, "late %s\n", "message");
    else if (api == 1)
      csoundMessageS(csound, CSOUNDMSG_WARNING, "late %s\n", "message");
    else
      csoundErrorMsg(csound, "late %s\n", "message"); // Uses csoundMessageV.
    EXPECT_EQ(csound->message_string_queue, nullptr);
    EXPECT_EQ(csound->csoundMessageStringCallback, nullptr);
    EXPECT_EQ(ATOMIC_GET(csound->message_string_queue_dropped), 1);
  }
}

TEST_F(RealtimeLogLockTests, StartupPreservesQueueAllocationError)
{
  struct AllocationFailure {
    void *(*allocate)(CSOUND *, size_t);
    bool reached = false;
  } failure{csound->Calloc};
  ASSERT_EQ(csoundSetOption(csound, "-n -d --daemon --realtime"), 0);
  ASSERT_EQ(csoundCompileOrc(csound, "sr=48000\nksmps=16\nnchnls=1\n", 0), 0);
  csoundSetHostData(csound, &failure);
  csound->Calloc = [](CSOUND *cs, size_t size) -> void * {
    auto &failure = *static_cast<AllocationFailure *>(csoundGetHostData(cs));
    if (size == sizeof(message_string_queue_t)) {
      failure.reached = true;
      return nullptr;
    }
    return failure.allocate(cs, size);
  };
  const int32_t result = csoundStart(csound);
  csound->Calloc = failure.allocate;
  csoundSetHostData(csound, nullptr);
  EXPECT_TRUE(failure.reached);
  EXPECT_EQ(result, CSOUND_MEMORY);
  EXPECT_EQ(csound->init_pass_threadlock, nullptr);
  EXPECT_EQ(csound->alloc_queue, nullptr);
  EXPECT_EQ(csound->event_insert_thread, nullptr);
}

} // namespace
