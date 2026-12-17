/*
    strlosc.c:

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
   strlosc is a Stuart-Landau oscillator: the normal form of a supercritical
   Hopf bifurcation, i.e. the simplest self-sustained oscillator with a stable
   limit cycle. With beta = 0 it is the classic (isochronous) Hopf oscillator.
   The complex state z = x + iy evolves as

       dz/dt = lambda * (1 - |z|^2 / A^2) * z + i * (2*pi*freq + beta * (A^2 - |z|^2)) * z

   where A is the target amplitude. This is a normalised form: on the limit
   cycle (|z| = A) both the radial term and the beta term vanish, so with
   lambda > 0 the steady-state radius is exactly A and the steady-state
   frequency is exactly freq. lambda and beta only shape how the oscillator
   gets there.

   SINGLE OSCILLATOR

       re:a, im:a = strlosc(amp:x, freq:x, lambda:x, beta:x [, amp0:i, phs:i, enable:k, reset:k])

   Both a-rate outputs are the real and imaginary parts of z, i.e. two
   quadrature signals. The four main inputs are i- or k-rate.

   amp:x    limit-cycle radius A. With A = 0 the output is silent and the
            state is left untouched.
   freq:x   frequency in Hz on the limit cycle. Not range-checked: keeping it
            below Nyquist is up to the user.
   lambda:x radial attraction rate (1/s). lambda > 0: z converges to the
            limit cycle; lambda = 0: the radius is held; lambda < 0: the
            limit cycle repels. Then z decays towards 0 (damped
            oscillation) only while |z| < A; at |z| = A the radius is held,
            and with |z| > A it grows without bound (see INTEGRATION).
   beta:x   amplitude/frequency coupling (non-isochronicity). Away from the
            limit cycle the instantaneous frequency is
            freq + beta * (A^2 - |z|^2) / (2*pi), so beta bends the pitch
            during attacks, resets and amplitude changes.
   amp0:i   initial radius (default 1). Must be >= 0. With lambda > 0 an
            initial radius of 0 is a fixed point and the oscillator stays
            silent.
   phs:i    initial phase in radians (default 0).
   enable:k when 0 the state is frozen and the output holds its last value
            (default 1).
   reset:k  on a 0 -> non-zero transition the state is set back to amp0 and
            phs (default 0). A state that has become non-finite is also set
            back, at the start of the next k-cycle (see INTEGRATION).

   COUPLED OSCILLATORS

       re:a[], im:a[] = strlosc(amp:k[], freq:k[], lambda:k[], beta:k[], W:k[][], K:k, amp0:i[], phs:i[] [, enable:k, reset:k])

   Integrates N oscillators together, sample by sample, with diffusive
   coupling:

       dz_j/dt = f_j(z_j) + K * sum_k W[j][k] * (z_k - z_j)

   where f_j is the single-oscillator equation above with the parameters of
   oscillator j. re[j] and im[j] are the outputs of oscillator j.

   N is taken from amp0. W must be N x N; amp, freq, lambda, beta, amp0 and
   phs must be 1-D arrays of length N; they have the same meaning as in the
   single oscillator, per oscillator. amp0 and phs are required (Csound has
   no optional array arguments). Oscillators that start identical stay
   identical, so spread the initial phases.

   W:k[][]  coupling weights. W[j][k] is how strongly oscillator j receives
            from oscillator k (row = receiver), so W need not be symmetric.
            The diagonal is ignored. Values can change at k-rate. W may
            still be empty at init (a k-rate producer that fills it only at
            perf): while it is empty there is no coupling. Negative weights
            make the coupling repulsive and push the radius above A.
   K:k      global coupling strength (1/s). The sum is not normalised: for
            all-to-all coupling divide K (or W) by N if the synchronisation
            threshold should not depend on N. K = 0, or W = 0, gives N
            independent oscillators.
   enable:k, reset:k act on all oscillators at once.

   An oscillator with amp[j] = 0 is silent and disconnected: it neither
   receives nor transmits coupling.

   Diffusive coupling vanishes between oscillators that are in phase with
   the same radius, so it does not disturb a synchronised state. For two
   oscillators with W = [[0,1],[1,0]] whose angular frequencies differ by
   dw = 2*pi*df:
     - they phase-lock when K >= |dw| / 2 = pi * |df|;
     - the locked phase difference is asin(dw / (2*K));
     - the locked radius is A * sqrt(1 + K * (cos(phi) - 1) / lambda).
   Strong coupling between very detuned oscillators can drive them all to 0
   (amplitude death), a known property of the model.

   The amp, freq, lambda and beta arrays, and W and G once filled, are
   checked at every k-cycle: changing the size of one of them during
   performance is a performance error. Any of them may be empty at init;
   amp, freq, lambda and beta must be filled by the first k-cycle.

   FORCED OSCILLATORS

       re:a, im:a = strlfosc(amp:x, freq:x, lambda:x, beta:x, force:a, gain:k [, amp0:i, phs:i, enable:k, reset:k])

       re:a[], im:a[] = strlfosc(amp:k[], freq:k[], lambda:k[], beta:k[], W:k[][], K:k, F:a[], G:k[][], amp0:i[], phs:i[] [, enable:k, reset:k])

   strlfosc is strlosc driven by external audio signals, which are added to
   the real part of z:

       dz/dt   = f(z) + gain * force
       dz_n/dt = f_n(z_n) + K * sum_k W[n][k] * (z_k - z_n) + sum_m G[n][m] * F[m]

   All the other arguments are those of strlosc.

   force:a  driving signal of the single oscillator.
   gain:k   forcing gain (1/s). With gain = 0 the output is exactly that of
            strlosc.
   F:a[]    M >= 1 driving signals (sources). The index in F only names the
            source: which oscillators receive it is set by G.
   G:k[][]  N x M forcing gains. G[n][m] is how strongly oscillator n
            receives source m (row = receiver, as in W). A column of G sends
            one source to several oscillators; a row with several non-zero
            values mixes several sources into one oscillator. With G = 0 the
            output is exactly that of strlosc. Values can change at k-rate.
            G may still be empty at init, as W: while it is empty there is
            no forcing. The single variant is the 1 x 1 case.

   The forcing is ignored while enable = 0 and by oscillators with amp = 0.
   It does not enter the coupling directly: a forced oscillator passes its
   response on to the others through its own state.

   A sinusoid of amplitude E (gain included) and frequency fF entrains an
   oscillator of radius A and frequency f0, which then runs at fF, when
   approximately (phase reduction, lambda large)

       2*pi*|fF - f0| <= E / (2*A)

   The factor 2 comes from the real input: only the co-rotating half of a
   real sinusoid entrains. The scale is 1/s, so a full-scale signal (E = 1)
   with A = 1 locks only within about 0.08 Hz and gains of tens to hundreds
   are typical (1 Hz of detuning with A = 1 needs E >= 4*pi, about 12.6).

   INTEGRATION

   Each sample is advanced in three steps: an exact step for the radial
   term, a norm-preserving rotation for the beta shear (Cayley form, no
   trigonometry per sample) and an exact rotation by 2*pi*freq/sr, computed
   once per k-cycle. The radial term alone makes |z|^2 follow a logistic
   equation, whose closed-form solution over one sample is

       |z'|^2 = A^2 * |z|^2 / (|z|^2 + (A^2 - |z|^2) * exp(-2 * lambda / sr))

   The exponential is computed once per k-cycle (per oscillator in the array
   variant), so the step costs one division and one square root per sample.
   It has no stability limit: with lambda > 0 the radius moves monotonically
   towards A from any starting radius, whatever lambda, amp0 or a sudden
   change of amp.

   In the coupled variant the coupling terms of all oscillators are first
   computed from the state at the start of the sample, so the result does
   not depend on the order of the oscillators. Each oscillator then adds its
   coupling as an explicit Euler step before the radial step. The cost is
   O(N^2) per sample; zero weights are skipped.

   The forcing is added in the same way, as an Euler step after the coupling
   and before the radial step, so a forcing sample shows up in the output one
   sample later. In the array variant it costs O(N*M) per sample; zero gains
   are skipped. With both coupling and forcing (array strlfosc) the cost is
   O(N^2 + N*M) per sample: the forcing term dominates when there are more
   sources than oscillators (M > N).

   The coupling step becomes unstable when K * max_j sum_k |W[j][k]|
   approaches sr; keeping it well below is up to the user. The forcing does
   not depend on the state, so it adds no stability limit.

   With lambda < 0 and |z| > A the model itself diverges in finite time, and
   the radial step yields a non-finite state. A diverging oscillator outputs
   very large, then non-finite samples. Once its state is non-finite it is
   set back to amp0 and phs at the start of the next k-cycle, and in the
   array variant only that oscillator is.
*/

