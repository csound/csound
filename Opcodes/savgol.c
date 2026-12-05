/*
    savgol.c:

    Copyright (C) 2026 Pasquale Mainolfi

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

/*
    Savitzky-Golay filter. See savgol.h for the opcode interface.

    Fitting a degree-o polynomial to the w samples of a window, in the
    least-squares sense, means solving A * p = y for the coefficient vector
    p, where y holds the samples and A is the Vandermonde design matrix

        A[i][j] = (i - centre)^j,   i in [0, w),  j in [0, o],

    with the abscissae centred so that evaluating the fit at the middle of
    the window is just reading p back. The least-squares solution is
    p = C * y with C the pseudo-inverse of A, an (o + 1) by w matrix that
    depends only on w and o, never on the samples. So the fit costs one dot
    product per output: row d of C convolved with the window yields p[d],
    and the d-th derivative of the fit at the centre is d! * p[d] / delta^d.
    calculate_savgol_coeffs() builds the derivative weights once at init
    time and get_coeffs() folds in 1 / delta^d for the single row the perf
    pass needs.

    C is never formed from the normal equations: A^T A squares the already
    exponential conditioning of the Vandermonde matrix, and in double
    precision it returns a wrong kernel from about w = 21, o = 20 on. The
    abscissae are scaled to [-1, 1] instead, and Arnoldi iteration (Gram-
    Schmidt run twice, as in Brubeck, Nakatsukasa and Trefethen,
    "Vandermonde with Arnoldi", SIAM Review 63, 2021) builds polynomials
    q_0 .. q_o orthonormal over the window. The fit is then the projection
    sum_k (q_k . y) q_k, and its derivatives at the centre follow from the
    recurrence that defines q_k, differentiated. Every accepted order comes
    out within a few ulps of the exact coefficients.

    At perf time both variants use a direct convolution. Full-float builds
    split the weights at init time and keep the derivative's power-of-two
    scale separate. They sum ordinary windows with float compensation and
    use integer bins when the dot product needs more range or precision.
    The variants differ in how the history is kept: a-rate keeps the w - 1 carried
    samples immediately ahead of the current block so the window is
    contiguous for every sample in it, while the k-rate variant, producing
    one sample per call, uses a ring of w samples instead. Either way the
    oldest sample comes first, matching the order of the coefficients.
*/


#include "Opcodes/savgol.h"
#include "arrays.h"
#include "coreDefs.h"
#include "csound.h"
#include "sysdep.h"
#include <csdl.h>
#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>


static cs_float64 dot(const cs_float64 *a, const cs_float64 *b, uint32_t n) {
    cs_float64 sum = 0.0;
    for (uint32_t i = 0; i < n; i++) {
        sum += a[i] * b[i];
    }

    return sum;
}

/* Fills sg->coeffs (ncoef * winsize doubles, allocated by the caller): row d
   holds the weights giving the d-th derivative of the least-squares fit at
   the centre of the window, for a sample spacing of 1. NOTOK if the basis
   breaks down, which distinct abscissae rule out unless arithmetic fails. */
