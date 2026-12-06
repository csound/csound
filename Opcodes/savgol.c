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

    The fit uses polynomials q_0 .. q_o orthonormal over the window. Its
    projection is sum_k (q_k . y) q_k, and the derivatives follow from the
    same polynomial recurrence. The normal equations square the already
    exponential conditioning of the Vandermonde matrix. The double and
    mixed builds use reorthogonalized Arnoldi on [-1, 1], as described by
    Brubeck, Nakatsukasa and Trefethen in "Vandermonde with Arnoldi",
    SIAM Review 63 (2021). Full-float builds use the forward and backward
    recurrences for the discrete Gram polynomials of the centred grid.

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


#ifndef USE_FLOAT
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

#else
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

typedef struct {
    cs_float hi, lo;
} SAVGOL_PAIR;

typedef struct {
    SAVGOL_PAIR fraction;
    int64_t exponent;
} SAVGOL_SCALED;

typedef struct {
    SAVGOL_PAIR factor, inverse;
} SAVGOL_RECURRENCE;

/* Rounding in the sum and product residuals is part of the arithmetic. */
#if defined(__clang__)
#define SAVGOL_PAIR_ORDERED _Pragma("clang fp reassociate(off)") _Pragma("clang fp contract(off)")
#define SAVGOL_PAIR_FUNCTION
#elif defined(__GNUC__)
#define SAVGOL_PAIR_ORDERED
#define SAVGOL_PAIR_FUNCTION __attribute__((optimize("no-associative-math", "fp-contract=off")))
#else
#define SAVGOL_PAIR_ORDERED
#define SAVGOL_PAIR_FUNCTION
#endif

SAVGOL_PAIR_FUNCTION
static SAVGOL_PAIR savgol_pair_sum(cs_float a, cs_float b) {
    SAVGOL_PAIR_ORDERED
    const cs_float sum = a + b;
    const cs_float moved = sum - a;
    return (SAVGOL_PAIR) {sum, (a - (sum - moved)) + (b - moved)};
}

SAVGOL_PAIR_FUNCTION
static SAVGOL_PAIR savgol_pair_add(SAVGOL_PAIR a, SAVGOL_PAIR b) {
    SAVGOL_PAIR_ORDERED
    const SAVGOL_PAIR sum = savgol_pair_sum(a.hi, b.hi);
    return savgol_pair_sum(sum.hi, sum.lo + (a.lo + b.lo));
}

#define SAVGOL_NEGATE(a) ((SAVGOL_PAIR) {-(a).hi, -(a).lo})

static SAVGOL_PAIR savgol_pair_from_uint(uint32_t x) {
    return savgol_pair_sum((cs_float) (x >> 16) * 0x1p16f, (cs_float) (x & 65535u));
}

SAVGOL_PAIR_FUNCTION
static SAVGOL_PAIR savgol_pair_mul(SAVGOL_PAIR a, SAVGOL_PAIR b) {
    SAVGOL_PAIR_ORDERED
    const cs_float product = a.hi * b.hi;
#ifdef FP_FAST_FMAF
    const cs_float error = SAVGOL_FMA(a.hi, b.hi, -product);
#else
    /* Split at 12 bits when the target has no fused float operation. */
    const cs_float split_a = 4097 * a.hi;
    const cs_float split_b = 4097 * b.hi;
    const cs_float a_hi = split_a - (split_a - a.hi);
    const cs_float b_hi = split_b - (split_b - b.hi);
    const cs_float a_lo = a.hi - a_hi;
    const cs_float b_lo = b.hi - b_hi;
    const cs_float error = ((a_hi * b_hi - product) + a_hi * b_lo
                            + a_lo * b_hi) + a_lo * b_lo;
#endif
    return savgol_pair_sum(product, (error + a.hi * b.lo) + a.lo * b.hi);
}

SAVGOL_PAIR_FUNCTION
static SAVGOL_PAIR savgol_pair_div(SAVGOL_PAIR a, SAVGOL_PAIR b) {
    SAVGOL_PAIR_ORDERED
    const cs_float quotient = a.hi / b.hi;
    const SAVGOL_PAIR product = savgol_pair_mul((SAVGOL_PAIR) {quotient, 0}, b);
    const SAVGOL_PAIR error = savgol_pair_add(a, SAVGOL_NEGATE(product));
    return savgol_pair_sum(quotient, error.hi / b.hi);
}

