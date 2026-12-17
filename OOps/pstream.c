/*
    pstream.c:

    Copyright (C) 2001 Richard Dobson, John ffitch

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

/* TODO:
   split into two files: pvsimp.c for just the CARL anal/synth code, under LGPL,
   pvsops.c for everythng else, under ????
*/

#include "csoundCore.h"
#include "pstream.h"
#include "pvfileio.h"
#include "strarg2name.h"

#ifdef _DEBUG
#include <assert.h>
#endif

/* Assignment owns its copy, including track and sliding frames. */
#define FASSIGN_FRAME_BYTES(p) \
    ((p)->fsrc->format == PVS_TRACKS || (p)->fsrc->format < 0 ? \
     (p)->fsrc->frame.size : \
     ((size_t)(p)->fsrc->N + 2) * \
     ((p)->fsrc->sliding ? sizeof(cs_float) * CS_KSMPS : sizeof(cs_float32)))

int32_t fassign_set(CSOUND *csound, FASSIGN *p)
{
    size_t framesize;
    if (p->fout == p->fsrc)
      return OK;
    framesize = FASSIGN_FRAME_BYTES(p);
    if (UNLIKELY(p->fsrc->frame.auxp == NULL || framesize == 0 ||
                 p->fsrc->frame.size < framesize))
      return csound->InitError(csound, "%s\n",
                               Str("fsig = : source is not initialised"));

    p->fout->N = p->fsrc->N;
    p->fout->NB = p->fsrc->NB;
    p->fout->overlap = p->fsrc->overlap;
    p->fout->winsize = p->fsrc->winsize;
    p->fout->wintype = p->fsrc->wintype;
    p->fout->format = p->fsrc->format;
    p->fout->sliding = p->fsrc->sliding;
    csound->AuxAlloc(csound, framesize, &p->fout->frame);
    memcpy(p->fout->frame.auxp, p->fsrc->frame.auxp, framesize);
    p->fout->framecount++;
    /* Force a copy on the first performance pass, even for a late start. */
    p->lastframe = p->fsrc->framecount - 1;
    p->lastout = p->fout->framecount;
    return OK;
}


int32_t fassign(CSOUND *csound, FASSIGN *p)
{
    size_t framesize;
    if (p->fout == p->fsrc)
      return OK;
    framesize = FASSIGN_FRAME_BYTES(p);
    if (UNLIKELY(!fsigs_equal(p->fout, p->fsrc) ||
                 (p->fsrc->sliding && p->fout->NB != p->fsrc->NB) ||
                 p->fsrc->frame.auxp == NULL ||
                 p->fout->frame.auxp == NULL ||
                 p->fsrc->frame.size < framesize ||
                 p->fout->frame.size < framesize))
      return csound->PerfError(csound, &(p->h), "%s\n",
                               Str("fsig = : incompatible frames"));

    /* A second assignment may have changed the destination while this
       source stayed on the same frame. Sliding frames change every block. */
    if (p->fsrc->sliding || p->lastframe != p->fsrc->framecount ||
        p->lastout != p->fout->framecount) {
      memcpy(p->fout->frame.auxp, p->fsrc->frame.auxp, framesize);
      p->lastframe = p->fsrc->framecount;
      /* Keep output updates increasing when switching sources or restarting
         a producer whose frame counter has gone back to the beginning. */
      p->lastout = ++p->fout->framecount;
    }

    return OK;
}

#undef FASSIGN_FRAME_BYTES

/************* OSCBANK SYNTH ***********/

