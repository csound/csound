#define __BUILDING_LIBCSOUND
#include "gtest/gtest.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>
#include "csound.h"
#include "csoundCore.h"
#include "csdl.h"
#include "opcode.h"
#include "pstream.h"
#include "csound_standard_types.h"
#include "csound_type_system.h"

extern "C" int32_t csound_cleanup(CSOUND *);
extern "C" int32_t perform_buffer(CSOUND *);

/* Synthetic AOP arguments must still be laid out like Csound variables:
   create()'s overload selection calls csoundGetTypeForArg() on the argument,
   which reads the CS_TYPE pointer stored before the value slot. A bare
   cs_float on the stack has no such header and is a buffer underflow. */
static_assert(offsetof(CS_VAR_MEM, value) == CS_VAR_TYPE_OFFSET,
              "CS_VAR_MEM must match csoundGetTypeForArg's layout");

namespace {
OPCODEOBJ *capturedObject = nullptr;
OPCODEOBJ *capturedSecondObject = nullptr;
INSDS *capturedCaller = nullptr;
INSDS *firstBindingNote = nullptr;
INSDS *secondBindingNote = nullptr;
int firstBindingRefCount = -1;
int firstBindingRefCountAfterRebind = -1;
int secondBindingRefCount = -1;
int creatorBaselineRefCount = -1;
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
std::atomic<OPCODEOBJ *> capturedRealtimeObject{nullptr};
int32_t captureOpcode(CSOUND *, CaptureOpcode *p) {
  capturedObject = p->object;
  capturedCaller = p->h.insdshead;
  return OK;
}
int32_t captureRealtimeOpcode(CSOUND *, CaptureOpcode *p) {
  capturedRealtimeObject.store(p->object, std::memory_order_release);
  return OK;
}
int32_t captureSecondOpcode(CSOUND *, CaptureOpcode *p) {
  capturedSecondObject = p->object;
  return OK;
}
int32_t captureBindingCounts(CSOUND *, CaptureOpcode *p) {
  capturedObject = p->object;
  if(firstBindingNote == nullptr) {
    firstBindingNote = p->h.insdshead;
    firstBindingRefCount = firstBindingNote->async_ref_count;
  }
  else {
    secondBindingNote = p->h.insdshead;
    firstBindingRefCountAfterRebind = firstBindingNote->async_ref_count;
    secondBindingRefCount = secondBindingNote->async_ref_count;
  }
  return OK;
}
struct CaptureCreatorContext { OPDS h; };
int32_t captureCreatorBaseline(CSOUND *, CaptureCreatorContext *p) {
  capturedCaller = p->h.insdshead;
  creatorBaselineRefCount = capturedCaller->async_ref_count;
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
CSOUND *reclaimCountTarget = nullptr;
int reclaimNonemptyCalls = 0;
int reclaimEmptyCalls = 0;

void countReclaimList(CSOUND *csound, void *list) {
  if(csound != reclaimCountTarget) return;
  if(list != nullptr) ++reclaimNonemptyCalls;
  else ++reclaimEmptyCalls;
}

void pauseReclaim(CSOUND *csound, void *list) {
  if(csound != reclaimTarget) return;
  std::unique_lock<std::mutex> lock(reclaimMutex);
  reclaimHadNode = list != nullptr;
  reclaimTaken = true;
  reclaimCv.notify_one();
  reclaimCv.wait(lock, [] { return reclaimResume; });
}
OPDS *lateFreeSpare = nullptr;
bool lateFreeRequested = false;
void requestSpareFreeDuringReclaim(CSOUND *csound, void *list) {
  if(list == nullptr || capturedObject == nullptr ||
     capturedObject->spare == nullptr) return;
  lateFreeSpare = (OPDS *) capturedObject->spare;
  opcode_dataspace_release_spare(csound, capturedObject);
  lateFreeRequested = true;
  opcode_set_reclaim_hook(nullptr);
}
struct ReclaimHookGuard {
  ~ReclaimHookGuard() { opcode_set_reclaim_hook(nullptr); }
};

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

int acquireJumpCalls = 0;
void jumpDuringReadAcquire(CSOUND *csound, OPCODEOBJ *obj, OPDS *) {
  if(obj != capturedObject) return;
  opcode_set_acquire_hook(nullptr);
  ++acquireJumpCalls;
  csound->LongJmp(csound, 1);
}

int infoJumpCalls = 0;
bool infoJumpArmed = false;
void jumpOnOpcodeInfoMessage(CSOUND *csound, int32_t, const char *format,
                             va_list args) {
  if(!infoJumpArmed) return;
  char message[256];
  vsnprintf(message, sizeof(message), format, args);
  if(strstr(message, "out-types:") == nullptr) return;
  infoJumpArmed = false;
  ++infoJumpCalls;
  csound->LongJmp(csound, 1);
}

int copyContextJumpCalls = 0;
bool copyContextJumpArmed = false;
std::string copyContextObservedMessage;
void jumpOnCopyContextWarning(CSOUND *csound, int32_t, const char *format,
                              va_list args) {
  if(!copyContextJumpArmed) return;
  char message[256];
  vsnprintf(message, sizeof(message), format, args);
  copyContextObservedMessage += message;
  if(strstr(message, "no valid context for opcode object") == nullptr) return;
  copyContextJumpArmed = false;
  ++copyContextJumpCalls;
  csound->LongJmp(csound, 1);
}

int32_t copy_with_null_context(CSOUND *csound, CaptureOpcode *p) {
  OPDS *pin = nullptr;
  OPCODE_COPY_STATUS status = opcode_dataspace_acquire_copy(
    csound, p->object, nullptr, &pin, nullptr, nullptr, nullptr, nullptr);
  if(pin != nullptr) opcode_dataspace_release_acquired(csound, nullptr, pin, 0);
  return status == OPCODE_COPY_CONTEXT ? OK : NOTOK;
}

int32_t copy_with_valid_context(CSOUND *csound, CaptureOpcode *p) {
  OPDS *pin = nullptr;
  OPCODE_COPY_STATUS status = opcode_dataspace_acquire_copy(
    csound, p->object, p->h.insdshead, &pin,
    nullptr, nullptr, nullptr, nullptr);
  if(pin != nullptr) opcode_dataspace_release_acquired(csound, nullptr, pin, 0);
  return status == OPCODE_COPY_OK ? OK : NOTOK;
}

int copyBaselineRefcount = 0;
int32_t capture_copy_baseline(CSOUND *, CaptureOpcode *p) {
  capturedObject = p->object;
  copyBaselineRefcount = opcode_dataspace_refcount(p->object->dataspace);
  return OK;
}

OPDS *skipPinAcquired = nullptr;
int32_t jump_with_skip_pin(CSOUND *csound, CaptureOpcode *p) {
  OPTXT optext{};
  OPRUN run{};
  run.h.optext = &optext;
  run.args[1] = (cs_float *) p->object;
  skipPinAcquired = opcode_run_dataspace_acquire(csound, &run.h, 0);
  if(skipPinAcquired == nullptr) return NOTOK;
  csound->LongJmp(csound, 1);
  return NOTOK;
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

struct JumpProbe {
  OPDS h;
  cs_float *code;
};

int32_t jump_probe(CSOUND *csound, JumpProbe *p) {
  csound->LongJmp(csound, (int32_t) *p->code);
  return NOTOK;
}

int nativeScopeSeedCalls = 0;
bool nativeScopeSeedArmed = false;
int32_t jump_native_once(CSOUND *csound, JumpProbe *) {
  ++nativeScopeSeedCalls;
  if(nativeScopeSeedArmed) {
    nativeScopeSeedArmed = false;
    csound->LongJmp(csound, 1);
  }
  return OK;
}

int deinitJumpCalls = 0;
bool deinitJumpArmed = false;
int32_t deinit_jump_probe(CSOUND *csound, JumpProbe *) {
  ++deinitJumpCalls;
  if(deinitJumpArmed) {
    deinitJumpArmed = false;
    csound->LongJmp(csound, 1);
  }
  return OK;
}

int32_t init_jump_probe(CSOUND *, JumpProbe *) { return OK; }

struct JumpValueProbe { OPDS h; cs_float *value, *input; };
void jump_value_init_memory(CSOUND *, CS_VARIABLE *var, cs_float *memblock) {
  memset(memblock, 0, var->memBlockSize);
}
CS_VARIABLE *jump_value_create(void *cs, const CS_TYPE *, const void *,
                               INSDS *ctx) {
  CSOUND *csound = (CSOUND *) cs;
  CS_VARIABLE *var = (CS_VARIABLE *) csound->Calloc(csound, sizeof(*var));
  if(var == nullptr) return nullptr;
  var->memBlockSize = CS_FLOAT_ALIGN(sizeof(cs_float));
  var->initializeVariableMemory = jump_value_init_memory;
  var->ctx = ctx;
  return var;
}
int jumpValueCopies = 0;
void jump_value_copy(CSOUND *csound, const CS_TYPE *, void *, const void *,
                     INSDS *) {
  ++jumpValueCopies;
  csound->LongJmp(csound, 1);
}
const CS_TYPE jumpValueType = {
  (char *) "JumpValue", (char *) "jump value", CS_ARG_TYPE_BOTH,
  jump_value_create, jump_value_copy, NULL, NULL, 0
};
int32_t jump_value_probe_init(CSOUND *, JumpValueProbe *p) {
  *p->value = *p->input;
  return OK;
}

struct NativeReadProbe { OPDS h; cs_float *value, *input; };
std::mutex nativeReadMutex;
std::condition_variable nativeReadCv;
bool nativeReadPaused = false;
bool nativeReadResume = false;
std::atomic<int> nativeReadDeinitCalls{0};
std::atomic<int> nativeReadDeinitValue{-1};
CS_VARIABLE *native_read_create(void *cs, const CS_TYPE *, const void *,
                                INSDS *ctx) {
  CSOUND *csound = (CSOUND *) cs;
  CS_VARIABLE *var = (CS_VARIABLE *) csound->Calloc(csound, sizeof(*var));
  if(var == nullptr) return nullptr;
  var->memBlockSize = CS_FLOAT_ALIGN(sizeof(char *));
  var->initializeVariableMemory = jump_value_init_memory;
  var->ctx = ctx;
  return var;
}
void native_read_copy(CSOUND *, const CS_TYPE *, void *dest, const void *src,
                      INSDS *) {
  {
    std::unique_lock<std::mutex> lock(nativeReadMutex);
    nativeReadPaused = true;
    nativeReadCv.notify_all();
    nativeReadCv.wait(lock, [] { return nativeReadResume; });
  }
  char *payload;
  memcpy(&payload, src, sizeof(payload));
  EXPECT_EQ(*payload, 42);
  memcpy(dest, &payload, sizeof(payload));
}
const CS_TYPE nativeReadType = {
  (char *) "NativeRead", (char *) "native read", CS_ARG_TYPE_BOTH,
  native_read_create, native_read_copy, NULL, NULL, 0
};
int32_t native_read_probe_init(CSOUND *csound, NativeReadProbe *p) {
  char *payload = (char *) csound->Malloc(csound, 1);
  if(payload == nullptr) return NOTOK;
  *payload = 42;
  memcpy(p->value, &payload, sizeof(payload));
  return OK;
}
int32_t native_read_probe_end(CSOUND *csound, NativeReadProbe *p) {
  char *payload;
  memcpy(&payload, p->value, sizeof(payload));
  if(payload == nullptr) {
    nativeReadDeinitValue.store(-2);
    return NOTOK;
  }
  nativeReadDeinitValue.store(*payload);
  csound->Free(csound, payload);
  nativeReadDeinitCalls.fetch_add(1);
  return OK;
}

struct NativeExclusiveProbe { OPDS h; cs_float *value, *input; };
std::mutex nativeExclusiveMutex;
std::condition_variable nativeExclusiveCv;
bool nativeExclusiveBlock = false;
bool nativeExclusiveEntered = false;
bool nativeExclusiveRelease = false;
std::atomic<int> nativeExclusiveCalls{0};
int32_t native_exclusive_probe_perf(CSOUND *, NativeExclusiveProbe *p) {
  nativeExclusiveCalls.fetch_add(1);
  {
    std::unique_lock<std::mutex> lock(nativeExclusiveMutex);
    if(nativeExclusiveBlock && !nativeExclusiveEntered) {
      nativeExclusiveEntered = true;
      nativeExclusiveCv.notify_all();
      nativeExclusiveCv.wait(lock, [] { return nativeExclusiveRelease; });
    }
  }
  *p->value = 1;
  return OK;
}

std::atomic<OPRUN *> nativeNestedTarget{nullptr};
std::atomic<int> nativeNestedCalls{0};
int32_t native_nested_probe_perf(CSOUND *csound, NativeExclusiveProbe *p) {
  nativeNestedCalls.fetch_add(1);
  OPRUN *target = nativeNestedTarget.load();
  int32_t result = target != nullptr ? opcode_object_perf(csound, target) : OK;
  *p->value = result == OK ? 1 : 0;
  return result;
}

/* An element of an Opcode[] run copies its input, after the test's hook. */
struct ArrayRunProbe { OPDS h; cs_float *value, *input; };
std::function<int32_t(CSOUND *, ArrayRunProbe *)> arrayRunHook;
int32_t array_run_probe_perf(CSOUND *csound, ArrayRunProbe *p) {
  const int32_t result = arrayRunHook ? arrayRunHook(csound, p) : OK;
  *p->value = *p->input;
  return result;
}
struct ArrayRunHookGuard {
  ~ArrayRunHookGuard() { arrayRunHook = nullptr; }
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
  csoundEventString(csound, "i 1 0 1\ne\n", 0);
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
  EXPECT_EQ(opcode_dataspace_acquire_copy(
    csound, &dest, dest.dataspace->insdshead, nullptr,
    nullptr, nullptr, nullptr, nullptr), OPCODE_COPY_BUSY);
  EXPECT_EQ(opcode_dataspace_refcount(dest.dataspace), refs);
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
  CS_VAR_MEM overload{&CS_VAR_TYPE_I, 0};
  AOP calls[2]{};
  for(int i = 0; i < 2; ++i) {
    AOP &call = calls[i];
    call.r = reinterpret_cast<cs_float *>(&created);
    call.a = reinterpret_cast<cs_float *>(&refs[i]);
    call.b = &overload.value;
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
  EXPECT_EQ(opcode_dataspace_refcount(created.dataspace),
            publishedEntry->useropinfo != nullptr ? 1 : 2);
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
  CS_VAR_MEM overload{&CS_VAR_TYPE_I, 0};
  AOP call{};
  call.r = reinterpret_cast<cs_float *>(&created);
  call.a = reinterpret_cast<cs_float *>(&ref);
  call.b = &overload.value;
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
  CS_VAR_MEM overload{&CS_VAR_TYPE_I, 0};
  AOP call{};
  call.r = reinterpret_cast<cs_float *>(capturedObject);
  call.a = reinterpret_cast<cs_float *>(&ref);
  call.b = &overload.value;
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
  EXPECT_EQ(reusePinCount, 3) << output;
  ASSERT_NE(reusePinnedOwner, nullptr);
  ASSERT_NE(reusePinnedDataspace, nullptr);
  EXPECT_NE(reusePinnedOwner->dataspace, reusePinnedDataspace);
  EXPECT_EQ(opcode_dataspace_refcount(reusePinnedDataspace), 2);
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

TEST_F(OpcodeRefcountTests, RecreateEndedNativeObjectGetsNewCreator) {
  capturedObject = nullptr;
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "instr 1\n"
    "  shared@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "  capture_opcode_object shared\n"
    "endin\n"
    "instr 2\n"
    "  shared = create(opcoderef(\"lincos\"))\n"
    "  result:k run shared, 0.5, 0, 10\n"
    "  printks \"recreated native: %g\\n\", 0, result\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.01\ni 2 0.05 0.02\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  for(int i = 0; i < 4; ++i)
    ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  opcode_dataspace_drain(csound);
  ASSERT_EQ(opcode_dataspace_refcount(capturedObject->dataspace), 1);
  EXPECT_EQ(opcode_udo_ended(capturedObject), 1);
  for(int i = 0; i < 5; ++i) {
    int result = csoundPerformKsmps(csound);
    ASSERT_TRUE(result == 0 || result == 1 || result == 2)
      << result << messages();
  }
  const std::string output = messages();
  EXPECT_EQ(csoundErrCnt(csound), 0) << output;
  EXPECT_NE(output.find("recreated native:"), std::string::npos) << output;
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
  EXPECT_EQ(opcode_dataspace_release(csound, capturedObject, 1), 2);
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

TEST_F(OpcodeRefcountTests, ReclaimProcessesRetiredSetpEntriesInBatches) {
  std::string code = std::string(header) +
    "object@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "instr 1\n"
    "  input:k init 1\n"
    "  start:k init 0\n"
    "  limit:k init 10\n"
    "  override:k init 5\n"
    "  result:k run object, input, start, limit\n";
  for(int i = 0; i < 256; ++i)
    code += "  setp object, 0, override\n";
  code += "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, code.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 1\n", 0);
  ReclaimHookGuard guard;
  reclaimCountTarget = csound;
  reclaimNonemptyCalls = 0;
  reclaimEmptyCalls = 0;
  opcode_set_reclaim_hook(countReclaimList);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_GE(reclaimNonemptyCalls, 1);
  const int before = reclaimNonemptyCalls;
  opcode_dataspace_reclaim(csound);
  EXPECT_EQ(reclaimNonemptyCalls, before + 1);
  for(int i = 0; i < 20 && reclaimEmptyCalls == 0; ++i)
    opcode_dataspace_reclaim(csound);
  EXPECT_GE(reclaimNonemptyCalls, 4);
  EXPECT_GT(reclaimEmptyCalls, 0);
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
  EXPECT_EQ(opcode_dataspace_refcount(capturedObject->dataspace), 2);
  opcode_native_creator_end(other, capturedObject->dataspace->insdshead);
  EXPECT_EQ(opcode_dataspace_release(other, capturedObject, 1), 1);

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
  CS_VAR_MEM overload{&CS_VAR_TYPE_I, 0};
  AOP call{};
  call.r = reinterpret_cast<cs_float *>(capturedObject);
  call.a = reinterpret_cast<cs_float *>(&ref);
  call.b = &overload.value;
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
  CS_VAR_MEM overload{&CS_VAR_TYPE_I, 0};
  AOP call{};
  call.r = reinterpret_cast<cs_float *>(capturedObject);
  call.a = reinterpret_cast<cs_float *>(&ref);
  call.b = &overload.value;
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

TEST_F(OpcodeRefcountTests, ContextCheckUsesCreatingRatesAfterInstanceReuse) {
  capturedObject = nullptr;
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "instr 1\n"
    "  setksmps 5\n"
    "  shared@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "  capture_opcode_object shared\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  OPDS *dataspace = capturedObject->dataspace;
  ASSERT_NE(dataspace, nullptr);
  INSDS *creator = dataspace->insdshead;
  ASSERT_NE(creator, nullptr);
  const cs_float originalEsr = creator->esr;
  const uint32_t originalKsmps = creator->ksmps;
  INSDS matching = {};
  matching.esr = originalEsr;
  matching.ksmps = originalKsmps;
  creator->esr = originalEsr * 2;
  creator->ksmps = originalKsmps + 1;
  EXPECT_EQ(context_check(csound, dataspace, &matching), OK);
  EXPECT_EQ(context_check(csound, dataspace, creator), NOTOK);
  creator->esr = originalEsr;
  creator->ksmps = originalKsmps;
}

TEST_F(OpcodeRefcountTests, SetpFSignalKeepsAuxiliaryChainWithStorage) {
  capturedObject = nullptr;
  capturedCaller = nullptr;
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  const std::string orchestra =
    "sr = 44100\nksmps = 32\n0dbfs = 1\n"
    "object@global:Opcode = create(opcoderef(\"pvsynth\"))\n"
    "instr 1\n"
    "  aSig oscili 0.1, 440\n"
    "  fSig pvsanal aSig, 128, 32, 128, 1\n"
    "  aOut run object, fSig\n"
    "  setp object, 0, fSig\n"
    "  capture_opcode_object object\n"
    "endin\n"
    "instr 2\n"
    "  aSig oscili 0.1, 440\n"
    "  fSig pvsanal aSig, 128, 32, 128, 1\n"
    "  aOut run object, fSig\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.01\ni 2 0.02 0.01\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  CallocCountGuard count(csound);
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_NE(capturedCaller, nullptr);
  ASSERT_NE(capturedObject->inargp, nullptr);
  ASSERT_NE(capturedObject->inargp[0], nullptr);
  const PVSDAT *saved = (const PVSDAT *) capturedObject->inargp[0];
  ASSERT_NE(saved->frame.auxp, nullptr);
  for(AUXCH *aux = capturedCaller->auxchp; aux != nullptr;
      aux = aux->nxtchp)
    EXPECT_NE(aux, &saved->frame);
  for(int i = 1; i < 20; ++i)
    ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  opcode_dataspace_reclaim(csound);
  saved = (const PVSDAT *) capturedObject->inargp[0];
  ASSERT_NE(saved, nullptr);
  void *savedFrame = saved->frame.auxp;
  ASSERT_NE(savedFrame, nullptr);
  ASSERT_EQ(liveCallocs.count(savedFrame), 1u);
  ASSERT_GE(saved->frame.size, (size_t)(saved->N + 2) * sizeof(cs_float32));
  const std::vector<uint8_t> frameBefore((const uint8_t *) savedFrame,
                                          (const uint8_t *) savedFrame +
                                            saved->frame.size);
  for(int i = 20; i < 35; ++i)
    ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  EXPECT_EQ(csoundErrCnt(csound), 0) << messages();
  ASSERT_EQ(capturedObject->inargp[0], (const cs_float *) saved);
  ASSERT_EQ(liveCallocs.count(savedFrame), 1u);
  EXPECT_EQ(memcmp(savedFrame, frameBefore.data(), frameBefore.size()), 0);
}

TEST_F(OpcodeRefcountTests, SetpRejectsShortFSignalFrameBeforeRebinding) {
  capturedObject = nullptr;
  capturedCaller = nullptr;
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  const std::string orchestra =
    "sr = 44100\nksmps = 32\n0dbfs = 1\n"
    "object@global:Opcode = create(opcoderef(\"pvsynth\"))\n"
    "instr 1\n"
    "  aSig oscili 0.1, 440\n"
    "  fSig pvsanal aSig, 128, 32, 128, 1\n"
    "  aOut run object, fSig\n"
    "  setp object, 0, fSig\n"
    "  capture_opcode_object object\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_NE(capturedCaller, nullptr);
  cs_float *bound = capturedObject->inargp[0];
  ASSERT_NE(bound, nullptr);

  struct FArgument { const CS_TYPE *type; PVSDAT value; };
  static_assert(offsetof(FArgument, value) == CS_VAR_TYPE_OFFSET);
  FArgument source = {};
  source.type = &CS_VAR_TYPE_F;
  source.value = *(const PVSDAT *) bound;
  cs_float index = 0;
  AOP call = {};
  call.h.insdshead = capturedCaller;
  call.h.optext = capturedObject->dataspace->optext;
  call.r = (cs_float *) capturedObject;
  call.a = &index;
  call.b = (cs_float *) &source.value;

  source.value.sliding = 1;
  source.value.NB = source.value.N / 2 + 1;
  source.value.frame.size = (size_t)(source.value.N + 2) * sizeof(cs_float32);
  EXPECT_NE(set_opcode_param(csound, &call), OK);
  EXPECT_EQ(capturedObject->inargp[0], bound);
  EXPECT_NE(messages().find("invalid f-signal frame"), std::string::npos);
}

TEST_F(OpcodeRefcountTests, LateSpareFreeNeedsFreshReclaimPass) {
  capturedObject = nullptr;
  lateFreeSpare = nullptr;
  lateFreeRequested = false;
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
  csoundEventString(csound, "i 1 0 0.1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_NE(capturedObject->dataspace, nullptr);
  EXPECT_EQ(opcode_dataspace_release(csound, capturedObject, 0), 0);
  ASSERT_NE(capturedObject->spare, nullptr);
  ReclaimHookGuard guard;
  opcode_set_reclaim_hook(requestSpareFreeDuringReclaim);
  opcode_dataspace_reclaim(csound);
  ASSERT_TRUE(lateFreeRequested) << messages();
  ASSERT_NE(lateFreeSpare, nullptr);
  EXPECT_EQ(opcode_dataspace_refcount(lateFreeSpare), 0);
  opcode_dataspace_reclaim(csound);
}

TEST_F(OpcodeRefcountTests, PerformanceJumpReleasesOpcodeCallback) {
  capturedObject = nullptr;
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "jump_perf_probe",
                               sizeof(JumpProbe), 0, "", "k",
                               NULL, (SUBR) jump_probe, NULL), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"jump_perf_probe\"))\n"
    "instr 1\n"
    "  capture_opcode_object shared\n"
    "  run shared, 1\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.05\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  EXPECT_NE(csoundPerformKsmps(csound), 0);
  ASSERT_NE(capturedObject, nullptr);
  EXPECT_EQ(opcode_dataspace_callback_depth(), 0);
  EXPECT_EQ(opcode_dataspace_refcount(capturedObject->dataspace), 2);
}

TEST_F(OpcodeRefcountTests, InitJumpReleasesOpcodeCallback) {
  capturedObject = nullptr;
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "jump_init_probe",
                               sizeof(JumpProbe), 0, "", "i",
                               (SUBR) jump_probe, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"jump_init_probe\"))\n"
    "instr 1\n"
    "  capture_opcode_object shared\n"
    "  init shared, 1\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.05\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  csoundPerformKsmps(csound);
  ASSERT_NE(capturedObject, nullptr);
  EXPECT_EQ(opcode_dataspace_callback_depth(), 0);
  EXPECT_EQ(opcode_dataspace_refcount(capturedObject->dataspace), 2);
}

TEST_F(OpcodeRefcountTests, SoleParcsNoteReinitJumpReachesBufferPerformance) {
#ifndef PARCS
  GTEST_SKIP() << "Requires PARCS";
#else
  capturedObject = nullptr;
  ASSERT_EQ(csoundSetOption(csound, "-j2"), 0);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, nullptr, nullptr), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "jump_init_probe",
                               sizeof(JumpProbe), 0, "", "i",
                               (SUBR) jump_probe, nullptr, nullptr), OK);
  const std::string orchestra = std::string(header) + R"(
shared@global:Opcode = create(opcoderef("jump_init_probe"))
instr 1
  capture_opcode_object shared
  kContinued init 1
  igoto startPerf
fail:
  init shared, 3
  rireturn
startPerf:
  reinit fail
  chnset kContinued, "continued"
endin
)";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.05\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  EXPECT_EQ(perform_buffer(csound), -3) << messages();
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_NE(capturedCaller, nullptr);
  EXPECT_EQ(csoundGetControlChannel(csound, "continued", nullptr), 0);
  EXPECT_EQ(capturedCaller->reinitflag, 0);
  EXPECT_EQ(ATOMIC_GET(csound->performance_epoch) & 1, 0);
  EXPECT_EQ(api_call_of(csound), nullptr);
  EXPECT_EQ(opcode_execution_phase(csound), OPCODE_IDLE);
  EXPECT_EQ(opcode_dataspace_callback_depth(), 0);
  EXPECT_EQ(opcode_dataspace_refcount(capturedObject->dataspace), 2);
#endif
}

TEST_F(OpcodeRefcountTests, DeinitJumpRequeuesRetiredDataspace) {
  deinitJumpCalls = 0;
  deinitJumpArmed = false;
  capturedObject = nullptr;
  CallocCountGuard allocationGuard(csound);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "jump_deinit_probe",
                               sizeof(JumpProbe), 0, "", "i",
                               (SUBR) init_jump_probe, NULL,
                               (SUBR) deinit_jump_probe), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"jump_deinit_probe\"))\n"
    "instr 1\n"
    "  init shared, 1\n"
    "  capture_opcode_object shared\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_EQ(opcode_dataspace_refcount(capturedObject->dataspace), 2);
  INSDS *creator = capturedObject->dataspace->insdshead;
  ASSERT_NE(creator, nullptr);
  opcode_dataspace_release(csound, capturedObject, 1);
  deinitJumpArmed = true;
  const int result = csoundPerformKsmps(csound);
  deinitJumpArmed = false;
  EXPECT_NE(result, 0);
  EXPECT_EQ(deinitJumpCalls, 1);
  const size_t allocationsAfterJump = liveCallocs.size();
  EXPECT_GT(allocationsAfterJump, 0u);
  opcode_native_creator_end(csound, creator);
  opcode_dataspace_drain(csound);
  EXPECT_LT(liveCallocs.size(), allocationsAfterJump);
  EXPECT_EQ(deinitJumpCalls, 1);
}

TEST_F(OpcodeRefcountTests, GetpJumpReleasesReadPin) {
  capturedObject = nullptr;
  jumpValueCopies = 0;
  ASSERT_EQ(csoundAddVariableType(csound, csoundGetTypePool(csound),
                                  &jumpValueType), 1);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "jump_value_probe",
                               sizeof(JumpValueProbe), 0, ":JumpValue;", "i",
                               (SUBR) jump_value_probe_init, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"jump_value_probe\"))\n"
    "instr 1\n"
    "  capture_opcode_object shared\n"
    "  value0:JumpValue init shared, 42\n"
    "  value:JumpValue getp shared, 0\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.05\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  csoundPerformKsmps(csound);
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_EQ(jumpValueCopies, 1);
  EXPECT_EQ(opcode_dataspace_callback_depth(), 0);
  EXPECT_EQ(opcode_dataspace_refcount(capturedObject->dataspace), 2);
}

TEST_F(OpcodeRefcountTests, GetpReadHoldsNativeDeinitUntilCopyEnds) {
  capturedObject = nullptr;
  nativeReadDeinitCalls.store(0);
  nativeReadDeinitValue.store(-1);
  {
    std::lock_guard<std::mutex> lock(nativeReadMutex);
    nativeReadPaused = false;
    nativeReadResume = false;
  }
  ASSERT_EQ(csoundAddVariableType(csound, csoundGetTypePool(csound),
                                  &nativeReadType), 1);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "native_read_probe",
                               sizeof(NativeReadProbe), 0, ":NativeRead;", "i",
                               (SUBR) native_read_probe_init, NULL,
                               (SUBR) native_read_probe_end), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"native_read_probe\"))\n"
    "instr 1\n"
    "  capture_opcode_object shared\n"
    "  value0:NativeRead init shared, 1\n"
    "  value:NativeRead getp shared, 0\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.05\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();