static int32_t calculate_savgol_coeffs(CSOUND *csound, SAVGOL_BUFFER *sg, uint32_t winsize, uint32_t ncoef) {
    cs_float64 half = (cs_float64) (winsize - 1U) * 0.5;
    cs_float64 *t = (cs_float64 *) csound->Calloc(csound, sizeof(cs_float64) * (size_t) winsize);
    cs_float64 *q = (cs_float64 *) csound->Calloc(csound, sizeof(cs_float64) * (size_t) ncoef * winsize);
    cs_float64 *h = (cs_float64 *) csound->Calloc(csound, sizeof(cs_float64) * (size_t) ncoef * ncoef);
    cs_float64 *deriv = (cs_float64 *) csound->Calloc(csound, sizeof(cs_float64) * (size_t) ncoef * ncoef);
    int32_t res = OK;

    for (uint32_t i = 0; i < winsize; i++) {
        t[i] = ((cs_float64) i - half) / half;
        q[i] = 1.0 / sqrt((cs_float64) winsize);
    }

    /* Arnoldi: q_k = (t * q_{k-1} - sum_j h[j][k] q_j) / h[k][k], with the
       Gram-Schmidt pass run twice so that the columns stay orthonormal to
       working precision at any order. */
    for (uint32_t k = 1; k < ncoef && res == OK; k++) {
        cs_float64 *qk = q + (size_t) k * winsize;
        const cs_float64 *prev = qk - winsize;

        for (uint32_t i = 0; i < winsize; i++) {
            qk[i] = t[i] * prev[i];
        }

        for (int32_t pass = 0; pass < 2; pass++) {
            for (uint32_t j = 0; j < k; j++) {
                const cs_float64 *qj = q + (size_t) j * winsize;
                cs_float64 c = dot(qj, qk, winsize);
                h[j * ncoef + k] += c;
                for (uint32_t i = 0; i < winsize; i++) {
                    qk[i] -= c * qj[i];
                }
            }
        }

        cs_float64 norm = sqrt(dot(qk, qk, winsize));
        if (UNLIKELY(!(norm > 0.0) || !isfinite(norm))) {
            res = NOTOK;
            break;
        }

        h[k * ncoef + k] = norm;
        for (uint32_t i = 0; i < winsize; i++) {
            qk[i] /= norm;
        }
    }

    if (res == OK) {
        /* deriv[d][k] is the d-th derivative of q_k at t = 0, from the same
           recurrence differentiated d times; q_k has degree k, so the higher
           derivatives stay zero. */
        deriv[0] = 1.0 / sqrt((cs_float64) winsize);
        for (uint32_t k = 1; k < ncoef; k++) {
            cs_float64 hkk = h[k * ncoef + k];
            for (uint32_t d = 0; d <= k; d++) {
                cs_float64 sum = d > 0 ? (cs_float64) d * deriv[(d - 1) * ncoef + k - 1] : 0.0;
                for (uint32_t j = 0; j < k; j++) {
                    sum -= h[j * ncoef + k] * deriv[d * ncoef + j];
                }
                deriv[d * ncoef + k] = sum / hkk;
            }
        }

        /* The fit is sum_k (q_k . y) q_k, so its d-th derivative at the
           centre weights sample i by sum_k deriv[d][k] q_k[i]; 1 / half^d
           converts from t back to samples. */
        cs_float64 scale = 1.0;
        for (uint32_t d = 0; d < ncoef && res == OK; d++) {
            cs_float64 *row = sg->coeffs + (size_t) d * winsize;
            for (uint32_t i = 0; i < winsize; i++) {
                cs_float64 sum = 0.0;
                for (uint32_t k = d; k < ncoef; k++) {
                    sum += deriv[d * ncoef + k] * q[(size_t) k * winsize + i];
                }
                row[i] = sum * scale;
                if (UNLIKELY(!isfinite(row[i]))) {
                    res = NOTOK;
                }
            }
            scale /= half;
        }
    }

    csound->Free(csound, t);
    csound->Free(csound, q);
    csound->Free(csound, h);
    csound->Free(csound, deriv);

    sg->nrows = ncoef;
    sg->ncols = winsize;
    return res;
}

/* Row deriv of the coefficient matrix, scaled by 1 / delta^deriv so that the
   convolution yields the deriv-th derivative per unit of delta. */
static void get_coeffs(const SAVGOL_BUFFER *sg, cs_float64 *coeffs_buffer, uint32_t deriv, cs_float64 delta) {
    cs_float64 scale = 1.0 / pow(delta, (cs_float64) deriv);
    const cs_float64 *row = sg->coeffs + (size_t) deriv * sg->ncols;
    for (uint32_t i = 0; i < sg->ncols; i++) {
        coeffs_buffer[i] = row[i] * scale;
    }
}

#ifdef USE_FLOAT
#if defined(__GNUC__) || defined(__clang__)
#define SAVGOL_FMA __builtin_fmaf
#else
#define SAVGOL_FMA fmaf
#endif

typedef struct {
    cs_float hi, lo;
    uint32_t fraction_lo, fraction_hi; /* sign in the high word */
    int32_t exponent;
} SAVGOL_TAP;

typedef union {
    uint32_t bits;
    cs_float value;
} SAVGOL_SAMPLE;

/* Keep the exponent of delta^-deriv separate. The kernel can then contain
   taps outside binary32's range even when the filtered signal fits. */
