/*
    remap.c:

    Copyright (C) 2026 Pasquale Mainolfi.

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
    remap - map a value onto an arbitrary curve defined by a breakpoint table.

    Given a table of breakpoints (xdata, ydata), remap returns the y matching
    the input x, interpolating between the two breakpoints that bracket it.
    The x table must be strictly increasing; both tables must hold at least
    two points and have the same length.

    SYNTAX

      y:k   = remap(x:k,   xdata:k[], ydata:k[], mode:i, bounds:i [, fill:i])
      y:k[] = remap(x:k[], xdata:k[], ydata:k[], mode:i, bounds:i [, fill:i])
      y:a   = remap(x:a,   xdata:k[], ydata:k[], mode:i, bounds:i [, fill:i])

    The two tables may be i- or k-rate arrays. When both are i-rate, the x
    table is checked to be strictly increasing once, at init; k-rate tables
    may be rewritten at any control period and are not scanned. The lengths
    are checked on every call whatever the rate, since another instrument
    can resize even a global i-rate array while the note runs.

    The output array may be one of the tables (ydata = remap(x, xdata,
    ydata, ...)): the whole input is then mapped through the table as it was
    before the call.

    imode - how to interpolate between the two bracketing breakpoints

      0  linear
      1  nearest      the y of the closer breakpoint
      2  previous     the y of the left breakpoint
      3  next         the y of the right breakpoint
      4  cubic        shape-preserving cubic (PCHIP, Fritsch-Carlson):
                      smooth, but without the overshoot a natural cubic
                      spline introduces, so a monotonic table stays monotonic

    ibounds - what to do when x falls outside the table

      0  error        raise a performance error and stop the instrument
      1  clamp        hold the first or the last y
      2  fill         output ifill
      3  extrapolate  carry on along the first or the last segment

    ifill - the value emitted when ibounds is 2. Optional, defaults to 0.

    IMPLEMENTATION NOTES

    The interval search is branchless, so its cost depends only on the table
    size and not on how the input moves through the table: an unsorted input
    array costs the same as a ramp.

    Cubic mode relies on PCHIP being a local scheme - the slope at a
    breakpoint depends only on the adjacent intervals - so the coefficients of
    a single segment are derived on demand rather than tabulating the whole
    curve. This keeps the opcode free of any auxiliary allocation even when
    the breakpoints change at k-rate. The array and audio versions rebuild the
    coefficients only when consecutive inputs cross into a different segment.
*/


#include "remap.h"
#include "Opcodes/stdopcod.h"
#include "arrays.h"
#include "coreDefs.h"
#include "csdl.h"
#include "csound_smoothing.h"
#include "csound.h"
#include "sysdep.h"
#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>


static int32_t check_vector(const ARRAYDAT *vec) {
    if (vec == NULL || vec->sizes == NULL || vec->sizes[0] < 2) {
        return NOTOK;
    }
    return OK;
}

static int32_t check_mode(int32_t mode) {
    int32_t is_valid_mode = mode >= REMAP_LINEAR && mode <= REMAP_CUBIC;
    if (!is_valid_mode) return NOTOK;
    return OK;
}

static int32_t check_bounds(int32_t bounds) {
    int32_t is_valid_bounds = bounds >= REMAP_ERROR && bounds <= REMAP_EXTRAPOLATE;
    if (!is_valid_bounds) return NOTOK;
    return OK;
}

/*
 * Largest i in [0, data_size - 2] with xdata[i] <= x.
 *
 * Branchless: the trip count depends only on data_size, so the loop is
 * perfectly predicted and the single data-dependent step compiles to a
 * conditional move. That makes the cost insensitive to the access pattern,
 * unlike a plain left/right binary search whose comparison branch mispredicts
 * on unsorted input.
 * Requires xdata[0] <= x <= xdata[data_size - 1].
 */
static int32_t find_interval(cs_float x, const cs_float *xdata, int32_t data_size) {
    int32_t base = 0;
    int32_t len = data_size - 1;

    while (len > 1) {
        const int32_t half = len >> 1;
        base += (x >= xdata[base + half]) ? half : 0;
        len -= half;
    }

    return base;
}

static void find_lerp_interval(LERP_INTERVAL *interval, cs_float x, const cs_float *xdata, const cs_float *ydata, int32_t data_size, INTERP_BOUNDS bounds) {

    if (x < xdata[0] || x > xdata[data_size - 1]) {
        switch (bounds) {
            case REMAP_ERROR:
                interval->bmode = REMAP_NOT_VALID;
                return;
            case REMAP_CLAMP:
                if (x < xdata[0]) {
                    interval->bmode = REMAP_CLAMP_LEFT;
                } else {
                    interval->bmode = REMAP_CLAMP_RIGHT;
                }
                return;
            case REMAP_FILL:
                interval->bmode = REMAP_FILL_VALUE;
                return;
            case REMAP_EXTRAPOLATE:
                if (x < xdata[0]) {
                    interval->x0 = xdata[0];
                    interval->x1 = xdata[1];
                    interval->y0 = ydata[0];
                    interval->y1 = ydata[1];
                    interval->index = 0;
                    interval->bmode = REMAP_EXTRAPOLATE_LEFT;
                } else {
                    interval->x0 = xdata[data_size - 2];
                    interval->x1 = xdata[data_size - 1];
                    interval->y0 = ydata[data_size - 2];
                    interval->y1 = ydata[data_size - 1];
                    interval->index = data_size - 2;
                    interval->bmode = REMAP_EXTRAPOLATE_RIGHT;
                }
                return;
        }
    }

    const int32_t left = find_interval(x, xdata, data_size);

    interval->x0 = xdata[left];
    interval->x1 = xdata[left + 1];
    interval->y0 = ydata[left];
    interval->y1 = ydata[left + 1];
    interval->index = left;
    interval->bmode = REMAP_VALID;
    return;
}


/*
 * LINEAR INTERPOLATION
 * y = (y0 (x1 - x) + y1 (x - x0)) / (x1 - x0)
 */
#ifdef USE_FLOAT
/* Extend the range of interpolation intermediates with an integer exponent.
   A second significand term retains rounding errors through cancellation. */
static REMAP_WIDE remap_wide(cs_float value)
{
    REMAP_WIDE out = {value, 0, 0};
    if (value != 0 && isfinite(value)) out.hi = frexpf(value, &out.exponent);
    return out;
}

static REMAP_WIDE remap_wnormalize(cs_float a, cs_float b, int exponent)
{
    CS_SMOOTH_ORDER
    cs_float large = FABS(a) >= FABS(b) ? a : b;
    cs_float small = FABS(a) >= FABS(b) ? b : a;
    CS_SMOOTH_ROUND(sum, large + small);
    CS_SMOOTH_ROUND(applied, sum - large);
    REMAP_WIDE out = remap_wide(sum);
    if (sum != 0 && isfinite(sum)) {
        out.lo = scalbnf(small - applied, -out.exponent);
        out.exponent += exponent;
    }
    return out;
}

static REMAP_WIDE remap_wadd(REMAP_WIDE a, REMAP_WIDE b)
{
    CS_SMOOTH_ORDER
    if (!isfinite(a.hi) || !isfinite(b.hi)) return remap_wide(a.hi + b.hi);
    if (a.hi == 0) return b;
    if (b.hi == 0) return a;
    if (a.exponent < b.exponent) {
        REMAP_WIDE tmp = a;
        a = b;
        b = tmp;
    }
    cs_float part = scalbnf(b.hi, b.exponent - a.exponent);
    cs_float small = scalbnf(b.lo, b.exponent - a.exponent);
    CS_SMOOTH_ROUND(sum, a.hi + part);
    CS_SMOOTH_ROUND(right, sum - a.hi);
    CS_SMOOTH_ROUND(left, sum - right);
    CS_SMOOTH_ROUND(left_error, a.hi - left);
    CS_SMOOTH_ROUND(right_error, part - right);
    CS_SMOOTH_ROUND(error, left_error + right_error);
    CS_SMOOTH_ROUND(carry, a.lo + small);
    return remap_wnormalize(sum, carry + error, a.exponent);
}

