/*

    scugens.c

    Copyright (C) 2017  Eduardo Moguillansky

    This file is part of Csound.

    The Csound Library is free software; you can redistribute it
    and/or modify it under the terms of the GNU Lesser General Public
    License as published by the Free Software Foundation; either
    version 2.1 of the License, or (at your option) any later version.

    Csound is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU Lesser General Public License for more details.

    You should have received a copy of the GNU Lesser General Public
    License along with Csound; if not, write to the Free Software
    Foundation, Inc., 31 Milk Street, #960789, Boston, MA, 02196, USA
*/

#include <math.h>
#include <float.h>
#include "emugens_common.h"
#include "csound_smoothing.h"
#include "interlocks.h"
#if defined(__AVX2__) && defined(USE_DOUBLE)
#include <immintrin.h>
#endif

#define LOG001 ((cs_double)-6.907755278982137)
#define LAG_COEFFICIENT(coeff, time, rate) do { \
    if ((time) == FL(0.0)) \
      CS_SMOOTH_INIT(coeff, FL(0.0)); \
    else { \
      cs_double exponent; \
      CS_SMOOTH_EXPONENT(exponent, LOG001, time, rate); \
      CS_SMOOTH_COEFFICIENT(coeff, exponent); \
    } \
  } while (0)

#define SAMPLE_ACCURATE \
    uint32_t n, nsmps = CS_KSMPS;                                    \
    cs_float* restrict out = p->out;                                    \
    uint32_t offset = p->h.insdshead->ksmps_offset;                  \
    uint32_t early = p->h.insdshead->ksmps_no_end;                   \
    if (UNLIKELY(offset)) memset(out, '\0', offset*sizeof(cs_float));   \
    if (UNLIKELY(early)) {                                           \
        nsmps -= early;                                              \
        memset(&out[nsmps], '\0', early*sizeof(cs_float));              \
    }                                                                \

/* #define ZXP(z) (*(z)++) */

#define register_deinit(csound, p, func) \
    csound->RegisterDeinitCallback(csound, p, (int32_t(*)(CSOUND*, void*))(func))

static inline cs_float sc_wrap(cs_float in, cs_float lo, cs_float hi) {
    cs_float range;
    // avoid the divide if possible
    if(in >= hi) {
        range = hi - lo;
        in -= range;
        if (in < hi) return in;
    } else if(in < lo) {
        range = hi - lo;
        in += range;
        if(in >= lo) return in;
    } else return in;

    if (hi == lo) return lo;
    return in - range * FLOOR((in - lo) / range);
}


/* Arguments must be local values without side effects. */
#define SC_WRAP_FAST(value, lo, hi, range) do {                             \
    (value) -= (range) * ((value) >= (hi));                                \
    (value) += (range) * ((value) < (lo));                                 \
    if (UNLIKELY((value) >= (hi) || (value) < (lo))) {                      \
        if ((range) == FL(0.0))                                          \
            (value) = (lo);                                              \
        else                                                            \
            (value) -= (range) * FLOOR(((value) - (lo)) / (range));        \
    }                                                                   \
} while (0)



/*

  lag

  This is essentially the same as OnePole except that instead of
  supplying the coefficient directly, it is calculated from a 60 dB lag time.
  This is the time required for the filter to converge to within 0.1%
  of a value. This is useful for smoothing out control signals.

  ksmooth = lag(kx, klagtime, [initialvalue])
  asmooth = lag(ain, klagtime, [initialvalue])

  NB: if no initialvalue is given, the first value of the input signal
      is used. To reproduce the previous behaviour, use 0 as initialvalue

*/

typedef struct {
    OPDS  h;
    cs_float *out, *in, *lagtime, *initial_value;
    int32_t started;
    cs_float lag;
    cs_double y1, sr;
    CS_SMOOTH_COEFF coeff;
    CS_SMOOTH_CORRECTION_FIELD
} LAG0;

static int32_t lag0_init_no_initial_value(CSOUND *csound, LAG0 *p) {
    IGN(csound);
    p->lag = -1;
    p->started = 0;
    CS_SMOOTH_INIT(p->coeff, FL(0.0));
    CS_SMOOTH_RESET(p);
    p->sr = CS_EKR;
    p->y1 = 0;
    return OK;
}

static int32_t lag0_init_initial_value(CSOUND *csound, LAG0 *p) {
    IGN(csound);
    p->lag = -1;
    p->started = 1;
    p->y1 = *(p->initial_value);
    CS_SMOOTH_INIT(p->coeff, FL(0.0));
    CS_SMOOTH_RESET(p);
    p->sr = CS_EKR;
    return OK;
}


static int32_t lag0k_next(CSOUND *csound, LAG0 *p) {
    IGN(csound);
    cs_double y1;
    cs_float y0 = *p->in;

    if(UNLIKELY(em_isinfornan(y0))) {
        return PERFERRF("Non-finite or nan value detected: %f\n", y0);
    }

    cs_float lag = *p->lagtime;

    if(LIKELY(p->started))
        y1 = p->y1;
    else {
        p->started = 1;
        y1 = y0;
    }

    if (lag != p->lag) {
        LAG_COEFFICIENT(p->coeff, lag, p->sr);
        p->lag = lag;
    }
    CS_SMOOTH_ADVANCE(y1, p->correction, y0, p->coeff);
    p->y1 = y1;
    *p->out = (cs_float)y1;
    cs_float out = *(p->out);
    if (UNLIKELY(em_isnan(out))) {
        return PERFERR("Output should not be nan!\n");
    }
    return OK;
}

static int32_t laga_init_no_initial_value(CSOUND *csound, LAG0 *p) {
    IGN(csound);
    p->lag = -1;
    CS_SMOOTH_INIT(p->coeff, FL(0.0));
    CS_SMOOTH_RESET(p);
    p->sr = CS_ESR;
    p->started = 0;
    p->y1 = FL(-INF);
    return OK;
}

