/*
  pvinterp.c:

  Copyright (C) 1996 Richard Karpen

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

/*****************************************/
/*********** PVINTERP, PVCROSS ***********/
/******** By Richard Karpen 1996 *********/
/*****************************************/

#include "pvoc.h"
#include <math.h>
#include "strarg2name.h"

#define WLN   1         /* time window is WLN*2*ksmps long */
#define OPWLEN (2*WLN*CS_KSMPS)    /* manifest used for final time wdw */

/************************************************************/
/*************PVBUFREAD**************************************/
/************************************************************/

#define PVBUFREAD_INSTANCE "csound.pvoc.source"

/* The most recent reader belongs to this instrument or UDO instance.
   Consumers resolve it at init and keep their pointer during performance. */
static PVBUFREAD **pvbufread_source(CSOUND *csound, INSDS *owner)
{
  return (PVBUFREAD **)csound->QueryInstanceVariable(csound, owner,
                                                   PVBUFREAD_INSTANCE);
}

int32_t pvbufread_deinit(CSOUND *csound, PVBUFREAD *p)
{
  PVBUFREAD **source = pvbufread_source(csound, p->h.insdshead);
  if (source != NULL && *source == p)
    *source = NULL;
  return OK;
}

static int32_t pvbufreadset_(CSOUND *csound, PVBUFREAD *p, int32_t stringname)
{
  char     pvfilnam[MAXNAME];
  PVOCEX_MEMFILE  pp;
  int32_t      frInc, chans; /* THESE SHOULD BE SAVED IN PVOC STRUCT */

  PVBUFREAD **source;
  pvbufread_deinit(csound, p);

  if (p->auxch.auxp == NULL) {              /* if no buffers yet, alloc now */
    /* Assumes PVDATASIZE, PVFFTSIZE, PVWINLEN constant */
    cs_float *fltp;
    csound->AuxAlloc(csound,
                     (PVDATASIZE + PVFFTSIZE * 3 + PVWINLEN) * sizeof(cs_float),
                     &p->auxch);
    fltp = (cs_float *) p->auxch.auxp;
    p->lastPhase = fltp;   fltp += PVDATASIZE;    /* and insert addresses */
    p->fftBuf = fltp;   /* fltp += PVFFTSIZE; */  /* Not needed */
  }

  if (stringname==0){
      if (IsStringCode(*p->ifilno))
        strname_bounded(csound, pvfilnam, sizeof(pvfilnam), csound->GetArgString(csound, *p->ifilno));
      else strarg2name_bounded(csound, pvfilnam, sizeof(pvfilnam), p->ifilno, "pvoc.",0);
                }
  else strname_bounded(csound, pvfilnam, sizeof(pvfilnam), ((STRINGDAT *)p->ifilno)->data);

  if (UNLIKELY(csound->PVOCEX_LoadFile(csound, pvfilnam, &pp) != 0))
    return csound->InitError(csound, Str("PVBUFREAD cannot load %s\n"),
                             pvfilnam);

  p->frSiz = pp.fftsize;
  frInc    = pp.overlap;
  chans    = pp.chans;
  p->asr   = pp.srate;
  if (UNLIKELY(p->asr != CS_ESR)) {                /* & chk the data */
    csound->Warning(csound, Str("%s's srate = %8.0f, orch's srate = %8.0f\n"),
                    pvfilnam, p->asr, CS_ESR);
  }
  if (UNLIKELY(p->frSiz > PVFRAMSIZE)) {
    return csound->InitError(csound,
                             Str("PVOC frame %ld bigger than %ld in %s\n"),
                             (long) p->frSiz, (long) PVFRAMSIZE, pvfilnam);
  }
  if (UNLIKELY(p->frSiz < 128)) {
    return csound->InitError(csound,
                             Str("PVOC frame %ld seems too small in %s\n"),
                             (long) p->frSiz, pvfilnam);
  }
  if (UNLIKELY(chans != 1)) {
    return csound->InitError(csound, Str("%d chans (not 1) in PVOC file %s\n"),
                             (int32_t) chans, pvfilnam);
  }
  p->frPtr = (cs_float32*) pp.data;
  p->maxFr = pp.nframes - 1;
  p->frPktim = (cs_float) CS_KSMPS / (cs_float) frInc;
  p->frPrtim = (*p->ifiletime != FL(0.0) ? p->asr : CS_ESR) / (cs_float) frInc;
  p->prFlg = 1;       /* true */
  /* amplitude scale for PVOC */
  /* p->scale = (cs_float) pp.fftsize * ((cs_float) pp.fftsize / (cs_float) pp.winsize);
   */
  p->scale = (cs_float) pp.fftsize * FL(0.5);
  p->scale *= csound->GetInverseRealFFTScale(csound, pp.fftsize);

  if (UNLIKELY((OPWLEN / 2 + 1) > PVWINLEN )) {
    return csound->InitError(csound, Str("ksmps of %d needs wdw of %d, "
                                         "max is %d for pv %s\n"),
                             CS_KSMPS, (int32_t) (OPWLEN / 2 + 1),
                             (int32_t) PVWINLEN, pvfilnam);
  }

  /* Do not expose a reader until its file and buffers are ready. */
  source = pvbufread_source(csound, p->h.insdshead);
  if (source == NULL) {
    if (csound->CreateInstanceVariable(csound, p->h.insdshead,
          PVBUFREAD_INSTANCE, sizeof(PVBUFREAD *)) != OK)
      return csound->InitError(csound, "%s\n",
                              Str("pvbufread: could not allocate source state"));
    source = pvbufread_source(csound, p->h.insdshead);
  }
  *source = p;
  return OK;
}