  int performResult = NOTOK;
  std::thread worker([&] { performResult = csoundPerformKsmps(csound); });
  bool paused;
  {
    std::unique_lock<std::mutex> lock(nativeReadMutex);
    paused = nativeReadCv.wait_for(lock, std::chrono::seconds(5),
                                   [] { return nativeReadPaused; });
  }
  if(paused && capturedObject != nullptr) {
    INSDS *creator = capturedObject->dataspace->insdshead;
    EXPECT_NE(creator, nullptr);
    if(creator != nullptr) {
      EXPECT_EQ(opcode_native_creator_begin_turnoff(csound, creator), 1);
      opcode_native_creator_end(csound, creator);
      opcode_dataspace_reclaim(csound);
      EXPECT_EQ(nativeReadDeinitCalls.load(), 0);
    }
  }
  {
    std::lock_guard<std::mutex> lock(nativeReadMutex);
    nativeReadResume = true;
  }
  nativeReadCv.notify_all();
  worker.join();
  ASSERT_TRUE(paused) << messages();
  ASSERT_NE(capturedObject, nullptr);
  EXPECT_EQ(performResult, 0) << messages();
  opcode_dataspace_reclaim(csound);
  EXPECT_EQ(nativeReadDeinitCalls.load(), 1);
  EXPECT_EQ(nativeReadDeinitValue.load(), 42);
}

