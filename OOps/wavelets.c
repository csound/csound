#include <float.h>
#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "wavelets.h"

#define SWT_PI 3.14159265358979323846
#define SWT_SQRT2 1.41421356237309504880
#define SWT_REAL(x) ((cs_double) (x))

static int32_t swt_int_arg(cs_float value) {
#ifdef USE_FLOAT
  /* The first out-of-range binary32 values are exactly +/- 2^31. */
  if (!(value > -0x1p31f && value < 0x1p31f)) return 0;
  return (int32_t) value;
#else
  cs_double v = (cs_double) value;
  if (v != v || v < -2147483647.0 || v > 2147483647.0) return 0;
  return (int32_t) v;
#endif
}

static int32_t swt_mod(int32_t n, int32_t N) {
  n %= N;
  if (n < 0) n += N;
  return n;
}

static int64_t swt_wrap64(int64_t n, int64_t N) {
  n %= N;
  if (n < 0) n += N;
  return n;
}

static uint32_t swtRunCounter = 0;

static int32_t swt_layout_equal_core(const SWTDAT *a, const SWTDAT *b) {
  if (a == NULL || b == NULL) return 0;
  return a->framesize == b->framesize && a->hopsize == b->hopsize &&
         a->levels == b->levels && a->capacity == b->capacity &&
         a->waveletFamily == b->waveletFamily &&
         a->waveletOrder == b->waveletOrder &&
         a->boundaryMode == b->boundaryMode &&
         a->windowPair == b->windowPair && a->olaMode == b->olaMode;
}

static int32_t swt_layout_equal(const SWTDAT *a, const SWTDAT *b) {
  return swt_layout_equal_core(a, b) && a->latency == b->latency;
}

int32_t swt_history_overrun(const SWTDAT *frame, uint64_t cursor) {
  uint64_t pending;
  if (frame == NULL || frame->framecount < cursor) return 1;
  pending = frame->framecount - cursor;
  if (frame->historyCount <= 0) return pending > 1;
  return pending > (uint64_t) frame->historyCount;
}

static uint64_t swt_restart_cursor(const SWTDAT *frame) {
  if (frame == NULL || frame->historyCount <= 0) return 0;
  return frame->framecount > (uint64_t) frame->historyCount
           ? frame->framecount - (uint64_t) frame->historyCount
           : 0;
}

void swt_free_aux(CSOUND *csound, SWT_AUXCH *aux) {
  if (aux == NULL) return;
  if (aux->auxp != NULL) csound->Free(csound, aux->auxp);
  aux->nxtchp = NULL;
  aux->size = 0;
  aux->auxp = NULL;
  aux->endp = NULL;
}

int32_t swt_alloc_aux(CSOUND *csound, size_t nbytes, SWT_AUXCH *aux) {
  if (aux == NULL || nbytes == 0) return NOTOK;
  if (aux->auxp != NULL) {
    if (aux->size == nbytes) {
      memset(aux->auxp, 0, nbytes);
      return OK;
    }
    swt_free_aux(csound, aux);
  }
  aux->auxp = csound->Calloc(csound, nbytes);
  if (aux->auxp == NULL) {
    aux->nxtchp = NULL;
    aux->size = 0;
    aux->endp = NULL;
    return NOTOK;
  }
  aux->nxtchp = NULL;
  aux->size = nbytes;
  aux->endp = (char *) aux->auxp + nbytes;
  return OK;
}

void swt_free_var_mem(void *csnd, void *varMem) {
  CSOUND *csound = (CSOUND *) csnd;
  SWTDAT *frame = (SWTDAT *) varMem;
  if (csound == NULL || frame == NULL) return;
  swt_free_aux(csound, &frame->frame);
  swt_free_aux(csound, &frame->history);
}

static int64_t swt_step(int32_t level) {
  int64_t step = 1;
  int32_t i;
  for (i = 1; i < level; i++) {
    if (step > INT64_MAX / 2) return 0;
    step *= 2;
  }
  return step;
}

static int32_t swt_max_levels(int32_t N, int32_t L) {
  int64_t step = 1;
  int32_t levels = 0;
  while (step > 0 && step <= N && step * L <= N && step < N) {
    levels++;
    if (step > INT64_MAX / 2) break;
    step *= 2;
  }
  return levels;
}

static void swt_make_high(const cs_float *low, int32_t length, cs_float *high) {
  int32_t k;
  for (k = 0; k < length; k++) {
    high[k] = (k & 1) ? -low[length - 1 - k] : low[length - 1 - k];
  }
}

static void swt_make_windows(cs_float *windows, int32_t N, int32_t mode) {
  int32_t n;
  if (mode == SWT_WINDOW_SQRT_HANN) {
#ifdef USE_FLOAT
    /* sqrt(0.5 - 0.5*cos(2*x)) = sin(x) on this interval. Evaluating
       the sine directly retains both small window endpoints. */
    cs_float step = FL(SWT_PI) / (cs_float) N;
    for (n = 0; n <= (N - 1) / 2; n++) {
      windows[n] = windows[N - 1 - n] =
        SIN(step * ((cs_float) n + FL(0.5)));
    }
#else
    for (n = 0; n < N; n++) {
      cs_double w = 0.5 - 0.5 * cos(2.0 * SWT_PI * ((cs_double) n + 0.5) /
                                 (cs_double) N);
      windows[n] = (cs_float) sqrt(w);
    }
#endif
  } else {
    for (n = 0; n < N; n++) windows[n] = 1.0;
  }
}

int32_t swt_band_offset(const SWTDAT *frame, int32_t band) {
  return SwtDataBandOffset(frame, band);
}

int32_t swt_band_size(const SWTDAT *frame, int32_t band) {
  return SwtDataBandSize(frame, band);
}

PUBLIC int32_t csoundSwtDataFrameSize(const SWTDAT *swtdat) {
  return SwtDataFrameSize(swtdat);
}

PUBLIC int32_t csoundSwtDataHopSize(const SWTDAT *swtdat) {
  return SwtDataHopSize(swtdat);
}

PUBLIC int32_t csoundSwtDataLevels(const SWTDAT *swtdat) {
  return SwtDataLevels(swtdat);
}

PUBLIC int32_t csoundSwtDataWaveletFamily(const SWTDAT *swtdat) {
  return SwtDataWaveletFamily(swtdat);
}

PUBLIC int32_t csoundSwtDataWaveletOrder(const SWTDAT *swtdat) {
  return SwtDataWaveletOrder(swtdat);
}

PUBLIC int32_t csoundSwtDataBoundaryMode(const SWTDAT *swtdat) {
  return SwtDataBoundaryMode(swtdat);
}

PUBLIC int32_t csoundSwtDataWindowPair(const SWTDAT *swtdat) {
  return SwtDataWindowPair(swtdat);
}

PUBLIC int32_t csoundSwtDataOlaMode(const SWTDAT *swtdat) {
  return SwtDataOlaMode(swtdat);
}

PUBLIC int32_t csoundSwtDataLatency(const SWTDAT *swtdat) {
  return SwtDataLatency(swtdat);
}

PUBLIC int32_t csoundSwtDataCapacity(const SWTDAT *swtdat) {
  return SwtDataCapacity(swtdat);
}

PUBLIC cs_float64 csoundSwtDataSampleRate(const SWTDAT *swtdat) {
  return SwtDataSampleRate(swtdat);
}

PUBLIC uint64_t csoundSwtDataFramecount(const SWTDAT *swtdat) {
  return SwtDataFramecount(swtdat);
}

PUBLIC uint64_t csoundSwtDataRevision(const SWTDAT *swtdat) {
  return SwtDataRevision(swtdat);
}

PUBLIC int32_t csoundSwtDataBandOffset(const SWTDAT *swtdat, int32_t band) {
  return SwtDataBandOffset(swtdat, band);
}

PUBLIC int32_t csoundSwtDataBandSize(const SWTDAT *swtdat, int32_t band) {
  return SwtDataBandSize(swtdat, band);
}

PUBLIC const cs_float *csoundGetSwtData(const SWTDAT *swtdat) {
  return GetSwtData(swtdat);
}

int32_t swt_forward(const cs_float *low, const cs_float *high, int32_t length,
                    int32_t N, int32_t J, cs_float *work, cs_float *tmp,
                    cs_float *frame) {
  const cs_float scale = (cs_float) (1.0 / SWT_SQRT2);
  int32_t j, n, k;

  if (low == NULL || high == NULL || work == NULL || tmp == NULL ||
      frame == NULL || length <= 0 || N <= 0 || J <= 0) {
    return NOTOK;
  }
  for (j = 1; j <= J; j++) {
    int64_t step64 = swt_step(j);
    int32_t step, band;
    cs_float *detail;
    if (step64 <= 0 || step64 > INT32_MAX) return NOTOK;
    step = (int32_t) step64;
    if ((int64_t) step * length > N) return NOTOK;
    band = J - j + 1;
    detail = frame + band * N;
    for (n = 0; n < N; n++) {
      cs_float a = 0.0;
      cs_float d = 0.0;
      for (k = 0; k < length; k++) {
        cs_float v = work[swt_mod(n - k * step, N)];
        a += low[k] * v;
        d += high[k] * v;
      }
      tmp[n] = scale * a;
      detail[n] = scale * d;
    }
    memcpy(work, tmp, (size_t) N * sizeof(cs_float));
  }
  memcpy(frame, work, (size_t) N * sizeof(cs_float));
  return OK;
}

int32_t swt_inverse(const cs_float *low, const cs_float *high, int32_t length,
                    int32_t N, int32_t J, const cs_float *frame, cs_float *work,
                    cs_float *tmp) {
  const cs_float scale = (cs_float) (1.0 / SWT_SQRT2);
  int32_t j, n, k;

  if (low == NULL || high == NULL || frame == NULL || work == NULL ||
      tmp == NULL || length <= 0 || N <= 0 || J <= 0) {
    return NOTOK;
  }
  memcpy(work, frame, (size_t) N * sizeof(cs_float));
  for (j = J; j >= 1; j--) {
    int64_t step64 = swt_step(j);
    int32_t step, band;
    const cs_float *detail;
    if (step64 <= 0 || step64 > INT32_MAX) return NOTOK;
    step = (int32_t) step64;
    if ((int64_t) step * length > N) return NOTOK;
    band = J - j + 1;
    detail = frame + band * N;
    for (n = 0; n < N; n++) {
      cs_float a = 0.0;
      cs_float d = 0.0;
      for (k = 0; k < length; k++) {
        int32_t idx = swt_mod(n + k * step, N);
        a += low[k] * work[idx];
        d += high[k] * detail[idx];
      }
      tmp[n] = scale * (a + d);
    }
    memcpy(work, tmp, (size_t) N * sizeof(cs_float));
  }
  return OK;
}

static int32_t swt_set_metadata(CSOUND *csound, SWTDAT *frame, int32_t N,
                                 int32_t H, int32_t J, int32_t family,
                                 int32_t order, int32_t window, int32_t ola,
                                 int32_t historyCount, int64_t startSample) {
  if (frame == NULL || N < 2 || H < 1 || H > N || J < 1 || historyCount < 1) {
    return NOTOK;
  }
  if ((int64_t) (J + 1) * N > INT32_MAX ||
      (int64_t) historyCount * (J + 1) * N > INT32_MAX / 4) {
    return NOTOK;
  }
  frame->framesize = N;
  frame->hopsize = H;
  frame->levels = J;
  frame->waveletFamily = family;
  frame->waveletOrder = order;
  frame->boundaryMode = SWT_BOUNDARY_PERIODIC;
  frame->windowPair = window;
  frame->olaMode = ola;
  frame->latency = N;
  frame->capacity = (J + 1) * N;
  frame->historyCount = historyCount;
  frame->framecount = 0;
  frame->revision = 0;
  frame->generation = (uint64_t) ATOMIC_INCR(swtRunCounter);
  frame->startSample = startSample;
  frame->sampleRate = (cs_float64) csound->esr;
  return OK;
}

void swt_copy_frame(CSOUND *csound, SWTDAT *dest, const SWTDAT *src) {
  size_t bytes;
  size_t historyBytes;
  if (dest == NULL || src == NULL || dest == src) return;
  bytes = (size_t) src->capacity * sizeof(cs_float);
  historyBytes = bytes * (size_t) src->historyCount;
  memcpy(dest, src, offsetof(SWTDAT, frame));
  if (bytes > 0 && (dest->frame.auxp == NULL || dest->frame.size < bytes)) {
    swt_alloc_aux(csound, bytes, &dest->frame);
  }
  if (historyBytes > 0 &&
      (dest->history.auxp == NULL || dest->history.size < historyBytes)) {
    swt_alloc_aux(csound, historyBytes, &dest->history);
  }
  if (bytes > 0 && src->frame.auxp != NULL && dest->frame.auxp != NULL) {
    memcpy(dest->frame.auxp, src->frame.auxp, bytes);
  }
  if (historyBytes > 0 && src->history.auxp != NULL &&
      dest->history.auxp != NULL) {
    memcpy(dest->history.auxp, src->history.auxp, historyBytes);
  }
}

int32_t swtanalset(CSOUND *csound, SWTANAL *p) {
  int32_t L = 0, N, H, J, family, order, boundary, window, ola;
  int32_t maxLevels, historyCount, ksmps;
  int64_t frames, capacity;
  const cs_float *low;

  if (p == NULL || p->out == NULL) return NOTOK;
  N = swt_int_arg(*p->framesize);
  H = swt_int_arg(*p->hopsize);
  family = swt_int_arg(*p->family);
  order = swt_int_arg(*p->order);
  J = p->levels != NULL ? swt_int_arg(*p->levels) : -1;
  boundary = p->boundary != NULL ? swt_int_arg(*p->boundary) : 0;
  window = p->window != NULL ? swt_int_arg(*p->window) : 1;
  ola = p->ola != NULL ? swt_int_arg(*p->ola) : 0;
  if (N < 2 || H < 1 || H > N) {
    csound->InitError(csound, Str("swtanal: invalid frame size or hop size\n"));
    return NOTOK;
  }
  if (boundary != SWT_BOUNDARY_PERIODIC) {
    csound->InitError(csound, Str("swtanal: only periodic boundary is supported\n"));
    return NOTOK;
  }
  if (window != SWT_WINDOW_NONE && window != SWT_WINDOW_SQRT_HANN) {
    csound->InitError(csound, Str("swtanal: invalid window\n"));
    return NOTOK;
  }
  if (ola != SWT_OLA_AUTO && ola != SWT_OLA_DIRECT &&
      ola != SWT_OLA_OVERLAP_ADD) {
    csound->InitError(csound, Str("swtanal: invalid overlap-add mode\n"));
    return NOTOK;
  }
  low = swt_get_coefficients(family, order, &L);
  if (low == NULL || L < 1 || L > N) {
    csound->InitError(csound, Str("swtanal: invalid wavelet family or order\n"));
    return NOTOK;
  }
  maxLevels = swt_max_levels(N, L);
  if (maxLevels < 1) {
    csound->InitError(csound, Str("swtanal: frame size is too small for wavelet\n"));
    return NOTOK;
  }
  if (J < 0 || J > maxLevels) J = maxLevels;
  if (J == 0) J = 1;
  capacity = (int64_t) (J + 1) * N;
  if (capacity > INT32_MAX) {
    csound->InitError(csound, Str("swtanal: frame capacity is too large\n"));
    return NOTOK;
  }
  if (window == SWT_WINDOW_NONE && H < N) {
    csound->InitError(csound, Str("swtanal: H < N requires a window\n"));
    return NOTOK;
  }
  if (ola == SWT_OLA_AUTO) ola = H == N ? SWT_OLA_DIRECT : SWT_OLA_OVERLAP_ADD;
  if (ola == SWT_OLA_DIRECT && H != N) {
    csound->InitError(csound, Str("swtanal: direct mode requires H == N\n"));
    return NOTOK;
  }
  if (ola == SWT_OLA_OVERLAP_ADD && window == SWT_WINDOW_NONE) {
    csound->InitError(csound, Str("swtanal: overlap-add requires a window\n"));
    return NOTOK;
  }
  if (ola == SWT_OLA_OVERLAP_ADD && H == N) {
    csound->InitError(csound, Str("swtanal: overlap-add requires H < N\n"));
    return NOTOK;
  }
  if (ola == SWT_OLA_DIRECT) window = SWT_WINDOW_NONE;
  ksmps = csound->ksmps > (int32_t) CS_KSMPS ? csound->ksmps :
          (int32_t) CS_KSMPS;
  frames = ((int64_t) ksmps + H - 1) / H +
           ((int64_t) N + H - 1) / H + 2;
  if (frames < 1 || frames > INT32_MAX) {
    csound->InitError(csound, Str("swtanal: frame history is too large\n"));
    return NOTOK;
  }
  historyCount = (int32_t) frames;
  if ((size_t) capacity > SIZE_MAX / (size_t) historyCount / sizeof(cs_float)) {
    csound->InitError(csound, Str("swtanal: frame history is too large\n"));
    return NOTOK;
  }
  if (swt_set_metadata(csound, p->out, N, H, J, family, order, window, ola,
                        historyCount,
                        (int64_t) csound->GetCurrentTimeSamples(csound) +
                            (int64_t) p->h.insdshead->ksmps_offset) != OK) {
    csound->InitError(csound, Str("swtanal: invalid SWT metadata\n"));
    return NOTOK;
  }
  p->N = N;
  p->H = H;
  p->J = J;
  p->filterLength = L;
  p->inputCount = 0;
  p->low = low;
  swt_alloc_aux(csound, (size_t) p->out->capacity * sizeof(cs_float),
                &p->out->frame);
  swt_alloc_aux(csound, (size_t) p->out->capacity *
                (size_t) historyCount * sizeof(cs_float),
                &p->out->history);
  csound->AuxAlloc(csound, (size_t) N * sizeof(cs_float), &p->input);
  csound->AuxAlloc(csound, (size_t) N * sizeof(cs_float), &p->scratch);
  csound->AuxAlloc(csound, (size_t) N * sizeof(cs_float), &p->scratch2);
  csound->AuxAlloc(csound, (size_t) N * sizeof(cs_float), &p->windows);
  csound->AuxAlloc(csound, (size_t) L * sizeof(cs_float), &p->highBuf);
  if (p->out->frame.auxp == NULL || p->out->history.auxp == NULL ||
      p->input.auxp == NULL || p->scratch.auxp == NULL ||
      p->scratch2.auxp == NULL || p->windows.auxp == NULL ||
      p->highBuf.auxp == NULL) {
    csound->InitError(csound, Str("swtanal: memory allocation failed\n"));
    return NOTOK;
  }
  swt_make_windows((cs_float *) p->windows.auxp, N, window);
  swt_make_high(low, L, (cs_float *) p->highBuf.auxp);
  p->high = (const cs_float *) p->highBuf.auxp;
  memset(p->input.auxp, 0, (size_t) N * sizeof(cs_float));
  memset(p->out->frame.auxp, 0, (size_t) p->out->capacity * sizeof(cs_float));
  memset(p->out->history.auxp, 0,
         (size_t) p->out->capacity * (size_t) historyCount * sizeof(cs_float));
  return OK;
}

