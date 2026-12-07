#define __BUILDING_LIBCSOUND
#include "csoundCore.h"
#include "csound_standard_types.h"
#include "swtdat.h"
#include "wavelets.h"
#include "gtest/gtest.h"

#include <cstdlib>
#include <cstring>

namespace {

SWTDAT makeFrame(int32_t levels = 3) {
  SWTDAT frame;
  std::memset(&frame, 0, sizeof(frame));
  frame.framesize = 64;
  frame.hopsize = 32;
  frame.levels = levels;
  frame.waveletFamily = SWT_FAMILY_COIFLET;
  frame.waveletOrder = 6;
  frame.boundaryMode = SWT_BOUNDARY_PERIODIC;
  frame.windowPair = SWT_WINDOW_SQRT_HANN;
  frame.olaMode = SWT_OLA_OVERLAP_ADD;
  frame.latency = 64;
  frame.capacity = (levels + 1) * frame.framesize;
  frame.historyCount = 5;
  frame.framecount = 7;
  frame.revision = 9;
  frame.generation = 11;
  frame.startSample = 1234;
  frame.sampleRate = 44100.0;
  frame.frame.size = frame.capacity * sizeof(cs_float);
  frame.frame.auxp = std::malloc(frame.frame.size);
  frame.history.size = frame.historyCount * frame.capacity * sizeof(cs_float);
  frame.history.auxp = std::malloc(frame.history.size);
  for (int32_t i = 0; i < frame.capacity; ++i)
    static_cast<cs_float *>(frame.frame.auxp)[i] = 0.25 * i;
  for (int32_t i = 0; i < frame.historyCount * frame.capacity; ++i)
    static_cast<cs_float *>(frame.history.auxp)[i] = -0.5 * i;
  return frame;
}

void freeFrame(SWTDAT &frame) {
  std::free(frame.frame.auxp);
  std::free(frame.history.auxp);
}

struct AllocationFailureState {
  void *(*allocate)(CSOUND *, size_t);
  int32_t (*initError)(CSOUND *, const char *, ...);
  bool reached = false;
  bool errorReported = false;
  size_t target = 0;
};

int32_t recordInitError(CSOUND *cs, const char *, ...) {
  auto &state = *static_cast<AllocationFailureState *>(csoundGetHostData(cs));
  state.errorReported = true;
  return 1;
}

int32_t gInitErrorCalls = 0;

int32_t countInitError(CSOUND *, const char *, ...) {
  gInitErrorCalls++;
  return 1;
}

TEST(SwtDataAccessors, ReturnsMetadataAndBandLayout) {
  SWTDAT frame = makeFrame();

  EXPECT_EQ(csoundSwtDataFrameSize(nullptr), 0);
  EXPECT_EQ(csoundSwtDataHopSize(nullptr), 0);
  EXPECT_EQ(csoundSwtDataLevels(nullptr), 0);
  EXPECT_EQ(csoundSwtDataWaveletFamily(nullptr), 0);
  EXPECT_EQ(csoundSwtDataWaveletOrder(nullptr), 0);
  EXPECT_EQ(csoundSwtDataBoundaryMode(nullptr), 0);
  EXPECT_EQ(csoundSwtDataWindowPair(nullptr), 0);
  EXPECT_EQ(csoundSwtDataOlaMode(nullptr), 0);
  EXPECT_EQ(csoundSwtDataLatency(nullptr), 0);
  EXPECT_EQ(csoundSwtDataCapacity(nullptr), 0);
  EXPECT_EQ(csoundSwtDataSampleRate(nullptr), 0.0);
  EXPECT_EQ(csoundSwtDataFramecount(nullptr), 0u);
  EXPECT_EQ(csoundSwtDataRevision(nullptr), 0u);
  EXPECT_EQ(csoundSwtDataBandOffset(nullptr, 0), -1);
  EXPECT_EQ(csoundSwtDataBandSize(nullptr, 0), 0);
  EXPECT_EQ(csoundGetSwtData(nullptr), nullptr);

  EXPECT_EQ(csoundSwtDataFrameSize(&frame), 64);
  EXPECT_EQ(csoundSwtDataHopSize(&frame), 32);
  EXPECT_EQ(csoundSwtDataLevels(&frame), 3);
  EXPECT_EQ(csoundSwtDataWaveletFamily(&frame), SWT_FAMILY_COIFLET);
  EXPECT_EQ(csoundSwtDataWaveletOrder(&frame), 6);
  EXPECT_EQ(csoundSwtDataBoundaryMode(&frame), SWT_BOUNDARY_PERIODIC);
  EXPECT_EQ(csoundSwtDataWindowPair(&frame), SWT_WINDOW_SQRT_HANN);
  EXPECT_EQ(csoundSwtDataOlaMode(&frame), SWT_OLA_OVERLAP_ADD);
  EXPECT_EQ(csoundSwtDataLatency(&frame), 64);
  EXPECT_EQ(csoundSwtDataCapacity(&frame), 256);
  EXPECT_EQ(csoundSwtDataSampleRate(&frame), 44100.0);
  EXPECT_EQ(csoundSwtDataFramecount(&frame), 7u);
  EXPECT_EQ(csoundSwtDataRevision(&frame), 9u);

  EXPECT_EQ(csoundSwtDataBandOffset(&frame, -1), 0);
  EXPECT_EQ(csoundSwtDataBandSize(&frame, -1), 256);
  EXPECT_EQ(csoundSwtDataBandOffset(&frame, 0), 0);
  EXPECT_EQ(csoundSwtDataBandSize(&frame, 0), 64);
  EXPECT_EQ(csoundSwtDataBandOffset(&frame, 3), 192);
  EXPECT_EQ(csoundSwtDataBandSize(&frame, 3), 64);
  EXPECT_EQ(csoundSwtDataBandOffset(&frame, 4), -1);
  EXPECT_EQ(csoundSwtDataBandSize(&frame, 4), 0);
  EXPECT_EQ(csoundGetSwtData(&frame), frame.frame.auxp);

  freeFrame(frame);
}

TEST(SwtDataAccessors, CopyValuePreservesFrameAndHistory) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
                             "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n",
                             0), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);
  SWTDAT source = makeFrame();
  SWTDAT destination;
  std::memset(&destination, 0, sizeof(destination));

  void *auxchBefore = csound->curip != nullptr ? csound->curip->auxchp : nullptr;
  CS_VAR_TYPE_SWT.copyValue(csound, &CS_VAR_TYPE_SWT, &destination, &source,
                             nullptr);

  if (csound->curip != nullptr)
    EXPECT_EQ(csound->curip->auxchp, auxchBefore);
  EXPECT_EQ(csoundSwtDataFrameSize(&destination), 64);
  EXPECT_EQ(csoundSwtDataLevels(&destination), 3);
  EXPECT_EQ(csoundSwtDataCapacity(&destination), 256);
  EXPECT_EQ(csoundSwtDataFramecount(&destination), 7u);
  EXPECT_EQ(csoundSwtDataRevision(&destination), 9u);
  EXPECT_EQ(destination.generation, 11u);
  EXPECT_EQ(destination.startSample, 1234);
  EXPECT_NE(destination.frame.auxp, source.frame.auxp);
  EXPECT_NE(destination.history.auxp, source.history.auxp);
  EXPECT_EQ(std::memcmp(destination.frame.auxp, source.frame.auxp,
                        source.frame.size), 0);
  EXPECT_EQ(std::memcmp(destination.history.auxp, source.history.auxp,
                        source.history.size), 0);

  static_cast<cs_float *>(source.frame.auxp)[0] = 99.0;
  static_cast<cs_float *>(source.history.auxp)[0] = -99.0;
  EXPECT_NE(static_cast<cs_float *>(destination.frame.auxp)[0], 99.0);
  EXPECT_NE(static_cast<cs_float *>(destination.history.auxp)[0], -99.0);

  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &destination);
  if (csound->curip != nullptr)
    EXPECT_EQ(csound->curip->auxchp, auxchBefore);
  freeFrame(source);
  csoundDestroy(csound);
}