TEST_F(OpcodeRefcountTests, NativeDeinitKeepsLastBindingNoteAlive) {
  capturedObject = nullptr;
  capturedCaller = nullptr;
  nativeReadDeinitCalls.store(0);
  nativeReadDeinitValue.store(-1);
  ASSERT_EQ(csoundAddVariableType(csound, csoundGetTypePool(csound),
                                  &nativeReadType), 1);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "native_read_probe",
                               sizeof(NativeReadProbe), 0, ":NativeRead;", "i",
                               (SUBR) native_read_probe_init, NULL,
                               (SUBR) native_read_probe_end), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"native_read_probe\"))\n"
    "instr 1\n"
    "  if p4 == 1 then\n"
    "    value:NativeRead init shared, 1\n"
    "  endif\n"
    "  capture_opcode_object shared\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.01 1\ni 1 0.05 0.01 0\ne 0.09\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  for(int i = 0; i < 4; ++i)
    ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  INSDS *firstBinder = capturedCaller;
  ASSERT_NE(firstBinder, nullptr);
  EXPECT_EQ(firstBinder->actflg, 0);
  for(int i = 0; i < 4; ++i) {
    int result = csoundPerformKsmps(csound);
    ASSERT_TRUE(result == 0 || result == 1 || result == 2)
      << result << messages();
  }
  ASSERT_NE(capturedCaller, nullptr);
  EXPECT_NE(capturedCaller, firstBinder);
  INSDS *creator = capturedObject->dataspace->insdshead;
  ASSERT_NE(creator, nullptr);
  opcode_native_creator_end(csound, creator);
  opcode_dataspace_drain(csound);
  EXPECT_EQ(nativeReadDeinitCalls.load(), 1);
  EXPECT_EQ(nativeReadDeinitValue.load(), 42);
  EXPECT_EQ(csoundErrCnt(csound), 0) << messages();
}

