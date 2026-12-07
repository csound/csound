/*
    dam.c:

    Copyright (C) 1997 Marc Resibois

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

#include "stdopcod.h"
#include "dam.h"
#include "csound_smoothing.h"
#include <math.h>
#include <float.h>


/*
 *   Dynamic Amplitude Modifier.
 *
 *       (C) Marc Resibois 1997
 *
 *   I place this source code in the public domain. Just
 *   let me know if you do something you like with it ;-)
 *
 *   For bugs, question, please write to Marc.Resibois@ping.be
 */

/*
 *      Initialisation code
 */

#ifdef USE_FLOAT
/* Ordinary gains and speeds have exponent zero. Use a separate exponent
   when rounding the gain itself would lose a representable output. */
static DAM_VALUE dam_scaled(cs_double value, int exponent)
{
    cs_double normal = scalbnf(value, exponent);
    if (value == 0 || !isfinite(value) ||
        (FABS(normal) >= 0x1p-120f && FABS(normal) <= 0x1p120f)) {
      return (DAM_VALUE){normal, 0, 0};
    }
    return (DAM_VALUE){value, 0, exponent};
}

static DAM_VALUE dam_speed(cs_float rate, cs_float time)
{
    if (!(time > FL(0.0))) return (DAM_VALUE){INFINITY, 0, 0};
    if (!isfinite(time)) return (DAM_VALUE){0, 0, 0};
    cs_double period = rate * time;
    if (period >= 0x1p-120f && period <= 0x1p120f)
      return (DAM_VALUE){FL(1.0) / period, 0, 0};
    int rate_exp, time_exp;
    cs_double rate_part = frexpf(rate, &rate_exp);
    cs_double time_part = frexpf(time, &time_exp);
    return dam_scaled(FL(1.0) / (rate_part * time_part), -rate_exp - time_exp);
}

/* Compensate both the sliding level and the increments of a slow gain ramp. */
static void dam_add(cs_double *value, cs_double *tail, cs_double increment)
{
    CS_SMOOTH_ORDER
    cs_double larger = *value, smaller = increment;
    if (FABS(increment) > FABS(*value)) {
      larger = increment;
      smaller = *value;
    }
    CS_SMOOTH_ROUND(sum, larger + smaller);
    CS_SMOOTH_ROUND(applied, sum - larger);
    CS_SMOOTH_ROUND(add_error, smaller - applied);
    CS_SMOOTH_ROUND(error, *tail + add_error);
    CS_SMOOTH_ROUND(next, sum + error);
    const bool sum_larger = FABS(sum) >= FABS(error);
    CS_SMOOTH_ROUND(carried, next - (sum_larger ? sum : error));
    *tail = (sum_larger ? error : sum) - carried;
    *value = next;
}

static void dam_normalize(DAM_VALUE *v)
{
    if (v->value != 0 && isfinite(v->value)) {
      int exponent;
      v->value = frexpf(v->value, &exponent);
      v->tail = scalbnf(v->tail, -exponent);
      v->exponent += exponent;
    }
}

static void dam_align(DAM_VALUE *a, DAM_VALUE *b)
{
    dam_normalize(a);
    dam_normalize(b);
    if (a->value == 0) a->exponent = b->exponent;
    if (b->value == 0) b->exponent = a->exponent;
    if (a->exponent < b->exponent) {
      a->value = scalbnf(a->value, a->exponent - b->exponent);
      a->tail = scalbnf(a->tail, a->exponent - b->exponent);
      a->exponent = b->exponent;
    } else if (b->exponent < a->exponent) {
      b->value = scalbnf(b->value, b->exponent - a->exponent);
      b->tail = scalbnf(b->tail, b->exponent - a->exponent);
      b->exponent = a->exponent;
    }
}

static int32_t dam_compare(DAM_VALUE a, DAM_VALUE b)
{
    if (a.exponent != b.exponent && isfinite(a.value) && isfinite(b.value))
      dam_align(&a, &b);
    if (a.value == b.value) return (a.tail > b.tail) - (a.tail < b.tail);
    return (a.value > b.value) - (a.value < b.value);
}