/* csdl.h first: sysdep.h only defines FL() when csdl.h precedes it, which
   matters when this file is built into the stdopcodes plugin */
#include "csdl.h"
#include "csound.h"
#include "coreDefs.h"
#include "csound_types.h"
#include "stdopcod.h"
#include "strlosc.h"
#include "arrays.h"
#include "sysdep.h"
#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef USE_FLOAT
#define STRLOSC_COS COS
#define STRLOSC_SIN SIN
#define STRLOSC_EXTRA(p) , &(p)->rotation
#define STRLOSC_PARAM , STRLOSC_ROTATION *rotation
#define STRLOSC_RESET() do {                                      \
    rotation->re_exp = rotation->im_exp = 0;                       \
    rotation->phase = 0;                                         \
    rotation->re_error = rotation->im_error = FL(0.0);            \
} while (0)

/* Keep the base phase out of the feedback state. Rounded rotations would
   otherwise change the radius even when lambda and beta are both zero. */
static void strlosc_prepare(STRLOSC_ROTATION *state, cs_double frequency,
                            cs_double sr, cs_double lambda, cs_double dt)
{
    const cs_double reduced = remainderf(frequency, sr);
    state->valid_step = isfinite(reduced);
    if (state->valid_step) {
        const cs_double positive = FABS(reduced);
        volatile cs_double turns = positive / sr;
        cs_double remainder;
        CS_PRODUCT_RESIDUAL(remainder, -turns, sr, -positive);
        const cs_double detail = remainder / sr;
        const uint64_t step = (uint64_t)(turns * FL(0x1p64)) +
                              (uint64_t)(int64_t)(detail * FL(0x1p64));
        state->step = reduced < FL(0.0) ? -step : step;
    }

    state->sample_rate = sr;
    state->lambda = lambda;
    state->decay_time = lambda * dt;
    state->delta = -expm1f(-FL(2.0) * state->decay_time);
    state->pole = EXP(-FL(2.0) * state->decay_time);
}

static void strlosc_projection(STRLOSC_ROTATION *state)
{
    const uint32_t phase = (uint32_t)((state->phase + (UINT64_C(1) << 31)) >> 32);
    const uint32_t nearest = phase + (UINT32_C(1) << 29);
    const uint32_t quadrant = nearest >> 30;
    const int32_t centered = (int32_t)(nearest & UINT32_C(0x3fffffff)) -
                             (INT32_C(1) << 29);
    cs_double angle = (cs_double)centered * FL(TWOPI * 0x1p-32);
    /* Keep sub-tick angles visible when a quadrature component is near zero. */
    if (centered >= -(INT32_C(1) << 24) && centered < (INT32_C(1) << 24)) {
        const int32_t fractional = (int32_t)(uint32_t)state->phase;
        angle = fmaf((cs_double)fractional, FL(TWOPI * 0x1p-64), angle);
    }
    const cs_double square = angle * angle;
    /* The angle is in [-pi/4, pi/4]. Use the same polynomial as mvmfilter. */
    cs_double sine = fmaf(FL(1.0 / 362880.0), square, FL(-1.0 / 5040.0));
    sine = fmaf(sine, square, FL(1.0 / 120.0));
    sine = fmaf(sine, square, FL(-1.0 / 6.0));
    sine = angle * fmaf(sine, square, FL(1.0));
    cs_double cosine = fmaf(FL(-1.0 / 3628800.0), square, FL(1.0 / 40320.0));
    cosine = fmaf(cosine, square, FL(-1.0 / 720.0));
    cosine = fmaf(cosine, square, FL(1.0 / 24.0));
    cosine = fmaf(cosine, square, FL(-0.5));
    cosine = fmaf(cosine, square, FL(1.0));
    switch (quadrant) {
    case 0: state->cosine = cosine; state->sine = sine; break;
    case 1: state->cosine = -sine; state->sine = cosine; break;
    case 2: state->cosine = -cosine; state->sine = -sine; break;
    default: state->cosine = sine; state->sine = -cosine; break;
    }
}

/* Keep updates below one sample ULP in the state. */
#if defined(__clang__)
# define STRLOSC_ORDERED _Pragma("clang fp reassociate(off)") _Pragma("clang fp contract(off)")
# define STRLOSC_ROUND(name, expression) const cs_double name = (expression)
#elif defined(__has_builtin)
# if __has_builtin(__builtin_assoc_barrier)
#  define STRLOSC_ROUND(name, expression) \
    const cs_double name = __builtin_assoc_barrier(expression)
# endif
#endif
#ifndef STRLOSC_ORDERED
# define STRLOSC_ORDERED
#endif
#ifndef STRLOSC_ROUND
# define STRLOSC_ROUND(name, expression) volatile cs_double name = (expression)
#endif
#define STRLOSC_ADD(value, carry, increment) do {                    \
    STRLOSC_ORDERED                                                 \
    STRLOSC_ROUND(str_delta, (increment) + (carry));                 \
    STRLOSC_ROUND(str_next, (value) + str_delta);                    \
    STRLOSC_ROUND(str_applied, str_next - (value));                 \
    (carry) = str_delta - str_applied;                              \
    (value) = str_next;                                             \
} while (0)

/* An impulse or radius can exceed the sample range before the radial step
   brings it back. Carry a binary exponent separately on that path only. */
static STRLOSC_SCALED strlosc_scaled(cs_double hi, cs_double lo, int exponent)
{
    STRLOSC_ORDERED
    STRLOSC_ROUND(sum, hi + lo);
    if (!isfinite(sum) || sum == FL(0.0))
        return (STRLOSC_SCALED){sum, FL(0.0), 0};

    STRLOSC_ROUND(applied, FABS(hi) >= FABS(lo) ? sum - hi : sum - lo);
    const cs_double rest = FABS(hi) >= FABS(lo) ? lo - applied : hi - applied;
    int shift;
    const cs_double fraction = frexpf(sum, &shift);
    return (STRLOSC_SCALED){fraction, scalbnf(rest, -shift), exponent + shift};
}

#define STRLOSC_SCALED_FLOAT(x) strlosc_scaled((x), FL(0.0), 0)
#define STRLOSC_SCALED_NEG(x) ((STRLOSC_SCALED){-(x).hi, -(x).lo, (x).exponent})
#define STRLOSC_SCALED_VALUE(x) scalbnf((x).hi, (x).exponent)

static STRLOSC_SCALED strlosc_scaled_add(STRLOSC_SCALED x, STRLOSC_SCALED y)
{
    STRLOSC_ORDERED
    if (y.hi == FL(0.0)) return x;
    if (x.hi == FL(0.0)) return y;
    if (!isfinite(x.hi) || !isfinite(y.hi))
        return STRLOSC_SCALED_FLOAT(x.hi + y.hi);
    if (x.exponent < y.exponent) {
        const STRLOSC_SCALED swap = x;
        x = y;
        y = swap;
    }
    const int shift = y.exponent - x.exponent;
    /* Drop terms too far below the leading term to change its residual. */
    if (shift < -100) return x;

    STRLOSC_ROUND(yh, scalbnf(y.hi, shift));
    STRLOSC_ROUND(sum, x.hi + yh);
    STRLOSC_ROUND(applied, FABS(x.hi) >= FABS(yh) ? sum - x.hi : sum - yh);
    const cs_double rest = FABS(x.hi) >= FABS(yh) ? yh - applied : x.hi - applied;
    return strlosc_scaled(sum, rest + (x.lo + scalbnf(y.lo, shift)), x.exponent);
}

static STRLOSC_SCALED strlosc_scaled_mul(STRLOSC_SCALED x, STRLOSC_SCALED y)
{
    STRLOSC_ORDERED
    STRLOSC_ROUND(product, x.hi * y.hi);
    if (!isfinite(product) || product == FL(0.0))
        return (STRLOSC_SCALED){product, FL(0.0), 0};
    const cs_double rest = fmaf(x.hi, y.hi, -product);
    return strlosc_scaled(product, rest + x.hi*y.lo + x.lo*y.hi,
                          x.exponent + y.exponent);
}

