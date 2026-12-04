/*  sndloop.c sndloop flooper pvsarp pvsvoc

Copyright (c) Victor Lazzarini, 2004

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

SNDLOOP

asig, krec  sndloop  ain, kpitch, ktrig, idur, ifad

A sound looper with pitch control.

INIT

idur - loop duration in seconds
ifad - crossfade duration in seconds

PERFORMANCE

asig - output signal
krec - 'rec on' signal, 1 when recording, 0 otherwise
kpitch - pitch control (transposition ratio)
kon - on signal: when 0, processing is bypassed. When switched on (kon >= 1),
the opcode starts recording until the loop memory is full. It then plays
the looped sound until it is switched off again (kon = 0). Another recording
can start again with kon >= 1.

FLOOPER

asig flooper kamp, kpitch, istart, idur, ifad, ifn

Function-table crossfading looper.

INIT

istart - starting point of loop (in secs)
idur - loop duration (secs)
ifad - crossfade duration (secs)

PERFORMANCE

asig - output signal
kamp - amplitude scaling
kpitch - pitch control (transposition ratio)

FLOOPER2

asig flooper2 kamp, kpitch, kloopstart, kloopend, kcrossfade,
              ifn [, istart, imode, ifenv]

Function-table crossfading looper with variable loop parameters and
different looping modes.

INIT

ifn - sound source function table. Non-power-of-two and deferred allocation
tables are allowed.
istart - playback starting point in secs, only applicable to loop modes 0 & 2
         [def:0]
imode - loop modes: 0 forward, 1 backward, 2 back-and-forth [def: 0]
ifenv - if non-zero, crossfade envelope shape table number. 0, the default, sets
the crossfade to linear.

PERFORMANCE

kamp - amplitude scaling
kpitch - playback pitch ratio (1 - normal, > 1 faster, < 1 slower). Negative
ratios are not allowed.
kloopstart - loop start point (secs). Note that although k-rate, loop parameters
such as this are only updated once per loop cycle.
kloopend - loop end point (secs), updated once per loop cycle.
kcrossfade - crossfade length (secs), updated once per loop cycle and limited to
loop length.


PVSARP

fsig pvsarp fin, kcf, kdepth, kgain

Spectral arpeggiator

PERFORMANCE

fin - input pv streaming signal
kcf - centre freq of arpeggiation (normalised 0 - 1.0,
corresponding to 0 - Nyquist)
kdepth - depth of attenuation of surrounding frequency bins
kgain - gain applied to the bin at the centre frequency

PVSVOC

fsig pvsvoc fenv,fexc,kdepth, kgain

Applies the spectral envelope of one sound to the frequencies (excitation) of
another.

PERFORMANCE

fenv - spectral envelope signal
fexc - excitation signal
kdepth - depth of effect (0-1)
kgain - signal gain

*/

#include "stdopcod.h"
#include "pstream.h"

typedef struct _sndloop {
  OPDS h;
  cs_float *out, *recon;       /* output,record on */
  cs_float *sig, *pitch, *on;  /* in, pitch, sound on */
  cs_float *dur, *cfd;         /* duration, crossfade  */
  AUXCH buffer;             /* loop memory */
  int32  wp;                /* writer pointer */
  cs_double rp;                /* read pointer  */
  int32  cfds;              /* crossfade in samples */
  int32 durs;               /* duration in samples */
  int32_t  rst;                 /* reset indicator */
  cs_float inc;                /* fade in/out increment/decrement */
  cs_float  a;                 /* fade amp */
} sndloop;

typedef struct _flooper {
  OPDS h;
  cs_float *out[2];  /* output */
  cs_float *amp, *pitch, *start, *dur, *cfd, *ifn;
  AUXCH buffer; /* loop memory */
  FUNC  *sfunc;  /* function table */
  int32 strts;   /* start in samples */
  int32  durs;   /* duration in samples */
  cs_double  ndx;   /* table lookup ndx */
  int32_t nchnls;
  int32_t   loop_off;
} flooper;


typedef struct _flooper2 {
  OPDS h;
  cs_float *out[2];  /* output */
  cs_float *amp, *pitch, *loop_start, *loop_end,
    *crossfade, *ifn, *start, *imode, *ifn2, *iskip, *ijump;
  FUNC  *sfunc;  /* function table */
  FUNC *efunc;
  cs_float count;
  int32_t lstart, lend,cfade, mode;
  cs_double  ndx[2];    /* table lookup ndx */
  int32_t firsttime, init;
  cs_float ostart, oend;
  int32_t nchnls;
} flooper2;


typedef struct _flooper3 {
  OPDS h;
  cs_float *out;  /* output */
  cs_float *amp, *pitch, *loop_start, *loop_end,
    *crossfade, *ifn, *start, *imode, *ifn2, *iskip;
  FUNC  *sfunc;  /* function table */
  FUNC *efunc;
  int32 count;
  int32_t lstart, lend,cfade, mode;
  int32  ndx[2];    /* table lookup ndx */
  int32_t firsttime, init;
  int32_t lobits,lomask;
  cs_float lodiv;
} flooper3;

typedef struct _pvsarp {
  OPDS h;
  PVSDAT  *fout;
  PVSDAT  *fin;
  cs_float   *cf;
  cs_float   *kdepth;
  cs_float   *gain;
  uint32   lastframe;
} pvsarp;

typedef struct _pvsvoc {
  OPDS h;
  PVSDAT  *fout;
  PVSDAT  *fin;
  PVSDAT  *ffr;
  cs_float   *kdepth;
  cs_float   *gain;
  cs_float   *kcoefs;
  AUXCH   fenv, ceps, fexc;
  uint32   lastframe;
} pvsvoc;

typedef struct _pvsmorph {
  OPDS h;
  PVSDAT  *fout;
  PVSDAT  *fin;
  PVSDAT  *ffr;
  cs_float   *kdepth;
  cs_float   *gain;
  uint32   lastframe;
  size_t   framebytes;
} pvsmorph;

static int32_t sndloop_init(CSOUND *csound, sndloop *p)
{
    cs_double durs = *(p->dur)*CS_ESR, cfds = *(p->cfd)*CS_ESR;
    if (UNLIKELY(!(durs >= 1.0 && durs <= (INT32_MAX + 0.0) &&
                   durs <= (cs_double)(SIZE_MAX / sizeof(cs_float)) &&
                   cfds >= 0.0 && cfds <= (INT32_MAX + 0.0))))
      return csound->InitError(csound, "%s\n",
                               Str("sndloop: invalid loop or crossfade duration"));
    p->durs = (int32)durs;
    p->cfds = (int32)cfds;
    if (UNLIKELY(p->durs < p->cfds))
      return
        csound->InitError(csound, "%s\n", Str("crossfade cannot be longer than loop\n"));

    if (UNLIKELY(p->durs > INT32_MAX - p->cfds))
      return csound->InitError(csound, "%s\n",
                               Str("sndloop: recording is too long"));
    p->inc  = p->cfds ? FL(1.0)/p->cfds : FL(0.0);
    p->a    = FL(0.0);
    p->wp   = 0;                  /* intialise write pointer */
    p->rp   = 0.0;
    p->rst  = 1;                  /* reset the rec control */
    if (p->buffer.auxp==NULL ||
       p->buffer.size<p->durs*sizeof(cs_float)) /* allocate memory if necessary */
      csound->AuxAlloc(csound, p->durs*sizeof(cs_float), &p->buffer);
    return OK;
}