static REMAP_WIDE remap_wsub(REMAP_WIDE a, REMAP_WIDE b)
{
    b.hi = -b.hi;
    b.lo = -b.lo;
    return remap_wadd(a, b);
}

static REMAP_WIDE remap_wmul(REMAP_WIDE a, REMAP_WIDE b)
{
    CS_SMOOTH_ORDER
    CS_SMOOTH_ROUND(product, a.hi * b.hi);
    if (product == 0 || !isfinite(product)) return remap_wide(product);
    cs_float residual;
    CS_PRODUCT_RESIDUAL(residual, a.hi, b.hi, product);
    return remap_wnormalize(product, residual + a.hi * b.lo + a.lo * b.hi,
                            a.exponent + b.exponent);
}

static REMAP_WIDE remap_wdiv(REMAP_WIDE a, REMAP_WIDE b)
{
    CS_SMOOTH_ORDER
    CS_SMOOTH_ROUND(quotient, a.hi / b.hi);
    if (quotient == 0 || !isfinite(quotient)) return remap_wide(quotient);
    cs_float residual;
    CS_PRODUCT_RESIDUAL(residual, -quotient, b.hi, -a.hi);
    residual += a.lo - quotient * b.lo;
    return remap_wnormalize(quotient, residual / b.hi, a.exponent - b.exponent);
}

static cs_float remap_woutput(REMAP_WIDE value)
{
    return scalbnf(value.hi, value.exponent);
}

static CS_NOINLINE cs_float remap_wide_lerp(cs_float x, cs_float x0, cs_float x1,
                                          cs_float y0, cs_float y1)
{
    if (!isfinite(x) || !isfinite(x0) || !isfinite(x1) ||
        !isfinite(y0) || !isfinite(y1)) {
        return (y0 * (x1 - x) + y1 * (x - x0)) / (x1 - x0);
    }
    if (x0 != x1 && y0 == y1) return y0;
    REMAP_WIDE left = remap_wide(x0), right = remap_wide(x1);
    REMAP_WIDE a = remap_wide(y0), b = remap_wide(y1);
    REMAP_WIDE at = remap_wide(x);
    /* Expand the weighted numerator before rounding the distances. Sum
       its largest terms first so wide cancellations expose small terms. */
    REMAP_WIDE term[] = {
        remap_wmul(a, right), remap_wmul(b, at),
        remap_wmul(a, remap_wide(-x)), remap_wmul(b, remap_wide(-x0))
    };
    for (int i = 1; i < 4; ++i) {
        REMAP_WIDE next = term[i];
        int j = i;
        while (j > 0 && term[j - 1].exponent < next.exponent) {
            term[j] = term[j - 1];
            --j;
        }
        term[j] = next;
    }
    REMAP_WIDE sum = remap_wadd(remap_wadd(remap_wadd(term[0], term[1]), term[2]), term[3]);
    return remap_woutput(remap_wdiv(sum, remap_wsub(right, left)));
}

static cs_float lerp(cs_float x, cs_float x0, cs_float x1, cs_float y0, cs_float y1)
{
    cs_float width = x1 - x0;
    cs_float left = y0 * (x1 - x), right = y1 * (x - x0);
    cs_float sum = left + right;
    cs_float size = FABS(left) + FABS(right);
    if (LIKELY(isfinite(width) && isfinite(size) && FABS(width) >= 0x1p-90f &&
               size >= 0x1p-90f && FABS(sum) >= size * 0x1p-3f))
        return sum / width;
    return remap_wide_lerp(x, x0, x1, y0, y1);
}
#else
static cs_float64 lerp(cs_float64 x, cs_float64 x0, cs_float64 x1, cs_float64 y0, cs_float64 y1) {
    return (y0 * (x1 - x) + y1 * (x - x0)) / (x1 - x0);
}
#endif

/*
 * NEAREST INTERPOLATION
 *     | y0 if (x - x0) <= (x1 - x)
 * y = |
 *     | y1 if (x - x0) > (x1 - x)
 */
#ifdef USE_FLOAT
/* Recover the residual of a rounded difference. Subtract the larger term
   first so the recovery subtraction is exact, even near a breakpoint. */
static cs_float remap_diff_tail(cs_float a, cs_float b, cs_float difference) {
    if (FABS(a) < FABS(b)) {
        volatile cs_float applied = difference + b;
        return a - applied;
    }
    volatile cs_float applied = a - difference;
    return applied - b;
}

static CS_NOINLINE int32_t remap_nearest_wide(cs_float x, cs_float x0, cs_float x1) {
    cs_float left = x - x0;
    cs_float right = x1 - x;
    if (left != right) return left < right;
    if (!isfinite(left)) {
        /* A finite distance that overflowed is still smaller in magnitude
           than the distance to an infinite breakpoint. */
        int32_t left_infinite = !!isinf(x0), right_infinite = !!isinf(x1);
        return left_infinite == right_infinite ||
               left_infinite == (left < FL(0.0));
    }

    volatile cs_float rounded_left = left, rounded_right = right;
    return remap_diff_tail(x, x0, rounded_left) <=
           remap_diff_tail(x1, x, rounded_right);
}
#endif

static cs_float nearest(cs_float x, cs_float x0, cs_float x1, cs_float y0, cs_float y1) {
#ifdef USE_FLOAT
    cs_float twice = x + x;
    cs_float sum = x0 + x1;
    if (LIKELY(islessgreater(twice, sum)))
        return twice < sum ? y0 : y1;
    if (UNLIKELY(!isfinite(sum)))
        return remap_nearest_wide(x, x0, x1) ? y0 : y1;

    /* With ordered breakpoints the sign of their sum selects the endpoint
       with greater magnitude. Subtract it to recover the rounded sum's
       contribution from the smaller endpoint and resolve the tie. */
    cs_float larger = sum < FL(0.0) ? x0 : x1;
    cs_float smaller = sum < FL(0.0) ? x1 : x0;
    return smaller >= (twice - larger) ? y0 : y1;
#else
    return ((cs_double)x - x0) <= ((cs_double)x1 - x) ? y0 : y1;
#endif
}

/*
 * CUBIC PCHIP
 */
#ifdef USE_FLOAT
/* These comparisons are only used after choosing a finite data path. */
#define PCHIP_MIN(a, b) ((a) < (b) ? (a) : (b))
#define PCHIP_MAX(a, b) ((a) > (b) ? (a) : (b))

#if defined(FP_FAST_FMAF) || defined(__FP_FAST_FMAF) || defined(__FMA__) || \
    defined(__ARM_FEATURE_FMA) || defined(_M_ARM64) || \
    (defined(__riscv_flen) && __riscv_flen >= 32)
#define PCHIP_MADD(a, b, c) fmaf((a), (b), (c))
#define PCHIP_BUMP(u) fmaf(-(u), (u), (u))
#else
/* The surrounding interpolation uses monotone products and sums. Only
   u*(1-u) needs a different form when fused arithmetic is slow. */