TEST(SwtDataHistory, NoHistoryAllowsOnlyCurrentFrame) {
  SWTDAT frame = makeFrame();
  frame.historyCount = 0;
  frame.framecount = 1;

  EXPECT_EQ(swt_history_overrun(&frame, 0), 0);
  EXPECT_EQ(swt_history_overrun(&frame, 1), 0);

  frame.framecount = 2;
  EXPECT_NE(swt_history_overrun(&frame, 0), 0);
  EXPECT_EQ(swt_history_overrun(&frame, 1), 0);

  frame.historyCount = 5;
  frame.framecount = 6;
  EXPECT_EQ(swt_history_overrun(&frame, 1), 0);
  frame.framecount = 7;
  EXPECT_NE(swt_history_overrun(&frame, 1), 0);

  freeFrame(frame);
}

TEST(SwtFilterInit, ReportsOutputAllocationFailure) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
                             "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n",
                             0), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

  SWTDAT source = makeFrame();
  SWTDAT output;
  std::memset(&output, 0, sizeof(output));
  SWTFILTER filter;
  std::memset(&filter, 0, sizeof(filter));
  INSDS insds;
  std::memset(&insds, 0, sizeof(insds));
  insds.ksmps = 32;
  const CS_TYPE *kType = csound->GetType(csound, "k");
  ASSERT_NE(kType, nullptr);
  CS_VAR_MEM modeSlot{};
  modeSlot.varType = kType;
  modeSlot.value = 0.0f;
  CS_VAR_MEM bandSlot{};
  bandSlot.varType = kType;
  bandSlot.value = 0.0f;
  CS_VAR_MEM slopeSlot{};
  slopeSlot.varType = kType;
  slopeSlot.value = 1.0f;
  filter.in = &source;
  filter.out = &output;
  filter.kmode = &modeSlot.value;
  filter.kband = &bandSlot.value;
  filter.kslope = &slopeSlot.value;
  filter.h.insdshead = &insds;

  AllocationFailureState failure{csound->Calloc, csound->InitError, false,
                                 false, source.frame.size};
  INSDS *curip = csound->curip;
  csound->curip = &insds;
  csoundSetHostData(csound, &failure);
  csound->Calloc = [](CSOUND *cs, size_t size) -> void * {
    auto &state =
        *static_cast<AllocationFailureState *>(csoundGetHostData(cs));
    if (!state.reached && size == state.target) {
      state.reached = true;
      return nullptr;
    }
    return state.allocate(cs, size);
  };
  csound->InitError = recordInitError;

  EXPECT_EQ(swtfilterset(csound, &filter), NOTOK);

  csound->Calloc = failure.allocate;
  csound->InitError = failure.initError;
  csoundSetHostData(csound, nullptr);
  csound->curip = curip;
  EXPECT_TRUE(failure.reached);
  EXPECT_TRUE(failure.errorReported);
  EXPECT_EQ(output.frame.auxp, nullptr);
  EXPECT_NE(output.history.auxp, nullptr);

  csound->Free(csound, filter.snapFrame.auxp);
  filter.snapFrame.auxp = nullptr;
  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &output);
  freeFrame(source);
  csoundDestroy(csound);
}

CS_VAR_MEM makeKSlot(CSOUND *csound, cs_float value) {
  CS_VAR_MEM slot{};
  slot.varType = csound->GetType(csound, "k");
  slot.value = static_cast<cs_float>(value);
  return slot;
}

void fillSwt(SWTDAT &frame, cs_float value) {
  for (int32_t i = 0; i < frame.capacity; ++i)
    static_cast<cs_float *>(frame.frame.auxp)[i] = value;
  size_t count = static_cast<size_t>(frame.historyCount) *
                 static_cast<size_t>(frame.capacity);
  for (size_t i = 0; i < count; ++i)
    static_cast<cs_float *>(frame.history.auxp)[i] = value;
}

void fillSwtHistorySlot(SWTDAT &frame, int32_t slot, cs_float value) {
  cs_float *history = static_cast<cs_float *>(frame.history.auxp);
  for (int32_t i = 0; i < frame.capacity; ++i)
    history[static_cast<size_t>(slot) * static_cast<size_t>(frame.capacity) + i] =
        value;
}

void fillSwtHistoryImpulse(SWTDAT &frame, int32_t slot, cs_float peak) {
  cs_float *history = static_cast<cs_float *>(frame.history.auxp);
  cs_float *dst = history +
                  static_cast<size_t>(slot) * static_cast<size_t>(frame.capacity);
  for (int32_t i = 0; i < frame.capacity; ++i) dst[i] = 0.0f;
  dst[0] = peak;
}

void expectAllBands(const SWTDAT &output, cs_float expected) {
  for (int32_t band = 0; band <= output.levels; ++band) {
    int32_t offset = csoundSwtDataBandOffset(&output, band);
    ASSERT_GE(offset, 0);
    EXPECT_NEAR(static_cast<const cs_float *>(output.frame.auxp)[offset],
                expected, 1e-6f) << "band " << band;
  }
}