static int32_t sndloop_process(CSOUND *csound, sndloop *p)
{
    int32_t on = FABS(*p->on) >= FL(1.0), recon;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t i, nsmps = CS_KSMPS;
    int32 durs = p->durs, cfds = p->cfds, wp = p->wp;
    cs_double rp = p->rp;
    cs_float a = p->a, inc = p->inc;
    cs_float *out = p->out, *sig = p->sig, *buffer = p->buffer.auxp;
    cs_double pitch = *(p->pitch);

    /* Reduce the step once per control block, so sample wrapping is bounded. */
    if (UNLIKELY(!(pitch > -durs && pitch < durs))) {
      pitch = fmod(pitch, (cs_double)durs);
      if (UNLIKELY(!(pitch > -durs && pitch < durs)))
        return csound->PerfError(csound, &p->h, "%s\n",
                                 Str("sndloop: invalid pitch ratio"));
    }

    if (on) recon = p->rst; /* restart recording if switched on again */
    else recon = 0;  /* else do not record */

    if (UNLIKELY(offset)) memset(out, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&out[nsmps], '\0', early*sizeof(cs_float));
    }
    for (i=offset; i < nsmps; i++) {
      if (recon) { /* if the recording is ON */
        /* fade in portion */
        if (wp < cfds) {
          buffer[wp] = sig[i]*a;
          a += inc;
        }
        else {
          if (wp >= durs) { /* fade out portion */
            buffer[wp-durs] += sig[i]*a;
            a -= inc;
          }
          else buffer[wp] = sig[i];  /* middle of loop */
        }
        /* while recording connect input to output directly */
        out[i] = sig[i];
        wp++; /* increment writer pointer */
        if (wp == durs+cfds) {  /* end of recording */
          recon = 0;  /* OFF */
          p->rst = 0; /* reset to 0 */
          /* Continue after the samples already used by the crossfade. */
          rp = cfds < durs ? cfds : 0;
        }
      }
      else {
        if (on) { /* if opcode is ON */
          out[i] = buffer[(int32_t)rp]; /* output the looped sound */
          rp += pitch;        /* read pointer increment */
          if (rp < 0) rp += durs;
          /* The addition above can round up to durs. */
          if (rp >= durs) rp -= durs;
        }
        else {   /* if opocde is OFF */
          out[i] = sig[i]; /* copy input to the output */
          p->rst = 1;   /* reset: ready for new recording */
          wp = 0; /* zero write pointer */
          a = FL(0.0);
        }
      }
    }
    p->rp = rp; /* keep the values */
    p->wp = wp;
    p->a = a;
    *(p->recon) = (cs_float) recon; /* output 'rec on light' */

    return OK;
}

static int32_t flooper_init(CSOUND *csound, flooper *p)
{
    cs_float *tab, *buffer, a = FL(0.0), inc;
    cs_double cfds_f, starts_f, durs_f;
    int32 cfds, starts, durs, i, nchnls;
    uint32_t len;
    size_t buffer_size;

    p->sfunc = csound->FTFind(csound, p->ifn) ;  /* function table */
    if (UNLIKELY(p->sfunc==NULL)) {
      return csound->InitError(csound,"%s\n", Str("function table not found\n"));
    }
    cfds_f = (cs_double)*p->cfd * p->sfunc->gen01args.sample_rate;
    starts_f = (cs_double)*p->start * p->sfunc->gen01args.sample_rate;
    durs_f = (cs_double)*p->dur * p->sfunc->gen01args.sample_rate;

    if (UNLIKELY(!isfinite(starts_f) || starts_f < 0.0))
      return csound->InitError(csound, "%s\n",
                               Str("loop start must be finite and non-negative\n"));
    if (UNLIKELY(!isfinite(durs_f) || durs_f < 1.0))
      return csound->InitError(csound, "%s\n",
                               Str("loop duration must be at least one sample\n"));
    if (UNLIKELY(!isfinite(cfds_f) || cfds_f < 0.0))
      return csound->InitError(csound, "%s\n",
                               Str("crossfade must be finite and non-negative\n"));
    if (UNLIKELY(starts_f > (INT32_MAX + 0.0) || durs_f > (INT32_MAX + 0.0) ||
                 cfds_f > (INT32_MAX + 0.0)))
      return csound->InitError(csound, "%s\n",
                               Str("loop parameters exceed the supported range\n"));

    cfds = (int32)cfds_f;
    starts = (int32)starts_f;
    durs = (int32)durs_f;

    if (UNLIKELY(cfds > durs))
      return csound->InitError(csound,
                               "%s\n", Str("crossfade longer than loop duration\n"));

    tab = p->sfunc->ftable;  /* func table pointer */
    nchnls = p->sfunc->nchanls;
    if (UNLIKELY((uint32_t) nchnls != p->OUTOCOUNT)) {
     return
       csound->InitError(csound,
                         "%s\n", Str("function table channel count does not match output"));
    }
    len = p->sfunc->flen / (uint32_t)nchnls;
    if (UNLIKELY((uint32_t)starts >= len)) {
      return csound->InitError(csound,"%s\n", Str("start time beyond end of table\n"));
    }

    if (UNLIKELY((uint64_t)starts + (uint64_t)durs + (uint64_t)cfds > len)) {
      return csound->InitError(csound,"%s\n", Str("table not long enough for loop\n"));
    }

    buffer_size = ((size_t)durs + 1u) * (size_t)nchnls * sizeof(cs_float);
    if (p->buffer.auxp==NULL ||               /* allocate memory if necessary */
        p->buffer.size < buffer_size)
      csound->AuxAlloc(csound, buffer_size, &p->buffer);

    inc = (cfds > 0 ? FL(1.0)/cfds : FL(0.0)); /* fade envelope incr/decr */
    buffer = p->buffer.auxp;   /* loop memory */

    /* we now write the loop into memory */
    for (i=0; i < durs; i++) {
      size_t dst = (size_t)i * (size_t)nchnls;
      size_t src = ((size_t)starts + (size_t)i) * (size_t)nchnls;
      if (i < cfds) {
        buffer[dst] = a*tab[src];
        if(nchnls == 2) buffer[dst+1] = a*tab[src+1];
        a += inc;
      }
      else {
        buffer[dst] = tab[src];
        if(nchnls == 2) buffer[dst+1] = tab[src+1];
      }
    }
    /*  crossfade section */
    for (i=0; i < cfds; i++) {
      size_t dst = (size_t)i * (size_t)nchnls;
      size_t src = ((size_t)starts + (size_t)durs + (size_t)i) *
                   (size_t)nchnls;
      buffer[dst] += a*tab[src];
      if(nchnls == 2) buffer[dst+1] += a*tab[src+1];
      a -= inc;
    }

    buffer[(size_t)durs*nchnls] = buffer[0]; /* wrap interpolation */
    if (nchnls == 2) buffer[(size_t)durs*nchnls + 1u] = buffer[1];
    p->strts     = starts;
    p->durs      = durs;
    p->ndx       = FL(0.0);   /* lookup index */
    p->loop_off  = 1;
    p->nchnls = nchnls;
    return OK;
}