int32_t swtanal(CSOUND *csound, SWTANAL *p) {
  uint32_t start = p->h.insdshead->ksmps_offset;
  uint32_t early = p->h.insdshead->ksmps_no_end;
  uint32_t nsmps = CS_KSMPS - early;
  uint32_t i;
  cs_float *input = (cs_float *) p->input.auxp;
  cs_float *work = (cs_float *) p->scratch.auxp;
  cs_float *tmp = (cs_float *) p->scratch2.auxp;
  cs_float *windows = (cs_float *) p->windows.auxp;
  cs_float *frame = (cs_float *) p->out->frame.auxp;
  cs_float *history = (cs_float *) p->out->history.auxp;
  int32_t writeIndex = p->inputCount % p->N;
  int32_t n;

  if (input == NULL || work == NULL || tmp == NULL || windows == NULL ||
      frame == NULL || history == NULL) {
    return NOTOK;
  }
  {
    int64_t blockStart =
        csound->GetCurrentTimeSamples(csound) - (int64_t) csound->ksmps;
    int64_t inputOffset = 0;
    if (csound->spin != NULL && p->h.insdshead->spin != NULL &&
        csound->inchnls > 0) {
      inputOffset = (int64_t) (p->h.insdshead->spin - csound->spin) /
                    (int64_t) csound->inchnls;
    }
    if (inputOffset < 0) inputOffset = 0;
    if (blockStart + inputOffset + (int64_t) start < p->out->startSample) {
      int64_t skip = p->out->startSample -
                     (blockStart + inputOffset + (int64_t) start);
      if (skip >= (int64_t) nsmps - (int64_t) start) return OK;
      start += (uint32_t) skip;
    }
  }
  for (i = start; i < nsmps; i++) {
    input[writeIndex] = (cs_float) p->ain[i];
    writeIndex = (writeIndex + 1) % p->N;
    p->inputCount++;
    if (p->inputCount >= p->N && (p->inputCount - p->N) % p->H == 0) {
      int32_t slot;
      for (n = 0; n < p->N; n++) {
        int32_t idx = (writeIndex + n) % p->N;
        work[n] = input[idx] * windows[n];
      }
      if (swt_forward(p->low, p->high, p->filterLength, p->N, p->J,
                      work, tmp, frame) != OK) {
        return NOTOK;
      }
      slot = (int32_t) (p->out->framecount % (uint64_t) p->out->historyCount);
      memcpy(history + (size_t) slot * (size_t) p->out->capacity, frame,
             (size_t) p->out->capacity * sizeof(cs_float));
      p->out->framecount++;
      p->out->revision++;
    }
  }
  return OK;
}

int32_t swtgetset(CSOUND *csound, SWTGET *p) {
  int32_t band = -1;
  int32_t size;
  if (p == NULL || p->in == NULL) return NOTOK;
  if (p->band != NULL) band = swt_int_arg(*p->band);
  size = SwtDataBandSize(p->in, band);
  if (size <= 0) {
    csound->InitError(csound, Str("swtget: invalid band selector\n"));
    return NOTOK;
  }
  p->bandValue = band;
  p->count = size;
  p->frameSize = p->in->framesize;
  p->levels = p->in->levels;
  p->capacity = p->in->capacity;
  if (tabinit(csound, p->out, size, p->h.insdshead) != OK) {
    csound->InitError(csound, Str("swtget: array allocation failed\n"));
    return NOTOK;
  }
  return OK;
}

int32_t swtget(CSOUND *csound, SWTGET *p) {
  int32_t offset = SwtDataBandOffset(p->in, p->bandValue);
  int32_t size = SwtDataBandSize(p->in, p->bandValue);
  int32_t i;
  const cs_float *data;
  if (offset < 0 || size != p->count || p->in->frame.auxp == NULL ||
      p->in->framesize != p->frameSize || p->in->levels != p->levels ||
      p->in->capacity != p->capacity) {
    return csound->PerfError(csound, &p->h,
                             Str("swtget: SWT frame layout changed\n"));
  }
  data = (const cs_float *) p->in->frame.auxp + offset;
  if (p->out->data == NULL) return NOTOK;
  for (i = 0; i < p->count; i++) p->out->data[i] = (cs_float) data[i];
  return OK;
}

static int32_t swt_band_array_length(const ARRAYDAT *array, size_t *length) {
  if (array == NULL || array->data == NULL ||
      array->arrayMemberSize < (int32_t) sizeof(cs_float)) {
    return NOTOK;
  }
  return csound_array_member_count(array, length);
}

static void swt_apply_band(cs_float *frame, int32_t offset, int32_t size,
                           const cs_float *values) {
  int32_t i;
  for (i = 0; i < size; i++) frame[offset + i] = (cs_float) values[i];
}

int32_t swtsetset(CSOUND *csound, SWTSET *p) {
  int32_t band = -1;
  size_t available;
  if (p == NULL || p->in == NULL || p->out == NULL) return NOTOK;
  if (p->band != NULL) band = swt_int_arg(*p->band);
  if (SwtDataBandSize(p->in, band) <= 0) {
    csound->InitError(csound, Str("swtset: invalid band selector\n"));
    return NOTOK;
  }
  p->bandValue = band;
  p->count = SwtDataBandSize(p->in, band);
  if (swt_band_array_length(p->bands, &available) != OK ||
      available < (size_t) p->count) {
    csound->InitError(csound, Str("swtset: input array is too small\n"));
    return NOTOK;
  }
  swt_copy_frame(csound, p->out, p->in);
  p->lastFrame = p->in->framecount;
  p->generation = p->in->generation;
  p->streamStart = p->in->startSample;
  return OK;
}

int32_t swtset(CSOUND *csound, SWTSET *p) {
  int32_t band = p->bandValue;
  int32_t offset = SwtDataBandOffset(p->out, band);
  int32_t size = SwtDataBandSize(p->out, band);
  cs_float *data = (cs_float *) p->out->frame.auxp;
  size_t bytes = (size_t) p->out->capacity * sizeof(cs_float);
  size_t available;
  if (!swt_layout_equal(p->in, p->out)) {
    return csound->PerfError(csound, &p->h,
                             Str("swtset: SWT frame layout changed\n"));
  }
  if (offset < 0 || size <= 0 || data == NULL ||
      swt_band_array_length(p->bands, &available) != OK ||
      available < (size_t) size) {
    return csound->PerfError(csound, &p->h,
                             Str("swtset: input array is too short\n"));
  }
  if (p->in->generation != p->generation ||
      p->in->startSample != p->streamStart ||
      p->in->framecount < p->lastFrame) {
    p->lastFrame = swt_restart_cursor(p->in);
    p->generation = p->in->generation;
    p->streamStart = p->in->startSample;
    if (p->out != p->in) {
      p->out->framecount = p->lastFrame;
      p->out->revision = p->in->revision;
      p->out->generation = p->in->generation;
      p->out->startSample = p->in->startSample;
      if (p->out->frame.auxp != NULL)
        memset(p->out->frame.auxp, 0, bytes);
      if (p->out->history.auxp != NULL)
        memset(p->out->history.auxp, 0,
               bytes * (size_t) p->out->historyCount);
    }
  }
  if (swt_history_overrun(p->in, p->lastFrame)) {
    return csound->PerfError(csound, &p->h,
                             Str("swtset: SWT history overrun\n"));
  }
  if (p->in->framecount > p->lastFrame &&
      p->in->capacity == p->out->capacity &&
      p->in->frame.auxp != NULL && p->in->history.auxp != NULL &&
      p->out->history.auxp != NULL &&
      p->in->historyCount > 0 && p->out->historyCount > 0) {
    while (p->lastFrame < p->in->framecount) {
      size_t outSlot = (size_t) (p->lastFrame %
                                (uint64_t) p->out->historyCount);
      size_t inSlot = (size_t) (p->lastFrame %
                               (uint64_t) p->in->historyCount);
      cs_float *edited = (cs_float *) p->out->history.auxp +
                      outSlot * (size_t) p->out->capacity;
      memcpy(edited,
             (const cs_float *) p->in->history.auxp +
             inSlot * (size_t) p->in->capacity, bytes);
      swt_apply_band(edited, offset, size, p->bands->data);
      p->lastFrame++;
    }
    memcpy(data, (const cs_float *) p->in->frame.auxp, bytes);
    p->out->framecount = p->lastFrame;
  }
  swt_apply_band(data, offset, size, p->bands->data);
  if (p->out->history.auxp != NULL && p->out->historyCount > 0 &&
      p->out->framecount > 0) {
    size_t slot = (size_t) ((p->out->framecount - 1) %
                            (uint64_t) p->out->historyCount);
    memcpy((cs_float *) p->out->history.auxp + slot * (size_t) p->out->capacity,
           data, bytes);
  }
  p->out->revision++;
  return OK;
}

static cs_double swt_ola_denominator(const cs_float *windows, int32_t N, int32_t H,
                                  int64_t q, const cs_float *denom) {
  int64_t k;
  cs_double sum = 0;
  if (q >= (int64_t) N - 1) {
    return denom[(int32_t) (q % (int64_t) H)];
  }
  for (k = q / (int64_t) H; k >= 0 && q - k * (int64_t) H < (int64_t) N;
       k--) {
    int32_t n = (int32_t) (q - k * (int64_t) H);
    sum += (cs_double) windows[n] * windows[n];
  }
  return sum > SWT_REAL(1e-12) ? sum : 1;
}

static int32_t swt_synth_add_frame(CSOUND *csound, SWTSYNTH *p,
                                   const cs_float *source) {
  cs_float *recon = (cs_float *) p->recon.auxp;
  cs_float *work = (cs_float *) p->scratch.auxp;
  cs_float *tmp = (cs_float *) p->scratch2.auxp;
  cs_float *windows = (cs_float *) p->windows.auxp;
  cs_float *denom = (cs_float *) p->denom.auxp;
  cs_float *outbuf = (cs_float *) p->outbuf.auxp;
  int64_t frameOffset = (int64_t) p->nextFrame * (int64_t) p->H;
  int64_t offsetPlusLatency;
  int64_t start;
  int32_t n;
  if (frameOffset > INT64_MAX - (int64_t) p->latency) return NOTOK;
  offsetPlusLatency = frameOffset + (int64_t) p->latency;
  if (p->timeBase > INT64_MAX - offsetPlusLatency ||
      p->timeBase < INT64_MIN + offsetPlusLatency)
    return NOTOK;
  start = p->timeBase + offsetPlusLatency;

  if (recon == NULL || work == NULL || tmp == NULL || windows == NULL ||
      denom == NULL || outbuf == NULL) {
    return NOTOK;
  }
  if (swt_inverse(p->low, p->high, p->filterLength, p->N, p->J,
                  source, work, tmp) != OK) {
    return NOTOK;
  }
  memcpy(recon, work, (size_t) p->N * sizeof(cs_float));
  for (n = 0; n < p->N; n++) {
    int64_t pos = start + n;
    int64_t idx = swt_wrap64(pos, (int64_t) p->buflen);
    cs_float value = recon[n];
    if (p->olaMode == SWT_OLA_OVERLAP_ADD) {
      int64_t q = (int64_t) (p->nextFrame - p->firstFrame) * (int64_t) p->H +
                  (int64_t) n;
      cs_double weightSum = swt_ola_denominator(windows, p->N, p->H, q, denom);
      value *= windows[n] / (cs_float) weightSum;
    }
    outbuf[idx] += value;
  }
  return OK;
}

int32_t swtsynthset(CSOUND *csound, SWTSYNTH *p) {
  int32_t N, H, J, L, historyCount, ksmps, capacity;
  int64_t buflen;
  cs_float *windows, *denom;
  int32_t i;

  if (p == NULL || p->in == NULL) return NOTOK;
  N = p->in->framesize;
  H = p->in->hopsize;
  J = p->in->levels;
  historyCount = p->in->historyCount;
  capacity = p->in->capacity;
  if (N < 2 || H < 1 || H > N || J < 1 || historyCount < 0 ||
      capacity != (J + 1) * N || p->in->frame.auxp == NULL) {
    csound->InitError(csound, Str("swtsynth: uninitialised SWT frame\n"));
    return NOTOK;
  }
  p->low = swt_get_coefficients(p->in->waveletFamily,
                                p->in->waveletOrder, &L);
  if (p->low == NULL || L < 1 || L > N) {
    csound->InitError(csound, Str("swtsynth: invalid wavelet metadata\n"));
    return NOTOK;
  }
  p->N = N;
  p->H = H;
  p->J = J;
  p->latency = p->in->latency > 0 ? p->in->latency : N;
  p->capacity = capacity;
  p->filterLength = L;
  if (p->in->olaMode < SWT_OLA_AUTO ||
      p->in->olaMode > SWT_OLA_OVERLAP_ADD) {
    csound->InitError(csound, Str("swtsynth: invalid overlap-add mode\n"));
    return NOTOK;
  }
  p->olaMode = p->in->olaMode == SWT_OLA_DIRECT ?
               SWT_OLA_DIRECT : SWT_OLA_OVERLAP_ADD;
  if (p->in->framecount > (uint64_t) (INT64_MAX / H)) {
    csound->InitError(csound, Str("swtsynth: frame count is too large\n"));
    return NOTOK;
  }
  p->firstFrame = p->in->framecount;
  p->nextFrame = p->firstFrame;
  p->generation = p->in->generation;
  p->streamStart = p->in->startSample;
  p->synthStart = (int64_t) csound->GetCurrentTimeSamples(csound) +
                  (int64_t) p->h.insdshead->ksmps_offset;
  p->timeBase = p->in->framecount == 0 ?
                p->streamStart - p->synthStart : 0;
  p->outpos = (int64_t) (p->nextFrame * (uint64_t) H);
  p->originOffset = p->outpos;
  ksmps = CS_KSMPS;
  buflen = (int64_t) 2 * N + H + 2 * (int64_t) ksmps + 8;
  if (buflen > INT32_MAX) {
    csound->InitError(csound, Str("swtsynth: buffer is too large\n"));
    return NOTOK;
  }
  p->buflen = (int32_t) buflen;
  csound->AuxAlloc(csound, (size_t) N * sizeof(cs_float), &p->recon);
  csound->AuxAlloc(csound, (size_t) N * sizeof(cs_float), &p->scratch);
  csound->AuxAlloc(csound, (size_t) N * sizeof(cs_float), &p->scratch2);
  csound->AuxAlloc(csound, (size_t) N * sizeof(cs_float), &p->windows);
  csound->AuxAlloc(csound, (size_t) H * sizeof(cs_float), &p->denom);
  csound->AuxAlloc(csound, (size_t) L * sizeof(cs_float), &p->highBuf);
  csound->AuxAlloc(csound, (size_t) p->buflen * sizeof(cs_float), &p->outbuf);
  if (p->recon.auxp == NULL || p->scratch.auxp == NULL ||
      p->scratch2.auxp == NULL || p->windows.auxp == NULL ||
      p->denom.auxp == NULL || p->highBuf.auxp == NULL ||
      p->outbuf.auxp == NULL) {
    csound->InitError(csound, Str("swtsynth: memory allocation failed\n"));
    return NOTOK;
  }
  windows = (cs_float *) p->windows.auxp;
  denom = (cs_float *) p->denom.auxp;
  swt_make_windows(windows, N, p->olaMode == SWT_OLA_OVERLAP_ADD ?
                   SWT_WINDOW_SQRT_HANN : SWT_WINDOW_NONE);
  swt_make_high(p->low, L, (cs_float *) p->highBuf.auxp);
  p->high = (const cs_float *) p->highBuf.auxp;
  for (i = 0; i < H; i++) {
    cs_double sum = 0;
    int32_t n;
    if (p->olaMode == SWT_OLA_DIRECT) {
      denom[i] = 1.0;
      continue;
    }
    for (n = i; n < N; n += H) sum += (cs_double) windows[n] * windows[n];
    denom[i] = (cs_float) (sum > SWT_REAL(1e-12) ? sum : 1);
  }
  memset(p->outbuf.auxp, 0, (size_t) p->buflen * sizeof(cs_float));
  return OK;
}