SAVGOL_PAIR_FUNCTION
static SAVGOL_PAIR savgol_pair_sqrt(SAVGOL_PAIR a) {
    SAVGOL_PAIR_ORDERED
    const cs_float root = SQRT(a.hi);
    const SAVGOL_PAIR approximate = {root, 0};
    const SAVGOL_PAIR squared = savgol_pair_mul(approximate, approximate);
    const SAVGOL_PAIR error = savgol_pair_add(a, SAVGOL_NEGATE(squared));
    return savgol_pair_sum(root, error.hi / (2 * root));
}

static SAVGOL_SCALED savgol_normalize(SAVGOL_PAIR fraction, int64_t exponent) {
    int shift;
    if (fraction.hi == 0) return (SAVGOL_SCALED) {{0, 0}, 0};
    const cs_float hi = frexpf(fraction.hi, &shift);
    return (SAVGOL_SCALED) {{hi, scalbnf(fraction.lo, -shift)}, exponent + shift};
}

static SAVGOL_SCALED savgol_scaled_mul(SAVGOL_SCALED a, SAVGOL_SCALED b) {
    return savgol_normalize(savgol_pair_mul(a.fraction, b.fraction), a.exponent + b.exponent);
}

static SAVGOL_SCALED savgol_scaled_factor(SAVGOL_SCALED a, SAVGOL_PAIR factor) {
    return savgol_normalize(savgol_pair_mul(a.fraction, factor), a.exponent);
}

static SAVGOL_SCALED savgol_scaled_add(SAVGOL_SCALED a, SAVGOL_SCALED b) {
    if (a.fraction.hi == 0) return b;
    if (b.fraction.hi == 0) return a;
    if (a.exponent < b.exponent) {
        const SAVGOL_SCALED swap = a;
        a = b;
        b = swap;
    }
    const int64_t shift = b.exponent - a.exponent;
    if (shift < -55) return a;
    const SAVGOL_PAIR aligned = {scalbnf(b.fraction.hi, (int) shift),
                                 scalbnf(b.fraction.lo, (int) shift)};
    return savgol_normalize(savgol_pair_add(a.fraction, aligned), a.exponent);
}

static SAVGOL_RECURRENCE savgol_gram_factor(uint32_t winsize, uint32_t degree) {
    const SAVGOL_PAIR one = {1, 0};
    const SAVGOL_PAIR k = savgol_pair_from_uint(degree);
    const SAVGOL_PAIR k2 = savgol_pair_mul(k, k);
    const SAVGOL_PAIR correction = savgol_pair_div((SAVGOL_PAIR) {4, 0}, k2);
    const SAVGOL_PAIR denominator = savgol_pair_add((SAVGOL_PAIR) {16, 0},
                                                    SAVGOL_NEGATE(correction));
    const SAVGOL_PAIR numerator = savgol_pair_mul(savgol_pair_from_uint(winsize - degree),
                                                  savgol_pair_from_uint(winsize + degree));
    const SAVGOL_PAIR b = savgol_pair_sqrt(savgol_pair_div(numerator, denominator));
    return (SAVGOL_RECURRENCE) {b, savgol_pair_div(one, b)};
}

/* The highest derivative of the interpolating fit is the finite difference.
   For widths up to 53 the largest binomial fits exactly in a float pair. */
static void savgol_difference_row(SAVGOL_SCALED *out, uint32_t width) {
    const uint32_t order = width - 1;
    const uint32_t centre = width / 2;
    uint64_t integer = 1;
    SAVGOL_SCALED binomial = {{0.5f, 0}, 1};
    for (uint32_t j = 0; j <= centre; j++) {
        if (width <= 53) {
            const cs_float hi = (cs_float) integer;
            const cs_float lo = (cs_float) ((int64_t) integer - (int64_t) hi);
            binomial = savgol_normalize((SAVGOL_PAIR) {hi, lo}, 0);
            integer = integer * (order - j) / (j + 1);
        }
        SAVGOL_SCALED value = binomial;
        if (j & 1) value.fraction = SAVGOL_NEGATE(value.fraction);
        out[j] = out[order - j] = value;
        if (width > 53 && j < centre) {
            const SAVGOL_PAIR ratio = savgol_pair_div(savgol_pair_from_uint(order - j),
                                                       savgol_pair_from_uint(j + 1));
            binomial = savgol_scaled_factor(binomial, ratio);
        }
    }
}