static int32_t flooper_process(CSOUND *csound, flooper *p)
{
     IGN(csound);
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t i, nsmps = CS_KSMPS;
    int32 end = p->strts+p->durs, durs = p->durs;
    cs_float **aout = p->out, *buffer = p->buffer.auxp;
    cs_float amp = *(p->amp), pitch = *(p->pitch);
    cs_float *tab = p->sfunc->ftable;
    cs_double ndx = p->ndx;
    cs_float  frac;
    int32_t tndx, loop_off = p->loop_off, nchnls = p->nchnls;

    pitch *= p->sfunc->gen01args.sample_rate/CS_ESR;

    if (UNLIKELY(offset)) {
      memset(aout[0], '\0', offset*sizeof(cs_float));
      if(nchnls == 2) memset(aout[1], '\0', offset*sizeof(cs_float));
    }
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&aout[0][nsmps], '\0', early*sizeof(cs_float));
      if(nchnls == 2)
        memset(&aout[1][nsmps], '\0', early*sizeof(cs_float));
    }

    for (i=offset; i < nsmps; i++) {
      tndx = (int32_t) ndx;
      frac = ndx - tndx;
      /* this is the start portion of the sound */
      if (ndx >= 0  && ndx < end && loop_off) {
        tndx  *= nchnls;
        aout[0][i] = amp*(tab[tndx] + frac*(tab[tndx+nchnls] - tab[tndx]));
        if(nchnls == 2) {
          tndx += 1;
          aout[1][i] = amp*(tab[tndx] + frac*(tab[tndx+nchnls] - tab[tndx]));
        }
        ndx += pitch;
      }
      /* this is the loop section */
      else {
        if (loop_off) {
          while(ndx >= end) ndx -= end;
          /* wrap-around, if reading backwards */
          while (tndx < 0) tndx += durs;
          tndx = (int32_t) ndx;
        }
        loop_off = 0;
        tndx *= nchnls;
        aout[0][i] =
          amp*(buffer[tndx] + frac*(buffer[tndx+nchnls] - buffer[tndx]));
        if(nchnls == 2) {
          tndx += 1;
          aout[1][i] =
            amp*(buffer[tndx] + frac*(buffer[tndx+nchnls] - buffer[tndx]));
        }
        ndx += pitch;
        while (ndx < 0) ndx += durs;
        while (ndx >= durs) ndx -= durs;

      }

    }
    p->ndx = ndx;
    p->loop_off = loop_off;
    return OK;
}

static int32_t flooper2_init(CSOUND *csound, flooper2 *p)
{

    p->sfunc = csound->FTFind(csound, p->ifn);  /* function table */
    if (UNLIKELY(p->sfunc==NULL)) {
      return csound->InitError(csound,"%s\n", Str("function table not found\n"));
    }
    if (*p->ifn2 != 0) p->efunc = csound->FTFind(csound, p->ifn2);
    else p->efunc = NULL;

    if (*p->iskip == 0) {
      p->mode = (int32_t) *p->imode;
      if (p->mode == 0 || p->mode == 2) {
        if ((p->ndx[0] = *p->start*p->sfunc->gen01args.sample_rate) < 0)
          p->ndx[0] = 0;
        if (p->ndx[0] >= p->sfunc->flen/p->sfunc->nchanls)
          p->ndx[0] = (cs_double) p->sfunc->flen/p->sfunc->nchanls - 1.0;
        p->count = 0;
      }
      p->init = 1;
      p->firsttime = 1;
      p->cfade = 1;
    }

    p->nchnls = (int32_t)(p->OUTOCOUNT);
    if(p->nchnls != p->sfunc->nchanls) {
      csound->Warning(csound,
       "%s\n", Str("function table channels do not match opcode outputs"));
    }
    return OK;
}