static DAM_VALUE dam_upper_gain(cs_double power, cs_double threshold,
                                 cs_double delta, cs_double power_tail,
                                 cs_double compression)
{
    cs_double ratio = threshold / power;
    if (power == 0 || !isfinite(power) || !isfinite(threshold) || !isfinite(compression))
      return (DAM_VALUE){fmaf(FL(1.0) - compression, ratio, compression), 0, 0};
    if (compression == 1) return (DAM_VALUE){1, 0, 0};
    if (threshold == 0) return (DAM_VALUE){compression, 0, 0};
    if (FABS(ratio) >= 0x1p-120f && isfinite(ratio)) {
      cs_double weight = threshold > 0 ? delta / power : FL(1.0) - ratio;
      cs_double target = fmaf(compression, weight, ratio);
      if (compression < 0 && threshold > 0 && FABS(target) < ratio * 0x1p-12f) {
        CS_SMOOTH_ORDER
        /* Divide after cancelling the terms in the numerator. Rounding
           both ratios first can erase a representable gain. */
        CS_SMOOTH_ROUND(distance, power - threshold);
        CS_SMOOTH_ROUND(applied, power - distance);
        CS_SMOOTH_ROUND(distance_tail, applied - threshold);
        cs_double numerator = fmaf(compression, distance, threshold);
        cs_double result = fmaf(compression, distance_tail + power_tail, numerator);
        int result_exp, power_exp;
        cs_double result_part = frexpf(result, &result_exp);
        cs_double power_part = frexpf(power, &power_exp);
        return dam_scaled(result_part / power_part, result_exp - power_exp);
      }
      if (isfinite(target)) return (DAM_VALUE){target, 0, 0};
    }
    int threshold_exp, power_exp, comp_exp;
    cs_double threshold_part = frexpf(threshold, &threshold_exp);
    cs_double power_part = frexpf(power, &power_exp);
    cs_double comp_part = frexpf(FL(1.0) - compression, &comp_exp);
    DAM_VALUE target = dam_scaled(threshold_part * comp_part / power_part,
                                  threshold_exp + comp_exp - power_exp);
    DAM_VALUE offset = {compression, 0, 0};
    dam_align(&target, &offset);
    dam_add(&target.value, &target.tail, offset.value);
    return target;
}

static DAM_VALUE dam_pow(cs_double level, cs_double threshold, cs_double delta,
                         cs_double exponent)
{
    if (exponent == 0) return (DAM_VALUE){1, 0, 0};
    cs_double ratio = level / threshold;
    if (!isfinite(level) || !isfinite(threshold))
      return (DAM_VALUE){powf(ratio, exponent), 0, 0};
    if (ratio > 0x1p-120f && (ratio < FL(0.5) || FABS(exponent) <= FL(8.0))) {
      cs_double target = exponent == 1 ? ratio : powf(ratio, exponent);
      if (target >= 0x1p-120f && target <= 0x1p120f)
        return (DAM_VALUE){target, 0, 0};
    }
    if (isnan(exponent)) return (DAM_VALUE){exponent, 0, 0};
    if (delta == 0)
      return (DAM_VALUE){1, 0, 0};
    if (!isfinite(threshold) || !isfinite(exponent))
      return (DAM_VALUE){exponent > 0 ? FL(0.0) : INFINITY, 0, 0};

    int rate = 0;
    cs_double local_log;
    if (ratio >= FL(0.5)) {
      local_log = log1pf(delta / threshold) * 0x1.715476p+0f;
    } else {
      int level_exp, threshold_exp;
      cs_double level_part = frexpf(level, &level_exp);
      cs_double threshold_part = frexpf(threshold, &threshold_exp);
      rate = level_exp - threshold_exp;
      if (exponent == 1) return dam_scaled(level_part / threshold_part, rate);
      local_log = log2f(level_part / threshold_part);
    }
    const cs_double estimate = ((cs_double)rate + local_log) * exponent;
    if (estimate >= 1024) return (DAM_VALUE){INFINITY, 0, 0};
    if (estimate < -1075) return (DAM_VALUE){0, 0, 0};
    /* Keep the power-of-two product separate from the logarithm of the
       significand so a wide ratio does not round away the fractional part. */
    cs_double coarse = floorf(rate * exponent);
    cs_double rest = fmaf((cs_double)rate, exponent, -coarse) + local_log * exponent;
    cs_double whole = floorf(rest);
    return dam_scaled(exp2f(rest - whole), (int)coarse + (int)whole);
}