void freeVocState(CSOUND *csound, SWTVOC &voc) {
  csound->Free(csound, voc.emaMod.auxp);
  csound->Free(csound, voc.emaCar.auxp);
  csound->Free(csound, voc.emaModValid.auxp);
  csound->Free(csound, voc.emaCarValid.auxp);
  csound->Free(csound, voc.gains.auxp);
  voc.emaMod.auxp = nullptr;
  voc.emaCar.auxp = nullptr;
  voc.emaModValid.auxp = nullptr;
  voc.emaCarValid.auxp = nullptr;
  voc.gains.auxp = nullptr;
}

TEST(SwtVocInit, RejectsInPlaceAndLayoutMismatch) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
                             "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n",
                             0), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

  SWTDAT car = makeFrame();
  SWTDAT mod = makeFrame();
  SWTDAT output;
  SWTVOC voc;
  INSDS insds;
  std::memset(&output, 0, sizeof(output));
  std::memset(&voc, 0, sizeof(voc));
  std::memset(&insds, 0, sizeof(insds));
  insds.ksmps = 32;
  CS_VAR_MEM mode = makeKSlot(csound, 0.0);
  CS_VAR_MEM depth = makeKSlot(csound, 0.0);
  CS_VAR_MEM window = makeKSlot(csound, 0.0);
  CS_VAR_MEM winSize = makeKSlot(csound, 1.0);
  CS_VAR_MEM smooth = makeKSlot(csound, 0.0);
  ASSERT_NE(mode.varType, nullptr);
  voc.car = &car;
  voc.mod = &mod;
  voc.out = &output;
  voc.kmode = &mode.value;
  voc.kdepth = &depth.value;
  voc.kwinmode = &window.value;
  voc.kwinsize = &winSize.value;
  voc.ksmooth = &smooth.value;
  voc.h.insdshead = &insds;

  auto originalInitError = csound->InitError;
  gInitErrorCalls = 0;
  csound->InitError = countInitError;
  voc.out = &car;
  EXPECT_EQ(swtvocset(csound, &voc), NOTOK);
  voc.out = &output;

  mod.levels = 2;
  mod.capacity = (mod.levels + 1) * mod.framesize;
  EXPECT_EQ(swtvocset(csound, &voc), NOTOK);
  csound->InitError = originalInitError;
  EXPECT_GE(gInitErrorCalls, 2);

  freeVocState(csound, voc);
  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &output);
  freeFrame(car);
  freeFrame(mod);
  csoundDestroy(csound);
}

TEST(SwtVocProcess, AppliesModeGainsAndSilence) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
                             "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n",
                             0), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

  SWTDAT car = makeFrame();
  SWTDAT mod = makeFrame();
  SWTDAT output;
  SWTVOC voc;
  INSDS insds;
  std::memset(&output, 0, sizeof(output));
  std::memset(&voc, 0, sizeof(voc));
  std::memset(&insds, 0, sizeof(insds));
  insds.ksmps = 32;
  CS_VAR_MEM mode = makeKSlot(csound, 0.0);
  CS_VAR_MEM depth = makeKSlot(csound, 0.0);
  CS_VAR_MEM window = makeKSlot(csound, 0.0);
  CS_VAR_MEM winSize = makeKSlot(csound, 1.0);
  CS_VAR_MEM smooth = makeKSlot(csound, 0.0);
  voc.car = &car;
  voc.mod = &mod;
  voc.out = &output;
  voc.kmode = &mode.value;
  voc.kdepth = &depth.value;
  voc.kwinmode = &window.value;
  voc.kwinsize = &winSize.value;
  voc.ksmooth = &smooth.value;
  voc.h.insdshead = &insds;

  fillSwt(car, 0.5f);
  fillSwt(mod, 0.25f);
  car.framecount = 1;
  mod.framecount = 1;
  ASSERT_EQ(swtvocset(csound, &voc), OK);
  EXPECT_NEAR(static_cast<cs_float *>(output.frame.auxp)[0], 0.125f, 1e-6f);

  mode.value = 1.0f;
  depth.value = 1.0f;
  ASSERT_EQ(swtvocset(csound, &voc), OK);
  EXPECT_NEAR(static_cast<cs_float *>(output.frame.auxp)[0], 0.25f, 1e-6f);

  depth.value = 0.0f;
  ASSERT_EQ(swtvocset(csound, &voc), OK);
  EXPECT_NEAR(static_cast<cs_float *>(output.frame.auxp)[0], 0.5f, 1e-6f);

  mode.value = 0.0f;
  fillSwt(car, 0.0f);
  fillSwt(mod, 0.0f);
  ASSERT_EQ(swtvocset(csound, &voc), OK);
  EXPECT_FLOAT_EQ(static_cast<cs_float *>(output.frame.auxp)[0], 0.0f);

  freeVocState(csound, voc);
  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &output);
  freeFrame(car);
  freeFrame(mod);
  csoundDestroy(csound);
}

TEST(SwtVocProcess, InitializesCarrierEmaAfterModeChange) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
                             "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n",
                             0), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

  SWTDAT car = makeFrame();
  SWTDAT mod = makeFrame();
  SWTDAT output;
  SWTVOC voc;
  INSDS insds;
  std::memset(&output, 0, sizeof(output));
  std::memset(&voc, 0, sizeof(voc));
  std::memset(&insds, 0, sizeof(insds));
  insds.ksmps = 32;
  CS_VAR_MEM mode = makeKSlot(csound, 0.0);
  CS_VAR_MEM depth = makeKSlot(csound, 1.0);
  CS_VAR_MEM window = makeKSlot(csound, 2.0);
  CS_VAR_MEM winSize = makeKSlot(csound, 3.0);
  CS_VAR_MEM smooth = makeKSlot(csound, 0.0);
  voc.car = &car;
  voc.mod = &mod;
  voc.out = &output;
  voc.kmode = &mode.value;
  voc.kdepth = &depth.value;
  voc.kwinmode = &window.value;
  voc.kwinsize = &winSize.value;
  voc.ksmooth = &smooth.value;
  voc.h.insdshead = &insds;

  fillSwt(car, 0.5f);
  fillSwt(mod, 0.25f);
  ASSERT_EQ(swtvocset(csound, &voc), OK);
  int32_t *modValid = static_cast<int32_t *>(voc.emaModValid.auxp);
  for (int32_t band = 0; band <= car.levels; ++band)
    EXPECT_EQ(modValid[band], 1) << "band " << band;
  expectAllBands(output, 0.125f);

  mode.value = 1.0f;
  car.framecount++;
  mod.framecount++;
  ASSERT_EQ(swtvoc(csound, &voc), OK);
  expectAllBands(output, 0.25f);

  freeVocState(csound, voc);
  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &output);
  freeFrame(car);
  freeFrame(mod);
  csoundDestroy(csound);
}