static void savgol_prepare_taps(CSOUND *csound, SAVGOL *p,
                                const cs_float64 *row, uint32_t count,
                                uint32_t deriv, cs_float delta) {
    cs_float64 scale = 1.0;
    int32_t guard = 2;
    int32_t kernel_exponent = -1074;
    p->invalid_scale = deriv > 0 && isnan(delta);
    p->scale_exponent = 0;
    if (deriv > 0 && isfinite(delta)) {
        int step_exponent;
        const cs_float64 step = frexp((cs_float64) delta, &step_exponent);
        for (uint32_t d = 0; d < deriv; d++) {
            int adjust;
            scale = frexp(scale / step, &adjust);
            p->scale_exponent += (int64_t) adjust - step_exponent;
        }
    } else if (deriv > 0) {
        scale = 0.0;
    }

    csound->AuxAlloc(csound, sizeof(SAVGOL_TAP) * (size_t) count, &p->coeffs);
    SAVGOL_TAP *taps = (SAVGOL_TAP *) p->coeffs.auxp;
    for (uint32_t i = 0; i < count; i++) {
        int e, adjust;
        const cs_float64 fraction = frexp(row[i], &e) * scale;
        const cs_float64 normalized = frexp(fraction, &adjust);
        const uint64_t bits = (uint64_t) (fabs(normalized) * 0x1p53);
        e += adjust;
        taps[i].fraction_lo = (uint32_t) bits;
        taps[i].fraction_hi = (uint32_t) (bits >> 32) |
                             (normalized < 0 ? UINT32_C(0x80000000) : 0);
        taps[i].exponent = e - 53;
        if (bits != 0 && e > kernel_exponent) kernel_exponent = e;
    }

    /* A finite input cannot overflow the dot product at this scale. */
    for (uint32_t n = count - 1; n > 0; n >>= 1) guard++;
    kernel_exponent += guard;
    for (uint32_t i = 0; i < count; i++) {
        const SAVGOL_TAP *tap = &taps[i];
        const uint64_t bits = ((uint64_t) (tap->fraction_hi & 0x7fffffffu) << 32)
                              | tap->fraction_lo;
        cs_float64 value = scalbn((cs_float64) bits, tap->exponent - kernel_exponent);
        if (tap->fraction_hi >> 31) value = -value;
        taps[i].hi = (cs_float) value;
        taps[i].lo = (cs_float) (value - (cs_float64) taps[i].hi);
    }
    p->kernel_exponent = kernel_exponent;
    const int64_t exponent = p->scale_exponent + kernel_exponent;
    p->fast_scale = exponent >= -126 && exponent <= 127
                    ? scalbnf(1, (int32_t) exponent) : 0;
    p->fast_minimum = scalbnf(FLT_MIN, guard + 24);
}

/* Rare windows may contain terms at both ends of binary32's range. A
   single rescaling of the samples could discard the term that survives
   cancellation. Accumulate exact products in radix-2^32 bins and round
   only after applying the derivative exponent. The bins cover the exponent
   range of the init-time kernel times binary32, with room for INT32_MAX
   products. */
enum { SAVGOL_BIN_BASE = -1280, SAVGOL_BINS = 80 };

static void savgol_add_product(int64_t *bins, const SAVGOL_TAP *tap,
                               cs_float sample, cs_float *special) {
    const SAVGOL_SAMPLE value = { .value = sample };
    const uint32_t bits = value.bits;
    const uint32_t exponent = (bits >> 23) & 255u;
    const uint32_t fraction = bits & 0x7fffffu;
    const uint32_t tap_hi = tap->fraction_hi & 0x7fffffffu;
    const uint32_t negative = (bits ^ tap->fraction_hi) >> 31;
    if (UNLIKELY(exponent == 255u)) {
        if (fraction || !(tap_hi | tap->fraction_lo)) *special = NAN;
        else *special += negative ? -INFINITY : INFINITY;
        return;
    }
    if (!(exponent | fraction) || !(tap_hi | tap->fraction_lo)) return;

    const uint32_t significand = exponent ? fraction | 0x800000u : fraction;
    const int32_t position = (exponent ? (int32_t) exponent - 150 : -149)
                             + tap->exponent - SAVGOL_BIN_BASE;
    const int32_t shift = position % 32;
    int64_t *bin = bins + position / 32;
    const uint64_t low = (uint64_t) tap->fraction_lo * significand;
    const uint64_t high = (uint64_t) tap_hi * significand + (low >> 32);
    uint64_t word = (uint64_t) (uint32_t) low << shift;
#define SAVGOL_ADD_DIGIT(digit) \
    (*bin++ += negative ? -(int64_t) (uint32_t) (digit) : (uint32_t) (digit))
    SAVGOL_ADD_DIGIT(word);
    word = ((uint64_t) (uint32_t) high << shift) | (word >> 32);
    SAVGOL_ADD_DIGIT(word);
    word = ((high >> 32) << shift) | (word >> 32);
    SAVGOL_ADD_DIGIT(word);
    SAVGOL_ADD_DIGIT(word >> 32);
#undef SAVGOL_ADD_DIGIT
}