static int32_t laga_init_initial_value(CSOUND *csound, LAG0 *p) {
    IGN(csound);
    p->lag = -1;
    CS_SMOOTH_INIT(p->coeff, FL(1.0));
    CS_SMOOTH_RESET(p);
    p->sr = CS_ESR;
    p->started = 1;
    p->y1 = *p->initial_value;
    return OK;
}

static int32_t laga_next(CSOUND *csound, LAG0 *p) {
    IGN(csound);

    SAMPLE_ACCURATE

    if (UNLIKELY(offset >= nsmps))
        return OK;

    const cs_float* restrict in = p->in;
    cs_float lag = *p->lagtime;
    cs_double y1;
    CS_SMOOTH_COEFF coeff = p->coeff;
    CS_SMOOTH_LOAD(p)

    if(LIKELY(p->started))
        y1 = p->y1;
    else {
        p->started = 1;
        y1 = in[offset];
    }

    if (lag == p->lag) {
        for (n=offset; n<nsmps; n++) {
            CS_SMOOTH_ADVANCE_STEADY(y1, correction, in[n], coeff);
            out[n] = (cs_float)y1;
        }
    } else {
        CS_SMOOTH_COEFF slope;
        LAG_COEFFICIENT(p->coeff, lag, p->sr);
        CS_SMOOTH_SLOPE(slope, coeff, p->coeff, nsmps - offset);
        p->lag = lag;
        for (n=offset; n<nsmps; n++) {
            CS_SMOOTH_RAMP(coeff, slope);
            CS_SMOOTH_ADVANCE(y1, correction, in[n], coeff);
            out[n] = (cs_float)y1;
        }
    }
    p->y1 = y1;
    CS_SMOOTH_STORE(p);
    return OK;
}

// ------------------------- LagUD ---------------------------

/*

  klagged lagud ksrc, klagtime_up, klagtime_down [, initialvalue]
  alagged lagud asrc, klagtime_up, klagtime_down [, initialvalue]

  NB: if not initialvalue is given, the first value of the src (ksrc or asrc)
      is used.

*/


typedef struct {
    OPDS h;
    cs_float *out, *in, *lagtimeU, *lagtimeD, *first;
    cs_float lagu, lagd;
    cs_double y1, sr;
    CS_SMOOTH_COEFF up, down;
    CS_SMOOTH_CORRECTION_FIELD
    int32_t started;
} LagUD;


static int32_t _lagud_init(CSOUND *csound, LagUD *p, int32_t started) {
    IGN(csound);
    p->lagu = -1;
    p->lagd = -1;
    p->y1 = started ? *p->first : FL(0.0);
    CS_SMOOTH_INIT(p->up, started ? FL(1.0) : FL(0.0));
    p->down = p->up;
    CS_SMOOTH_RESET(p);
    p->started = started;
    p->sr = CS_EKR;
    return OK;
}


static int32_t lagud_init_initial_value(CSOUND *csound, LagUD *p) {
    return _lagud_init(csound, p, 1);
}


static int32_t lagud_init_no_initial_value(CSOUND *csound, LagUD *p) {
    return _lagud_init(csound, p, 0);
}


static int
lagud_k(CSOUND *csound, LagUD *p) {
    cs_float y0  = *p->in;
    cs_float lagu = *p->lagtimeU;
    cs_float lagd = *p->lagtimeD;
    cs_double y1;

    if(UNLIKELY(em_isinfornan(y0))) {
        return PERFERRF("Non-finite value detected: %f\n", y0);
    }

    if(LIKELY(p->started))
        y1 = p->y1;
    else {
        p->started = 1;
        y1 = y0;
    }

    if (lagu != p->lagu || lagd != p->lagd) {
        LAG_COEFFICIENT(p->up, lagu, p->sr);
        p->lagu = lagu;
        LAG_COEFFICIENT(p->down, lagd, p->sr);
        p->lagd = lagd;
    }
    const CS_SMOOTH_COEFF coeff = y0 > y1 ? p->up : p->down;
    CS_SMOOTH_ADVANCE(y1, p->correction, y0, coeff);
    p->y1 = y1;
    *p->out = (cs_float)y1;
    return OK;
}


static int32_t
lagud_a(CSOUND *csound, LagUD *p) {
    IGN(csound);

    SAMPLE_ACCURATE

    if (UNLIKELY(offset >= nsmps))
        return OK;

    const cs_float* restrict in = p->in;
    cs_float lagu = *p->lagtimeU;
    cs_float lagd = *p->lagtimeD;
    cs_double y1;
    CS_SMOOTH_COEFF up = p->up, down = p->down;
    CS_SMOOTH_LOAD(p)

    if(LIKELY(p->started))
        y1 = p->y1;
    else {
        p->started = 1;
        y1 = in[offset];
    }

    if ((lagu == p->lagu) && (lagd == p->lagd)) {
        for (n=offset; n<nsmps; n++) {
            cs_float y0 = in[n];
            const CS_SMOOTH_COEFF coeff = y0 > y1 ? up : down;
            CS_SMOOTH_ADVANCE_STEADY(y1, correction, y0, coeff);
            out[n] = (cs_float)y1;
        }
    } else {
        CS_SMOOTH_COEFF up_slope, down_slope;
        LAG_COEFFICIENT(p->up, lagu, (cs_double)CS_ESR);
        CS_SMOOTH_SLOPE(up_slope, up, p->up, nsmps - offset);
        p->lagu = lagu;
        LAG_COEFFICIENT(p->down, lagd, (cs_double)CS_ESR);
        CS_SMOOTH_SLOPE(down_slope, down, p->down, nsmps - offset);
        p->lagd = lagd;
        for (n=offset; n<nsmps; n++) {
            cs_float y0 = in[n];
            CS_SMOOTH_RAMP(up, up_slope);
            CS_SMOOTH_RAMP(down, down_slope);
            const CS_SMOOTH_COEFF coeff = y0 > y1 ? up : down;
            CS_SMOOTH_ADVANCE(y1, correction, y0, coeff);
            out[n] = (cs_float)y1;
        }
    }
    /* Clear denormals, non-finite values and excessively large states. */
    const cs_double abs_y1 = y1 < FL(0.0) ? -y1 : y1;
    if (abs_y1 > FL(1e-15) && abs_y1 < FL(1e15)) {
      p->y1 = y1;
      CS_SMOOTH_STORE(p);
    }
    else {
      p->y1 = FL(0.0);
      CS_SMOOTH_RESET(p);
    }
    return OK;
}