TEST(SwtVocProcess, AlignsLateModulatorStream) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
                             "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n",
                             0), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

  SWTDAT car = makeFrame();
  SWTDAT mod = makeFrame();
  SWTDAT output;
  SWTVOC voc;
  INSDS insds;
  std::memset(&output, 0, sizeof(output));
  std::memset(&voc, 0, sizeof(voc));
  std::memset(&insds, 0, sizeof(insds));
  insds.ksmps = 32;
  CS_VAR_MEM mode = makeKSlot(csound, 0.0);
  CS_VAR_MEM depth = makeKSlot(csound, 0.0);
  CS_VAR_MEM window = makeKSlot(csound, 0.0);
  CS_VAR_MEM winSize = makeKSlot(csound, 1.0);
  CS_VAR_MEM smooth = makeKSlot(csound, 0.0);
  voc.car = &car;
  voc.mod = &mod;
  voc.out = &output;
  voc.kmode = &mode.value;
  voc.kdepth = &depth.value;
  voc.kwinmode = &window.value;
  voc.kwinsize = &winSize.value;
  voc.ksmooth = &smooth.value;
  voc.h.insdshead = &insds;

  fillSwt(car, 0.5f);
  fillSwt(mod, 0.25f);
  mod.framecount = 0;
  ASSERT_EQ(swtvocset(csound, &voc), OK);
  EXPECT_EQ(voc.lastFrame, car.framecount - car.historyCount);
  EXPECT_EQ(voc.modFrame, 0);
  EXPECT_EQ(output.framecount, 0);
  uint64_t initialGeneration = output.generation;

  car.framecount++;
  mod.framecount++;
  ASSERT_EQ(swtvoc(csound, &voc), OK);
  expectAllBands(output, 0.125f);
  EXPECT_EQ(voc.lastFrame, car.framecount - car.historyCount + 1);
  EXPECT_EQ(output.framecount, car.framecount - car.historyCount + 1);
  EXPECT_EQ(output.generation, initialGeneration + 1);

  freeVocState(csound, voc);
  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &output);
  freeFrame(car);
  freeFrame(mod);
  csoundDestroy(csound);
}

TEST(SwtVocProcess, ClearsSkippedOutputFrames) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
                             "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n",
                             0), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

  SWTDAT car = makeFrame();
  SWTDAT mod = makeFrame();
  SWTDAT output;
  SWTVOC voc;
  INSDS insds;
  std::memset(&output, 0, sizeof(output));
  std::memset(&voc, 0, sizeof(voc));
  std::memset(&insds, 0, sizeof(insds));
  insds.ksmps = 32;
  CS_VAR_MEM mode = makeKSlot(csound, 0.0);
  CS_VAR_MEM depth = makeKSlot(csound, 0.0);
  CS_VAR_MEM window = makeKSlot(csound, 0.0);
  CS_VAR_MEM winSize = makeKSlot(csound, 1.0);
  CS_VAR_MEM smooth = makeKSlot(csound, 0.0);
  voc.car = &car;
  voc.mod = &mod;
  voc.out = &output;
  voc.kmode = &mode.value;
  voc.kdepth = &depth.value;
  voc.kwinmode = &window.value;
  voc.kwinsize = &winSize.value;
  voc.ksmooth = &smooth.value;
  voc.h.insdshead = &insds;

  fillSwt(car, 0.5f);
  fillSwt(mod, 0.25f);
  ASSERT_EQ(swtvocset(csound, &voc), OK);
  ASSERT_EQ(output.framecount, 7u);
  uint64_t generation = output.generation;

  car.framecount = 20;
  ASSERT_EQ(swtvoc(csound, &voc), OK);
  ASSERT_EQ(output.framecount, 7u);

  car.framecount = 21;
  mod.framecount = 8;
  ASSERT_EQ(swtvoc(csound, &voc), OK);
  EXPECT_EQ(output.framecount, 17u);
  EXPECT_EQ(output.generation, generation + 1);

  const cs_float *history = static_cast<const cs_float *>(output.history.auxp);
  for (uint64_t frame = 12; frame < 16; ++frame) {
    size_t slot = static_cast<size_t>(frame % 5u);
    EXPECT_NEAR(history[slot * static_cast<size_t>(output.capacity)], 0.0f,
                1e-6f) << "frame " << frame;
  }
  size_t latestSlot = static_cast<size_t>(16u % 5u);
  EXPECT_NEAR(history[latestSlot * static_cast<size_t>(output.capacity)],
              0.125f, 1e-6f);
  EXPECT_NEAR(static_cast<const cs_float *>(output.frame.auxp)[0], 0.125f,
              1e-6f);

  freeVocState(csound, voc);
  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &output);
  freeFrame(car);
  freeFrame(mod);
  csoundDestroy(csound);
}

TEST(SwtVocProcess, AdvancesOutputGenerationOnModulatorRestart) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
                             "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n",
                             0), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

  SWTDAT car = makeFrame();
  SWTDAT mod = makeFrame();
  SWTDAT output;
  SWTVOC voc;
  INSDS insds;
  std::memset(&output, 0, sizeof(output));
  std::memset(&voc, 0, sizeof(voc));
  std::memset(&insds, 0, sizeof(insds));
  insds.ksmps = 32;
  CS_VAR_MEM mode = makeKSlot(csound, 0.0);
  CS_VAR_MEM depth = makeKSlot(csound, 0.0);
  CS_VAR_MEM window = makeKSlot(csound, 0.0);
  CS_VAR_MEM winSize = makeKSlot(csound, 1.0);
  CS_VAR_MEM smooth = makeKSlot(csound, 0.0);
  voc.car = &car;
  voc.mod = &mod;
  voc.out = &output;
  voc.kmode = &mode.value;
  voc.kdepth = &depth.value;
  voc.kwinmode = &window.value;
  voc.kwinsize = &winSize.value;
  voc.ksmooth = &smooth.value;
  voc.h.insdshead = &insds;

  fillSwt(car, 0.5f);
  fillSwt(mod, 0.25f);
  ASSERT_EQ(swtvocset(csound, &voc), OK);
  uint64_t generation = output.generation;

  mod.generation++;
  ASSERT_EQ(swtvoc(csound, &voc), OK);
  EXPECT_NE(output.generation, generation);

  freeVocState(csound, voc);
  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &output);
  freeFrame(car);
  freeFrame(mod);
  csoundDestroy(csound);
}