int32_t pvbufreadset(CSOUND *csound, PVBUFREAD *p){
  return pvbufreadset_(csound,p,0);
}

int32_t pvbufreadset_S(CSOUND *csound, PVBUFREAD *p){
  return pvbufreadset_(csound,p,1);
}

int32_t pvbufread(CSOUND *csound, PVBUFREAD *p)
{
  cs_float  frIndx;
  cs_float  *buf = p->fftBuf;
  int32_t    size = pvfrsiz(p);

  if (UNLIKELY(p->auxch.auxp == NULL)) goto err1;        /* RWD fix */
  if (UNLIKELY((frIndx = *p->ktimpnt * p->frPrtim) < 0)) goto err2;
  if (frIndx > (cs_float) p->maxFr) {    /* not past last one */
    frIndx = (cs_float) p->maxFr;
    if (UNLIKELY(p->prFlg)) {
      p->prFlg = 0;   /* false */
      csound->Warning(csound, "%s\n", Str("PVOC ktimpnt truncated to last frame"));
    }
  }
  FetchIn(p->frPtr, buf, size, frIndx);
  p->buf = buf;

  return OK;
 err1:
  return csound->PerfError(csound, &(p->h),
                           "%s\n", Str("pvbufread: not initialised"));
 err2:
  return csound->PerfError(csound, &(p->h), "%s\n", Str("PVOC timpnt < 0"));
}