static int32_t flooper2_process(CSOUND *csound, flooper2 *p)
{
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t i, nsmps = CS_KSMPS;
    cs_float out[2], **aout = p->out, sr;
    cs_float amp = *(p->amp), pitch = *(p->pitch);
    cs_float *tab;
    cs_double *ndx = p->ndx;
    cs_float frac0, frac1, *etab;
    int32_t loop_end = p->lend, loop_start = p->lstart,
      crossfade = p->cfade, len;
    cs_float count = p->count, fadein, fadeout;
    int32_t *firsttime = &p->firsttime, elen, mode=p->mode,
        init = p->init, ijump = *p->ijump;
    uint32 tndx0, tndx1, nchnls, onchnls = p->nchnls;
    FUNC *func;

    func = csound->FTFind(csound, p->ifn);

    if(p->sfunc != func) {
    p->sfunc = func;
    if (UNLIKELY(func == NULL))
      return csound->PerfError(csound, &(p->h),
                               Str("table %d invalid\n"), (int32_t) *p->ifn);
    if (p->ndx[0] >= p->sfunc->flen/p->sfunc->nchanls)
       p->ndx[0] = (cs_double) p->sfunc->flen/p->sfunc->nchanls - 1.0;

    if(p->nchnls != p->sfunc->nchanls) {
       csound->Warning(csound,
          "%s\n", Str("function table channels do not match opcode outputs"));
      }
    }
    sr = p->sfunc->gen01args.sample_rate;
    tab = p->sfunc->ftable;
    len = p->sfunc->flen/p->sfunc->nchanls;
    pitch *= p->sfunc->gen01args.sample_rate/CS_ESR;

    if (p->efunc != NULL) {
      etab = p->efunc->ftable;
      elen = p->efunc->flen;
    }
    else {
      etab = NULL;
      elen = 0;
    }

    /* loop parameters & check */
    if (pitch < FL(0.0)) pitch = FL(0.0);
    if (UNLIKELY(offset)) {
      memset(aout[0], '\0', offset*sizeof(cs_float));
      if(onchnls == 2) memset(aout[1], '\0', offset*sizeof(cs_float));
    }
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&aout[0][nsmps], '\0', early*sizeof(cs_float));
      if(onchnls == 2)
        memset(&aout[1][nsmps], '\0', early*sizeof(cs_float));
    }

    if (*firsttime) {
      int32_t loopsize;
      loop_start = (int32_t) (*p->loop_start*sr);
      loop_end =   (int32_t) (*p->loop_end*sr);
      p->lstart = loop_start = loop_start < 0 ? 0 : loop_start;
      p->lend = loop_end =   loop_end > len ? len :
        (loop_end < loop_start ? loop_start : loop_end);
      loopsize = loop_end - loop_start;
      if (*p->crossfade > 0.0)
       crossfade = (int32_t) (*p->crossfade*sr);
      p->ostart = *p->loop_start; p->oend = *p->loop_end;
      if (mode == 1) {
        ndx[0] = (cs_double) loop_end;
        ndx[1] = (cs_double) loop_end;
        count = (cs_float) crossfade;
        p->cfade = crossfade = crossfade > loopsize ? loopsize : crossfade;
      }
      else if (mode == 2) {
        ndx[1] = (cs_double) loop_start - FL(1.0);
        p->cfade = crossfade = crossfade > loopsize/2 ? loopsize/2-1 : crossfade;

      }
      else {
        ndx[1] = (cs_double) loop_start;
        p->cfade = crossfade = crossfade > loopsize ? loopsize : crossfade;
      }
      *firsttime = 0;
    }
    else {
      if (*p->ijump && (mode == 0) &&
         (p->ostart != *p->loop_start ||
          p->oend != *p->loop_end)) {
        if (*p->ijump > 1)
          loop_end = (int32_t)(ndx[0] + crossfade);
        loop_start = *p->loop_start*sr;
        p->ostart = *p->loop_start;
        p->oend = *p->loop_end;
      }
    }
    onchnls = p->nchnls;
    nchnls = p->sfunc->nchanls;
    for (i=offset; i < nsmps; i++) {
      out[0] = out[1] = FL(0.0);
      if (mode == 1) { /* backwards */
        tndx0 = (int32_t) ndx[0];
        frac0 = ndx[0] - tndx0;
        if (ndx[0] > crossfade + loop_start) {
          tndx0 *= nchnls;
          out[0] = amp*(tab[tndx0] + frac0*(tab[tndx0+nchnls] - tab[tndx0]));
          if(onchnls == 2) {
            tndx0 += 1;
            out[1] = amp*(tab[tndx0] + frac0*(tab[tndx0+nchnls] - tab[tndx0]));
          }
        }
        else {
          tndx1 = (int32_t) ndx[1];
          frac1 = ndx[1] - tndx1;
          if (etab==NULL) {
            if(crossfade > 0) //27292
              fadeout = count/crossfade;
            else fadeout = 0.0;
            fadein = FL(1.0) - fadeout;
          }
          else {
             if(crossfade > 0) //27292
               fadeout = elen*count/crossfade;
            else fadeout = 0.0;
            fadein = etab[elen - (int32_t)fadeout];
            fadeout = etab[(int32_t)fadeout];
          }
          tndx1 *= nchnls;
          tndx0 *= nchnls;
          out[0] = amp*(fadeout*(tab[tndx0] + frac0*(tab[tndx0+nchnls] -
                                                     tab[tndx0]))
                        + fadein*(tab[tndx1] + frac1*(tab[tndx1+nchnls] -
                                                      tab[tndx1])));
          if(onchnls == 2) {
          tndx1 += 1;
          tndx0 += 1;
          out[1] = amp*(fadeout*(tab[tndx0] + frac0*(tab[tndx0+nchnls] -
                                                     tab[tndx0]))
                        + fadein*(tab[tndx1] + frac1*(tab[tndx1+nchnls] -
                                                      tab[tndx1])));
          }
          ndx[1]-=pitch;
          count-=pitch;
        }
        ndx[0]-=pitch;

        if (ndx[0] <= loop_start) {
          int32_t loopsize;
          loop_start = (int32_t) (*p->loop_start*sr);
          loop_end =   (int32_t) (*p->loop_end*sr);
          p->lstart = loop_start = loop_start < 0 ? 0 : loop_start;
          p->lend = loop_end =   loop_end > len ? len :
            (loop_end < loop_start ? loop_start : loop_end);
          loopsize = loop_end - loop_start;
          if(*p->crossfade > 0.0)
            crossfade = (int32_t) (*p->crossfade*sr);
          p->cfade = crossfade = crossfade > loopsize ? loopsize : crossfade;
          ndx[0] = ndx[1];
          ndx[1] =  (cs_double)loop_end;
          count=(cs_float)crossfade;
          p->oend = *p->loop_end;
          p->ostart = *p->loop_start;
        }
      }
      else if (mode==2) { /* back and forth */
        out[0] = 0.0;
        if(onchnls == 2) out[1] = 0.0;
        /* this is the forward reader */
        if (init && ndx[0] < loop_start + crossfade) {
          tndx0 = (int32_t) ndx[0];
          frac0 = ndx[0] - tndx0;
          tndx0 *= nchnls;
          out[0] = amp*(tab[tndx0] + frac0*(tab[tndx0+nchnls] - tab[tndx0]));
          if(onchnls == 2) {
            tndx0 += 1;
            out[1] = amp*(tab[tndx0] + frac0*(tab[tndx0+nchnls] - tab[tndx0]));
          }
          ndx[0] += pitch;
        }
        else if (ndx[0] < loop_start + crossfade) {
          if (etab==NULL) fadein = count/crossfade;
          else fadein = etab[(int32_t)(elen*count/crossfade)];
          tndx0 = (int32_t) ndx[0];
          frac0 = ndx[0] - tndx0;
          tndx0 *= nchnls;
          out[0] += amp*fadein*(tab[tndx0] + frac0*(tab[tndx0+nchnls] -
                                                    tab[tndx0]));
          if(onchnls == 2) {
            tndx0 += 1;
            out[1] += amp*fadein*(tab[tndx0] + frac0*(tab[tndx0+nchnls] -
                                                      tab[tndx0]));
          }
          ndx[0] += pitch;
          count  += pitch;
        }
        else if (ndx[0] < loop_end - crossfade) {
          tndx0 = (int32_t) ndx[0];
          frac0 = ndx[0] - tndx0;
          tndx0 *= nchnls;
          out[0] = amp*(tab[tndx0] + frac0*(tab[tndx0+nchnls] - tab[tndx0]));
          if(onchnls == 2) {
           tndx0 += 1;
           out[1] = amp*(tab[tndx0] + frac0*(tab[tndx0+nchnls] - tab[tndx0]));
          }
          ndx[0] += pitch;
          init = 0;
          if (ndx[0] >= loop_end - crossfade) {
            ndx[1] = (cs_double) loop_end;
            count = 0;
          }
        }
        else if (ndx[0] < loop_end) {
          if (etab==NULL) fadeout = FL(1.0) - count/crossfade;
          else  fadeout = etab[(int32_t)(elen*(1.0 - count/crossfade))];
          tndx0 = (int32_t) ndx[0];
          frac0 = ndx[0] - tndx0;
          tndx0 *= nchnls;
          out[0] += amp*fadeout*(tab[tndx0] + frac0*(tab[tndx0+nchnls] -
                                                     tab[tndx0]));
          if(onchnls == 2) {
           tndx0 += 1;
           out[1] += amp*fadeout*(tab[tndx0] + frac0*(tab[tndx0+nchnls] -
                                                      tab[tndx0]));
          }
          ndx[0] += pitch;
          count  += pitch;
        }
        /* this is the backward reader */
        if (ndx[1] > loop_end - crossfade) {
          if (etab==NULL) fadein = count/crossfade;
          else fadein = etab[(int32_t)(elen*count/crossfade)];
          tndx1 = (int32_t) ndx[1];
          frac1 = ndx[1] - tndx1;
          tndx1 *= nchnls;
          out[0] += amp*fadein*(tab[tndx1] + frac1*(tab[tndx1+nchnls] -
                                                    tab[tndx1]));
          if(onchnls == 2) {
            tndx1 += 1;
            out[1] += amp*fadein*(tab[tndx1] + frac1*(tab[tndx1+nchnls] -
                                                      tab[tndx1]));
          }
          ndx[1] -= pitch;
        }
        else if (ndx[1] > loop_start + crossfade) {
          tndx1 = (int32_t) ndx[1];
          frac1 = ndx[1] - tndx1;
          tndx1 *= nchnls;
          out[0] = amp*(tab[tndx1] + frac1*(tab[tndx1+nchnls] - tab[tndx1]));
          if(onchnls == 2) {
            tndx1 += 1;
            out[1] += amp*(tab[tndx1] + frac1*(tab[tndx1+nchnls] - tab[tndx1]));
          }
          ndx[1] -= pitch;
          if (ndx[1] <= loop_start + crossfade) {
            ndx[0] = (cs_double) loop_start;
            count = 0;
          }
        }
        else if (ndx[1] > loop_start) {
          if (etab==NULL) fadeout = FL(1.0) - count/crossfade;
          else fadeout = etab[(int32_t)(elen*(1.0 - count/crossfade))];
          tndx1 = (int32_t) ndx[1];
          frac1 = ndx[1] - tndx1;
          tndx1 *= nchnls;
          out[0] += amp*fadeout*(tab[tndx1] + frac1*(tab[tndx1+nchnls]
                                                     - tab[tndx1]));
          if(onchnls == 2) {
            tndx1 += 1;
            out[1] += amp*fadeout*(tab[tndx1] + frac1*(tab[tndx1+nchnls]
                                                        - tab[tndx1]));
          }
          ndx[1] -= pitch;
          if (ndx[1] <= loop_start) {
            int32_t loopsize;
            loop_start = (int32_t) (*p->loop_start*sr);
            loop_end =   (int32_t) (*p->loop_end*sr);
            p->lstart = loop_start = loop_start < 0 ? 0 : loop_start;
            p->lend = loop_end =   loop_end > len ? len :
              (loop_end < loop_start ? loop_start : loop_end);
            loopsize = loop_end - loop_start;
            if(*p->crossfade > 0.0)
              crossfade = (int32_t) (*p->crossfade*sr);
            p->cfade = crossfade = crossfade > loopsize/2 ?
              loopsize/2-1 : crossfade;
            p->oend = *p->loop_end;
            p->ostart = *p->loop_start;
            ndx[0] = (cs_double) loop_start;
            count = 0;
          }
        }
      }
      else {  /* normal */
        out[0] = 0;
        tndx0 = (uint32) ndx[0];
        frac0 = ndx[0] - tndx0;
        if (ndx[0] < loop_end-crossfade) {
          tndx0 *= nchnls;
          out[0] = amp*(tab[tndx0] + frac0*(tab[tndx0+nchnls] - tab[tndx0]));
          if(onchnls == 2) {
            tndx0 += 1;
            out[1] = amp*(tab[tndx0] + frac0*(tab[tndx0+nchnls] - tab[tndx0]));
          }
          if (ijump) ndx[1] = loop_start;
        }
        else {
          tndx1 = (int32_t) ndx[1];
          frac1 = ndx[1] - tndx1;
          if (etab==NULL) {
            fadein = count/crossfade;
            fadeout = FL(1.0) - fadein;
          }
          else {
            fadein = elen*count/crossfade;
            fadeout = etab[elen - (int32_t)fadein];
            fadein = etab[(int32_t)fadein];
          }
          tndx1 *= nchnls;
          tndx0 *= nchnls;
          out[0] = amp*(fadeout*(tab[tndx0] +
                                 frac0*(tab[tndx0+nchnls] - tab[tndx0]))
                        + fadein*(tab[tndx1] +
                                  frac1*(tab[tndx1+nchnls] - tab[tndx1])));
          if(onchnls == 2) {
            tndx1 += 1;
            tndx0 += 1;
            out[1] = amp*(fadeout*(tab[tndx0] +
                                 frac0*(tab[tndx0+nchnls] - tab[tndx0]))
                        + fadein*(tab[tndx1] +
                                  frac1*(tab[tndx1+nchnls] - tab[tndx1])));
          }
          ndx[1]+=pitch;
          count+=pitch;
        }
        ndx[0]+=pitch;
        if (ndx[0] >= loop_end) {
          int32_t loopsize;
          loop_start = (int32_t) (*p->loop_start*sr);
          loop_end =   (int32_t) (*p->loop_end*sr);
          p->lstart = loop_start = loop_start < 0 ? 0 : loop_start;
          p->lend = loop_end =   loop_end > len ? len :
            (loop_end < loop_start ? loop_start : loop_end);
          loopsize = loop_end - loop_start;
          if(*p->crossfade > 0.0)
            crossfade = (int32_t) (*p->crossfade*sr);
          p->cfade = crossfade = crossfade > loopsize ? loopsize-1 : crossfade;
          ndx[0] = ndx[1];
          ndx[1] = (cs_double)loop_start;
          p->oend = *p->loop_end;
          p->ostart = *p->loop_start;
          count=0;
        }
      }
      aout[0][i] = out[0];
      if(onchnls == 2) aout[1][i] = out[1];
    }

    p->count = count;
    p->cfade = crossfade;
    p->lend = loop_end;
    p->lstart = loop_start;
    p->init = init;
    return OK;
}