TEST_F(OpcodeRefcountTests, NativeBindingPinMovesOnRebindAndDropsAfterDeinit) {
  capturedObject = nullptr;
  firstBindingNote = nullptr;
  secondBindingNote = nullptr;
  firstBindingRefCount = -1;
  firstBindingRefCountAfterRebind = -1;
  secondBindingRefCount = -1;
  setpDeinitCalls = 0;
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_binding_counts",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureBindingCounts, NULL, NULL), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "setp_deinit_probe",
                               sizeof(SetpDeinitProbe), 0, "k", "k",
                               (SUBR) setp_deinit_probe_run,
                               (SUBR) setp_deinit_probe_run,
                               (SUBR) setp_deinit_probe_end), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"setp_deinit_probe\"))\n"
    "instr 1\n"
    "  given:k init p4\n"
    "  value:k init shared, given\n"
    "  capture_binding_counts shared\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.01 1\ni 1 0.05 0.1 2\ne 0.2\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(firstBindingNote, nullptr);
  EXPECT_EQ(firstBindingRefCount, 1);
  for(int i = 0; i < 10 && secondBindingNote == nullptr; ++i)
    ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(secondBindingNote, nullptr) << messages();
  ASSERT_NE(capturedObject, nullptr);
  EXPECT_NE(secondBindingNote, firstBindingNote);
  EXPECT_EQ(firstBindingRefCountAfterRebind, firstBindingRefCount - 1);
  EXPECT_EQ(secondBindingRefCount, 1);
  EXPECT_EQ(opcode_dataspace_release(csound, capturedObject, 1), 1);
  opcode_dataspace_drain(csound);
  EXPECT_EQ(setpDeinitCalls, 1);
  EXPECT_EQ(secondBindingNote->async_ref_count,
            secondBindingRefCount - 1);
  EXPECT_EQ(csoundErrCnt(csound), 0) << messages();
}

TEST_F(OpcodeRefcountTests, CleanupRunsNativeDeinitBeforeReset) {
  setpDeinitCalls = 0;
  setpDeinitValue = 0;
  ASSERT_EQ(csoundAppendOpcode(csound, "setp_deinit_probe",
                               sizeof(SetpDeinitProbe), 0, "k", "k",
                               (SUBR) setp_deinit_probe_run,
                               (SUBR) setp_deinit_probe_run,
                               (SUBR) setp_deinit_probe_end), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"setp_deinit_probe\"))\n"
    "instr 1\n"
    "  given:k init 7\n"
    "  value:k init shared, given\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  EXPECT_EQ(setpDeinitCalls, 0);
  EXPECT_EQ(csound_cleanup(csound), 0) << messages();
  EXPECT_EQ(setpDeinitCalls, 1);
  EXPECT_DOUBLE_EQ(setpDeinitValue, 7);
  EXPECT_EQ(csoundErrCnt(csound), 0) << messages();
}

TEST_F(OpcodeRefcountTests, DeleteReleasesNativeCreatorBeforeNoteTurnoff) {
  capturedObject = nullptr;
  capturedCaller = nullptr;
  creatorBaselineRefCount = -1;
  setpDeinitCalls = 0;
  setpDeinitValue = 0;
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_creator_baseline",
                               sizeof(CaptureCreatorContext), 0, "", "",
                               (SUBR) captureCreatorBaseline, NULL, NULL), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "setp_deinit_probe",
                               sizeof(SetpDeinitProbe), 0, "k", "k",
                               (SUBR) setp_deinit_probe_run,
                               (SUBR) setp_deinit_probe_run,
                               (SUBR) setp_deinit_probe_end), OK);
  const std::string orchestra = std::string(header) +
    "instr 1\n"
    "  capture_creator_baseline\n"
    "  object:Opcode = create(opcoderef(\"setp_deinit_probe\"))\n"
    "  given:k init 7\n"
    "  value:k init object, given\n"
    "  capture_opcode_object object\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_NE(capturedCaller, nullptr);
  ASSERT_NE(capturedObject->dataspace, nullptr);
  OPDS *dataspace = capturedObject->dataspace;
  EXPECT_EQ(capturedCaller->actflg, 1);
  EXPECT_EQ(creatorBaselineRefCount, 0);
  EXPECT_EQ(capturedCaller->async_ref_count, creatorBaselineRefCount + 2);
  EXPECT_EQ(opcode_dataspace_refcount(dataspace), 2);

  AOP deletion{};
  deletion.r = (cs_float *) capturedObject;
  ASSERT_EQ(opcode_delete(csound, &deletion), OK);
  EXPECT_EQ(opcode_dataspace_refcount(dataspace), 1);
  opcode_dataspace_reclaim(csound);
  opcode_dataspace_reclaim(csound);
  EXPECT_EQ(setpDeinitCalls, 1);
  EXPECT_DOUBLE_EQ(setpDeinitValue, 7);
  EXPECT_EQ(capturedCaller->actflg, 1);
  EXPECT_EQ(capturedCaller->async_ref_count, creatorBaselineRefCount);
  EXPECT_EQ(opcode_dataspace_refcount(dataspace), 0);
  opcode_dataspace_drain(csound);
  EXPECT_EQ(csoundErrCnt(csound), 0) << messages();
}