static STRLOSC_SCALED strlosc_scaled_inv_sqrt(STRLOSC_SCALED x)
{
    const int odd = x.exponent & 1;
    const cs_double root = SQRT(odd ? x.hi * FL(2.0) : x.hi);
    return strlosc_scaled(FL(1.0) / root, FL(0.0), -(x.exponent - odd) / 2);
}

static STRLOSC_SCALED strlosc_scaled_exp(cs_double time)
{
    if (isnan(time)) return STRLOSC_SCALED_FLOAT(time);
    /* Beyond this range exp() also overflows or underflows in binary64.
       Keep the limiting sign of the radial denominator in the scaled form. */
    time = fminf(FL(1024.0), fmaxf(FL(-1024.0), time));
    const cs_double power = floorf(time * FL(0x1.715476p0));
    const cs_double rem = fmaf(-power, FL(0x1.62e400p-1), time);
    return strlosc_scaled(EXP(fmaf(-power, FL(0x1.7f7d1cp-20), rem)),
                          FL(0.0), (int)power);
}

static STRLOSC_SCALED strlosc_scaled_inverse(STRLOSC_SCALED x)
{
    STRLOSC_ORDERED
    STRLOSC_ROUND(inverse, FL(1.0) / x.hi);
    const cs_double rest = fmaf(-inverse, x.hi, FL(1.0)) - inverse * x.lo;
    return strlosc_scaled(inverse, inverse * rest, -x.exponent);
}

/* Near repulsive radial divergence, an error in the exponential can flip
   the sign of the denominator. Range-reduce and sum the exponential in
   compensated float to keep the smaller term in the subtraction. */
static STRLOSC_SCALED strlosc_repelling_pole(const STRLOSC_ROTATION *state)
{
    const STRLOSC_SCALED rate = STRLOSC_SCALED_FLOAT(state->sample_rate);
    const STRLOSC_SCALED multiplier = STRLOSC_SCALED_FLOAT(-state->lambda);
    STRLOSC_SCALED time = strlosc_scaled_mul(multiplier, strlosc_scaled_inverse(rate));
    time.exponent++;
    const cs_double seconds = STRLOSC_SCALED_VALUE(time);
    if (!(seconds < FL(1024.0))) return strlosc_scaled_exp(seconds);

    const cs_double power = floorf(seconds * FL(0x1.715476p0));
    const STRLOSC_SCALED log_two = {FL(0x1.62e43p-1), FL(-0x1.05c61p-29), 0};
    const STRLOSC_SCALED log_power = strlosc_scaled_mul(STRLOSC_SCALED_FLOAT(-power),
                                                        log_two);
    const STRLOSC_SCALED reduced = strlosc_scaled_add(time, log_power);
    STRLOSC_SCALED term = {FL(0.5), FL(0.0), 1};
    STRLOSC_SCALED sum = term;
    for (int i = 1; i <= 16; i++) {
        const STRLOSC_SCALED divisor = STRLOSC_SCALED_FLOAT((cs_double)i);
        term = strlosc_scaled_mul(strlosc_scaled_mul(term, reduced),
                                  strlosc_scaled_inverse(divisor));
        sum = strlosc_scaled_add(sum, term);
    }
    sum.exponent += (int)power;
    return sum;
}

static STRLOSC_SCALED strlosc_state_value(cs_double hi, cs_double lo, int exponent)
{
    return exponent ? (STRLOSC_SCALED){hi, lo, exponent} : strlosc_scaled(hi, lo, 0);
}

static void strlosc_store_scaled(STRLOSC_SCALED state, cs_double *sample,
                                 cs_double *carry, int *exponent)
{
    const cs_double value = STRLOSC_SCALED_VALUE(state);
    if (isfinite(value) && (FABS(value) >= FL(FLT_MIN) || state.hi == FL(0.0))) {
        *sample = value;
        *carry = scalbnf(state.lo, state.exponent);
        *exponent = 0;
    } else {
        *sample = state.hi;
        *carry = state.lo;
        *exponent = state.exponent;
    }
}

static void strlosc_scaled_project(cs_double x, cs_double y,
                                   const STRLOSC_ROTATION *state,
                                   STRLOSC_SCALED *re, STRLOSC_SCALED *im)
{
    const STRLOSC_SCALED wx = strlosc_state_value(x, state->re_error, state->re_exp);
    const STRLOSC_SCALED wy = strlosc_state_value(y, state->im_error, state->im_exp);
    const STRLOSC_SCALED c = STRLOSC_SCALED_FLOAT(state->cosine);
    const STRLOSC_SCALED s = STRLOSC_SCALED_FLOAT(state->sine);
    const STRLOSC_SCALED sx = strlosc_scaled_mul(s, wx);
    const STRLOSC_SCALED sy = strlosc_scaled_mul(s, wy);
    *re = strlosc_scaled_add(strlosc_scaled_mul(c, wx), STRLOSC_SCALED_NEG(sy));
    *im = strlosc_scaled_add(sx, strlosc_scaled_mul(c, wy));
}

static CS_NOINLINE void strlosc_scaled_step(STRLOSC_ROTATION *state, cs_double *re,
                                cs_double *im, cs_double amp, cs_double beta,
                                cs_double dt, STRLOSC_SCALED force_re,
                                STRLOSC_SCALED force_im)
{
    STRLOSC_SCALED x = strlosc_state_value(*re, state->re_error, state->re_exp);
    STRLOSC_SCALED y = strlosc_state_value(*im, state->im_error, state->im_exp);
    if (force_re.hi != FL(0.0) || force_im.hi != FL(0.0)) {
        const STRLOSC_SCALED c = STRLOSC_SCALED_FLOAT(state->cosine);
        const STRLOSC_SCALED s = STRLOSC_SCALED_FLOAT(state->sine);
        const STRLOSC_SCALED sx = strlosc_scaled_mul(s, force_re);
        const STRLOSC_SCALED fx = strlosc_scaled_add(strlosc_scaled_mul(c, force_re),
                                                    strlosc_scaled_mul(s, force_im));
        const STRLOSC_SCALED fy = strlosc_scaled_add(strlosc_scaled_mul(c, force_im),
                                                    STRLOSC_SCALED_NEG(sx));
        x = strlosc_scaled_add(x, fx);
        y = strlosc_scaled_add(y, fy);
    }
    const STRLOSC_SCALED radius = strlosc_scaled_add(strlosc_scaled_mul(x, x),
                                                       strlosc_scaled_mul(y, y));
    const STRLOSC_SCALED a = STRLOSC_SCALED_FLOAT(amp);
    const STRLOSC_SCALED a_square = strlosc_scaled_mul(a, a);
    const STRLOSC_SCALED difference = strlosc_scaled_add(a_square,
                                                         STRLOSC_SCALED_NEG(radius));
    if (radius.hi != FL(0.0) && difference.hi != FL(0.0) &&
        state->lambda != FL(0.0)) {
        const STRLOSC_SCALED d = state->delta != FL(0.0)
            ? STRLOSC_SCALED_FLOAT(state->delta)
            : strlosc_scaled_mul(STRLOSC_SCALED_FLOAT(state->lambda),
                                 STRLOSC_SCALED_FLOAT(FL(2.0)*dt));
        const STRLOSC_SCALED fraction = strlosc_scaled(
            -FL(1.0) / a_square.hi, FL(0.0), -a_square.exponent);
        const STRLOSC_SCALED q = strlosc_scaled_mul(
            strlosc_scaled_mul(d, difference), fraction);
        const cs_double relative = STRLOSC_SCALED_VALUE(q);
        if (FABS(relative) <= FL(0.5)) {
            const cs_double root = SQRT(FL(1.0) + relative);
            const STRLOSC_SCALED gain_delta = strlosc_scaled_mul(
                q, STRLOSC_SCALED_FLOAT(-FL(1.0) / (root * (FL(1.0) + root))));
            x = strlosc_scaled_add(x, strlosc_scaled_mul(x, gain_delta));
            y = strlosc_scaled_add(y, strlosc_scaled_mul(y, gain_delta));
        } else {
            STRLOSC_SCALED divisor;
            if (state->lambda >= FL(0.0)) {
                const STRLOSC_SCALED pole = strlosc_scaled_exp(-FL(2.0)*state->decay_time);
                divisor = strlosc_scaled_add(strlosc_scaled_mul(radius, d),
                                             strlosc_scaled_mul(a_square, pole));
            } else {
                const STRLOSC_SCALED pole = difference.hi < FL(0.0)
                    ? strlosc_repelling_pole(state)
                    : strlosc_scaled_exp(-FL(2.0)*state->decay_time);
                divisor = strlosc_scaled_add(radius, strlosc_scaled_mul(difference, pole));
            }
            if (!(divisor.hi > FL(0.0))) {
                *re = *im = NAN;
                return;
            }

            const STRLOSC_SCALED g = strlosc_scaled_mul(a, strlosc_scaled_inv_sqrt(divisor));
            x = strlosc_scaled_mul(x, g);
            y = strlosc_scaled_mul(y, g);
        }
    }
    if (beta != FL(0.0) && difference.hi != FL(0.0)) {
        STRLOSC_SCALED t = strlosc_scaled_mul(STRLOSC_SCALED_FLOAT(beta),
                                              STRLOSC_SCALED_FLOAT(dt * FL(0.5)));
        t = strlosc_scaled_mul(t, difference);
        if (FABS(STRLOSC_SCALED_VALUE(t)) > FL(1.0)) {
            t = strlosc_scaled(-FL(1.0) / t.hi, FL(0.0), -t.exponent);
            x = STRLOSC_SCALED_NEG(x);
            y = STRLOSC_SCALED_NEG(y);
        }
        const cs_double shear = STRLOSC_SCALED_VALUE(t);
        const STRLOSC_SCALED u = STRLOSC_SCALED_NEG(t);
        const STRLOSC_SCALED v = strlosc_scaled_mul(t, STRLOSC_SCALED_FLOAT(
            FL(2.0) / (FL(1.0) + shear*shear)));
        x = strlosc_scaled_add(x, strlosc_scaled_mul(u, y));
        y = strlosc_scaled_add(y, strlosc_scaled_mul(v, x));
        x = strlosc_scaled_add(x, strlosc_scaled_mul(u, y));
    }

    state->phase += state->step;
    strlosc_store_scaled(x, re, &state->re_error, &state->re_exp);
    strlosc_store_scaled(y, im, &state->im_error, &state->im_exp);
}