int32_t swtsynth(CSOUND *csound, SWTSYNTH *p) {
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early = p->h.insdshead->ksmps_no_end;
  uint32_t nsmps = CS_KSMPS - early;
  uint32_t i;
  int64_t clearFrom;
  int64_t clearEnd;
  int64_t pos;
  int64_t scheduled;
  cs_float *outbuf = (cs_float *) p->outbuf.auxp;
  cs_float *history = (cs_float *) p->in->history.auxp;
  cs_float *latest = (cs_float *) p->in->frame.auxp;

  if (outbuf == NULL || latest == NULL) return NOTOK;
  if (p->in->framesize != p->N || p->in->hopsize != p->H ||
      p->in->levels != p->J) {
    return NOTOK;
  }
  if (p->in->framecount > (uint64_t) (INT64_MAX / p->H)) {
    return csound->PerfError(csound, &p->h,
                             Str("swtsynth: frame count is too large\n"));
  }
  if (p->in->generation != p->generation ||
      p->in->startSample != p->streamStart ||
      p->in->framecount < p->nextFrame) {
    p->nextFrame = swt_restart_cursor(p->in);
    p->firstFrame = p->nextFrame;
    p->generation = p->in->generation;
    p->streamStart = p->in->startSample;
    p->timeBase = p->streamStart - p->synthStart + p->originOffset;
    clearFrom = p->timeBase > p->outpos ? p->timeBase : p->outpos;
    clearEnd = p->outpos + (int64_t) p->buflen;
    for (pos = clearFrom; pos < clearEnd; pos++) {
      outbuf[swt_wrap64(pos, (int64_t) p->buflen)] = 0.0;
    }
    while (p->nextFrame < p->in->framecount) {
      scheduled = p->timeBase +
                  (int64_t) (p->nextFrame * (uint64_t) p->H) +
                  (int64_t) p->latency;
      if (scheduled >= p->outpos) break;
      p->nextFrame++;
    }
    p->firstFrame = p->nextFrame;
  }
  if (swt_history_overrun(p->in, p->nextFrame)) {
    return csound->PerfError(csound, &p->h,
                             Str("swtsynth: SWT history overrun\n"));
  }
  for (i = 0; i < offset && i < (uint32_t) CS_KSMPS; i++) p->aout[i] = 0;
  for (i = nsmps; i < (uint32_t) CS_KSMPS; i++) p->aout[i] = 0;
  for (i = offset; i < nsmps; i++) {
    while (p->nextFrame < p->in->framecount) {
      uint64_t m = p->nextFrame;
      const cs_float *source;
      if (history != NULL && p->in->historyCount > 0) {
        size_t slot = (size_t) (m % (uint64_t) p->in->historyCount);
        source = history + slot * (size_t) p->capacity;
      } else {
        source = latest;
      }
      if (swt_synth_add_frame(csound, p, source) != OK) break;
      p->nextFrame++;
    }
    {
      int64_t idx = swt_wrap64(p->outpos, (int64_t) p->buflen);
      p->aout[i] = (cs_float) outbuf[idx];
      outbuf[idx] = 0.0;
    }
    p->outpos++;
  }
  return OK;
}

static const cs_double swtaddsyn_poles[12] = {
  0.3609, 2.7412, 11.1573, 44.7581, 179.6242, 798.4578,
  1.2524, 5.5671, 22.3423, 89.6271, 364.7914, 2770.1114
};

static cs_float swtaddsyn_allpass(cs_float input, const cs_float *coef,
                                   cs_float *xnm1, cs_float *ynm1,
                                   int32_t count) {
  cs_float xn = input;
  int32_t j;
  for (j = 0; j < count; j++) {
    cs_float yn = coef[j] * (xn - ynm1[j]) + xnm1[j];
    xnm1[j] = xn;
    ynm1[j] = yn;
    xn = yn;
  }
  return xn;
}

int32_t swtaddsynset(CSOUND *csound, SWT_ADDSYN *p) {
  int32_t framesize, bands, i;
  size_t bandBytes, stateBytes;
  cs_float *coef;

  if (p == NULL || p->in == NULL) return NOTOK;
  framesize = p->in->framesize;
  if (framesize < 2 || p->in->hopsize < 1 || p->in->hopsize > framesize ||
      p->in->levels < 0 || p->in->capacity < framesize ||
      p->in->frame.auxp == NULL ||
      ((int64_t) p->in->levels + 1) * framesize != p->in->capacity) {
    csound->InitError(csound, Str("swtaddsyn: uninitialised SWT frame\n"));
    return NOTOK;
  }
  if (p->in->olaMode != SWT_OLA_DIRECT) {
    csound->InitError(csound,
                      Str("swtaddsyn: overlap-add SWT frames not supported\n"));
    return NOTOK;
  }
  bands = p->in->levels + 1;
  if ((size_t) bands > SIZE_MAX / 12 / sizeof(cs_float)) {
    csound->InitError(csound, Str("swtaddsyn: subband state is too large\n"));
    return NOTOK;
  }
  bandBytes = (size_t) bands * sizeof(cs_float);
  stateBytes = bandBytes * 12;
  p->bands = bands;
  p->framesize = framesize;
  p->hopsize = p->in->hopsize;
  p->latency = p->in->latency > 0 ? p->in->latency : framesize;
  p->generation = p->in->generation;
  p->streamStart = p->in->startSample;
  p->nextFrame = 0;
  p->outpos = (int64_t) csound->GetCurrentTimeSamples(csound);
  p->frameStart = p->streamStart + p->latency;
  if (p->in->framecount > (uint64_t) (INT64_MAX / p->hopsize)) {
    csound->InitError(csound, Str("swtaddsyn: SWT frame count is too large\n"));
    return NOTOK;
  }
  while (p->nextFrame < p->in->framecount && p->frameStart < p->outpos) {
    p->nextFrame++;
    p->frameStart += p->hopsize;
  }
  p->framePos = p->hopsize;

  csound->AuxAlloc(csound, 12 * sizeof(cs_float), &p->coef);
  csound->AuxAlloc(csound, stateBytes, &p->xnm1);
  csound->AuxAlloc(csound, stateBytes, &p->ynm1);
  csound->AuxAlloc(csound, bandBytes, &p->filtFreq);
  csound->AuxAlloc(csound, bandBytes, &p->prevPhase);
  csound->AuxAlloc(csound, bandBytes, &p->oscPhase);
  csound->AuxAlloc(csound, bandBytes, &p->bandScale);
  csound->AuxAlloc(csound, bandBytes, &p->freqReady);
  if (p->coef.auxp == NULL || p->xnm1.auxp == NULL || p->ynm1.auxp == NULL ||
      p->filtFreq.auxp == NULL || p->prevPhase.auxp == NULL ||
      p->oscPhase.auxp == NULL || p->bandScale.auxp == NULL ||
      p->freqReady.auxp == NULL) {
    csound->InitError(csound, Str("swtaddsyn: memory allocation failed\n"));
    return NOTOK;
  }
  memset(p->freqReady.auxp, 0, bandBytes);
  coef = (cs_float *) p->coef.auxp;
  for (i = 0; i < 12; i++) {
    cs_double polefreq = swtaddsyn_poles[i] * 15;
    cs_double alpha = SWT_REAL(TWOPI) * polefreq * SWT_REAL(0.5) *
                      (cs_double) p->h.insdshead->onedsr;
    cs_double beta = (1 - alpha) / (1 + alpha);
    coef[i] = (cs_float) -beta;
  }
  return OK;
}

int32_t swtaddsyn(CSOUND *csound, SWT_ADDSYN *p) {
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early = p->h.insdshead->ksmps_no_end;
  uint32_t nsmps = CS_KSMPS - early;
  uint32_t n;
  int32_t b;
  cs_float *aout = p->aout;
  cs_float *coef = (cs_float *) p->coef.auxp;
  cs_float *xnm1 = (cs_float *) p->xnm1.auxp;
  cs_float *ynm1 = (cs_float *) p->ynm1.auxp;
  cs_float *filtFreq = (cs_float *) p->filtFreq.auxp;
  cs_float *prevPhase = (cs_float *) p->prevPhase.auxp;
  cs_float *oscPhase = (cs_float *) p->oscPhase.auxp;
  cs_float *bandScale = (cs_float *) p->bandScale.auxp;
  cs_float *freqReady = (cs_float *) p->freqReady.auxp;
  const cs_float *frame;
  const cs_float *history;
  cs_double sr = (cs_double) CS_ESR;
  cs_double phaseStep = SWT_REAL(TWOPI) / sr;
  cs_double freqMax = sr * SWT_REAL(0.49);
  cs_double ratio = (cs_double) *p->kratio;
  cs_double stretch = (cs_double) *p->kstretch;
  cs_double shift = (cs_double) *p->kshift;
  cs_double thresh = (cs_double) *p->kthresh;
  cs_double slew = (cs_double) *p->kslew;
  size_t stateBytes = (size_t) p->bands * 12 * sizeof(cs_float);
  size_t bandBytes = (size_t) p->bands * sizeof(cs_float);

  if (aout == NULL || coef == NULL || xnm1 == NULL || ynm1 == NULL ||
      filtFreq == NULL || prevPhase == NULL || oscPhase == NULL ||
      bandScale == NULL || freqReady == NULL ||
      p->in->frame.auxp == NULL) return NOTOK;
  if (p->in->framesize != p->framesize ||
      p->in->hopsize != p->hopsize ||
      (p->in->latency > 0 ? p->in->latency : p->framesize) != p->latency ||
      p->in->olaMode != SWT_OLA_DIRECT ||
      (int64_t) p->in->levels + 1 != p->bands ||
      (int64_t) p->in->levels * p->framesize + p->framesize !=
          p->in->capacity) {
    return csound->PerfError(csound, &p->h,
                             Str("swtaddsyn: SWT frame layout changed\n"));
  }
  if (UNLIKELY(offset)) memset(aout, 0, offset * sizeof(cs_float));
  if (UNLIKELY(early)) memset(aout + nsmps, 0, early * sizeof(cs_float));
  if (slew < 0) slew = 0;
  else if (slew > 1) slew = 1;
  if (thresh < 0) thresh = -thresh;
  if (stretch < 0) stretch = -stretch;
#ifdef USE_FLOAT
  /* Apply the ratio before growing the power so a large stretch does
     not overflow an intermediate whose weighted value is finite. */
  bandScale[0] = ratio;
  for (b = 1; b < p->bands; b++) bandScale[b] = bandScale[b - 1] * stretch;
#else
  for (b = 0; b < p->bands; b++) {
    bandScale[b] = (cs_float) (ratio * pow(stretch, (cs_double) b));
  }
#endif
  if (p->in->generation != p->generation ||
      p->in->framecount < p->nextFrame) {
    memset(xnm1, 0, stateBytes);
    memset(ynm1, 0, stateBytes);
    memset(filtFreq, 0, bandBytes);
    memset(prevPhase, 0, bandBytes);
    memset(oscPhase, 0, bandBytes);
    memset(freqReady, 0, bandBytes);
    p->generation = p->in->generation;
    p->streamStart = p->in->startSample;
    p->nextFrame = swt_restart_cursor(p->in);
    if (p->in->framecount > (uint64_t) (INT64_MAX / p->hopsize)) {
      return csound->PerfError(csound, &p->h,
                               Str("swtaddsyn: SWT frame count is too large\n"));
    }
    p->frameStart = p->streamStart +
                    (int64_t) (p->nextFrame * (uint64_t) p->hopsize) +
                    p->latency;
    while (p->nextFrame < p->in->framecount && p->frameStart < p->outpos) {
      p->nextFrame++;
      p->frameStart += p->hopsize;
    }
    p->framePos = p->hopsize;
  }
  if (swt_history_overrun(p->in, p->nextFrame)) {
    return csound->PerfError(csound, &p->h,
                             Str("swtaddsyn: SWT history overrun\n"));
  }
  history = (const cs_float *) p->in->history.auxp;
  for (n = offset; n < nsmps; n++) {
    cs_float sum = 0.0;
    int64_t pos = p->outpos + (int64_t) n;
    if (p->framePos >= p->hopsize) {
      if (p->nextFrame >= p->in->framecount || pos < p->frameStart) {
        aout[n] = 0.0;
        continue;
      }
      p->framePos = 0;
    }
    if (history != NULL && p->in->historyCount > 0) {
      size_t slot = (size_t) (p->nextFrame % (uint64_t) p->in->historyCount);
      frame = history + slot * (size_t) p->in->capacity;
    } else {
      frame = (const cs_float *) p->in->frame.auxp;
    }
    for (b = 0; b < p->bands; b++) {
      cs_float *bxnm1 = xnm1 + (size_t) b * 12;
      cs_float *bynm1 = ynm1 + (size_t) b * 12;
      cs_float x = frame[(size_t) b * p->framesize + (size_t) p->framePos];
      cs_float realPart = swtaddsyn_allpass(x, coef + 6, bxnm1 + 6,
                                             bynm1 + 6, 6);
      cs_float quadPart = swtaddsyn_allpass(x, coef, bxnm1, bynm1, 6);
      cs_float amp = SQRT(realPart * realPart + quadPart * quadPart);
      cs_float phase = (cs_float) ATAN2((cs_double) quadPart,
                                        (cs_double) realPart);
      cs_double delta = (cs_double) phase - (cs_double) prevPhase[b];
      cs_double freq;
      if (delta > SWT_REAL(PI)) delta -= SWT_REAL(TWOPI);
      else if (delta <= -SWT_REAL(PI)) delta += SWT_REAL(TWOPI);
      prevPhase[b] = phase;
      if (amp >= (cs_float) thresh) {
        freqReady[b] = 1;
        filtFreq[b] += (cs_float) (slew * (delta * sr / SWT_REAL(TWOPI) -
                                           (cs_double) filtFreq[b]));
      }
      if (freqReady[b] == 0) continue;
      freq = (cs_double) filtFreq[b] * (cs_double) bandScale[b] + shift;
      if (freq > freqMax) freq = freqMax;
      else if (freq < -freqMax) freq = -freqMax;
      oscPhase[b] += (cs_float) (phaseStep * freq);
      if (oscPhase[b] > (cs_float) TWOPI) oscPhase[b] -= (cs_float) TWOPI;
      else if (oscPhase[b] < -(cs_float) TWOPI) oscPhase[b] += (cs_float) TWOPI;
      sum += amp * (cs_float) COS((cs_double) oscPhase[b]);
    }
    aout[n] = sum;
    p->framePos++;
    if (p->framePos >= p->hopsize) {
      p->nextFrame++;
      p->frameStart += p->hopsize;
    }
  }
  p->outpos += (int64_t) CS_KSMPS;
  return OK;
}

typedef struct {
  int32_t mode;
  cs_double centre;
  cs_double slope;
} SWTFILTERPARAMS;

typedef struct {
  cs_float mode;
  cs_float band;
  cs_float slope;
} SWTFILTERRAW;

static cs_double swt_filter_finite(cs_double value, cs_double fallback) {
  if (value != value || isinf(value)) return fallback;
  return value;
}

static cs_float swt_filter_safe(cs_float value, cs_float fallback) {
  return (cs_float) swt_filter_finite(value, fallback);
}

static cs_float swt_filter_snap_value(cs_float value, cs_float fallback) {
  return value == value ? value : fallback;
}

static int64_t swt_filter_floor_div64(int64_t n, int64_t d) {
  int64_t q = n / d;
  int64_t r = n % d;
  if (r != 0 && ((r < 0) != (d < 0))) q--;
  return q;
}

