#ifndef CSOUND_WAVELETS_H
#define CSOUND_WAVELETS_H

#include "csoundCore.h"
#include "arrays.h"
#include "swtdat.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  OPDS h;
  SWTDAT *out;
  cs_float *ain;
  cs_float *framesize;
  cs_float *hopsize;
  cs_float *family;
  cs_float *order;
  cs_float *levels;
  cs_float *boundary;
  cs_float *window;
  cs_float *ola;
  int32_t N;
  int32_t H;
  int32_t J;
  int32_t filterLength;
  int64_t inputCount;
  const cs_float *low;
  const cs_float *high;
  AUXCH input;
  AUXCH scratch;
  AUXCH scratch2;
  AUXCH windows;
  AUXCH highBuf;
} SWTANAL;

typedef struct {
  OPDS h;
  ARRAYDAT *out;
  SWTDAT *in;
  cs_float *band;
  int32_t count;
  int32_t bandValue;
  int32_t frameSize;
  int32_t levels;
  int32_t capacity;
} SWTGET;

typedef struct {
  OPDS h;
  SWTDAT *out;
  SWTDAT *in;
  ARRAYDAT *bands;
  cs_float *band;
  int32_t count;
  int32_t bandValue;
  uint64_t lastFrame;
  uint64_t generation;
  int64_t streamStart;
} SWTSET;

typedef struct {
  OPDS h;
  cs_float *aout;
  SWTDAT *in;
  int32_t N;
  int32_t H;
  int32_t J;
  int32_t latency;
  int32_t capacity;
  int32_t filterLength;
  int32_t olaMode;
  int32_t buflen;
  uint64_t firstFrame;
  uint64_t nextFrame;
  uint64_t generation;
  int64_t streamStart;
  int64_t synthStart;
  int64_t originOffset;
  int64_t timeBase;
  int64_t outpos;
  const cs_float *low;
  const cs_float *high;
  AUXCH recon;
  AUXCH scratch;
  AUXCH scratch2;
  AUXCH windows;
  AUXCH highBuf;
  AUXCH denom;
  AUXCH outbuf;
} SWTSYNTH;

typedef struct {
  OPDS h;
  cs_float *aout;
  SWTDAT *in;
  cs_float *kratio;
  cs_float *kstretch;
  cs_float *kshift;
  cs_float *kthresh;
  cs_float *kslew;
  int32_t bands;
  int32_t framesize;
  int32_t hopsize;
  int32_t latency;
  uint64_t generation;
  uint64_t nextFrame;
  int64_t frameStart;
  int64_t framePos;
  int64_t streamStart;
  int64_t outpos;
  AUXCH coef;
  AUXCH xnm1;
  AUXCH ynm1;
  AUXCH filtFreq;
  AUXCH prevPhase;
  AUXCH oscPhase;
  AUXCH bandScale;
  AUXCH freqReady;
} SWT_ADDSYN;

typedef struct {
  OPDS h;
  SWTDAT *out;
  SWTDAT *in;
  cs_float *kmode;
  cs_float *kband;
  cs_float *kslope;
  int32_t modeAudio;
  int32_t bandAudio;
  int32_t slopeAudio;
  int32_t N;
  int32_t H;
  int32_t J;
  int32_t bands;
  int32_t capacity;
  int32_t historyCount;
  uint64_t lastFrame;
  uint64_t generation;
  int64_t streamStart;
  int64_t controlBase;
  cs_float modeFallback;
  cs_float bandFallback;
  cs_float slopeFallback;
  AUXCH snapFrame;
  AUXCH snapMode;
  AUXCH snapBand;
  AUXCH snapSlope;
  int32_t pendingFallback;
} SWTFILTER;

typedef struct {
  OPDS h;
  SWTDAT *out;
  SWTDAT *car;
  SWTDAT *mod;
  cs_float *kmode;
  cs_float *kdepth;
  cs_float *kwinmode;
  cs_float *kwinsize;
  cs_float *ksmooth;
  int32_t N;
  int32_t H;
  int32_t J;
  int32_t bands;
  int32_t capacity;
  int32_t historyCount;
  uint64_t lastFrame;
  uint64_t modFrame;
  uint64_t carGeneration;
  uint64_t modGeneration;
  int64_t carStart;
  int64_t modStart;
  AUXCH emaMod;
  AUXCH emaCar;
  AUXCH emaModValid;
  AUXCH emaCarValid;
  AUXCH gains;
  int32_t haveGains;
  int32_t activeWindow;
} SWTVOC;

typedef struct {
  OPDS h;
  SWTDAT *out;
  SWTDAT *in;
  cs_float *kgain;
  cs_float *ksatmode;
  cs_float *kdrive;
  cs_float *kfn;
  int32_t satmode;
  cs_float drive;
  FUNC *ftp;
  int32_t fn;
  int32_t fnIsK;
  int32_t N;
  int32_t H;
  int32_t J;
  int32_t bands;
  int32_t capacity;
  int32_t historyCount;
  uint64_t lastFrame;
  uint64_t generation;
  int64_t streamStart;
} SWTAMP;

typedef struct {
  OPDS h;
  SWTDAT *out;
  cs_float *kgain;
  SWTDAT *in;
  int32_t satmode;
  cs_float drive;
  FUNC *ftp;
  int32_t fn;
  int32_t N;
  int32_t H;
  int32_t J;
  int32_t bands;
  int32_t capacity;
  int32_t historyCount;
  uint64_t lastFrame;
  uint64_t generation;
  int64_t streamStart;
} SWTAMP_KSWT;