TEST(SwtVocProcess, MovingWindowUsesRetainedFramesOnly) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
                             "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n",
                             0), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

  SWTDAT car = makeFrame();
  SWTDAT mod = makeFrame();
  SWTDAT output;
  SWTVOC voc;
  INSDS insds;
  std::memset(&output, 0, sizeof(output));
  std::memset(&voc, 0, sizeof(voc));
  std::memset(&insds, 0, sizeof(insds));
  insds.ksmps = 32;
  CS_VAR_MEM mode = makeKSlot(csound, 0.0);
  CS_VAR_MEM depth = makeKSlot(csound, 1.0);
  CS_VAR_MEM window = makeKSlot(csound, 1.0);
  CS_VAR_MEM winSize = makeKSlot(csound, 5.0);
  CS_VAR_MEM smooth = makeKSlot(csound, 0.0);
  voc.car = &car;
  voc.mod = &mod;
  voc.out = &output;
  voc.kmode = &mode.value;
  voc.kdepth = &depth.value;
  voc.kwinmode = &window.value;
  voc.kwinsize = &winSize.value;
  voc.ksmooth = &smooth.value;
  voc.h.insdshead = &insds;

  fillSwt(car, 0.5f);
  fillSwt(mod, 0.25f);
  fillSwtHistorySlot(mod, 0, 1.0f);
  fillSwtHistorySlot(mod, 1, 1.0f);
  ASSERT_EQ(swtvocset(csound, &voc), OK);

  size_t slot = 2 % static_cast<size_t>(output.historyCount);
  cs_float *history = static_cast<cs_float *>(output.history.auxp);
  EXPECT_NEAR(history[slot * static_cast<size_t>(output.capacity)], 0.125f,
              1e-6f);

  freeVocState(csound, voc);
  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &output);
  freeFrame(car);
  freeFrame(mod);
  csoundDestroy(csound);
}

TEST(SwtVocInit, ReportsAllocationFailure) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
                             "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n",
                             0), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

  SWTDAT car = makeFrame();
  SWTDAT mod = makeFrame();
  SWTDAT output;
  SWTVOC voc;
  INSDS insds;
  std::memset(&output, 0, sizeof(output));
  std::memset(&voc, 0, sizeof(voc));
  std::memset(&insds, 0, sizeof(insds));
  insds.ksmps = 32;
  CS_VAR_MEM mode = makeKSlot(csound, 0.0);
  CS_VAR_MEM depth = makeKSlot(csound, 0.0);
  CS_VAR_MEM window = makeKSlot(csound, 0.0);
  CS_VAR_MEM winSize = makeKSlot(csound, 1.0);
  CS_VAR_MEM smooth = makeKSlot(csound, 0.0);
  voc.car = &car;
  voc.mod = &mod;
  voc.out = &output;
  voc.kmode = &mode.value;
  voc.kdepth = &depth.value;
  voc.kwinmode = &window.value;
  voc.kwinsize = &winSize.value;
  voc.ksmooth = &smooth.value;
  voc.h.insdshead = &insds;

  AllocationFailureState failure{csound->Calloc, csound->InitError, false,
                                  false, car.frame.size};
  INSDS *curip = csound->curip;
  csound->curip = &insds;
  csoundSetHostData(csound, &failure);
  csound->Calloc = [](CSOUND *cs, size_t size) -> void * {
    auto &state =
        *static_cast<AllocationFailureState *>(csoundGetHostData(cs));
    if (!state.reached && size == state.target) {
      state.reached = true;
      return nullptr;
    }
    return state.allocate(cs, size);
  };
  csound->InitError = recordInitError;

  EXPECT_EQ(swtvocset(csound, &voc), NOTOK);

  csound->Calloc = failure.allocate;
  csound->InitError = failure.initError;
  csoundSetHostData(csound, nullptr);
  csound->curip = curip;
  EXPECT_TRUE(failure.reached);
  EXPECT_TRUE(failure.errorReported);
  EXPECT_EQ(voc.out->frame.auxp, nullptr);

  freeVocState(csound, voc);
  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &output);
  freeFrame(car);
  freeFrame(mod);
  csoundDestroy(csound);
}

TEST(SwtMixProcess, AlignsRestartedStreamsAndResetsOutputTiming) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
                             "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n",
                             0), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

  SWTDAT in1 = makeFrame();
  SWTDAT in2 = makeFrame();
  SWTDAT output;
  SWTMIX mix;
  INSDS insds;
  std::memset(&output, 0, sizeof(output));
  std::memset(&mix, 0, sizeof(mix));
  std::memset(&insds, 0, sizeof(insds));
  insds.ksmps = 32;
  CS_VAR_MEM balance = makeKSlot(csound, 0.5);
  mix.in1 = &in1;
  mix.in2 = &in2;
  mix.out = &output;
  mix.kbal = &balance.value;
  mix.h.insdshead = &insds;

  in1.startSample = 0;
  in2.startSample = 0;
  in1.framecount = 8;
  in2.framecount = 8;
  in1.generation = 11;
  in2.generation = 11;
  fillSwt(in1, 0.0f);
  fillSwt(in2, 0.0f);
  for (int32_t frame = 3; frame < 8; ++frame) {
    fillSwtHistorySlot(in1, frame % in1.historyCount, 0.1f);
    fillSwtHistorySlot(in2, frame % in2.historyCount, 0.4f);
  }

  ASSERT_EQ(swtmixset(csound, &mix), OK);
  EXPECT_EQ(output.startSample, 96);
  EXPECT_EQ(output.framecount, 0u);
  ASSERT_EQ(swtmix(csound, &mix), OK);
  EXPECT_EQ(output.framecount, 5u);
  expectAllBands(output, 0.25f);

  in1.framecount = 41;
  fillSwtHistorySlot(in1, 40 % in1.historyCount, 0.3f);
  fillSwtHistorySlot(in1, 39 % in1.historyCount, 0.1f);
  in2.startSample = 1280;
  in2.framecount = 1;
  in2.generation++;
  fillSwtHistorySlot(in2, 0, 0.8f);
  uint64_t generation = output.generation;

  ASSERT_EQ(swtmix(csound, &mix), OK);
  EXPECT_EQ(mix.cursor1, 41u);
  EXPECT_EQ(mix.cursor2, 1u);
  EXPECT_EQ(mix.lastFrame, 1u);
  EXPECT_EQ(output.startSample, 1280);
  EXPECT_EQ(output.framecount, 1u);
  EXPECT_EQ(output.generation, generation + 1);
  expectAllBands(output, 0.55f);

  in1.startSample = 2688;
  in1.framecount = 1;
  in1.generation++;
  fillSwtHistorySlot(in1, 0, 0.9f);
  in2.framecount = 45;
  fillSwtHistorySlot(in2, 44 % in2.historyCount, 0.6f);
  generation = output.generation;

  ASSERT_EQ(swtmix(csound, &mix), OK);
  EXPECT_EQ(mix.cursor1, 1u);
  EXPECT_EQ(mix.cursor2, 45u);
  EXPECT_EQ(mix.lastFrame, 1u);
  EXPECT_EQ(output.startSample, 2688);
  EXPECT_EQ(output.framecount, 1u);
  EXPECT_EQ(output.generation, generation + 1);
  expectAllBands(output, 0.75f);

  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &output);
  freeFrame(in1);
  freeFrame(in2);
  csoundDestroy(csound);
}