static cs_float savgol_round_bins(int64_t *bins, int64_t scale_exponent) {
    /* A bin holds at most INT32_MAX unsigned 32-bit digits. The sign
       extension comes from the same radix carry as the lower digits. */
    int32_t first = 0;
    while (first < SAVGOL_BINS && bins[first] == 0) first++;
    if (first == SAVGOL_BINS) return 0;
    int32_t last = SAVGOL_BINS - 1;
    while (bins[last - 1] == 0 && last > first + 1) last--;
    for (int32_t i = first; i < last; i++) {
        bins[i + 1] += bins[i] >> 32;
        bins[i] = (uint32_t) bins[i];
    }
    const uint32_t sign = bins[last] < 0 ? 0x80000000u : 0;
    if (sign) {
        uint64_t carry = 1;
        for (int32_t i = first; i <= last; i++) {
            carry += ~(uint32_t) bins[i];
            bins[i] = (uint32_t) carry;
            carry >>= 32;
        }
    }
    int32_t i = last;
    while (i > first && bins[i] == 0) i--;
    const uint32_t top = (uint32_t) bins[i];
    if (!top) return 0;
    int32_t bit = 31;
    while (!(top >> bit)) bit--;

    const int64_t exponent = scale_exponent + SAVGOL_BIN_BASE + i * 32 + bit;
    uint32_t bits = sign;
    if (exponent > 127) {
        bits |= 0x7f800000u;
    } else if (exponent >= -150) {
        const int32_t count = exponent >= -126 ? 24 : (int32_t) exponent + 150;
        const int32_t index = i * 32 + bit - count;
        /* Read the top significand bits and the rounding bit together. */
        const int32_t digit = index / 32;
        const int32_t shift = index % 32;
        uint64_t word = (uint32_t) bins[digit];
        if (digit < last) word |= (uint64_t) bins[digit + 1] << 32;
        uint32_t mantissa = (uint32_t) (word >> (shift + 1));
        if ((word >> shift) & 1u) {
            int32_t sticky = (word & ((UINT64_C(1) << shift) - 1)) != 0;
            for (int32_t j = first; j < digit && !sticky; j++) sticky = bins[j] != 0;
            mantissa += sticky || (mantissa & 1u);
        }
        /* The leading bit also handles a carry into the next exponent. */
        if (exponent >= -126) bits |= (uint32_t) (exponent + 126) << 23;
        bits += mantissa;
    }
    const SAVGOL_SAMPLE result = { .bits = bits };
    return result.value;
}

static cs_float savgol_wide_dot(const SAVGOL *p, const cs_float *samples,
                               const cs_float *tail, uint32_t count) {
    const SAVGOL_TAP *taps = (const SAVGOL_TAP *) p->coeffs.auxp;
    int64_t bins[SAVGOL_BINS] = {0};
    cs_float special = 0;
    for (uint32_t i = 0; i < count; i++) {
        savgol_add_product(bins, &taps[i], samples[i], &special);
    }
    for (uint32_t i = count; i < p->winsize_i; i++) {
        savgol_add_product(bins, &taps[i], tail[i - count], &special);
    }
    if (!isfinite(special)) return special;
    return savgol_round_bins(bins, p->scale_exponent);
}

/* Use the integer evaluation on bare-metal targets without a fast fused
   float multiply-add. The C library may widen to implement fmaf there. */
#if !defined(BARE_METAL) || defined(FP_FAST_FMAF)