/*
static int32_t flooper3_init(CSOUND *csound, flooper3 *p)
{
    int32_t len,i,p2s,lomod;
    p->sfunc = csound->FTFind(csound, p->ifn);
    if (UNLIKELY(p->sfunc==NULL)) {
      return csound->InitError(csound,"%s", Str("function table not found\n"));
    }
    if (*p->ifn2 != 0) p->efunc = csound->FTFind(csound, p->ifn2);
    else p->efunc = NULL;

    len = p->sfunc->flen;
    p->lobits = 0;
    for(i=1; i < len; i<<=1);
    p2s = i;
    for(;(i & MAXLEN)==0; p->lobits++, i<<=1);
    lomod = MAXLEN/p2s;
    p->lomask = lomod - 1;
    p->lodiv = 1.0/lomod;

    if (*p->iskip == 0) {
      p->mode = (int32_t) *p->imode;
      if (p->mode == 0 || p->mode == 2) {
        if ((p->ndx[0] = *p->start*CS_ESR) < 0)
          p->ndx[0] = 0;
        if (p->ndx[0] >= p->sfunc->flen)
          p->ndx[0] = p->sfunc->flen - 1.0;
        p->count = 0;
      }
      p->init = 1;
      p->firsttime = 1;
      p->ndx[0] <<= p->lobits;

    }
    return OK;
}

static int32_t flooper3_process(CSOUND *csound, flooper3 *p)
{
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t i, nsmps = CS_KSMPS;
    int32_t lobits = p->lobits,si,ei;
    cs_float *out = p->out, sr = CS_ESR;
    cs_float amp = *(p->amp), pitch = *(p->pitch);
    cs_float *tab = p->sfunc->ftable, cvt;
    int32 *ndx = p->ndx, lomask = p->lomask, pos;
    cs_float frac0, frac1, *etab, lodiv = p->lodiv;
    int32_t loop_end = p->lend, loop_start = p->lstart, mode = p->mode,
      crossfade = p->cfade, len = p->sfunc->flen, count = p->count;
    cs_float fadein, fadeout;
    int32_t *firsttime = &p->firsttime, elen, init = p->init;
    uint32 tndx0, tndx1;

    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&out[nsmps], '\0', early*sizeof(cs_float));
    }
    if (pitch < FL(0.0)) pitch = FL(0.0);
    if (*firsttime) {
      int32_t loopsize;
      if (UNLIKELY(offset)) memset(out, '\0', offset*sizeof(cs_float));
      loop_start = CS_FLOAT2LRND(*p->loop_start*sr);
      loop_end =   CS_FLOAT2LRND (*p->loop_end*sr);
      p->lstart = loop_start = (loop_start < 0 ? 0 : loop_start);
      p->lend = loop_end =   (loop_end > len ? len :
                              (loop_end < loop_start ? loop_start : loop_end));
      loopsize = loop_end - loop_start;
      crossfade = CS_FLOAT2LRND(*p->crossfade*sr);

      if (mode == 1) {
        ndx[0] = loop_end<<lobits;
        ndx[1] = loop_end<<lobits;
        count = crossfade<<lobits;
        p->cfade = crossfade = crossfade > loopsize ? loopsize : crossfade;
      }
      else if (mode == 2) {
        ndx[1] = (loop_start-1)<<lobits;
        p->cfade = crossfade = crossfade > loopsize/2 ? loopsize/2-1 : crossfade;
      }
      else {
        ndx[1] = loop_start<<lobits;
        p->cfade = crossfade = crossfade > loopsize ? loopsize : crossfade;
      }
      *firsttime = 0;
    }

    if (p->efunc != NULL) {
      etab = p->efunc->ftable;
      elen = p->efunc->flen;
    }
    else {
      etab = NULL;
      elen = 1;
    }
    cvt = (cs_float )elen/p->cfade;
    si = CS_FLOAT2LRND(pitch*(lomask));
    ei = CS_FLOAT2LRND(pitch*(lomask));

    for (i=offset; i < nsmps; i++) {
      if (mode == 0) {
        tndx0 = ndx[0]>>lobits;
        frac0 = (ndx[0] & lomask)*lodiv;
        if (tndx0 < loop_end-crossfade)
          out[i] = amp*(tab[tndx0] + frac0*(tab[tndx0+1] - tab[tndx0]));
        else {
          tndx1 = ndx[1]>>lobits;
          frac1 = (ndx[1] & lomask)*lodiv;
          if (etab==NULL) {
            fadein = (count>>lobits)*cvt;
            fadeout = FL(1.0) - fadein;
          }
          else {
            pos = CS_FLOAT2LRND((count>>lobits)*cvt);
            fadein = etab[pos];
            fadeout = etab[elen - pos];
          }
          out[i] = amp*(fadeout*(tab[tndx0] +
                                 frac0*(tab[tndx0+1] - tab[tndx0]))
                        + fadein*(tab[tndx1] +
                                  frac1*(tab[tndx1+1] - tab[tndx1])));

          ndx[1]+=si;
          count+=ei;
        }
        ndx[0]+=si;
        if (tndx0 >= loop_end) {
          int32_t loopsize;
          loop_start = CS_FLOAT2LRND(*p->loop_start*sr);
          loop_end =   CS_FLOAT2LRND(*p->loop_end*sr);
          p->lstart = loop_start = (loop_start < 0 ? 0 : loop_start);
          p->lend = loop_end =   (loop_end > len ? len :
                                  (loop_end < loop_start ? loop_start : loop_end));
          loopsize = (loop_end - loop_start);
          crossfade =  CS_FLOAT2LRND(*p->crossfade*sr);
          p->cfade = crossfade = crossfade > loopsize ? loopsize : crossfade;
          ndx[0] = ndx[1];
          ndx[1] = loop_start<<lobits;
          count=0;
          cvt = (cs_float)elen/p->cfade;
        }
      }
      else if (mode == 1) {
        tndx0 = ndx[0]>>lobits;
        frac0 = (ndx[0] & lomask)*lodiv;
        if (tndx0 > crossfade + loop_start)
          out[i] = amp*(tab[tndx0] + frac0*(tab[tndx0+1] - tab[tndx0]));
        else {
          tndx1 = ndx[1]>>lobits;
          frac1 = (ndx[1] & lomask)*lodiv;
          if (etab==NULL) {
            fadeout = (count>>lobits)*cvt;
            fadein = FL(1.0) - fadeout;
          }
          else {
            pos = CS_FLOAT2LRND((count>>lobits)*cvt);
            fadeout = etab[pos];
            fadein = etab[elen - pos];
          }
          out[i] = amp*(fadeout*(tab[tndx0] +
                                 frac0*(tab[tndx0+1] - tab[tndx0]))
                        + fadein*(tab[tndx1] +
                                  frac1*(tab[tndx1+1] - tab[tndx1])));

          ndx[1]-=si;
          count-=ei;
        }
        ndx[0]-=si;

        if (tndx0 <= loop_start) {
          int32_t loopsize;
          loop_start = CS_FLOAT2LRND(*p->loop_start*sr);
          loop_end =   CS_FLOAT2LRND(*p->loop_end*sr);
          p->lstart = loop_start = (loop_start < 0 ? 0 : loop_start);
          p->lend = loop_end =   (loop_end > len ? len :
                                  (loop_end < loop_start ? loop_start : loop_end));
          loopsize = (loop_end - loop_start);
          crossfade =  CS_FLOAT2LRND(*p->crossfade*sr);
          p->cfade = crossfade = crossfade > loopsize ? loopsize : crossfade;
          ndx[0] = ndx[1];
          ndx[1] = loop_end<<lobits;
          count=crossfade<<lobits;
          cvt = (cs_float)elen/p->cfade;
        }
      }
      else if (mode == 2) {
        out[i] = 0;

        tndx0 = ndx[0]>>lobits;
        frac0 = (ndx[0] & lomask)*lodiv;
        if (init && tndx0 < loop_start + crossfade) {
          out[i] = amp*(tab[tndx0] + frac0*(tab[tndx0+1] - tab[tndx0]));
          ndx[0] += si;
        }
        else if (tndx0 < loop_start + crossfade) {
          if (etab==NULL) fadein = (count>>lobits)*cvt;
          else {
            pos = CS_FLOAT2LRND((count>>lobits)*cvt);
            fadein = etab[pos];
          }
          out[i] += amp*fadein*(tab[tndx0] + frac0*(tab[tndx0+1] - tab[tndx0]));
          ndx[0] += si;
          count  += ei;
        }
        else if (tndx0 < loop_end - crossfade) {
          out[i] = amp*(tab[tndx0] + frac0*(tab[tndx0+1] - tab[tndx0]));
          ndx[0] += si;
          init = 0;
          tndx0 = ndx[0]>>lobits;
          if (tndx0 >= loop_end - crossfade) {
            ndx[1] = loop_end<<lobits;
            count = 0;
          }
        }
        else if (tndx0 < loop_end) {
          if (etab==NULL) fadeout = FL(1.0) - (count>>lobits)*cvt;
          else {
            pos = CS_FLOAT2LRND((count>>lobits)*cvt);
            fadeout = etab[elen - pos];
          }
          out[i] += amp*fadeout*(tab[tndx0] + frac0*(tab[tndx0+1] - tab[tndx0]));
          ndx[0] += si;
          count  += ei;
        }


        tndx1 = ndx[1]>>lobits;
        frac1 = (ndx[1] & lomask)*lodiv;
        if (tndx1 > loop_end - crossfade) {
          if (etab==NULL) fadein = (count>>lobits)*cvt;
          else {
            pos = CS_FLOAT2LRND((count>>lobits)*cvt);
            fadein = etab[pos];
          }
          out[i] += amp*fadein*(tab[tndx1] + frac1*(tab[tndx1+1] - tab[tndx1]));
          ndx[1] -= si;
        }
        else if (tndx1 > loop_start + crossfade) {
          out[i] = amp*(tab[tndx1] + frac1*(tab[tndx1+1] - tab[tndx1]));
          ndx[1] -= si;
          tndx1 = ndx[1]>>lobits;
          if (tndx1 <= loop_start + crossfade) {
            ndx[0] = loop_start<<lobits;
            count = 0;
          }
        }
        else if (tndx1 > loop_start) {
          if (etab==NULL) fadeout = FL(1.0) - (count>>lobits)*cvt;
          else {
            pos = CS_FLOAT2LRND((count>>lobits)*cvt);
            fadeout = etab[elen - pos];
          }
          out[i] += amp*fadeout*(tab[tndx1] + frac1*(tab[tndx1+1] - tab[tndx1]));
          ndx[1] -= si;
          tndx1 = ndx[1]>>lobits;
          if (tndx1 <= loop_start) {
            int32_t loopsize;
            loop_start = CS_FLOAT2LRND(*p->loop_start*sr);
            loop_end =   CS_FLOAT2LRND(*p->loop_end*sr);
            p->lstart = loop_start = (loop_start < 0 ? 0 : loop_start);
            p->lend = loop_end =
              (loop_end > len ? len :
              (loop_end < loop_start ? loop_start : loop_end));
            loopsize = (loop_end - loop_start);
            crossfade =  CS_FLOAT2LRND(*p->crossfade*sr);
            p->cfade = crossfade =
              crossfade > loopsize/2 ? loopsize/2-1 : crossfade;
            cvt = (cs_float)elen/p->cfade;
          }
        }
      }
    }

    p->count = count;
    p->cfade = crossfade;
    p->lend = loop_end;
    p->lstart = loop_start;
    p->init = init;
    return OK;
}
*/