/* On an odd, centred grid the orthonormal Gram polynomials satisfy
   b[k] q[k] = x q[k-1] - b[k-1] q[k-2], where
   b[k]^2 = (winsize^2 - k^2) / (16 - 4/k^2). Their parity is (-1)^k.

   Once |x| > 2 b[k], rounding errors grow in the forward recurrence.
   At those degrees walk backwards from the last polynomial. Its values
   are signed binomial coefficients, so each column seed follows from the
   previous one's ratio. Start with the value at x = 0, where forward
   recurrence is stable. Exponents are carried even in that seed so an
   endpoint smaller than binary32 can grow back during the backward pass. */
static int32_t savgol_float_coeffs(CSOUND *csound, SAVGOL_SCALED *out,
                                   uint32_t width, uint32_t ncoef,
                                   uint32_t first, uint32_t rows) {
    const uint32_t centre = width / 2;
    const SAVGOL_SCALED zero = {{0, 0}, 0};
    if (ncoef == 1) {
        const SAVGOL_SCALED average = savgol_normalize(savgol_pair_div((SAVGOL_PAIR) {1, 0},
                                                   savgol_pair_from_uint(width)), 0);
        for (uint32_t i = 0; i < width; i++) out[i] = average;
        return OK;
    }
    if (ncoef == width && first + rows == width) {
        savgol_difference_row(out + (size_t) (rows - 1) * width, width);
        if (--rows == 0) return OK;
    }
    if (ncoef == width && first == 0 && rows == 1) {
        out[centre] = (SAVGOL_SCALED) {{0.5f, 0}, 1};
        return OK;
    }

    const SAVGOL_PAIR root = savgol_pair_sqrt(savgol_pair_from_uint(width));
    const SAVGOL_SCALED initial = savgol_normalize(savgol_pair_div((SAVGOL_PAIR) {1, 0}, root), 0);
    const SAVGOL_RECURRENCE last = savgol_gram_factor(width, ncoef - 1);
    const uint32_t recurrence_size = 2 * last.factor.hi < (cs_float) centre ? width : ncoef;
    const uint32_t derivative_rows = first + rows;
    if (derivative_rows > SIZE_MAX / sizeof(SAVGOL_SCALED) / ncoef ||
        sizeof(SAVGOL_RECURRENCE) > SIZE_MAX / recurrence_size) return NOTOK;
    SAVGOL_RECURRENCE *coeff = csound->Calloc(csound, sizeof(*coeff) * (size_t) recurrence_size);
    SAVGOL_SCALED *basis = csound->Calloc(csound, sizeof(*basis) * (size_t) ncoef);
    SAVGOL_SCALED *derivatives = csound->Calloc(csound, sizeof(*derivatives) * (size_t) derivative_rows * ncoef);
    for (uint32_t k = 1; k < recurrence_size; k++) coeff[k] = savgol_gram_factor(width, k);

    /* Differentiate the recurrence at x = 0 in sample units. In this
       form each derivative can keep its own exponent. */
    derivatives[0] = initial;
    for (uint32_t k = 1; k < ncoef; k++) {
        for (uint32_t d = k & 1; d <= k && d < derivative_rows; d += 2) {
            SAVGOL_SCALED term = d == 0 ? zero :
                savgol_scaled_factor(derivatives[(size_t) (d - 1) * ncoef + k - 1],
                                     savgol_pair_from_uint(d));
            if (k >= 2 && d <= k - 2) {
                term = savgol_scaled_add(term,
                    savgol_scaled_factor(derivatives[(size_t) d * ncoef + k - 2],
                                         SAVGOL_NEGATE(coeff[k - 1].factor)));
            }
            derivatives[(size_t) d * ncoef + k] = savgol_scaled_factor(term, coeff[k].inverse);
        }
    }

    SAVGOL_SCALED highest = initial;
    if (recurrence_size == width) {
        for (uint32_t k = 2; k < width; k += 2) {
            highest = savgol_scaled_factor(highest, SAVGOL_NEGATE(coeff[k - 1].factor));
            highest = savgol_scaled_factor(highest, coeff[k].inverse);
        }
    }
    for (uint32_t column = 0; column <= centre; column++) {
        const SAVGOL_PAIR x = savgol_pair_from_uint(column);
        uint32_t forward = ncoef;
        while (forward > 2 && 2 * coeff[forward - 1].factor.hi < x.hi) forward--;
        basis[0] = initial;
        basis[1] = savgol_scaled_factor(savgol_scaled_factor(initial, x), coeff[1].inverse);
        for (uint32_t k = 2; k < forward; k++) {
            const SAVGOL_SCALED term = savgol_scaled_factor(basis[k - 1], x);
            const SAVGOL_SCALED previous = savgol_scaled_factor(basis[k - 2],
                                                                SAVGOL_NEGATE(coeff[k - 1].factor));
            basis[k] = savgol_scaled_factor(savgol_scaled_add(term, previous), coeff[k].inverse);
        }
        if (forward < ncoef) {
            SAVGOL_SCALED current = highest, next = zero;
            for (uint32_t k = width - 1; ; k--) {
                if (k < ncoef) basis[k] = current;
                if (k == forward) break;
                const SAVGOL_SCALED term = savgol_scaled_factor(current, x);
                const SAVGOL_SCALED previous = k + 1 == width ? zero :
                    savgol_scaled_factor(next, SAVGOL_NEGATE(coeff[k + 1].factor));
                next = current;
                current = savgol_scaled_factor(savgol_scaled_add(term, previous), coeff[k].inverse);
            }
        }
        if (recurrence_size == width && column < centre) {
            const SAVGOL_PAIR ratio = savgol_pair_div(savgol_pair_from_uint(centre - column),
                                                      savgol_pair_from_uint(centre + column + 1));
            highest = savgol_scaled_factor(highest, SAVGOL_NEGATE(ratio));
        }

        for (uint32_t row = 0; row < rows; row++) {
            const uint32_t d = first + row;
            SAVGOL_SCALED value = zero;
            if (d == 0 && ncoef == width) {
                if (column == 0) value = (SAVGOL_SCALED) {{0.5f, 0}, 1};
            } else if (column != 0 || !(d & 1)) {
                const SAVGOL_SCALED *weights = derivatives + (size_t) d * ncoef;
                for (uint32_t k = d; k < ncoef; k += 2) {
                    value = savgol_scaled_add(value, savgol_scaled_mul(weights[k], basis[k]));
                }
            }
            SAVGOL_SCALED *weights = out + (size_t) row * width;
            weights[centre + column] = value;
            if (d & 1) value.fraction = SAVGOL_NEGATE(value.fraction);
            weights[centre - column] = value;
        }
    }
    csound->Free(csound, derivatives);
    csound->Free(csound, basis);
    csound->Free(csound, coeff);
    return OK;
}