/* Keep the error-free transforms intact under the project's fast-math flags. */
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("no-associative-math", "fp-contract=off")))
#endif
static cs_float savgol_float_dot(const SAVGOL *p, const cs_float *samples,
                                const cs_float *tail, uint32_t count) {
#if defined(__clang__)
#pragma clang fp reassociate(off) contract(off)
#endif
    const SAVGOL_TAP *taps = (const SAVGOL_TAP *) p->coeffs.auxp;
    cs_float sum = 0, error = 0, magnitude = 0;
    const cs_float *block = samples;
    uint32_t end = count;
    if (UNLIKELY(p->invalid_scale)) return NAN;
    for (uint32_t i = 0; ; ) {
        for (; i < end; i++, block++) {
            const cs_float x = *block;
            const cs_float product = taps[i].hi * x;
            const cs_float next = sum + product;
            const cs_float partial = next - sum;
            const cs_float remainder = (sum - (next - partial)) + (product - partial);
            error += remainder + SAVGOL_FMA(taps[i].hi, x, -product) + taps[i].lo * x;
            sum = next;
            magnitude += FABS(product);
        }
        if (i == p->winsize_i) break;
        block = tail;
        end = p->winsize_i;
    }
    const cs_float value = sum + error;
    const cs_float absolute = FABS(value);
    if (LIKELY(absolute >= p->fast_minimum &&
               absolute >= (cs_float) p->winsize_i * 0x1p-22f * magnitude)) {
        const int64_t exponent = p->scale_exponent + p->kernel_exponent;
        const cs_float scaled = p->fast_scale != 0 ? value * p->fast_scale
                                : exponent > -512 && exponent < 512
                                  ? scalbnf(value, (int32_t) exponent) : NAN;
        if (LIKELY(FABS(scaled) >= FLT_MIN && isfinite(scaled))) return scaled;
    }
    return savgol_wide_dot(p, samples, tail, count);
}
#else
#define savgol_float_dot savgol_wide_dot
#endif

/* Every positive derivative of a constant window is zero. Count equal
   inputs exactly so that even a one-bit change still enters the filter. */
static int32_t savgol_constant_window(SAVGOL *p, cs_float newest) {
    const SAVGOL_SAMPLE value = { .value = newest };
    const uint32_t bits = value.bits;
    if (bits != p->last_sample_bits) {
        p->last_sample_bits = bits;
        p->same_samples = 1;
    } else if (p->same_samples < p->winsize_i) {
        p->same_samples++;
    }
    return p->same_samples == p->winsize_i && (bits & 0x7f800000u) != 0x7f800000u;
}
#endif

static int32_t validate_params(CSOUND *csound, cs_float winsize_arg, cs_float order_arg, cs_float delta_arg, uint32_t *winsize, uint32_t *ncoef) {
    int32_t w = (int32_t) winsize_arg;
    int32_t o = (int32_t) order_arg;

    if (UNLIKELY(w < 3 || (w & 1) == 0)) {
        return csound->InitError(csound, "[savgol] winsize must be odd and at least 3\n");
    }

    if (UNLIKELY(o < 0 || o >= w)) {
        return csound->InitError(csound, "[savgol] order must be >= 0 and less than winsize\n");
    }

    if (UNLIKELY(delta_arg <= FL(0.0))) {
        return csound->InitError(csound, "[savgol] delta must be greater than 0\n");
    }

    *winsize = (uint32_t) w;
    *ncoef = (uint32_t) o + 1U;
    return OK;
}

/* Shared i-time work: validate, build the coefficient matrix and store the
   single scaled row the perf pass convolves with. Leaves the sample history
   to the caller, whose layout differs between the a- and k-rate variants. */