static void swt_filter_params(const SWTFILTER *p, const SWTFILTERRAW *raw,
                              SWTFILTERPARAMS *out) {
  cs_double mode = swt_filter_finite(raw->mode, 0);
  cs_double centre = swt_filter_finite(raw->band, 0);
  cs_double slope = swt_filter_finite(raw->slope, 1);
  int32_t modeInt = 0;
  if (mode >= 0 && mode <= 3 && mode == (int32_t) mode) {
    modeInt = (int32_t) mode;
  }
  if (centre < 0) centre = 0;
  else if (centre > (cs_double) p->J) centre = (cs_double) p->J;
  if (slope < SWT_REAL(0.01)) slope = SWT_REAL(0.01);
  else if (slope > 64) slope = 64;
  out->mode = modeInt;
  out->centre = centre;
  out->slope = slope;
}

static cs_double swt_filter_gain(const SWTFILTERPARAMS *params, int32_t band) {
  cs_double d = (cs_double) band - params->centre;
  cs_double g;
  if (params->mode == 0 || params->mode == 1) {
    cs_double x = params->slope * d;
    if (x > 60) x = 60;
    else if (x < -60) x = -60;
#ifdef USE_FLOAT
    g = 1 / (1 + EXP(params->mode == 0 ? x : -x));
#else
    g = 1.0 / (1.0 + exp(-x));
    if (params->mode == 0) g = 1.0 - g;
#endif
  } else {
#ifdef USE_FLOAT
    cs_double x = -params->slope * d * d;
    g = params->mode == 3 ? -expm1f(x) : EXP(x);
#else
    g = exp(-params->slope * d * d);
    if (params->mode == 3) g = 1.0 - g;
#endif
  }
  if (g < 0) g = 0;
  else if (g > 1) g = 1;
  return g;
}

static void swt_filter_current_raw(const SWTFILTER *p, SWTFILTERRAW *raw) {
  raw->mode = *p->kmode;
  raw->band = *p->kband;
  raw->slope = *p->kslope;
}

static void swt_filter_clear_snaps(SWTFILTER *p) {
  uint64_t *mark = (uint64_t *) p->snapFrame.auxp;
  cs_float *mode = (cs_float *) p->snapMode.auxp;
  cs_float *band = (cs_float *) p->snapBand.auxp;
  cs_float *slope = (cs_float *) p->snapSlope.auxp;
  cs_float missing = (cs_float) NAN;
  size_t count = (size_t) p->historyCount * (size_t) p->N;
  int32_t i;
  size_t j;
  if (mark != NULL) {
    for (i = 0; i < p->historyCount; i++) mark[i] = UINT64_MAX;
  }
  if (mode != NULL) {
    for (j = 0; j < count; j++) mode[j] = missing;
  }
  if (band != NULL) {
    for (j = 0; j < count; j++) band[j] = missing;
  }
  if (slope != NULL) {
    for (j = 0; j < count; j++) slope[j] = missing;
  }
}

static void swt_filter_update_fallback(SWTFILTER *p, int32_t n) {
  cs_float mode = p->modeAudio ? p->kmode[n] : *p->kmode;
  cs_float band = p->bandAudio ? p->kband[n] : *p->kband;
  cs_float slope = p->slopeAudio ? p->kslope[n] : *p->kslope;
  p->modeFallback = swt_filter_safe(mode, 0.0f);
  p->bandFallback = swt_filter_safe(band, 0.0f);
  p->slopeFallback = swt_filter_safe(slope, 1.0f);
}

static void swt_filter_capture(SWTFILTER *p, int32_t offset, int32_t nsmps) {
  uint64_t *mark = (uint64_t *) p->snapFrame.auxp;
  cs_float *mode = (cs_float *) p->snapMode.auxp;
  cs_float *band = (cs_float *) p->snapBand.auxp;
  cs_float *slope = (cs_float *) p->snapSlope.auxp;
  cs_float missing = (cs_float) NAN;
  int64_t frameBase = p->streamStart + (int64_t) p->in->latency;
  int32_t n;

  if (mark == NULL || p->H <= 0 || p->N <= 0 || p->historyCount <= 0 ||
      offset >= nsmps) return;
  for (n = offset; n < nsmps; n++) {
    int64_t delta = (int64_t) p->controlBase + (int64_t) n - frameBase;
    int64_t mHi, mLo, m;
    if (delta < 0) continue;
    mHi = delta / (int64_t) p->H;
    mLo = swt_filter_floor_div64(delta - (int64_t) (p->N - 1),
                                 (int64_t) p->H);
    if (mLo < 0) mLo = 0;
    if (mLo > mHi) continue;
    for (m = mLo; m <= mHi; m++) {
      uint64_t frameIndex = (uint64_t) m;
      uint32_t slot;
      size_t pos;
      int32_t i = (int32_t) (delta - m * (int64_t) p->H);
      if (i < 0 || i >= p->N) continue;
      if (frameIndex < p->lastFrame) continue;
      if (frameIndex - p->lastFrame >= (uint64_t) p->historyCount) continue;
      slot = (uint32_t) (frameIndex % (uint64_t) p->historyCount);
      pos = (size_t) slot * (size_t) p->N + (size_t) i;
      if (mark[slot] != frameIndex) {
        size_t base = (size_t) slot * (size_t) p->N;
        int32_t j;
        mark[slot] = frameIndex;
        if (mode != NULL) {
          for (j = 0; j < p->N; j++) mode[base + (size_t) j] = missing;
        }
        if (band != NULL) {
          for (j = 0; j < p->N; j++) band[base + (size_t) j] = missing;
        }
        if (slope != NULL) {
          for (j = 0; j < p->N; j++) slope[base + (size_t) j] = missing;
        }
      }
      if (p->modeAudio && mode != NULL) {
        mode[pos] = swt_filter_safe(p->kmode[n], p->modeFallback);
      }
      if (p->bandAudio && band != NULL) {
        band[pos] = swt_filter_safe(p->kband[n], p->bandFallback);
      }
      if (p->slopeAudio && slope != NULL) {
        slope[pos] = swt_filter_safe(p->kslope[n], p->slopeFallback);
      }
    }
  }
}

static void swt_filter_apply_frame(const SWTFILTER *p, cs_float *frame,
                                   uint64_t frameIndex,
                                   const SWTFILTERRAW *current,
                                   int32_t useSnapshot) {
  uint64_t slot = frameIndex % (uint64_t) p->historyCount;
  const uint64_t *mark = (const uint64_t *) p->snapFrame.auxp;
  const cs_float *mode = (const cs_float *) p->snapMode.auxp;
  const cs_float *band = (const cs_float *) p->snapBand.auxp;
  const cs_float *slope = (const cs_float *) p->snapSlope.auxp;
  size_t base = (size_t) slot * (size_t) p->N;
  int32_t valid = useSnapshot && mark != NULL && mark[slot] == frameIndex;
  int32_t b, i;

  if (frame == NULL || p->N <= 0 || p->bands <= 0) return;
  for (b = 0; b < p->bands; b++) {
    int32_t off = b * p->N;
    for (i = 0; i < p->N; i++) {
      SWTFILTERRAW raw = *current;
      SWTFILTERPARAMS params;
      cs_double gain;
      if (p->modeAudio) {
        raw.mode = valid && mode != NULL
                     ? swt_filter_snap_value(mode[base + (size_t) i],
                                             p->modeFallback)
                     : p->modeFallback;
      }
      if (p->bandAudio) {
        raw.band = valid && band != NULL
                     ? swt_filter_snap_value(band[base + (size_t) i],
                                             p->bandFallback)
                     : p->bandFallback;
      }
      if (p->slopeAudio) {
        raw.slope = valid && slope != NULL
                      ? swt_filter_snap_value(slope[base + (size_t) i],
                                              p->slopeFallback)
                      : p->slopeFallback;
      }
      swt_filter_params(p, &raw, &params);
      gain = swt_filter_gain(&params, b);
      frame[off + i] = (cs_float) (gain * frame[off + i]);
    }
  }
}

static void swt_filter_apply_existing(const SWTFILTER *p) {
  SWTFILTERRAW fallback;
  int32_t slot;
  fallback.mode = p->modeFallback;
  fallback.band = p->bandFallback;
  fallback.slope = p->slopeFallback;
  for (slot = 0; slot < p->historyCount; slot++) {
    cs_float *history = (cs_float *) p->out->history.auxp +
                        (size_t) slot * (size_t) p->capacity;
    swt_filter_apply_frame(p, history, (uint64_t) slot, &fallback, 0);
  }
  swt_filter_apply_frame(p, (cs_float *) p->out->frame.auxp,
                         p->in->framecount > 0 ? p->in->framecount - 1 : 0,
                         &fallback, 0);
}

int32_t swtfilterset(CSOUND *csound, SWTFILTER *p) {
  int64_t inputOffset = 0;
  int32_t fullOffset;
  int32_t localKsmps;
  size_t snapCount;

  if (p == NULL || p->in == NULL || p->out == NULL) return NOTOK;
  if (p->in == p->out) {
    csound->InitError(csound, Str("swtfilter: in-place filtering is not supported\n"));
    return NOTOK;
  }
  if (p->in->framesize < 2 || p->in->hopsize < 1 ||
      p->in->hopsize > p->in->framesize || p->in->levels < 0 ||
      p->in->capacity != (p->in->levels + 1) * p->in->framesize ||
      p->in->historyCount <= 0 || p->in->frame.auxp == NULL ||
      p->in->history.auxp == NULL) {
    csound->InitError(csound, Str("swtfilter: uninitialised SWT frame\n"));
    return NOTOK;
  }
  if ((p->out->frame.auxp != NULL || p->out->history.auxp != NULL) &&
      (p->out->capacity != p->in->capacity ||
       p->out->historyCount != p->in->historyCount)) {
    csound->InitError(csound, Str("swtfilter: output SWT layout mismatch\n"));
    return NOTOK;
  }
  if ((IS_ASIG_ARG(p->kmode) || IS_ASIG_ARG(p->kband) ||
       IS_ASIG_ARG(p->kslope)) &&
      p->in->latency > INT32_MAX - p->in->framesize) {
    csound->InitError(csound, Str("swtfilter: latency overflow\n"));
    return NOTOK;
  }
  p->modeAudio = IS_ASIG_ARG(p->kmode) ? 1 : 0;
  p->bandAudio = IS_ASIG_ARG(p->kband) ? 1 : 0;
  p->slopeAudio = IS_ASIG_ARG(p->kslope) ? 1 : 0;
  p->N = p->in->framesize;
  p->H = p->in->hopsize;
  p->J = p->in->levels;
  p->bands = p->J + 1;
  p->capacity = p->in->capacity;
  p->historyCount = p->in->historyCount;
  p->lastFrame = p->in->framecount;
  p->generation = p->in->generation;
  p->streamStart = p->in->startSample;
  p->modeFallback = 0.0f;
  p->bandFallback = 0.0f;
  p->slopeFallback = 1.0f;
  p->pendingFallback = 0;

  localKsmps = (int32_t) CS_KSMPS;
  if (localKsmps <= 0) {
    csound->InitError(csound, Str("swtfilter: invalid ksmps\n"));
    return NOTOK;
  }
  fullOffset = (int32_t) p->h.insdshead->ksmps_offset;
  if (fullOffset < 0) fullOffset = 0;
  if (csound->spin != NULL && p->h.insdshead->spin != NULL &&
      csound->inchnls > 0) {
    inputOffset = (int64_t) (p->h.insdshead->spin - csound->spin) /
                  (int64_t) csound->inchnls;
  }
  if (inputOffset < 0) inputOffset = 0;
  p->controlBase = (int64_t) csound->GetCurrentTimeSamples(csound) +
                   inputOffset + (int64_t) fullOffset -
                   (int64_t) (fullOffset % localKsmps);

  snapCount = (size_t) p->historyCount * (size_t) p->N;
  if ((size_t) p->historyCount > SIZE_MAX / sizeof(uint64_t) ||
      (size_t) p->historyCount > SIZE_MAX / (size_t) p->N / sizeof(cs_float)) {
    csound->InitError(csound, Str("swtfilter: snapshot storage is too large\n"));
    return NOTOK;
  }
  csound->AuxAlloc(csound, (size_t) p->historyCount * sizeof(uint64_t),
                   &p->snapFrame);
  if (p->modeAudio) {
    csound->AuxAlloc(csound, snapCount * sizeof(cs_float), &p->snapMode);
  }
  if (p->bandAudio) {
    csound->AuxAlloc(csound, snapCount * sizeof(cs_float), &p->snapBand);
  }
  if (p->slopeAudio) {
    csound->AuxAlloc(csound, snapCount * sizeof(cs_float), &p->snapSlope);
  }
  if (p->snapFrame.auxp == NULL ||
      (p->modeAudio && p->snapMode.auxp == NULL) ||
      (p->bandAudio && p->snapBand.auxp == NULL) ||
      (p->slopeAudio && p->snapSlope.auxp == NULL)) {
    csound->InitError(csound, Str("swtfilter: memory allocation failed\n"));
    return NOTOK;
  }
  swt_filter_clear_snaps(p);

  swt_copy_frame(csound, p->out, p->in);
  if (p->out->frame.auxp == NULL || p->out->history.auxp == NULL) {
    csound->InitError(csound,
                      Str("swtfilter: output memory allocation failed\n"));
    return NOTOK;
  }
  if (p->modeAudio || p->bandAudio || p->slopeAudio) {
    p->out->latency += p->in->framesize;
    p->pendingFallback = 1;
  } else {
    swt_filter_update_fallback(p, 0);
    swt_filter_apply_existing(p);
  }
  p->out->revision++;
  return OK;
}

int32_t swtfilter(CSOUND *csound, SWTFILTER *p) {
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early = p->h.insdshead->ksmps_no_end;
  uint32_t nsmps = CS_KSMPS - early;
  size_t bytes;
  SWTFILTERRAW current;
  uint64_t currentFrame;
  uint64_t readyCount;
  int64_t capturedEnd;
  int64_t frameEnd;
  int32_t anyAudio;

  if (p == NULL || p->in == NULL || p->out == NULL) return NOTOK;
  anyAudio = p->modeAudio || p->bandAudio || p->slopeAudio;
  if (!swt_layout_equal_core(p->in, p->out) ||
      p->out->latency != p->in->latency + (anyAudio ? p->N : 0) ||
      p->in->historyCount != p->historyCount ||
      p->out->historyCount != p->historyCount ||
      p->in->capacity != p->capacity || p->out->capacity != p->capacity) {
    return csound->PerfError(csound, &p->h,
                             Str("swtfilter: SWT frame layout changed\n"));
  }
  if (p->in->generation != p->generation ||
      p->in->startSample != p->streamStart ||
      p->in->framecount < p->lastFrame) {
    p->lastFrame = swt_restart_cursor(p->in);
    p->generation = p->in->generation;
    p->streamStart = p->in->startSample;
    p->out->framecount = p->lastFrame;
    p->out->revision = p->in->revision;
    p->out->generation = p->in->generation;
    p->out->startSample = p->in->startSample;
    p->out->latency = p->in->latency + (anyAudio ? p->N : 0);
    if (p->out->frame.auxp != NULL) {
      memset(p->out->frame.auxp, 0,
             (size_t) p->out->capacity * sizeof(cs_float));
    }
    if (p->out->history.auxp != NULL) {
      memset(p->out->history.auxp, 0,
             (size_t) p->out->capacity * (size_t) p->out->historyCount *
             sizeof(cs_float));
    }
    swt_filter_clear_snaps(p);
  }
  if (swt_history_overrun(p->in, p->lastFrame)) {
    return csound->PerfError(csound, &p->h,
                             Str("swtfilter: SWT history overrun\n"));
  }
  capturedEnd = (int64_t) p->controlBase + (int64_t) nsmps - 1;
  if (p->pendingFallback) {
    int32_t first = (int32_t) offset;
    if (nsmps == 0) first = 0;
    else if (first >= (int32_t) nsmps) first = (int32_t) nsmps - 1;
    swt_filter_update_fallback(p, first);
    swt_filter_apply_existing(p);
    p->pendingFallback = 0;
  }
  if (anyAudio && offset < nsmps) {
    swt_filter_update_fallback(p, (int32_t) offset);
    swt_filter_capture(p, (int32_t) offset, (int32_t) nsmps);
    swt_filter_update_fallback(p, (int32_t) (nsmps - 1));
  }
  if (!anyAudio || early > 0) {
    readyCount = p->in->framecount;
  } else {
    frameEnd = p->streamStart + (int64_t) p->in->latency +
               (int64_t) p->lastFrame * (int64_t) p->H +
               (int64_t) p->N - 1;
    readyCount = p->lastFrame;
    if (capturedEnd >= frameEnd) {
      readyCount += 1 + (uint64_t) ((capturedEnd - frameEnd) / (int64_t) p->H);
    }
    if (readyCount > p->in->framecount) readyCount = p->in->framecount;
  }
  p->controlBase += (int64_t) CS_KSMPS;

  bytes = (size_t) p->capacity * sizeof(cs_float);
  swt_filter_current_raw(p, &current);
  while (p->lastFrame < readyCount) {
    uint64_t frameIndex = p->lastFrame;
    size_t inSlot = (size_t) (frameIndex %
                             (uint64_t) p->in->historyCount);
    size_t outSlot = (size_t) (frameIndex %
                              (uint64_t) p->out->historyCount);
    cs_float *edited = (cs_float *) p->out->history.auxp +
                       outSlot * (size_t) p->out->capacity;
    memcpy(edited,
           (const cs_float *) p->in->history.auxp +
           inSlot * (size_t) p->in->capacity, bytes);
    swt_filter_apply_frame(p, edited, frameIndex, &current, 1);
    p->lastFrame++;
  }
  p->out->framecount = p->lastFrame;
  if (anyAudio) {
    if (p->lastFrame > 0) {
      size_t slot = (size_t) ((p->lastFrame - 1) %
                              (uint64_t) p->out->historyCount);
      memcpy(p->out->frame.auxp,
             (const cs_float *) p->out->history.auxp +
             slot * (size_t) p->out->capacity, bytes);
    } else {
      memcpy(p->out->frame.auxp, p->in->frame.auxp, bytes);
    }
  } else {
    memcpy(p->out->frame.auxp, p->in->frame.auxp, bytes);
    currentFrame = p->in->framecount > 0 ? p->in->framecount - 1 : 0;
    swt_filter_apply_frame(p, (cs_float *) p->out->frame.auxp, currentFrame,
                           &current, 1);
    if (p->out->framecount > 0) {
      size_t slot = (size_t) ((p->out->framecount - 1) %
                              (uint64_t) p->out->historyCount);
      memcpy((cs_float *) p->out->history.auxp +
             slot * (size_t) p->out->capacity,
             p->out->frame.auxp, bytes);
    }
  }
  p->out->revision++;
  return OK;
}