// ------------------------- VUdb ---------------------------

/*

  kout vudb asig, kup=0.05, kdown=0.5, ihp=10

  After resolving the effective lag times below, closely follows the
  pure Csound chain (within about 1 dB):
    lagud(dbamp(rms(asig, ihp) + 1e-12), kup, kdown)

  kup and kdown are optional k-rate inputs; -1 means omitted and is
  resolved to effective lag times as follows:
    - if kup >= 0 and kdown < 0, kdown = kup * 10;
    - if kup < 0 and kdown < 0, kup = 0.05 and kdown = kup * 10;
    - if kup < 0 and kdown >= 0, kup = kdown / 10;
    - if kup == 0, kup = 0.01;
    - if kdown == 0, kdown = kup * 10.
  Explicit zero lag times are therefore substituted before filtering:
  kup=0 becomes 0.01, and kdown=0 becomes the resolved kup * 10. Pass a
  positive value to request a non-default lag time. If ihp is 0, it is
  set to 10.

*/

/* Own RMS detector state so scugens can also be built as a plugin without
   private engine headers or symbols. */
typedef struct {
    cs_double value, correction;
    int32_t exponent;
} VUDB_RMS_ENERGY;

typedef struct {
    cs_double c1, c2, weight;
    int32_t weight_exponent;
} VUDB_RMS_COEFS;

#ifdef USE_FLOAT
#define VUDB_RMS_FREXP(x, exponent) frexpf((x), (exponent))
#define VUDB_RMS_LDEXP(x, exponent) ldexpf((x), (exponent))
#define VUDB_RMS_SQRT(x) sqrtf(x)
#define VUDB_RMS_FMA(a, b, c) fmaf((a), (b), (c))
#define VUDB_RMS_EPSILON FLT_EPSILON
#define VUDB_RMS_LOWEST_EXPONENT \
    (3 * (FLT_MIN_EXP - FLT_MANT_DIG) - FLT_MANT_DIG)
#else
#define VUDB_RMS_FREXP(x, exponent) frexp((x), (exponent))
#define VUDB_RMS_LDEXP(x, exponent) ldexp((x), (exponent))
#define VUDB_RMS_SQRT(x) sqrt(x)
#define VUDB_RMS_FMA(a, b, c) fma((a), (b), (c))
#define VUDB_RMS_EPSILON DBL_EPSILON
#define VUDB_RMS_LOWEST_EXPONENT \
    (3 * (DBL_MIN_EXP - DBL_MANT_DIG) - DBL_MANT_DIG)
#endif

static void vudb_rms_split_sample(cs_double sample, cs_double *mantissa,
                                  int *exponent) {
#if defined(USE_FLOAT) && FLT_RADIX == 2 && FLT_MANT_DIG == 24 && \
    FLT_MIN_EXP == -125 && FLT_MAX_EXP == 128
    union {
        cs_double value;
        uint32_t bits;
    } split;
    split.value = sample;
    const int field = (int)((split.bits >> 23) & 0xffU);
    if (LIKELY(field > 0 && field < 255)) {
        split.bits = (split.bits & UINT32_C(0x807fffff)) |
                     UINT32_C(0x3f000000);
        *mantissa = split.value;
        *exponent = field - 126;
        return;
    }
#endif
    *mantissa = VUDB_RMS_FREXP(sample, exponent);
}

static cs_double vudb_rms_align_input(cs_double input, int shift) {
#if defined(USE_FLOAT) && FLT_RADIX == 2 && FLT_MANT_DIG == 24 && \
    FLT_MIN_EXP == -125 && FLT_MAX_EXP == 128
    union {
        cs_double value;
        uint32_t bits;
    } aligned;
    aligned.value = input;
    const int field = (int)((aligned.bits >> 23) & 0xffU);
    const int scaled = field + shift;
    if (LIKELY(field > 0 && field < 255 && scaled > 0 && scaled < 255)) {
        aligned.bits = (aligned.bits & UINT32_C(0x807fffff)) |
                       ((uint32_t)scaled << 23);
        return aligned.value;
    }
#endif
    return VUDB_RMS_LDEXP(input, shift);
}

static void vudb_rms_add_input(cs_double c1, VUDB_RMS_ENERGY *state,
                               cs_double input) {
    volatile cs_double decay = c1 * (state->value - state->correction);
    volatile cs_double change = input - decay;
    volatile cs_double step = change - state->correction;
    volatile cs_double next = state->value + step;
    volatile cs_double applied = next - state->value;
    state->correction = applied - step;
    state->value = next;
}

static void vudb_rms_normalize(VUDB_RMS_ENERGY *state) {
    if (state->value > FL(0.0) &&
        (state->value < FL(0.25) || state->value >= FL(1.0))) {
        int shift = 0;
        state->value = VUDB_RMS_FREXP(state->value, &shift);
        state->correction = VUDB_RMS_LDEXP(state->correction, -shift);
        state->exponent += shift;
    }
    if (state->exponent < VUDB_RMS_LOWEST_EXPONENT) {
        state->value = state->correction = FL(0.0);
        state->exponent = 0;
    }
}