#define PCHIP_MADD(a, b, c) (((a) * (b)) + (c))
static cs_float pchip_bump(cs_float u)
{
    CS_SMOOTH_ORDER
    /* Below a quarter, the rounded square grows by at most one step in
       u. Above it, the squared distance to one half only decreases. */
    if (u <= FL(0.25)) {
        CS_SMOOTH_ROUND(square, u * u);
        return u - square;
    }
    const cs_float complement = FL(0.5) - u;
    CS_SMOOTH_ROUND(square, complement * complement);
    return FL(0.25) - square;
}
#define PCHIP_BUMP(u) pchip_bump(u)
#endif

static cs_float pchip_endpoint(cs_float h0, cs_float h1, cs_float d0, cs_float d1)
{
    const cs_float m = ((FL(2.0) * h0 + h1) * d0 - h0 * d1) / (h0 + h1);
    if ((m > FL(0.0)) != (d0 > FL(0.0))) return FL(0.0);
    if ((d0 > FL(0.0)) != (d1 > FL(0.0)) && FABS(m) > FL(3.0) * FABS(d0))
        return FL(3.0) * d0;
    return m;
}

static cs_float pchip_interior(cs_float h0, cs_float h1, cs_float d0, cs_float d1)
{
    if (d0 == FL(0.0) || d1 == FL(0.0) || (d0 > FL(0.0)) != (d1 > FL(0.0)))
        return FL(0.0);
    const cs_float w0 = FL(2.0) * h1 + h0, w1 = h1 + FL(2.0) * h0;
    return (w0 + w1) / (w0 / d0 + w1 / d1);
}

static cs_float pchip_slope(const cs_float *x, const cs_float *y, int32_t n,
                           int32_t i)
{
    if (n == 2) return (y[1] - y[0]) / (x[1] - x[0]);
    const int32_t j = i == 0 ? 0 : (i == n - 1 ? i - 2 : i - 1);
    const cs_float h0 = x[j + 1] - x[j], h1 = x[j + 2] - x[j + 1];
    const cs_float d0 = (y[j + 1] - y[j]) / h0, d1 = (y[j + 2] - y[j + 1]) / h1;
    if (i == 0) return pchip_endpoint(h0, h1, d0, d1);
    if (i == n - 1) return pchip_endpoint(h1, h0, d1, d0);
    return pchip_interior(h0, h1, d0, d1);
}

static REMAP_WIDE pchip_wdiff(cs_float a, cs_float b)
{
    return remap_wsub(remap_wide(a), remap_wide(b));
}

static REMAP_WIDE pchip_wneg(REMAP_WIDE a)
{
    a.hi = -a.hi;
    a.lo = -a.lo;
    return a;
}

static REMAP_WIDE pchip_wscale(REMAP_WIDE a, int power)
{
    if (a.hi != FL(0.0)) a.exponent += power;
    return a;
}

static cs_float pchip_wpoly(REMAP_WIDE y, REMAP_WIDE b, REMAP_WIDE c,
                            REMAP_WIDE d, REMAP_WIDE t)
{
    const REMAP_WIDE inner = remap_wadd(remap_wmul(d, t), c);
    const REMAP_WIDE slope = remap_wadd(remap_wmul(inner, t), b);
    return remap_woutput(remap_wadd(remap_wmul(slope, t), y));
}

static cs_float pchip_between(cs_float a, cs_float b, cs_float out)
{
    const cs_float low = PCHIP_MIN(a, b), high = PCHIP_MAX(a, b);
    const cs_float above_low = PCHIP_MAX(low, out);
    return PCHIP_MIN(high, above_low);
}

static cs_float pchip_limit(const PCHIP_SEGMENT *s, cs_float out)
{
    return pchip_between(s->y0, s->y1, out);
}

static cs_float pchip_wlinear_eval(const PCHIP_SEGMENT *s, cs_float x)
{
    if (!isfinite(x)) return FL(0.0) * x;
    if (x < s->x0 || x > s->x1) return lerp(x, s->x0, s->x1, s->y0, s->y1);
    return pchip_limit(s, remap_wide_lerp(x, s->x0, s->x1, s->y0, s->y1));
}

static REMAP_WIDE pchip_wendpoint(REMAP_WIDE h0, REMAP_WIDE h1,
                                 REMAP_WIDE d0, REMAP_WIDE d1)
{
    const REMAP_WIDE h = remap_wadd(h0, h1);
    const REMAP_WIDE first = remap_wmul(remap_wadd(h0, h), d0);
    const REMAP_WIDE second = remap_wmul(h0, d1);
    const REMAP_WIDE m = remap_wdiv(remap_wsub(first, second), h);
    const bool rising = d0.hi > FL(0.0);
    if (d0.hi == FL(0.0) || (m.hi > FL(0.0)) != rising) return remap_wide(FL(0.0));
    if (rising != (d1.hi > FL(0.0)) &&
        remap_woutput(remap_wdiv(m, d0)) > FL(3.0))
        return remap_wmul(remap_wide(FL(3.0)), d0);
    return m;
}

static REMAP_WIDE pchip_wslope(const cs_float *x, const cs_float *y, int32_t n,
                              int32_t i)
{
    const int32_t j = i == 0 ? 0 : (i == n - 1 ? i - 2 : i - 1);
    const REMAP_WIDE h0 = pchip_wdiff(x[j + 1], x[j]);
    const REMAP_WIDE h1 = pchip_wdiff(x[j + 2], x[j + 1]);
    const REMAP_WIDE d0 = remap_wdiv(pchip_wdiff(y[j + 1], y[j]), h0);
    const REMAP_WIDE d1 = remap_wdiv(pchip_wdiff(y[j + 2], y[j + 1]), h1);
    if (i == 0) return pchip_wendpoint(h0, h1, d0, d1);
    if (i == n - 1) return pchip_wendpoint(h1, h0, d1, d0);
    if (d0.hi == FL(0.0) || d1.hi == FL(0.0) || (d0.hi > FL(0.0)) != (d1.hi > FL(0.0)))
        return remap_wide(FL(0.0));
    const REMAP_WIDE h = remap_wadd(h0, h1);
    const REMAP_WIDE w0 = remap_wadd(h1, h), w1 = remap_wadd(h0, h);
    return remap_wdiv(remap_wadd(w0, w1),
                      remap_wadd(remap_wdiv(w0, d0), remap_wdiv(w1, d1)));
}

static bool pchip_wlinear(const PCHIP_SEGMENT *s, REMAP_WIDE delta)
{
    /* Compare secants before division. Rounding artifacts in coefficients
       of a straight line can grow without bound under extrapolation. */
    const int32_t first = s->index == 0 ? 0 : s->index - 1;
    const int32_t last = s->index == s->count - 2 ? s->index : s->index + 1;
    for (int32_t j = first; j <= last; ++j) {
        if (j != s->index) {
            const REMAP_WIDE h = pchip_wdiff(s->xdata[j + 1], s->xdata[j]);
            const REMAP_WIDE dy = pchip_wdiff(s->ydata[j + 1], s->ydata[j]);
            const REMAP_WIDE left = remap_wmul(delta, h);
            const REMAP_WIDE right = remap_wmul(dy, s->width);
            if (left.hi != right.hi || left.lo != right.lo || left.exponent != right.exponent)
                return false;
        }
    }
    return true;
}