int32_t pvadsynset(CSOUND *csound, PVADS *p)
{
    /* get params from input fsig */
    /* we trust they are legit! */
    int32_t i;
    PVSDAT  *fs = p->fsig;
    int32_t N = fs->N;
    int32_t numbins,n_oscs;
    int32_t startbin,binincr;
    int64_t lastbin;
    cs_double value;
    cs_float *p_x;

    if (UNLIKELY(fs->sliding))
      return csound->InitError(csound, Str("Sliding version not yet available\n"));
    p->overlap = fs->overlap;
    /* a moot question, whether window params are relevant for adsyn?*/
    /* but for now, we validate all params in fsig */
    p->winsize = fs->winsize;
    p->wintype = fs->wintype;
    p->fftsize = N;
    numbins = N/2 + 1;                     /* max possible */
    value = (cs_double)*p->n_oscs;
    if (UNLIKELY(!(value >= 1.0 && value < (cs_double)numbins + 1.0)))
      return csound->InitError(csound, Str("pvsadsyn: bad value for inoscs\n"));
    n_oscs = (int32_t)value;             /* user param */
    /* remove this when I know how to do it... */
    if (UNLIKELY(fs->format != PVS_AMP_FREQ))
      return csound->InitError(csound,
                               Str("pvadsyn: format must be amp-freq (0).\n"));
    p->format = fs->format;
    /* interesting question: could noscs be krate variable?
     * answer: yes, but adds complexity to oscbank,
               as have to set/reset each osc when started and stopped */

    /* check bin params */
    value = (cs_double)*p->ibinoffset;
    if (UNLIKELY(!(value > -1.0 && value < (cs_double)numbins)))
      return csound->InitError(csound,
                               Str("pvsadsyn: ibinoffset out of range.\n"));
    startbin = (int32_t)value;                 /* default 0 */
    value = (cs_double)*p->ibinincr;
    if (UNLIKELY(!(value >= 1.0 && value < (cs_double)numbins + 1.0)))
      return csound->InitError(csound,
                               Str("pvsadsyn: ibinincr must be positive and "
                                   "no larger than the number of bins.\n"));
    binincr = (int32_t)value;                  /* default 1 */
    lastbin = (int64_t)startbin +
              (int64_t)(n_oscs - 1) * (int64_t)binincr;
    if (UNLIKELY(lastbin >= numbins))
      return csound->InitError(csound, Str("pvsadsyn: "
                              "ibinoffset + ((inoscs - 1) * ibinincr) "
                              "too large.\n"));
    p->startbin = startbin;
    p->binincr = binincr;
    p->lastbin = (int32_t)lastbin;

    p->outptr = 0;
    p->lastframe = 0;
/*  p->one_over_sr = (float) CS_ONEDSR; */
/*  p->pi_over_sr = (float) CS_PIDSR; */
    p->one_over_overlap = (cs_float32)(FL(1.0) / p->overlap);
    /* alloc for all oscs;
       in case we can do something with them dynamically, one day */
    csound->AuxAlloc(csound, numbins * sizeof(cs_float),&p->a);
    csound->AuxAlloc(csound, numbins * sizeof(cs_float),&p->x);
    csound->AuxAlloc(csound, numbins * sizeof(cs_float),&p->y);
    csound->AuxAlloc(csound, numbins * sizeof(cs_float),&p->amps);
    csound->AuxAlloc(csound, numbins * sizeof(cs_float),&p->lastamps);
    csound->AuxAlloc(csound, numbins * sizeof(cs_float),&p->freqs);
    csound->AuxAlloc(csound, p->overlap * sizeof(cs_float),&p->outbuf);
    /* initialize oscbank */
    p_x = (cs_float *) p->x.auxp;
    for (i=0;i < numbins;i++)
      p_x[i] = FL(1.0);

    return OK;
}
/* c/o John Lazzaro, for SAOL, and many other sources */
static inline cs_float fastoscil(const cs_float *a, cs_float *x, cs_float *y)
{
    *x = *x - *a * *y;
    *y = *y + *a * *x;
    /* expensive, but worth it for evenness ? */
    if (*y < FL(-1.0)) *y = FL(-1.0);
    if (*y > FL(1.0))  *y = FL(1.0);
    return *y;
}

static void adsyn_frame(CSOUND *csound, PVADS *p)
{
    int32_t i,j;
    int32_t startbin,lastbin,binincr;
    cs_float *outbuf = (cs_float *) (p->outbuf.auxp);

    cs_float32 *frame;        /* RWD MUST be 32bit */
    cs_float *a,*x,*y;
    cs_float *amps,*freqs,*lastamps;
    cs_float ffac    = *p->kfmod;
    cs_float nyquist = CS_ESR * FL(0.5);
    /* we add to outbuf, so clear it first*/
    memset(p->outbuf.auxp,0,p->overlap * sizeof(cs_float));

    frame     = (cs_float32 *) p->fsig->frame.auxp;
    a         = (cs_float *) p->a.auxp;
    x         = (cs_float *) p->x.auxp;
    y         = (cs_float *) p->y.auxp;
    amps      = (cs_float *) p->amps.auxp;
    freqs     = (cs_float *) p->freqs.auxp;
    lastamps  = (cs_float *) p->lastamps.auxp;
    startbin  = p->startbin;
    binincr   = p->binincr;
    lastbin   = p->lastbin;

    /*update amps, freqs*/
    for (i=startbin;i <= lastbin;i+=binincr) {
      amps[i] = frame[i*2];
      /* lazy: force all freqs positive! */
      freqs[i] = ffac * FABS(frame[(i*2)+1]);
      /* kill stuff over Nyquist. Need to worry about vlf values? */
      if (freqs[i] > nyquist)
        amps[i] = FL(0.0);
      a[i] = FL(2.0) * SIN(freqs[i] * CS_PIDSR);
    }

    /* we need to interp amplitude, but seems we can avoid doing freqs too,
       for pvoc so can use direct calc for speed.
       But large overlap size is not a good idea.
       If compiler cannot inline fastoscil,
       would be worth doing so by hand here ?
     */
    for (i=startbin;i <= lastbin;i+=binincr) {
      cs_float thisamp = lastamps[i];
      cs_float delta_amp = (amps[i] - thisamp) * p->one_over_overlap;

      for (j=0;j < p->overlap;j++) {
        outbuf[j] += thisamp *  fastoscil(a+i,x+i,y+i);
        thisamp += delta_amp;
      }
      lastamps[i] = amps[i];
    }
}