typedef struct {
  int32_t mode;
  cs_double depth;
  int32_t window;
  int32_t winSize;
  cs_double smooth;
} SWTVOC_PARAMS;

#ifdef USE_FLOAT
typedef struct {
  cs_double value;
  cs_double correction;
  int32_t scaled;
} SWTVOC_POWER;

typedef struct {
  cs_double value;
  cs_double correction;
} SWTVOC_GAIN;

/* Preserve updates below a binary32 ULP over successive frames. */
static cs_double swt_voc_compensated_update(cs_double previous,
                                            cs_double target,
                                            cs_double weight,
                                            cs_double *correction) {
  volatile cs_double increment =
    weight * (target - previous + *correction) - *correction;
  volatile cs_double value = previous + increment;
  volatile cs_double applied = value - previous;
  *correction = applied - increment;
  return value;
}
#else
typedef cs_double SWTVOC_POWER;
typedef cs_double SWTVOC_GAIN;
#endif

static cs_double swt_voc_finite(cs_double value, cs_double fallback) {
#ifdef USE_FLOAT
  if (!isfinite(value)) return fallback;
#else
  if (value != value || value < -1e300 || value > 1e300) return fallback;
#endif
  return value;
}

static cs_double swt_voc_clamp_gain(cs_double gain) {
  gain = swt_voc_finite(gain, 0);
  if (gain < 0) return 0;
  if (gain > 16) return 16;
  return gain;
}

static void swt_voc_params(const SWTVOC *p, SWTVOC_PARAMS *out) {
  cs_double mode = swt_voc_finite(*p->kmode, 0);
  cs_double depth = swt_voc_finite(*p->kdepth, 0);
  cs_double window = swt_voc_finite(*p->kwinmode, 0);
  cs_double winSize = swt_voc_finite(*p->kwinsize, 1);
  cs_double smooth = swt_voc_finite(*p->ksmooth, 0);
  int32_t modeInt = 0;
  int32_t windowInt = 0;
  int32_t sizeInt = 1;

  if (mode >= 0 && mode <= 1 && mode == (int32_t) mode) {
    modeInt = (int32_t) mode;
  }
  if (window >= 0 && window <= 2 && window == (int32_t) window) {
    windowInt = (int32_t) window;
  }
  if (winSize >= 1 && winSize < SWT_REAL(0x1p31) &&
      winSize == (int32_t) winSize) {
    sizeInt = (int32_t) winSize;
  }
  if (sizeInt < 1) sizeInt = 1;
  if (p->historyCount > 0 && sizeInt > p->historyCount) {
    sizeInt = p->historyCount;
  }
  if (depth < 0) depth = 0;
  else if (depth > 1) depth = 1;
  if (smooth < 0) smooth = 0;
  else if (smooth > SWT_REAL(0.99)) smooth = SWT_REAL(0.99);
  out->mode = modeInt;
  out->depth = depth;
  out->window = windowInt;
  out->winSize = sizeInt;
  out->smooth = smooth;
}

static int32_t swt_voc_valid_stream(const SWTDAT *frame) {
  if (frame == NULL) return 0;
  return frame->framesize >= 2 && frame->hopsize >= 1 &&
         frame->hopsize <= frame->framesize && frame->levels >= 0 &&
         (int64_t) (frame->levels + 1) * (int64_t) frame->framesize ==
             (int64_t) frame->capacity &&
         frame->historyCount > 0 && frame->frame.auxp != NULL &&
         frame->history.auxp != NULL;
}

static int32_t swt_voc_streams_match(const SWTDAT *a, const SWTDAT *b) {
  return swt_layout_equal_core(a, b) && a != NULL && b != NULL &&
         a->latency == b->latency && a->historyCount == b->historyCount;
}

static void swt_voc_clear_aux(AUXCH *aux) {
  if (aux != NULL && aux->auxp != NULL && aux->size > 0) {
    memset(aux->auxp, 0, aux->size);
  }
}

static void swt_voc_reset_state(SWTVOC *p) {
  swt_voc_clear_aux(&p->emaMod);
  swt_voc_clear_aux(&p->emaCar);
  swt_voc_clear_aux(&p->emaModValid);
  swt_voc_clear_aux(&p->emaCarValid);
  swt_voc_clear_aux(&p->gains);
  p->haveGains = 0;
  p->activeWindow = -1;
}

static void swt_voc_align_cursors(SWTVOC *p) {
  uint64_t carFirst = swt_restart_cursor(p->car);
  uint64_t modFirst = swt_restart_cursor(p->mod);
  if (p->lastFrame < carFirst) p->lastFrame = carFirst;
  if (p->modFrame < modFirst) p->modFrame = modFirst;
}

static const cs_float *swt_frame_at(const SWTDAT *src, uint64_t index) {
  size_t slot;
  if (src == NULL || src->history.auxp == NULL || src->historyCount <= 0 ||
      src->capacity <= 0) return NULL;
  slot = (size_t) (index % (uint64_t) src->historyCount);
  return (const cs_float *) src->history.auxp + slot * (size_t) src->capacity;
}

static void swt_clear_output(SWTDAT *out) {
  size_t bytes;
  if (out == NULL || out->capacity <= 0 || out->historyCount <= 0) return;
  bytes = (size_t) out->capacity * sizeof(cs_float);
  if (out->frame.auxp != NULL) memset(out->frame.auxp, 0, bytes);
  if (out->history.auxp != NULL &&
      (size_t) out->historyCount <= SIZE_MAX / bytes) {
    memset(out->history.auxp, 0, (size_t) out->historyCount * bytes);
  }
}

static void swt_copy_latest(SWTDAT *out, uint64_t lastFrame) {
  size_t bytes;
  size_t slot;
  if (out == NULL || out->frame.auxp == NULL || out->history.auxp == NULL ||
      out->capacity <= 0 || out->historyCount <= 0) return;
  bytes = (size_t) out->capacity * sizeof(cs_float);
  if (lastFrame == 0) { memset(out->frame.auxp, 0, bytes); return; }
  slot = (size_t) ((lastFrame - 1) % (uint64_t) out->historyCount);
  memcpy(out->frame.auxp,
         (const cs_float *) out->history.auxp + slot * (size_t) out->capacity,
         bytes);
}


#ifdef USE_FLOAT
/* The usual square sum stays at its natural scale. Above 2^48, scale the
   samples by 2^-80 so even INT32_MAX squares of FLT_MAX fit in binary32. */
static void swt_voc_scale_power(SWTVOC_POWER *power) {
  if (!power->scaled) {
    power->value = scalbnf(power->value, -160);
    power->correction = scalbnf(power->correction, -160);
    power->scaled = 1;
  }
}

static SWTVOC_POWER swt_voc_frame_power(const cs_float *frame, int32_t offset,
                                        int32_t count) {
  SWTVOC_POWER power = {0};
  int32_t i;
  if (frame == NULL) return power;
  for (i = 0; i < count; i++) {
    cs_float x = frame[offset + i];
    power.value += x * x;
  }
  power.value /= (cs_double) count;
  /* A moving window can sum up to INT32_MAX powers bounded by 2^96.
     NaN, infinity, and larger powers need the range-checked path. */
  if (LIKELY(power.value <= 0x1p96f)) return power;
  power.value = 0;
  for (i = 0; i < count; i++) {
    cs_float x = swt_voc_finite(frame[offset + i], 0);
    if (UNLIKELY(x > 0x1p48f || x < -0x1p48f)) break;
    power.value += x * x;
  }
  if (UNLIKELY(i < count)) {
    swt_voc_scale_power(&power);
    for (; i < count; i++) {
      cs_float x = swt_voc_finite(frame[offset + i], 0) * 0x1p-80f;
      power.value += x * x;
    }
  }
  power.value /= (cs_double) count;
  return power;
}

static cs_double swt_voc_rms(const SWTDAT *src, int32_t band,
                             uint64_t frameIndex, const SWTVOC_PARAMS *params,
                             SWTVOC_POWER *emaState, int32_t *emaValid) {
  int32_t offset = swt_band_offset(src, band);
  int32_t count = swt_band_size(src, band);
  SWTVOC_POWER power = {0};
  cs_double rms;
  if (offset < 0 || count <= 0) return 1e-6f;

  if (params->window == 1) {
    uint64_t first = frameIndex >= (uint64_t) params->winSize - 1
                     ? frameIndex - ((uint64_t) params->winSize - 1) : 0;
    uint64_t oldest = swt_restart_cursor(src);
    uint64_t f;
    if (first < oldest) first = oldest;
    if (first <= frameIndex) {
      for (f = first; ; f++) {
        SWTVOC_POWER next = swt_voc_frame_power(swt_frame_at(src, f),
                                               offset, count);
        if (power.scaled || next.scaled) {
          swt_voc_scale_power(&power);
          swt_voc_scale_power(&next);
        }
        power.value += next.value;
        if (f == frameIndex) break;
      }
      power.value /= (cs_double) (frameIndex - first + 1);
    }
  } else {
    power = swt_voc_frame_power(swt_frame_at(src, frameIndex), offset,
                               count);
    if (params->window == 2 && emaState != NULL) {
      if (params->winSize > 1 && emaValid != NULL && emaValid[band]) {
        SWTVOC_POWER prior = *emaState;
        cs_double alpha = 2 / ((cs_double) params->winSize + 1);
        if (prior.scaled || power.scaled) {
          swt_voc_scale_power(&prior);
          swt_voc_scale_power(&power);
        }
        power.correction = prior.correction;
        power.value = swt_voc_compensated_update(prior.value, power.value,
                                                 alpha, &power.correction);
        if (power.scaled && power.value < 0x1p-96f) {
          power.value = scalbnf(power.value, 160);
          power.correction = scalbnf(power.correction, 160);
          power.scaled = 0;
        }
      }
      *emaState = power;
      if (emaValid != NULL) emaValid[band] = 1;
    }
  }
  rms = power.value > 0 ? SQRT(power.value) : 0;
  if (power.scaled) {
    const cs_double maxRms = FLT_MAX * 0x1p-80f;
    rms = rms < maxRms ? rms * 0x1p80f : FLT_MAX;
  }
  return rms < 1e-6f ? 1e-6f : rms;
}
#else
static cs_double swt_voc_square_sum(const cs_float *frame, int32_t offset,
                                 int32_t count) {
  cs_double sum = 0.0;
  int32_t i;
  if (frame == NULL || offset < 0 || count <= 0) return 0.0;
  for (i = 0; i < count; i++) {
    cs_double x = swt_voc_finite((cs_double) frame[offset + i], 0.0);
    if (x > 1e150) x = 1e150;
    else if (x < -1e150) x = -1e150;
    sum += x * x;
  }
  return sum;
}

static cs_double swt_voc_rms(const SWTDAT *src, int32_t band,
                          uint64_t frameIndex, const SWTVOC_PARAMS *params,
                          SWTVOC_POWER *emaState, int32_t *emaValid) {
  const cs_float *frame;
  int32_t offset = swt_band_offset(src, band);
  int32_t count = swt_band_size(src, band);
  cs_double meanSq = 0.0;

  if (offset < 0 || count <= 0) return sqrt(1e-12);
  if (params->window == 1) {
    int64_t first = (int64_t) frameIndex - (int64_t) params->winSize + 1;
    int64_t f;
    int32_t used = 0;
    if (src->historyCount > 0) {
      int64_t oldest = (int64_t) src->framecount - (int64_t) src->historyCount;
      if (first < oldest) first = oldest;
    }
    if (first < 0) first = 0;
    for (f = first; f <= (int64_t) frameIndex; f++) {
      frame = swt_frame_at(src, (uint64_t) f);
      meanSq += swt_voc_square_sum(frame, offset, count) / (cs_double) count;
      used++;
    }
    if (used > 0) meanSq /= (cs_double) used;
  } else {
    frame = swt_frame_at(src, frameIndex);
    meanSq = swt_voc_square_sum(frame, offset, count) / (cs_double) count;
    if (params->window == 2) {
      cs_double alpha = params->winSize <= 1
                       ? 1.0
                       : 2.0 / ((cs_double) params->winSize + 1.0);
      if (emaState == NULL || emaValid == NULL || !emaValid[band]) {
        meanSq = swt_voc_finite(meanSq, 1e-12);
        if (emaValid != NULL) emaValid[band] = 1;
      } else {
        meanSq = swt_voc_finite(*emaState, meanSq) +
                 alpha * (meanSq - swt_voc_finite(*emaState, meanSq));
      }
      if (emaState != NULL) {
        *emaState = swt_voc_finite(meanSq, 1e-12);
      }
    }
  }
  meanSq = swt_voc_finite(meanSq, 1e-12);
  if (meanSq < 1e-12) meanSq = 1e-12;
  return sqrt(meanSq);
}
#endif

static cs_double swt_voc_gain(const SWTVOC_PARAMS *params, cs_double modRms,
                           cs_double carRms) {
  cs_double raw;
  if (params->mode == 0) {
    raw = modRms;
  } else {
#ifdef USE_FLOAT
    /* Apply depth before division. The unweighted ratio can overflow
       even when its contribution at this depth fits. */
    volatile cs_double weighted = params->depth * modRms;
    raw = 1 - params->depth + weighted / (carRms + 1e-12f);
    if (raw > 16) return 16;
#else
    cs_double ratio = modRms / (carRms + 1e-12);
    raw = 1.0 + params->depth * (ratio - 1.0);
#endif
  }
  return swt_voc_clamp_gain(raw);
}

static void swt_voc_apply_frame(SWTVOC *p, cs_float *frame,
                                uint64_t carFrameIndex,
                                uint64_t modFrameIndex,
                                const SWTVOC_PARAMS *params) {
  SWTVOC_POWER *emaMod = (SWTVOC_POWER *) p->emaMod.auxp;
  SWTVOC_POWER *emaCar = (SWTVOC_POWER *) p->emaCar.auxp;
  int32_t *emaModValid = (int32_t *) p->emaModValid.auxp;
  int32_t *emaCarValid = (int32_t *) p->emaCarValid.auxp;
  SWTVOC_GAIN *gains = (SWTVOC_GAIN *) p->gains.auxp;
  int32_t b;

  if (frame == NULL) return;
  for (b = 0; b < p->bands; b++) {
    int32_t offset = swt_band_offset(p->out, b);
    int32_t count = swt_band_size(p->out, b);
    cs_double modRms;
    cs_double raw;
    cs_double gain;
    int32_t i;

    if (offset < 0 || count <= 0) continue;
    modRms = swt_voc_rms(p->mod, b, modFrameIndex, params,
                         emaMod != NULL ? &emaMod[b] : NULL, emaModValid);
    raw = swt_voc_gain(params, modRms,
                       params->mode == 1
                          ? swt_voc_rms(p->car, b, carFrameIndex, params,
                                        emaCar != NULL ? &emaCar[b] : NULL,
                                        emaCarValid)
                         : 0);
    gain = raw;
#ifdef USE_FLOAT
    if (gains != NULL) {
      SWTVOC_GAIN *state = &gains[b];
      if (params->smooth > 0 && p->haveGains) {
        gain = swt_voc_compensated_update(state->value, raw,
                                          1 - params->smooth,
                                          &state->correction);
      } else {
        state->correction = 0;
      }
      state->value = swt_voc_clamp_gain(gain);
      if (state->value != gain) state->correction = 0;
      gain = state->value;
    }
#else
    if (params->smooth > 0 && p->haveGains && gains != NULL) {
      gain = params->smooth * gains[b] + (1 - params->smooth) * raw;
    }
    gain = swt_voc_clamp_gain(gain);
    if (gains != NULL) gains[b] = gain;
#endif
    for (i = 0; i < count; i++) {
      frame[offset + i] = (cs_float) (gain * frame[offset + i]);
    }
  }
}