static DAM_VALUE dam_move(DAM_VALUE gain, DAM_VALUE target,
                          DAM_VALUE rise, DAM_VALUE fall)
{
    int32_t direction = dam_compare(target, gain);
    if (direction == 0) return gain;
    DAM_VALUE speed = direction > 0 ? rise : fall;
    if (direction < 0) speed.value = -speed.value;
    if (!isfinite(gain.value) || !isfinite(speed.value)) {
      gain = (DAM_VALUE){gain.value + speed.value, 0, 0};
    } else {
      if (gain.exponent != 0 || speed.exponent != 0 ||
          FABS(gain.value) > 0x1p126f || FABS(speed.value) > 0x1p126f)
        dam_align(&gain, &speed);
      dam_add(&gain.value, &gain.tail, speed.value);
    }
    return direction * dam_compare(gain, target) > 0 ? target : gain;
}

static cs_float dam_output(cs_float sample, DAM_VALUE gain)
{
    cs_float product = sample * gain.value;
    if (sample == 0 || gain.value == 0 || !isfinite(sample) || !isfinite(gain.value))
      return product;
    if (gain.exponent == 0 && isfinite(product) && FABS(product) >= FLT_MIN)
      return fmaf(sample, gain.tail, product);
    int exponent;
    cs_double part = frexpf(sample, &exponent);
    dam_normalize(&gain);
    return scalbnf(fmaf(part, gain.tail, part * gain.value), exponent + gain.exponent);
}
#endif

static int32_t daminit(CSOUND *csound, DAM *p)
{
   /* Initialise gain value */

#ifdef USE_FLOAT
    p->gain = (DAM_VALUE){1, 0, 0};
    p->rspeed = dam_speed(CS_ESR, *p->rtime);
    p->fspeed = dam_speed(CS_ESR, *p->ftime);
#else
    p->gain = 1.0;

   /* Compute the gain speed changes from parameter given by Csound */
   /* the computed values are stored in the opcode data structure p */
   /* for later use in the main processing                          */

    p->rspeed = *p->rtime > FL(0.0) ? 1.0 / ((cs_float64)CS_ESR * *p->rtime)
                                  : INFINITY;
    p->fspeed = *p->ftime > FL(0.0) ? 1.0 / ((cs_float64)CS_ESR * *p->ftime)
                                  : INFINITY;
#endif
    p->kthr = -FL(1.0);
    return OK;
}

/*
 * Run-time computation code
 */