static void pchip_wsegment(PCHIP_SEGMENT *s)
{
    s->midpoint = FL(0.5) * s->x0 + FL(0.5) * s->x1;
    s->width = pchip_wdiff(s->x1, s->x0);
    const REMAP_WIDE delta = pchip_wdiff(s->y1, s->y0);
    s->wide_ready = true;
    s->wide_linear = pchip_wlinear(s, delta);
    if (s->wide_linear) return;
    const REMAP_WIDE m0 = pchip_wslope(s->xdata, s->ydata, s->count, s->index);
    const REMAP_WIDE m1 = pchip_wslope(s->xdata, s->ydata, s->count, s->index + 1);
    const REMAP_WIDE twice_delta = remap_wadd(delta, delta);
    s->wide_b0 = remap_wmul(m0, s->width);
    s->wide_b1 = remap_wmul(m1, s->width);
    s->wide_d = remap_wsub(remap_wadd(s->wide_b0, s->wide_b1), twice_delta);
    /* With unit-width coordinates, c0 = delta - b0 - d and
       c1 = b1 - delta + d, the latter measured from the right. */
    s->wide_c0 = remap_wsub(remap_wsub(delta, s->wide_b0), s->wide_d);
    s->wide_c1 = remap_wadd(remap_wsub(s->wide_b1, delta), s->wide_d);

    /* Translate the middle of the segment to zero in both coordinates.
       This retains motion through a small output between large endpoints. */
    const REMAP_WIDE slope_difference = remap_wsub(s->wide_b0, s->wide_b1);
    const REMAP_WIDE ysum = remap_wadd(remap_wide(s->y0), remap_wide(s->y1));
    const REMAP_WIDE xsum = remap_wadd(remap_wide(s->x0), remap_wide(s->x1));
    s->wide_xmid = pchip_wscale(xsum, -1);
    s->wide_ymid = remap_wadd(pchip_wscale(ysum, -1), pchip_wscale(slope_difference, -3));
    s->wide_bmid = remap_wsub(delta, pchip_wscale(s->wide_d, -2));
    if ((s->wide_bmid.hi > FL(0.0)) != (delta.hi > FL(0.0)))
        s->wide_bmid = remap_wide(FL(0.0));
    s->wide_cmid = pchip_wscale(pchip_wneg(slope_difference), -1);
    s->left_join = pchip_limit(s, pchip_wpoly(s->wide_ymid, s->wide_bmid, s->wide_cmid,
                                           s->wide_d, remap_wide(FL(-0.25))));
    s->right_join = pchip_limit(s, pchip_wpoly(s->wide_ymid, s->wide_bmid, s->wide_cmid,
                                            s->wide_d, remap_wide(FL(0.25))));
}

static CS_NOINLINE cs_float pchip_wsegment_eval(PCHIP_SEGMENT *s, cs_float x)
{
    if (!s->wide_ready) pchip_wsegment(s);
    if (s->wide_linear) return pchip_wlinear_eval(s, x);
    if (!isfinite(x)) return s->wide_d.hi * x;

    const bool inside = x > s->x0 && x < s->x1;
    bool right = x > s->midpoint;
    if (inside) {
        const REMAP_WIDE distance = remap_wsub(remap_wide(x), s->wide_xmid);
        const REMAP_WIDE centered = remap_wdiv(distance, s->width);
        const cs_float at = remap_woutput(centered);
        right = at > FL(0.0);
        if (FABS(at) <= FL(0.25)) {
            const cs_float out = pchip_wpoly(s->wide_ymid, s->wide_bmid, s->wide_cmid,
                                             s->wide_d, centered);
            return pchip_between(s->left_join, s->right_join, out);
        }
    }

    const REMAP_WIDE t = remap_wdiv(right ? pchip_wdiff(s->x1, x)
                                         : pchip_wdiff(x, s->x0), s->width);
    const REMAP_WIDE b = right ? pchip_wneg(s->wide_b1) : s->wide_b0;
    const REMAP_WIDE c = right ? s->wide_c1 : s->wide_c0;
    const REMAP_WIDE d = right ? pchip_wneg(s->wide_d) : s->wide_d;
    const REMAP_WIDE y = remap_wide(right ? s->y1 : s->y0);
    const cs_float out = pchip_wpoly(y, b, c, d, t);
    if (!inside) return out;
    return right ? pchip_between(s->right_join, s->y1, out)
                 : pchip_between(s->y0, s->left_join, out);
}

static cs_float pchip_cube(cs_float x)
{
    const cs_float square = x * x;
    return square * x;
}

/* Steep cubics are a nonnegative blend of three cubics whose endpoint
   slopes are 0 or 3 on the unit interval. */
static CS_NOINLINE cs_float pchip_steep_progress(const PCHIP_SEGMENT *s, cs_float t)
{
    CS_SMOOTH_ORDER
    const bool upper = t > FL(0.5);
    CS_SMOOTH_ROUND(u, upper ? FL(1.0) - t : t);
    CS_SMOOTH_ROUND(bump, PCHIP_BUMP(u));
    CS_SMOOTH_ROUND(cube, pchip_cube(u));
    CS_SMOOTH_ROUND(left, upper ? FL(1.0) - cube : PCHIP_MADD(FL(3.0), bump, cube));
    CS_SMOOTH_ROUND(right, upper ? pchip_cube(t) : cube);
    cs_float middle;
    if (t <= FL(0.25)) {
        const cs_float twice = FL(2.0) * t;
        CS_SMOOTH_ROUND(inner_bump, PCHIP_BUMP(twice));
        middle = FL(0.5) * PCHIP_MADD(FL(3.0), inner_bump, pchip_cube(twice));
    } else {
        CS_SMOOTH_ROUND(center, FL(2.0) * t - FL(1.0));
        middle = FL(0.5) + FL(0.5) * pchip_cube(center);
    }
    return PCHIP_MADD(s->center, middle, PCHIP_MADD(s->left, left, s->right * right));
}

static cs_float pchip_native_eval(const PCHIP_SEGMENT *s, cs_float t)
{
    CS_SMOOTH_ORDER
    cs_float out;
    if (s->shape == PCHIP_HORNER) {
        /* Coefficients with one sign give monotone Horner operations. */
        out = PCHIP_MADD(PCHIP_MADD(PCHIP_MADD(s->d, t, s->c0), t, s->b0), t, s->native_y);
    } else {
        cs_float progress;
        if (LIKELY(s->shape == PCHIP_SHALLOW)) {
            const bool upper = t > FL(0.5);
            CS_SMOOTH_ROUND(u, upper ? FL(1.0) - t : t);
            const cs_float slope = upper ? s->right : s->left;
            /* On [0, 0.5], both u^2 and u*(1-u) are nondecreasing.
               Choose a factorization with only nonnegative terms there. */
            CS_SMOOTH_ROUND(square, u * u);
            CS_SMOOTH_ROUND(bump, PCHIP_BUMP(u));
            const cs_float cubic = s->center;
            if (cubic <= FL(0.0))
                progress = PCHIP_MADD(bump, PCHIP_MADD(-cubic, u, slope), s->span * square);
            else
                progress = PCHIP_MADD(square, PCHIP_MADD(cubic, u, s->span - cubic), slope * bump);

            if (upper) {
                const cs_float reflected = s->span - progress;
                progress = PCHIP_MAX(s->join, reflected);
            } else {
                progress = PCHIP_MIN(s->join, progress);
            }
        } else {
            progress = pchip_steep_progress(s, t);
        }
        out = s->descending ? s->native_y - progress : s->native_y + progress;
    }
    return s->descending ? PCHIP_MAX(s->far_y, out) : PCHIP_MIN(s->far_y, out);
}

static bool pchip_native_secant(cs_float width, cs_float delta)
{
    const cs_float magnitude = FABS(delta);
    return width >= 0x1p-16f && width <= 0x1p16f && magnitude <= 0x1p16f &&
           (magnitude == FL(0.0) || magnitude >= 0x1p-16f);
}