/************************************************************/
/*************PVINTERP**************************************/
/************************************************************/
static int32_t pvinterpset_(CSOUND *csound, PVINTERP *p, int32_t stringname)
{
  uint32_t i;
  char     pvfilnam[MAXNAME];
  PVOCEX_MEMFILE  pp;
  int32_t      frInc, chans; /* THESE SHOULD BE SAVED IN PVOC STRUCT */

  p->pp = PVOC_GetGlobals(csound);
  PVBUFREAD **source = pvbufread_source(csound, p->h.insdshead);
  p->pvbufread = source != NULL ? *source : NULL;
  if (UNLIKELY(p->pvbufread == NULL))
    return csound->InitError(csound,
                             "%s\n", Str("pvinterp: associated pvbufread not found"));

  if (p->auxch.auxp == NULL) {              /* if no buffers yet, alloc now */
    cs_float *fltp;
    csound->AuxAlloc(csound,
                     (PVDATASIZE + PVFFTSIZE * 3 + PVWINLEN) * sizeof(cs_float),
                     &p->auxch);
    fltp = (cs_float *) p->auxch.auxp;
    p->lastPhase = fltp;   fltp += PVDATASIZE;    /* and insert addresses */
    p->fftBuf = fltp;      fltp += PVFFTSIZE;
    p->dsBuf = fltp;       fltp += PVFFTSIZE;
    p->outBuf = fltp;      fltp += PVFFTSIZE;
    p->window = fltp;
  }

  if (stringname==0){
      if (IsStringCode(*p->ifilno))
        strname_bounded(csound, pvfilnam, sizeof(pvfilnam), csound->GetArgString(csound, *p->ifilno));
      else strarg2name_bounded(csound, pvfilnam, sizeof(pvfilnam), p->ifilno, "pvoc.",0);
                }
  else strname_bounded(csound, pvfilnam, sizeof(pvfilnam), ((STRINGDAT *)p->ifilno)->data);;
  if (UNLIKELY(csound->PVOCEX_LoadFile(csound, pvfilnam, &pp) != 0))
    return csound->InitError(csound, Str("PVINTERP cannot load %s\n"),
                             pvfilnam);

  p->frSiz = pp.fftsize;
  frInc    = pp.overlap;
  chans    = pp.chans;
  p->asr   = pp.srate;
  if (UNLIKELY(p->asr != CS_ESR)) {                /* & chk the data */
    csound->Warning(csound, Str("%s's srate = %8.0f, orch's srate = %8.0f\n"),
                    pvfilnam, p->asr, CS_ESR);
  }
  if (UNLIKELY(p->frSiz != p->pvbufread->frSiz)) {
    return csound->InitError(csound,
                             Str("pvinterp: %s: frame size %d does not "
                                 "match pvbufread frame size %d\n"), pvfilnam,
                             (int32_t) p->frSiz, (int32_t) p->pvbufread->frSiz);
  }
  if (UNLIKELY(chans != 1)) {
    return csound->InitError(csound, Str("%d chans (not 1) in PVOC file %s\n"),
                             (int32_t) chans, pvfilnam);
  }
  /* Check that pv->frSiz is a power of two too ? */
  p->frPtr = (cs_float32*) pp.data;
  p->baseFr = 0;  /* point to first data frame */
  p->maxFr = pp.nframes - 1;
  /* highest possible frame index */
  p->frPktim = (cs_float) CS_KSMPS / (cs_float) frInc;
  /* factor by which to mult expand phase diffs (ratio of samp spacings) */
  p->frPrtim = (*p->ifiletime != FL(0.0) ? p->asr : CS_ESR) / (cs_float) frInc;
  /* factor by which to mulitply 'real' time index to get frame index */
  /* amplitude scale for PVOC */
  /* p->scale = (cs_float) pp.fftsize * ((cs_float) pp.fftsize / (cs_float) pp.winsize);
   */
  p->scale = (cs_float) pp.fftsize * FL(0.5);
  p->scale *= csound->GetInverseRealFFTScale(csound, pp.fftsize);
  /* 2*incr/OPWLEN scales down for win ovlp, windo'd 1ce (but 2ce?) */
  /* 1/frSiz is the required scale down before (i)FFT */
  p->prFlg = 1;    /* true */
  p->opBpos = 0;
  p->lastPex = FL(1.0);    /* needs to know last pitchexp to update phase */
  /* Set up time window */
  memset(p->lastPhase,'\0', pvdasiz(p)*sizeof(cs_float));
  /* for (i = 0; i < pvdasiz(p); ++i) {      /\* or maybe pvdasiz(p) *\/ */
  /*   p->lastPhase[i] = FL(0.0); */
  /* } */
  if (UNLIKELY((OPWLEN / 2 + 1) > PVWINLEN)) {
    return csound->InitError(csound, Str("ksmps of %d needs wdw of %d, "
                                         "max is %d for pv %s\n"),
                             CS_KSMPS, (OPWLEN / 2 + 1),
                             PVWINLEN, pvfilnam);
  }
  for (i = 0; i < OPWLEN / 2 + 1; ++i)    /* time window is OPWLEN long */
    p->window[i] = (cs_float) (0.5 - 0.5 * cos(TWOPI*(cs_double)i/(cs_double)OPWLEN));
  /* NB: HANNING */
  memset(p->outBuf, 0, pvfrsiz(p)*sizeof(cs_float));
  /* for (i = 0; i< pvfrsiz(p); ++i) */
  /*   p->outBuf[i] = FL(0.0); */
  MakeSinc(p->pp);                    /* sinctab is same for all instances */
  p->setup = csound->RealFFTSetup(csound, pvfrsiz(p), FFT_INV);

  return OK;
}