static int32_t dam(CSOUND *csound, DAM *p)
{
     IGN(csound);
    cs_float *ain,*aout;
#ifdef USE_FLOAT
    const cs_double threshold = *p->kthreshold, comp1 = *p->icomp1, comp2 = *p->icomp2;
    const cs_double exponent = comp2 >= FL(0.5) && comp2 <= FL(2.0)
      ? (FL(1.0) - comp2) / comp2
      : (comp2 != 0 ? FL(1.0) / comp2 - FL(1.0) : INFINITY);
    DAM_VALUE gain, target;
    cs_double power, power_tail;
#else
    cs_float64 threshold, gain, comp1, comp2, exponent;
    cs_float64 power, tg;
#endif
    cs_float *powerPos;
    cs_float *powerBuffer;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t i, nsmps = CS_KSMPS;

    /* Initialize power value and buffer at first ksamp computed as
     * it depends on kthreshold
     */
    if (p->kthr < FL(0.0)) {
      cs_float x = (p->kthr = *(p->kthreshold))/(cs_float)POWER_BUFSIZE;
      p->power = (cs_double)x * POWER_BUFSIZE;
#ifdef USE_FLOAT
      CS_PRODUCT_RESIDUAL(p->power_tail, x, (cs_float)POWER_BUFSIZE, p->power);
#endif
      /* Initialise table as threshhold changed */
      for (i=0;i<POWER_BUFSIZE;i++) {
        p->powerBuffer[i] = x;
      }
      p->powerPos = p->powerBuffer;
    }

    ain         = p->ain;
    aout        = p->aout;
    gain        = p->gain;
#ifdef USE_FLOAT
    power_tail  = p->power_tail;
#else
    threshold   = *(p->kthreshold);
    comp1       = *(p->icomp1);
    comp2       = *(p->icomp2);
    exponent    = comp2 != 0.0 ? 1.0/comp2 - 1.0 : INFINITY;
#endif
    powerPos    = p->powerPos;
    powerBuffer = p->powerBuffer;
    power       = p->power;

 /* Process ksmps samples */
    if (UNLIKELY(offset)) memset(aout, '\0', offset*sizeof(cs_float));
     if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&aout[nsmps], '\0', early*sizeof(cs_float));
    }
   for (i=offset;i<nsmps;i++) {

        /* Estimates the current power level */

#ifdef USE_FLOAT
      cs_float level = FABS(ain[i]) / (cs_float)(POWER_BUFSIZE*ROOT2);
      if (LIKELY(isfinite(level) && isfinite(power) && isfinite(*powerPos))) {
        dam_add(&power, &power_tail, -*powerPos);
        dam_add(&power, &power_tail, level);
      } else {
        power = (power - *powerPos) + level;
        power_tail = 0;
      }
      *powerPos++ = level;
#else
      power -= *powerPos;
      *powerPos = FABS(ain[i])/(cs_float)(POWER_BUFSIZE*ROOT2);
      power    += (*powerPos++);
#endif
      if ((powerPos-powerBuffer)==POWER_BUFSIZE) {
        powerPos = p->powerBuffer;
      }
      if (power < FL(0.0)) {
        power = FL(0.0);
#ifdef USE_FLOAT
        power_tail = 0;
#endif
      }

      /* Looks where the power is related to the threshold
         and compute target gain */

#ifdef USE_FLOAT
      cs_double delta;
      {
        CS_SMOOTH_ORDER
        CS_SMOOTH_ROUND(head_delta, power - threshold);
        delta = head_delta + power_tail;
      }
      if (delta > FL(0.0)) {
        target = dam_upper_gain(power, threshold, delta, power_tail, comp1);
      } else if (power > FL(0.0)) {
        target = dam_pow(power, threshold, delta, exponent);
      } else {
        target = comp2 < FL(1.0) ? (DAM_VALUE){0, 0, 0}
                 : comp2 == FL(1.0) ? (DAM_VALUE){1, 0, 0} : gain;
      }
      gain = dam_move(gain, target, p->rspeed, p->fspeed);
      aout[i] = dam_output(ain[i], gain);
#else
      if (power>threshold) {
        tg = comp1 + (1.0-comp1)*(threshold/power);
      }
      else if (power > FL(0.0)) {
        tg = pow(power/threshold, exponent);
      }
      else {
        /* Compression tends to zero gain at silence; unity stays unity.
           Expansion has no finite limit, so retain its current gain. */
        tg = comp2 < FL(1.0) ? FL(0.0)
             : comp2 == FL(1.0) ? FL(1.0) : gain;
      }

      /* move gain toward target */

      if (gain<tg) {
        gain += p->rspeed;
        if (gain>tg) gain = tg;
      }
      else if (gain>tg) {
        gain -= p->fspeed;
        if (gain<tg) gain = tg;
      }

      /* compute output */

      aout[i] = (cs_float)(ain[i]*gain);
#endif
    }

    /* Store the last gain value for next call */

    p->gain     = gain;
    p->power    = power;
#ifdef USE_FLOAT
    p->power_tail = power_tail;
#endif
    p->powerPos = powerPos;

    return OK;
}

#define S(x)    sizeof(x)

static OENTRY localops[] = {
{ "dam",     S(DAM),  0,     "a",    "akiiii",(SUBR)daminit, (SUBR)dam },
};

int32_t dam_init_(CSOUND *csound)
{
    return csound->AppendOpcodes(csound, &(localops[0]),
                                 (int32_t
                                  ) (sizeof(localops) / sizeof(OENTRY)));
}