static void vudb_rms_update(const VUDB_RMS_COEFS *coefficients,
                            VUDB_RMS_ENERGY *energy, cs_double sample) {
    if (coefficients->c1 == FL(0.0))
        return;

    cs_double input = FL(0.0);
    if (sample != FL(0.0)) {
        int exponent = 0;
        cs_double mantissa;
        vudb_rms_split_sample(sample, &mantissa, &exponent);
        input = coefficients->weight * mantissa * mantissa;
        exponent = 2 * exponent + coefficients->weight_exponent;
        if (energy->value == FL(0.0)) {
            energy->exponent = exponent;
            energy->correction = FL(0.0);
        }
        if (exponent > energy->exponent) {
            const int shift = energy->exponent - exponent;
            energy->value = VUDB_RMS_LDEXP(energy->value, shift);
            energy->correction = VUDB_RMS_LDEXP(energy->correction, shift);
            energy->exponent = exponent;
        } else {
            input = vudb_rms_align_input(input, exponent - energy->exponent);
        }
    }
    if (coefficients->c1 > FL(0.5)) {
        volatile cs_double prior = coefficients->c2 * energy->value;
        volatile cs_double residual =
            VUDB_RMS_FMA(coefficients->c2, energy->value, -prior) -
            coefficients->c2 * energy->correction;
        volatile cs_double next = prior + input;
        volatile cs_double applied = next - prior;
        energy->correction = (applied - input) - residual;
        energy->value = next;
    } else {
        vudb_rms_add_input(coefficients->c1, energy, input);
    }
    vudb_rms_normalize(energy);
}

static cs_double vudb_rms_level(const VUDB_RMS_ENERGY *energy) {
    return VUDB_RMS_LDEXP(
        VUDB_RMS_SQRT(
            VUDB_RMS_LDEXP(energy->value, energy->exponent % 2)),
        energy->exponent / 2);
}

static void vudb_rms_coefficients(cs_double omega, VUDB_RMS_COEFS *c) {
    if (omega < FL(0.0))
        omega = -omega;
    if (omega < VUDB_RMS_EPSILON) {
        c->c1 = omega;
        c->c2 = FL(1.0) - omega;
    } else {
        const cs_double s = fabs(sin(0.5 * omega));
        const cs_double c1 = 2.0 * s / (sqrt(1.0 + s * s) + s);
        c->c1 = c1;
        c->c2 = FL(1.0) - c1;
    }
    int exponent = 0;
    c->weight = VUDB_RMS_FREXP(c->c1, &exponent);
    c->weight_exponent = exponent;
}

static VUDB_RMS_ENERGY vudb_rms_accumulate(const VUDB_RMS_COEFS *coefficients,
                                           VUDB_RMS_ENERGY energy,
                                           const cs_float *input,
                                           uint32_t n, uint32_t end) {
    if (coefficients->c1 == FL(0.0))
        return energy;
    for (; n < end; ++n)
        vudb_rms_update(coefficients, &energy, (cs_double)input[n]);
    return energy;
}

typedef struct {
    OPDS h;
    cs_float *out, *asig, *kup, *kdown, *ihp;
    VUDB_RMS_COEFS coefficients;
    VUDB_RMS_ENERGY energy;
    cs_double fast_energy;
    cs_float rms_out;
    cs_float lagu, lagd;
    cs_double y1, sr;
    CS_SMOOTH_COEFF up, down;
    CS_SMOOTH_CORRECTION_FIELD
    int32_t started;
    int32_t fast_mode;
} VUDB;


static void vudb_update_rms_full(VUDB *p) {
    const uint32_t offset = p->h.insdshead->ksmps_offset;
    const uint32_t early = p->h.insdshead->ksmps_no_end;
    uint32_t nsmps = CS_KSMPS;
    if (UNLIKELY(early)) nsmps -= early;
    const VUDB_RMS_ENERGY energy = vudb_rms_accumulate(
        &p->coefficients, p->energy, p->asig, offset, nsmps);
    p->energy = energy;
    p->rms_out = (cs_float)vudb_rms_level(&energy);
}


#ifndef USE_FLOAT
/* Keep the fused detector in its raw-energy fast path only while all
   intermediate values are comfortably inside the cs_double range. Blocks
   with extreme amplitudes or tiny weights use the full RMS implementation,
   which tracks the mantissa exponent separately. */
static const cs_double VUDB_FAST_INPUT_MAX = (cs_double)1e100;
static const cs_double VUDB_FAST_INPUT_MIN = (cs_double)1e-100;
static const cs_double VUDB_FAST_ENERGY_MAX = (cs_double)1e205;
static const cs_double VUDB_FAST_ENERGY_FLOOR = (cs_double)1e-280;
static const cs_double VUDB_FAST_MIN_C1 = (cs_double)1e-30;

static void vudb_fast_to_rms(VUDB *p) {
    VUDB_RMS_ENERGY *e = &p->energy;
    if (p->fast_energy > 0.0 && isfinite(p->fast_energy)) {
        int exponent = 0;
        cs_double value = frexp(p->fast_energy, &exponent);
        e->value = value;
        e->correction = 0.0;
        e->exponent = exponent;
    } else {
        e->value = 0.0;
        e->correction = 0.0;
        e->exponent = 0;
    }
    p->fast_mode = 0;
}