static SAVGOL_SCALED savgol_step_scale(cs_float delta) {
    if (!isfinite(delta)) return (SAVGOL_SCALED) {{0, 0}, 0};
    int exponent;
    const cs_float fraction = frexpf(delta, &exponent);
    const SAVGOL_PAIR reciprocal = savgol_pair_div((SAVGOL_PAIR) {1, 0},
                                                   (SAVGOL_PAIR) {fraction, 0});
    return savgol_normalize(reciprocal, -(int64_t) exponent);
}

/* Quantize the two parts to the exact dot product's 53-bit tap format. */
static uint64_t savgol_significand(SAVGOL_PAIR fraction) {
    if (fraction.hi < 0) fraction = SAVGOL_NEGATE(fraction);
    const cs_float lower = fraction.lo * 0x1p53f;
    const int64_t truncated = (int64_t) lower;
    const cs_float remainder = lower - (cs_float) truncated;
    const int64_t scaled = (int64_t) (fraction.hi * 0x1p53f) + truncated;
    const int32_t round = FABS(remainder) > 0.5f ||
                          (FABS(remainder) == 0.5f && scaled % 2 != 0);
    return (uint64_t) (scaled + (remainder < 0 ? -round : round));
}

/* A pair's high part rounds correctly in the normal range. Subnormal
   conversion needs one rounding after applying the exponent. */
