/*
    follow.c:

    Copyright (C) 1994, 1999 Paris Smaragdis, John ffitch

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

        /*      Envelope follower by Paris Smaragdis    */
        /*      Berklee College of Music Csound development team */
        /*      Copyright (c) August 1994.  All rights reserve */
        /*      Improvements 1999 John ffitch */

#include "stdopcod.h"
#include <math.h>
#include "follow.h"

#ifdef USE_FLOAT
#define FOLLOW_LENGTH_FITS(length) ((length) < FL(2147483648.0))
#else
#define FOLLOW_LENGTH_FITS(length) ((length) <= (cs_double)INT32_MAX)
#endif

static int32_t flwset(CSOUND *csound, FOL *p)
{
    cs_double sample_rate = (cs_double)CS_ESR;
    /* Preserve cs_float rounding before checking the integer conversion. */
    cs_double length = (cs_double)(*p->len * CS_ESR);

    p->wgh = p->max = FL(0.0);
    if (UNLIKELY(!(length >= (cs_double)INT32_MIN &&
                   FOLLOW_LENGTH_FITS(length))))
      return csound->InitError(csound, Str("follow: invalid period %f\n"),
                               *p->len);
    p->length = (int32)length;
    if (UNLIKELY(p->length<=0L)) {           /* RWD's suggestion */
      csound->Warning(csound, "%s\n", Str("follow - zero length!"));
      if (UNLIKELY(!(sample_rate >= FL(1.0) &&
                     FOLLOW_LENGTH_FITS(sample_rate))))
        return csound->InitError(csound, "%s\n",
                                 Str("follow: sample rate is out of range"));
      p->length = (int32)CS_ESR;
    }
    p->count = p->length;
    return OK;
}

                                /* Use absolute value rather than max/min */
static int32_t follow(CSOUND *csound, FOL *p)
{
     IGN(csound);
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    cs_float       *in = p->in, *out = p->out;
    cs_float       max = p->max;
    int32       count = p->count;

    if (UNLIKELY(offset)) memset(out, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&out[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++) {
      cs_float sig = FABS(in[n]);
      if (sig > max) max = sig;
      if (UNLIKELY(--count == 0L)) {
        p->wgh = max;
        max = FL(0.0);
        count = p->length;
      }
      out[n] = p->wgh;
    }
    p->max = max;
    p->count = count;
    return OK;
}

/* The Jean-Marc Jot (IRCAM) envelope follower, from code by
   Bram.DeJong@rug.ac.be and James Maccartney posted on music-dsp;
   Transferred to csound by JPff, 2000 feb 12
*/
/* Nonpositive times keep the 0.1-second fallback. */
#define FOLLOW2_COEFFICIENT(coeff, time) do { \
    cs_double exponent; \
    CS_SMOOTH_EXPONENT(exponent, (cs_double)-6.90775527898, \
      (time) <= FL(0.0) ? (cs_double)0.1 : (cs_double)(time), (cs_double)CS_ESR); \
    CS_SMOOTH_COEFFICIENT(coeff, exponent); \
  } while (0)

static int32_t envset(CSOUND *csound, ENV *p)
{
    p->lastatt = *p->attack;
    FOLLOW2_COEFFICIENT(p->attack_coeff, p->lastatt);
    p->lastrel = *p->release;
    FOLLOW2_COEFFICIENT(p->release_coeff, p->lastrel);
    p->envelope = FL(0.0);
    CS_SMOOTH_RESET(p);
    return OK;
}

static int32_t envext(CSOUND *csound, ENV *p)
{
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    cs_double      envelope = p->envelope;
    CS_SMOOTH_LOAD(p)
    cs_float       *in = p->in, *out = p->out;
    if (p->lastatt!=*p->attack) {
      p->lastatt = *p->attack;
      FOLLOW2_COEFFICIENT(p->attack_coeff, p->lastatt);
    }
    if (p->lastrel!=*p->release) {
      p->lastrel = *p->release;
      FOLLOW2_COEFFICIENT(p->release_coeff, p->lastrel);
    }
    const CS_SMOOTH_COEFF attack = p->attack_coeff, release = p->release_coeff;
    if (UNLIKELY(offset)) memset(out, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&out[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset;n<nsmps;n++) {
      const cs_double inp = (cs_double)FABS(in[n]);
      const CS_SMOOTH_COEFF coeff = envelope < inp ? attack : release;
      CS_SMOOTH_ADVANCE(envelope, correction, inp, coeff);
      out[n] = (cs_float)envelope;
    }
    p->envelope = envelope;
    CS_SMOOTH_STORE(p);
    return OK;
}

#undef FOLLOW2_COEFFICIENT

#define S(x)    sizeof(x)

static OENTRY localops[] = {
{ "follow",   S(FOL),   0,  "a",    "ai",   (SUBR)flwset,  (SUBR)follow  },
{ "follow2",  S(ENV),   0,  "a",    "akk",  (SUBR)envset,  (SUBR)envext  }
};

int32_t follow_init_(CSOUND *csound)
{
    return csound->AppendOpcodes(csound, &(localops[0]),
                                 (int32_t
                                  ) (sizeof(localops) / sizeof(OENTRY)));
}