TEST(SwtSeamixProcess, SelectsStrongerStreamWithoutRmsOverflow) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
                             "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n",
                             0), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

  SWTDAT in1 = makeFrame();
  SWTDAT in2 = makeFrame();
  SWTDAT output;
  SWTSEAMIX mix;
  INSDS insds;
  std::memset(&output, 0, sizeof(output));
  std::memset(&mix, 0, sizeof(mix));
  std::memset(&insds, 0, sizeof(insds));
  insds.ksmps = 32;
  CS_VAR_MEM mode = makeKSlot(csound, 2.0);
  CS_VAR_MEM metric = makeKSlot(csound, 0.0);
  mix.in1 = &in1;
  mix.in2 = &in2;
  mix.out = &output;
  mix.kmode = &mode.value;
  mix.kparam = &metric.value;
  mix.h.insdshead = &insds;

  in1.startSample = 0;
  in2.startSample = 0;
  in1.framecount = 1;
  in2.framecount = 1;
  /* On double-precision builds use amplitudes whose squares overflow a naive
     double sum-of-squares; single-precision builds cannot represent 1e200, so
     use large finite amplitudes whose squares overflow binary32. */
  const bool wide = sizeof(cs_float) == sizeof(cs_float64);
  const cs_float amp1 = (cs_float) (wide ? 1.0e200 : 1.0e38);
  const cs_float amp2 = (cs_float) (wide ? 2.0e200 : 2.0e38);
  const cs_float floorValue = (cs_float) (wide ? 1.5e200 : 1.5e38);
  fillSwt(in1, amp1);
  fillSwt(in2, amp2);

  ASSERT_EQ(swtseamixset(csound, &mix), OK);
  ASSERT_EQ(swtseamix(csound, &mix), OK);
  cs_float *g1 = static_cast<cs_float *>(mix.prevG1.auxp);
  cs_float *g2 = static_cast<cs_float *>(mix.prevG2.auxp);
  ASSERT_NE(g1, nullptr);
  ASSERT_NE(g2, nullptr);
  EXPECT_NEAR(g1[0], 0.0f, 1e-6f);
  EXPECT_NEAR(g2[0], 1.0f, 1e-6f);
  int32_t offset = csoundSwtDataBandOffset(&output, output.levels);
  int32_t count = csoundSwtDataBandSize(&output, output.levels);
  ASSERT_GE(offset, 0);
  ASSERT_GT(count, 0);
  cs_float last = static_cast<cs_float *>(output.frame.auxp)[offset + count - 1];
  EXPECT_GT(last, floorValue);

  csound->Free(csound, mix.prevWin.auxp);
  csound->Free(csound, mix.prevG1.auxp);
  csound->Free(csound, mix.prevG2.auxp);
  mix.prevWin.auxp = nullptr;
  mix.prevG1.auxp = nullptr;
  mix.prevG2.auxp = nullptr;
  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &output);
  freeFrame(in1);
  freeFrame(in2);
  csoundDestroy(csound);
}

TEST(SwtSeamixProcess, AlignsRestartedStreamsAndResetsOutputTiming) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
                             "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n",
                             0), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

  SWTDAT in1 = makeFrame();
  SWTDAT in2 = makeFrame();
  SWTDAT output;
  SWTSEAMIX mix;
  INSDS insds;
  std::memset(&output, 0, sizeof(output));
  std::memset(&mix, 0, sizeof(mix));
  std::memset(&insds, 0, sizeof(insds));
  insds.ksmps = 32;
  CS_VAR_MEM mode = makeKSlot(csound, 0.0);
  CS_VAR_MEM bias = makeKSlot(csound, 0.0);
  mix.in1 = &in1;
  mix.in2 = &in2;
  mix.out = &output;
  mix.kmode = &mode.value;
  mix.kparam = &bias.value;
  mix.h.insdshead = &insds;

  // Initialize both inputs with 8 frames each, frames 3-7 filled
  in1.startSample = 0;
  in2.startSample = 0;
  in1.framecount = 8;
  in2.framecount = 8;
  in1.generation = 11;
  in2.generation = 11;
  fillSwt(in1, 0.0f);
  fillSwt(in2, 0.0f);
  for (int32_t frame = 3; frame < 8; ++frame) {
    fillSwtHistorySlot(in1, frame % in1.historyCount, 0.9f);  // in1 strong
    fillSwtHistorySlot(in2, frame % in2.historyCount, 0.3f);  // in2 weak
  }

  // Process initial frames
  ASSERT_EQ(swtseamixset(csound, &mix), OK);
  EXPECT_EQ(output.startSample, 96);  // 3 * 32
  EXPECT_EQ(output.framecount, 0u);
  ASSERT_EQ(swtseamix(csound, &mix), OK);
  EXPECT_EQ(output.framecount, 5u);
  expectAllBands(output, 0.9f);  // in1 wins every band after the crossfade

  // Restart in2 at sample 1280 (t=0.04s) while in1 keeps running.
  in2.startSample = 1280;
  in2.framecount = 0;
  in2.generation++;
  fillSwtHistorySlot(in2, 0, 0.1f);  // frame0 at sample 1280
  fillSwtHistorySlot(in2, 1, 0.2f);  // frame1 at sample 1312
  in2.framecount = 2;

  // Continue in1 up to frame 41 (sample 1312).
  for (int32_t frame = 8; frame < 42; ++frame) {
    fillSwtHistorySlot(in1, frame % in1.historyCount,
                      (frame % 2 == 0) ? 0.5f : 0.6f);
  }
  in1.framecount = 42;
  uint64_t generation = output.generation;

  // The opcode detects the restart itself and re-aligns the two streams by
  // sample time, so in1 frame 40 (sample 1280) pairs with in2 frame 0.
  ASSERT_EQ(swtseamix(csound, &mix), OK);

  // Verify output: after the two aligned frames, output equals in1 frame 41.
  EXPECT_EQ(mix.out->startSample, 1280);
  EXPECT_EQ(mix.out->framecount, 2u);
  EXPECT_EQ(mix.cursor1, 42u);
  EXPECT_EQ(mix.cursor2, 2u);
  EXPECT_EQ(mix.lastFrame, 2u);
  EXPECT_EQ(output.generation, generation + 1);
  expectAllBands(*mix.out, 0.6f);

  // Clean up
  csound->Free(csound, mix.prevWin.auxp);
  csound->Free(csound, mix.prevG1.auxp);
  csound->Free(csound, mix.prevG2.auxp);
  mix.prevWin.auxp = nullptr;
  mix.prevG1.auxp = nullptr;
  mix.prevG2.auxp = nullptr;
  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &output);
  freeFrame(in1);
  freeFrame(in2);
  csoundDestroy(csound);
}