static cs_float savgol_coefficient(SAVGOL_SCALED value) {
    const cs_float hi = value.fraction.hi;
    if (value.exponent >= -125 && value.exponent <= 128) {
        return scalbnf(hi, (int) value.exponent);
    }
    if (value.exponent > 128) return hi < 0 ? -INFINITY : INFINITY;
    uint32_t bits = hi < 0 ? 0x80000000u : 0;
    if (value.exponent >= -149) {
        const uint64_t significand = savgol_significand(value.fraction);
        const uint32_t shift = (uint32_t) (-value.exponent - 96);
        const uint64_t middle = UINT64_C(1) << (shift - 1);
        uint32_t mantissa = (uint32_t) (significand >> shift);
        const uint64_t remainder = significand & ((UINT64_C(1) << shift) - 1);
        mantissa += remainder > middle || (remainder == middle && (mantissa & 1u));
        bits |= mantissa;
    }
    const SAVGOL_SAMPLE result = { .bits = bits };
    return result.value;
}

/* Fold only the fractional part of delta^-deriv into the taps. A shared
   exponent keeps the relative tap span inside the exact dot product bins. */
static int32_t savgol_prepare_taps(CSOUND *csound, SAVGOL *p,
                                   SAVGOL_SCALED *row, uint32_t count,
                                   uint32_t deriv, cs_float delta) {
    SAVGOL_SCALED scale = {{0.5f, 0}, 1};
    int32_t guard = 2;
    int64_t smallest = INT64_MAX, largest = INT64_MIN;
    p->invalid_scale = deriv > 0 && isnan(delta);
    if (deriv > 0) {
        const SAVGOL_SCALED step = savgol_step_scale(delta);
        for (uint32_t d = 0; d < deriv; d++) scale = savgol_scaled_mul(scale, step);
    }
    for (uint32_t i = 0; i < count; i++) {
        row[i] = savgol_scaled_factor(row[i], scale.fraction);
        if (row[i].fraction.hi != 0) {
            if (row[i].exponent < smallest) smallest = row[i].exponent;
            if (row[i].exponent > largest) largest = row[i].exponent;
        }
    }
    if (largest == INT64_MIN) smallest = largest = 0;
    if (UNLIKELY(largest - smallest > 2098)) return NOTOK;
    const int64_t shift = largest > 1024 ? largest - 1024 :
                          smallest < -1074 ? smallest + 1074 : 0;
    p->scale_exponent = scale.exponent + shift;

    /* A finite input cannot overflow the dot product at this scale. */
    for (uint32_t n = count - 1; n > 0; n >>= 1) guard++;
    const int32_t kernel_exponent = (int32_t) (largest - shift) + guard;
    if (sizeof(SAVGOL_TAP) > SIZE_MAX / count) return NOTOK;
    csound->AuxAlloc(csound, sizeof(SAVGOL_TAP) * (size_t) count, &p->coeffs);
    SAVGOL_TAP *taps = (SAVGOL_TAP *) p->coeffs.auxp;
    for (uint32_t i = 0; i < count; i++) {
        const SAVGOL_PAIR fraction = row[i].fraction;
        const uint64_t bits = savgol_significand(fraction);
        const int32_t ex = bits == 0 ? 0 : (int32_t) (row[i].exponent - shift);
        taps[i].fraction_lo = (uint32_t) bits;
        taps[i].fraction_hi = (uint32_t) (bits >> 32) |
                             (fraction.hi < 0 ? 0x80000000u : 0);
        taps[i].exponent = ex - 53;
        taps[i].hi = scalbnf(fraction.hi, ex - kernel_exponent);
        taps[i].lo = scalbnf(fraction.lo, ex - kernel_exponent);
    }
    p->kernel_exponent = kernel_exponent;
    const int64_t exponent = p->scale_exponent + kernel_exponent;
    p->fast_scale = exponent >= -126 && exponent <= 127
                    ? scalbnf(1, (int32_t) exponent) : 0;
    p->fast_minimum = scalbnf(FLT_MIN, guard + 24);
    return OK;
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

static uint32_t savgol_magnitude_bins(int64_t *bins, int32_t *low, int32_t *high) {
    /* A bin holds at most INT32_MAX unsigned 32-bit digits. The sign
       extension comes from the same radix carry as the lower digits. */
    int32_t first = 0;
    while (first < SAVGOL_BINS && bins[first] == 0) first++;
    if (first == SAVGOL_BINS) {
        *low = 1;
        *high = 0;
        return 0;
    }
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
    while (last > first && bins[last] == 0) last--;
    *low = first;
    *high = last;
    return sign;
}

/* Quantized even derivative taps can leave a tiny nonzero DC gain. Save
   the signed digits that cancel their sum. The exact dot applies them to
   the centre sample, retaining small changes in an otherwise constant
   window. Odd derivative taps already cancel pairwise. */
static void savgol_prepare_dc(CSOUND *csound, SAVGOL *p, uint32_t count) {
    const SAVGOL_TAP *taps = (const SAVGOL_TAP *) p->coeffs.auxp;
    int64_t bins[SAVGOL_BINS] = {0};
    cs_float special = 0;
    int32_t low, high;
    for (uint32_t i = 0; i < count; i++) savgol_add_product(bins, &taps[i], 1, &special);
    const uint32_t sign = savgol_magnitude_bins(bins, &low, &high) ^ 0x80000000u;
    uint32_t digits = 0;
    for (int32_t i = low; i <= high; i++) digits += bins[i] != 0;
    if (digits == 0) return;
    csound->AuxAlloc(csound, sizeof(SAVGOL_TAP) * digits, &p->dc_correction);
    SAVGOL_TAP *correction = (SAVGOL_TAP *) p->dc_correction.auxp;
    for (int32_t i = low; i <= high; i++) {
        uint32_t digit = (uint32_t) bins[i];
        if (digit == 0) continue;
        int32_t exponent = SAVGOL_BIN_BASE + i * 32;
        /* Remove leading zero positions before a subnormal sample's
           exponent is applied to this digit. */
        while (!(digit & 1u)) {
            digit >>= 1;
            exponent++;
        }
        correction[p->dc_count++] = (SAVGOL_TAP) {0, 0, digit, sign, exponent};
    }
}

static void savgol_add_dc(int64_t *bins, const SAVGOL_TAP *correction,
                          uint32_t count, cs_float centre) {
    const SAVGOL_SAMPLE sample = { .value = centre };
    const uint32_t exponent = (sample.bits >> 23) & 255u;
    const uint32_t significand = (sample.bits & 0x7fffffu) | (exponent ? 0x800000u : 0);
    if (significand == 0) return;
    const int32_t position = (exponent ? (int32_t) exponent - 150 : -149) - SAVGOL_BIN_BASE;
    const uint32_t negative = (sample.bits ^ correction[0].fraction_hi) >> 31;
    for (uint32_t i = 0; i < count; i++) {
        const int32_t start = position + correction[i].exponent;
        const int32_t shift = start % 32;
        int64_t *bin = bins + start / 32;
        const uint64_t product = (uint64_t) correction[i].fraction_lo * significand;
        const uint64_t low = (uint64_t) (uint32_t) product << shift;
        const uint64_t high = ((product >> 32) << shift) | (low >> 32);
        bin[0] += negative ? -(int64_t) (uint32_t) low : (uint32_t) low;
        bin[1] += negative ? -(int64_t) (uint32_t) high : (uint32_t) high;
        bin[2] += negative ? -(int64_t) (high >> 32) : (int64_t) (high >> 32);
    }
}

static cs_float savgol_round_bins(int64_t *bins, int64_t scale_exponent) {
    int32_t first, i;
    const uint32_t sign = savgol_magnitude_bins(bins, &first, &i);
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
        if (digit < i) word |= (uint64_t) bins[digit + 1] << 32;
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
    if (UNLIKELY(p->invalid_scale)) return NAN;
    for (uint32_t i = 0; i < count; i++) {
        savgol_add_product(bins, &taps[i], samples[i], &special);
    }
    for (uint32_t i = count; i < p->winsize_i; i++) {
        savgol_add_product(bins, &taps[i], tail[i - count], &special);
    }
    if (!isfinite(special)) return special;
    if (p->dc_count != 0) {
        const uint32_t middle = p->winsize_i / 2;
        const cs_float centre = middle < count ? samples[middle] : tail[middle - count];
        savgol_add_dc(bins, (const SAVGOL_TAP *) p->dc_correction.auxp, p->dc_count, centre);
    }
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

#ifdef USE_FLOAT
    if (sizeof(SAVGOL_SCALED) > SIZE_MAX / winsize) {
        return csound->InitError(csound, "[savgol] coefficient row is too large\n");
    }
    SAVGOL_SCALED *row = csound->Calloc(csound, sizeof(*row) * (size_t) winsize);
    res = savgol_float_coeffs(csound, row, winsize, ncoef, (uint32_t) deriv, 1);
    if (res == OK) res = savgol_prepare_taps(csound, p, row, winsize, (uint32_t) deriv, *p->delta);
    csound->Free(csound, row);
    if (UNLIKELY(res != OK)) {
        return csound->InitError(csound, "[savgol] could not compute savgol coefficients\n");
    }
    p->derivative = deriv > 0 && !p->invalid_scale;
    p->dc_count = 0;
    if (p->derivative && !(deriv & 1)) savgol_prepare_dc(csound, p, winsize);
    p->last_sample_bits = 0;
    p->same_samples = 0;
#else
    SAVGOL_BUFFER sg = { NULL, 0, 0 };
    sg.coeffs = (cs_float64 *) csound->Calloc(csound, sizeof(cs_float64) * (size_t) ncoef * winsize);

    if (UNLIKELY(calculate_savgol_coeffs(csound, &sg, winsize, ncoef) != OK)) {
        csound->Free(csound, sg.coeffs);
        return csound->InitError(csound, "[savgol] could not compute savgol coefficients\n");
    }

    csound->AuxAlloc(csound, sizeof(cs_float64) * (size_t) winsize, &p->coeffs);
    get_coeffs(&sg, (cs_float64 *) p->coeffs.auxp, (uint32_t) deriv, (cs_float64) *p->delta);
    csound->Free(csound, sg.coeffs);
#endif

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

#ifdef USE_FLOAT
    if (ncoef > INT32_MAX / winsize || ncoef > SIZE_MAX / sizeof(SAVGOL_SCALED) / winsize) {
        return csound->InitError(csound, "[savgol] coefficient matrix is too large\n");
    }
    SAVGOL_SCALED *rows = csound->Calloc(csound, sizeof(*rows) * (size_t) ncoef * winsize);
    if (UNLIKELY(savgol_float_coeffs(csound, rows, winsize, ncoef, 0, ncoef) != OK)) {
        csound->Free(csound, rows);
        return csound->InitError(csound, "[savgol] could not compute savgol coefficients\n");
    }
#else
    SAVGOL_BUFFER sg = { NULL, 0, 0 };
    sg.coeffs = (cs_float64 *) csound->Calloc(csound, sizeof(cs_float64) * (size_t) ncoef * winsize);

    if (UNLIKELY(calculate_savgol_coeffs(csound, &sg, winsize, ncoef) != OK)) {
        csound->Free(csound, sg.coeffs);
        return csound->InitError(csound, "[savgol] could not compute savgol coefficients\n");
    }
#endif

    /* tabinit only maintains sizes[] for 1-D arrays, so the 2-D shape is set
       here; sizes must already be valid when tabinit sees dimensions > 1. */
    if (p->mat->dimensions != 2) {
        p->mat->sizes = (int32_t *) csound->ReAlloc(csound, p->mat->sizes, sizeof(int32_t) * 2);
        p->mat->dimensions = 2;
    }
    p->mat->sizes[0] = (int32_t) ncoef;
    p->mat->sizes[1] = (int32_t) winsize;
    tabinit(csound, p->mat, (int32_t) (ncoef * winsize), p->h.insdshead);

    cs_float *out = (cs_float *) p->mat->data;
#ifdef USE_FLOAT
    SAVGOL_SCALED scale = {{0.5f, 0}, 1};
    const SAVGOL_SCALED step = ncoef > 1 ? savgol_step_scale(*p->delta) : scale;
    const int32_t invalid = isnan(*p->delta);
    for (uint32_t i = 0; i < ncoef; i++) {
        for (uint32_t j = 0; j < winsize; j++) {
            const size_t slot = (size_t) i * winsize + j;
            out[slot] = i > 0 && invalid ? NAN :
                        savgol_coefficient(savgol_scaled_mul(rows[slot], scale));
        }
        scale = savgol_scaled_mul(scale, step);
    }
    csound->Free(csound, rows);
#else
    cs_float64 *row = (cs_float64 *) csound->Calloc(csound, sizeof(cs_float64) * (size_t) sg.ncols);

    for (uint32_t i = 0; i < sg.nrows; i++) {
        get_coeffs(&sg, row, i, (cs_float64) *p->delta);
        for (uint32_t j = 0; j < sg.ncols; j++) {
            out[i * sg.ncols + j] = (cs_float) row[j];
        }
    }

    csound->Free(csound, row);
    csound->Free(csound, sg.coeffs);
#endif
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