/* Leave room for a weighted sum, its radius squared and small impulses
   without relying on an exceptional intermediate already rounding to zero. */
static bool strlosc_in_working_range(cs_double value)
{
    const cs_double magnitude = FABS(value);
    return (magnitude >= FL(0x1p-40) && magnitude <= FL(0x1p40)) ||
           magnitude == FL(0.0);
}

static bool strlosc_needs_scaling(const STRLOSC_ROTATION *state,
                                   cs_double x, cs_double y, cs_double amp,
                                   cs_double beta)
{
    return state->re_exp || state->im_exp ||
           !strlosc_in_working_range(x) || !strlosc_in_working_range(y) ||
           !strlosc_in_working_range(amp) || !strlosc_in_working_range(beta) ||
           FABS(state->decay_time) > FL(40.0) ||
           (state->decay_time == FL(0.0) && state->lambda != FL(0.0));
}

static CS_NOINLINE void strlosc_project_wide(STRLOSC_ROTATION *state,
                                             cs_double x, cs_double y)
{
    STRLOSC_SCALED re, im;
    strlosc_scaled_project(x, y, state, &re, &im);
    state->projected_re = STRLOSC_SCALED_VALUE(re);
    state->projected_im = STRLOSC_SCALED_VALUE(im);
}

static void strlosc_project(STRLOSC_ROTATION *state, cs_double x, cs_double y,
                            cs_float *re, cs_float *im)
{
    strlosc_projection(state);
    if (UNLIKELY(state->re_exp || state->im_exp)) {
        strlosc_project_wide(state, x, y);
    } else {
        state->projected_re = fmaf(x, state->cosine, -y * state->sine);
        state->projected_im = fmaf(x, state->sine, y * state->cosine);
    }
    *re = state->projected_re;
    *im = state->projected_im;
}

static void strlosc_float_step(STRLOSC_ROTATION *state, cs_double *re,
                               cs_double *im, cs_double amp, cs_double beta,
                               cs_double beta_dt, cs_double force_re,
                               cs_double force_im)
{
    cs_double x = *re, y = *im;
    if (force_re != FL(0.0) || force_im != FL(0.0)) {
        /* Express Cartesian impulses in the frame that rotates with freq. */
        STRLOSC_ADD(x, state->re_error,
                    fmaf(force_re, state->cosine, force_im * state->sine));
        STRLOSC_ADD(y, state->im_error,
                    fmaf(force_im, state->cosine, -force_re * state->sine));
    }

    if (!state->valid_step) {
        *re = *im = NAN;
        return;
    }
    if ((state->delta == FL(0.0) && beta_dt == FL(0.0)) ||
        (x == FL(0.0) && y == FL(0.0))) {
        state->phase += state->step;
        *re = x;
        *im = y;
        return;
    }

    const cs_double a_square = amp * amp;
    const cs_double r_square = fmaf(x, x, y * y);
    const cs_double difference = a_square - r_square;
    cs_double shear = beta_dt * difference;
    if (UNLIKELY(!(a_square >= FL(FLT_MIN)) || !isfinite(a_square) ||
                 !(r_square >= FL(FLT_MIN)) || !isfinite(r_square) || !isfinite(shear)))
        goto scaled;

    if (state->delta != FL(0.0) && difference != FL(0.0)) {
        const cs_double change = -difference * state->delta;
        if (FABS(change) <= FL(0.5) * a_square) {
            const cs_double q = change / a_square;
            cs_double gain;
            if (FABS(q) <= FL(0x1p-7)) {
                /* The first omitted term is below a float ULP of the update
                   in this range. Avoid a square root and division. */
                const cs_double p = fmaf(FL(35.0 / 128.0), q, FL(-5.0 / 16.0));
                gain = q * fmaf(fmaf(p, q, FL(3.0 / 8.0)), q, FL(-0.5));
            } else {
                const cs_double root = SQRT(FL(1.0) + q);
                /* sqrt(1/(1+q)) - 1 without losing a small update. */
                gain = -q / (root * (FL(1.0) + root));
            }
            STRLOSC_ADD(x, state->re_error, (x + state->re_error) * gain);
            STRLOSC_ADD(y, state->im_error, (y + state->im_error) * gain);
        } else {
            const cs_double divisor = fmaf(r_square, state->delta, a_square * state->pole);
            if (UNLIKELY(!(divisor >= FL(FLT_MIN)) || !isfinite(divisor) ||
                         (state->lambda < FL(0.0) && difference < FL(0.0) &&
                          divisor < FL(0x1p-10) * r_square)))
                goto scaled;

            const cs_double gain = amp / SQRT(divisor);
            volatile cs_double gx = x * gain, gy = y * gain;
            state->re_error = fmaf(x, gain, -gx) + state->re_error * gain;
            state->im_error = fmaf(y, gain, -gy) + state->im_error * gain;
            x = gx;
            y = gy;
        }
    }
    if (shear != FL(0.0)) {
        /* Three shears implement the Cayley rotation. Their determinant
           stays one even when the coefficients round independently. */
        if (FABS(shear) > FL(1.0)) {
            shear = -FL(1.0) / shear;
            x = -x;
            y = -y;
            state->re_error = -state->re_error;
            state->im_error = -state->im_error;
        }
        const cs_double sq = shear * shear;
        const cs_double twice = FL(2.0) * shear;
        const cs_double s = FABS(shear) <= FL(0x1p-7)
                          ? fmaf(-sq, twice, twice)
                          : twice / (FL(1.0) + sq);
        STRLOSC_ADD(x, state->re_error, -shear * (y + state->im_error));
        STRLOSC_ADD(y, state->im_error, s * (x + state->re_error));
        STRLOSC_ADD(x, state->re_error, -shear * (y + state->im_error));
    }
    state->phase += state->step;
    *re = x;
    *im = y;
    return;

scaled:
    *re = x;
    *im = y;
    strlosc_scaled_step(state, re, im, amp, beta, FL(1.0) / state->sample_rate,
                        (STRLOSC_SCALED){0}, (STRLOSC_SCALED){0});
}

#undef STRLOSC_ADD
#undef STRLOSC_ROUND
#undef STRLOSC_ORDERED
#else
#define STRLOSC_COS cos
#define STRLOSC_SIN sin
#define STRLOSC_EXTRA(p)
#define STRLOSC_PARAM
#define STRLOSC_RESET()
#endif