TEST_F(OpcodeRefcountTests, NativeDropAndReclaimDoNotWaitForAsyncLock) {
  capturedObject = nullptr;
  capturedCaller = nullptr;
  capturedRealtimeObject.store(nullptr, std::memory_order_relaxed);
  creatorBaselineRefCount = -1;
  ASSERT_EQ(csoundSetOption(csound, "--realtime"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_creator_baseline",
                               sizeof(CaptureCreatorContext), 0, "", "",
                               (SUBR) captureCreatorBaseline, NULL, NULL), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureRealtimeOpcode, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "instr 1\n"
    "  capture_creator_baseline\n"
    "  object:Opcode = create(opcoderef(\"lincos\"))\n"
    "  capture_opcode_object object\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  for(int i = 0; i < 1000; ++i) {
    if(capturedRealtimeObject.load(std::memory_order_acquire) != nullptr)
      break;
    ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
    csoundSleep(1);
  }
  OPCODEOBJ *object = capturedRealtimeObject.load(std::memory_order_acquire);
  ASSERT_NE(object, nullptr);
  ASSERT_NE(capturedCaller, nullptr);
  ASSERT_NE(object->dataspace, nullptr);
  ASSERT_TRUE(csound->realtime_locks_initialized);
  OPDS *dataspace = object->dataspace;
  AOP deletion{};
  deletion.r = (cs_float *) object;
  auto completesWhileAsyncLockHeld = [&](auto work) {
    std::atomic<bool> started{false};
    std::atomic<bool> finished{false};
    csoundSpinLock(&csound->async_ref_spinlock);
    std::thread worker([&] {
      started.store(true, std::memory_order_release);
      work();
      finished.store(true, std::memory_order_release);
    });
    while(!started.load(std::memory_order_acquire))
      std::this_thread::yield();
    const auto deadline = std::chrono::steady_clock::now() +
      std::chrono::seconds(1);
    while(!finished.load(std::memory_order_acquire) &&
          std::chrono::steady_clock::now() < deadline)
      std::this_thread::yield();
    const bool completed = finished.load(std::memory_order_acquire);
    csoundSpinUnLock(&csound->async_ref_spinlock);
    worker.join();
    return completed;
  };
  int32_t deleteResult = NOTOK;
  EXPECT_TRUE(completesWhileAsyncLockHeld([&] {
    deleteResult = opcode_delete(csound, &deletion);
  }));
  ASSERT_EQ(deleteResult, OK) << messages();
  EXPECT_EQ(opcode_dataspace_refcount(dataspace), 1);
  opcode_dataspace_reclaim(csound);
  EXPECT_EQ(capturedCaller->async_ref_count, creatorBaselineRefCount + 1);
  EXPECT_TRUE(completesWhileAsyncLockHeld([&] {
    opcode_dataspace_reclaim(csound);
  }));
  EXPECT_EQ(capturedCaller->async_ref_count, creatorBaselineRefCount + 1);
  opcode_dataspace_drain(csound);
  EXPECT_EQ(capturedCaller->async_ref_count, creatorBaselineRefCount);
  EXPECT_EQ(csoundErrCnt(csound), 0) << messages();
}

TEST_F(OpcodeRefcountTests, RepeatedNativeCreateDeleteReclaimsBeforeTurnoff) {
  capturedObject = nullptr;
  capturedCaller = nullptr;
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "instr 1\n"
    "  object:Opcode = create(opcoderef(\"lincos\"))\n"
    "  capture_opcode_object object\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 100\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_NE(capturedCaller, nullptr);
  ASSERT_NE(capturedObject->dataspace, nullptr);
  OENTRY *entry = capturedObject->dataspace->optext->t.oentry;
  struct OneEntry { int32_t count; OENTRY *entries[1]; } table{1, {entry}};
  OPCODEREF ref{reinterpret_cast<OENTRIES *>(&table), 0};
  CS_VAR_MEM overload{&CS_VAR_TYPE_I, 0};
  AOP call{};
  call.r = reinterpret_cast<cs_float *>(capturedObject);
  call.a = reinterpret_cast<cs_float *>(&ref);
  call.b = &overload.value;
  call.h.insdshead = capturedCaller;
  AOP deletion{};
  deletion.r = reinterpret_cast<cs_float *>(capturedObject);

  CallocCountGuard allocationGuard(csound);
  size_t afterWarmup = 0;
  for(int i = 0; i < 128; ++i) {
    ASSERT_EQ(opcode_delete(csound, &deletion), OK) << messages();
    opcode_dataspace_reclaim(csound);
    opcode_dataspace_reclaim(csound);
    ASSERT_EQ(create_opcode_simple(csound, &call), OK) << messages();
    ASSERT_EQ(capturedCaller->actflg, 1);
    if(i == 15) afterWarmup = liveCallocs.size();
  }
  EXPECT_LE(liveCallocs.size(), afterWarmup + 8);
  EXPECT_EQ(csoundErrCnt(csound), 0) << messages();
}

TEST_F(OpcodeRefcountTests, NativeObjectRunsDuringReleaseStage) {
  const std::string orchestra = std::string(header) +
    "instr 1\n"
    "  xtratim 0.04\n"
    "  object:Opcode = create(opcoderef(\"lincos\"))\n"
    "  result:k run object, 0.5, 0, 10\n"
    "  printks \"native release run: %g\\n\", 0, result\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.02\ne 0.08\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  int result = 0;
  for(int i = 0; i < 12 && result == 0; ++i)
    result = csoundPerformKsmps(csound);
  const std::string output = messages();
  EXPECT_EQ(csoundErrCnt(csound), 0) << output;
  EXPECT_NE(output.find("native release run:"), std::string::npos) << output;
}

TEST_F(OpcodeRefcountTests, ContendedNativeRunWaitsForCurrentCallback) {
  capturedObject = nullptr;
  capturedCaller = nullptr;
  nativeExclusiveCalls.store(0);
  {
    std::lock_guard<std::mutex> lock(nativeExclusiveMutex);
    nativeExclusiveBlock = false;
    nativeExclusiveEntered = false;
    nativeExclusiveRelease = false;
  }
  ASSERT_EQ(csoundAppendOpcode(csound, "native_exclusive_probe",
                               sizeof(NativeExclusiveProbe), 0, "k", "k",
                               nullptr, (SUBR) native_exclusive_probe_perf,
                               nullptr), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, nullptr, nullptr), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"native_exclusive_probe\"))\n"
    "instr 1\n"
    "  capture_opcode_object shared\n"
    "  value:k run shared, 0\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_NE(capturedCaller, nullptr);
  ASSERT_NE(capturedObject->outargp, nullptr);
  ASSERT_NE(capturedObject->inargp, nullptr);
  ASSERT_EQ(nativeExclusiveCalls.load(), 1);

  OPTXT runText{};
  runText.t.outArgCount = 1;
  runText.t.inArgCount = 2;
  OPRUN firstCall{};
  firstCall.h.optext = &runText;
  firstCall.h.insdshead = capturedCaller;
  firstCall.args[0] = capturedObject->outargp[0];
  firstCall.args[1] = reinterpret_cast<cs_float *>(capturedObject);
  firstCall.args[2] = capturedObject->inargp[0];
  OPRUN secondCall = firstCall;
  {
    std::lock_guard<std::mutex> lock(nativeExclusiveMutex);
    nativeExclusiveBlock = true;
  }
  const int baseRefcount = opcode_dataspace_refcount(capturedObject->dataspace);
  int32_t firstResult = NOTOK, secondResult = NOTOK;
  std::thread first([&] { firstResult = opcode_object_perf(csound, &firstCall); });
  bool entered;
  {
    std::unique_lock<std::mutex> lock(nativeExclusiveMutex);
    entered = nativeExclusiveCv.wait_for(lock, std::chrono::seconds(5),
                                          [] { return nativeExclusiveEntered; });
  }
  if(entered) {
    std::atomic<bool> secondStarted{false};
    std::atomic<bool> secondDone{false};
    std::thread second([&] {
      secondStarted.store(true, std::memory_order_release);
      secondResult = opcode_object_perf(csound, &secondCall);
      secondDone.store(true, std::memory_order_release);
    });
    while(!secondStarted.load(std::memory_order_acquire))
      std::this_thread::yield();
    const auto deadline = std::chrono::steady_clock::now() +
      std::chrono::seconds(5);
    while(opcode_dataspace_refcount(capturedObject->dataspace) <
            baseRefcount + 2 &&
          !secondDone.load(std::memory_order_acquire) &&
          std::chrono::steady_clock::now() < deadline)
      std::this_thread::yield();
    const bool secondAcquired =
      opcode_dataspace_refcount(capturedObject->dataspace) >=
        baseRefcount + 2;
    if(secondAcquired)
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const bool finishedBeforeRelease =
      secondDone.load(std::memory_order_acquire);
    const int callsBeforeRelease = nativeExclusiveCalls.load();
    {
      std::lock_guard<std::mutex> lock(nativeExclusiveMutex);
      nativeExclusiveRelease = true;
    }
    nativeExclusiveCv.notify_all();
    first.join();
    second.join();
    EXPECT_TRUE(secondAcquired) << messages();
    EXPECT_FALSE(finishedBeforeRelease) << messages();
    EXPECT_EQ(callsBeforeRelease, 2);
  }
  else {
    {
      std::lock_guard<std::mutex> lock(nativeExclusiveMutex);
      nativeExclusiveRelease = true;
    }
    nativeExclusiveCv.notify_all();
    first.join();
  }
  ASSERT_TRUE(entered) << messages();
  EXPECT_EQ(firstResult, OK) << messages();
  EXPECT_EQ(secondResult, OK) << messages();
  EXPECT_EQ(nativeExclusiveCalls.load(), 3);
  EXPECT_EQ(csoundErrCnt(csound), 0) << messages();
}