TEST(SwtSeamixProcess, DistinguishesRmsFromPeakMetric) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
                             "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n",
                             0), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

  SWTDAT in1 = makeFrame();
  SWTDAT in2 = makeFrame();
  SWTDAT output;
  SWTSEAMIX mix;
  INSDS insds;
  std::memset(&output, 0, sizeof(output));
  std::memset(&mix, 0, sizeof(mix));
  std::memset(&insds, 0, sizeof(insds));
  insds.ksmps = 32;
  CS_VAR_MEM mode = makeKSlot(csound, 2.0);
  CS_VAR_MEM metric = makeKSlot(csound, 0.0);
  mix.in1 = &in1;
  mix.in2 = &in2;
  mix.out = &output;
  mix.kmode = &mode.value;
  mix.kparam = &metric.value;
  mix.h.insdshead = &insds;

  in1.startSample = 0;
  in2.startSample = 0;
  in1.generation = 11;
  in2.generation = 11;

  // in1 is a one-sample impulse (high peak, low RMS); in2 is a flat 0.5
  // (lower peak, higher RMS). RMS selection must prefer in2 while peak
  // selection must prefer in1.
  for (int32_t f = 0; f < 8; ++f) {
    int32_t slot = f % in1.historyCount;
    fillSwtHistoryImpulse(in1, slot, 1.0f);
    fillSwtHistorySlot(in2, slot, 0.5f);
  }
  in1.framecount = 8;
  in2.framecount = 8;

  ASSERT_EQ(swtseamixset(csound, &mix), OK);
  ASSERT_EQ(swtseamix(csound, &mix), OK);

  int32_t offset = csoundSwtDataBandOffset(&output, 0);
  ASSERT_EQ(offset, 0);
  cs_float *mixed = static_cast<cs_float *>(output.frame.auxp);
  EXPECT_NEAR(mixed[offset], 0.5f, 1e-4f);

  // Select by peak instead of RMS; after the crossfade settles the impulse
  // stream wins again.
  metric.value = 1.0f;
  for (int32_t f = 8; f < 16; ++f) {
    int32_t slot = f % in1.historyCount;
    fillSwtHistoryImpulse(in1, slot, 1.0f);
    fillSwtHistorySlot(in2, slot, 0.5f);
    in1.framecount = (uint64_t) (f + 1);
    in2.framecount = (uint64_t) (f + 1);
    ASSERT_EQ(swtseamix(csound, &mix), OK);
  }
  EXPECT_NEAR(mixed[offset], 1.0f, 1e-4f);

  csound->Free(csound, mix.prevWin.auxp);
  csound->Free(csound, mix.prevG1.auxp);
  csound->Free(csound, mix.prevG2.auxp);
  mix.prevWin.auxp = nullptr;
  mix.prevG1.auxp = nullptr;
  mix.prevG2.auxp = nullptr;
  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &output);
  freeFrame(in1);
  freeFrame(in2);
  csoundDestroy(csound);
}

TEST(SwtSeamixProcess, AppliesBiasAndHysteresis) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
                             "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n",
                             0), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

  SWTDAT in1 = makeFrame();
  SWTDAT in2 = makeFrame();
  SWTDAT output;
  SWTSEAMIX mix;
  INSDS insds;
  std::memset(&output, 0, sizeof(output));
  std::memset(&mix, 0, sizeof(mix));
  std::memset(&insds, 0, sizeof(insds));
  insds.ksmps = 32;
  CS_VAR_MEM mode = makeKSlot(csound, 0.0);
  CS_VAR_MEM param = makeKSlot(csound, 0.0);
  mix.in1 = &in1;
  mix.in2 = &in2;
  mix.out = &output;
  mix.kmode = &mode.value;
  mix.kparam = &param.value;
  mix.h.insdshead = &insds;

  in1.startSample = 0;
  in2.startSample = 0;
  in1.generation = 11;
  in2.generation = 11;

  // Bias mode: with no bias the louder stream wins; a full positive bias
  // must flip the winner to the quieter stream.
  for (int32_t f = 0; f < 8; ++f) {
    int32_t slot = f % in1.historyCount;
    fillSwtHistorySlot(in1, slot, 0.6f);
    fillSwtHistorySlot(in2, slot, 0.5f);
  }
  in1.framecount = 8;
  in2.framecount = 8;

  ASSERT_EQ(swtseamixset(csound, &mix), OK);
  ASSERT_EQ(swtseamix(csound, &mix), OK);

  int32_t offset = csoundSwtDataBandOffset(&output, 0);
  ASSERT_EQ(offset, 0);
  cs_float *mixed = static_cast<cs_float *>(output.frame.auxp);
  EXPECT_NEAR(mixed[offset], 0.6f, 1e-4f);

  param.value = 1.0f;
  for (int32_t f = 8; f < 16; ++f) {
    int32_t slot = f % in1.historyCount;
    fillSwtHistorySlot(in1, slot, 0.6f);
    fillSwtHistorySlot(in2, slot, 0.5f);
    in1.framecount = (uint64_t) (f + 1);
    in2.framecount = (uint64_t) (f + 1);
    ASSERT_EQ(swtseamix(csound, &mix), OK);
  }
  EXPECT_NEAR(mixed[offset], 0.5f, 1e-4f);

  // Hysteresis mode: establish in1 as the incumbent, then give in2 only a
  // small advantage; the margin must keep the seam on in1.
  mode.value = 1.0f;
  param.value = 0.5f;
  for (int32_t f = 16; f < 24; ++f) {
    int32_t slot = f % in1.historyCount;
    fillSwtHistorySlot(in1, slot, 1.0f);
    fillSwtHistorySlot(in2, slot, 0.2f);
    in1.framecount = (uint64_t) (f + 1);
    in2.framecount = (uint64_t) (f + 1);
    ASSERT_EQ(swtseamix(csound, &mix), OK);
  }
  EXPECT_NEAR(mixed[offset], 1.0f, 1e-4f);

  for (int32_t f = 24; f < 32; ++f) {
    int32_t slot = f % in1.historyCount;
    fillSwtHistorySlot(in1, slot, 0.5f);
    fillSwtHistorySlot(in2, slot, 0.6f);
    in1.framecount = (uint64_t) (f + 1);
    in2.framecount = (uint64_t) (f + 1);
    ASSERT_EQ(swtseamix(csound, &mix), OK);
  }
  EXPECT_NEAR(mixed[offset], 0.5f, 1e-4f);

  csound->Free(csound, mix.prevWin.auxp);
  csound->Free(csound, mix.prevG1.auxp);
  csound->Free(csound, mix.prevG2.auxp);
  mix.prevWin.auxp = nullptr;
  mix.prevG1.auxp = nullptr;
  mix.prevG2.auxp = nullptr;
  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &output);
  freeFrame(in1);
  freeFrame(in2);
  csoundDestroy(csound);
}