/* swt_voc_copy_latest replaced by swt_copy_latest */

static int32_t swt_voc_process_ready(CSOUND *csound, SWTVOC *p, int32_t perf) {
  SWTVOC_PARAMS params;
  size_t bytes;

  if (p == NULL || p->car == NULL || p->mod == NULL || p->out == NULL) {
    return NOTOK;
  }
  if (p->emaModValid.auxp == NULL || p->emaCarValid.auxp == NULL) {
    return NOTOK;
  }
  swt_voc_align_cursors(p);
  if (swt_history_overrun(p->car, p->lastFrame) ||
      swt_history_overrun(p->mod, p->modFrame)) {
    if (perf) {
      return csound->PerfError(csound, &p->h,
                               Str("swtvoc: SWT history overrun\n"));
    }
    csound->InitError(csound, Str("swtvoc: SWT history overrun\n"));
    return NOTOK;
  }
  bytes = (size_t) p->capacity * sizeof(cs_float);
  swt_voc_params(p, &params);
  if (params.window != p->activeWindow) {
    p->activeWindow = params.window;
    swt_voc_clear_aux(&p->emaModValid);
    swt_voc_clear_aux(&p->emaCarValid);
  }
  int32_t wrote = 0;
  uint64_t firstOutFrame = p->lastFrame;
  int32_t outputGap = firstOutFrame > p->out->framecount;
  while (p->lastFrame < p->car->framecount &&
         p->modFrame < p->mod->framecount) {
    const cs_float *carFrame;
    const cs_float *modFrame;
    cs_float *outFrame;
    if (outputGap) {
      swt_clear_output(p->out);
      outputGap = 0;
    }
    carFrame = swt_frame_at(p->car, p->lastFrame);
    modFrame = swt_frame_at(p->mod, p->modFrame);
    outFrame = (cs_float *) swt_frame_at(p->out, p->lastFrame);
    if (carFrame == NULL || modFrame == NULL || outFrame == NULL) {
      if (perf) {
        return csound->PerfError(csound, &p->h,
                                 Str("swtvoc: missing SWT frame data\n"));
      }
      csound->InitError(csound, Str("swtvoc: missing SWT frame data\n"));
      return NOTOK;
    }
    memcpy(outFrame, carFrame, bytes);
    swt_voc_apply_frame(p, outFrame, p->lastFrame, p->modFrame, &params);
    p->lastFrame++;
    p->modFrame++;
    p->haveGains = 1;
    wrote = 1;
  }
  if (wrote) {
    if (firstOutFrame > p->out->framecount) {
      p->out->generation++;
      p->out->startSample = p->car->startSample;
    }
    p->out->framecount = p->lastFrame;
    swt_copy_latest(p->out, p->lastFrame);
  }
  return OK;
}

int32_t swtvocset(CSOUND *csound, SWTVOC *p) {
  size_t stateCount;

  if (p == NULL || p->out == NULL || p->car == NULL || p->mod == NULL) {
    return NOTOK;
  }
  if (p->out == p->car || p->out == p->mod) {
    csound->InitError(csound,
                      Str("swtvoc: in-place processing is not supported\n"));
    return NOTOK;
  }
  if (!swt_voc_valid_stream(p->car) || !swt_voc_valid_stream(p->mod)) {
    csound->InitError(csound, Str("swtvoc: uninitialised SWT frame\n"));
    return NOTOK;
  }
  if (!swt_voc_streams_match(p->car, p->mod)) {
    csound->InitError(csound,
                      Str("swtvoc: carrier/modulator SWT layout mismatch\n"));
    return NOTOK;
  }
  if ((p->out->frame.auxp != NULL || p->out->history.auxp != NULL) &&
      !swt_voc_streams_match(p->car, p->out)) {
    csound->InitError(csound, Str("swtvoc: output SWT layout mismatch\n"));
    return NOTOK;
  }

  p->N = p->car->framesize;
  p->H = p->car->hopsize;
  p->J = p->car->levels;
  p->bands = p->J + 1;
  p->capacity = p->car->capacity;
  p->historyCount = p->car->historyCount;
  p->lastFrame = 0;
  p->modFrame = 0;
  p->carGeneration = p->car->generation;
  p->modGeneration = p->mod->generation;
  p->carStart = p->car->startSample;
  p->modStart = p->mod->startSample;

  stateCount = (size_t) p->bands;
  if (stateCount > SIZE_MAX / sizeof(SWTVOC_POWER)) {
    csound->InitError(csound, Str("swtvoc: state storage is too large\n"));
    return NOTOK;
  }
  csound->AuxAlloc(csound, stateCount * sizeof(SWTVOC_POWER), &p->emaMod);
  csound->AuxAlloc(csound, stateCount * sizeof(SWTVOC_POWER), &p->emaCar);
  csound->AuxAlloc(csound, stateCount * sizeof(int32_t), &p->emaModValid);
  csound->AuxAlloc(csound, stateCount * sizeof(int32_t), &p->emaCarValid);
  csound->AuxAlloc(csound, stateCount * sizeof(SWTVOC_GAIN), &p->gains);
  if (p->emaMod.auxp == NULL || p->emaCar.auxp == NULL ||
      p->emaModValid.auxp == NULL || p->emaCarValid.auxp == NULL ||
      p->gains.auxp == NULL) {
    csound->InitError(csound, Str("swtvoc: memory allocation failed\n"));
    return NOTOK;
  }
  swt_voc_reset_state(p);

  swt_copy_frame(csound, p->out, p->car);
  if (p->out->frame.auxp == NULL || p->out->history.auxp == NULL) {
    csound->InitError(csound,
                      Str("swtvoc: output memory allocation failed\n"));
    return NOTOK;
  }
  swt_clear_output(p->out);

  p->lastFrame = 0;
  p->modFrame = 0;
  p->out->framecount = p->lastFrame;
  p->out->latency = p->car->latency;
  p->out->generation = p->car->generation;
  p->out->startSample = p->car->startSample;
  if (swt_voc_process_ready(csound, p, 0) != OK) return NOTOK;
  p->out->revision++;
  return OK;
}

int32_t swtvoc(CSOUND *csound, SWTVOC *p) {
  if (p == NULL || p->car == NULL || p->mod == NULL || p->out == NULL) {
    return NOTOK;
  }
  if (!swt_layout_equal_core(p->car, p->mod) ||
      !swt_layout_equal_core(p->car, p->out) ||
      p->car->latency != p->mod->latency ||
      p->car->latency != p->out->latency ||
      p->car->historyCount != p->historyCount ||
      p->mod->historyCount != p->historyCount ||
      p->out->historyCount != p->historyCount ||
      p->car->capacity != p->capacity || p->mod->capacity != p->capacity ||
      p->out->capacity != p->capacity || p->out->frame.auxp == NULL ||
      p->out->history.auxp == NULL) {
    return csound->PerfError(csound, &p->h,
                             Str("swtvoc: SWT frame layout changed\n"));
  }
  if (p->car->generation != p->carGeneration ||
      p->mod->generation != p->modGeneration ||
      p->car->startSample != p->carStart ||
      p->mod->startSample != p->modStart ||
      p->car->framecount < p->lastFrame ||
      p->mod->framecount < p->modFrame) {
    swt_voc_reset_state(p);
    swt_clear_output(p->out);
    p->lastFrame = 0;
    p->modFrame = 0;
    p->carGeneration = p->car->generation;
    p->modGeneration = p->mod->generation;
    p->carStart = p->car->startSample;
    p->modStart = p->mod->startSample;
    p->out->framecount = p->lastFrame;
    p->out->revision = p->car->revision;
    p->out->generation++;
    p->out->startSample = p->car->startSample;
    p->out->latency = p->car->latency;
  }
  if (swt_voc_process_ready(csound, p, 1) != OK) return NOTOK;
  p->out->revision++;
  return OK;
}

static cs_float swtamp_finite(cs_float value, cs_float fallback) {
  if (!isfinite(value)) return fallback;
  return value;
}

static cs_float swtamp_table_lookup(const FUNC *ftp, cs_float x) {
  int32_t flen;
  cs_float pos, frac, v0, v1;
  int32_t idx;
  if (ftp == NULL || ftp->ftable == NULL) return x;
  flen = (int32_t) ftp->flen;
  if (flen <= 0) return x;
  x = swtamp_finite(x, (cs_float) 0.0);
  if (x < (cs_float) -1.0) x = (cs_float) -1.0;
  else if (x > (cs_float) 1.0) x = (cs_float) 1.0;
  pos = (x + (cs_float) 1.0) * (cs_float) 0.5 * (cs_float) flen;
  if (pos <= (cs_float) 0.0) return (cs_float) ftp->ftable[0];
  if (pos >= (cs_float) flen) return (cs_float) ftp->ftable[flen - 1];
  idx = (int32_t) pos;
  if (idx >= flen - 1) {
    idx = flen - 1;
    frac = (cs_float) 0.0;
  } else {
    frac = pos - (cs_float) idx;
  }
  v0 = (cs_float) ftp->ftable[idx];
  v1 = (cs_float) ftp->ftable[idx + 1 < flen ? idx + 1 : flen - 1];
  return v0 + frac * (v1 - v0);
}

static cs_float swtamp_shape(cs_float x, cs_float gain, int32_t mode,
                             cs_float drive, const FUNC *ftp,
                             cs_double mode3b) {
  cs_double u, y;
  cs_double d = (cs_double) swtamp_finite(drive, (cs_float) 1.0);
  cs_double g = (cs_double) swtamp_finite(gain, (cs_float) 0.0);
  if (d < (cs_double) 0.0) d = (cs_double) 0.0;
  x = swtamp_finite(x, (cs_float) 0.0);
  u = (cs_double) x * d;
  switch (mode) {
  case 1:
    y = (cs_double) TANH(u);
    break;
  case 2:
    if (u <= (cs_double) -1.0) y = (cs_double) (-2.0 / 3.0);
    else if (u >= (cs_double) 1.0) y = (cs_double) (2.0 / 3.0);
    else y = u - (u * u * u) * (cs_double) (1.0 / 3.0);
    break;
  case 3: {
    cs_double t = (cs_double) TANH(u);
    y = t * ((cs_double) 1.0 - mode3b * mode3b) /
        ((cs_double) 1.0 + t * mode3b);
    break;
  }
  case 4: {
    cs_double v = (cs_double) 4.0 * u;
    if (v > (cs_double) 1.0) v = (cs_double) 1.0;
    else if (v < (cs_double) -1.0) v = (cs_double) -1.0;
    y = v;
    break;
  }
  case 5:
    y = (cs_double) swtamp_table_lookup(ftp, (cs_float) u);
    break;
  case 0:
  default:
    y = (cs_double) x;
    break;
  }
  if (mode == 0) return (cs_float) (g * (cs_double) x);
  return (cs_float) (g * (cs_double) swtamp_finite((cs_float) y,
                                                  (cs_float) 0.0));
}

static void swtamp_apply_frame(cs_float *frame, int32_t capacity,
                               cs_float gain, int32_t mode,
                               cs_float drive, const FUNC *ftp) {
  int32_t i;
  cs_double mode3b = (cs_double) 0.0;
  if (frame == NULL || capacity <= 0) return;
  if (mode == 3) mode3b = (cs_double) TANH((cs_double) 0.3);
  for (i = 0; i < capacity; i++) {
    frame[i] = swtamp_shape(frame[i], gain, mode, drive, ftp, mode3b);
  }
}

static void swtamp_apply_existing(SWTAMP *p, cs_float gain, int32_t mode,
                                  cs_float drive, const FUNC *ftp) {
  int32_t slot;
  if (p == NULL || p->out == NULL) return;
  for (slot = 0; slot < p->historyCount; slot++) {
    cs_float *history = (cs_float *) p->out->history.auxp +
                        (size_t) slot * (size_t) p->capacity;
    swtamp_apply_frame(history, p->capacity, gain, mode, drive, ftp);
  }
  swtamp_apply_frame((cs_float *) p->out->frame.auxp, p->capacity,
                     gain, mode, drive, ftp);
}

static int32_t swtamp_check_stream(const SWTDAT *frame) {
  return frame != NULL && frame->framesize >= 2 && frame->hopsize >= 1 &&
         frame->hopsize <= frame->framesize && frame->levels >= 0 &&
         frame->historyCount > 0 && frame->frame.auxp != NULL &&
         frame->history.auxp != NULL &&
         frame->capacity == (frame->levels + 1) * frame->framesize;
}

static int32_t swtamp_mode_from_arg(cs_float value) {
  int32_t mode = swt_int_arg(value);
  if (mode < 0) mode = 0;
  if (mode > 5) mode = 5;
  return mode;
}

static int32_t swtamp_init_common(CSOUND *csound, SWTAMP *p, SWTDAT *in,
                                  SWTDAT *out, cs_float gain, cs_float satmode,
                                  cs_float drive, cs_float fn, int32_t haveMode,
                                  int32_t haveDrive, int32_t haveFn) {
  size_t bytes;

  if (p == NULL || in == NULL || out == NULL) return NOTOK;
  if (in == out) {
    csound->InitError(csound,
                      Str("swtamp: in-place processing is not supported\n"));
    return NOTOK;
  }
  if (!swtamp_check_stream(in)) {
    csound->InitError(csound, Str("swtamp: uninitialised SWT frame\n"));
    return NOTOK;
  }
  if ((out->frame.auxp != NULL || out->history.auxp != NULL) &&
      (!swt_layout_equal_core(in, out) || out->historyCount != in->historyCount ||
       out->capacity != in->capacity)) {
    csound->InitError(csound, Str("swtamp: output SWT layout mismatch\n"));
    return NOTOK;
  }

  p->satmode = haveMode ? swtamp_mode_from_arg(satmode) : 0;
  p->drive = haveDrive ? swtamp_finite(drive, (cs_float) 1.0) : (cs_float) 1.0;
  if (p->drive < (cs_float) 0.0) p->drive = (cs_float) 0.0;
  p->fn = haveFn ? swt_int_arg(fn) : 0;
  p->ftp = NULL;
  if (p->satmode == 5 && p->fnIsK == 0) {
    if (p->fn <= 0) {
      csound->InitError(csound,
                        Str("swtamp: mode 5 requires a valid function table\n"));
      return NOTOK;
    }
    p->ftp = csound->FTFind(csound, &fn);
    if (p->ftp == NULL || p->ftp->ftable == NULL || p->ftp->flen <= 0) {
      csound->InitError(csound,
                        Str("swtamp: invalid function table for mode 5\n"));
      return NOTOK;
    }
  }

  p->N = in->framesize;
  p->H = in->hopsize;
  p->J = in->levels;
  p->bands = p->J + 1;
  p->capacity = in->capacity;
  p->historyCount = in->historyCount;
  p->lastFrame = in->framecount;
  p->generation = in->generation;
  p->streamStart = in->startSample;

  swt_copy_frame(csound, out, in);
  if (out->frame.auxp == NULL || out->history.auxp == NULL) {
    csound->InitError(csound, Str("swtamp: output memory allocation failed\n"));
    return NOTOK;
  }

  swtamp_apply_existing(p, swtamp_finite(gain, (cs_float) 0.0), p->satmode,
                        p->drive, p->ftp);
  out->revision++;
  bytes = (size_t) out->capacity * sizeof(cs_float);
  (void) bytes;
  return OK;
}

int32_t swtampset(CSOUND *csound, SWTAMP *p) {
  int32_t argc;
  cs_float gain, satmode, drive, fn;
  if (p == NULL || p->in == NULL || p->out == NULL) return NOTOK;
  argc = GetInputArgCnt((OPDS *) p);
  gain = p->kgain != NULL ? *p->kgain : (cs_float) 1.0;
  satmode = (argc > 2 && p->ksatmode != NULL) ? *p->ksatmode : (cs_float) 0.0;
  drive = (argc > 3 && p->kdrive != NULL) ? *p->kdrive : (cs_float) 1.0;
  fn = (argc > 4 && p->kfn != NULL) ? *p->kfn : (cs_float) 0.0;
  p->in = p->in;
  p->out = p->out;
  p->fnIsK = IS_KSIG_ARG(p->kfn);
  return swtamp_init_common(csound, p, p->in, p->out, gain, satmode, drive, fn,
                            argc > 2, argc > 3, argc > 4);
}