TEST_F(OpcodeRefcountTests, RealtimeContendedNativeRunReportsBusy) {
  capturedObject = nullptr;
  capturedCaller = nullptr;
  nativeExclusiveCalls.store(0);
  {
    std::lock_guard<std::mutex> lock(nativeExclusiveMutex);
    nativeExclusiveBlock = false;
    nativeExclusiveEntered = false;
    nativeExclusiveRelease = false;
  }
  ASSERT_EQ(csoundAppendOpcode(csound, "native_exclusive_probe",
                               sizeof(NativeExclusiveProbe), 0, "k", "k",
                               nullptr, (SUBR) native_exclusive_probe_perf,
                               nullptr), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, nullptr, nullptr), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"native_exclusive_probe\"))\n"
    "instr 1\n"
    "  capture_opcode_object shared\n"
    "  value:k run shared, 0\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_NE(capturedCaller, nullptr);

  OPTXT runText{};
  runText.t.outArgCount = 1;
  runText.t.inArgCount = 2;
  OPRUN firstCall{};
  firstCall.h.optext = &runText;
  firstCall.h.insdshead = capturedCaller;
  firstCall.args[0] = capturedObject->outargp[0];
  firstCall.args[1] = reinterpret_cast<cs_float *>(capturedObject);
  firstCall.args[2] = capturedObject->inargp[0];
  OPRUN secondCall = firstCall;

  const int baseRefs = opcode_dataspace_refcount(capturedObject->dataspace);
  OPARMS *params = const_cast<OPARMS *>(csoundGetParams(csound));
  params->realtime = 1;
  {
    std::lock_guard<std::mutex> lock(nativeExclusiveMutex);
    nativeExclusiveBlock = true;
  }
  int32_t firstResult = NOTOK, secondResult = OK;
  std::thread first([&] { firstResult = opcode_object_perf(csound, &firstCall); });
  bool entered;
  {
    std::unique_lock<std::mutex> lock(nativeExclusiveMutex);
    entered = nativeExclusiveCv.wait_for(lock, std::chrono::seconds(5),
                                          [] { return nativeExclusiveEntered; });
  }
  bool finishedBeforeRelease = false;
  if(entered) {
    std::atomic<bool> secondDone{false};
    std::thread second([&] {
      secondResult = opcode_object_perf(csound, &secondCall);
      secondDone.store(true, std::memory_order_release);
    });
    const auto deadline = std::chrono::steady_clock::now() +
      std::chrono::seconds(5);
    while(!secondDone.load(std::memory_order_acquire) &&
          std::chrono::steady_clock::now() < deadline)
      std::this_thread::yield();
    finishedBeforeRelease = secondDone.load(std::memory_order_acquire);
    {
      std::lock_guard<std::mutex> lock(nativeExclusiveMutex);
      nativeExclusiveRelease = true;
    }
    nativeExclusiveCv.notify_all();
    first.join();
    second.join();
  }
  else {
    {
      std::lock_guard<std::mutex> lock(nativeExclusiveMutex);
      nativeExclusiveRelease = true;
    }
    nativeExclusiveCv.notify_all();
    first.join();
  }
  params->realtime = 0;
  const std::string output = messages();
  ASSERT_TRUE(entered) << output;
  EXPECT_TRUE(finishedBeforeRelease) << output;
  EXPECT_EQ(firstResult, OK) << output;
  EXPECT_NE(secondResult, OK) << output;
  EXPECT_EQ(nativeExclusiveCalls.load(), 2);
  EXPECT_NE(output.find("opcode object busy during realtime callback"),
            std::string::npos) << output;
  EXPECT_EQ(opcode_dataspace_refcount(capturedObject->dataspace), baseRefs);
}

TEST_F(OpcodeRefcountTests, NestedNativeRunReportsBusyWithoutWaiting) {
  capturedObject = nullptr;
  capturedSecondObject = nullptr;
  capturedCaller = nullptr;
  nativeNestedTarget.store(nullptr);
  nativeNestedCalls.store(0);
  nativeExclusiveCalls.store(0);
  {
    std::lock_guard<std::mutex> lock(nativeExclusiveMutex);
    nativeExclusiveBlock = false;
    nativeExclusiveEntered = false;
    nativeExclusiveRelease = false;
  }
  ASSERT_EQ(csoundAppendOpcode(csound, "native_exclusive_probe",
                               sizeof(NativeExclusiveProbe), 0, "k", "k",
                               nullptr, (SUBR) native_exclusive_probe_perf,
                               nullptr), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "native_nested_probe",
                               sizeof(NativeExclusiveProbe), 0, "k", "k",
                               nullptr, (SUBR) native_nested_probe_perf,
                               nullptr), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, nullptr, nullptr), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_second_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureSecondOpcode, nullptr, nullptr), OK);
  const std::string orchestra = std::string(header) +
    "target@global:Opcode = create(opcoderef(\"native_exclusive_probe\"))\n"
    "outer@global:Opcode = create(opcoderef(\"native_nested_probe\"))\n"
    "instr 1\n"
    "  capture_opcode_object target\n"
    "  capture_second_opcode_object outer\n"
    "  targetValue:k run target, 0\n"
    "  outerValue:k run outer, 0\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_NE(capturedSecondObject, nullptr);
  ASSERT_NE(capturedCaller, nullptr);

  OPTXT runText{};
  runText.t.outArgCount = 1;
  runText.t.inArgCount = 2;
  OPRUN targetCall{};
  targetCall.h.optext = &runText;
  targetCall.h.insdshead = capturedCaller;
  targetCall.args[0] = capturedObject->outargp[0];
  targetCall.args[1] = reinterpret_cast<cs_float *>(capturedObject);
  targetCall.args[2] = capturedObject->inargp[0];
  OPRUN outerCall{};
  outerCall.h.optext = &runText;
  outerCall.h.insdshead = capturedCaller;
  outerCall.args[0] = capturedSecondObject->outargp[0];
  outerCall.args[1] = reinterpret_cast<cs_float *>(capturedSecondObject);
  outerCall.args[2] = capturedSecondObject->inargp[0];
  nativeNestedTarget.store(&targetCall);
  const int targetRefs = opcode_dataspace_refcount(capturedObject->dataspace);
  const int outerRefs =
    opcode_dataspace_refcount(capturedSecondObject->dataspace);
  {
    std::lock_guard<std::mutex> lock(nativeExclusiveMutex);
    nativeExclusiveBlock = true;
  }
  int32_t targetResult = NOTOK, outerResult = OK;
  std::thread targetThread([&] {
    targetResult = opcode_object_perf(csound, &targetCall);
  });
  bool entered;
  {
    std::unique_lock<std::mutex> lock(nativeExclusiveMutex);
    entered = nativeExclusiveCv.wait_for(lock, std::chrono::seconds(5),
                                          [] { return nativeExclusiveEntered; });
  }
  bool finishedBeforeRelease = false;
  if(entered) {
    std::atomic<bool> outerDone{false};
    std::thread outerThread([&] {
      outerResult = opcode_object_perf(csound, &outerCall);
      outerDone.store(true, std::memory_order_release);
    });
    const auto deadline = std::chrono::steady_clock::now() +
      std::chrono::seconds(5);
    while(!outerDone.load(std::memory_order_acquire) &&
          std::chrono::steady_clock::now() < deadline)
      std::this_thread::yield();
    finishedBeforeRelease = outerDone.load(std::memory_order_acquire);
    {
      std::lock_guard<std::mutex> lock(nativeExclusiveMutex);
      nativeExclusiveRelease = true;
    }
    nativeExclusiveCv.notify_all();
    targetThread.join();
    outerThread.join();
  }
  else {
    {
      std::lock_guard<std::mutex> lock(nativeExclusiveMutex);
      nativeExclusiveRelease = true;
    }
    nativeExclusiveCv.notify_all();
    targetThread.join();
  }
  const std::string output = messages();
  const int32_t recoveredTarget =
    opcode_object_perf(csound, &targetCall);
  const int32_t recoveredOuter =
    opcode_object_perf(csound, &outerCall);
  nativeNestedTarget.store(nullptr);
  ASSERT_TRUE(entered) << output;
  EXPECT_TRUE(finishedBeforeRelease) << output;
  EXPECT_EQ(targetResult, OK) << output;
  EXPECT_NE(outerResult, OK) << output;
  EXPECT_NE(output.find("cannot wait for a busy opcode object inside another native opcode object"),
            std::string::npos) << output;
  EXPECT_EQ(recoveredTarget, OK) << messages();
  EXPECT_EQ(recoveredOuter, OK) << messages();
  EXPECT_EQ(opcode_dataspace_refcount(capturedObject->dataspace), targetRefs);
  EXPECT_EQ(opcode_dataspace_refcount(capturedSecondObject->dataspace),
            outerRefs);
}