TEST(SwtMixProcess, PairsFramesAcrossSubHopStartOffset) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
                             "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n",
                             0), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

  SWTDAT in1 = makeFrame();
  SWTDAT in2 = makeFrame();
  SWTDAT output;
  SWTMIX mix;
  INSDS insds;
  std::memset(&output, 0, sizeof(output));
  std::memset(&mix, 0, sizeof(mix));
  std::memset(&insds, 0, sizeof(insds));
  insds.ksmps = 32;
  CS_VAR_MEM balance = makeKSlot(csound, 0.0);
  mix.in1 = &in1;
  mix.in2 = &in2;
  mix.out = &output;
  mix.kbal = &balance.value;
  mix.h.insdshead = &insds;

  /* Two sample-accurate producers start one sample apart.  Frame 0 of in1
     must be paired with frame 0 of in2; rounding to the nearest frame keeps
     it, whereas the previous ceiling skipped it in favour of frame 1. */
  in1.startSample = 0;
  in2.startSample = 1;
  in1.framecount = 1;
  in2.framecount = 1;
  in1.generation = 11;
  in2.generation = 11;
  fillSwt(in1, 0.0f);
  fillSwt(in2, 0.0f);
  fillSwtHistorySlot(in1, 0, 0.1f);
  fillSwtHistorySlot(in1, 1, 0.9f);
  fillSwtHistorySlot(in2, 0, 0.1f);
  fillSwtHistorySlot(in2, 1, 0.9f);

  ASSERT_EQ(swtmixset(csound, &mix), OK);
  ASSERT_EQ(swtmix(csound, &mix), OK);
  EXPECT_EQ(mix.cursor1, 1u);
  EXPECT_EQ(mix.cursor2, 1u);
  EXPECT_EQ(output.startSample, 1);
  EXPECT_EQ(output.framecount, 1u);
  expectAllBands(output, 0.1f);

  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &output);
  freeFrame(in1);
  freeFrame(in2);
  csoundDestroy(csound);
}

TEST(SwtSeamixProcess, GrowsPerBandStateOnLayoutChange) {
  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(csound, nullptr);
  ASSERT_EQ(csoundSetOption(csound, "-n -d -m0"), CSOUND_SUCCESS);
  ASSERT_EQ(csoundCompileOrc(csound,
                             "sr = 44100\nksmps = 32\nnchnls = 1\n0dbfs = 1\n",
                             0), CSOUND_SUCCESS);
  ASSERT_EQ(csoundStart(csound), CSOUND_SUCCESS);

  SWTDAT in1 = makeFrame(1);
  SWTDAT in2 = makeFrame(1);
  SWTDAT output;
  SWTSEAMIX mix;
  INSDS insds;
  std::memset(&output, 0, sizeof(output));
  std::memset(&mix, 0, sizeof(mix));
  std::memset(&insds, 0, sizeof(insds));
  insds.ksmps = 32;
  CS_VAR_MEM mode = makeKSlot(csound, 0.0);
  CS_VAR_MEM param = makeKSlot(csound, 0.0);
  mix.in1 = &in1;
  mix.in2 = &in2;
  mix.out = &output;
  mix.kmode = &mode.value;
  mix.kparam = &param.value;
  mix.h.insdshead = &insds;

  in1.framecount = 1;
  in2.framecount = 1;
  in1.generation = 11;
  in2.generation = 11;
  fillSwt(in1, 0.5f);
  fillSwt(in2, 0.25f);

  ASSERT_EQ(swtseamixset(csound, &mix), OK);
  EXPECT_EQ(mix.bands, 2);
  EXPECT_EQ(mix.prevWin.size, static_cast<int32_t>(2 * sizeof(int32_t)));
  EXPECT_EQ(mix.prevG1.size, static_cast<int32_t>(2 * sizeof(cs_float)));
  EXPECT_EQ(mix.prevG2.size, static_cast<int32_t>(2 * sizeof(cs_float)));

  /* Simulate a reinit that raises the analysis level count, as when an
     orchestra re-runs swtanal/swtseamix with a larger i(gkLev) after
     reinit UPDATE.  The inputs and output are rebuilt for the new layout. */
  freeFrame(in1);
  freeFrame(in2);
  in1 = makeFrame(3);
  in2 = makeFrame(3);
  in1.framecount = 1;
  in2.framecount = 1;
  in1.generation = 11;
  in2.generation = 11;
  fillSwt(in1, 0.5f);
  fillSwt(in2, 0.25f);
  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &output);
  std::memset(&output, 0, sizeof(output));

  ASSERT_EQ(swtseamixset(csound, &mix), OK);
  EXPECT_EQ(mix.bands, 4);
  EXPECT_EQ(mix.prevWin.size, static_cast<int32_t>(4 * sizeof(int32_t)));
  EXPECT_EQ(mix.prevG1.size, static_cast<int32_t>(4 * sizeof(cs_float)));
  EXPECT_EQ(mix.prevG2.size, static_cast<int32_t>(4 * sizeof(cs_float)));

  /* The first performance call resets all four bands; with the old two-band
     buffers this wrote past the end of prevWin/prevG1/prevG2. */
  ASSERT_EQ(swtseamix(csound, &mix), OK);

  csound->Free(csound, mix.prevWin.auxp);
  csound->Free(csound, mix.prevG1.auxp);
  csound->Free(csound, mix.prevG2.auxp);
  mix.prevWin.auxp = nullptr;
  mix.prevG1.auxp = nullptr;
  mix.prevG2.auxp = nullptr;
  CS_VAR_TYPE_SWT.freeVariableMemory(csound, &output);
  freeFrame(in1);
  freeFrame(in2);
  csoundDestroy(csound);
}

}