static void vudb_update_rms(VUDB *p) {
    if (UNLIKELY(!p->fast_mode)) {
        vudb_update_rms_full(p);
        return;
    }

    const cs_double c1 = p->coefficients.c1;
    if (c1 == 0.0) {
        p->rms_out = (cs_float)sqrt(p->fast_energy);
        return;
    }
    const cs_double old_energy = p->fast_energy;
    if (UNLIKELY(!(c1 >= VUDB_FAST_MIN_C1 && c1 < 1.0) ||
                 !(old_energy == 0.0 ||
                   (old_energy >= VUDB_FAST_ENERGY_FLOOR &&
                    old_energy <= VUDB_FAST_ENERGY_MAX)))) {
        vudb_fast_to_rms(p);
        vudb_update_rms_full(p);
        return;
    }

    const cs_float *restrict asig = p->asig;
    uint32_t nsmps = CS_KSMPS;
    const uint32_t early = p->h.insdshead->ksmps_no_end;
    if (UNLIKELY(early)) nsmps -= early;
    const uint32_t offset = p->h.insdshead->ksmps_offset;

    const cs_double c2 = p->coefficients.c2;
    const cs_double c2_2 = c2 * c2;
    const cs_double c2_3 = c2_2 * c2;
    const cs_double c2_4 = c2_2 * c2_2;
    cs_double sum = 0.0;
    cs_double maxabs = 0.0;
    cs_double decay;
    uint32_t k = nsmps;

#if defined(__AVX2__) && defined(USE_DOUBLE)
    const __m256d step = _mm256_set1_pd(c2_4);
    const __m256d sign = _mm256_set1_pd(-0.0);
    __m256d weights = _mm256_set_pd(1.0, c2, c2_2, c2_3);
    __m256d acc = _mm256_setzero_pd();
    __m256d vmax = _mm256_setzero_pd();
    while (k - offset >= 4) {
        k -= 4;
        const __m256d x = _mm256_loadu_pd(&asig[k]);
        const __m256d x2 = _mm256_mul_pd(x, x);
        const __m256d ax = _mm256_andnot_pd(sign, x);
        vmax = _mm256_max_pd(vmax, ax);
        acc = _mm256_add_pd(acc, _mm256_mul_pd(weights, x2));
        weights = _mm256_mul_pd(weights, step);
    }
    cs_double w[4];
    _mm256_storeu_pd(w, weights);
    const __m128d acc_lo = _mm256_castpd256_pd128(acc);
    const __m128d acc_hi = _mm256_extractf128_pd(acc, 1);
    const __m128d acc_sum = _mm_add_pd(acc_lo, acc_hi);
    sum = _mm_cvtsd_f64(
        _mm_add_sd(acc_sum, _mm_unpackhi_pd(acc_sum, acc_sum)));
    const __m128d max_lo = _mm256_castpd256_pd128(vmax);
    const __m128d max_hi = _mm256_extractf128_pd(vmax, 1);
    const __m128d max_pair = _mm_max_pd(max_lo, max_hi);
    maxabs = _mm_cvtsd_f64(
        _mm_max_sd(max_pair, _mm_unpackhi_pd(max_pair, max_pair)));
    decay = w[3];
    const uint32_t rem = k - offset;
    for (uint32_t j = 0; j < rem; j++) {
        const cs_double x = (cs_double)asig[k - 1 - j];
        const cs_double ax = fabs(x);
        if (ax > maxabs) maxabs = ax;
        sum += w[3 - j] * x * x;
    }
    for (uint32_t j = 0; j < rem; j++)
        decay *= c2;
#else
    cs_double w[4] = { c2_3, c2_2, c2, 1.0 };
    const cs_double step = c2_4;
    while (k - offset >= 4) {
        k -= 4;
        const cs_double x0 = (cs_double)asig[k];
        const cs_double x1 = (cs_double)asig[k + 1];
        const cs_double x2 = (cs_double)asig[k + 2];
        const cs_double x3 = (cs_double)asig[k + 3];
        cs_double ax = fabs(x0); if (ax > maxabs) maxabs = ax;
        ax = fabs(x1); if (ax > maxabs) maxabs = ax;
        ax = fabs(x2); if (ax > maxabs) maxabs = ax;
        ax = fabs(x3); if (ax > maxabs) maxabs = ax;
        sum += w[0] * x0 * x0 + w[1] * x1 * x1 +
               w[2] * x2 * x2 + w[3] * x3 * x3;
        w[0] *= step; w[1] *= step; w[2] *= step; w[3] *= step;
    }
    decay = w[3];
    const uint32_t rem = k - offset;
    for (uint32_t j = 0; j < rem; j++) {
        const cs_double x = (cs_double)asig[k - 1 - j];
        const cs_double ax = fabs(x);
        if (ax > maxabs) maxabs = ax;
        sum += w[3 - j] * x * x;
    }
    for (uint32_t j = 0; j < rem; j++)
        decay *= c2;
#endif

    const cs_double next_energy = old_energy * decay + c1 * sum;
    if (UNLIKELY((maxabs > 0.0 && maxabs < VUDB_FAST_INPUT_MIN) ||
                 maxabs > VUDB_FAST_INPUT_MAX ||
                 !isfinite(next_energy) || next_energy < 0.0)) {
        p->fast_energy = old_energy;
        vudb_fast_to_rms(p);
        vudb_update_rms_full(p);
        return;
    }
    p->fast_energy = next_energy < VUDB_FAST_ENERGY_FLOOR ? 0.0 : next_energy;
    p->rms_out = (cs_float)sqrt(p->fast_energy);
}
#else
static void vudb_update_rms(VUDB *p) {
    vudb_update_rms_full(p);
}
#endif


static int32_t vudb_init(CSOUND *csound, VUDB *p) {
    IGN(csound);
    cs_float ihp = *p->ihp;
    if (ihp == FL(0.0))
        ihp = FL(10.0);
    const cs_double omega = (cs_double)ihp *
        (2.0 * (cs_double)p->h.insdshead->pidsr);
    vudb_rms_coefficients(omega, &p->coefficients);
    memset(&p->energy, 0, sizeof(p->energy));
    p->fast_energy = 0.0;
#ifndef USE_FLOAT
    p->fast_mode = 1;
#else
    p->fast_mode = 0;
#endif

    p->lagu = -1;
    p->lagd = -1;
    p->y1 = FL(0.0);
    CS_SMOOTH_INIT(p->up, FL(0.0));
    p->down = p->up;
    CS_SMOOTH_RESET(p);
    p->started = 0;
    p->sr = CS_EKR;
    return OK;
}