TEST_F(OpcodeRefcountTests, OpcodeInfoMessageJumpReleasesReadPin) {
  capturedObject = nullptr;
  infoJumpCalls = 0;
  infoJumpArmed = false;
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "instr 1\n"
    "  capture_opcode_object shared\n"
    "  opcodeinfo shared\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.05\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  csoundSetMessageCallback(csound, jumpOnOpcodeInfoMessage);
  infoJumpArmed = true;
  const int result = csoundPerformKsmps(csound);
  infoJumpArmed = false;
  csoundSetMessageCallback(csound, nullptr);
  EXPECT_NE(result, 0);
  ASSERT_NE(capturedObject, nullptr);
  EXPECT_EQ(infoJumpCalls, 1);
  EXPECT_EQ(opcode_dataspace_callback_depth(), 0);
  EXPECT_EQ(opcode_dataspace_refcount(capturedObject->dataspace), 2);
}

TEST_F(OpcodeRefcountTests, UdoSkipPinJumpReleasesReadPin) {
  capturedObject = nullptr;
  skipPinAcquired = nullptr;
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "jump_with_skip_pin",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) jump_with_skip_pin, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "instr 1\n"
    "  capture_opcode_object shared\n"
    "  jump_with_skip_pin shared\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.05\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  EXPECT_NE(csoundPerformKsmps(csound), 0);
  ASSERT_NE(capturedObject, nullptr);
  EXPECT_NE(skipPinAcquired, nullptr);
  EXPECT_EQ(opcode_dataspace_callback_depth(), 0);
  EXPECT_EQ(opcode_dataspace_refcount(capturedObject->dataspace), 2);
}

TEST_F(OpcodeRefcountTests, AcquireHookJumpReleasesReaderGuard) {
  capturedObject = nullptr;
  acquireJumpCalls = 0;
  CallocCountGuard allocationGuard(csound);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "instr 1\n"
    "  capture_opcode_object shared\n"
    "  opcodeinfo shared\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.05\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  AcquireHookGuard hookGuard;
  opcode_set_acquire_hook(jumpDuringReadAcquire);
  EXPECT_NE(csoundPerformKsmps(csound), 0);
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_NE(capturedObject->dataspace, nullptr);
  EXPECT_EQ(acquireJumpCalls, 1);
  EXPECT_EQ(opcode_dataspace_callback_depth(), 0);
  EXPECT_EQ(opcode_dataspace_refcount(capturedObject->dataspace), 2);
  opcode_native_creator_end(csound, capturedObject->dataspace->insdshead);
  opcode_dataspace_release(csound, capturedObject, 1);
  const size_t allocationsAfterJump = liveCallocs.size();
  opcode_dataspace_drain(csound);
  EXPECT_LT(liveCallocs.size(), allocationsAfterJump);
}

TEST_F(OpcodeRefcountTests, CopyContextWarningJumpReleasesPinAndReader) {
  capturedObject = nullptr;
  copyBaselineRefcount = 0;
  copyContextJumpCalls = 0;
  copyContextJumpArmed = false;
  copyContextObservedMessage.clear();
  ASSERT_EQ(csoundSetOption(csound, "-m4"), CSOUND_SUCCESS);
  CallocCountGuard allocationGuard(csound);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_copy_baseline",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) capture_copy_baseline, NULL, NULL), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "copy_with_null_context",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) copy_with_null_context, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "instr 1\n"
    "  capture_copy_baseline shared\n"
    "  copy_with_null_context shared\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.05\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  csoundSetMessageCallback(csound, jumpOnCopyContextWarning);
  copyContextJumpArmed = true;
  const int result = csoundPerformKsmps(csound);
  copyContextJumpArmed = false;
  csoundSetMessageCallback(csound, nullptr);
  EXPECT_NE(result, 0) << copyContextObservedMessage;
  ASSERT_NE(capturedObject, nullptr);
  EXPECT_EQ(copyContextJumpCalls, 1) << copyContextObservedMessage;
  EXPECT_EQ(opcode_dataspace_callback_depth(), 0);
  ASSERT_GT(copyBaselineRefcount, 0);
  EXPECT_EQ(opcode_dataspace_refcount(capturedObject->dataspace),
            copyBaselineRefcount);
  INSDS *creator = capturedObject->dataspace->insdshead;
  ASSERT_NE(creator, nullptr);
  opcode_native_creator_end(csound, creator);
  opcode_dataspace_release(csound, capturedObject, 1);
  const size_t allocationsAfterJump = liveCallocs.size();
  opcode_dataspace_drain(csound);
  EXPECT_LT(liveCallocs.size(), allocationsAfterJump);
}

TEST_F(OpcodeRefcountTests, CopyContextJumpClearsReusedNativeScope) {
  capturedObject = nullptr;
  nativeScopeSeedCalls = 0;
  nativeScopeSeedArmed = true;
  copyContextJumpCalls = 0;
  copyContextJumpArmed = false;
  copyContextObservedMessage.clear();
  ASSERT_EQ(csoundSetOption(csound, "-m4"), CSOUND_SUCCESS);
  CallocCountGuard allocationGuard(csound);
  ASSERT_EQ(csoundAppendOpcode(csound, "jump_native_once",
                               sizeof(JumpProbe), 0, "", "k", nullptr,
                               (SUBR) jump_native_once, nullptr), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, nullptr, nullptr), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "copy_with_null_context",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               nullptr, (SUBR) copy_with_null_context,
                               nullptr), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"jump_native_once\"))\n"
    "instr 1\n"
    "  capture_opcode_object shared\n"
    "  run shared, 1\n"
    "  copy_with_null_context shared\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  EXPECT_NE(csoundPerformKsmps(csound), 0) << messages();
  ASSERT_NE(capturedObject, nullptr);
  ASSERT_NE(capturedObject->dataspace, nullptr);
  EXPECT_EQ(nativeScopeSeedCalls, 1);
  EXPECT_EQ(opcode_dataspace_callback_depth(), 0);
  EXPECT_EQ(ATOMIC_GET(csound->opcode_active_callbacks), 0);
  INSDS *creator = capturedObject->dataspace->insdshead;
  ASSERT_NE(creator, nullptr);
  EXPECT_EQ(opcode_native_creator_active(csound, creator), 0);
  const int refcount = opcode_dataspace_refcount(capturedObject->dataspace);

  csoundSetMessageCallback(csound, jumpOnCopyContextWarning);
  copyContextJumpArmed = true;
  const int result = csoundPerformKsmps(csound);
  copyContextJumpArmed = false;
  csoundSetMessageCallback(csound, nullptr);
  EXPECT_NE(result, 0) << copyContextObservedMessage;
  EXPECT_EQ(nativeScopeSeedCalls, 2);
  EXPECT_EQ(copyContextJumpCalls, 1) << copyContextObservedMessage;
  EXPECT_EQ(opcode_dataspace_callback_depth(), 0);
  EXPECT_EQ(ATOMIC_GET(csound->opcode_active_callbacks), 0);
  EXPECT_EQ(opcode_native_creator_active(csound, creator), 0);
  EXPECT_EQ(opcode_dataspace_refcount(capturedObject->dataspace), refcount);
  opcode_native_creator_end(csound, creator);
  opcode_dataspace_release(csound, capturedObject, 1);
  const size_t allocationsAfterJump = liveCallocs.size();
  opcode_dataspace_drain(csound);
  EXPECT_LT(liveCallocs.size(), allocationsAfterJump);
}

TEST_F(OpcodeRefcountTests, CopyAcquireHookJumpReleasesReader) {
  capturedObject = nullptr;
  copyBaselineRefcount = 0;
  acquireJumpCalls = 0;
  CallocCountGuard allocationGuard(csound);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_copy_baseline",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) capture_copy_baseline, NULL, NULL), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "copy_with_valid_context",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) copy_with_valid_context, NULL, NULL), OK);
  const std::string orchestra = std::string(header) +
    "shared@global:Opcode = create(opcoderef(\"lincos\"))\n"
    "instr 1\n"
    "  capture_copy_baseline shared\n"
    "  copy_with_valid_context shared\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.05\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  AcquireHookGuard hookGuard;
  opcode_set_acquire_hook(jumpDuringReadAcquire);
  EXPECT_NE(csoundPerformKsmps(csound), 0);
  ASSERT_NE(capturedObject, nullptr);
  EXPECT_EQ(acquireJumpCalls, 1);
  EXPECT_EQ(opcode_dataspace_callback_depth(), 0);
  ASSERT_GT(copyBaselineRefcount, 0);
  EXPECT_EQ(opcode_dataspace_refcount(capturedObject->dataspace),
            copyBaselineRefcount);
  INSDS *creator = capturedObject->dataspace->insdshead;
  ASSERT_NE(creator, nullptr);
  opcode_native_creator_end(csound, creator);
  opcode_dataspace_release(csound, capturedObject, 1);
  const size_t allocationsAfterJump = liveCallocs.size();
  opcode_dataspace_drain(csound);
  EXPECT_LT(liveCallocs.size(), allocationsAfterJump);
}

}

