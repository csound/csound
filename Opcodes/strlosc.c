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

   N is taken from W, which must be N x N. amp, freq, lambda, beta, amp0 and
   phs must be 1-D arrays of length N; they have the same meaning as in the
   single oscillator, per oscillator. amp0 and phs are required (Csound has
   no optional array arguments). Oscillators that start identical stay
   identical, so spread the initial phases.

   W:k[][]  coupling weights. W[j][k] is how strongly oscillator j receives
            from oscillator k (row = receiver), so W need not be symmetric.
            The diagonal is ignored. Values can change at k-rate; the size is
            fixed at init.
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

   The amp, freq, lambda and beta arrays are checked at every k-cycle:
   shortening one of them during performance is a performance error.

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
            output is exactly that of strlosc. Values can change at k-rate;
            the size is fixed at init. The single variant is the 1 x 1 case.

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

#include "csound.h"
#include "coreDefs.h"
#include "csound_types.h"
#include "stdopcod.h"
#include "strlosc.h"
#include "arrays.h"
#include "arrays_internal.h"
#include "sysdep.h"
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static int32_t strlosc_init_helper(CSOUND *csound, cs_float64 *re, cs_float64 *im, const cs_float *amp_init, const cs_float *phase_init, cs_float64 *start_amp, cs_float64 *start_phase, bool *prev_reset) {
    if (*amp_init < FL(0.0)) {
        return csound->InitError(csound, "[strlosc] initial amplitude must be >= 0\n");
    }

    cs_float64 amp = (cs_float64) *amp_init;
    cs_float64 phase = (fmod((cs_float64) *phase_init, TWOPI));
    if (phase < 0.0) { phase += TWOPI; }
    *re = amp * cos(phase);
    *im = amp * sin(phase);
    *start_amp = amp;
    *start_phase = phase;
    *prev_reset = false;
    return OK;
}

static int32_t strlosc_perf_helper(OPDS *h, cs_float *real, cs_float *imag, const cs_float *a, const cs_float *f, const cs_float *l, const cs_float *b,  cs_float64 *state_re, cs_float64 *state_im, const cs_float64 *start_amp, const cs_float64 *start_phase, const cs_float *enable, const cs_float *reset, bool *prev_reset, const cs_float *force, const cs_float *gain) {
    bool advance = *enable != FL(0.0);
    bool curr_reset = *reset != FL(0.0);
    bool trig = curr_reset && !*prev_reset;
    *prev_reset = curr_reset;

    if (trig || !isfinite(*state_re) || !isfinite(*state_im)) {
        *state_re = *start_amp * cos(*start_phase);
        *state_im = *start_amp * sin(*start_phase);
    }

    uint32_t ksmps = h->insdshead->ksmps;
    uint32_t offset = h->insdshead->ksmps_offset;
    uint32_t early = h->insdshead->ksmps_no_end;
    cs_float *re = real;
    cs_float *im = imag;
    cs_float64 dt = 1.0 / (cs_float64) h->insdshead->esr;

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

    cs_float64 amp = (cs_float64) *a;
    cs_float64 a_square = amp * amp;
    if (a_square == 0.0) {
        if (n_samples > offset) {
            memset(re + offset, 0, sizeof(cs_float) * (n_samples - offset));
            memset(im + offset, 0, sizeof(cs_float) * (n_samples - offset));
        }
        return OK;
    }
    cs_float64 freq = (cs_float64) *f;
    cs_float64 lam = (cs_float64) *l;
    cs_float64 beta = (cs_float64) *b;
    cs_float64 x = *state_re;
    cs_float64 y = *state_im;

    /* base rotation by omega * dt, exact and constant over the block */
    cs_float64 rot_c = cos(TWOPI * freq * dt);
    cs_float64 rot_s = sin(TWOPI * freq * dt);

    bool forced = gain != NULL && force != NULL;
    cs_float64 fdt = 0.0;
    if (forced) {
        fdt = (cs_float64) *gain * dt;
        forced = fdt != 0.0;
    }

    /* exact radial step: |z|^2 follows a logistic equation, solved in
       closed form; e is constant over the block */
    cs_float64 e = exp(-2.0 * lam * dt);

    for (size_t i = offset; i < n_samples; i++) {
        re[i] = (cs_float) x;
        im[i] = (cs_float) y;
        if (advance) {
            if (forced) {
                x += fdt * (cs_float64) force[i];
            }

            cs_float64 r_square = x * x + y * y;
            cs_float64 g = sqrt(a_square / (r_square * (1.0 - e) + a_square * e));
            x *= g;
            y *= g;
            /* (Cayley form, no trig per sample) */
            cs_float64 t = 0.5 * beta * (a_square - r_square) * dt;
            cs_float64 inv = 1.0 / (1.0 + t * t);
            cs_float64 sh_c = (1.0 - t * t) * inv;
            cs_float64 sh_s = 2.0 * t * inv;
            cs_float64 xs = sh_c * x - sh_s * y;
            cs_float64 ys = sh_s * x + sh_c * y;

            x = rot_c * xs - rot_s * ys;
            y = rot_s * xs + rot_c * ys;
        }
    }

    *state_re = x;
    *state_im = y;

    return OK;
}