static int32_t strlosc_init_helper(CSOUND *csound, cs_double *re, cs_double *im, const cs_float *amp_init, const cs_float *phase_init, cs_double *start_amp, cs_double *start_phase, bool *prev_reset STRLOSC_PARAM) {
    if (*amp_init < FL(0.0)) {
        return csound->InitError(csound, "[strlosc] initial amplitude must be >= 0\n");
    }

    cs_double amp = (cs_double) *amp_init;
    cs_double phase = *phase_init;
#ifndef USE_FLOAT
    phase = fmod(phase, TWOPI);
    if (phase < 0.0) { phase += TWOPI; }
#endif
    *re = amp * STRLOSC_COS(phase);
    *im = amp * STRLOSC_SIN(phase);
    STRLOSC_RESET();
    *start_amp = amp;
    *start_phase = phase;
    *prev_reset = false;
    return OK;
}

static int32_t strlosc_perf_helper(OPDS *h, cs_float *real, cs_float *imag, const cs_float *a, const cs_float *f, const cs_float *l, const cs_float *b,  cs_double *state_re, cs_double *state_im, const cs_double *start_amp, const cs_double *start_phase, const cs_float *enable, const cs_float *reset, bool *prev_reset, const cs_float *force, const cs_float *gain STRLOSC_PARAM) {
    bool advance = *enable != FL(0.0);
    bool curr_reset = *reset != FL(0.0);
    bool trig = curr_reset && !*prev_reset;
    *prev_reset = curr_reset;

    if (trig || !isfinite(*state_re) || !isfinite(*state_im)) {
        *state_re = *start_amp * STRLOSC_COS(*start_phase);
        *state_im = *start_amp * STRLOSC_SIN(*start_phase);
        STRLOSC_RESET();
    }

    uint32_t ksmps = h->insdshead->ksmps;
    uint32_t offset = h->insdshead->ksmps_offset;
    uint32_t early = h->insdshead->ksmps_no_end;
    cs_float *re = real;
    cs_float *im = imag;
    cs_double dt = (cs_double)1 / h->insdshead->esr;

    size_t n_samples = (size_t) ksmps;
    if (offset > 0) {
        memset(re, 0, sizeof(cs_float) * offset);
        memset(im, 0, sizeof(cs_float) * offset);
    }

    if (early > 0) {
        n_samples -= early;
        memset(re + n_samples, 0, sizeof(cs_float) * early);
        memset(im + n_samples, 0, sizeof(cs_float) * early);
    }

    cs_double amp = (cs_double) *a;
#ifdef USE_FLOAT
    if (amp == FL(0.0)) {
#else
    cs_double a_square = amp * amp;
    if (a_square == 0.0) {
#endif
        if (n_samples > offset) {
            memset(re + offset, 0, sizeof(cs_float) * (n_samples - offset));
            memset(im + offset, 0, sizeof(cs_float) * (n_samples - offset));
        }
        return OK;
    }
    cs_double freq = (cs_double) *f;
    cs_double lam = (cs_double) *l;
    cs_double beta = (cs_double) *b;
    cs_double x = *state_re;
    cs_double y = *state_im;

#ifdef USE_FLOAT
    strlosc_prepare(rotation, freq, h->insdshead->esr, lam, dt);
    const bool forced = gain != NULL && force != NULL && *gain != FL(0.0);
    const bool scaled_gain = forced && !strlosc_in_working_range(*gain);
    const cs_double fdt = forced ? *gain * dt : FL(0.0);
    const cs_double beta_dt = FL(0.5) * dt * beta;
    amp = FABS(amp);
    if (!forced && lam == FL(0.0) && beta == FL(0.0) && rotation->valid_step) {
        const uint64_t step = advance ? rotation->step : 0;
        for (size_t i = offset; i < n_samples; i++) {
            strlosc_project(rotation, x, y, &re[i], &im[i]);
            rotation->phase += step;
        }
        return OK;
    }

    for (size_t i = offset; i < n_samples; i++) {
        strlosc_project(rotation, x, y, &re[i], &im[i]);
        if (advance) {
            const cs_double input = forced ? force[i] : FL(0.0);
            const bool scaled = strlosc_needs_scaling(rotation, x, y, amp, beta) ||
                                scaled_gain || !strlosc_in_working_range(input);
            if (UNLIKELY(scaled && rotation->valid_step)) {
                STRLOSC_SCALED fx = {0};
                if (forced && (input != FL(0.0) || !isfinite(*gain))) {
                    const STRLOSC_SCALED g = STRLOSC_SCALED_FLOAT(*gain);
                    const STRLOSC_SCALED fi = STRLOSC_SCALED_FLOAT(input);
                    fx = strlosc_scaled_mul(g, strlosc_scaled_mul(fi, STRLOSC_SCALED_FLOAT(dt)));
                }
                strlosc_scaled_step(rotation, &x, &y, amp, beta, dt,
                                    fx, (STRLOSC_SCALED){0});
            } else {
                strlosc_float_step(rotation, &x, &y, amp, beta, beta_dt, fdt * input, FL(0.0));
            }
        }
    }
#else
    /* base rotation by omega * dt, exact and constant over the block */
    cs_double rot_c = cos(TWOPI * freq * dt);
    cs_double rot_s = sin(TWOPI * freq * dt);

    bool forced = gain != NULL && force != NULL;
    cs_double fdt = 0.0;
    if (forced) {
        fdt = (cs_double) *gain * dt;
        forced = fdt != 0.0;
    }

    /* exact radial step: |z|^2 follows a logistic equation, solved in
       closed form; e is constant over the block */
    cs_double e = exp(-2.0 * lam * dt);

    for (size_t i = offset; i < n_samples; i++) {
        re[i] = (cs_float) x;
        im[i] = (cs_float) y;
        if (advance) {
            if (forced) {
                x += fdt * (cs_double) force[i];
            }

            cs_double r_square = x * x + y * y;
            cs_double g = sqrt(a_square / (r_square * (1.0 - e) + a_square * e));
            x *= g;
            y *= g;
            /* (Cayley form, no trig per sample) */
            cs_double t = 0.5 * beta * (a_square - r_square) * dt;
            cs_double inv = 1.0 / (1.0 + t * t);
            cs_double sh_c = (1.0 - t * t) * inv;
            cs_double sh_s = 2.0 * t * inv;
            cs_double xs = sh_c * x - sh_s * y;
            cs_double ys = sh_s * x + sh_c * y;

            x = rot_c * xs - rot_s * ys;
            y = rot_s * xs + rot_c * ys;
        }
    }
#endif

    *state_re = x;
    *state_im = y;

    return OK;
}

static int32_t strlosc_arr_deinit_helper(CSOUND *csound, cs_double **buffer) {
    if (*buffer != NULL) {
        csound->Free(csound, *buffer);
        *buffer = NULL;
    }

    return OK;
}

/* true if arr is a 1-D array with exactly n elements */
static bool strlosc_vector_ok(const ARRAYDAT *arr, size_t n) {
    return arr != NULL && arr->data != NULL && arr->dimensions == 1 && arr->sizes != NULL && arr->sizes[0] >= 0 && (size_t) arr->sizes[0] == n;
}

/* true if every per-oscillator k-rate parameter has n elements */
static bool strlosc_params_ok(size_t n, const ARRAYDAT *amp, const ARRAYDAT *freq, const ARRAYDAT *beta, const ARRAYDAT *lambda) {
    return strlosc_vector_ok(amp, n) && strlosc_vector_ok(freq, n) && strlosc_vector_ok(lambda, n) && strlosc_vector_ok(beta, n);
}

/* true if arr holds no elements yet. A k-array whose producer fills it only
   at perf (e.g. csntoarray of a triggered csnrand) is still empty at init:
   1-D with size 0, room possibly reserved. */
static bool strlosc_array_empty(const ARRAYDAT *arr) {
    if (arr == NULL || arr->data == NULL || arr->sizes == NULL || arr->dimensions <= 0) return true;
    for (int32_t d = 0; d < arr->dimensions; d++) {
        if (arr->sizes[d] <= 0) return true;
    }
    return false;
}

/* true if arr is a 2-D array of exactly rows x cols elements */
static bool strlosc_matrix_ok(const ARRAYDAT *arr, size_t rows, size_t cols) {
    return arr != NULL && arr->data != NULL && arr->sizes != NULL && arr->dimensions == 2 &&
        arr->sizes[0] > 0 && arr->sizes[1] > 0 &&
        (size_t) arr->sizes[0] == rows && (size_t) arr->sizes[1] == cols;
}

/* at init a k-rate parameter may still be empty (filled at perf); if it is
   already filled it must have n elements */
static bool strlosc_vector_ok_or_empty(const ARRAYDAT *arr, size_t n) {
    return strlosc_array_empty(arr) || strlosc_vector_ok(arr, n);
}

static int32_t strlosc_arr_init_helper(CSOUND *csound, OPDS *h, ARRAYDAT *real, ARRAYDAT *imag, cs_double **buffer_in, const ARRAYDAT *amp, const ARRAYDAT *freq, const ARRAYDAT *beta, const ARRAYDAT *lambda, const ARRAYDAT *forces, const ARRAYDAT *gains, const ARRAYDAT *weights, const ARRAYDAT *amp_init, const ARRAYDAT *phase_init, bool *prev_reset, size_t *n_osc, size_t *n_forces) {
    if (*buffer_in != NULL) {
        csound->Free(csound, *buffer_in);
        *buffer_in = NULL;
    }

    /* N comes from amp0: an i-array, always filled at init. W, G, amp, freq,
       lambda and beta are k-arrays and may be filled only at perf. */
    if (amp_init == NULL || amp_init->data == NULL || amp_init->sizes == NULL ||
        amp_init->dimensions != 1 || amp_init->sizes[0] <= 0) {
        return csound->InitError(csound, "[strlosc] initial amps must be a 1-D array of N > 0 elements\n");
    }

    size_t n = (size_t) amp_init->sizes[0];

    if (!strlosc_array_empty(weights) && !strlosc_matrix_ok(weights, n, n)) {
        return csound->InitError(csound, "[strlosc] array of weights must be 2-D of size NxN (N = length of initial amps)\n");
    }

    size_t number_of_forces = 0;
    if (forces != NULL && gains != NULL) {
        if (forces->data == NULL || forces->sizes == NULL || forces->dimensions != 1 || forces->sizes[0] <= 0) {
            return csound->InitError(csound, "[strlosc] forces must be a 1-D array of M > 0 signals\n");
        }

        number_of_forces = (size_t) forces->sizes[0];
        if (!strlosc_array_empty(gains) && !strlosc_matrix_ok(gains, n, number_of_forces)) {
            return csound->InitError(csound, "[strlosc] gains must be a 2-D array of size N x M (oscillators x forces)\n");
        }
    }

    if (!strlosc_vector_ok_or_empty(amp, n) || !strlosc_vector_ok_or_empty(freq, n) ||
        !strlosc_vector_ok_or_empty(lambda, n) || !strlosc_vector_ok_or_empty(beta, n)) {
        return csound->InitError(csound, "[strlosc] amp, freq, lambda and beta must be 1-D arrays of length N\n");
    }

    if (!strlosc_vector_ok(phase_init, n)) {
        return csound->InitError(csound, "[strlosc] initial phases must be a 1-D array of length N\n");
    }

    for (size_t i = 0; i < n; i++) {
        if (amp_init->data[i] < FL(0.0)) {
            return csound->InitError(csound, "[strlosc] values inside amp init must be >= 0.0\n");
        }
    }

#ifdef USE_FLOAT
    const size_t voice_bytes = 4 * sizeof(cs_double) + sizeof(STRLOSC_ROTATION);
    if (n > SIZE_MAX / voice_bytes)
        return csound->InitError(csound, "[strlosc] oscillator array is too large\n");
    /* Four float values per voice leave the rotation state 8-byte aligned. */
    cs_double *buffer = csound->Calloc(csound, n * voice_bytes);
#else
    cs_double *buffer = csound->Calloc(csound, sizeof(cs_double) * (n * 9));
#endif
    if (buffer == NULL) {
        return csound->InitError(csound, "[strlosc] internal error: memory allocation failed\n");
    }

    if (tabinit(csound, real, (int32_t) n, h->insdshead) != OK || tabinit(csound, imag, (int32_t) n, h->insdshead) != OK) {
        csound->Free(csound, buffer);
        return csound_array_init_resize_error(csound);
    }

    /* each element must hold a full block; the perf pass writes ksmps
       samples per oscillator at a stride of arrayMemberSize */
    if ((size_t) real->arrayMemberSize < h->insdshead->ksmps * sizeof(cs_float) ||
        (size_t) imag->arrayMemberSize < h->insdshead->ksmps * sizeof(cs_float)) {
        csound->Free(csound, buffer);
        return csound->InitError(csound, "[strlosc] output arrays are too small for ksmps\n");
    }

    for (size_t i = 0; i < n; i++) {
        cs_double amp = (cs_double) amp_init->data[i];
        cs_double phs = (cs_double) phase_init->data[i];
#ifndef USE_FLOAT
        phs = fmod(phs, TWOPI);
        if (phs < 0.0) { phs += TWOPI; }
#endif
        buffer[i * 2] = amp * STRLOSC_COS(phs);
        buffer[i * 2 + 1] = amp * STRLOSC_SIN(phs);
        buffer[n * 2 + i] = amp;
        buffer[n * 3 + i] = phs;
    }

    if (forces != NULL && gains != NULL) {
        *n_forces = number_of_forces;
    }

    *buffer_in = buffer;
    *prev_reset = false;
    *n_osc = n;
    return OK;
}

#ifdef USE_FLOAT
static STRLOSC_SCALED strlosc_force_mix(const cs_float *gains, const cs_float *forces,
                                       size_t stride, size_t count)
{
    STRLOSC_SCALED sum = {0};
    for (size_t m = 0; m < count; m++) {
        if (gains[m] == FL(0.0)) continue;
        const STRLOSC_SCALED gain = STRLOSC_SCALED_FLOAT(gains[m]);
        const STRLOSC_SCALED input = STRLOSC_SCALED_FLOAT(forces[m * stride]);
        sum = strlosc_scaled_add(sum, strlosc_scaled_mul(gain, input));
    }
    return sum;
}

static void strlosc_couple_scaled(cs_double *buffer, STRLOSC_ROTATION *rotations,
                                  const cs_float *weights, const cs_float *amps,
                                  size_t n, size_t count, STRLOSC_SCALED *re,
                                  STRLOSC_SCALED *im)
{
    STRLOSC_SCALED rx, ry;
    strlosc_scaled_project(buffer[n * 2], buffer[n * 2 + 1], &rotations[n], &rx, &ry);
    STRLOSC_SCALED sx = {0}, sy = {0};
    for (size_t j = 0; j < count; j++) {
        if (weights[j] == FL(0.0) || j == n || amps[j] == FL(0.0)) continue;
        STRLOSC_SCALED ox, oy;
        strlosc_scaled_project(buffer[j * 2], buffer[j * 2 + 1], &rotations[j], &ox, &oy);
        const STRLOSC_SCALED weight = STRLOSC_SCALED_FLOAT(weights[j]);
        const STRLOSC_SCALED dx = strlosc_scaled_add(ox, STRLOSC_SCALED_NEG(rx));
        const STRLOSC_SCALED dy = strlosc_scaled_add(oy, STRLOSC_SCALED_NEG(ry));
        sx = strlosc_scaled_add(sx, strlosc_scaled_mul(weight, dx));
        sy = strlosc_scaled_add(sy, strlosc_scaled_mul(weight, dy));
    }
    *re = sx;
    *im = sy;
}

static bool strlosc_couple(const STRLOSC_ROTATION *rotations, const cs_float *weights,
                           const cs_float *amps, size_t n, size_t count,
                           cs_double *re, cs_double *im)
{
    const STRLOSC_ROTATION *state = &rotations[n];
    if (state->scaled_projection) return false;
    cs_double cx = FL(0.0), cy = FL(0.0);
    for (size_t j = 0; j < count; j++) {
        const cs_double w = weights[j];
        if (w == FL(0.0) || j == n || amps[j] == FL(0.0)) continue;
        const STRLOSC_ROTATION *other = &rotations[j];
        if (other->scaled_projection || !strlosc_in_working_range(w))
            return false;
        const cs_double dx = other->projected_re - state->projected_re;
        const cs_double dy = other->projected_im - state->projected_im;
        const cs_double nx = fmaf(w, dx, cx), ny = fmaf(w, dy, cy);
        if (FABS(nx) < FL(0x1p-16) * FABS(cx) || FABS(ny) < FL(0x1p-16) * FABS(cy))
            return false;
        cx = nx;
        cy = ny;
    }
    *re = cx;
    *im = cy;
    return true;
}

static bool strlosc_mix_inputs(const cs_float *gains, const cs_float *forces,
                               size_t stride, size_t count, cs_double *result)
{
    cs_double sum = FL(0.0);
    for (size_t m = 0; m < count; m++) {
        const cs_double gain = gains[m];
        if (gain == FL(0.0)) continue;
        const cs_double input = forces[m * stride];
        if (!strlosc_in_working_range(gain) || !strlosc_in_working_range(input))
            return false;
        const cs_double next = fmaf(gain, input, sum);
        if (FABS(next) < FL(0x1p-16) * FABS(sum)) return false;
        sum = next;
    }
    *result = sum;
    return true;
}
#endif

static int32_t strlosc_arr_perf_helper(CSOUND *csound, OPDS *h, ARRAYDAT *real, ARRAYDAT *imag, cs_double *buffer_in, const ARRAYDAT *amp, const ARRAYDAT *freq, const ARRAYDAT *beta, const ARRAYDAT *lambda, const ARRAYDAT *forces, const ARRAYDAT *gains, const ARRAYDAT *weights, const cs_float k, bool *prev_reset, size_t n_osc, const cs_float *enable, const cs_float *reset, size_t n_forces) {
    if (UNLIKELY(!strlosc_params_ok(n_osc, amp, freq, beta, lambda))) {
        return csound->PerfError(csound, h, "[strlosc] amp, freq, lambda and beta must keep length N\n");
    }

    /* W and G may still be empty (a producer that has not filled them yet):
       then there is no coupling / no forcing. Once filled they are read with
       stride N and M, so their shape is checked at every k-cycle. */
    const bool has_weights = !strlosc_array_empty(weights);
    if (UNLIKELY(has_weights && !strlosc_matrix_ok(weights, n_osc, n_osc))) {
        return csound->PerfError(csound, h, "[strlosc] array of weights must be 2-D of size NxN\n");
    }

    const bool has_gains = forces != NULL && !strlosc_array_empty(gains);
    if (UNLIKELY(has_gains && !strlosc_matrix_ok(gains, n_osc, n_forces))) {
        return csound->PerfError(csound, h, "[strlosc] gains must be a 2-D array of size N x M (oscillators x forces)\n");
    }

    bool advance = *enable != FL(0.0);
    bool curr_reset = *reset != FL(0.0);
    bool trig = curr_reset && !*prev_reset;
    *prev_reset = curr_reset;

    cs_double *buffer = buffer_in;

#ifdef USE_FLOAT
    STRLOSC_ROTATION *rotations = (void *)(buffer + n_osc * 4);
#endif
    for (size_t i = 0; i < n_osc; i++) {
        if (trig || !isfinite(buffer[i * 2]) || !isfinite(buffer[i * 2 + 1])) {
            buffer[i * 2] = buffer[n_osc * 2 + i] * STRLOSC_COS(buffer[n_osc * 3 + i]);
            buffer[i * 2 + 1] = buffer[n_osc * 2 + i] * STRLOSC_SIN(buffer[n_osc * 3 + i]);
#ifdef USE_FLOAT
            STRLOSC_ROTATION *rotation = &rotations[i];
            STRLOSC_RESET();
#endif
        }
    }

    uint32_t ksmps = h->insdshead->ksmps;
    uint32_t offset = h->insdshead->ksmps_offset;
    uint32_t early = h->insdshead->ksmps_no_end;
    cs_float *re = real->data;
    cs_float *im = imag->data;
    cs_double dt = (cs_double)1 / h->insdshead->esr;

    size_t stride = real->arrayMemberSize / sizeof(cs_float);

    size_t n_samples = (size_t) ksmps;
    if (offset > 0) {
        for (size_t i = 0; i < n_osc; i++) {
            memset(re + i * stride, 0, sizeof(cs_float) * offset);
            memset(im + i * stride, 0, sizeof(cs_float) * offset);
        }
    }

    if (early > 0) {
        n_samples -= early;
        for (size_t i = 0; i < n_osc; i++) {
            memset(re + i * stride + n_samples, 0, sizeof(cs_float) * early);
            memset(im + i * stride + n_samples, 0, sizeof(cs_float) * early);
        }
    }

    cs_float *amps = amp->data;
    cs_float *freqs = freq->data;
    cs_float *lam = lambda->data;
    cs_float *betas = beta->data;

#ifdef USE_FLOAT
    const bool coupled = advance && k != FL(0.0) && has_weights;
    const bool forced = has_gains;
    const size_t force_stride = forced ? forces->arrayMemberSize / sizeof(cs_float) : 0;
    const bool large_k = coupled && !strlosc_in_working_range(k);
    const cs_double coupling_step = k * dt;
    for (size_t n = 0; n < n_osc; n++)
        strlosc_prepare(&rotations[n], freqs[n], h->insdshead->esr, lam[n], dt);

    for (size_t i = offset; i < n_samples; i++) {
        for (size_t n = 0; n < n_osc; n++) {
            if (amps[n] == FL(0.0)) {
                re[n * stride + i] = im[n * stride + i] = FL(0.0);
                continue;
            }

            STRLOSC_ROTATION *state = &rotations[n];
            strlosc_project(state, buffer[n * 2], buffer[n * 2 + 1],
                            &re[n * stride + i], &im[n * stride + i]);
            if (coupled) {
                state->scaled_projection =
                    (state->re_exp || state->im_exp ||
                     !strlosc_in_working_range(state->projected_re) ||
                     !strlosc_in_working_range(state->projected_im));
            }
        }
        if (!advance) continue;

        /* Gather every impulse before any oscillator advances. Wide
           recomputation sees the same states and keeps force and coupling
           contributions together until after cancellation. */
        for (size_t n = 0; n < n_osc; n++) {
            if (amps[n] == FL(0.0)) continue;
            STRLOSC_ROTATION *state = &rotations[n];
            const cs_float *row = coupled ? weights->data + n * n_osc : NULL;
            const cs_float *g = forced ? gains->data + n * n_forces : NULL;
            const cs_float *f = forced ? forces->data + i : NULL;
            const cs_double amp = FABS(amps[n]), beta = betas[n];
            cs_double cx = FL(0.0), cy = FL(0.0), fx = FL(0.0);
            bool wide = strlosc_needs_scaling(state, buffer[n * 2], buffer[n * 2 + 1],
                                              amp, beta);
            if (coupled && !wide)
                wide = large_k || !strlosc_couple(rotations, row, amps, n, n_osc, &cx, &cy);
            if (forced && !wide)
                wide = !strlosc_mix_inputs(g, f, force_stride, n_forces, &fx);
            if (!wide) {
                cx *= coupling_step;
                cy *= coupling_step;
                const cs_double sum = fmaf(fx, dt, cx);
                wide = FABS(sum) < FL(0x1p-16) * FABS(cx);
                state->impulse_re.hi = sum;
                state->impulse_im.hi = cy;
            }
            state->scaled_impulse = wide;
            if (UNLIKELY(wide)) {
                STRLOSC_SCALED rx = {0}, ry = {0};
                if (coupled) {
                    const STRLOSC_SCALED k_scale = STRLOSC_SCALED_FLOAT(k);
                    strlosc_couple_scaled(buffer, rotations, row, amps, n, n_osc, &rx, &ry);
                    rx = strlosc_scaled_mul(rx, k_scale);
                    ry = strlosc_scaled_mul(ry, k_scale);
                }
                if (forced)
                    rx = strlosc_scaled_add(rx, strlosc_force_mix(g, f, force_stride, n_forces));
                const STRLOSC_SCALED seconds = STRLOSC_SCALED_FLOAT(dt);
                state->impulse_re = strlosc_scaled_mul(rx, seconds);
                state->impulse_im = strlosc_scaled_mul(ry, seconds);
            }
        }
        for (size_t n = 0; n < n_osc; n++) {
            if (amps[n] == FL(0.0)) continue;
            STRLOSC_ROTATION *state = &rotations[n];
            const cs_double amp = FABS(amps[n]), beta = betas[n];
            cs_double *x = &buffer[n * 2], *y = &buffer[n * 2 + 1];
            if (UNLIKELY(state->scaled_impulse && state->valid_step)) {
                strlosc_scaled_step(state, x, y, amp, beta, dt,
                                    state->impulse_re, state->impulse_im);
            } else {
                strlosc_float_step(state, x, y, amp, beta, FL(0.5) * dt * beta,
                                   state->impulse_re.hi, state->impulse_im.hi);
            }
        }
    }
#else
    size_t r_offset = n_osc * 4;
    /* per-oscillator factor of the exact radial step, see the scalar variant */
    size_t e_offset = n_osc * 8;
    for (size_t n = 0; n < n_osc; n++) {
        buffer[r_offset + n * 2] = cos(TWOPI * (cs_double) freqs[n] * dt);
        buffer[r_offset + n * 2 + 1] = sin(TWOPI * (cs_double) freqs[n] * dt);
        buffer[e_offset + n] = exp(-2.0 * (cs_double) lam[n] * dt);
    }

    bool coupled = advance && k != 0.0 && has_weights;

    cs_double *cpl = buffer + n_osc * 6;

    bool forced = has_gains;
    size_t force_stride = 0;
    if (forced) {
        force_stride = forces->arrayMemberSize / sizeof(cs_float);
    }

    for (size_t i = offset; i < n_samples; i++) {
        if (coupled) {
            for (size_t n = 0; n < n_osc; n++) {
                cs_double cx = 0.0;
                cs_double cy = 0.0;
                if (amps[n] != FL(0.0)) {
                    cs_double xcpl = buffer[n * 2];
                    cs_double ycpl = buffer[n * 2 + 1];
                    for (size_t j = 0; j < n_osc; j++) {
                        cs_double w = (cs_double) weights->data[n * n_osc + j];
                        if (w == 0.0 || j == n || amps[j] == 0.0) { continue; }
                        cx += w * (buffer[j * 2] - xcpl);
                        cy += w * (buffer[j * 2 + 1] - ycpl);

                    }
                }
                cpl[n * 2] = cx * k * dt;
                cpl[n * 2 + 1] = cy * k * dt;
            }
        }
        for (size_t n = 0; n < n_osc; n++) {
            cs_double rot_c = buffer[r_offset + n * 2];
            cs_double rot_s = buffer[r_offset + n * 2 + 1];
            cs_double e = buffer[e_offset + n];
            cs_double x = buffer[n * 2];
            cs_double y = buffer[n * 2 + 1];

            cs_double a_square = (cs_double) (amps[n] * amps[n]);
            if (a_square == 0.0) {
                re[n * stride + i] = FL(0.0);
                im[n * stride + i] = FL(0.0);
                continue;
            }

            re[n * stride + i] = (cs_float) x;
            im[n * stride + i] = (cs_float) y;
            if (advance) {
                if (coupled) {
                    x += cpl[n * 2];
                    y += cpl[n * 2 + 1];
                }

                if (forced) {
                    const cs_float *g_row = gains->data + n * n_forces;
                    cs_double fx = 0.0;
                    for (size_t m = 0; m < n_forces; m++) {
                        cs_double gm = (cs_double) g_row[m];
                        if (gm == 0.0) { continue; }
                        fx += gm * (cs_double) forces->data[m * force_stride + i];
                    }
                    x += fx * dt;
                }

                cs_double r_square = x * x + y * y;
                cs_double g = sqrt(a_square / (r_square * (1.0 - e) + a_square * e));
                x *= g;
                y *= g;
                /* (Cayley form, no trig per sample) */
                cs_double t = 0.5 * (cs_double) betas[n] * (a_square - r_square) * dt;
                cs_double inv = 1.0 / (1.0 + t * t);
                cs_double sh_c = (1.0 - t * t) * inv;
                cs_double sh_s = 2.0 * t * inv;
                cs_double xs = sh_c * x - sh_s * y;
                cs_double ys = sh_s * x + sh_c * y;

                x = rot_c * xs - rot_s * ys;
                y = rot_s * xs + rot_c * ys;
            }

            buffer[n * 2] = x;
            buffer[n * 2 + 1] = y;
        }
    }
#endif

    return OK;
}


int32_t strlosc_init(CSOUND *csound, STRLOSC *p) {
    return strlosc_init_helper(csound, &p->state_re, &p->state_im, p->amp_init, p->phase_init, &p->start_amp, &p->start_phase, &p->prev_reset STRLOSC_EXTRA(p));
}

int32_t strlosc_perf(CSOUND *csound, STRLOSC *p) {
    return strlosc_perf_helper(&p->h, p->real, p->imag, p->amp, p->freq, p->lambda, p->beta, &p->state_re, &p->state_im, &p->start_amp, &p->start_phase, p->enable, p->reset, &p->prev_reset, NULL, NULL STRLOSC_EXTRA(p));
}

int32_t strlosc_forced_init(CSOUND *csound, STRLOSC_FORCE *p) {
    return strlosc_init_helper(csound, &p->state_re, &p->state_im, p->amp_init, p->phase_init, &p->start_amp, &p->start_phase, &p->prev_reset STRLOSC_EXTRA(p));
}

int32_t strlosc_forced_perf(CSOUND *csound, STRLOSC_FORCE *p) {
    return strlosc_perf_helper(&p->h, p->real, p->imag, p->amp, p->freq, p->lambda, p->beta, &p->state_re, &p->state_im, &p->start_amp, &p->start_phase, p->enable, p->reset, &p->prev_reset, p->force, p->gain STRLOSC_EXTRA(p));
}

int32_t strlosc_arr_deinit(CSOUND *csound, STRLOSC_ARR *p) {
    return strlosc_arr_deinit_helper(csound, &p->buffer);
}

int32_t strlosc_arr_init(CSOUND *csound, STRLOSC_ARR *p) {
    return strlosc_arr_init_helper(csound, &p->h, p->real, p->imag, &p->buffer, p->amp, p->freq, p->beta, p->lambda, NULL, NULL, p->weights, p->amp_init, p->phase_init, &p->prev_reset, &p->n_osc, NULL);
}

int32_t strlosc_arr_perf(CSOUND *csound, STRLOSC_ARR *p) {
    return strlosc_arr_perf_helper(csound, &p->h, p->real, p->imag, p->buffer, p->amp, p->freq, p->beta, p->lambda, NULL, NULL, p->weights, *p->k, &p->prev_reset, p->n_osc, p->enable, p->reset, 0);
}

int32_t strlosc_forced_arr_deinit(CSOUND *csound, STRLOSC_FORCE_ARR *p) {
    return strlosc_arr_deinit_helper(csound, &p->buffer);
}

int32_t strlosc_forced_arr_init(CSOUND *csound, STRLOSC_FORCE_ARR *p) {
    return strlosc_arr_init_helper(csound, &p->h, p->real, p->imag, &p->buffer, p->amp, p->freq, p->beta, p->lambda, p->forces, p->gains, p->weights, p->amp_init, p->phase_init, &p->prev_reset, &p->n_osc, &p->n_forces);
}

int32_t strlosc_forced_arr_perf(CSOUND *csound, STRLOSC_FORCE_ARR *p) {
    return strlosc_arr_perf_helper(csound, &p->h, p->real, p->imag, p->buffer, p->amp, p->freq, p->beta, p->lambda, p->forces, p->gains, p->weights, *p->k, &p->prev_reset, p->n_osc, p->enable, p->reset, p->n_forces);
}

#define S(x) sizeof(x)

static OENTRY strl[] = {
    { "strlosc",      S(STRLOSC),           0, "aa",     "kkkkpoPO",                           (SUBR) strlosc_init,            (SUBR) strlosc_perf,            NULL                             },
    { "strlosc.arr",  S(STRLOSC_ARR),       0, "a[]a[]", "k[]k[]k[]k[]k[][]ki[]i[]PO",         (SUBR) strlosc_arr_init,        (SUBR) strlosc_arr_perf,        (SUBR) strlosc_arr_deinit        },
    { "strlfosc",     S(STRLOSC_FORCE),     0, "aa",     "kkkkakpoPO",                         (SUBR) strlosc_forced_init,     (SUBR) strlosc_forced_perf,     NULL                             },
    { "strlfosc.arr", S(STRLOSC_FORCE_ARR), 0, "a[]a[]", "k[]k[]k[]k[]k[][]ka[]k[][]i[]i[]PO", (SUBR) strlosc_forced_arr_init, (SUBR) strlosc_forced_arr_perf, (SUBR) strlosc_forced_arr_deinit }
};

int32_t strlosc_init_(CSOUND *csound) {
    return csound->AppendOpcodes(csound, &(strl[0]), (int32_t) (sizeof(strl) / sizeof(OENTRY)));
}