static int32_t vudb_perf(CSOUND *csound, VUDB *p) {
    cs_float kup = *p->kup;
    cs_float kdown = *p->kdown;

    if (UNLIKELY(!(kup == FL(-1.0) || kup >= FL(0.0)) ||
                 !(kdown == FL(-1.0) || kdown >= FL(0.0)))) {
        return PERFERR("vudb: kup and kdown must be -1 or non-negative\n");
    }
    if (kup >= FL(0.0) && kdown < FL(0.0)) {
        kdown = kup * FL(10.0);
    } else if (kup < FL(0.0) && kdown < FL(0.0)) {
        kup = FL(0.05);
        kdown = kup * FL(10.0);
    } else if (kup < FL(0.0) && kdown >= FL(0.0)) {
        kup = kdown / FL(10.0);
    }
    if (kup == FL(0.0))
        kup = FL(0.01);
    if (kdown == FL(0.0))
        kdown = kup * FL(10.0);

    vudb_update_rms(p);
    cs_float amp = p->rms_out + FL(1e-12);
    cs_float y0 = (cs_float)(LOG(FABS(amp)) / LOG10D20);
    cs_double y1;

    if (UNLIKELY(!isfinite(y0))) {
        return PERFERRF("Non-finite value detected: %f\n", y0);
    }

    if (LIKELY(p->started))
        y1 = p->y1;
    else {
        p->started = 1;
        y1 = y0;
    }

    if (kup != p->lagu || kdown != p->lagd) {
        LAG_COEFFICIENT(p->up, kup, p->sr);
        p->lagu = kup;
        LAG_COEFFICIENT(p->down, kdown, p->sr);
        p->lagd = kdown;
    }
    const CS_SMOOTH_COEFF coeff = y0 > y1 ? p->up : p->down;
    CS_SMOOTH_ADVANCE(y1, p->correction, y0, coeff);
    p->y1 = y1;
    *p->out = (cs_float)y1;
    return OK;
}


/* ------------------ Trig -------------------------

   Returns 1 for a given duration whenever signal crosses from
     non-positive to positive

   kout    trig kin, kduration
   aout    trig ain, kduration

*/

typedef struct {
    OPDS h;
    cs_float *out, *in, *dur;
    cs_float  level, prevtrig;
    long counter;
} Trig;

static int
trig_a(CSOUND *csound, Trig *p) {

    SAMPLE_ACCURATE

    cs_float* restrict in = p->in;
    cs_float dur = *p->dur;
    cs_float sr = CS_ESR;
    cs_float prevtrig = p->prevtrig;
    cs_float level = p->level;
    unsigned long counter = p->counter;

    for(n=offset; n<nsmps; n++) {
        cs_float curtrig = in[n];
        cs_float zout;
        if (counter > 0 && --counter > 0) {
            zout = level;
        } else {
            // hold is inactive or expires on this sample: a rising
            // edge starts a new hold
            if (curtrig > FL(0.0) && prevtrig <= FL(0.0)) {
                counter = (long)(dur * sr + FL(0.5));
                if (counter < 1) counter = 1;
                level = curtrig;
                zout = level;
            } else {
                zout = FL(0.0);
            }
        }
        prevtrig = curtrig;
        out[n]   = zout;
    }
    p->prevtrig = prevtrig;
    p->counter  = counter;
    p->level    = level;
    return OK;
}

static int
trig_k(CSOUND *csound, Trig *p) {
    cs_float curtrig = *p->in;
    cs_float dur = *p->dur;
    cs_float kr = CS_EKR;
    cs_float prevtrig = p->prevtrig;
    cs_float level = p->level;
    uint64_t counter = p->counter;
    if (counter > 0 && --counter > 0) {
        *p->out = level;
    } else {
        // same as in the audio variant, hold is either inactive or 
        // expires now, so start new hold
        if (curtrig > FL(0.0) && prevtrig <= FL(0.0)) {
            counter = (int64_t)(dur * kr + FL(0.5));
            if (counter < 1)
                counter = 1;
            level = curtrig;
            *p->out = level;
        } else {
            *p->out = FL(0.0);
        }
    }
    p->prevtrig = curtrig;
    p->counter = counter;
    p->level = level;
    return OK;
}

static int32_t trig_init(CSOUND *csound, Trig *p) {
    IGN(csound);
    p->counter = 0;
    p->prevtrig = FL(0.0);
    p->level = FL(0.0);
    /* Set the initial output without consuming the first performance trigger. */
    *p->out = *p->in > FL(0.0) ? *p->in : FL(0.0);
    return OK;
}


/*
   Phasor

   kindex   sc_phasor  ktrig, krate, kstart, kend, kresetPos=kstart
   aindex   sc_phasor  ktrig, krate, kstart, kend, kresetPos=kstart
   aindex   sc_phasor  atrig, krate, kstart, kend, kresetPos=kstart
   aindex   sc_phasor  atrig, arate, kstart, kend, kresetPos=kstart

   Phasor is a linear ramp between start and end values. When its trigger
   input crosses from non-positive to positive, Phasor's output will jump
   to its reset position. Upon reaching the end of its ramp Phasor will wrap
   back to its start.

   NOTE: N.B. Since end is defined as the wrap point, its value is never
   actually output.

   NOTE: If one wants Phasor to output a signal with frequency freq
   oscillating between start and end, then the rate should be
   (end - start) * freq / sr where sr is the sampling rate.

   Phasor is commonly used as an index control.

   aindex phasor atrig, xrate, kstart, kend, kresetPos=kstart
   kindex phasor ktrig, krate, kstart, kend, kresetPos=kstart

   trig:     When triggered, jump to resetPos (defaults to start).
   rate:     The amount of change per sample, i.e at a rate of 1 the value
             of each sample will be 1 greater than the preceding sample.
   start:    Start point of the ramp.
   end:      End point of the ramp.
   resetPos: The value to jump to upon receiving a trigger.

*/

typedef struct {
    OPDS h;
    cs_float *out, *trig, *rate, *start, *end, *resetPos;
    cs_float level, previn, prevrate;
    int32_t started;
} Phasor;

static int32_t phasor_init(CSOUND *csound, Phasor *p) {
    IGN(csound);
    p->previn = 0;
    /* No sample interval precedes the first active sample. */
    p->prevrate = 0;
    p->level = 0;
    p->started = 0;
    if (p->INOCOUNT < 5)
        p->resetPos = p->start;
    return OK;
}

