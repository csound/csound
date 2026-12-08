/*
    strlosc.h:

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

#ifndef __STRLOSC_H
#define __STRLOSC_H

#include "csdl.h"
#include "csound.h"
#include "csound_types.h"
#include <stddef.h>
#include <stdint.h>

#ifdef USE_FLOAT
typedef struct {
    cs_double hi, lo;
    int exponent;
} STRLOSC_SCALED;

typedef struct {
    uint64_t phase, step;
    cs_double re_error, im_error;
    int re_exp, im_exp;
    cs_double cosine, sine;
    cs_double projected_re, projected_im;
    STRLOSC_SCALED impulse_re, impulse_im;
    bool scaled_projection, scaled_impulse;
    cs_double sample_rate, lambda, decay_time, delta, pole;
    bool valid_step;
} STRLOSC_ROTATION;
#endif


typedef struct {
    OPDS h;
    // outputs
    cs_float *real;
    cs_float *imag;
    // inputs
    cs_float *amp;
    cs_float *freq;
    cs_float *lambda;
    cs_float *beta;
    cs_float *amp_init;
    cs_float *phase_init;
    cs_float *enable;
    cs_float *reset;
    // private
    cs_double state_re;
    cs_double state_im;
    cs_double start_amp;
    cs_double start_phase;
#ifdef USE_FLOAT
    STRLOSC_ROTATION rotation;
#endif
    bool prev_reset;
} STRLOSC;

typedef struct {
    OPDS h;
    // outputs
    cs_float *real;
    cs_float *imag;
    // inputs
    cs_float *amp;
    cs_float *freq;
    cs_float *lambda;
    cs_float *beta;
    cs_float *force; // a-rate
    cs_float *gain;  // k-rate
    cs_float *amp_init;
    cs_float *phase_init;
    cs_float *enable;
    cs_float *reset;
    // private
    cs_double state_re;
    cs_double state_im;
    cs_double start_amp;
    cs_double start_phase;
#ifdef USE_FLOAT
    STRLOSC_ROTATION rotation;
#endif
    bool prev_reset;
} STRLOSC_FORCE;

typedef struct {
    OPDS h;
    // outputs
    ARRAYDAT *real;
    ARRAYDAT *imag;
    // inputs
    ARRAYDAT *amp;
    ARRAYDAT *freq;
    ARRAYDAT *lambda;
    ARRAYDAT *beta;
    ARRAYDAT *weights; // matrix NxN
    cs_float *k;       // coupling factor
    ARRAYDAT *amp_init;
    ARRAYDAT *phase_init;
    cs_float *enable;
    cs_float *reset;
    // private
    cs_double *buffer; // state re/im | initial amp | initial phase | rotation | cx/cy
    bool prev_reset;
    size_t n_osc;
} STRLOSC_ARR;

typedef struct {
    OPDS h;
    // outputs
    ARRAYDAT *real;
    ARRAYDAT *imag;
    // inputs
    ARRAYDAT *amp;
    ARRAYDAT *freq;
    ARRAYDAT *lambda;
    ARRAYDAT *beta;
    ARRAYDAT *weights; // matrix NxN
    cs_float *k;       // coupling factor
    ARRAYDAT *forces;  // a-rate, M signals
    ARRAYDAT *gains;   // k-rate, N x M (row = oscillator, col = force)
    ARRAYDAT *amp_init;
    ARRAYDAT *phase_init;
    cs_float *enable;
    cs_float *reset;
    // private
    cs_double *buffer; // state re/im | initial amp | initial phase | rotation | cx/cy
    bool prev_reset;
    size_t n_osc;
    size_t n_forces;
} STRLOSC_FORCE_ARR;


int32_t strlosc_init(CSOUND *csound, STRLOSC *p);
int32_t strlosc_perf(CSOUND *csound, STRLOSC *p);
int32_t strlosc_forced_init(CSOUND *csound, STRLOSC_FORCE *p);
int32_t strlosc_forced_perf(CSOUND *csound, STRLOSC_FORCE *p);
int32_t strlosc_arr_init(CSOUND *csound, STRLOSC_ARR *p);
int32_t strlosc_arr_perf(CSOUND *csound, STRLOSC_ARR *p);
int32_t strlosc_arr_deinit(CSOUND *csound, STRLOSC_ARR *p);
int32_t strlosc_forced_arr_init(CSOUND *csound, STRLOSC_FORCE_ARR *p);
int32_t strlosc_forced_arr_perf(CSOUND *csound, STRLOSC_FORCE_ARR *p);
int32_t strlosc_forced_arr_deinit(CSOUND *csound, STRLOSC_FORCE_ARR *p);

#endif