static cs_float adsyn_tick(CSOUND *csound, PVADS *p)
{
    cs_float *outbuf = (cs_float *) (p->outbuf.auxp);

    if (p->outptr== p->fsig->overlap) {
      adsyn_frame(csound, p);
      p->outptr = 0;
      p->lastframe = p->fsig->framecount;
    }
    return  outbuf[p->outptr++];
}

int32_t pvadsyn(CSOUND *csound, PVADS *p)
{
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t i, nsmps = CS_KSMPS;

    cs_float *aout = p->aout;

    if (UNLIKELY(p->outbuf.auxp==NULL)) {
      return csound->PerfError(csound,&(p->h),
                               Str("pvsynth: Not initialised.\n"));
    }
    if (UNLIKELY(offset)) memset(aout, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&aout[nsmps], '\0', early*sizeof(cs_float));
    }
    for (i=offset;i < nsmps;i++)
      aout[i] = adsyn_tick(csound, p);
    return OK;
}

/******* PVSCROSS ***********/

int32_t pvscrosset(CSOUND *csound, PVSCROSS *p)
{
    PVSDAT  *fsrc = p->fsrc;
    PVSDAT  *fout = p->fout;
    int32_t N = fsrc->N;
    /* source fsig */
    p->overlap = fsrc->overlap;
    p->winsize = fsrc->winsize;
    p->wintype = fsrc->wintype;
    p->fftsize = N;
    p->format  = fsrc->format;

    if (UNLIKELY(p->format != PVS_AMP_FREQ && p->format != PVS_AMP_PHASE))
      return csound->InitError(csound, "%s\n",
                               Str("pvscross: signal format must be "
                                   "amp-phase or amp-freq"));
    /* make sure fdest is same format */
    if (UNLIKELY(!fsigs_equal(fsrc,p->fdest)))
      return csound->InitError(csound, Str("pvscross: source and dest signals "
                              "must have same format\n"));
    fout->N =  N;
    fout->overlap = p->overlap;
    fout->winsize = p->winsize;
    fout->wintype = p->wintype;
    fout->format = p->format;
    fout->sliding = fsrc->sliding;
    fout->NB = fsrc->NB;
    fout->framecount = 1;
    p->lastframe = 0;
    if (fsrc->sliding) {
      csound->AuxAlloc(csound, ((size_t)N + 2) * sizeof(cs_float) * CS_KSMPS,
                       &fout->frame);
      return OK;
    }
    /* setup output signal */
    /* RWD MUST be 32bit */
    csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float32), &fout->frame);
    return OK;
}