static int32_t
phasor_a_aa(CSOUND *csound, Phasor *p) {
    IGN(csound);

    SAMPLE_ACCURATE

    if (UNLIKELY(offset >= nsmps))
        return OK;

    cs_float* restrict in = p->trig;
    const cs_float *rate = p->rate;
    const cs_float start = *p->start;
    const cs_float end = *p->end;
    const cs_float resetPos = *p->resetPos;
    cs_float previn = p->previn;
    cs_float prevrate = p->prevrate;
    cs_float level = p->started ? p->level : start;
    p->started = 1;
    const cs_float range = end - start;

    SC_WRAP_FAST(level, start, end, range);
    for(n=offset; n<nsmps; n++) {
        cs_float curin = in[n];
        cs_float zrate = rate[n];
        if (previn <= FL(0.0) && curin > FL(0.0)) {
            /* Fraction of the previous interval after the zero crossing. */
            cs_float frac = curin/(curin-previn);
            level = resetPos + frac * prevrate;
            SC_WRAP_FAST(level, start, end, range);
        }
        out[n] = level;
        level += zrate;
        SC_WRAP_FAST(level, start, end, range);
        previn = curin;
        prevrate = zrate;
    }
    p->previn = previn;
    p->prevrate = prevrate;
    p->level  = level;
    return OK;
}

static int32_t
phasor_a_ak(CSOUND *csound, Phasor *p) {
    IGN(csound);

    SAMPLE_ACCURATE

    if (UNLIKELY(offset >= nsmps))
        return OK;

    cs_float* restrict in = p->trig;
    cs_float rate = *p->rate;
    cs_float start = *p->start;
    cs_float end = *p->end;
    cs_float resetPos = *p->resetPos;
    cs_float previn = p->previn;
    cs_float prevrate = p->prevrate;
    cs_float level = p->started ? p->level : start;
    p->started = 1;
    const cs_float range = end - start;

    SC_WRAP_FAST(level, start, end, range);
    for(n=offset; n<nsmps; n++) {
        cs_float curin = in[n];
        if (previn <= FL(0.0) && curin > FL(0.0)) {
            /* Fraction of the previous interval after the zero crossing. */
            cs_float frac = curin/(curin-previn);
            level = resetPos + frac * prevrate;
            SC_WRAP_FAST(level, start, end, range);
        }
        out[n] = level;
        level += rate;
        SC_WRAP_FAST(level, start, end, range);
        previn = curin;
        prevrate = rate;
    }
    p->previn = previn;
    p->prevrate = prevrate;
    p->level = level;
    return OK;
}

static int32_t
phasor_a_kk(CSOUND *csound, Phasor *p) {
    IGN(csound);

    SAMPLE_ACCURATE

    if (UNLIKELY(offset >= nsmps))
        return OK;

    cs_float curin    = *p->trig;
    cs_float rate     = *p->rate;
    cs_float start    = *p->start;
    cs_float end      = *p->end;
    cs_float resetPos = *p->resetPos;
    cs_float previn   = p->previn;
    cs_float level    = p->started ? p->level : start;
    p->started = 1;
    int32_t trig = (previn <= FL(0.0)) && (curin > FL(0.0));
    if (trig)
        level = resetPos;

    const cs_float range = end - start;

    SC_WRAP_FAST(level, start, end, range);
    for(n=offset; n<nsmps; n++) {
        out[n] = level;
        level += rate;
        SC_WRAP_FAST(level, start, end, range);
    }
    p->previn = curin;
    p->level  = level;
    return OK;
}

static int
phasor_k_kk(CSOUND *csound, Phasor *p) {
    IGN(csound);
    cs_float curin    = *p->trig;
    cs_float rate     = *p->rate;
    cs_float start    = *p->start;
    cs_float end      = *p->end;
    cs_float resetPos = *p->resetPos;
    cs_float previn   = p->previn;
    cs_float level    = p->started ? p->level : start;
    p->started = 1;

    if (UNLIKELY(previn <= FL(0.0) && curin > FL(0.0))) {
        level = resetPos;
    }
    level = sc_wrap(level, start, end);
    *p->out = level;
    level += rate;
    p->previn = curin;
    p->level = level;
    return OK;
}

#define S(x)    sizeof(x)