static void pchip_segment(PCHIP_SEGMENT *s, const cs_float *xdata,
                          const cs_float *ydata, int32_t n, int32_t i)
{
    s->x0 = xdata[i];
    s->x1 = xdata[i + 1];
    s->y0 = ydata[i];
    s->y1 = ydata[i + 1];
    s->xdata = xdata;
    s->ydata = ydata;
    s->count = n;
    s->index = i;
    s->wide_ready = false;
    s->mode = PCHIP_NATIVE;
    const bool left = i != 0, right = i != n - 2;
    const cs_float h = s->x1 - s->x0, d = s->y1 - s->y0;
    const cs_float prev_h = left ? s->x0 - xdata[i - 1] : h;
    const cs_float prev_d = left ? s->y0 - ydata[i - 1] : d;
    const cs_float next_h = right ? xdata[i + 2] - s->x1 : h;
    const cs_float next_d = right ? ydata[i + 2] - s->y1 : d;
    /* Check the range before dividing the three ordinary secants. */
    if (UNLIKELY(!pchip_native_secant(h, d) ||
                 (left && !pchip_native_secant(prev_h, prev_d)) ||
                 (right && !pchip_native_secant(next_h, next_d)))) {
        s->mode = PCHIP_SCALED;
        const int32_t first = left ? i - 1 : i;
        const int32_t last = right ? i + 1 : i;
        for (int32_t j = first; j <= last; j++) {
            if (!isfinite(xdata[j]) || !isfinite(xdata[j + 1]) ||
                !isfinite(ydata[j]) || !isfinite(ydata[j + 1]) ||
                xdata[j + 1] - xdata[j] <= FL(0.0)) {
                s->mode = PCHIP_IEEE;
                break;
            }
        }
    }
    if (s->mode != PCHIP_IEEE && n == 2) {
        if (s->mode == PCHIP_NATIVE) {
            const bool reverse = FABS(s->y1) < FABS(s->y0);
            s->native_x = reverse ? s->x1 : s->x0;
            s->native_y = reverse ? s->y1 : s->y0;
            s->inverse_width = (reverse ? -FL(1.0) : FL(1.0)) / h;
            s->b0 = (reverse ? s->y0 : s->y1) - s->native_y;
            s->mode = PCHIP_LINE;
        } else {
            s->mode = PCHIP_LINE_SCALED;
        }
        return;
    }
    if (s->mode == PCHIP_SCALED) return;

    if (h <= FL(0.0)) {
        s->b0 = s->c0 = s->d = FL(0.0);
        return;
    }

    if (s->mode == PCHIP_IEEE) {
        /* Preserve the direct IEEE polynomial for nonfinite input tables. */
        const cs_float m0 = pchip_slope(xdata, ydata, n, i);
        const cs_float m1 = pchip_slope(xdata, ydata, n, i + 1);
        const cs_float delta = d / h;
        s->b0 = m0;
        s->c0 = (FL(3.0) * delta - FL(2.0) * m0 - m1) / h;
        s->d = (m0 + m1 - FL(2.0) * delta) / (h * h);
        return;
    }

    const cs_float secant = d / h;
    const cs_float prev_secant = left ? prev_d / prev_h : secant;
    const cs_float next_secant = right ? next_d / next_h : secant;
    const cs_float m0 = left
        ? pchip_interior(prev_h, h, prev_secant, secant)
        : pchip_endpoint(h, next_h, secant, next_secant);
    const cs_float m1 = right
        ? pchip_interior(h, next_h, secant, next_secant)
        : pchip_endpoint(h, prev_h, secant, prev_secant);

    const cs_float b0 = m0 * h, b1 = m1 * h;
    const cs_float cubic = b0 + b1 - FL(2.0) * d;
    /* Anchor the cubic at the smaller-magnitude output to preserve its
       small values. Keep the Horner coefficients for extrapolation. */
    const bool reverse = FABS(s->y1) < FABS(s->y0);
    if (reverse) {
        s->native_x = s->x1;
        s->native_y = s->y1;
        s->far_y = s->y0;
        s->inverse_width = -FL(1.0) / h;
        s->b0 = -b1;
        s->c0 = b1 - d + cubic;
        s->d = -cubic;
    } else {
        s->native_x = s->x0;
        s->native_y = s->y0;
        s->far_y = s->y1;
        s->inverse_width = FL(1.0) / h;
        s->b0 = b0;
        s->c0 = d - b0 - cubic;
        s->d = cubic;
    }

    s->descending = s->far_y < s->native_y;
    if (s->descending ? s->b0 <= FL(0.0) && s->c0 <= FL(0.0) && s->d <= FL(0.0)
                      : s->b0 >= FL(0.0) && s->c0 >= FL(0.0) && s->d >= FL(0.0)) {
        s->shape = PCHIP_HORNER;
        return;
    }

    const cs_float span = FABS(d), limit = FL(3.0) * span;
    const cs_float start = FABS(reverse ? b1 : b0), end = FABS(reverse ? b0 : b1);
    const cs_float a = PCHIP_MIN(limit, start), b = PCHIP_MIN(limit, end);
    const cs_float amplitude = a + b - FL(2.0) * span;
    if (amplitude <= span) {
        s->shape = PCHIP_SHALLOW;
        s->span = span;
        s->left = a;
        s->right = b;
        s->center = amplitude;
        s->join = PCHIP_MADD(FL(0.125), a - b, FL(0.5) * span);
    } else {
        s->shape = PCHIP_STEEP;
        const cs_float third = FL(1.0) / FL(3.0);
        const cs_float left = a * third, right = b * third;
        s->left = span - PCHIP_MIN(span, right);
        s->right = span - PCHIP_MIN(span, left);
        s->center = PCHIP_MAX(FL(0.0), left + right - span);
    }
}

static cs_float pchip_segment_eval(PCHIP_SEGMENT *s, cs_float x)
{
    if (LIKELY(s->mode == PCHIP_NATIVE)) {
        const cs_float distance = x - s->native_x;
        const cs_float t = distance * s->inverse_width;
        if (LIKELY(t >= 0x1p-40f && t < 0x1.fffffep-1f))
            return pchip_native_eval(s, t);

        if (distance == FL(0.0)) return s->native_y;
        if (UNLIKELY(t >= 0x1.fffffep-1f)) {
            if (x == s->x0) return s->y0;
            if (x == s->x1) return s->y1;
            if (x > s->x0 && x < s->x1)
                return pchip_native_eval(s, PCHIP_MIN(t, FL(1.0)));
        }
        if (FABS(t) >= 0x1p-40f && FABS(t) <= 0x1p16f)
            return ((s->d * t + s->c0) * t + s->b0) * t + s->native_y;

        const cs_float out = pchip_wsegment_eval(s, x);
        if (x > s->x0 && x < s->x1) {
            /* Keep the wide calculation on the near side of the join. */
            const cs_float join = pchip_native_eval(s, 0x1p-40f);
            return pchip_between(s->native_y, join, out);
        }
        return out;
    }
    if (s->mode == PCHIP_IEEE) {
        const cs_float t = x - s->x0;
        return ((s->d * t + s->c0) * t + s->b0) * t + s->y0;
    }
    if (x == s->x0) return s->y0;
    if (x == s->x1) return s->y1;
    if (s->mode == PCHIP_LINE && x > s->x0 && x < s->x1) {
        const cs_float t = (x - s->native_x) * s->inverse_width;
        if (t >= 0x1p-40f)
            return pchip_limit(s, PCHIP_MADD(s->b0, t, s->native_y));
        const cs_float out = pchip_wlinear_eval(s, x);
        const cs_float join = PCHIP_MADD(s->b0, 0x1p-40f, s->native_y);
        return s->b0 >= FL(0.0) ? PCHIP_MIN(join, out) : PCHIP_MAX(join, out);
    }
    if (s->mode == PCHIP_LINE || s->mode == PCHIP_LINE_SCALED)
        return pchip_wlinear_eval(s, x);
    return pchip_wsegment_eval(s, x);
}