int32_t pvscross(CSOUND *csound, PVSCROSS *p)
{
    int32_t i,N = p->fftsize;
    cs_float amp1 = FABS(*p->kamp1);
    cs_float amp2 = FABS(*p->kamp2);
    cs_float32 *fsrc = (cs_float32 *) p->fsrc->frame.auxp;    /* RWD all must be 32bit */
    cs_float32 *fdest = (cs_float32 *) p->fdest->frame.auxp;
    cs_float32 *fout = (cs_float32 *) p->fout->frame.auxp;

    if (UNLIKELY(fout==NULL))
      return csound->PerfError(csound,&(p->h),
                               Str("pvscross: not initialised\n"));

    /* make sure sigs have same format as output */
    if (UNLIKELY(!fsigs_equal(p->fout,p->fsrc)))
      return csound->PerfError(csound,&(p->h),
                               Str("pvscross: mismatch in fsrc format\n"));
    if (UNLIKELY(!fsigs_equal(p->fout,p->fdest)))
      return csound->PerfError(csound,&(p->h),
                               Str("pvscross: mismatch in fdest format\n"));
    if (p->fsrc->sliding) {
      CMPLX *fout, *fsrc, *fdest;
      uint32_t offset = p->h.insdshead->ksmps_offset;
      uint32_t early  = p->h.insdshead->ksmps_no_end;
      uint32_t n, nsmps = CS_KSMPS;
      int32_t NB = p->fsrc->NB;
      nsmps -= early;
      fout = (CMPLX *) p->fout->frame.auxp;
      if (UNLIKELY(offset))
        memset(fout, 0, (size_t)offset * NB * sizeof(CMPLX));
      if (UNLIKELY(early))
        memset(fout + (size_t)nsmps * NB, 0,
               (size_t)early * NB * sizeof(CMPLX));
      for (n=offset; n<nsmps; n++) {
        fsrc = (CMPLX *) p->fsrc->frame.auxp + (size_t)n * NB;
        fdest = (CMPLX *) p->fdest->frame.auxp + (size_t)n * NB;
        fout = (CMPLX *) p->fout->frame.auxp + (size_t)n * NB;
        for (i=0; i<NB;i++) {
          fout[i].re = (fsrc[i].re * amp1) + (fdest[i].re * amp2);
        /* copy src freqs to output, unmodified */
          fout[i].im = fsrc[i].im;
        }
      }
      return OK;
   }
    /* only process when a new frame is ready */
    if (p->lastframe < p->fsrc->framecount) {
      /* Matching analysis properties do not require matching frame counters. */
      for (i=0;i < N+2;i+=2) {
        fout[i] = (cs_float32) ((fsrc[i] * amp1) + (fdest[i] * amp2));
        /* copy src freqs to output, unmodified */
        fout[i+1] = (cs_float32) fsrc[i+1];
      }
      p->fout->framecount = p->lastframe = p->fsrc->framecount;
    }
    return OK;
}

/******** PVSFREAD ************/

static int32_t pvsfreadset_(CSOUND *csound, PVSFREAD *p, int32_t stringname)
{
    PVOCEX_MEMFILE  pp;
    uint32   N;
    char            pvfilnam[MAXNAME];

    if (stringname) strname_bounded(csound, pvfilnam, MAXNAME-1, ((STRINGDAT*)p->ifilno)->data);
    else if (IsStringCode(*p->ifilno))
      strname_bounded(csound, pvfilnam, MAXNAME-1, csoundGetArgString(csound, *p->ifilno));
    else strarg2name_bounded(csound, pvfilnam, sizeof(pvfilnam), p->ifilno, "pvoc.", 0);

    if (UNLIKELY(csoundPVOCEX_LoadFile(csound, pvfilnam, &pp) != 0)) {
      return csound->InitError(csound, Str("Failed to load PVOC-EX file\n"));
    }
    p->ptr = 0;
    p->overlap = pp.overlap;
    p->winsize = pp.winsize;
    p->fftsize = pp.fftsize;
    p->wintype = pp.wintype;
    p->format  = pp.format;
    p->chans   = pp.chans;
    p->nframes = pp.nframes;
    p->arate   = CS_ESR / (cs_float) pp.overlap;
    p->membase = (cs_float32*) pp.data;

    if (UNLIKELY(p->overlap < (int32_t)CS_KSMPS || p->overlap < 10))
      return csound->InitError(csound, Str("Sliding version not yet available\n"));
    if (UNLIKELY(p->nframes <= 0))
      return csound->InitError(csound, Str("pvsfread: file is empty!\n"));
    /* special case if only one frame - it is an impulse response */
    if (UNLIKELY(p->nframes == 1))
      return csound->InitError(csound, Str("pvsfread: file has only one frame "
                              "(= impulse response).\n"));
    if (UNLIKELY(p->overlap < (int32_t)CS_KSMPS))
      return csound->InitError(csound, Str("pvsfread: analysis frame overlap "
                              "must be >= ksmps\n"));
    p->blockalign = (p->fftsize+2) * p->chans;
    if (UNLIKELY((*p->ichan) >= p->chans))
      return csound->InitError(csound, Str("pvsfread: ichan value exceeds "
                              "file channel count.\n"));
    if (UNLIKELY((int32_t) (*p->ichan) < 0))
      return csound->InitError(csound,
                               Str("pvsfread: ichan cannot be negative.\n"));

    N = p->fftsize;
    /* setup output signal */
    csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float32), &p->fout->frame);
    /* init sig with first frame from file,
       regardless (always zero amps, but with bin freqs) */
    p->chanoffset = (int32_t) CS_FLOAT2LRND(*p->ichan) * (N + 2);
    memcpy((cs_float32 *) p->fout->frame.auxp,               /* RWD MUST be 32bit */
           (cs_float32 *) pp.data + (int32_t) p->chanoffset,    /* RWD MUST be 32bit */
           (size_t) ((int32_t) (N + 2) * (int32_t) sizeof(cs_float32)));
    p->membase += p->blockalign;  /* move to 2nd frame in file, as startpoint */
    p->nframes--;
    p->fout->N           =  N;
    p->fout->overlap = p->overlap;
    p->fout->winsize = p->winsize;
    p->fout->wintype = p->wintype;
    p->fout->format  = p->format;
    p->fout->framecount = 1;
    p->lastframe = 0;
    return OK;
}