int32_t pvinterpset(CSOUND *csound, PVINTERP *p){
  return pvinterpset_(csound,p,0);
}

int32_t pvinterpset_S(CSOUND *csound, PVINTERP *p){
  return pvinterpset_(csound,p,1);
}


int32_t pvinterp(CSOUND *csound, PVINTERP *p)
{
  cs_float   *ar = p->rslt;
  cs_float   frIndx;
  cs_float   *buf = p->fftBuf;
  cs_float   *buf2 = p->dsBuf;
  int32_t     asize = pvdasiz(p); /* fix */
  int32_t     size = pvfrsiz(p);
  int32_t     buf2Size, outlen;
  int32_t     circBufSize = PVFFTSIZE;
  cs_float   pex, scaleFac = p->scale;
  PVBUFREAD *q = p->pvbufread;
  int32    i, j;

  if (UNLIKELY(p->auxch.auxp == NULL)) goto err1;    /* RWD Fix */
  pex = *p->kfmod;
  outlen = (int32_t) (((cs_float) size) / pex);
  /* use outlen to check window/krate/transpose combinations */
  if (UNLIKELY(outlen>PVFFTSIZE))  /* Maximum transposition down is one octave */
    /* ..so we won't run into buf2Size problems */
    goto err2;
  if (UNLIKELY(outlen<(int32_t)(2*CS_KSMPS)))
    goto err3;   /* minimum post-squeeze windowlength */
  buf2Size = OPWLEN;     /* always window to same length after DS */
  if (UNLIKELY((frIndx = *p->ktimpnt * p->frPrtim) < 0)) goto err4;
  if (frIndx > (cs_float)p->maxFr) { /* not past last one */
    frIndx = (cs_float)p->maxFr;
    if (UNLIKELY(p->prFlg)) {
      p->prFlg = 0;   /* false */
      csound->Warning(csound, "%s\n", Str("PVOC ktimpnt truncated to last frame"));
    }
  }
  FetchIn(p->frPtr, buf, size, frIndx);

  /* Here's where the interpolation happens ***********************/
  if (pex > FL(1.0))
    scaleFac /= pex;
  for (i = 0, j = 1; i <= size; i += 2, j += 2) {
    buf[i] = buf[i] * *p->kampscale2;
    q->buf[i] = q->buf[i] * *p->kampscale1;
    buf[j] = buf[j] * *p->kfreqscale2;
    q->buf[j] = q->buf[j] * *p->kfreqscale1;
    buf[i] = (buf[i] + ((q->buf[i] - buf[i]) * *p->kampinterp)) * scaleFac;
    buf[j] = (buf[j] + ((q->buf[j] - buf[j]) * *p->kfreqinterp));
  }
  /*******************************************************************/
  FrqToPhase(buf, asize, pex * (cs_float) CS_KSMPS, p->asr,
             (cs_float) (0.5 * ((pex / p->lastPex) - 1)));
  /* accumulate phase and wrap to range -PI to PI */
  RewrapPhase(buf, asize, p->lastPhase);

  Polar2Real_PVOC(csound, buf, p->setup);

  if (pex != FL(1.0))
    UDSample(p->pp, buf,
             (FL(0.5) * ((cs_float) size - pex * (cs_float) buf2Size)), buf2,
             size, buf2Size, pex);
  else
    memcpy(buf2, buf + (int32_t) ((size - buf2Size) >> 1),
           sizeof(cs_float) * buf2Size);
  ApplyHalfWin(buf2, p->window, buf2Size);

  addToCircBuf(buf2, p->outBuf, p->opBpos, CS_KSMPS, circBufSize);
  writeClrFromCircBuf(p->outBuf, ar, p->opBpos, CS_KSMPS, circBufSize);
  p->opBpos += CS_KSMPS;
  if (UNLIKELY(p->opBpos > circBufSize))
    p->opBpos -= circBufSize;
  addToCircBuf(buf2 + CS_KSMPS, p->outBuf, p->opBpos,
               buf2Size - CS_KSMPS, circBufSize);
  p->lastPex = pex;        /* needs to know last pitchexp to update phase */

  return OK;
 err1:
  return csound->PerfError(csound, &(p->h),
                           "%s\n", Str("pvinterp: not initialised"));
 err2:
  return csound->PerfError(csound, &(p->h),
                           "%s\n", Str("PVOC transpose too low"));
 err3:
  return csound->PerfError(csound, &(p->h),
                           "%s\n", Str("PVOC transpose too high"));
 err4:
  return csound->PerfError(csound, &(p->h), "%s\n", Str("PVOC timpnt < 0"));
}