static int32_t pvsarp_init(CSOUND *csound, pvsarp *p)
{
    int32 N = p->fin->N;

    if (UNLIKELY(p->fin->sliding))
      return csound->InitError(csound, "%s\n",
                               Str("pvsarp: sliding analysis is not supported"));

    if (p->fout->frame.auxp==NULL || p->fout->frame.size<(N+2)*sizeof(cs_float32))
      csound->AuxAlloc(csound,(N+2)*sizeof(cs_float32),&p->fout->frame);
    p->fout->sliding = 0;
    p->fout->N =  N;
    p->fout->overlap = p->fin->overlap;
    p->fout->winsize = p->fin->winsize;
    p->fout->wintype = p->fin->wintype;
    p->fout->format = p->fin->format;
    p->fout->framecount = 1;
    p->lastframe = 0;

    if (UNLIKELY(!((p->fout->format==PVS_AMP_FREQ) ||
                   (p->fout->format==PVS_AMP_PHASE)))) {
      return csound->InitError(csound,
                               "%s\n", Str("pvsarp: signal format must be amp-phase "
                                   "or amp-freq.\n"));
    }

    return OK;
}

static int32_t pvsarp_process(CSOUND *csound, pvsarp *p)
{
    int32 i,j,N = p->fout->N, bins = N/2 + 1;
    cs_float32 g = (cs_float32) *p->gain;
    cs_float kdepth = (cs_float) *(p->kdepth), cf = (cs_float) *(p->cf);
    cs_float32 *fin = (cs_float32 *) p->fin->frame.auxp;
    cs_float32 *fout = (cs_float32 *) p->fout->frame.auxp;

    if (UNLIKELY(fout==NULL)) goto err1;

    if (p->lastframe < p->fin->framecount) {
      /* The target is normalized; 1 selects the Nyquist bin. */
      int32_t target = cf >= 0 ? (cf < 1 ? (int32_t)(cf*bins) : bins-1) : 0;
      kdepth = kdepth >= 0 ? (kdepth <= 1 ? kdepth : FL(1.0)): FL(0.0);
      for (i=j=0;i < N+2;i+=2, j++) {
        if (j == target) fout[i] = fin[i]*g;
        else fout[i] = (cs_float32)(fin[i]*(1-kdepth));
        fout[i+1] = fin[i+1];
      }
      p->fout->framecount = p->lastframe = p->fin->framecount;
    }

    return OK;
 err1:
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("pvsarp: not initialised\n"));
}