int32_t pvsfreadset(CSOUND *csound, PVSFREAD *p){
  return pvsfreadset_(csound,p, 0);
  }

int32_t pvsfreadset_S(CSOUND *csound, PVSFREAD *p){
  return pvsfreadset_(csound,p, 1);
  }


int32_t pvsfread(CSOUND *csound, PVSFREAD *p)
{
    int32_t i,j;
    cs_float pos = *p->kpos;
    cs_float framepos,frac;
    int32_t frame1pos,/*frame2pos,*/framesize,n_mcframes;

    cs_float32 *pmem,*pframe1,*pframe2;               /* RWD all MUST be 32bit */
    cs_float32 *fout = (cs_float32 *) p->fout->frame.auxp;

    if (UNLIKELY(fout==NULL))
      return csound->PerfError(csound,&(p->h),
                               Str("pvsfread: not initialised.\n"));

    pmem = (cs_float32 *) p->membase;
    framesize = p->fftsize+2;
    n_mcframes = p->nframes / p->chans;

    if (p->ptr>=p->overlap) {
      if (UNLIKELY(pos < FL(0.0)))
        pos = FL(0.0);     /* or report as error... */
      framepos = pos * p->arate;
      frame1pos = (int32_t) framepos;

      if (frame1pos>= n_mcframes -1) {
        /* just return final frame */
        pframe1 = pmem + (p->blockalign * (n_mcframes -1)) + p->chanoffset;
        /* for (i=0;i < framesize;i++) */
        /*   *fout++ = *pframe1++; */
        memcpy(fout, pframe1, sizeof(cs_float32)*framesize);
      }
      else {
        /* gotta interpolate */
        /* any optimizations possible here ?
           Avoid v samll frac values ? higher-order interp ? */
        //frame2pos = frame1pos+p->chans;
        frac = framepos - (cs_float) frame1pos;
        pframe1 = pmem + (frame1pos * p->blockalign) + p->chanoffset;
        pframe2 = pframe1 + p->blockalign;
        for (i=0;i < framesize;i+=2) {
          cs_float amp,freq;
          j       = i+1;
          amp     = pframe1[i] + frac * (pframe2[i] - pframe1[i]);
          freq    = pframe1[j] + frac * (pframe2[j] - pframe1[j]);
          fout[i] = (cs_float32) amp;
          fout[j] = (cs_float32) freq;
        }
      }
      p->ptr -= p->overlap;
      p->fout->framecount++;
      p->lastframe = p->fout->framecount;
    }
    p->ptr += CS_KSMPS;

    return OK;
}

/************* PVSMASKA ****************/
int32_t pvsmaskaset(CSOUND *csound, PVSMASKA *p)
{
    uint32_t i;
    cs_float *ftable;
    uint32_t N = p->fsrc->N;
    uint32_t nbins = N/2 + 1;
    /* source fsig */
    p->overlap = p->fsrc->overlap;
    p->winsize = p->fsrc->winsize;
    p->wintype = p->fsrc->wintype;
    p->format  = p->fsrc->format;
    p->fftsize = N;
    if (UNLIKELY(!((p->format==PVS_AMP_FREQ) || (p->format==PVS_AMP_PHASE))))
      return csound->InitError(csound, Str("pvsmaska: "
                              "signal format must be amp-phase or amp-freq.\n"));
    /* setup output signal */
    p->fout->N =  N;
    p->fout->overlap = p->overlap;
    p->fout->winsize = p->winsize;
    p->fout->wintype = p->wintype;
    p->fout->format  = p->format;
    p->fout->sliding = p->fsrc->sliding;
    p->fout->NB = p->fsrc->NB;
    p->fout->framecount = 1;
    p->lastframe = 0;
    if (p->fsrc->sliding) {
      csound->AuxAlloc(csound, ((size_t)N + 2) * sizeof(cs_float) * CS_KSMPS,
                       &p->fout->frame);
    }
    else
      {
        /* RWD MUST be 32bit */
        csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float32), &p->fout->frame);
      }
    p->maskfunc = csound->FTFind(csound, p->ifn);
    if (UNLIKELY(p->maskfunc==NULL))
      return NOTOK;

    /* require at least size of nbins */
    if (UNLIKELY(p->maskfunc->flen + 1 <         nbins))
      return csound->InitError(csound, Str("pvsmaska: ftable too small.\n"));

    /* clip any negative values in table */
    ftable = p->maskfunc->ftable;
    for (i=0;i < p->maskfunc->flen+1;i++)
      if (ftable[i] < FL(0.0)) ftable[i] = FL(0.0);

    p->nwarned = p->pwarned = 0;
    return OK;
}