static cs_float pchip_eval(cs_float x, const cs_float *xdata,
                           const cs_float *ydata, int32_t n, int32_t i)
{
    PCHIP_SEGMENT s;
    pchip_segment(&s, xdata, ydata, n, i);
    return pchip_segment_eval(&s, x);
}
#undef PCHIP_MIN
#undef PCHIP_MAX
#undef PCHIP_BUMP
#undef PCHIP_MADD
#else
static cs_float64 pchip_endpoint(cs_float64 h0, cs_float64 h1, cs_float64 d0, cs_float64 d1) {
    cs_float64 m = ((2.0 * h0 + h1) * d0 - h0 * d1) / (h0 + h1);
    if ((m > 0.0) != (d0 > 0.0)) {
        return 0.0;
    }

    if (((d0 > 0.0) != (d1 > 0.0)) && fabs(m) > 3.0 * fabs(d0)) {
        return 3.0 * d0;
    }

    return m;
}

/*
 * PCHIP slope at breakpoint i.
 *
 * The Fritsch-Carlson scheme is local: m[i] only depends on the one or two
 * intervals adjacent to i. Evaluating it on demand therefore costs O(1) and
 * removes the need to tabulate (and re-tabulate) the whole curve whenever the
 * breakpoints change at k-rate.
 */
static cs_float64 pchip_slope(const cs_float *x, const cs_float *y, int32_t n, int32_t i) {
    cs_float64 h0, h1, d0, d1;

    if (n == 2) {
        return ((cs_float64) y[1] - (cs_float64) y[0]) / ((cs_float64) x[1] - (cs_float64) x[0]);
    }

    if (i == 0) {
        h0 = (cs_float64) x[1] - (cs_float64) x[0];
        h1 = (cs_float64) x[2] - (cs_float64) x[1];
        d0 = ((cs_float64) y[1] - (cs_float64) y[0]) / h0;
        d1 = ((cs_float64) y[2] - (cs_float64) y[1]) / h1;
        return pchip_endpoint(h0, h1, d0, d1);
    }

    if (i == n - 1) {
        h0 = (cs_float64) x[n - 1] - (cs_float64) x[n - 2];
        h1 = (cs_float64) x[n - 2] - (cs_float64) x[n - 3];
        d0 = ((cs_float64) y[n - 1] - (cs_float64) y[n - 2]) / h0;
        d1 = ((cs_float64) y[n - 2] - (cs_float64) y[n - 3]) / h1;
        return pchip_endpoint(h0, h1, d0, d1);
    }

    h0 = (cs_float64) x[i] - (cs_float64) x[i - 1];
    h1 = (cs_float64) x[i + 1] - (cs_float64) x[i];
    d0 = ((cs_float64) y[i] - (cs_float64) y[i - 1]) / h0;
    d1 = ((cs_float64) y[i + 1] - (cs_float64) y[i]) / h1;
    if (d0 == 0.0 || d1 == 0.0 || ((d0 > 0.0) != (d1 > 0.0))) {
        return 0.0;
    }

    const cs_float64 w1 = 2.0 * h1 + h0;
    const cs_float64 w2 = h1 + 2.0 * h0;
    return (w1 + w2) / (w1 / d0 + w2 / d1);
}

/*
 * Cubic Hermite coefficients of segment i, with the PCHIP slopes resolved on
 * the fly. Kept separate from the evaluation so that the vector opcode can
 * reuse them across every input value falling in the same segment.
 */
static void pchip_segment(PCHIP_SEGMENT *s, const cs_float *xdata, const cs_float *ydata, int32_t n, int32_t i) {
    const cs_float64 x0 = (cs_float64) xdata[i];
    const cs_float64 y0 = (cs_float64) ydata[i];
    const cs_float64 h = (cs_float64) xdata[i + 1] - x0;

    s->x0 = x0;
    s->a = y0;

    if (h <= 0.0) {               /* non-increasing x: no usable segment */
        s->b = s->c = s->d = 0.0;
        return;
    }

    const cs_float64 delta = ((cs_float64) ydata[i + 1] - y0) / h;
    const cs_float64 m0 = pchip_slope(xdata, ydata, n, i);
    const cs_float64 m1 = pchip_slope(xdata, ydata, n, i + 1);

    s->b = m0;
    s->c = (3.0 * delta - 2.0 * m0 - m1) / h;
    s->d = (m0 + m1 - 2.0 * delta) / (h * h);
}

/*
 * Outside [x[i], x[i+1]] this extrapolates along the same cubic.
 */
static cs_float64 pchip_segment_eval(const PCHIP_SEGMENT *s, cs_float64 x) {
    const cs_float64 t = x - s->x0;
    return ((s->d * t + s->c) * t + s->b) * t + s->a;
}

static cs_float64 pchip_eval(cs_float64 x, const cs_float *xdata, const cs_float *ydata, int32_t n, int32_t i) {
    PCHIP_SEGMENT s;
    pchip_segment(&s, xdata, ydata, n, i);
    return pchip_segment_eval(&s, x);
}
#endif

/*
 * Whether an array holds i-rate values. Read from the array itself: the
 * overload Csound resolves may declare k[] for an i[] argument.
 */
static int32_t is_irate_array(const ARRAYDAT *vec) {
    return vec->arrayType != NULL && strcmp(vec->arrayType->varTypeName, "i") == 0;
}

/*
 * NULL when the tables can be searched, else what is wrong with them. Cheap
 * enough for every call, and needed there: even a global i-rate array can be
 * resized by another instrument during the note.
 */
static const char *table_error(const ARRAYDAT *xdata, const ARRAYDAT *ydata) {
    if (check_vector(xdata) != OK) {
        return "[remap] Invalid x data array\n";
    }

    if (check_vector(ydata) != OK) {
        return "[remap] Invalid y data array\n";
    }

    if (xdata->sizes[0] != ydata->sizes[0]) {
        return "[remap] x and y must have same length\n";
    }

    return NULL;
}

/*
 * The interval search assumes strictly increasing breakpoints, for every
 * interpolation mode. Only checked when both tables are i-rate, once at
 * init, where it costs nothing at performance time.
 */
static int32_t check_increasing(const ARRAYDAT *vec) {
    const cs_float *v = vec->data;
    for (int32_t i = 0; i < vec->sizes[0] - 1; ++i) {
        if (v[i + 1] <= v[i]) {
            return NOTOK;
        }
    }
    return OK;
}


int32_t remap_value_init(CSOUND *csound, REMAP_VALUE *p) {
    p->imode = (int32_t) *p->mode;
    p->ibounds = (int32_t) *p->bounds;
    p->fill_value = *p->fill;

    if (check_mode(p->imode) == NOTOK) {
        return csound->InitError(csound, "[remap] Invalid interpolation mode\n");
    }

    if (check_bounds(p->ibounds) == NOTOK) {
        return csound->InitError(csound, "[remap] Invalid interpolation bounds\n");
    }

    if (p->xdata->sizes == NULL || p->ydata->sizes == NULL)
        return csound->InitError(csound, "[remap] array not initialised\n");

    if (is_irate_array(p->xdata) && is_irate_array(p->ydata)) {
        const char *error = table_error(p->xdata, p->ydata);
        if (error != NULL) {
            return csound->InitError(csound, "%s", error);
        }

        if (check_increasing(p->xdata) != OK) {
            return csound->InitError(csound, "[remap] x data must be strictly increasing\n");
        }
    }

    return OK;
}