static int32_t strlosc_arr_deinit_helper(CSOUND *csound, cs_float64 **buffer) {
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

static int32_t strlosc_arr_init_helper(CSOUND *csound, OPDS *h, ARRAYDAT *real, ARRAYDAT *imag, cs_float64 **buffer_in, const ARRAYDAT *amp, const ARRAYDAT *freq, const ARRAYDAT *beta, const ARRAYDAT *lambda, const ARRAYDAT *forces, const ARRAYDAT *gains, const ARRAYDAT *weights, const ARRAYDAT *amp_init, const ARRAYDAT *phase_init, bool *prev_reset, size_t *n_osc, size_t *n_forces) {
    if (*buffer_in != NULL) {
        csound->Free(csound, *buffer_in);
        *buffer_in = NULL;
    }

    if (weights == NULL || weights->data == NULL || weights->sizes == NULL) {
        return csound->InitError(csound, "[strlosc] wrong array of weights\n");
    }

    if (weights->dimensions != 2 || weights->sizes[0] <= 0 || weights->sizes[1] <= 0 || weights->sizes[0] != weights->sizes[1]) {
        return csound->InitError(csound, "[strlosc] array of weights must be 2-D of size NxN with N > 0\n");
    }

    size_t n = (size_t) weights->sizes[0];

    size_t number_of_forces = 0;
    if (forces != NULL && gains != NULL) {
        if (forces->data == NULL || forces->sizes == NULL || forces->dimensions != 1 || forces->sizes[0] <= 0) {
            return csound->InitError(csound, "[strlosc] forces must be a 1-D array of M > 0 signals\n");
        }

        number_of_forces = (size_t) forces->sizes[0];
        if (gains->data == NULL || gains->sizes == NULL || gains->dimensions != 2 ||
            gains->sizes[0] <= 0 || gains->sizes[1] <= 0 ||
            (size_t) gains->sizes[0] != n || (size_t) gains->sizes[1] != number_of_forces) {
            return csound->InitError(csound, "[strlosc] gains must be a 2-D array of size N x M (oscillators x forces)\n");
        }
    }

    if (!strlosc_params_ok(n, amp, freq, beta, lambda)) {
        return csound->InitError(csound, "[strlosc] amp, freq, lambda and beta must be 1-D arrays of length N\n");
    }

    if (!strlosc_vector_ok(amp_init, n)) {
        return csound->InitError(csound, "[strlosc] initial amps must be a 1-D array of length N\n");
    }

    if (!strlosc_vector_ok(phase_init, n)) {
        return csound->InitError(csound, "[strlosc] initial phases must be a 1-D array of length N\n");
    }

    for (size_t i = 0; i < n; i++) {
        if (amp_init->data[i] < FL(0.0)) {
            return csound->InitError(csound, "[strlosc] values inside amp init must be >= 0.0\n");
        }
    }

    cs_float64 *buffer = csound->Calloc(csound, sizeof(cs_float64) * (n * 9));
    if (buffer == NULL) {
        return csound->InitError(csound, "[strlosc] internal error: memory allocation failed\n");
    }

    /* a reused instance may need more samples per array element */
    if (real->data != NULL &&
        (size_t) real->arrayMemberSize < h->insdshead->ksmps * sizeof(cs_float)) {
        csound_free_array_storage(csound, real);
    }
    if (imag->data != NULL &&
        (size_t) imag->arrayMemberSize < h->insdshead->ksmps * sizeof(cs_float)) {
        csound_free_array_storage(csound, imag);
    }

    if (tabinit(csound, real, (int32_t) n, h->insdshead) != OK || tabinit(csound, imag, (int32_t) n, h->insdshead) != OK) {
        csound->Free(csound, buffer);
        return csound_array_init_resize_error(csound);
    }

    for (size_t i = 0; i < n; i++) {
        cs_float64 amp = (cs_float64) amp_init->data[i];
        cs_float64 phs = (cs_float64) phase_init->data[i];
        phs = fmod(phs, TWOPI);
        if (phs < 0.0) { phs += TWOPI; }
        buffer[i * 2] = amp * cos(phs);
        buffer[i * 2 + 1] = amp * sin(phs);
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

static int32_t strlosc_arr_perf_helper(CSOUND *csound, OPDS *h, ARRAYDAT *real, ARRAYDAT *imag, cs_float64 *buffer_in, const ARRAYDAT *amp, const ARRAYDAT *freq, const ARRAYDAT *beta, const ARRAYDAT *lambda, const ARRAYDAT *forces, const ARRAYDAT *gains, const ARRAYDAT *weights, const cs_float k, bool *prev_reset, size_t n_osc, const cs_float *enable, const cs_float *reset, size_t n_forces) {
    if (UNLIKELY(!strlosc_params_ok(n_osc, amp, freq, beta, lambda))) {
        return csound->PerfError(csound, h, "[strlosc] amp, freq, lambda and beta must keep length N\n");
    }

    bool advance = *enable != FL(0.0);
    bool curr_reset = *reset != FL(0.0);
    bool trig = curr_reset && !*prev_reset;
    *prev_reset = curr_reset;

    cs_float64 *buffer = buffer_in;

    for (size_t i = 0; i < n_osc; i++) {
        if (trig || !isfinite(buffer[i * 2]) || !isfinite(buffer[i * 2 + 1])) {
            buffer[i * 2] = buffer[n_osc * 2 + i] * cos(buffer[n_osc * 3 + i]);
            buffer[i * 2 + 1] = buffer[n_osc * 2 + i] * sin(buffer[n_osc * 3 + i]);
        }
    }

    uint32_t ksmps = h->insdshead->ksmps;
    uint32_t offset = h->insdshead->ksmps_offset;
    uint32_t early = h->insdshead->ksmps_no_end;
    cs_float *re = real->data;
    cs_float *im = imag->data;
    cs_float64 dt = 1.0 / (cs_float64) h->insdshead->esr;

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

    size_t r_offset = n_osc * 4;
    /* per-oscillator factor of the exact radial step, see the scalar variant */
    size_t e_offset = n_osc * 8;
    for (size_t n = 0; n < n_osc; n++) {
        buffer[r_offset + n * 2] = cos(TWOPI * (cs_float64) freqs[n] * dt);
        buffer[r_offset + n * 2 + 1] = sin(TWOPI * (cs_float64) freqs[n] * dt);
        buffer[e_offset + n] = exp(-2.0 * (cs_float64) lam[n] * dt);
    }

    bool coupled = advance && k != 0.0;

    cs_float64 *cpl = buffer + n_osc * 6;

    bool forced = gains != NULL && forces != NULL;
    size_t force_stride = 0;
    if (forced) {
        force_stride = forces->arrayMemberSize / sizeof(cs_float);
    }

    for (size_t i = offset; i < n_samples; i++) {
        if (coupled) {
            for (size_t n = 0; n < n_osc; n++) {
                cs_float64 cx = 0.0;
                cs_float64 cy = 0.0;
                if (amps[n] != FL(0.0)) {
                    cs_float64 xcpl = buffer[n * 2];
                    cs_float64 ycpl = buffer[n * 2 + 1];
                    for (size_t j = 0; j < n_osc; j++) {
                        cs_float64 w = (cs_float64) weights->data[n * n_osc + j];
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
            cs_float64 rot_c = buffer[r_offset + n * 2];
            cs_float64 rot_s = buffer[r_offset + n * 2 + 1];
            cs_float64 e = buffer[e_offset + n];
            cs_float64 x = buffer[n * 2];
            cs_float64 y = buffer[n * 2 + 1];

            cs_float64 a_square = (cs_float64) (amps[n] * amps[n]);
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
                    cs_float64 fx = 0.0;
                    for (size_t m = 0; m < n_forces; m++) {
                        cs_float64 gm = (cs_float64) g_row[m];
                        if (gm == 0.0) { continue; }
                        fx += gm * (cs_float64) forces->data[m * force_stride + i];
                    }
                    x += fx * dt;
                }

                cs_float64 r_square = x * x + y * y;
                cs_float64 g = sqrt(a_square / (r_square * (1.0 - e) + a_square * e));
                x *= g;
                y *= g;
                /* (Cayley form, no trig per sample) */
                cs_float64 t = 0.5 * (cs_float64) betas[n] * (a_square - r_square) * dt;
                cs_float64 inv = 1.0 / (1.0 + t * t);
                cs_float64 sh_c = (1.0 - t * t) * inv;
                cs_float64 sh_s = 2.0 * t * inv;
                cs_float64 xs = sh_c * x - sh_s * y;
                cs_float64 ys = sh_s * x + sh_c * y;

                x = rot_c * xs - rot_s * ys;
                y = rot_s * xs + rot_c * ys;
            }

            buffer[n * 2] = x;
            buffer[n * 2 + 1] = y;
        }
    }

    return OK;
}


int32_t strlosc_init(CSOUND *csound, STRLOSC *p) {
    return strlosc_init_helper(csound, &p->state_re, &p->state_im, p->amp_init, p->phase_init, &p->start_amp, &p->start_phase, &p->prev_reset);
}

int32_t strlosc_perf(CSOUND *csound, STRLOSC *p) {
    return strlosc_perf_helper(&p->h, p->real, p->imag, p->amp, p->freq, p->lambda, p->beta, &p->state_re, &p->state_im, &p->start_amp, &p->start_phase, p->enable, p->reset, &p->prev_reset, NULL, NULL);
}

int32_t strlosc_forced_init(CSOUND *csound, STRLOSC_FORCE *p) {
    return strlosc_init_helper(csound, &p->state_re, &p->state_im, p->amp_init, p->phase_init, &p->start_amp, &p->start_phase, &p->prev_reset);
}

int32_t strlosc_forced_perf(CSOUND *csound, STRLOSC_FORCE *p) {
    return strlosc_perf_helper(&p->h, p->real, p->imag, p->amp, p->freq, p->lambda, p->beta, &p->state_re, &p->state_im, &p->start_amp, &p->start_phase, p->enable, p->reset, &p->prev_reset, p->force, p->gain);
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