static int32_t pvsvoc_init(CSOUND *csound, pvsvoc *p)
{
    int32 N = p->fin->N;

    if (UNLIKELY(p->fin->sliding || p->ffr->sliding))
      return csound->InitError(csound, "%s\n",
                               Str("pvsvoc: sliding analysis is not supported"));
    if (UNLIKELY(p->fin->N != p->ffr->N ||
                 p->fin->overlap != p->ffr->overlap ||
                 p->fin->winsize != p->ffr->winsize ||
                 p->fin->wintype != p->ffr->wintype ||
                 p->fin->format != p->ffr->format))
      return csound->InitError(csound, "%s\n",
                               Str("pvsvoc: input spectra must have matching formats"));

    if (p->fout->frame.auxp==NULL || p->fout->frame.size<(N+2)*sizeof(cs_float32))
      csound->AuxAlloc(csound,(N+2)*sizeof(cs_float32),&p->fout->frame);
    p->fout->sliding = 0;
    p->fout->N =  N;
    p->fout->overlap = p->fin->overlap;
    p->fout->winsize = p->fin->winsize;
    p->fout->wintype = p->fin->wintype;
    p->fout->format = p->fin->format;
    p->fout->framecount = 1;
    p->lastframe = 0;

    if (UNLIKELY(!((p->fout->format==PVS_AMP_FREQ) ||
                   (p->fout->format==PVS_AMP_PHASE)))) {
      return csound->InitError(csound,
                               "%s\n", Str("signal format must be amp-phase "
                                   "or amp-freq.\n"));
    }
   if (p->ceps.auxp == NULL ||
      p->ceps.size < sizeof(cs_float) * (N+2))
    csound->AuxAlloc(csound, sizeof(cs_float) * (N + 2), &p->ceps);
   else
     memset(p->ceps.auxp, 0, sizeof(cs_float)*(N+2));
   if (p->fenv.auxp == NULL ||
       p->fenv.size < sizeof(cs_float) * (N+2))
     csound->AuxAlloc(csound, sizeof(cs_float) * (N + 2), &p->fenv);
   if (p->fexc.auxp == NULL ||
       p->fexc.size < sizeof(cs_float) * (N+2))
     csound->AuxAlloc(csound, sizeof(cs_float) * (N + 2), &p->fexc);

   return OK;
}

static int32_t pvsvoc_process(CSOUND *csound, pvsvoc *p)
{
    int32 i,N = p->fout->N;
    cs_float32 gain = (cs_float32) *p->gain;
    cs_float kdepth = (cs_float) *(p->kdepth);
    cs_float32 *fin = (cs_float32 *) p->fin->frame.auxp;
    cs_float32 *ffr = (cs_float32 *) p->ffr->frame.auxp;
    cs_float32 *fexc = (cs_float32 *) p->fexc.auxp;
    cs_float32 *fout = (cs_float32 *) p->fout->frame.auxp;
    int32_t coefs, j;
    cs_float   *fenv = (cs_float *) p->fenv.auxp;
    cs_float   *ceps = (cs_float *) p->ceps.auxp;
    cs_float32 maxe=0.f, maxa=0.f;

    if (UNLIKELY(fout==NULL)) goto err1;

    if (p->lastframe < p->fin->framecount) {
      cs_float requested_coefs = *p->kcoefs;
      if (!(requested_coefs >= FL(1.0))) requested_coefs = FL(80.0);
      /* At N/2 or above, no coefficients are removed. Clamp before casting. */
      coefs = requested_coefs < N/2 ? (int32_t)requested_coefs : N/2;
      for (j=0; j < 2; j++) {
        cs_float a;
        maxe = 0.f;
        maxa = 0.f;
        for (i=0; i < N; i+=2) {
          a  = (j ? fin[i] : (fexc[i] = ffr[i]));
          maxa = maxa < a ? a : maxa;
          if (a <= 0) a = FL(1e-20);
          fenv[i/2] = log(a);
        }
        for (i=0; i < N; i+=2) {
          ceps[i] = fenv[i/2];
          ceps[i+1] = 0.0;
        }
        csound->InverseComplexFFT(csound, ceps, N/2);
        for (i=coefs; i < N-coefs; i++) ceps[i] = 0.0;
        csound->ComplexFFT(csound, ceps, N/2);
        for (i=0; i < N; i+=2) {
          fenv[i/2] = exp(ceps[i]);
          maxe = maxe < fenv[i/2] ? fenv[i/2] : maxe;
        }
        /* The N/2-point transform excludes Nyquist. Use its magnitude as
           the endpoint envelope, and include it in the normalization. */
        a = j ? fin[N] : (fexc[N] = ffr[N]);
        fenv[N/2] = a;
        maxa = maxa < a ? a : maxa;
        maxe = maxe < a ? a : maxe;
        if (maxe)
          for (i=0; i<N+2; i+=2) {
            if (j) fenv[i/2] *= maxa/maxe;
            if (fenv[i/2] && !j) {
              fenv[i/2] /= maxe;
              fexc[i] /= fenv[i/2];
            }
          }
      }

      kdepth = kdepth >= 0 ? (kdepth <= 1 ? kdepth : FL(1.0)): FL(0.0);
      for (i=0;i < N+2;i+=2) {
        fout[i] = (fenv[i/2]*fexc[i]*kdepth + fin[i]*(FL(1.0)-kdepth))*gain;
        fout[i+1] = ffr[i+1]*(kdepth) + fin[i+1]*(FL(1.0)-kdepth);
      }
      p->fout->framecount = p->lastframe = p->fin->framecount;
    }

    return OK;
 err1:
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("pvsvoc: not initialised\n"));
}