int32_t pvsmaska(CSOUND *csound, PVSMASKA *p)
{
    int32_t i;
    int32_t /*flen, */nbins;
    cs_float *ftable;
    cs_float32 *fout,*fsrc;                      /* RWD MUST be 32bit */
    cs_float32 margin, depth = (cs_float32)*p->kdepth;

    //flen = p->maskfunc->flen + 1;
    ftable = p->maskfunc->ftable;
    fout = (cs_float32 *) p->fout->frame.auxp;   /* RWD both MUST be 32bit */
    fsrc = (cs_float32 *) p->fsrc->frame.auxp;

    if (UNLIKELY(fout==NULL || fsrc==NULL))
      return csound->PerfError(csound,&(p->h),
                               Str("pvsmaska: not initialised\n"));
    if (UNLIKELY(p->fsrc->N != p->fftsize ||
                 !fsigs_equal(p->fout, p->fsrc)))
      return csound->PerfError(csound, &(p->h), "%s\n",
                               Str("pvsmaska: input format changed; "
                                   "reinitialise pvsmaska"));

    if (depth < FL(0.0)) {
      /* need the warning: but krate linseg can give below-zeroes incorrectly */
      if (UNLIKELY(!p->nwarned))  {
        csound->Warning(csound, Str("pvsmaska: negative value for kdepth; "
                     "clipped to zero.\n"));
        p->nwarned = 1;
      }
      depth = 0.0f;
    }
    if (UNLIKELY(depth > 1.0f)) {
      if (UNLIKELY(!p->pwarned))  {
        csound->Warning(csound, Str("pvsmaska: kdepth > 1: clipped.\n"));
        p->pwarned = 1;
      }
      depth = 1.0f;
    }
    /* massage into internal mapping */
    /* user 0 --> my 1
       user 1 ---> my 0
       user 0.75 -->my 0.25
    */
    depth = (1.0f - depth);

    margin = 1.0f - depth;
    if (p->fsrc->sliding) {
      int32_t NB = p->fsrc->NB;
      CMPLX *fout, *fsrc;
      uint32_t offset = p->h.insdshead->ksmps_offset;
      uint32_t early  = p->h.insdshead->ksmps_no_end;
      uint32_t n, nsmps = CS_KSMPS;
      cs_float amp = FL(1.0);
      nsmps -= early;
      fout = (CMPLX *) p->fout->frame.auxp;
      if (UNLIKELY(offset))
        memset(fout, 0, (size_t)offset * NB * sizeof(CMPLX));
      if (UNLIKELY(early))
        memset(fout + (size_t)nsmps * NB, 0,
               (size_t)early * NB * sizeof(CMPLX));
      for (n=offset; n<nsmps; n++) {
        fout = (CMPLX *) p->fout->frame.auxp + (size_t)n * NB;
        fsrc = (CMPLX *) p->fsrc->frame.auxp + (size_t)n * NB;
        for (i=0; i<NB; i++) {
          amp = depth + margin * ftable[i];
          fout[i].re = fsrc[i].re * amp;
          fout[i].im = fsrc[i].im;
        }
      }
      return OK;
    }
    nbins = p->fftsize/2 + 1;
    /* only process when a new frame is ready */
    if (p->lastframe < p->fsrc->framecount) {
      cs_float amp = FL(1.0);
      int32_t aindex, findex;
      for (i=0;i < nbins;i++) {
        amp = depth + margin * ftable[i];
        aindex = i*2;
        findex = aindex +1;
        fout[aindex] = (cs_float32)(fsrc[aindex] * amp);
        /* freqs are unmodified */
        fout[findex] = (cs_float32) fsrc[findex];
      }

      p->fout->framecount = p->lastframe = p->fsrc->framecount;
    }
    return OK;
}

/**************PVSFTW ******************/

