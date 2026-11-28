#include "gtest/gtest.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include "csound.h"
#include "csdl.h"
#include "opcode.h"

namespace {
extern "C" void opcode_set_reclaim_hook(void (*)(CSOUND *, void *));
OPCODEOBJ *capturedObject = nullptr;
OPCODEOBJ *capturedSecondObject = nullptr;
OPCODE_COPY_STATUS copyObservedStatus = OPCODE_COPY_OK;
size_t copyObservedSize = 0;
cs_float **copyObservedOutargs = nullptr;
cs_float **copyObservedInargs = nullptr;
uint32_t copyObservedUdoFlag = 0;
std::mutex copyPublishMutex;
std::condition_variable copyPublishCv;
bool copyPublishPaused = false;
bool copyPublishResume = false;
bool copyReaderStarted = false;
bool copyReaderDone = false;
std::mutex createPublishMutex;
std::condition_variable createPublishCv;
int createPublishArrivals = 0;
bool createPublishResume = false;
std::mutex holderReaderMutex;
std::condition_variable holderReaderCv;
bool holderReaderPaused = false;
bool holderReaderResume = false;
SUBR savedCountedUdoDeinit = nullptr;
int repeatedUdoDeinitCalls = 0;
int32_t countRepeatedUdoDeinit(CSOUND *csound, void *dataspace) {
  ++repeatedUdoDeinitCalls;
  return savedCountedUdoDeinit != nullptr ?
    savedCountedUdoDeinit(csound, dataspace) : OK;
}
struct CaptureOpcode { OPDS h; OPCODEOBJ *object; };
int32_t captureOpcode(CSOUND *, CaptureOpcode *p) {
  capturedObject = p->object;
  return OK;
}
int32_t captureSecondOpcode(CSOUND *, CaptureOpcode *p) {
  capturedSecondObject = p->object;
  return OK;
}

void pauseCopyPublication(CSOUND *, OPCODEOBJ *) {
  std::unique_lock<std::mutex> lock(copyPublishMutex);
  copyPublishPaused = true;
  copyPublishCv.notify_all();
  copyPublishCv.wait(lock, [] { return copyPublishResume; });
}

void pauseCreatePublication(CSOUND *, OPCODEOBJ *) {
  std::unique_lock<std::mutex> lock(createPublishMutex);
  ++createPublishArrivals;
  createPublishCv.notify_all();
  createPublishCv.wait(lock, [] { return createPublishResume; });
}

void pauseHolderReader(CSOUND *, OPCODEOBJ *, OPDS *) {
  opcode_set_acquire_hook(nullptr);
  std::unique_lock<std::mutex> lock(holderReaderMutex);
  holderReaderPaused = true;
  holderReaderCv.notify_all();
  holderReaderCv.wait(lock, [] { return holderReaderResume; });
}
std::mutex reclaimMutex;
std::condition_variable reclaimCv;
CSOUND *reclaimTarget = nullptr;
bool reclaimTaken = false;
bool reclaimResume = false;
bool reclaimHadNode = false;

void pauseReclaim(CSOUND *csound, void *list) {
  if(csound != reclaimTarget) return;
  std::unique_lock<std::mutex> lock(reclaimMutex);
  reclaimHadNode = list != nullptr;
  reclaimTaken = true;
  reclaimCv.notify_one();
  reclaimCv.wait(lock, [] { return reclaimResume; });
}

const char *header = "sr = 1000\nksmps = 10\n0dbfs = 1\n";

int forcedAcquireCalls = 0;
OPCODEOBJ *replacementSource = nullptr;
OPCODEOBJ *reboundSource = nullptr;
OPDS *reboundOldDataspace = nullptr;
int reboundCopyStatus = -1;
int oldContextStatus = OK;
OPCODEOBJ *sparedOwner = nullptr;
OPDS *sparedDataspace = nullptr;
OPCODEOBJ *reusePinnedOwner = nullptr;
OPDS *reusePinnedDataspace = nullptr;
int reusePinCount = 0;
OPCODEOBJ *reuseSeenOwner = nullptr;
OPDS *reuseSeenDataspace = nullptr;

void forcedAcquireHook(CSOUND *csound, OPCODEOBJ *src, OPDS *) {
  if(++forcedAcquireCalls != 1) return;
  opcode_set_acquire_hook(nullptr);
  opcode_dataspace_release(csound, src, 0);
  opcode_dataspace_reclaim(csound);
}

void rebindAcquireHook(CSOUND *csound, OPCODEOBJ *src, OPDS *dataspace) {
  if(replacementSource == nullptr) {
    replacementSource = src;
    return;
  }
  if(src == replacementSource) return;
  opcode_set_acquire_hook(nullptr);
  reboundSource = src;
  reboundOldDataspace = dataspace;
  INSDS *ctx = replacementSource->dataspace->insdshead;
  oldContextStatus = context_check(csound, dataspace, ctx);
  opcode_dataspace_release(csound, src, 0);
  reboundCopyStatus = opcode_copy_value_checked(csound, src,
                                                replacementSource, ctx);
}

void spareAcquireHook(CSOUND *csound, OPCODEOBJ *src, OPDS *dataspace) {
  opcode_set_acquire_hook(nullptr);
  sparedOwner = src;
  sparedDataspace = dataspace;
  opcode_dataspace_release(csound, src, 1);
}

void pinBeforeReuseHook(CSOUND *, OPCODEOBJ *owner, OPDS *dataspace) {
  opcode_set_reuse_hook(nullptr);
  reusePinnedOwner = owner;
  reusePinnedDataspace = dataspace;
  reusePinCount = opcode_dataspace_incref(dataspace);
}

void seeReuseHook(CSOUND *, OPCODEOBJ *owner, OPDS *dataspace) {
  opcode_set_reuse_hook(nullptr);
  reuseSeenOwner = owner;
  reuseSeenDataspace = dataspace;
}

struct AcquireHookGuard {
  ~AcquireHookGuard() { opcode_set_acquire_hook(nullptr); }
};

struct ReuseHookGuard {
  ~ReuseHookGuard() { opcode_set_reuse_hook(nullptr); }
};

struct AlignedProbe {
  OPDS h;
  cs_float *result, *trigger;
  alignas(16) cs_float payload[4];
};

struct SetpDeinitProbe {
  OPDS h;
  cs_float *result, *input;
};

int setpDeinitCalls = 0;
cs_float setpDeinitValue = 0;

void *(*savedCalloc)(CSOUND *, size_t);
void (*savedFree)(CSOUND *, void *);
std::unordered_set<void *> liveCallocs;

void *counted_calloc(CSOUND *csound, size_t bytes) {
  void *ptr = savedCalloc(csound, bytes);
  if(ptr != nullptr) liveCallocs.insert(ptr);
  return ptr;
}

void counted_free(CSOUND *csound, void *ptr) {
  liveCallocs.erase(ptr);
  savedFree(csound, ptr);
}

struct CallocCountGuard {
  CSOUND *csound;
  explicit CallocCountGuard(CSOUND *cs) : csound(cs) {
    liveCallocs.clear();
    savedCalloc = csound->Calloc;
    savedFree = csound->Free;
    csound->Calloc = counted_calloc;
    csound->Free = counted_free;
  }
  ~CallocCountGuard() {
    csound->Calloc = savedCalloc;
    csound->Free = savedFree;
    liveCallocs.clear();
  }
};

int32_t setp_deinit_probe_run(CSOUND *, SetpDeinitProbe *p) {
  *p->result = *p->input;
  return OK;
}

int32_t setp_deinit_probe_end(CSOUND *, SetpDeinitProbe *p) {
  setpDeinitCalls++;
  setpDeinitValue = *p->input;
  return OK;
}

uintptr_t alignedProbeAddress = 0;

int32_t aligned_probe_perform(CSOUND *csound, AlignedProbe *p) {
  (void) csound;
  alignedProbeAddress = reinterpret_cast<uintptr_t>(p);
  *p->result = (alignedProbeAddress & 15u) == 0 ? 1.0f : 0.0f;
  return OK;
}

class OpcodeRefcountTests : public ::testing::Test {
protected:
  CSOUND *csound = nullptr;