/* Frame counters need not match: each source can start at a different time. */
#define PVSMORPH_MATCH(a, b)                                               \
    ((a)->N == (b)->N && (a)->overlap == (b)->overlap &&                    \
     (a)->winsize == (b)->winsize && (a)->wintype == (b)->wintype &&        \
     (a)->format == (b)->format && (a)->sliding == (b)->sliding &&          \
     (!(a)->sliding || (a)->NB == (b)->NB))

static int32_t pvsmorph_init(CSOUND *csound, pvsmorph *p)
{
    int32 N = p->fin->N;
    size_t samples = p->fin->sliding ? CS_KSMPS : 1;
    size_t itemsize = p->fin->sliding ? sizeof(cs_float) : sizeof(cs_float32);

    if (UNLIKELY(p->fout == p->fin || p->fout == p->ffr))
      return csound->InitError(csound, "%s\n",
                               Str("pvsmorph: output must differ from inputs"));
    if (UNLIKELY(p->fin->format != PVS_AMP_FREQ &&
                 p->fin->format != PVS_AMP_PHASE))
      return csound->InitError(csound, "%s\n",
                               Str("pvsmorph: input format must be amp-freq or amp-phase"));
    if (UNLIKELY(!PVSMORPH_MATCH(p->fin, p->ffr)))
      return csound->InitError(csound, "%s\n",
                               Str("pvsmorph: inputs must have matching analysis settings"));
    if (UNLIKELY(N < 2 || N > INT32_MAX - 2 || (N & 1) ||
                 (p->fin->sliding && p->fin->NB != N / 2 + 1) ||
                 (size_t)N + 2 > SIZE_MAX / itemsize / samples))
      return csound->InitError(csound, "%s\n",
                               Str("pvsmorph: invalid frame size"));
    p->framebytes = ((size_t)N + 2) * itemsize * samples;
    if (UNLIKELY(p->fin->frame.auxp == NULL || p->ffr->frame.auxp == NULL ||
                 p->fin->frame.size < p->framebytes ||
                 p->ffr->frame.size < p->framebytes))
      return csound->InitError(csound, "%s\n",
                               Str("pvsmorph: input frame is not initialised"));

    /* AuxAlloc also clears reused output when reinitialising. */
    csound->AuxAlloc(csound, p->framebytes, &p->fout->frame);
    p->fout->N =  N;
    p->fout->NB = N / 2 + 1;
    p->fout->sliding = p->fin->sliding;
    p->fout->overlap = p->fin->overlap;
    p->fout->winsize = p->fin->winsize;
    p->fout->wintype = p->fin->wintype;
    p->fout->format = p->fin->format;
    p->fout->framecount = 1;
    p->lastframe = 0;

    return OK;
}

static int32_t pvsmorph_process(CSOUND *csound, pvsmorph *p)
{
    int32 i,N = p->fout->N;
    cs_float frint = *p->gain;
    cs_float amint = *p->kdepth;
    cs_float32 *fi1 = (cs_float32 *) p->fin->frame.auxp;
    cs_float32 *fi2 = (cs_float32 *) p->ffr->frame.auxp;
    cs_float32 *fout = (cs_float32 *) p->fout->frame.auxp;

    if (UNLIKELY(!PVSMORPH_MATCH(p->fout, p->fin) ||
                 !PVSMORPH_MATCH(p->fout, p->ffr)))
      return csound->PerfError(csound, &p->h, "%s\n",
                               Str("pvsmorph: analysis settings changed; reinitialise"));
    if (UNLIKELY(fout == NULL || fi1 == NULL || fi2 == NULL ||
                 p->fout->frame.size < p->framebytes ||
                 p->fin->frame.size < p->framebytes ||
                 p->ffr->frame.size < p->framebytes)) goto err1;

    amint = amint > 0 ? (amint <= 1 ? amint : FL(1.0)): FL(0.0);
    frint = frint > 0 ? (frint <= 1 ? frint : FL(1.0)): FL(0.0);
    if (p->fout->sliding) {
      uint32_t offset = p->h.insdshead->ksmps_offset;
      uint32_t early = p->h.insdshead->ksmps_no_end;
      uint32_t n, nsmps = CS_KSMPS - early;
      size_t bins = p->fout->NB;
      CMPLX *out = (CMPLX *)p->fout->frame.auxp;
      const CMPLX *in1 = (CMPLX *)p->fin->frame.auxp;
      const CMPLX *in2 = (CMPLX *)p->ffr->frame.auxp;

      if (UNLIKELY(offset))
        memset(out, 0, (size_t)offset * bins * sizeof(CMPLX));
      if (UNLIKELY(early))
        memset(out + (size_t)nsmps * bins, 0,
               (size_t)early * bins * sizeof(CMPLX));
      for (n=offset; n<nsmps; n++) {
        size_t start = (size_t)n * bins, end = start + bins;
        for (size_t bin=start; bin<end; bin++) {
          out[bin].re = in1[bin].re*(FL(1.0)-amint) + in2[bin].re*amint;
          out[bin].im = in1[bin].im*(FL(1.0)-frint) + in2[bin].im*frint;
        }
      }
      p->fout->framecount = p->fin->framecount;
      return OK;
    }

    if (p->lastframe != p->fin->framecount) {
      for(i=0;i < N+2;i+=2) {
        fout[i] = fi1[i]*(1.0-amint) + fi2[i]*(amint);
        fout[i+1] = fi1[i+1]*(1.0-frint) + fi2[i+1]*(frint);
      }
      p->fout->framecount = p->lastframe = p->fin->framecount;
    }

    return OK;
 err1:
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("pvsmorph: not initialised\n"));
}

#undef PVSMORPH_MATCH

static OENTRY localops[] =
  {
   {"sndloop", sizeof(sndloop),0,
    "ak", "akkii", (SUBR)sndloop_init, (SUBR)sndloop_process},
   {"flooper", sizeof(flooper), TR,
    "mm", "kkiiii", (SUBR)flooper_init, (SUBR)flooper_process},
   {"pvsarp", sizeof(pvsarp), 0,
    "f", "fkkk", (SUBR)pvsarp_init, (SUBR)pvsarp_process},
   {"pvsvoc", sizeof(pvsvoc), 0,
    "f", "ffkkO", (SUBR)pvsvoc_init, (SUBR)pvsvoc_process},
   {"flooper2", sizeof(flooper2), TR,
    "mm", "kkkkkiooooO", (SUBR)flooper2_init, (SUBR)flooper2_process},
  /* {"flooper3", sizeof(flooper3), TR,
     "a", "kkkkkioooo", (SUBR)flooper3_init, (SUBR)flooper3_process},*/
   {"pvsmorph", sizeof(pvsmorph), 0,
    "f", "ffkk", (SUBR)pvsmorph_init, (SUBR)pvsmorph_process}
};

int32_t sndloop_init_(CSOUND *csound)
{
  return csound->AppendOpcodes(csound, &(localops[0]),
                               (int32_t
                                ) (sizeof(localops) / sizeof(OENTRY)));
}