int32_t pvsftwset(CSOUND *csound, PVSFTW *p)
{
    int32_t i;
    cs_float *ftablea,*ftablef;
    cs_float32 *fsrc;                                        /* RWD MUST be 32bit */
    int32_t flena,flenf,nbins, N = p->fsrc->N;
    /* source fsig */
    p->overlap = p->fsrc->overlap;
    p->winsize = p->fsrc->winsize;
    p->wintype = p->fsrc->wintype;
    p->format  = p->fsrc->format;
    p->fftsize = N;
    p->outfna  = p->outfnf = NULL;
    p->lastframe = 0;

    if (UNLIKELY(!((p->format==PVS_AMP_FREQ) || (p->format==PVS_AMP_PHASE))))
      return csound->InitError(csound, Str("pvsftw: signal format must be "
                                           "amp-phase or amp-freq.\n"));
    if (UNLIKELY(*p->ifna != FL(0.0) && *p->ifna < FL(1.0)))
      return csound->InitError(csound, Str("pvsftw: bad value for ifna.\n"));
    if (UNLIKELY(*p->ifnf < 0.0f))                /* 0 = notused */
      return csound->InitError(csound, Str("pvsftw: bad value for ifnf.\n"));
    if (UNLIKELY(p->fsrc->sliding))
      return csound->InitError(csound, Str("Sliding version not yet available\n"));
    fsrc = (cs_float32 *) p->fsrc->frame.auxp;               /* RWD MUST be 32bit */
    if (UNLIKELY(fsrc==NULL))
      return csound->InitError(csound, Str("pvsftw: not initialised\n"));
    /* init table, one presumes with zero amps */
    nbins = p->fftsize/2 + 1;
    /* A zero table number disables amplitude export. */
    if (*p->ifna != FL(0.0)) {
      p->outfna = csound->FTFind(csound, p->ifna);
      if (UNLIKELY(p->outfna==NULL))
        return NOTOK;
      flena = p->outfna->flen + 1;
      if (UNLIKELY(flena < nbins))
        return csound->InitError(csound, Str("pvsftw: amps ftable too small.\n"));
      ftablea = p->outfna->ftable;
      for (i=0;i < nbins;i++)
        ftablea[i] = fsrc[i*2];
    }

    /* freq table? */
    if ((int32_t) *p->ifnf >= 1) {
      p->outfnf = csound->FTFind(csound, p->ifnf);
      if (UNLIKELY(p->outfnf==NULL))
        return NOTOK;
      ftablef = p->outfnf->ftable;
      if (ftablef) {
        flenf = p->outfnf->flen+1;
        if (UNLIKELY(flenf < nbins))
          return csound->InitError(csound,
                                   Str("pvsftw: freqs ftable too small.\n"));
        for (i=0;i < nbins;i++)
          ftablef[i] = fsrc[(i*2) + 1];
      }
    }

    return OK;
}

int32_t pvsftw(CSOUND *csound, PVSFTW *p)
{
    int32_t i;
    int32_t nbins;
    cs_float *ftablea = NULL, *ftablef = NULL;
    cs_float32 *fsrc;                /* RWD MUST be 32bit */

    fsrc = (cs_float32 *) p->fsrc->frame.auxp;

    if (UNLIKELY(fsrc==NULL))
      return csound->PerfError(csound,&(p->h),
                               Str("pvsftw: not initialised\n"));
    if (UNLIKELY(p->fsrc->sliding || p->fsrc->N != p->fftsize ||
                 p->fsrc->format != p->format))
      return csound->PerfError(csound, &(p->h),
                               Str("pvsftw: source format changed; reinitialise\n"));
    if (p->outfna) {
      ftablea = p->outfna->ftable;
      if (UNLIKELY(ftablea==NULL))
        return csound->PerfError(csound,&(p->h),
                                 Str("pvsftw: no amps ftable!\n"));
    }
    if (p->outfnf) {
      ftablef = p->outfnf->ftable;
      if (UNLIKELY(ftablef==NULL))
        return csound->PerfError(csound,&(p->h),
                                 Str("pvsftw: no freqs ftable!\n"));
    }
    nbins = p->fftsize/2 + 1;

    /* Reinitializing the source can restart its frame counter. */
    if (p->lastframe != p->fsrc->framecount) {
      /* write amps */
      if (ftablea)
        for (i=0;i < nbins;i++)
          ftablea[i] = fsrc[i*2];
      /* freqs */
      if (ftablef)
        for (i=0;i < nbins;i++)
          ftablef[i] = fsrc[i*2 + 1];

      p->lastframe = p->fsrc->framecount;
      /* tell everyone about it */
      *p->kflag = FL(1.0);
    }
    else
      *p->kflag = FL(0.0);
    return OK;
}

/************ PVSFTR ****************/