int32_t remap_value_perf(CSOUND *csound, REMAP_VALUE *p) {
    const char *error = table_error(p->xdata, p->ydata);
    if (error != NULL) {
        return csound->PerfError(csound, &(p->h), "%s", error);
    }

    const cs_float *xdata = p->xdata->data;
    const cs_float *ydata = p->ydata->data;
    const cs_float x = *p->x;
    int32_t size = p->ydata->sizes[0];

#ifdef USE_FLOAT
    if (p->imode == REMAP_CUBIC) {
        const bool left = x < xdata[0], right = x > xdata[size - 1];
        if (!(left || right) || p->ibounds == REMAP_EXTRAPOLATE) {
            const int32_t index = left ? 0 : right ? size - 2 : find_interval(x, xdata, size);
            *p->y = pchip_eval(x, xdata, ydata, size, index);
            return OK;
        }
    }
#endif
    LERP_INTERVAL l_interval = {0};
    find_lerp_interval(&l_interval, x, xdata, ydata, size, (INTERP_BOUNDS) p->ibounds);
    switch (l_interval.bmode) {
        case REMAP_NOT_VALID:
            return csound->PerfError(csound, &(p->h), "[remap] x value out of bounds\n");
        case REMAP_CLAMP_LEFT:
            *p->y = ydata[0];
            break;
        case REMAP_CLAMP_RIGHT:
            *p->y = ydata[size - 1];
            break;
        case REMAP_FILL_VALUE:
            *p->y = (cs_float) p->fill_value;
            break;
        case REMAP_VALID:
        case REMAP_EXTRAPOLATE_LEFT:
        case REMAP_EXTRAPOLATE_RIGHT:
            switch (p->imode) {
                case REMAP_LINEAR:
                    *p->y = (cs_float) lerp(x, l_interval.x0, l_interval.x1, l_interval.y0, l_interval.y1);
                    break;
                case REMAP_NEAREST:
                    *p->y = (cs_float) nearest(x, l_interval.x0, l_interval.x1, l_interval.y0, l_interval.y1);
                    break;
                case REMAP_PREVIOUS:
                    *p->y = (cs_float) l_interval.y0;
                    break;
                case REMAP_NEXT:
                    *p->y = (cs_float) l_interval.y1;
                    break;
                case REMAP_CUBIC:
                    *p->y = (cs_float) pchip_eval(x, xdata, ydata, size, l_interval.index);
                    break;
            }
            break;
    }

    return OK;

}

int32_t remap_vec_init(CSOUND *csound, REMAP_VEC *p) {
    p->imode = (int32_t) *p->mode;
    p->ibounds = (int32_t) *p->bounds;
    p->fill_value = *p->fill;

    if (check_mode(p->imode) == NOTOK) {
        return csound->InitError(csound, "[remap] Invalid interpolation mode\n");
    }

    if (check_bounds(p->ibounds) == NOTOK) {
        return csound->InitError(csound, "[remap] Invalid interpolation bounds\n");
    }

    if (p->xdata->sizes == NULL || p->ydata->sizes == NULL || p->x->sizes == NULL) {
        return csound->InitError(csound, "[remap] array not initialised\n");
    }

    if (is_irate_array(p->xdata) && is_irate_array(p->ydata)) {
        const char *error = table_error(p->xdata, p->ydata);
        if (error != NULL) {
            return csound->InitError(csound, "%s", error);
        }

        if (check_increasing(p->xdata) != OK) {
            return csound->InitError(csound, "[remap] x data must be strictly increasing\n");
        }
    }

    /* When the output is also a table, writing it element by element would
       change the table under the lookups still to come, and resizing it here
       would shrink or move the table before any lookup: such a call computes
       into a scratch buffer and resizes the output only once it is done. */
    p->aliased = p->y == p->xdata || p->y == p->ydata;
    if (p->aliased) {
        csound->AuxAlloc(csound, sizeof(cs_float) * (size_t) (p->x->sizes[0] > 0 ? p->x->sizes[0] : 1), &p->result);
    } else {
        tabinit(csound, p->y, p->x->sizes[0], p->h.insdshead);
    }

    return OK;
}

#ifdef USE_FLOAT
static int32_t remap_cubic_samples(CSOUND *csound, OPDS *op,
                                   cs_float *out, const cs_float *in,
                                   uint32_t count, const cs_float *xdata,
                                   const cs_float *ydata, int32_t size,
                                   INTERP_BOUNDS bounds, cs_float fill)
{
    const int32_t last = size - 2;
    const cs_float first_x = xdata[0], last_x = xdata[size - 1];
    PCHIP_SEGMENT segment;
    int32_t cached = -1;
    for (uint32_t k = 0; k < count; k++) {
        const cs_float x = in[k];
        /* A shared knot belongs to the segment on its right. */
        if (cached >= 0 && x >= segment.x0 &&
            (x < segment.x1 || (cached == last && x == segment.x1))) {
            out[k] = pchip_segment_eval(&segment, x);
            continue;
        }

        int32_t index;
        const bool left = x < first_x;
        if (UNLIKELY(left || x > last_x)) {
            if (bounds == REMAP_ERROR)
                return csound->PerfError(csound, op, "[remap] x value out of bounds\n");
            if (bounds == REMAP_CLAMP) {
                out[k] = ydata[left ? 0 : size - 1];
                continue;
            }
            if (bounds == REMAP_FILL) {
                out[k] = fill;
                continue;
            }
            index = left ? 0 : last;
        } else {
            index = find_interval(x, xdata, size);
        }
        if (index != cached) {
            pchip_segment(&segment, xdata, ydata, size, index);
            cached = index;
        }
        out[k] = pchip_segment_eval(&segment, x);
    }
    return OK;
}
#endif

static void remap_vec_copy_aliased(CSOUND *csound, REMAP_VEC *p, const cs_float *y,
                                   int32_t out_size)
{
    if (p->aliased) {
        if (p->y->sizes[0] != out_size)
            tabinit(csound, p->y, out_size, p->h.insdshead);
        memcpy(p->y->data, y, sizeof(cs_float) * (size_t) out_size);
    }
}