int32_t swtamp(CSOUND *csound, SWTAMP *p) {
  SWTDAT *in, *out;
  size_t bytes;
  cs_float gain, drive;
  int32_t mode;
  FUNC *ftp;

  if (p == NULL || p->in == NULL || p->out == NULL) return NOTOK;
  in = p->in;
  out = p->out;
  if (!swt_layout_equal_core(in, out) ||
      in->historyCount != p->historyCount || out->historyCount != p->historyCount ||
      in->capacity != p->capacity || out->capacity != p->capacity ||
      out->frame.auxp == NULL || out->history.auxp == NULL) {
    return csound->PerfError(csound, &p->h,
                             Str("swtamp: SWT frame layout changed\n"));
  }
  if (in->generation != p->generation ||
      in->startSample != p->streamStart ||
      in->framecount < p->lastFrame) {
    p->lastFrame = swt_restart_cursor(in);
    p->generation = in->generation;
    p->streamStart = in->startSample;
    out->framecount = p->lastFrame;
    out->revision = in->revision;
    out->generation = in->generation;
    out->startSample = in->startSample;
    if (out->frame.auxp != NULL) {
      memset(out->frame.auxp, 0, (size_t) out->capacity * sizeof(cs_float));
    }
    if (out->history.auxp != NULL) {
      memset(out->history.auxp, 0,
             (size_t) out->capacity * (size_t) out->historyCount *
             sizeof(cs_float));
    }
  }
  if (swt_history_overrun(in, p->lastFrame)) {
    return csound->PerfError(csound, &p->h,
                             Str("swtamp: SWT history overrun\n"));
  }

  gain = p->kgain != NULL ? *p->kgain : (cs_float) 1.0;
  mode = p->satmode;
  if (GetInputArgCnt((OPDS *) p) > 2 && p->ksatmode != NULL) {
    mode = swtamp_mode_from_arg(*p->ksatmode);
  }
  drive = p->drive;
  if (GetInputArgCnt((OPDS *) p) > 3 && p->kdrive != NULL) {
    drive = swtamp_finite(*p->kdrive, p->drive);
    if (drive < (cs_float) 0.0) drive = (cs_float) 0.0;
  }
  ftp = p->ftp;
  if (mode == 5) {
    int32_t fn = p->fn;
    if (GetInputArgCnt((OPDS *) p) > 4 && p->kfn != NULL) {
      fn = swt_int_arg(*p->kfn);
      if (fn != p->fn || ftp == NULL) {
        cs_float fnarg = (cs_float) fn;
        if (fn <= 0) {
          return csound->PerfError(csound, &p->h,
                                   Str("swtamp: mode 5 requires a valid function table\n"));
        }
        ftp = csound->FTFind(csound, &fnarg);
        if (ftp == NULL || ftp->ftable == NULL || ftp->flen <= 0) {
          return csound->PerfError(csound, &p->h,
                                   Str("swtamp: invalid function table for mode 5\n"));
        }
        p->ftp = ftp;
        p->fn = fn;
      }      
    }
    if (ftp == NULL) {
      return csound->PerfError(csound, &p->h,
                               Str("swtamp: mode 5 requires a valid function table\n"));
    }   
  }
  p->satmode = mode;
  p->drive = drive;

  bytes = (size_t) p->capacity * sizeof(cs_float);
  while (p->lastFrame < in->framecount) {
    uint64_t frameIndex = p->lastFrame;
    size_t inSlot = (size_t) (frameIndex % (uint64_t) in->historyCount);
    size_t outSlot = (size_t) (frameIndex % (uint64_t) out->historyCount);
    cs_float *edited = (cs_float *) out->history.auxp +
                       outSlot * (size_t) p->capacity;
    memcpy(edited,
           (const cs_float *) in->history.auxp + inSlot * (size_t) p->capacity,
           bytes);
    swtamp_apply_frame(edited, p->capacity, gain, mode, drive, ftp);
    p->lastFrame++;
  }
  out->framecount = p->lastFrame;
  memcpy(out->frame.auxp, in->frame.auxp, bytes);
  swtamp_apply_frame((cs_float *) out->frame.auxp, p->capacity,
                     gain, mode, drive, ftp);
  out->revision++;
  return OK;
}

static int32_t swtamp_mul_init_state(CSOUND *csound, SWTDAT *in, SWTDAT *out,
                                      cs_float gain, int32_t *N, int32_t *H,
                                      int32_t *J, int32_t *bands, int32_t *capacity,
                                      int32_t *historyCount, uint64_t *lastFrame,
                                      uint64_t *generation, int64_t *streamStart) {
  if (in == NULL || out == NULL) return NOTOK;
  if (in == out) {
    csound->InitError(csound,
                      Str("swtamp: in-place processing is not supported\n"));
    return NOTOK;
  }
  if (!swtamp_check_stream(in)) {
    csound->InitError(csound, Str("swtamp: uninitialised SWT frame\n"));
    return NOTOK;
  }
  if ((out->frame.auxp != NULL || out->history.auxp != NULL) &&
      (!swt_layout_equal_core(in, out) || out->historyCount != in->historyCount ||
       out->capacity != in->capacity)) {
    csound->InitError(csound, Str("swtamp: output SWT layout mismatch\n"));
    return NOTOK;
  }
  *N = in->framesize; *H = in->hopsize; *J = in->levels; *bands = *J + 1;
  *capacity = in->capacity; *historyCount = in->historyCount;
  *lastFrame = in->framecount; *generation = in->generation; *streamStart = in->startSample;
  swt_copy_frame(csound, out, in);
  if (out->frame.auxp == NULL || out->history.auxp == NULL) {
    csound->InitError(csound, Str("swtamp: output memory allocation failed\n"));
    return NOTOK;
  }
  {
    int32_t slot;
    for (slot = 0; slot < *historyCount; slot++) {
      cs_float *history = (cs_float *) out->history.auxp + (size_t) slot * (size_t) *capacity;
      swtamp_apply_frame(history, *capacity, gain, 0, (cs_float)1.0, NULL);
    }
    swtamp_apply_frame((cs_float *) out->frame.auxp, *capacity, gain, 0, (cs_float)1.0, NULL);
  }
  out->revision++;
  return OK;
}

static int32_t swtamp_mul_perf_common(CSOUND *csound, OPDS *h, SWTDAT *in, SWTDAT *out,
                                      cs_float gain, int32_t N, int32_t H, int32_t J,
                                      int32_t bands, int32_t capacity, int32_t historyCount,
                                      uint64_t *lastFrame, uint64_t *generation,
                                      int64_t *streamStart) {
  size_t bytes;
  (void)N; (void)H; (void)J; (void)bands;
  if (in == NULL || out == NULL) return NOTOK;
  if (!swt_layout_equal_core(in, out) ||
      in->historyCount != historyCount || out->historyCount != historyCount ||
      in->capacity != capacity || out->capacity != capacity ||
      out->frame.auxp == NULL || out->history.auxp == NULL) {
    return csound->PerfError(csound, h,
                             Str("swtamp: SWT frame layout changed\n"));
  }
  if (in->generation != *generation || in->startSample != *streamStart ||
      in->framecount < *lastFrame) {
    *lastFrame = swt_restart_cursor(in);
    *generation = in->generation;
    *streamStart = in->startSample;
    out->framecount = *lastFrame;
    out->revision = in->revision;
    out->generation = in->generation;
    out->startSample = in->startSample;
    if (out->frame.auxp != NULL)
      memset(out->frame.auxp, 0, (size_t) out->capacity * sizeof(cs_float));
    if (out->history.auxp != NULL)
      memset(out->history.auxp, 0,
             (size_t) out->capacity * (size_t) out->historyCount * sizeof(cs_float));
  }
  if (swt_history_overrun(in, *lastFrame)) {
    return csound->PerfError(csound, h, Str("swtamp: SWT history overrun\n"));
  }
  bytes = (size_t) capacity * sizeof(cs_float);
  while (*lastFrame < in->framecount) {
    uint64_t frameIndex = *lastFrame;
    size_t inSlot = (size_t) (frameIndex % (uint64_t) in->historyCount);
    size_t outSlot = (size_t) (frameIndex % (uint64_t) out->historyCount);
    cs_float *edited = (cs_float *) out->history.auxp + outSlot * (size_t) capacity;
    memcpy(edited, (const cs_float *) in->history.auxp + inSlot * (size_t) capacity, bytes);
    swtamp_apply_frame(edited, capacity, gain, 0, (cs_float)1.0, NULL);
    (*lastFrame)++;
  }
  out->framecount = *lastFrame;
  if (*lastFrame > 0) {
    size_t slot = (size_t) ((*lastFrame - 1) % (uint64_t) out->historyCount);
    memcpy(out->frame.auxp,
           (const cs_float *) out->history.auxp + slot * (size_t) capacity, bytes);
  } else {
    memcpy(out->frame.auxp, in->frame.auxp, bytes);
    swtamp_apply_frame((cs_float *) out->frame.auxp, capacity, gain, 0, (cs_float)1.0, NULL);
  }
  out->revision++;
  return OK;
}

int32_t swtamp_mul_kswt_init(CSOUND *csound, SWTAMP_KSWT *p) {
  if (p == NULL || p->in == NULL || p->out == NULL) return NOTOK;
  p->satmode = 0; p->drive = (cs_float)1.0; p->ftp = NULL; p->fn = 0;
  return swtamp_mul_init_state(csound, p->in, p->out,
                               p->kgain != NULL ? *p->kgain : (cs_float)1.0,
                               &p->N, &p->H, &p->J, &p->bands, &p->capacity,
                               &p->historyCount, &p->lastFrame, &p->generation, &p->streamStart);
}

int32_t swtamp_mul_kswt_perf(CSOUND *csound, SWTAMP_KSWT *p) {
  if (p == NULL) return NOTOK;
  return swtamp_mul_perf_common(csound, &p->h, p->in, p->out,
                                p->kgain != NULL ? *p->kgain : (cs_float)1.0,
                                p->N, p->H, p->J, p->bands, p->capacity, p->historyCount,
                                &p->lastFrame, &p->generation, &p->streamStart);
}

int32_t swtamp_mul_swtk_init(CSOUND *csound, SWTAMP_SWTK *p) {
  if (p == NULL || p->in == NULL || p->out == NULL) return NOTOK;
  p->satmode = 0; p->drive = (cs_float)1.0; p->ftp = NULL; p->fn = 0;
  return swtamp_mul_init_state(csound, p->in, p->out,
                               p->kgain != NULL ? *p->kgain : (cs_float)1.0,
                               &p->N, &p->H, &p->J, &p->bands, &p->capacity,
                               &p->historyCount, &p->lastFrame, &p->generation, &p->streamStart);
}

int32_t swtamp_mul_swtk_perf(CSOUND *csound, SWTAMP_SWTK *p) {
  if (p == NULL) return NOTOK;
  return swtamp_mul_perf_common(csound, &p->h, p->in, p->out,
                                p->kgain != NULL ? *p->kgain : (cs_float)1.0,
                                p->N, p->H, p->J, p->bands, p->capacity, p->historyCount,
                                &p->lastFrame, &p->generation, &p->streamStart);
}

/* ------------------------------------------------------------------ */
/* swtmix / swtseamix                                                 */
/* ------------------------------------------------------------------ */

static int32_t swt_mix_validate_streams(CSOUND *csound, OPDS *h,
                                        SWTDAT *in1, SWTDAT *in2,
                                        SWTDAT *out, const char *name) {
  if (in1 == NULL || in2 == NULL || out == NULL) return NOTOK;
  if (out == in1 || out == in2) {
    return csound->InitError(csound, Str("%s: in-place processing is not supported\n"), name);
  }
  if (in1->framesize < 2 || in1->hopsize < 1 || in1->hopsize > in1->framesize ||
      in1->levels < 0 || in1->historyCount <= 0 ||
      in1->capacity != (in1->levels + 1) * in1->framesize ||
      in1->frame.auxp == NULL || in1->history.auxp == NULL) {
    return csound->InitError(csound, Str("%s: uninitialised SWT frame\n"), name);
  }
  if (!swt_layout_equal_core(in1, in2)) {
    return csound->InitError(csound, Str("%s: input SWT layouts must match\n"), name);
  }
  if (in1->historyCount != in2->historyCount) {
    return csound->InitError(csound, Str("%s: input SWT history counts must match\n"), name);
  }
  if ((out->frame.auxp != NULL || out->history.auxp != NULL) &&
      (!swt_layout_equal_core(in1, out) || out->historyCount != in1->historyCount)) {
    return csound->InitError(csound, Str("%s: output SWT layout mismatch\n"), name);
  }
  return OK;
}

/* swt_mix helpers replaced by swt_clear_output/swt_copy_latest/swt_frame_at */

static void swt_mix_sync_cursors(const SWTDAT *in1, const SWTDAT *in2,
                                 uint64_t *cursor1, uint64_t *cursor2,
                                 int64_t *startSample) {
  int64_t hop = in1->hopsize > 0 ? (int64_t) in1->hopsize : 1;
  int64_t first1 = in1->startSample +
                   (int64_t) swt_restart_cursor(in1) * hop;
  int64_t first2 = in2->startSample +
                   (int64_t) swt_restart_cursor(in2) * hop;
  int64_t start = first1 > first2 ? first1 : first2;
  int64_t offset1 = start - in1->startSample;
  int64_t offset2 = start - in2->startSample;
  int64_t frame1, frame2;
  /* Pair each input with the frame nearest in sample time.  Rounding rather
     than a ceiling keeps the first frames of streams whose starts differ by
     less than one hop instead of skipping them. */
  *cursor1 = offset1 > 0 ? (uint64_t) ((offset1 + hop / 2) / hop) : 0;
  *cursor2 = offset2 > 0 ? (uint64_t) ((offset2 + hop / 2) / hop) : 0;
  frame1 = in1->startSample + (int64_t) *cursor1 * hop;
  frame2 = in2->startSample + (int64_t) *cursor2 * hop;
  *startSample = frame1 > frame2 ? frame1 : frame2;
}

static void swt_mix_restart_output(SWTDAT *out, uint64_t revision,
                                   int64_t startSample) {
  swt_clear_output(out);
  out->framecount = 0;
  out->revision = revision;
  out->generation++;
  out->startSample = startSample;
}

static void swt_mix_publish(SWTDAT *out, uint64_t firstFrame,
                            uint64_t lastFrame) {
  if (lastFrame > firstFrame) {
    out->framecount = lastFrame;
    swt_copy_latest(out, lastFrame);
  }
}

static int32_t swt_mix_common_init(CSOUND *csound, SWTDAT *out, SWTDAT *in1, SWTDAT *in2,
                                    uint64_t *lastFrame,
                                    uint64_t *cursor1, uint64_t *cursor2,
                                    uint64_t *generation1, uint64_t *generation2,
                                    int64_t *streamStart1, int64_t *streamStart2,
                                    const char *name) {
  if (swt_mix_validate_streams(csound, NULL, in1, in2, out, name) != OK)
    return NOTOK;
  *lastFrame = 0;
  *generation1 = UINT64_MAX;
  *generation2 = UINT64_MAX;
  *streamStart1 = in1->startSample;
  *streamStart2 = in2->startSample;
  swt_copy_frame(csound, out, in1);
  if (out->frame.auxp == NULL || out->history.auxp == NULL) {
    return csound->InitError(csound, Str("%s: output memory allocation failed\n"), name);
  }
  swt_clear_output(out);
  out->framecount = 0;
  out->latency = in1->latency > in2->latency ? in1->latency : in2->latency;
  out->generation = in1->generation;
  int64_t outputStart;
  swt_mix_sync_cursors(in1, in2, cursor1, cursor2, &outputStart);
  out->startSample = outputStart;
  out->revision++;
  return OK;
}

static int32_t swt_mix_common_check(CSOUND *csound, OPDS *h,
                                    SWTDAT *in1, SWTDAT *in2, SWTDAT *out,
                                    int32_t N, int32_t H, int32_t J, int32_t bands,
                                    int32_t capacity, int32_t historyCount,
                                    uint64_t *lastFrame,
                                    uint64_t *cursor1, uint64_t *cursor2,
                                    uint64_t *generation1, uint64_t *generation2,
                                    int64_t *streamStart1, int64_t *streamStart2,
                                    const char *name) {
  int32_t restart = 0;
  int64_t outputStart = 0;
  (void) N; (void) H; (void) J; (void) bands;
  if (!swt_layout_equal_core(in1, in2) ||
      !swt_layout_equal_core(in1, out) ||
      in1->historyCount != historyCount ||
      in2->historyCount != historyCount ||
      out->historyCount != historyCount ||
      in1->capacity != capacity || in2->capacity != capacity ||
      out->capacity != capacity ||
      out->frame.auxp == NULL || out->history.auxp == NULL) {
    return csound->PerfError(csound, h, Str("%s: SWT frame layout changed\n"), name);
  }
  if (in1->generation != *generation1 ||
      in2->generation != *generation2 ||
      in1->startSample != *streamStart1 ||
      in2->startSample != *streamStart2) {
    swt_mix_sync_cursors(in1, in2, cursor1, cursor2, &outputStart);
    *lastFrame = 0;
    *generation1 = in1->generation;
    *generation2 = in2->generation;
    *streamStart1 = in1->startSample;
    *streamStart2 = in2->startSample;
    restart = 1;
  }
  if ((*cursor1 <= in1->framecount && swt_history_overrun(in1, *cursor1)) ||
      (*cursor2 <= in2->framecount && swt_history_overrun(in2, *cursor2))) {
    /* The inputs advanced beyond the retained history because this opcode was
       skipped (e.g. disabled downstream).  Drop the unrecoverable frames and
       realign to the oldest frames still available instead of aborting. */
    swt_mix_sync_cursors(in1, in2, cursor1, cursor2, &outputStart);
    *lastFrame = 0;
    *generation1 = in1->generation;
    *generation2 = in2->generation;
    *streamStart1 = in1->startSample;
    *streamStart2 = in2->startSample;
    restart = 1;
  }
  if (restart)
    swt_mix_restart_output(out, in1->revision, outputStart);
  return OK;
}