  void SetUp() override {
    csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n -d -m0");
  }

  void TearDown() override { csoundDestroy(csound); }

  std::string messages() {
    std::string text;
    while (csoundGetMessageCnt(csound)) {
      text += csoundGetFirstMessage(csound);
      csoundPopFirstMessage(csound);
    }
    return text;
  }

  int perform(const std::string &orchestra, const std::string &score,
              int maxBlocks = 200) {
    std::string code = std::string(header) + orchestra;
    EXPECT_EQ(csoundCompileOrc(csound, code.c_str(), 0), 0) << messages();
    csoundEventString(csound, score.c_str(), 0);
    EXPECT_EQ(csoundStart(csound), 0) << messages();
    int result = 0;
    for (int i = 0; i < maxBlocks && result == 0; ++i)
      result = csoundPerformKsmps(csound);
    return result;
  }
};

TEST_F(OpcodeRefcountTests, AliasSurvivesDelete) {
  perform("shared@global:Opcode = create(opcoderef(\"lincos\"))\n"
          "alias@global:Opcode = shared\n"
          "instr 1\n"
          "  result:k run alias, 0.5, 0, 10\n"
          "  printks \"alias result: %g\\n\", 1, result\n"
          "endin\n"
          "instr 2\n"
          "  delete(shared)\n"
          "endin\n",
          "i 1 0 0.3\ni 2 0.1 0.01\ne\n");
  EXPECT_EQ(csoundErrCnt(csound), 0) << messages();
  EXPECT_NE(messages().find("alias result:"), std::string::npos);
}

TEST_F(OpcodeRefcountTests, ArrayTemporariesDoNotReleaseArrayOwners) {
  perform("objects@global:Opcode[] = "
          "[create(opcoderef(\"lincos\")), create(opcoderef(\"lincos\"))]\n"
          "instr 1\n"
          "  result:k run objects[1], 0.5, 0, 10\n"
          "  printks \"array temporary result: %g\\n\", 1, result\n"
          "endin\n"
          "instr 2\n"
          "  delete(objects)\n"
          "endin\n",
          "i 1 0 0.2\ni 2 0.25 0.01\ne\n");
  EXPECT_EQ(csoundErrCnt(csound), 0) << messages();
  EXPECT_NE(messages().find("array temporary result:"), std::string::npos);
}

TEST_F(OpcodeRefcountTests, ArrayCanBeReplacedBeforeUse) {
  perform("instr 1\n"
          "  objects:Opcode[] = create(opcoderef(\"lincos\"), 2)\n"
          "  objects = create(opcoderef(\"lincos\"), 1)\n"
          "  result:k run objects[0], 0.5, 0, 10\n"
          "  printks \"array replace result: %g\\n\", 1, result\n"
          "endin\n",
          "i 1 0 0.2\ne\n");
  EXPECT_EQ(csoundErrCnt(csound), 0) << messages();
  EXPECT_NE(messages().find("array replace result:"), std::string::npos);
}

TEST_F(OpcodeRefcountTests, CopyPublishesArgumentsWithDataspace) {
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "instr 1\n"
    "  result:k init shared, 0.5, 0, 10\n"
    "  capture_opcode_object shared\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.01\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  capturedObject = nullptr;
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_NE(capturedObject->outargp, nullptr);

  OPCODEOBJ dest{};
  copyObservedStatus = OPCODE_COPY_OK;
  copyObservedSize = 0;
  copyObservedOutargs = nullptr;
  copyObservedInargs = nullptr;
  copyObservedUdoFlag = 0;
  {
    std::lock_guard<std::mutex> lock(copyPublishMutex);
    copyPublishPaused = false;
    copyPublishResume = false;
    copyReaderStarted = false;
    copyReaderDone = false;
  }
  opcode_set_copy_publish_hook(pauseCopyPublication);
  OPCODE_COPY_STATUS status = OPCODE_COPY_EMPTY;
  std::thread writer([&] {
    status = opcode_copy_value_checked(
      csound, &dest, capturedObject, capturedObject->dataspace->insdshead);
  });
  bool sawPause;
  {
    std::unique_lock<std::mutex> lock(copyPublishMutex);
    sawPause = copyPublishCv.wait_for(lock, std::chrono::seconds(5),
                                     [] { return copyPublishPaused; });
  }
  if(!sawPause) {
    {
      std::lock_guard<std::mutex> lock(copyPublishMutex);
      copyPublishResume = true;
    }
    copyPublishCv.notify_all();
    writer.join();
    opcode_set_copy_publish_hook(nullptr);
    FAIL() << "copy writer did not reach publication";
  }
  std::thread reader([&] {
    {
      std::lock_guard<std::mutex> lock(copyPublishMutex);
      copyReaderStarted = true;
    }
    copyPublishCv.notify_all();
    OPDS *pinned = nullptr;
    copyObservedStatus = opcode_dataspace_acquire_copy(
      csound, &dest, capturedObject->dataspace->insdshead, &pinned,
      &copyObservedSize, &copyObservedOutargs, &copyObservedInargs,
      &copyObservedUdoFlag);
    if(copyObservedStatus == OPCODE_COPY_OK)
      opcode_dataspace_release_acquired(csound, &dest, pinned, 0);
    {
      std::lock_guard<std::mutex> lock(copyPublishMutex);
      copyReaderDone = true;
    }
    copyPublishCv.notify_all();
  });
  bool finishedWhilePaused;
  {
    std::unique_lock<std::mutex> lock(copyPublishMutex);
    copyPublishCv.wait(lock, [] { return copyReaderStarted; });
    finishedWhilePaused = copyPublishCv.wait_for(
      lock, std::chrono::milliseconds(25), [] { return copyReaderDone; });
    copyPublishResume = true;
  }
  copyPublishCv.notify_all();
  writer.join();
  reader.join();
  opcode_set_copy_publish_hook(nullptr);
  EXPECT_EQ(status, OPCODE_COPY_OK) << messages();
  EXPECT_TRUE(finishedWhilePaused);
  EXPECT_EQ(copyObservedStatus, OPCODE_COPY_EMPTY);
  OPDS *pinned = nullptr;
  copyObservedStatus = opcode_dataspace_acquire_copy(
    csound, &dest, capturedObject->dataspace->insdshead, &pinned,
    &copyObservedSize, &copyObservedOutargs, &copyObservedInargs,
    &copyObservedUdoFlag);
  EXPECT_EQ(copyObservedStatus, OPCODE_COPY_OK);
  EXPECT_EQ(copyObservedSize, capturedObject->size);
  EXPECT_EQ(copyObservedOutargs, capturedObject->outargp);
  EXPECT_EQ(copyObservedInargs, capturedObject->inargp);
  EXPECT_EQ(copyObservedUdoFlag, capturedObject->udo_flag);
  if(copyObservedStatus == OPCODE_COPY_OK)
    opcode_dataspace_release_acquired(csound, &dest, pinned, 0);
  EXPECT_EQ(dest.outargp, capturedObject->outargp);
  EXPECT_EQ(dest.inargp, capturedObject->inargp);
  EXPECT_EQ(dest.size, capturedObject->size);
  const int32_t refs = opcode_dataspace_refcount(dest.dataspace);
  EXPECT_EQ(opcode_copy_value_checked(
    csound, &dest, &dest, dest.dataspace->insdshead), OPCODE_COPY_OK);
  EXPECT_EQ(opcode_dataspace_refcount(dest.dataspace), refs);
  dest.readonly = 1;
  EXPECT_EQ(opcode_copy_value_checked(
    csound, &dest, capturedObject, capturedObject->dataspace->insdshead),
    OPCODE_COPY_READONLY);
  EXPECT_EQ(opcode_dataspace_refcount(dest.dataspace), refs);
  dest.readonly = 0;
  opcode_dataspace_release(csound, &dest, 0);
}

TEST_F(OpcodeRefcountTests, ConcurrentCreateWritersPublishOneDataspace) {
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_second_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureSecondOpcode, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "opcode Twice(x:k):k\n"
    "  xout x * 2\n"
    "endop\n"
    "native@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "user@global:Opcode = create(opcoderef(\"Twice\"))\n"
    "instr 1\n"
    "  capture_opcode_object native\n"
    "  capture_second_opcode_object user\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.01\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  capturedObject = nullptr;
  capturedSecondObject = nullptr;
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_NE(capturedObject->dataspace, nullptr);
  ASSERT_NE(capturedSecondObject, nullptr);
  ASSERT_NE(capturedSecondObject->dataspace, nullptr);

  OENTRY *nativeEntry = capturedObject->dataspace->optext->t.oentry;
  OENTRY *udoEntry = capturedSecondObject->dataspace->optext->t.oentry;
  ASSERT_EQ(nativeEntry->useropinfo, nullptr);
  ASSERT_NE(udoEntry->useropinfo, nullptr);
  struct OneEntry { int32_t count; OENTRY *entries[1]; } tables[2]{
    {1, {nativeEntry}}, {1, {udoEntry}}};
  OPCODEREF refs[2]{
    {reinterpret_cast<OENTRIES *>(&tables[0]), 0},
    {reinterpret_cast<OENTRIES *>(&tables[1]), 0}};
  OPCODEOBJ created{};
  cs_float overload = 0;
  AOP calls[2]{};
  for(int i = 0; i < 2; ++i) {
    AOP &call = calls[i];
    call.r = reinterpret_cast<cs_float *>(&created);
    call.a = reinterpret_cast<cs_float *>(&refs[i]);
    call.b = &overload;
    call.h.insdshead = capturedObject->dataspace->insdshead;
  }
  {
    std::lock_guard<std::mutex> lock(createPublishMutex);
    createPublishArrivals = 0;
    createPublishResume = false;
  }
  opcode_set_create_publish_hook(pauseCreatePublication);
  int32_t result[2]{NOTOK, NOTOK};
  std::thread first([&] { result[0] = create_opcode_simple(csound, &calls[0]); });
  std::thread second([&] { result[1] = create_opcode_simple(csound, &calls[1]); });
  bool bothPrepared;
  {
    std::unique_lock<std::mutex> lock(createPublishMutex);
    bothPrepared = createPublishCv.wait_for(lock, std::chrono::seconds(5),
                                           [] { return createPublishArrivals == 2; });
    createPublishResume = true;
  }
  createPublishCv.notify_all();
  first.join();
  second.join();
  opcode_set_create_publish_hook(nullptr);
  ASSERT_TRUE(bothPrepared) << messages();
  EXPECT_EQ(result[0], OK) << messages();
  EXPECT_EQ(result[1], OK) << messages();
  ASSERT_NE(created.dataspace, nullptr);
  OENTRY *publishedEntry = created.dataspace->optext->t.oentry;
  EXPECT_TRUE(publishedEntry == nativeEntry || publishedEntry == udoEntry);
  OPDS *pinned = nullptr;
  size_t size = 0;
  uint32_t udoFlag = 0;
  EXPECT_EQ(opcode_dataspace_acquire_copy(csound, &created,
    capturedObject->dataspace->insdshead, &pinned, &size,
    NULL, NULL, &udoFlag), OPCODE_COPY_OK);
  EXPECT_EQ(pinned, created.dataspace);
  EXPECT_EQ(size, publishedEntry->dsblksiz);
  EXPECT_EQ(udoFlag, publishedEntry->useropinfo != nullptr);
  if(pinned != nullptr)
    opcode_dataspace_release_acquired(csound, &created, pinned, 0);
  EXPECT_EQ(opcode_dataspace_refcount(created.dataspace), 1);
  opcode_dataspace_release(csound, &created, 0);
}

TEST_F(OpcodeRefcountTests, DeleteDoesNotWaitForPausedCreatePublication) {
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "instr 1\n"
    "  capture_opcode_object shared\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.01\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  capturedObject = nullptr;
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  OENTRY *entry = capturedObject->dataspace->optext->t.oentry;
  struct OneEntry { int32_t count; OENTRY *entries[1]; } table{1, {entry}};
  OPCODEREF ref{reinterpret_cast<OENTRIES *>(&table), 0};
  OPCODEOBJ created{};
  cs_float overload = 0;
  AOP call{};
  call.r = reinterpret_cast<cs_float *>(&created);
  call.a = reinterpret_cast<cs_float *>(&ref);
  call.b = &overload;
  call.h.insdshead = capturedObject->dataspace->insdshead;
  {
    std::lock_guard<std::mutex> lock(createPublishMutex);
    createPublishArrivals = 0;
    createPublishResume = false;
  }
  opcode_set_create_publish_hook(pauseCreatePublication);
  int32_t createStatus = NOTOK;
  std::thread creator([&] { createStatus = create_opcode_simple(csound, &call); });
  bool paused;
  {
    std::unique_lock<std::mutex> lock(createPublishMutex);
    paused = createPublishCv.wait_for(lock, std::chrono::seconds(5),
                                     [] { return createPublishArrivals == 1; });
  }
  bool releaseStarted = false, releaseDone = false;
  std::thread releaser([&] {
    {
      std::lock_guard<std::mutex> lock(createPublishMutex);
      releaseStarted = true;
    }
    createPublishCv.notify_all();
    opcode_dataspace_release(csound, &created, 0);
    {
      std::lock_guard<std::mutex> lock(createPublishMutex);
      releaseDone = true;
    }
    createPublishCv.notify_all();
  });
  bool finishedWhilePaused;
  {
    std::unique_lock<std::mutex> lock(createPublishMutex);
    createPublishCv.wait(lock, [&] { return releaseStarted; });
    finishedWhilePaused = createPublishCv.wait_for(
      lock, std::chrono::seconds(1), [&] { return releaseDone; });
    createPublishResume = true;
  }
  createPublishCv.notify_all();
  creator.join();
  releaser.join();
  opcode_set_create_publish_hook(nullptr);
  EXPECT_TRUE(paused);
  EXPECT_TRUE(finishedWhilePaused);
  EXPECT_EQ(createStatus, OK) << messages();
  EXPECT_NE(created.dataspace, nullptr);
  opcode_dataspace_release(csound, &created, 0);
}

TEST_F(OpcodeRefcountTests, SpareReuseCannotRepublishRawReaderAddress) {
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "opcode Twice(x:k):k\n"
    "  xout x * 2\n"
    "endop\n"
    "shared@global:Opcode = create(opcoderef(\"Twice\"))\n"
    "instr 1\n"
    "  capture_opcode_object shared\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.01\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  capturedObject = nullptr;
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  OPDS *old = capturedObject->dataspace;
  ASSERT_NE(old, nullptr);
  INSDS *ctx = old->insdshead;
  OENTRY *entry = old->optext->t.oentry;
  struct OneEntry { int32_t count; OENTRY *entries[1]; } table{1, {entry}};
  OPCODEREF ref{reinterpret_cast<OENTRIES *>(&table), 0};
  cs_float overload = 0;
  AOP call{};
  call.r = reinterpret_cast<cs_float *>(capturedObject);
  call.a = reinterpret_cast<cs_float *>(&ref);
  call.b = &overload;
  call.h.insdshead = ctx;
  {
    std::lock_guard<std::mutex> lock(holderReaderMutex);
    holderReaderPaused = false;
    holderReaderResume = false;
  }
  opcode_set_acquire_hook(pauseHolderReader);
  OPCODE_COPY_STATUS readStatus = OPCODE_COPY_BUSY;
  OPDS *pinned = nullptr;
  std::thread reader([&] {
    readStatus = opcode_dataspace_acquire_copy(csound, capturedObject, ctx,
                                               &pinned, NULL, NULL, NULL, NULL);
  });
  bool paused;
  {
    std::unique_lock<std::mutex> lock(holderReaderMutex);
    paused = holderReaderCv.wait_for(lock, std::chrono::seconds(5),
                                    [] { return holderReaderPaused; });
  }
  if(!paused) {
    {
      std::lock_guard<std::mutex> lock(holderReaderMutex);
      holderReaderResume = true;
    }
    holderReaderCv.notify_all();
    reader.join();
    opcode_set_acquire_hook(nullptr);
    FAIL() << "reader did not pause before acquiring the old dataspace";
  }
  opcode_dataspace_release(csound, capturedObject, 1);
  int32_t createStatus = NOTOK;
  bool createDone = false;
  std::thread creator([&] {
    createStatus = create_opcode_simple(csound, &call);
    {
      std::lock_guard<std::mutex> lock(holderReaderMutex);
      createDone = true;
    }
    holderReaderCv.notify_all();
  });
  bool createdWhilePaused;
  {
    std::unique_lock<std::mutex> lock(holderReaderMutex);
    createdWhilePaused = holderReaderCv.wait_for(
      lock, std::chrono::seconds(1), [&] { return createDone; });
    holderReaderResume = true;
  }
  holderReaderCv.notify_all();
  creator.join();
  reader.join();
  opcode_set_acquire_hook(nullptr);
  EXPECT_TRUE(createdWhilePaused);
  EXPECT_EQ(createStatus, OK) << messages();
  EXPECT_NE(capturedObject->dataspace, old);
  EXPECT_EQ(readStatus, OPCODE_COPY_OK);
  EXPECT_EQ(pinned, capturedObject->dataspace);
  if(readStatus == OPCODE_COPY_OK)
    opcode_dataspace_release_acquired(csound, capturedObject, pinned, 0);
  opcode_dataspace_release(csound, capturedObject, 0);
}

TEST_F(OpcodeRefcountTests, ArrayRecreateRejectsUnboundObjectsAtPerf) {
  perform("opcode Pass(x:k, lo:k, hi:k):k\n"
          "  xout x\n"
          "endop\n"
          "objects@global:Opcode[] = create(opcoderef(\"lincos\"), 2)\n"
          "instr 1\n"
          "  x:k[] fillarray 0.5, 0.25\n"
          "  zero:k init 0\n"
          "  ten:k init 10\n"
          "  results:k[] init 2\n"
          "  results run objects, x, zero, ten\n"
          "endin\n"
          "instr 2\n"
          "  objects = create(opcoderef(\"Pass\"), 2)\n"
          "endin\n",
          "i 1 0 0.12\ni 2 0.05 0.01\ne\n");
  const std::string output = messages();
  EXPECT_GT(csoundErrCnt(csound), 0) << output;
  EXPECT_NE(output.find("opcode object not initialised"), std::string::npos)
    << output;
}

TEST_F(OpcodeRefcountTests, SharedAliasesRebindArguments) {
  perform("opcode Twice(x:k):k\n"
          "  xout x * 2\n"
          "endop\n"
          "instr 1\n"
          "  shared:Opcode = create(opcoderef(\"Twice\"))\n"
          "  alias:Opcode = shared\n"
          "  a:k run shared, 1\n"
          "  b:k run alias, 3\n"
          "  if abs(a-2) > 0.01 || abs(b-6) > 0.01 then\n"
          "    printks \"shared run wrong: %g %g\\n\", 1, a, b\n"
          "  else\n"
          "    printks \"shared run correct: %g %g\\n\", 1, a, b\n"
          "  endif\n"
          "  turnoff\n"
          "endin\n",
          "i 1 0 0.2\ne\n");
  const std::string output = messages();
  EXPECT_EQ(csoundErrCnt(csound), 0) << output;
  EXPECT_NE(output.find("shared run correct:"), std::string::npos) << output;
}

TEST_F(OpcodeRefcountTests, CreateOnSharedAliasPreservesOriginal) {
  perform("opcode Twice(x:k):k\n"
          "  xout x * 2\n"
          "endop\n"
          "instr 1\n"
          "  shared:Opcode = create(opcoderef(\"Twice\"))\n"
          "  alias:Opcode = shared\n"
          "  alias = create(opcoderef(\"Twice\"))\n"
          "  a:k run shared, 1\n"
          "  b:k run alias, 3\n"
          "  if abs(a-2) > 0.01 || abs(b-6) > 0.01 then\n"
          "    printks \"create shared wrong: %g %g\\n\", 1, a, b\n"
          "  else\n"
          "    printks \"create shared correct: %g %g\\n\", 1, a, b\n"
          "  endif\n"
          "  turnoff\n"
          "endin\n",
          "i 1 0 0.2\ne\n");
  const std::string output = messages();
  EXPECT_EQ(csoundErrCnt(csound), 0) << output;
  EXPECT_NE(output.find("create shared correct:"), std::string::npos) << output;
}

TEST_F(OpcodeRefcountTests, CreateDoesNotResetDataspacePinnedAfterReuseRead) {
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "instr 1\n"
    "  shared = create(opcoderef(\"lincos\"))\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.01\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();

  reusePinnedOwner = nullptr;
  reusePinnedDataspace = nullptr;
  reusePinCount = 0;
  ReuseHookGuard guard;
  opcode_set_reuse_hook(pinBeforeReuseHook);
  for(int i = 0; i < 20 && reusePinnedOwner == nullptr; i++) {
    int result = csoundPerformKsmps(csound);
    ASSERT_TRUE(result == 0 || result == 1 || result == 2) << result;
  }
  const std::string output = messages();
  EXPECT_EQ(reusePinCount, 2) << output;
  ASSERT_NE(reusePinnedOwner, nullptr);
  ASSERT_NE(reusePinnedDataspace, nullptr);
  EXPECT_NE(reusePinnedOwner->dataspace, reusePinnedDataspace);
  EXPECT_EQ(opcode_dataspace_refcount(reusePinnedDataspace), 1);
  opcode_dataspace_release_acquired(csound, reusePinnedOwner,
                                    reusePinnedDataspace, 1);
  reusePinnedOwner = nullptr;
  reusePinnedDataspace = nullptr;
  EXPECT_EQ(csoundErrCnt(csound), 0) << output;
}

TEST_F(OpcodeRefcountTests, CreateReusesUnsharedUdoDataspace) {
  const std::string orchestra = std::string(header) +
    "opcode Twice(x:k):k\n"
    "  xout x * 2\n"
    "endop\n"
    "shared@global:Opcode = create(opcoderef(\"Twice\"))\n"
    "instr 1\n"
    "  first:k init shared, 1\n"
    "  shared = create(opcoderef(\"Twice\"))\n"
    "  second:k init shared, 2\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.01\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();

  reuseSeenOwner = nullptr;
  reuseSeenDataspace = nullptr;
  ReuseHookGuard guard;
  opcode_set_reuse_hook(seeReuseHook);
  for(int i = 0; i < 20 && reuseSeenOwner == nullptr; i++) {
    int result = csoundPerformKsmps(csound);
    ASSERT_TRUE(result == 0 || result == 1 || result == 2) << result;
  }
  const std::string output = messages();
  ASSERT_NE(reuseSeenOwner, nullptr) << output;
  ASSERT_NE(reuseSeenDataspace, nullptr) << output;
  EXPECT_EQ(reuseSeenOwner->dataspace, reuseSeenDataspace) << output;
  EXPECT_EQ(csoundErrCnt(csound), 0) << output;
}

TEST_F(OpcodeRefcountTests, EndedUdoInstanceFailsClearly) {
  perform("opcode Twice(x:k):k\n"
          "  xout x * 2\n"
          "endop\n"
          "opcode MakeObj(x:i):Opcode\n"
          "  object:Opcode = create(opcoderef(\"Twice\"))\n"
          "  unused:k init object, 1\n"
          "  xout object\n"
          "endop\n"
          "instr 1\n"
          "  saved@global:Opcode = MakeObj(1)\n"
          "endin\n"
          "instr 2\n"
          "  result:k run saved, 3\n"
          "endin\n",
          "i 1 0 0.05\ni 2 0.1 0.1\ne\n");
  const std::string output = messages();
  EXPECT_GT(csoundErrCnt(csound), 0) << output;
  EXPECT_NE(output.find("opcode object UDO instance has ended"),
             std::string::npos) << output;
}

TEST_F(OpcodeRefcountTests, RegisteredOpcodeDataspaceIs16ByteAligned) {
  alignedProbeAddress = 0;
  csoundAppendOpcode(csound, "aligned_dataspace_probe", sizeof(AlignedProbe), 0,
                     "k", "i", (SUBR) aligned_probe_perform,
                     (SUBR) aligned_probe_perform, NULL);
  perform("instr 1\n"
          "  probe:Opcode = create(opcoderef(\"aligned_dataspace_probe\"))\n"
          "  result:k run probe, 1\n"
          "  printks \"aligned probe: %g\\n\", 0, result\n"
          "  turnoff\n"
          "endin\n",
          "i 1 0 0.05\ne\n");
  const std::string output = messages();
  EXPECT_EQ(csoundErrCnt(csound), 0) << output;
  EXPECT_NE(output.find("aligned probe: 1"), std::string::npos) << output;
  EXPECT_EQ(alignedProbeAddress & 15u, 0u);
}

TEST_F(OpcodeRefcountTests, NativeDeinitCanReadSetpInputAfterDelete) {
  setpDeinitCalls = 0;
  setpDeinitValue = 0;
  ASSERT_EQ(csoundAppendOpcode(csound, "setp_deinit_probe",
                               sizeof(SetpDeinitProbe), 0, "k", "k",
                               (SUBR) setp_deinit_probe_run,
                               (SUBR) setp_deinit_probe_run,
                               (SUBR) setp_deinit_probe_end), OK);
  perform("instr 1\n"
          "  object:Opcode create opcoderef(\"setp_deinit_probe\")\n"
          "  given:k init 1\n"
          "  override:k init 7\n"
          "  setp object, 0, override\n"
          "  result:k run object, given\n"
          "  delete object\n"
          "endin\n",
          "i 1 0 0.04\ne 0.05\n");
  EXPECT_EQ(csoundErrCnt(csound), 0) << messages();
  EXPECT_EQ(setpDeinitCalls, 1);
  EXPECT_DOUBLE_EQ(setpDeinitValue, 7);
}

TEST_F(OpcodeRefcountTests, DeleteKeepsDeinitRequestAcrossAcquiredRead) {
  setpDeinitCalls = 0;
  setpDeinitValue = 0;
  capturedObject = nullptr;
  ASSERT_EQ(csoundAppendOpcode(csound, "setp_deinit_probe",
                               sizeof(SetpDeinitProbe), 0, "k", "k",
                               (SUBR) setp_deinit_probe_run,
                               (SUBR) setp_deinit_probe_run,
                               (SUBR) setp_deinit_probe_end), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"setp_deinit_probe\"))\n"
    "instr 1\n"
    "  given:k init 4\n"
    "  override:k init 7\n"
    "  result:k init shared, given\n"
    "  setp shared, 0, override\n"
    "  capture_opcode_object shared\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);

  OPDS *dataspace = nullptr;
  ASSERT_EQ(opcode_dataspace_acquire_copy(
    csound, capturedObject, capturedObject->dataspace->insdshead,
    &dataspace, nullptr, nullptr, nullptr, nullptr), OPCODE_COPY_OK);
  ASSERT_NE(dataspace, nullptr);
  EXPECT_EQ(opcode_dataspace_release(csound, capturedObject, 1), 1);
  opcode_dataspace_release_acquired(csound, capturedObject, dataspace, 0);
  opcode_dataspace_reclaim(csound);
  EXPECT_EQ(setpDeinitCalls, 1);
  EXPECT_DOUBLE_EQ(setpDeinitValue, 7);
}

TEST_F(OpcodeRefcountTests, UdoSpareDeinitRunsOnceWhenReplaced) {
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  const std::string code = std::string(header) +
    "opcode Probe(x:k):k\n"
    "  xout x\n"
    "endop\n"
    "shared@global:Opcode = create(opcoderef(\"Probe\"))\n"
    "instr 1\n"
    "  capture_opcode_object shared\n"
    "endin\n"
    "instr 2\n"
    "  input:k init 3\n"
    "  result:k init shared, input\n"
    "  delete shared\n"
    "endin\n"
    "instr 3\n"
    "  shared = create(opcoderef(\"lincos\"))\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, code.c_str(), 0), 0) << messages();
  csoundEventString(csound,
                    "i 1 0 0.01\ni 2 0.05 0.01\ni 3 0.1 0.01\ne 0.2\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  capturedObject = nullptr;
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_NE(capturedObject->dataspace, nullptr);
  repeatedUdoDeinitCalls = 0;
  savedCountedUdoDeinit = capturedObject->dataspace->deinit;
  capturedObject->dataspace->deinit = countRepeatedUdoDeinit;
  for(int i = 0; i < 7; ++i) {
    ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
    opcode_dataspace_reclaim(csound);
  }
  EXPECT_EQ(repeatedUdoDeinitCalls, 1);
  for(int i = 0; i < 18; ++i) {
    int result = csoundPerformKsmps(csound);
    opcode_dataspace_reclaim(csound);
    if(result != 0) break;
  }
  EXPECT_EQ(csoundErrCnt(csound), 0) << messages();
  EXPECT_EQ(repeatedUdoDeinitCalls, 1);
}

TEST_F(OpcodeRefcountTests, RepeatedSetpKeepsLiveAllocationsBounded) {
  const std::string code = std::string(header) +
    "object@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "instr 1\n"
    "  input:k init 1\n"
    "  start:k init 0\n"
    "  limit:k init 10\n"
    "  override:k init 5\n"
    "  result:k init 0\n"
    "  setp object, 0, override\n"
    "  result:k run object, input, start, limit\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, code.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 100\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  CallocCountGuard count(csound);
  for(int i = 0; i < 1000; ++i)
    ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  const size_t afterWarmup = liveCallocs.size();
  for(int i = 0; i < 4000; ++i)
    ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  EXPECT_LE(liveCallocs.size(), afterWarmup + 64);
  EXPECT_EQ(csoundErrCnt(csound), 0) << messages();
}

TEST(OpcodeRetiredQueueTests, RetiredNodesDoNotOutliveInstance) {
  CSOUND *first = csoundCreate(nullptr, nullptr);
  ASSERT_NE(first, nullptr);
  csoundCreateMessageBuffer(first, 0);
  ASSERT_EQ(csoundSetOption(first, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(first,
    (std::string(header) +
     "instr 1\n"
     "  obj:Opcode = create(opcoderef(\"lincos\"))\n"
     "  result:k run obj, 0.5, 0, 10\n"
     "endin\n").c_str(), 0), 0);
  csoundEventString(first, "i 1 0 1", 0);
  ASSERT_EQ(csoundStart(first), 0);
  ASSERT_EQ(csoundPerformKsmps(first), 0);
  csoundDestroy(first);

  CSOUND *second = csoundCreate(nullptr, nullptr);
  ASSERT_NE(second, nullptr);
  csoundCreateMessageBuffer(second, 0);
  ASSERT_EQ(csoundSetOption(second, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(second,
    (std::string(header) +
     "instr 1\n"
     "  dummy:k init 0\n"
     "endin\n").c_str(), 0), 0);
  csoundEventString(second, "i 1 0 1", 0);
  ASSERT_EQ(csoundStart(second), 0);
  ASSERT_EQ(csoundPerformKsmps(second), 0);
  csoundDestroy(second);
}

TEST(OpcodeRetiredQueueTests, ReclaimDefersUntilAcquireReaderFinishes) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  csoundCreateMessageBuffer(csound, 0);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
    (std::string(header) +
     "instr 1\n"
     "  shared@global:Opcode = create(opcoderef(\"lincos\"))\n"
     "endin\n"
     "instr 2\n"
     "  local:Opcode = shared\n"
     "endin\n").c_str(), 0), 0);
  csoundEventString(csound, "i 1 0 0.01\ni 2 0.05 0.01\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0);
  ASSERT_EQ(csoundPerformKsmps(csound), 0);

  forcedAcquireCalls = 0;
  AcquireHookGuard guard;
  opcode_set_acquire_hook(forcedAcquireHook);
  for(int i = 0; i < 20 && forcedAcquireCalls == 0; i++) {
    int result = csoundPerformKsmps(csound);
    ASSERT_TRUE(result == 0 || result == 1 || result == 2) << result;
  }
  EXPECT_EQ(forcedAcquireCalls, 1);
  for(int i = 0; i < 5; i++)
    if(csoundPerformKsmps(csound) != 0) break;
  csoundDestroy(csound);
}

TEST_F(OpcodeRefcountTests, CopyRetriesWhenSourceChangesDuringAcquire) {
  const std::string orchestra = std::string(header) +
    "instr 1\n"
    "  setksmps 5\n"
    "  shared@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "endin\n"
    "instr 2\n"
    "  replacement@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "  staging:Opcode = replacement\n"
    "  local:Opcode = shared\n"
    "  result:k run local, 0.5, 0, 10\n"
    "  printks \"rebound result: %g\\n\", 0, result\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.01\ni 2 0.05 0.02\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();

  replacementSource = nullptr;
  reboundSource = nullptr;
  reboundOldDataspace = nullptr;
  reboundCopyStatus = -1;
  oldContextStatus = OK;
  AcquireHookGuard guard;
  opcode_set_acquire_hook(rebindAcquireHook);
  for(int i = 0; i < 20 && reboundSource == nullptr; i++) {
    int result = csoundPerformKsmps(csound);
    ASSERT_TRUE(result == 0 || result == 1 || result == 2) << result;
  }
  const std::string output = messages();
  EXPECT_NE(replacementSource, nullptr);
  EXPECT_NE(reboundSource, nullptr);
  EXPECT_NE(reboundOldDataspace, nullptr);
  EXPECT_EQ(oldContextStatus, NOTOK);
  EXPECT_EQ(reboundCopyStatus, OPCODE_COPY_OK);
  EXPECT_EQ(csoundErrCnt(csound), 0) << output;
  EXPECT_NE(output.find("rebound result:"), std::string::npos) << output;
}

TEST_F(OpcodeRefcountTests, AcquiredUdoKeepsDeletedOwnersSpare) {
  const std::string orchestra = std::string(header) +
    "opcode Twice(x:k):k\n"
    "  xout x * 2\n"
    "endop\n"
    "instr 1\n"
    "  shared@global:Opcode = create(opcoderef(\"Twice\"))\n"
    "endin\n"
    "instr 2\n"
    "  local:Opcode = shared\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.01\ni 2 0.05 0.02\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();

  sparedOwner = nullptr;
  sparedDataspace = nullptr;
  AcquireHookGuard guard;
  opcode_set_acquire_hook(spareAcquireHook);
  for(int i = 0; i < 20 && sparedOwner == nullptr; i++) {
    int result = csoundPerformKsmps(csound);
    ASSERT_TRUE(result == 0 || result == 1 || result == 2) << result;
  }
  EXPECT_NE(sparedOwner, nullptr);
  EXPECT_NE(sparedDataspace, nullptr);
  if(sparedOwner != nullptr) {
    EXPECT_EQ(sparedOwner->dataspace, nullptr);
    EXPECT_EQ(sparedOwner->spare, sparedDataspace);
  }
  EXPECT_EQ(csoundErrCnt(csound), 0) << messages();
}

TEST_F(OpcodeRefcountTests, GetpHandlesDeleteDuringAcquire) {
  const std::string orchestra = std::string(header) +
    "instr 1\n"
    "  shared@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "  result@global:k init shared, 0.5, 0, 10\n"
    "endin\n"
    "instr 2\n"
    "  read:k getp shared, 0\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.01\ni 2 0.05 0.02\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();

  forcedAcquireCalls = 0;
  AcquireHookGuard guard;
  opcode_set_acquire_hook(forcedAcquireHook);
  for(int i = 0; i < 20 && forcedAcquireCalls == 0; i++) {
    int result = csoundPerformKsmps(csound);
    ASSERT_TRUE(result == 0 || result == 1 || result == 2) << result;
  }
  EXPECT_EQ(forcedAcquireCalls, 1);
  EXPECT_GT(csoundErrCnt(csound), 0);
  EXPECT_NE(messages().find("object not initialised"), std::string::npos);
}

TEST(OpcodeRetiredQueueTests, ForeignReclaimCannotTakeRetiredNode) {
  CSOUND *other = csoundCreate(nullptr, nullptr);
  ASSERT_NE(other, nullptr);
  csoundCreateMessageBuffer(other, 0);
  ASSERT_EQ(csoundSetOption(other, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundAppendOpcode(other, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  ASSERT_EQ(csoundCompileOrc(other,
    (std::string(header) +
     "shared@global:Opcode = create(opcoderef(\"lincos\"))\n"
     "instr 1\n"
     "  capture_opcode_object shared\n"
     "  turnoff\n"
     "endin\n").c_str(), 0), 0);
  csoundEventString(other, "i 1 0 0.01\ne\n", 0);
  ASSERT_EQ(csoundStart(other), 0);
  capturedObject = nullptr;
  for(int i = 0; i < 5 && capturedObject == nullptr; ++i)
    csoundPerformKsmps(other);
  ASSERT_NE(capturedObject, nullptr);
  EXPECT_EQ(opcode_dataspace_refcount(capturedObject->dataspace), 1);
  EXPECT_EQ(opcode_dataspace_release(other, capturedObject, 1), 0);

  CSOUND *first = csoundCreate(nullptr, nullptr);
  ASSERT_NE(first, nullptr);
  reclaimTarget = first;
  reclaimTaken = false;
  reclaimResume = false;
  reclaimHadNode = false;
  opcode_set_reclaim_hook(pauseReclaim);
  std::thread reclaimer([&] { opcode_dataspace_reclaim(first); });
  bool sawReclaim;
  {
    std::unique_lock<std::mutex> lock(reclaimMutex);
    sawReclaim = reclaimCv.wait_for(lock, std::chrono::seconds(5),
                                   [] { return reclaimTaken; });
  }
  if(sawReclaim) csoundDestroy(other);
  {
    std::lock_guard<std::mutex> lock(reclaimMutex);
    reclaimResume = true;
  }
  reclaimCv.notify_one();
  reclaimer.join();
  opcode_set_reclaim_hook(nullptr);
  EXPECT_TRUE(sawReclaim);
  EXPECT_FALSE(reclaimHadNode);
  if(!sawReclaim) csoundDestroy(other);
  csoundDestroy(first);
}

TEST_F(OpcodeRefcountTests, MismatchDeinitWaitsForPinnedAcquisition) {
  setpDeinitCalls = 0;
  setpDeinitValue = 0;
  capturedObject = nullptr;
  capturedSecondObject = nullptr;
  ASSERT_EQ(csoundAppendOpcode(csound, "setp_deinit_probe",
                               sizeof(SetpDeinitProbe), 0, "k", "k",
                               (SUBR) setp_deinit_probe_run,
                               (SUBR) setp_deinit_probe_run,
                               (SUBR) setp_deinit_probe_end), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_second_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureSecondOpcode, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"setp_deinit_probe\"))\n"
    "replacement@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "instr 1\n"
    "  input:k init 7\n"
    "  result:k init shared, input\n"
    "  capture_opcode_object shared\n"
    "  capture_second_opcode_object replacement\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_NE(capturedSecondObject, nullptr);
  OPDS *old = capturedObject->dataspace;
  ASSERT_NE(old, nullptr);
  INSDS *ctx = old->insdshead;
  OPDS *pin = nullptr;
  ASSERT_EQ(opcode_dataspace_acquire_copy(csound, capturedObject, ctx,
    &pin, nullptr, nullptr, nullptr, nullptr), OPCODE_COPY_OK);
  ASSERT_EQ(pin, old);
  OENTRY *entry = capturedSecondObject->dataspace->optext->t.oentry;
  struct OneEntry { int32_t count; OENTRY *entries[1]; } table{1, {entry}};
  OPCODEREF ref{reinterpret_cast<OENTRIES *>(&table), 0};
  cs_float overload = 0;
  AOP call{};
  call.r = reinterpret_cast<cs_float *>(capturedObject);
  call.a = reinterpret_cast<cs_float *>(&ref);
  call.b = &overload;
  call.h.insdshead = ctx;
  ASSERT_EQ(create_opcode_simple(csound, &call), OK) << messages();
  ASSERT_NE(capturedObject->dataspace, old);
  EXPECT_EQ(setpDeinitCalls, 0);
  opcode_dataspace_release_acquired(csound, capturedObject, pin, 0);
  opcode_dataspace_reclaim(csound);
  EXPECT_EQ(setpDeinitCalls, 1) << "mismatch deinit must survive a reader pin";
  EXPECT_DOUBLE_EQ(setpDeinitValue, 7);
}


TEST_F(OpcodeRefcountTests, SameEntryDiscardRunsDeinitAfterUnrelatedReader) {
  setpDeinitCalls = 0;
  setpDeinitValue = 0;
  capturedObject = nullptr;
  capturedSecondObject = nullptr;
  ASSERT_EQ(csoundAppendOpcode(csound, "setp_deinit_probe",
                               sizeof(SetpDeinitProbe), 0, "k", "k",
                               (SUBR) setp_deinit_probe_run,
                               (SUBR) setp_deinit_probe_run,
                               (SUBR) setp_deinit_probe_end), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_second_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureSecondOpcode, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"setp_deinit_probe\"))\n"
    "other@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "instr 1\n"
    "  input:k init 7\n"
    "  result:k init shared, input\n"
    "  capture_opcode_object shared\n"
    "  capture_second_opcode_object other\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_NE(capturedSecondObject, nullptr);
  OPDS *old = capturedObject->dataspace;
  ASSERT_NE(old, nullptr);
  INSDS *ctx = old->insdshead;
  OENTRY *entry = old->optext->t.oentry;
  struct OneEntry { int32_t count; OENTRY *entries[1]; } table{1, {entry}};
  OPCODEREF ref{reinterpret_cast<OENTRIES *>(&table), 0};
  cs_float overload = 0;
  AOP call{};
  call.r = reinterpret_cast<cs_float *>(capturedObject);
  call.a = reinterpret_cast<cs_float *>(&ref);
  call.b = &overload;
  call.h.insdshead = ctx;
  {
    std::lock_guard<std::mutex> lock(holderReaderMutex);
    holderReaderPaused = false;
    holderReaderResume = false;
  }
  opcode_set_acquire_hook(pauseHolderReader);
  OPDS *otherPin = nullptr;
  OPCODE_COPY_STATUS readStatus = OPCODE_COPY_BUSY;
  std::thread reader([&] {
    readStatus = opcode_dataspace_acquire_copy(csound, capturedSecondObject,
      capturedSecondObject->dataspace->insdshead, &otherPin,
      nullptr, nullptr, nullptr, nullptr);
  });
  bool paused;
  {
    std::unique_lock<std::mutex> lock(holderReaderMutex);
    paused = holderReaderCv.wait_for(lock, std::chrono::seconds(5),
                                    [] { return holderReaderPaused; });
  }
  if(paused) {
    EXPECT_EQ(create_opcode_simple(csound, &call), OK) << messages();
    EXPECT_NE(capturedObject->dataspace, old);
  }
  {
    std::lock_guard<std::mutex> lock(holderReaderMutex);
    holderReaderResume = true;
  }
  holderReaderCv.notify_all();
  reader.join();
  opcode_set_acquire_hook(nullptr);
  ASSERT_TRUE(paused);
  EXPECT_EQ(readStatus, OPCODE_COPY_OK);
  if(otherPin != nullptr)
    opcode_dataspace_release_acquired(csound, capturedSecondObject, otherPin, 0);
  opcode_dataspace_reclaim(csound);
  EXPECT_EQ(setpDeinitCalls, 1) << "discarded same-entry dataspace still needs deinit";
  EXPECT_DOUBLE_EQ(setpDeinitValue, 7);
}

TEST_F(OpcodeRefcountTests, ContendedCopiesKeepStableSource) {
  capturedObject = nullptr;
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "instr 1\n"
    "  capture_opcode_object shared\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  INSDS *ctx = capturedObject->dataspace->insdshead;

  constexpr int workers = 8, copies = 2000;
  std::atomic<int> ready{0};
  std::atomic<bool> begin{false};
  int failures[workers]{};
  std::thread threads[workers];
  for(int t = 0; t < workers; t++) threads[t] = std::thread([&, t] {
    ready.fetch_add(1, std::memory_order_release);
    while(!begin.load(std::memory_order_acquire)) std::this_thread::yield();
    for(int i = 0; i < copies; i++) {
      OPDS *pin = nullptr;
      OPCODE_COPY_STATUS status = opcode_dataspace_acquire_copy(
        csound, capturedObject, ctx, &pin, nullptr, nullptr, nullptr, nullptr);
      if(status != OPCODE_COPY_OK || pin == nullptr) failures[t]++;
      if(pin != nullptr)
        opcode_dataspace_release_acquired(csound, nullptr, pin, 0);
    }
  });
  while(ready.load(std::memory_order_acquire) != workers)
    std::this_thread::yield();
  begin.store(true, std::memory_order_release);
  for(auto &thread : threads) thread.join();
  int failed = 0;
  for(int count : failures) failed += count;
  EXPECT_EQ(failed, 0);
}

}