/************************************************************/
/************* PVCROSS **************************************/
/************************************************************/
static int32_t pvcrossset_(CSOUND *csound, PVCROSS *p, int32_t stringname)
{
  uint32_t i;
  char     pvfilnam[MAXNAME];
  PVOCEX_MEMFILE  pp;
  int32_t      frInc, chans; /* THESE SHOULD BE SAVED IN PVOC STRUCT */

  p->pp = PVOC_GetGlobals(csound);
  PVBUFREAD **source = pvbufread_source(csound, p->h.insdshead);
  p->pvbufread = source != NULL ? *source : NULL;
  if (UNLIKELY(p->pvbufread == NULL))
    return csound->InitError(csound,
                             "%s\n", Str("pvcross: associated pvbufread not found"));

  if (p->auxch.auxp == NULL) {              /* if no buffers yet, alloc now */
    cs_float *fltp;
    csound->AuxAlloc(csound,
                     (PVDATASIZE + PVFFTSIZE * 3 + PVWINLEN) * sizeof(cs_float),
                     &p->auxch);
    fltp = (cs_float *) p->auxch.auxp;
    p->lastPhase = fltp;   fltp += PVDATASIZE;    /* and insert addresses */
    p->fftBuf = fltp;      fltp += PVFFTSIZE;
    p->dsBuf = fltp;       fltp += PVFFTSIZE;
    p->outBuf = fltp;      fltp += PVFFTSIZE;
    p->window = fltp;
  }
  if (stringname==0){
    if (IsStringCode(*p->ifilno))
      strname_bounded(csound, pvfilnam, sizeof(pvfilnam), csound->GetArgString(csound, *p->ifilno));
    else strarg2name_bounded(csound, pvfilnam, sizeof(pvfilnam), p->ifilno, "pvoc.",0);
  }
  else strname_bounded(csound, pvfilnam, sizeof(pvfilnam), ((STRINGDAT *)p->ifilno)->data);

  if (UNLIKELY(csound->PVOCEX_LoadFile(csound, pvfilnam, &pp) != 0))
    return csound->InitError(csound,  Str("PVCROSS cannot load %s\n"), pvfilnam);

  p->frSiz = pp.fftsize;
  frInc    = pp.overlap;
  chans    = pp.chans;
  p->asr   = pp.srate;
  if (UNLIKELY(p->asr != CS_ESR)) {                /* & chk the data */
    csound->Warning(csound, Str("%s's srate = %8.0f, orch's srate = %8.0f\n"),
                    pvfilnam, p->asr, CS_ESR);
  }
  if (UNLIKELY(p->frSiz != p->pvbufread->frSiz)) {
    return csound->InitError(csound,
                             Str("pvcross: %s: frame size %d does not "
                                 "match pvbufread frame size %d\n"), pvfilnam,
                             (int32_t) p->frSiz, (int32_t) p->pvbufread->frSiz);
  }
  if (UNLIKELY(chans != 1)) {
    return csound->InitError(csound, Str("%d chans (not 1) in PVOC file %s\n"),
                             (int32_t) chans, pvfilnam);
  }
  /* Check that pv->frSiz is a power of two too ? */
  p->frPtr = (cs_float32*) pp.data;
  p->baseFr = 0;  /* point to first data frame */
  p->maxFr = pp.nframes - 1;
  /* highest possible frame index */
  p->frPktim = (cs_float) CS_KSMPS / (cs_float) frInc;
  /* factor by which to mult expand phase diffs (ratio of samp spacings) */
  p->frPrtim = (*p->ifiletime != FL(0.0) ? p->asr : CS_ESR) / (cs_float) frInc;
  /* factor by which to mulitply 'real' time index to get frame index */
  /* amplitude scale for PVOC */
  /* p->scale = (cs_float) pp.fftsize * ((cs_float) pp.fftsize / (cs_float) pp.winsize);
   */
  p->scale = (cs_float) pp.fftsize * FL(0.5);
  p->scale *= csound->GetInverseRealFFTScale(csound, pp.fftsize);
  p->prFlg = 1;    /* true */
  p->opBpos = 0;
  p->lastPex = FL(1.0);   /* needs to know last pitchexp to update phase */
  /* Set up time window */
  memset(p->lastPhase, '\0', pvdasiz(p)*sizeof(cs_float));
  /* for (i = 0; i < pvdasiz(p); ++i) {      /\* or maybe pvdasiz(p) *\/ */
  /*     p->lastPhase[i] = FL(0.0); */
  /* } */
  if (UNLIKELY((OPWLEN / 2 + 1) > PVWINLEN )) {
    return csound->InitError(csound, Str("ksmps of %d needs wdw of %d, "
                                         "max is %d for pv %s\n"),
                             CS_KSMPS, (OPWLEN / 2 + 1),
                             PVWINLEN, pvfilnam);
  }
  for (i = 0; i < OPWLEN / 2 + 1; ++i)    /* time window is OPWLEN long */
    p->window[i] = (cs_float) (0.5 - 0.5 * cos(TWOPI*(cs_double)i/(cs_double)OPWLEN));
  /* NB: HANNING */
  memset(p->outBuf, 0, pvfrsiz(p)*sizeof(cs_float));
  /* for (i = 0; i < pvfrsiz(p); ++i) */
  /*   p->outBuf[i] = FL(0.0); */
  MakeSinc(p->pp);                    /* sinctab is same for all instances */
  if (p->memenv.auxp == NULL || p->memenv.size < pvdasiz(p)*sizeof(cs_float))
    csound->AuxAlloc(csound, pvdasiz(p) * sizeof(cs_float), &p->memenv);

  p->setup = csound->RealFFTSetup(csound, pvfrsiz(p), FFT_INV);
  return OK;
}