int32_t swtmixset(CSOUND *csound, SWTMIX *p) {
  if (swt_mix_validate_streams(csound, &p->h, p->in1, p->in2, p->out, "swtmix") != OK)
    return NOTOK;
  p->N = p->in1->framesize; p->H = p->in1->hopsize; p->J = p->in1->levels;
  p->bands = p->J + 1; p->capacity = p->in1->capacity; p->historyCount = p->in1->historyCount;
  /* Output frame and history must be allocated before init */
  swt_copy_frame(csound, p->out, p->in1);
  if (p->out->frame.auxp == NULL || p->out->history.auxp == NULL) {
    return csound->InitError(csound, Str("swtmix: output memory allocation failed\n"));
  }
  swt_clear_output(p->out);
  p->out->framecount = 0;
  p->out->latency = p->in1->latency > p->in2->latency ? p->in1->latency : p->in2->latency;
  p->out->generation = p->in1->generation;
  int64_t outputStart;
  swt_mix_sync_cursors(p->in1, p->in2, &p->cursor1, &p->cursor2, &outputStart);
  p->out->startSample = outputStart;
  p->out->revision++;
  /* Cursor sync deferred to first performance call */
  p->lastFrame = 0;
  p->generation1 = UINT64_MAX;
  p->generation2 = UINT64_MAX;
  p->streamStart1 = p->in1->startSample;
  p->streamStart2 = p->in2->startSample;
  return OK;
}

int32_t swtmix(CSOUND *csound, SWTMIX *p) {
  cs_double bal, g1, g2;
  uint64_t firstFrame;
  if (p == NULL || p->in1 == NULL || p->in2 == NULL || p->out == NULL) return NOTOK;
  if (swt_mix_common_check(csound, &p->h, p->in1, p->in2, p->out,
                           p->N, p->H, p->J, p->bands, p->capacity, p->historyCount,
                           &p->lastFrame, &p->cursor1, &p->cursor2,
                           &p->generation1, &p->generation2,
                           &p->streamStart1, &p->streamStart2,
                           "swtmix") != OK)
    return NOTOK;
  firstFrame = p->lastFrame;

  /* Cursor sync and state reset deferred to first performance call */

  bal = (cs_double) *p->kbal;
  if (!(bal == bal)) bal = SWT_REAL(0.5);
  if (bal < 0) bal = 0;
  if (bal > 1) bal = 1;
  g1 = 1 - bal; g2 = bal;

  while (p->cursor1 < p->in1->framecount && p->cursor2 < p->in2->framecount) {
    const cs_float *f1 = swt_frame_at(p->in1, p->cursor1);
    const cs_float *f2 = swt_frame_at(p->in2, p->cursor2);
    size_t outSlot = (size_t) (p->lastFrame % (uint64_t) p->out->historyCount);
    cs_float *fo = (cs_float *) p->out->history.auxp + outSlot * (size_t) p->capacity;
    int32_t i;
    if (f1 == NULL || f2 == NULL || fo == NULL)
      return csound->PerfError(csound, &p->h, Str("swtmix: missing SWT frame data\n"));
    for (i = 0; i < p->capacity; i++)
      fo[i] = (cs_float) (g1 * (cs_double) f1[i] + g2 * (cs_double) f2[i]);
    p->cursor1++;
    p->cursor2++;
    p->lastFrame++;
  }
  swt_mix_publish(p->out, firstFrame, p->lastFrame);
  p->out->revision++;
  return OK;
}

int32_t swtmixaddset(CSOUND *csound, SWTMIXADD *p) {
  p->N = p->in1->framesize; p->H = p->in1->hopsize; p->J = p->in1->levels;
  p->bands = p->J + 1; p->capacity = p->in1->capacity; p->historyCount = p->in1->historyCount;
  return swt_mix_common_init(csound, p->out, p->in1, p->in2, &p->lastFrame,
                             &p->cursor1, &p->cursor2,
                             &p->generation1, &p->generation2,
                             &p->streamStart1, &p->streamStart2, "swtmix");
}

int32_t swtmixadd(CSOUND *csound, SWTMIXADD *p) {
  uint64_t firstFrame;
  if (p == NULL || p->in1 == NULL || p->in2 == NULL || p->out == NULL) return NOTOK;
  if (swt_mix_common_check(csound, &p->h, p->in1, p->in2, p->out,
                           p->N, p->H, p->J, p->bands, p->capacity, p->historyCount,
                           &p->lastFrame, &p->cursor1, &p->cursor2,
                           &p->generation1, &p->generation2,
                           &p->streamStart1, &p->streamStart2,
                           "swtmix") != OK)
    return NOTOK;
  firstFrame = p->lastFrame;
  while (p->cursor1 < p->in1->framecount && p->cursor2 < p->in2->framecount) {
    const cs_float *f1 = swt_frame_at(p->in1, p->cursor1);
    const cs_float *f2 = swt_frame_at(p->in2, p->cursor2);
    size_t outSlot = (size_t) (p->lastFrame % (uint64_t) p->out->historyCount);
    cs_float *fo = (cs_float *) p->out->history.auxp + outSlot * (size_t) p->capacity;
    int32_t i;
    if (f1 == NULL || f2 == NULL || fo == NULL)
      return csound->PerfError(csound, &p->h, Str("swtmix: missing SWT frame data\n"));
    for (i = 0; i < p->capacity; i++)
      fo[i] = (cs_float) (SWT_REAL(0.5) * ((cs_double) f1[i] + (cs_double) f2[i]));
    p->cursor1++;
    p->cursor2++;
    p->lastFrame++;
  }
  swt_mix_publish(p->out, firstFrame, p->lastFrame);
  p->out->revision++;
  return OK;
}

static cs_double swt_seamix_strength(const cs_float *frame, int32_t offset,
                                     int32_t count, int32_t metric) {
  cs_double scale = 0;
  cs_double sum = 0;
  cs_double peak = 0;
  int32_t i;
  if (frame == NULL || offset < 0 || count <= 0) return 0;
  for (i = 0; i < count; i++) {
    cs_double x = (cs_double) frame[offset + i];
#ifdef USE_FLOAT
    if (!isfinite(x)) x = 0;
#else
    if (!(x == x) || x < -1e300 || x > 1e300) x = 0;
#endif
    if (metric == 1) {
      cs_double ax = x < 0 ? -x : x;
      if (ax > peak) peak = ax;
    } else {
      cs_double ax = x < 0 ? -x : x;
      if (ax > scale) {
        cs_double ratio = ax > 0 ? scale / ax : 0;
        sum = 1 + sum * ratio * ratio;
        scale = ax;
      } else if (ax > 0) {
        cs_double ratio = ax / scale;
        sum += ratio * ratio;
      }
    }
  }
  if (metric == 1) return peak;
  if (scale <= 0) return SWT_REAL(1e-12);
#ifdef USE_FLOAT
  sum = scale * sqrtf(sum / (cs_double) count);
#else
  sum = scale * sqrt(sum / (cs_double) count);
#endif
  return sum < SWT_REAL(1e-12) ? SWT_REAL(1e-12) : sum;
}

static void swt_seamix_reset_state(SWTSEAMIX *p) {
  if (p->prevWin.auxp != NULL) memset(p->prevWin.auxp, 0, p->prevWin.size);
  if (p->prevG1.auxp != NULL) {
    int32_t i;
    cs_float *g = (cs_float *) p->prevG1.auxp;
    for (i = 0; i < p->bands; i++) g[i] = 0.5f;
  }
  if (p->prevG2.auxp != NULL) {
    int32_t i;
    cs_float *g = (cs_float *) p->prevG2.auxp;
    for (i = 0; i < p->bands; i++) g[i] = 0.5f;
  }
  p->activeMode = -1;
  p->activeMetric = -1;
}

int32_t swtseamixset(CSOUND *csound, SWTSEAMIX *p) {
  if (swt_mix_validate_streams(csound, &p->h, p->in1, p->in2, p->out, "swtseamix") != OK)
    return NOTOK;
  p->N = p->in1->framesize;
  p->H = p->in1->hopsize;
  p->J = p->in1->levels;
  p->bands = p->J + 1;
  p->capacity = p->in1->capacity;
  p->historyCount = p->in1->historyCount;
  /* Output frame and history must be allocated before init */
  swt_copy_frame(csound, p->out, p->in1);
  if (p->out->frame.auxp == NULL || p->out->history.auxp == NULL) {
    return csound->InitError(csound, Str("swtseamix: output memory allocation failed\n"));
  }
  swt_clear_output(p->out);
  p->out->framecount = 0;
  p->out->latency = p->in1->latency > p->in2->latency ? p->in1->latency : p->in2->latency;
  p->out->generation = p->in1->generation;
  int64_t outputStart;
  swt_mix_sync_cursors(p->in1, p->in2, &p->cursor1, &p->cursor2, &outputStart);
  p->out->startSample = outputStart;
  p->out->revision++;
  /* Cursor sync and state reset deferred to first performance call */
  p->lastFrame = 0;
  p->generation1 = UINT64_MAX;
  p->generation2 = UINT64_MAX;
  p->streamStart1 = p->in1->startSample;
  p->streamStart2 = p->in2->startSample;
  p->activeMode = -1;
  p->activeMetric = -1;
  /* Initialize per-band state, resizing if the layout grew on reinit */
  {
    size_t winSize = (size_t) p->bands * sizeof(int32_t);
    size_t gainSize = (size_t) p->bands * sizeof(cs_float);
    if (p->prevWin.auxp == NULL || (size_t) p->prevWin.size != winSize) {
      csound->AuxAlloc(csound, winSize, &p->prevWin);
    }
    if (p->prevG1.auxp == NULL || (size_t) p->prevG1.size != gainSize) {
      csound->AuxAlloc(csound, gainSize, &p->prevG1);
    }
    if (p->prevG2.auxp == NULL || (size_t) p->prevG2.size != gainSize) {
      csound->AuxAlloc(csound, gainSize, &p->prevG2);
    }
  }
  if (p->prevWin.auxp == NULL || p->prevG1.auxp == NULL || p->prevG2.auxp == NULL) {
    return csound->InitError(csound, Str("swtseamix: state memory allocation failed\n"));
  }
  return OK;
}

int32_t swtseamix(CSOUND *csound, SWTSEAMIX *p) {
  int32_t mode;
  cs_double param;
  int32_t metric = 0; /* 0=rms, 1=peak */
  uint64_t firstFrame;
  int32_t b;

  if (p == NULL || p->in1 == NULL || p->in2 == NULL || p->out == NULL) return NOTOK;
  if (!swt_layout_equal_core(p->in1, p->in2) ||
      !swt_layout_equal_core(p->in1, p->out) ||
      p->in1->historyCount != p->historyCount ||
      p->in2->historyCount != p->historyCount ||
      p->out->historyCount != p->historyCount ||
      p->in1->capacity != p->capacity || p->in2->capacity != p->capacity ||
      p->out->capacity != p->capacity ||
      p->out->frame.auxp == NULL || p->out->history.auxp == NULL) {
    return csound->PerfError(csound, &p->h, Str("swtseamix: SWT frame layout changed\n"));
  }
  if (p->in1->generation != p->generation1 ||
      p->in2->generation != p->generation2 ||
      p->in1->startSample != p->streamStart1 ||
      p->in2->startSample != p->streamStart2) {
    int64_t outputStart;
    swt_mix_sync_cursors(p->in1, p->in2, &p->cursor1, &p->cursor2,
                         &outputStart);
    p->lastFrame = 0;
    p->generation1 = p->in1->generation;
    p->generation2 = p->in2->generation;
    p->streamStart1 = p->in1->startSample;
    p->streamStart2 = p->in2->startSample;
    swt_seamix_reset_state(p);
    swt_mix_restart_output(p->out, p->in1->revision, outputStart);
  }

  if (swt_mix_common_check(csound, &p->h, p->in1, p->in2, p->out,
                           p->N, p->H, p->J, p->bands, p->capacity, p->historyCount,
                           &p->lastFrame, &p->cursor1, &p->cursor2,
                           &p->generation1, &p->generation2,
                           &p->streamStart1, &p->streamStart2,
                           "swtseamix") != OK)
    return NOTOK;
  firstFrame = p->lastFrame;
  {
    cs_float modeValue = *p->kmode;
    if (!(modeValue == modeValue)) modeValue = 0;
    if (modeValue < 0) modeValue = 0;
    if (modeValue > 2) modeValue = 2;
    mode = (int32_t) CS_FLOAT2LRND(modeValue);
  }
  param = (cs_double) *p->kparam;
  if (!(param == param)) param = 0;
  if (mode == 0) { /* bias: -1..1, positive favors in2 */
    if (param < -1) param = -1;
    if (param > 1) param = 1;
  } else if (mode == 1) { /* hysteresis margin >=0 */
    if (param < 0) param = 0;
    if (param > 1000000) param = 1000000;
  } else { /* metric: 0=rms,1=peak */
    if (param < 0) param = 0;
    if (param > 1) param = 1;
    metric = (int32_t) CS_FLOAT2LRND((cs_float) param);
  }
  if (p->activeMode != mode || (mode == 2 && p->activeMetric != metric)) {
    /* mode/metric switch: keep gains but allow fresh decisions; not a full reset */
    p->activeMode = mode;
    p->activeMetric = metric;
  }

  while (p->cursor1 < p->in1->framecount && p->cursor2 < p->in2->framecount) {
    const cs_float *f1 = swt_frame_at(p->in1, p->cursor1);
    const cs_float *f2 = swt_frame_at(p->in2, p->cursor2);
    size_t outSlot = (size_t) (p->lastFrame % (uint64_t) p->out->historyCount);
    cs_float *fo = (cs_float *) p->out->history.auxp + outSlot * (size_t) p->capacity;
    int32_t *prevWin = (int32_t *) p->prevWin.auxp;
    cs_float *prevG1 = (cs_float *) p->prevG1.auxp;
    cs_float *prevG2 = (cs_float *) p->prevG2.auxp;
    if (f1 == NULL || f2 == NULL || fo == NULL) {
      return csound->PerfError(csound, &p->h, Str("swtseamix: missing SWT frame data\n"));
    }

    for (b = 0; b < p->bands; b++) {
      int32_t offset = swt_band_offset(p->out, b);
      int32_t count = swt_band_size(p->out, b);
      cs_double s1, s2;
      int32_t winner;
      cs_double tg1, tg2, pg1, pg2;
      int32_t i;
      if (offset < 0 || count <= 0) continue;

      s1 = swt_seamix_strength(f1, offset, count, metric);
      s2 = swt_seamix_strength(f2, offset, count, metric);

#ifdef USE_FLOAT
      /* Headroom for weights up to 1 + 1e6. Scaling both strengths
         preserves the decision; at these magnitudes the absolute
         hysteresis epsilon cannot affect the comparison. */
      if (s1 > 0x1p106f || s2 > 0x1p106f) {
        s1 *= 0x1p-22f;
        s2 *= 0x1p-22f;
      }
#endif
      if (mode == 0) {
        /* bias: param in [-1,1], >0 favors in2 */
        cs_double b1 = param <= 0 ? (1 - param) : 1;
        cs_double b2 = param >= 0 ? (1 + param) : 1;
        s1 *= b1; s2 *= b2;
        winner = (s2 > s1) ? 1 : 0;
      } else if (mode == 1) {
        int32_t prev = prevWin[b] ? 1 : 0;
        if (prev == 0) {
          winner = (s2 > s1 * (1 + param) + SWT_REAL(1e-24)) ? 1 : 0;
        } else {
          winner = (s1 > s2 * (1 + param) + SWT_REAL(1e-24)) ? 0 : 1;
        }
      } else {
        winner = (s2 > s1) ? 1 : 0;
      }

      tg1 = winner == 0 ? 1 : 0;
      tg2 = winner == 1 ? 1 : 0;
      pg1 = (cs_double) prevG1[b];
      pg2 = (cs_double) prevG2[b];

      for (i = 0; i < count; i++) {
        cs_double alpha = (cs_double) (i + 1) / (cs_double) count;
        cs_double w1 = (1 - alpha) * pg1 + alpha * tg1;
        cs_double w2 = (1 - alpha) * pg2 + alpha * tg2;
        int32_t idx = offset + i;
        fo[idx] = (cs_float) (w1 * (cs_double) f1[idx] + w2 * (cs_double) f2[idx]);
      }

      prevWin[b] = winner;
      prevG1[b] = (cs_float) tg1;
      prevG2[b] = (cs_float) tg2;
    }

    p->cursor1++;
    p->cursor2++;
    p->lastFrame++;
  }

  swt_mix_publish(p->out, firstFrame, p->lastFrame);
  p->out->revision++;
  return OK;
}