int32_t pvsftrset(CSOUND *csound, PVSFTR *p)
{
    int32_t i;
    cs_float32 *fdest;                         /* RWD MUST be 32bit */
    int32_t flena,flenf,nbins, N = p->fdest->N;
    /* source fsig */
    p->overlap   = p->fdest->overlap;
    p->winsize   = p->fdest->winsize;
    p->wintype   = p->fdest->wintype;
    p->format    = p->fdest->format;
    p->fftsize   = N;
    p->infna     = p->infnf = NULL;
    p->ftablea   = p->ftablef = NULL;
    p->lastframe = 0;
    nbins        = p->fftsize/2 + 1;
 
    if (UNLIKELY(!((p->format==PVS_AMP_FREQ) || (p->format==PVS_AMP_PHASE))))
      return csound->InitError(csound, Str("pvsftr: signal format must be "
                              "amp-phase or amp-freq.\n"));
    /* ifn = 0 = notused */
    if (UNLIKELY(*p->ifna < FL(0.0)))
      return csound->InitError(csound, Str("pvsftr: bad value for ifna.\n"));
    if (UNLIKELY(*p->ifnf < FL(0.0)))
      return csound->InitError(csound, Str("pvsftr: bad value for ifnf.\n"));
    if (UNLIKELY(p->fdest->sliding))
      return csound->InitError(csound, Str("Sliding version not yet available\n"));
    fdest = (cs_float32 *) p->fdest->frame.auxp;             /* RWD MUST be 32bit */
    if (UNLIKELY(fdest==NULL))
      return csound->InitError(csound, Str("pvsftr: not initialised\n"));

    /* Validate both tables before modifying the shared spectral frame. */
    if ((int32_t) *p->ifna != 0) {
      p->infna = csound->FTFind(csound, p->ifna);
      if (UNLIKELY(p->infna==NULL))
        return NOTOK;
      p->ftablea = p->infna->ftable;
      flena = p->infna->flen + 1;
      if (UNLIKELY(flena < nbins))
        return csound->InitError(csound, Str("pvsftr: amps ftable too small.\n"));
    }
    /* freq table? */
    if ((int32_t) *p->ifnf >= 1) {
      p->infnf = csound->FTFind(csound, p->ifnf);
      if (UNLIKELY(p->infnf==NULL))
        return NOTOK;
      p->ftablef = p->infnf->ftable;
      flenf = p->infnf->flen+1;
      if (UNLIKELY(flenf < nbins))
        return csound->InitError(csound, Str("pvsftr: freqs ftable too small.\n"));
    }

    if (p->ftablea)
      for (i=0;i < nbins;i++)
        fdest[i*2] = (cs_float32) p->ftablea[i];
    if (p->ftablef)
      for (i=0;i < nbins;i++)
        fdest[i*2 + 1] = (cs_float32) p->ftablef[i];

    return OK;
}

int32_t pvsftr(CSOUND *csound, PVSFTR *p)
{
    int32_t   i;
    int32_t nbins;
    cs_float32 *fdest;                       /*RWD MUST be 32bit */

    fdest = (cs_float32 *) p->fdest->frame.auxp;
    if (UNLIKELY(fdest==NULL))
      return csound->PerfError(csound,&(p->h),
                               Str("pvsftr: not initialised\n"));
    if (UNLIKELY(p->fdest->sliding || p->fdest->N != p->fftsize ||
                 p->fdest->format != p->format))
      return csound->PerfError(csound, &(p->h),
                               Str("pvsftr: signal format changed; reinitialise\n"));
    nbins = p->fftsize/2 + 1;

    /* Reinitializing the producer can restart its frame counter. */
    if (p->lastframe != p->fdest->framecount) {
      if (p->ftablea) {
        for (i=0;i < nbins;i++)
          fdest[i*2] = (cs_float32) p->ftablea[i];
      }
      if (p->ftablef) {
        for (i=0;i < nbins;i++)
          fdest[(i*2) + 1] = (cs_float32) p->ftablef[i];
      }
      p->lastframe = p->fdest->framecount;
    }
    return OK;
}

/************** PVSINFO ***********/

int32_t pvsinfo(CSOUND *csound, PVSINFO *p)
{
   IGN(csound);
#ifdef _DEBUG
    /* init stage opcode : this should always be a proper fsig */
    assert(p->fsrc->frame.auxp != NULL);
#endif
    *p->ioverlap = (cs_float) p->fsrc->overlap;
    *p->inumbins = (cs_float) (p->fsrc->N / 2) + 1;
    *p->iwinsize = (cs_float) p->fsrc->winsize;
    *p->iformat  = (cs_float) p->fsrc->format;
    return OK;
}