int32_t pvcrossset(CSOUND *csound, PVCROSS *p){
  return pvcrossset_(csound,p,0);
}

int32_t pvcrossset_S(CSOUND *csound, PVCROSS *p) {
  return pvcrossset_(csound,p,1);
}

int32_t pvcross(CSOUND *csound, PVCROSS *p)
{
  cs_float   *ar = p->rslt;
  cs_float   frIndx;
  cs_float   *buf = p->fftBuf;
  cs_float   *buf2 = p->dsBuf;
  int32_t     asize = pvdasiz(p);         /* fix */
  int32_t     size = pvfrsiz(p);
  int32_t     buf2Size, outlen;
  int32_t     circBufSize = PVFFTSIZE;
  int32_t     specwp = (int32_t) *p->ispecwp; /* spectral warping flag */
  cs_float   pex, scaleFac = p->scale;
  PVBUFREAD *q = p->pvbufread;
  int32   i, j;
  cs_float   ampscale1 = *p->kampscale1;
  cs_float   ampscale2 = *p->kampscale2;

  if (UNLIKELY(p->auxch.auxp == NULL)) goto err1;        /* RWD Fix */
  pex = *p->kfmod;
  outlen = (int32_t) (((cs_float) size) / pex);
  /* use outlen to check window/krate/transpose combinations */
  if (UNLIKELY(outlen>PVFFTSIZE)) /* Maximum transposition down is one octave */
    /* ..so we won't run into buf2Size problems */
    goto err2;
  if (UNLIKELY(outlen<(int32_t)(2*CS_KSMPS)))
    goto err3;               /* minimum post-squeeze windowlength */
  buf2Size = OPWLEN;     /* always window to same length after DS */
  if (UNLIKELY((frIndx = *p->ktimpnt * p->frPrtim) < 0)) goto err4;
  if (frIndx > (cs_float) p->maxFr) {    /* not past last one */
    frIndx = (cs_float) p->maxFr;
    if (p->prFlg) {
      p->prFlg = 0;   /* false */
      csound->Warning(csound, "%s\n", Str("PVOC ktimpnt truncated to last frame"));
    }
  }

  FetchIn(p->frPtr, buf, size, frIndx);

  /**** Apply amplitudes from pvbufread ********/
  if (pex > FL(1.0))
    scaleFac /= pex;
  for (i = 0, j = 0; i <= size; i += 2, j++)
    buf[i] = ((buf[i] * ampscale2) + (q->buf[i] * ampscale1)) * scaleFac;
  /***************************************************/

  FrqToPhase(buf, asize, pex * (cs_float) CS_KSMPS, p->asr,
             (cs_float) (0.5 * ((pex / p->lastPex) - 1)));
  /* accumulate phase and wrap to range -PI to PI */
  RewrapPhase(buf, asize, p->lastPhase);

  //if (specwp == 0 || (p->prFlg)++ == -(int32_t) specwp) {
  /* ?screws up when prFlg used */
  /* specwp=0 => normal; specwp = -n => just nth frame */

  // #ifdef BETA
  //  if (specwp < 0)
  //    csound->Message(csound, "%s", Str("PVOC debug: one frame gets through\n"));
  // #endif

  /* Since the code just above is plain wrong, I am assuming
     p->prFlg is only used to check if we are at the last frame
     and we are trying to warp the spectrum.
     Therefore I have adjusted the code accordingly
  */
  if(specwp == 0 || ((p->prFlg)++ != 0 && (int32_t) specwp)) {
    if (specwp > 0)
      PreWarpSpec(buf, asize, pex, (cs_float *)p->memenv.auxp);

    Polar2Real_PVOC(csound, buf, p->setup);

    if (pex != FL(1.0))
      UDSample(p->pp, buf,
               (FL(0.5) * ((cs_float) size - pex * (cs_float) buf2Size)), buf2,
               size, buf2Size, pex);
    else
      memcpy(buf2, buf + (int32_t) ((size - buf2Size) >> 1),
             sizeof(cs_float) * buf2Size);
    if (specwp >= 0)
      ApplyHalfWin(buf2, p->window, buf2Size);
  }
  else {
    memset(buf2, 0, buf2Size*sizeof(cs_float));
  }

  addToCircBuf(buf2, p->outBuf, p->opBpos, CS_KSMPS, circBufSize);
  writeClrFromCircBuf(p->outBuf, ar, p->opBpos, CS_KSMPS, circBufSize);
  p->opBpos += CS_KSMPS;
  if (UNLIKELY(p->opBpos > circBufSize))
    p->opBpos -= circBufSize;
  addToCircBuf(buf2 + CS_KSMPS, p->outBuf, p->opBpos,
               buf2Size - CS_KSMPS, circBufSize);
  p->lastPex = pex;       /* needs to know last pitchexp to update phase */

  return OK;
 err1:
  return csound->PerfError(csound, &(p->h),
                           "%s\n", Str("pvcross: not initialised"));
 err2:
  return csound->PerfError(csound, &(p->h),
                           "%s\n", Str("PVOC transpose too low"));
 err3:
  return csound->PerfError(csound, &(p->h),
                           "%s\n", Str("PVOC transpose too high"));
 err4:
  return csound->PerfError(csound, &(p->h),
                           "%s\n", Str("PVOC timpnt < 0"));
}