typedef struct {
  OPDS h;
  SWTDAT *out;
  SWTDAT *in;
  cs_float *kgain;
  int32_t satmode;
  cs_float drive;
  FUNC *ftp;
  int32_t fn;
  int32_t N;
  int32_t H;
  int32_t J;
  int32_t bands;
  int32_t capacity;
  int32_t historyCount;
  uint64_t lastFrame;
  uint64_t generation;
  int64_t streamStart;
} SWTAMP_SWTK;

int32_t swt_alloc_aux(CSOUND *csound, size_t nbytes, SWT_AUXCH *aux);
void swt_free_aux(CSOUND *csound, SWT_AUXCH *aux);
void swt_free_var_mem(void *csound, void *varMem);
void swt_copy_frame(CSOUND *csound, SWTDAT *dest, const SWTDAT *src);
int32_t swt_history_overrun(const SWTDAT *frame, uint64_t cursor);

const cs_float *swt_get_coefficients(int32_t family, int32_t order,
                                  int32_t *length);
int32_t swt_band_offset(const SWTDAT *frame, int32_t band);
int32_t swt_band_size(const SWTDAT *frame, int32_t band);
int32_t swt_forward(const cs_float *low, const cs_float *high, int32_t length,
                    int32_t N, int32_t J, cs_float *work, cs_float *tmp,
                    cs_float *frame);
int32_t swt_inverse(const cs_float *low, const cs_float *high, int32_t length,
                    int32_t N, int32_t J, const cs_float *frame, cs_float *work,
                    cs_float *tmp);

int32_t swtanalset(CSOUND *csound, SWTANAL *p);
int32_t swtanal(CSOUND *csound, SWTANAL *p);
int32_t swtgetset(CSOUND *csound, SWTGET *p);
int32_t swtget(CSOUND *csound, SWTGET *p);
int32_t swtsetset(CSOUND *csound, SWTSET *p);
int32_t swtset(CSOUND *csound, SWTSET *p);
int32_t swtsynthset(CSOUND *csound, SWTSYNTH *p);
int32_t swtsynth(CSOUND *csound, SWTSYNTH *p);
int32_t swtaddsynset(CSOUND *csound, SWT_ADDSYN *p);
int32_t swtaddsyn(CSOUND *csound, SWT_ADDSYN *p);
int32_t swtfilterset(CSOUND *csound, SWTFILTER *p);
int32_t swtfilter(CSOUND *csound, SWTFILTER *p);
int32_t swtvocset(CSOUND *csound, SWTVOC *p);
int32_t swtvoc(CSOUND *csound, SWTVOC *p);
int32_t swtampset(CSOUND *csound, SWTAMP *p);
int32_t swtamp(CSOUND *csound, SWTAMP *p);
int32_t swtamp_mul_kswt_init(CSOUND *csound, SWTAMP_KSWT *p);
int32_t swtamp_mul_kswt_perf(CSOUND *csound, SWTAMP_KSWT *p);
int32_t swtamp_mul_swtk_init(CSOUND *csound, SWTAMP_SWTK *p);
int32_t swtamp_mul_swtk_perf(CSOUND *csound, SWTAMP_SWTK *p);

typedef struct {
  OPDS h;
  SWTDAT *out;
  SWTDAT *in1;
  SWTDAT *in2;
  MYFLT *kbal;
  int32_t N;
  int32_t H;
  int32_t J;
  int32_t bands;
  int32_t capacity;
  int32_t historyCount;
  uint64_t lastFrame;
  uint64_t cursor1;
  uint64_t cursor2;
  uint64_t generation1;
  uint64_t generation2;
  int64_t streamStart1;
  int64_t streamStart2;
} SWTMIX;

typedef struct {
  OPDS h;
  SWTDAT *out;
  SWTDAT *in1;
  SWTDAT *in2;
  int32_t N;
  int32_t H;
  int32_t J;
  int32_t bands;
  int32_t capacity;
  int32_t historyCount;
  uint64_t lastFrame;
  uint64_t cursor1;
  uint64_t cursor2;
  uint64_t generation1;
  uint64_t generation2;
  int64_t streamStart1;
  int64_t streamStart2;
} SWTMIXADD;

typedef struct {
  OPDS h;
  SWTDAT *out;
  SWTDAT *in1;
  SWTDAT *in2;
  MYFLT *kmode;
  MYFLT *kparam;
  int32_t N;
  int32_t H;
  int32_t J;
  int32_t bands;
  int32_t capacity;
  int32_t historyCount;
  uint64_t lastFrame;
  uint64_t cursor1;
  uint64_t cursor2;
  uint64_t generation1;
  uint64_t generation2;
  int64_t streamStart1;
  int64_t streamStart2;
  int32_t activeMode;
  int32_t activeMetric;
  AUXCH prevWin;   /* bands: previous hop winner 0/1 */
  AUXCH prevG1;    /* bands: previous hop gain for in1 */
  AUXCH prevG2;    /* bands: previous hop gain for in2 */
} SWTSEAMIX;

int32_t swtmixset(CSOUND *csound, SWTMIX *p);
int32_t swtmix(CSOUND *csound, SWTMIX *p);
int32_t swtmixaddset(CSOUND *csound, SWTMIXADD *p);
int32_t swtmixadd(CSOUND *csound, SWTMIXADD *p);
int32_t swtseamixset(CSOUND *csound, SWTSEAMIX *p);
int32_t swtseamix(CSOUND *csound, SWTSEAMIX *p);

#ifdef __cplusplus
}
#endif

#endif