/* One run() of an array counts as one active call, in the list of the note
   that created the element it is at, and of no note while a UDO runs. */
TEST_F(OpcodeRefcountTests, ArrayRunIsActiveInOneCreatorAtATime) {
  ArrayRunHookGuard guard;
  ASSERT_EQ(csoundAppendOpcode(csound, "array_run_probe",
                               sizeof(ArrayRunProbe), 0, "k", "k", nullptr,
                               (SUBR) array_run_probe_perf, nullptr), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, nullptr, nullptr), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_second_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureSecondOpcode, nullptr, nullptr), OK);
  const std::string orchestra = std::string(header) +
    "opcode InUdo(value:k):k\n"
    "  result:k array_run_probe value\n"
    "  xout result\n"
    "endop\n"
    "shared@global:Opcode = create(opcoderef(\"array_run_probe\"))\n"
    "instr 1\n"
    "  own:Opcode = create(opcoderef(\"array_run_probe\"))\n"
    "  objects:Opcode[] = [shared, shared, own, create(opcoderef(\"InUdo\")), own]\n"
    "  capture_opcode_object shared\n"
    "  capture_second_opcode_object own\n"
    "  values:k[] fillarray 1, 2, 3, 4, 5\n"
    "  results:k[] init 5\n"
    "  results run objects, values\n"
    "  printks \"results %g %g %g %g %g\\n\", 1, results[0], results[1], "
    "results[2], results[3], results[4]\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();

  std::string seen;
  INSDS *shared = nullptr, *own = nullptr;
  arrayRunHook = [&](CSOUND *cs, ArrayRunProbe *p) -> int32_t {
    shared = capturedObject->dataspace->insdshead;
    own = capturedSecondObject->dataspace->insdshead;
    EXPECT_NE(shared, own);
    seen += std::to_string((int) *p->input) + ":" +
      std::to_string(opcode_native_creator_active(cs, shared)) +
      std::to_string(opcode_native_creator_active(cs, own)) + " ";
    EXPECT_GT(ATOMIC_GET(cs->opcode_active_callbacks), 0);
    return OK;
  };
  for(int block = 0; block < 3; ++block) {
    seen.clear();
    ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
    EXPECT_EQ(seen, "1:10 2:10 3:01 4:00 5:01 ") << "block " << block;
    EXPECT_EQ(ATOMIC_GET(csound->opcode_active_callbacks), 0);
    EXPECT_EQ(opcode_native_creator_active(csound, shared), 0);
    EXPECT_EQ(opcode_native_creator_active(csound, own), 0);
    EXPECT_EQ(opcode_dataspace_callback_depth(), 0);
  }
  EXPECT_NE(messages().find("results 1 2 3 4 5"), std::string::npos);
}

/* A jump out of an element closes the element and the array run. */
TEST_F(OpcodeRefcountTests, ArrayRunJumpReleasesArrayAndElement) {
  ArrayRunHookGuard guard;
  ASSERT_EQ(csoundAppendOpcode(csound, "array_run_probe",
                               sizeof(ArrayRunProbe), 0, "k", "k", nullptr,
                               (SUBR) array_run_probe_perf, nullptr), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, nullptr, nullptr), OK);
  const std::string orchestra = std::string(header) +
    "objects@global:Opcode[] = create(opcoderef(\"array_run_probe\"), 3)\n"
    "instr 1\n"
    "  capture_opcode_object objects[1]\n"
    "  values:k[] fillarray 1, 2, 3\n"
    "  results:k[] init 3\n"
    "  results run objects, values\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  for(int block = 0; block < 2; ++block)
    ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  const int refcount = opcode_dataspace_refcount(capturedObject->dataspace);
  INSDS *creator = capturedObject->dataspace->insdshead;
  int jumps = 0;
  arrayRunHook = [&](CSOUND *cs, ArrayRunProbe *p) -> int32_t {
    if(*p->input != 2) return OK;
    ++jumps;
    EXPECT_EQ(opcode_native_creator_active(cs, creator), 1);
    cs->LongJmp(cs, 1);
    return NOTOK;
  };
  EXPECT_NE(csoundPerformKsmps(csound), 0);
  EXPECT_EQ(jumps, 1);
  EXPECT_EQ(opcode_dataspace_callback_depth(), 0);
  EXPECT_EQ(ATOMIC_GET(csound->opcode_active_callbacks), 0);
  EXPECT_EQ(opcode_native_creator_active(csound, creator), 0);
  EXPECT_EQ(opcode_dataspace_refcount(capturedObject->dataspace), refcount);
}

/* When the creator of the objects ends during an element, the elements after
   it do not run, and the array run lets go of the creator. */
TEST_F(OpcodeRefcountTests, ArrayRunStopsWhenTheCreatorEnds) {
  ArrayRunHookGuard guard;
  ASSERT_EQ(csoundAppendOpcode(csound, "array_run_probe",
                               sizeof(ArrayRunProbe), 0, "k", "k", nullptr,
                               (SUBR) array_run_probe_perf, nullptr), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, nullptr, nullptr), OK);
  const std::string orchestra = std::string(header) +
    "objects@global:Opcode[] = create(opcoderef(\"array_run_probe\"), 3)\n"
    "instr 1\n"
    "  capture_opcode_object objects[0]\n"
    "  values:k[] fillarray 1, 2, 3\n"
    "  results:k[] init 3\n"
    "  results run objects, values\n"
    "endin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, "i 1 0 0.1\ne\n", 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  for(int block = 0; block < 2; ++block)
    ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  messages();
  INSDS *creator = capturedObject->dataspace->insdshead;
  std::string seen;
  arrayRunHook = [&](CSOUND *cs, ArrayRunProbe *p) -> int32_t {
    seen += std::to_string((int) *p->input);
    if(*p->input == 1) {
      EXPECT_EQ(opcode_native_creator_begin_turnoff(cs, creator), 1);
    }
    return OK;
  };
  csoundPerformKsmps(csound);
  EXPECT_EQ(seen, "1");
  EXPECT_NE(messages().find("opcode object not initialised"),
            std::string::npos);
  EXPECT_EQ(opcode_native_creator_active(csound, creator), 0);
  EXPECT_EQ(ATOMIC_GET(csound->opcode_active_callbacks), 0);
  EXPECT_EQ(opcode_dataspace_callback_depth(), 0);
}

/* Calls on several threads run the same objects, each with its own inputs. */
TEST_F(OpcodeRefcountTests, ArrayRunsOnSeveralThreadsKeepTheirArguments) {
  constexpr int threadCount = 4, blocks = 2000;
  ASSERT_EQ(csoundAppendOpcode(csound, "array_run_probe",
                               sizeof(ArrayRunProbe), 0, "k", "k", nullptr,
                               (SUBR) array_run_probe_perf, nullptr), OK);
  ASSERT_EQ(csoundAppendOpcode(csound, "capture_opcode_object",
                               sizeof(CaptureOpcode), 0, "", ":Opcode;",
                               (SUBR) captureOpcode, nullptr, nullptr), OK);
  std::string orchestra = std::string(header) +
    "objects@global:Opcode[] = create(opcoderef(\"array_run_probe\"), 3)\n";
  std::string score;
  for(int i = 1; i <= threadCount; ++i) {
    const std::string n = std::to_string(i);
    orchestra += "instr " + n + "\n"
      "  capture_opcode_object objects[0]\n"
      "  own:Opcode[] = [objects[0], create(opcoderef(\"array_run_probe\")), "
      "objects[1], objects[2]]\n"
      "  values:k[] fillarray " + n + "1, " + n + "2, " + n + "3, " + n + "4\n"
      "  results:k[] init 4\n"
      "  results run own, values\n"
      "endin\n";
    score += "i " + n + " 0 1\n";
  }
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), 0) << messages();
  csoundEventString(csound, score.c_str(), 0);
  ASSERT_EQ(csoundStart(csound), 0) << messages();
  std::vector<OPRUN *> runs;
  for(int block = 0; block < 2; ++block)
    ASSERT_EQ(csoundPerformKsmps(csound), 0) << messages();
  for(INSDS *note = csound->actanchor.nxtact; note != nullptr;
      note = note->nxtact)
    for(OPDS *op = note->nxtp; op != nullptr; op = op->nxtp)
      if(op->perf == (SUBR) opcode_array_perf) runs.push_back((OPRUN *) op);
  ASSERT_EQ(runs.size(), (size_t) threadCount);
  const int refcount = opcode_dataspace_refcount(capturedObject->dataspace);

  std::atomic<int> wrong{0}, failed{0}, running{threadCount};
  std::vector<std::thread> threads;
  for(OPRUN *run : runs)
    threads.emplace_back([&, run] {
      const auto *results = (const ARRAYDAT *) run->args[0];
      const auto *values = (const ARRAYDAT *) run->args[2];
      for(int block = 0; block < blocks; ++block) {
        for(int i = 0; i < 4; ++i) values->data[i] += 100;
        if(opcode_array_perf(csound, run) != OK) failed.fetch_add(1);
        for(int i = 0; i < 4; ++i)
          if(results->data[i] != values->data[i]) wrong.fetch_add(1);
      }
      running.fetch_sub(1);
    });
  while(running.load() > 0) {
    opcode_dataspace_reclaim(csound);
    std::this_thread::yield();
  }
  for(auto &thread : threads) thread.join();
  EXPECT_EQ(failed.load(), 0) << messages();
  EXPECT_EQ(wrong.load(), 0);
  EXPECT_EQ(ATOMIC_GET(csound->opcode_active_callbacks), 0);
  EXPECT_EQ(opcode_dataspace_refcount(capturedObject->dataspace), refcount);
}