static int32_t savgol_setup(CSOUND *csound, SAVGOL *p) {
    uint32_t winsize, ncoef;
    int32_t res = validate_params(csound, *p->winsize, *p->order, *p->delta, &winsize, &ncoef);
    if (UNLIKELY(res != OK)) {
        return res;
    }

    int32_t deriv = (int32_t) *p->deriv;
    if (UNLIKELY(deriv < 0 || (uint32_t) deriv >= ncoef)) {
        return csound->InitError(csound, "[savgol] deriv must be >= 0 and <= order\n");
    }

    SAVGOL_BUFFER sg = { NULL, 0, 0 };
    sg.coeffs = (cs_float64 *) csound->Calloc(csound, sizeof(cs_float64) * (size_t) ncoef * winsize);

    if (UNLIKELY(calculate_savgol_coeffs(csound, &sg, winsize, ncoef) != OK)) {
        csound->Free(csound, sg.coeffs);
        return csound->InitError(csound, "[savgol] could not compute savgol coefficients\n");
    }

#ifdef USE_FLOAT
    savgol_prepare_taps(csound, p, sg.coeffs + (size_t) deriv * winsize, winsize,
                        (uint32_t) deriv, *p->delta);
    p->derivative = deriv > 0 && !p->invalid_scale;
    p->last_sample_bits = 0;
    p->same_samples = 0;
#else
    csound->AuxAlloc(csound, sizeof(cs_float64) * (size_t) winsize, &p->coeffs);
    get_coeffs(&sg, (cs_float64 *) p->coeffs.auxp, (uint32_t) deriv, (cs_float64) *p->delta);
#endif
    csound->Free(csound, sg.coeffs);

    p->winsize_i = winsize;
    return OK;
}

int32_t savgol_audio_init(CSOUND *csound, SAVGOL *p) {
    int32_t res = savgol_setup(csound, p);
    if (UNLIKELY(res != OK)) {
        return res;
    }

    csound->AuxAlloc(csound, sizeof(cs_float) * (size_t) ((p->winsize_i - 1U) + CS_KSMPS), &p->buffer_mem);
    p->buffer_ptr = (cs_float *) p->buffer_mem.auxp;

    return OK;
}

int32_t savgol_audio_perf(CSOUND *csound, SAVGOL *p) {
    (void) csound;

    cs_float *out = p->y;
#ifndef USE_FLOAT
    const cs_float64 *coeffs = (const cs_float64 *) p->coeffs.auxp;
#endif
    uint32_t winsize = p->winsize_i;
    uint32_t win_offset = winsize - 1U;

    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early = p->h.insdshead->ksmps_no_end;
    uint32_t nsmps = CS_KSMPS;
    const cs_float *in = p->signal;

    if (UNLIKELY(offset)) {
        memset(out, 0, sizeof(cs_float) * (size_t) offset);
    }

    if (UNLIKELY(early)) {
        nsmps -= early;
        memset(out + nsmps, 0, sizeof(cs_float) * (size_t) early);
    }

    if (UNLIKELY(offset)) {
        memset(p->buffer_ptr + win_offset, 0, sizeof(cs_float) * (size_t) offset);
#ifdef USE_FLOAT
        p->last_sample_bits = 0;
        p->same_samples = offset < winsize ? offset : winsize;
#endif
    }
    if (LIKELY(nsmps > offset)) {
        memcpy(p->buffer_ptr + win_offset + offset, in + offset,
               sizeof(cs_float) * (size_t) (nsmps - offset));
    }

    /* buffer_ptr[i .. i + winsize - 1] runs oldest to newest, matching the
       coefficient order; out[i] is the fit at the window centre, so the
       opcode has a latency of (winsize - 1) / 2 samples. */
    for (uint32_t i = offset; i < nsmps; i++) {
#ifdef USE_FLOAT
        out[i] = p->derivative && savgol_constant_window(p, p->buffer_ptr[win_offset + i])
                 ? 0 : savgol_float_dot(p, p->buffer_ptr + i, NULL, winsize);
#else
        cs_float64 sum = 0.0;
        for (uint32_t j = 0; j < winsize; j++) {
            sum += coeffs[j] * (cs_float64) p->buffer_ptr[i + j];
        }
        out[i] = (cs_float) sum;
#endif
    }

    memmove(p->buffer_ptr, p->buffer_ptr + nsmps, sizeof(cs_float) * (size_t) win_offset);

    return OK;
}

int32_t savgol_control_init(CSOUND *csound, SAVGOL *p) {
    int32_t res = savgol_setup(csound, p);
    if (UNLIKELY(res != OK)) {
        return res;
    }

    csound->AuxAlloc(csound, sizeof(cs_float) * (size_t) p->winsize_i, &p->buffer_mem);
    p->buffer_ptr = (cs_float *) p->buffer_mem.auxp;
    p->write_pos = 0;

    return OK;
}