static OENTRY scugens_localops[] = {
    CSOUND_DEPRECATED_OPCODE("sc_lag", "lag", ALIAS, "Renamed alias; maintain the shared implementation through its supported name.")
    {"sc_lag",    S(LAG0),   0,  "k", "kk",
     (SUBR)lag0_init_no_initial_value, (SUBR)lag0k_next, NULL, NULL, 2},
    CSOUND_DEPRECATED_OPCODE("sclag", "lag", ALIAS, "Deprecated alias documented in the manual; use the supported name.")
    {"sclag",    S(LAG0),   _QQ,  "k", "kk",
     (SUBR)lag0_init_no_initial_value, (SUBR)lag0k_next}, /* alias */
    {"lag",    S(LAG0),   0,  "k", "kk",
     (SUBR)lag0_init_no_initial_value, (SUBR)lag0k_next},

    {"sc_lag",    S(LAG0),   0,  "k", "kki",
     (SUBR)lag0_init_initial_value, (SUBR)lag0k_next, NULL, NULL, 2},
    {"sclag",    S(LAG0),   _QQ,  "k", "kki",
     (SUBR)lag0_init_initial_value, (SUBR)lag0k_next}, /* alias */
    {"lag",    S(LAG0),   0,  "k", "kki",
     (SUBR)lag0_init_initial_value, (SUBR)lag0k_next},

    {"sc_lag",    S(LAG0),    0,  "a", "aki",
     (SUBR)laga_init_initial_value, (SUBR)laga_next, NULL, NULL, 2},
    {"sclag",    S(LAG0),    _QQ,  "a", "aki",
     (SUBR)laga_init_initial_value, (SUBR)laga_next}, /* alias*/
    {"lag",    S(LAG0),    0,  "a", "aki",
     (SUBR)laga_init_initial_value, (SUBR)laga_next},

    {"sc_lag",    S(LAG0),    0,  "a", "ak",
     (SUBR)laga_init_no_initial_value, (SUBR)laga_next, NULL, NULL, 2},
    {"sclag",    S(LAG0),    _QQ,  "a", "ak",
     (SUBR)laga_init_no_initial_value, (SUBR)laga_next}, /* alias */
    {"lag",    S(LAG0),    0,  "a", "ak",
     (SUBR)laga_init_no_initial_value, (SUBR)laga_next},

    CSOUND_DEPRECATED_OPCODE("sc_lagud", "lagud", ALIAS, "Renamed alias; maintain the shared implementation through its supported name.")
    {"sc_lagud",  S(LagUD),  0,  "k", "kkki",
     (SUBR)lagud_init_initial_value, (SUBR)lagud_k, NULL, NULL, 2 },
    CSOUND_DEPRECATED_OPCODE("sclagud", "lagud", ALIAS, "Deprecated alias documented in the manual; use the supported name.")
    {"sclagud",  S(LagUD),  _QQ,  "k", "kkki",
     (SUBR)lagud_init_initial_value, (SUBR)lagud_k }, /* alias */
    {"lagud",  S(LagUD),  0,  "k", "kkki",
     (SUBR)lagud_init_initial_value, (SUBR)lagud_k },

    {"sc_lagud",  S(LagUD),  0,  "a", "akki",
     (SUBR)lagud_init_initial_value, (SUBR)lagud_a, NULL, NULL, 2 },
    {"sclagud",  S(LagUD),  _QQ,  "a", "akki",
     (SUBR)lagud_init_initial_value, (SUBR)lagud_a }, /* alias */
    {"lagud",  S(LagUD),  0,  "a", "akki",
     (SUBR)lagud_init_initial_value, (SUBR)lagud_a },

    {"sc_lagud",  S(LagUD),  0,  "k", "kkk",
     (SUBR)lagud_init_no_initial_value, (SUBR)lagud_k, NULL, NULL, 2 },
    {"sclagud",  S(LagUD),  _QQ,  "k", "kkk",
     (SUBR)lagud_init_no_initial_value, (SUBR)lagud_k }, /* alias */
    {"lagud",  S(LagUD),  0,  "k", "kkk",
     (SUBR)lagud_init_no_initial_value, (SUBR)lagud_k },

    {"sc_lagud",  S(LagUD),  0,  "a", "akk",
     (SUBR)lagud_init_no_initial_value, (SUBR)lagud_a, NULL, NULL, 2 },
    {"sclagud",  S(LagUD),  _QQ,  "a", "akk",
     (SUBR)lagud_init_no_initial_value, (SUBR)lagud_a }, /* alias */
    {"lagud",  S(LagUD),  0,  "a", "akk",
     (SUBR)lagud_init_no_initial_value, (SUBR)lagud_a },


    CSOUND_DEPRECATED_OPCODE("sc_trig", "trighold", ALIAS, "Renamed alias; maintain the shared implementation through its supported name.")
    {"sc_trig",   S(Trig),   0,  "k", "kk",    (SUBR)trig_init, (SUBR)trig_k, NULL, NULL, 2 },
    CSOUND_DEPRECATED_OPCODE("sctrig", "trighold", ALIAS, "Deprecated alias documented in the manual; use the supported name.")
    {"sctrig",   S(Trig),   _QQ,  "k", "kk",    (SUBR)trig_init, (SUBR)trig_k }, /* alias */
    {"trighold",   S(Trig),   0,  "k", "kk",    (SUBR)trig_init, (SUBR)trig_k },

    {"sc_trig",   S(Trig),   0,  "a", "ak",    (SUBR)trig_init, (SUBR)trig_a, NULL, NULL, 2 },
    {"sctrig",   S(Trig),   _QQ,  "a", "ak",    (SUBR)trig_init, (SUBR)trig_a }, /* alias */
    {"trighold",   S(Trig),   0,  "a", "ak",    (SUBR)trig_init, (SUBR)trig_a },

    CSOUND_DEPRECATED_OPCODE("sc_phasor", "trigphasor", ALIAS, "Renamed alias; maintain the shared implementation through its supported name.")
    {"sc_phasor", S(Phasor), 0,  "k", "kkkkO",
     (SUBR)phasor_init, (SUBR)phasor_k_kk, NULL, NULL, 2},
    CSOUND_DEPRECATED_OPCODE("scphasor", "trigphasor", ALIAS, "Deprecated alias documented in the manual; use the supported name.")
    {"scphasor", S(Phasor), _QQ,  "k", "kkkkO",
     (SUBR)phasor_init, (SUBR)phasor_k_kk }, /* alias */
    {"trigphasor", S(Phasor), 0,  "k", "kkkkO",
     (SUBR)phasor_init, (SUBR)phasor_k_kk },

    {"sc_phasor", S(Phasor), 0,  "a", "akkkO",
     (SUBR)phasor_init, (SUBR)phasor_a_ak, NULL, NULL, 2 },
    {"scphasor", S(Phasor), _QQ,  "a", "akkkO",
     (SUBR)phasor_init, (SUBR)phasor_a_ak }, /* alias */
    {"trigphasor", S(Phasor), 0,  "a", "akkkO",
     (SUBR)phasor_init, (SUBR)phasor_a_ak },

    {"sc_phasor", S(Phasor), 0,  "a", "aakkO",
     (SUBR)phasor_init, (SUBR)phasor_a_aa, NULL, NULL, 2 },
    {"scphasor", S(Phasor), _QQ,  "a", "aakkO",
     (SUBR)phasor_init, (SUBR)phasor_a_aa }, /* alias */
    {"trigphasor", S(Phasor), 0,  "a", "aakkO",
     (SUBR)phasor_init, (SUBR)phasor_a_aa },

    {"sc_phasor", S(Phasor), 0,  "a", "kkkkO",
     (SUBR)phasor_init, (SUBR)phasor_a_kk, NULL, NULL, 2 },
    {"scphasor", S(Phasor), _QQ,  "a", "kkkkO",
     (SUBR)phasor_init, (SUBR)phasor_a_kk }, /* alias */

    {"trigphasor", S(Phasor), 0,  "a", "kkkkO",
     (SUBR)phasor_init, (SUBR)phasor_a_kk },

    {"vudb", S(VUDB), 0, "k", "aJJo",
     (SUBR)vudb_init, (SUBR)vudb_perf }
};

LINKAGE_BUILTIN(scugens_localops)