int32_t remap_vec_perf(CSOUND *csound, REMAP_VEC *p) {
    if (p->x == NULL || p->x->sizes == NULL || p->x->sizes[0] < 1) {
        return csound->PerfError(csound, &(p->h), "[remap] Invalid x array\n");
    }

    const char *error = table_error(p->xdata, p->ydata);
    if (error != NULL) {
        return csound->PerfError(csound, &(p->h), "%s", error);
    }

    const cs_float *xdata = p->xdata->data;
    const cs_float *ydata = p->ydata->data;
    const cs_float *x = p->x->data;
    int32_t size = p->ydata->sizes[0];
    int32_t out_size = p->x->sizes[0];

    cs_float *y;
    if (p->aliased) {
        size_t bytes = sizeof(cs_float) * (size_t) out_size;
        if (p->result.auxp == NULL || p->result.size < bytes) {
            csound->AuxAlloc(csound, bytes, &p->result);
        }
        y = (cs_float *) p->result.auxp;
    } else {
        if (p->y->sizes[0] != out_size) {   /* the input array may be resized */
            tabinit(csound, p->y, out_size, p->h.insdshead);
        }
        y = p->y->data;
    }

#ifdef USE_FLOAT
    if (p->imode == REMAP_CUBIC) {
        const int32_t result = remap_cubic_samples(csound, &p->h, y, x, (uint32_t) out_size,
                                                   xdata, ydata, size, p->ibounds, p->fill_value);
        if (result == OK) remap_vec_copy_aliased(csound, p, y, out_size);
        return result;
    }
#else
    PCHIP_SEGMENT segment;
    int32_t cached = -1;
#endif

    for (int32_t k = 0; k < out_size; ++k) {
        const cs_float xv = x[k];
        LERP_INTERVAL l_interval = {0};

        find_lerp_interval(&l_interval, xv, xdata, ydata, size, (INTERP_BOUNDS) p->ibounds);
        switch (l_interval.bmode) {
            case REMAP_NOT_VALID:
                return csound->PerfError(csound, &(p->h), "[remap] x value out of bounds\n");
            case REMAP_CLAMP_LEFT:
                y[k] = ydata[0];
                break;
            case REMAP_CLAMP_RIGHT:
                y[k] = ydata[size - 1];
                break;
            case REMAP_FILL_VALUE:
                y[k] = (cs_float) p->fill_value;
                break;
            case REMAP_VALID:
            case REMAP_EXTRAPOLATE_LEFT:
            case REMAP_EXTRAPOLATE_RIGHT:
                switch (p->imode) {
                    case REMAP_LINEAR:
                        y[k] = (cs_float) lerp(xv, l_interval.x0, l_interval.x1, l_interval.y0, l_interval.y1);
                        break;
                    case REMAP_NEAREST:
                        y[k] = (cs_float) nearest(xv, l_interval.x0, l_interval.x1, l_interval.y0, l_interval.y1);
                        break;
                    case REMAP_PREVIOUS:
                        y[k] = (cs_float) l_interval.y0;
                        break;
                    case REMAP_NEXT:
                        y[k] = (cs_float) l_interval.y1;
                        break;
#ifndef USE_FLOAT
                    case REMAP_CUBIC:
                        if (l_interval.index != cached) {
                            pchip_segment(&segment, xdata, ydata, size, l_interval.index);
                            cached = l_interval.index;
                        }
                        y[k] = (cs_float) pchip_segment_eval(&segment, xv);
                        break;
#endif
                }
                break;
        }
    }

    remap_vec_copy_aliased(csound, p, y, out_size);
    return OK;
}

int32_t remap_audio_perf(CSOUND *csound, REMAP_VALUE *p) {
    const char *error = table_error(p->xdata, p->ydata);
    if (error != NULL) {
        return csound->PerfError(csound, &(p->h), "%s", error);
    }

    const cs_float *xdata = p->xdata->data;
    const cs_float *ydata = p->ydata->data;
    int32_t size = p->ydata->sizes[0];

    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early = p->h.insdshead->ksmps_no_end;
    uint32_t nsamples = CS_KSMPS;

    cs_float *y = p->y;

    if (UNLIKELY(offset)) {
        memset(y, 0, sizeof(cs_float) * offset);
    }

    if (UNLIKELY(early)) {
        nsamples -= early;
        memset(y + nsamples, 0, sizeof(cs_float) * early);
    }

#ifdef USE_FLOAT
    if (p->imode == REMAP_CUBIC) {
        if (nsamples <= offset) return OK;
        return remap_cubic_samples(csound, &p->h, y + offset, p->x + offset, nsamples - offset,
                                   xdata, ydata, size, p->ibounds, p->fill_value);
    }
#else
    PCHIP_SEGMENT segment;
    int32_t cached = -1;
#endif
    for (uint32_t k = offset; k < nsamples; ++k) {
        const cs_float xv = p->x[k];
        LERP_INTERVAL l_interval = {0};

        find_lerp_interval(&l_interval, xv, xdata, ydata, size, (INTERP_BOUNDS) p->ibounds);
        switch (l_interval.bmode) {
            case REMAP_NOT_VALID:
                return csound->PerfError(csound, &(p->h), "[remap] x value out of bounds\n");
            case REMAP_CLAMP_LEFT:
                y[k] = ydata[0];
                break;
            case REMAP_CLAMP_RIGHT:
                y[k] = ydata[size - 1];
                break;
            case REMAP_FILL_VALUE:
                y[k] = (cs_float) p->fill_value;
                break;
            case REMAP_VALID:
            case REMAP_EXTRAPOLATE_LEFT:
            case REMAP_EXTRAPOLATE_RIGHT:
                switch (p->imode) {
                    case REMAP_LINEAR:
                        y[k] = (cs_float) lerp(xv, l_interval.x0, l_interval.x1, l_interval.y0, l_interval.y1);
                        break;
                    case REMAP_NEAREST:
                        y[k] = (cs_float) nearest(xv, l_interval.x0, l_interval.x1, l_interval.y0, l_interval.y1);
                        break;
                    case REMAP_PREVIOUS:
                        y[k] = (cs_float) l_interval.y0;
                        break;
                    case REMAP_NEXT:
                        y[k] = (cs_float) l_interval.y1;
                        break;
#ifndef USE_FLOAT
                    case REMAP_CUBIC:
                        if (l_interval.index != cached) {
                            pchip_segment(&segment, xdata, ydata, size, l_interval.index);
                            cached = l_interval.index;
                        }
                        y[k] = (cs_float) pchip_segment_eval(&segment, xv);
                        break;
#endif
                }
                break;
        }
    }

    return OK;

}

#define S(x) sizeof(x)

static OENTRY remap[] = {
    { "remap.kk",  S(REMAP_VALUE), 0, "k",   "kk[]k[]iio",   (SUBR) remap_value_init, (SUBR) remap_value_perf, NULL },
    { "remap.ik",  S(REMAP_VALUE), 0, "k",   "ki[]k[]iio",   (SUBR) remap_value_init, (SUBR) remap_value_perf, NULL },
    { "remap.ki",  S(REMAP_VALUE), 0, "k",   "ki[]i[]iio",   (SUBR) remap_value_init, (SUBR) remap_value_perf, NULL },
    { "remap.kkk", S(REMAP_VEC),   0, "k[]", "k[]k[]k[]iio", (SUBR) remap_vec_init,   (SUBR) remap_vec_perf,   NULL },
    { "remap.kik", S(REMAP_VEC),   0, "k[]", "k[]i[]k[]iio", (SUBR) remap_vec_init,   (SUBR) remap_vec_perf,   NULL },
    { "remap.kii", S(REMAP_VEC),   0, "k[]", "k[]i[]i[]iio", (SUBR) remap_vec_init,   (SUBR) remap_vec_perf,   NULL },
    { "remap.akk", S(REMAP_VALUE), 0, "a",   "ak[]k[]iio",   (SUBR) remap_value_init, (SUBR) remap_audio_perf,   NULL },
    { "remap.aik", S(REMAP_VALUE), 0, "a",   "ai[]k[]iio",   (SUBR) remap_value_init, (SUBR) remap_audio_perf,   NULL },
    { "remap.aii", S(REMAP_VALUE), 0, "a",   "ai[]i[]iio",   (SUBR) remap_value_init, (SUBR) remap_audio_perf,   NULL },
};

int32_t remap_init_(CSOUND *csound) {
    return csound->AppendOpcodes(csound, &(remap[0]), (int32_t) (sizeof(remap) / sizeof(OENTRY)));
}