int32_t savgol_control_perf(CSOUND *csound, SAVGOL *p) {
    (void) csound;

    cs_float *buffer = p->buffer_ptr;
    uint32_t winsize = p->winsize_i;
    uint32_t oldest = p->write_pos;

    buffer[oldest] = *p->signal;
    if (++oldest >= winsize) oldest = 0;
    p->write_pos = oldest;

    /* The slot due to be overwritten next holds the oldest sample, so walking
       from it wraps around into the newest one, matching the coefficient
       order. The ring starts zeroed, which makes the first winsize - 1 outputs
       the same zero-padded transient the a-rate variant produces. Two
       contiguous runs keep the wrap out of the inner loop. */
    uint32_t head = winsize - oldest;
#ifdef USE_FLOAT
    *p->y = p->derivative && savgol_constant_window(p, *p->signal)
            ? 0 : savgol_float_dot(p, buffer + oldest, buffer, head);
#else
    const cs_float64 *coeffs = (const cs_float64 *) p->coeffs.auxp;
    cs_float64 sum = 0.0;

    for (uint32_t i = 0; i < head; i++) {
        sum += coeffs[i] * (cs_float64) buffer[oldest + i];
    }

    for (uint32_t i = 0; i < oldest; i++) {
        sum += coeffs[head + i] * (cs_float64) buffer[i];
    }

    *p->y = (cs_float) sum;
#endif
    return OK;
}

int32_t savgol_matrix(CSOUND *csound, SAVGOL_MATRIX *p) {
    uint32_t winsize, ncoef;
    int32_t res = validate_params(csound, *p->winsize, *p->order, *p->delta, &winsize, &ncoef);
    if (UNLIKELY(res != OK)) {
        return res;
    }

    SAVGOL_BUFFER sg = { NULL, 0, 0 };
    sg.coeffs = (cs_float64 *) csound->Calloc(csound, sizeof(cs_float64) * (size_t) ncoef * winsize);

    if (UNLIKELY(calculate_savgol_coeffs(csound, &sg, winsize, ncoef) != OK)) {
        csound->Free(csound, sg.coeffs);
        return csound->InitError(csound, "[savgol] could not compute savgol coefficients\n");
    }

    /* tabinit only maintains sizes[] for 1-D arrays, so the 2-D shape is set
       here; sizes must already be valid when tabinit sees dimensions > 1. */
    if (p->mat->dimensions != 2) {
        p->mat->sizes = (int32_t *) csound->ReAlloc(csound, p->mat->sizes, sizeof(int32_t) * 2);
        p->mat->dimensions = 2;
    }
    p->mat->sizes[0] = (int32_t) sg.nrows;
    p->mat->sizes[1] = (int32_t) sg.ncols;
    tabinit(csound, p->mat, (int32_t) (ncoef * winsize), p->h.insdshead);

    cs_float *out = (cs_float *) p->mat->data;
    cs_float64 *row = (cs_float64 *) csound->Calloc(csound, sizeof(cs_float64) * (size_t) sg.ncols);

    for (uint32_t i = 0; i < sg.nrows; i++) {
        get_coeffs(&sg, row, i, (cs_float64) *p->delta);
        for (uint32_t j = 0; j < sg.ncols; j++) {
            out[i * sg.ncols + j] = (cs_float) row[j];
        }
    }

    csound->Free(csound, row);
    csound->Free(csound, sg.coeffs);
    return OK;
}


#define S(x) sizeof(x)

static OENTRY localops[] = {
    { "savgol.a",    S(SAVGOL),        0, "a",     "aiiop", (SUBR) savgol_audio_init,   (SUBR) savgol_audio_perf,   NULL, NULL, 0 },
    { "savgol.k",    S(SAVGOL),        0, "k",     "kiiop", (SUBR) savgol_control_init, (SUBR) savgol_control_perf, NULL, NULL, 0 },
    { "savgolmat.i", S(SAVGOL_MATRIX), 0, "i[][]", "iip",   (SUBR) savgol_matrix,       NULL,                       NULL, NULL, 0 }
};

int32_t savgol_init_(CSOUND *csound) {
    return csound->AppendOpcodes(csound, &(localops[0]), (int32_t) (S(localops) / S(OENTRY)));
}
