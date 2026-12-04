/*
  pvsbasic.c:
  basic opcodes for transformation of streaming PV signals

  Copyright (c) Victor Lazzarini, 2004
                John ffitch, 2007 (shifting form)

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

/* pvsmix */

#include "pvs_ops.h"
#include "pvsbasic.h"
#include "pvfileio.h"
#include <math.h>
#include "strarg2name.h"
#define MAXOUTS 16

typedef struct _pvsgain {
  OPDS    h;
  PVSDAT  *fout;
  PVSDAT  *fa;
  cs_float   *kgain;
  uint32  lastframe;
} PVSGAIN;

static int32_t pvsgainset(CSOUND *csound, PVSGAIN *p)
{
  int32_t N = p->fa->N;
  size_t samples = p->fa->sliding ? CS_KSMPS : 1;
  size_t sample_size = p->fa->sliding ? sizeof(cs_float) : sizeof(cs_float32);
  size_t frame_bytes;

  if (UNLIKELY(p->fa->format != PVS_AMP_FREQ &&
               p->fa->format != PVS_AMP_PHASE))
    return csound->InitError(csound, "%s\n", Str("pvsgain: signal format "
                                         "must be amp-phase or amp-freq."));
  if (UNLIKELY(N < 2 || N > INT32_MAX - 2 || (N & 1) ||
               (size_t)(N + 2) > SIZE_MAX / sample_size / samples ||
               (p->fa->sliding && p->fa->NB != N / 2 + 1)))
    return csound->InitError(csound, "%s\n", Str("pvsgain: invalid frame size"));
  frame_bytes = (size_t)(N + 2) * sample_size * samples;
  if (UNLIKELY(p->fa->frame.auxp == NULL || p->fa->frame.size < frame_bytes))
    return csound->InitError(csound, "%s\n", Str("pvsgain: source is not initialised"));
  if (p->fout->frame.auxp == NULL || p->fout->frame.size < frame_bytes)
    csound->AuxAlloc(csound, frame_bytes, &p->fout->frame);
  memset(p->fout->frame.auxp, 0, frame_bytes);
  p->fout->N = N;
  p->fout->NB = N / 2 + 1;
  p->fout->sliding = p->fa->sliding;
  p->fout->overlap = p->fa->overlap;
  p->fout->winsize = p->fa->winsize;
  p->fout->wintype = p->fa->wintype;
  p->fout->format = p->fa->format;
  /* Reinitialization publishes a cleared frame, then processes the current
     source on the first performance pass, even if its counter is unchanged. */
  p->fout->framecount++;
  p->lastframe = p->fa->framecount - 1;
  return OK;
}

static int32_t pvsgain(CSOUND *csound, PVSGAIN *p)
{
  int32_t     i;
  int32    framesize;
  cs_float32   *fout, *fa;
  cs_float gain = *p->kgain;

  if (UNLIKELY(p->fa->N != p->fout->N ||
               p->fa->sliding != p->fout->sliding ||
               p->fa->format != p->fout->format ||
               p->fa->overlap != p->fout->overlap ||
               p->fa->winsize != p->fout->winsize ||
               p->fa->wintype != p->fout->wintype ||
               (p->fa->sliding && p->fa->NB != p->fout->NB)))
    return csound->PerfError(csound, &p->h, "%s\n",
                             Str("pvsgain: source format changed; reinitialise"));

  if (p->fa->sliding) {
    CMPLX * fout, *fa;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    int32_t NB = p->fa->NB;
    for (n=0; n<offset; n++) {
      fout = (CMPLX*) p->fout->frame.auxp +NB*n;
      for (i = 0; i < NB; i++)
        fout[i].re = fout[i].im = FL(0.0);
    }
    for (n=nsmps-early; n<nsmps; n++) {
      fout = (CMPLX*) p->fout->frame.auxp +NB*n;
      for (i = 0; i < NB; i++)
        fout[i].re = fout[i].im = FL(0.0);
    }
    nsmps -= early;
    for (n=offset; n<nsmps; n++) {
      fout = (CMPLX*) p->fout->frame.auxp +NB*n;
      fa = (CMPLX*) p->fa->frame.auxp +NB*n;
      for (i = 0; i < NB; i++) {
        fout[i].re = fa[i].re*gain;
        fout[i].im = fa[i].im;
      }
    }
    return OK;
  }
  fout = (cs_float32 *) p->fout->frame.auxp;
  fa = (cs_float32 *) p->fa->frame.auxp;

  framesize = p->fa->N + 2;

  if (p->lastframe != p->fa->framecount) {
    for (i = 0; i < framesize; i += 2){
      fout[i] = fa[i]*gain;
      fout[i+1] = fa[i+1];
    }
    p->lastframe = p->fa->framecount;
    /* Keep downstream opcodes updating when the source counter restarts. */
    p->fout->framecount++;
  }
  return OK;
}



static int32_t pvsinit(CSOUND *csound, PVSINI *p)
{
  cs_double size = *p->framesize;
  cs_double overlap = *p->olap, winsize = *p->winsize;
  int32_t N, i;
  size_t bytes, samples;
  cs_float binsize;

  if (UNLIKELY(!(size >= 2.0 && size <= (INT32_MAX + 0.0) - 2)))
    return csound->InitError(csound, "%s\n", Str("pvsinit: invalid frame size"));
  N = (int32_t)size;
  if (UNLIKELY(N & 1))
    return csound->InitError(csound, "%s\n", Str("pvsinit: frame size must be even"));
  if (overlap == 0.0)
    overlap = N / 4;
  if (winsize == 0.0)
    winsize = N;
  if (UNLIKELY(!(overlap >= 1.0 && overlap <= (INT32_MAX + 0.0) &&
                 winsize >= 1.0 && winsize <= (INT32_MAX + 0.0))))
    return csound->InitError(csound, "%s\n",
                             Str("pvsinit: invalid overlap or window size"));
  if (UNLIKELY(!(*p->wintype >= INT32_MIN && *p->wintype <= (INT32_MAX + 0.0))))
    return csound->InitError(csound, "%s\n", Str("pvsinit: invalid window type"));
  if (UNLIKELY(*p->format != PVS_AMP_FREQ &&
               *p->format != PVS_AMP_PHASE && *p->format != PVS_COMPLEX))
    return csound->InitError(csound, "%s\n", Str("pvsinit: unsupported format"));

  p->fout->N = N;
  p->fout->NB = N / 2 + 1;
  p->fout->overlap = (int32_t)overlap;
  p->fout->winsize = (int32_t)winsize;
  p->fout->wintype = (int32_t)*p->wintype;
  p->fout->format = (int32_t)*p->format;
  p->fout->framecount = 1;
  p->fout->sliding = (p->fout->overlap < (int32_t)CS_KSMPS ||
                      p->fout->overlap <= 10);
  samples = p->fout->sliding ? CS_KSMPS : 1;
  bytes = p->fout->sliding ? sizeof(cs_float) : sizeof(cs_float32);
  if (UNLIKELY((size_t)N + 2 > SIZE_MAX / bytes / samples))
    return csound->InitError(csound, "%s\n", Str("pvsinit: frame size is too large"));
  bytes *= ((size_t)N + 2) * samples;
  if (p->fout->frame.auxp == NULL || p->fout->frame.size < bytes)
    csound->AuxAlloc(csound, bytes, &p->fout->frame);
  else
    memset(p->fout->frame.auxp, 0, bytes);

  /* Silent amp/freq frames retain bin frequencies; phase and complex
     frames start with both components zero. */
  binsize = CS_ESR / N;
  if (p->fout->format == PVS_AMP_FREQ) {
    if (p->fout->sliding) {
      uint32_t n, offset = p->h.insdshead->ksmps_offset;
      uint32_t nsmps = CS_KSMPS - p->h.insdshead->ksmps_no_end;
      CMPLX *bframe = (CMPLX *)p->fout->frame.auxp;
      for (n = offset; n < nsmps; n++)
        for (i = 0; i < p->fout->NB; i++)
          bframe[(size_t)n * p->fout->NB + i].im = i * binsize;
    }
    else {
      cs_float32 *bframe = (cs_float32 *)p->fout->frame.auxp;
      for (i = 0; i < N + 2; i += 2)
        bframe[i + 1] = (cs_float32)((i / 2) * binsize);
    }
  }
  p->lastframe = 0;
  return OK;
}


typedef struct {
  OPDS h;
  PVSDAT *fin;
  cs_float  *file;
  int32_t    pvfile;
  AUXCH  frame;
  AUXCH buf;
  AUXCH dframe;
  CSOUND *csound;
  void *cb;
  int32_t async;
#ifndef __EMSCRIPTEN__
  void* thread;
#endif
  int32_t N;
  uint32 lastframe;
}PVSFWRITE;

static uintptr_t pvs_io_thread(void *pp);

static int32_t pvsfwrite_destroy(CSOUND *csound, void *pp)
{
  PVSFWRITE *p = (PVSFWRITE *) pp;
#ifndef __EMSCRIPTEN__
  if (p->async){
    p->async = 0;
    // PTHREAD: change
    //pthread_join(p->thread, NULL);
    csound->JoinThread (p->thread);
    csound->DestroyCircularBuffer(csound, p->cb);
  }
#endif
  csound->PVOC_CloseFile(csound,p->pvfile);
  return OK;
}

static int32_t pvsfwriteset_(CSOUND *csound, PVSFWRITE *p, int32_t stringname)
{
  int32_t N;
  char generated_name[MAXNAME];
  const char *fname;
         const OPARMS *parm = csound->GetOParms(csound);
       

  if (stringname==0) {
    if (IsStringCode(*p->file))
      fname = csound->GetArgString(csound, *p->file);
    else {
      strarg2name_bounded(csound, generated_name, sizeof(generated_name), p->file, "pvoc.", 0);
      fname = generated_name;
    }
  }
  else fname = ((STRINGDAT *)p->file)->data;



  if (UNLIKELY(p->fin->sliding))
    return csound->InitError(csound,"%s\n", Str("SDFT Not implemented in this case yet"));
  p->pvfile= -1;
  N = p->N = p->fin->N;
  if ((p->pvfile  = csound->PVOC_CreateFile(csound, fname,
                                            p->fin->N,
                                            p->fin->overlap, 1, p->fin->format,
                                            CS_ESR, STYPE_16,
                                            p->fin->wintype, 0.0f, NULL,
                                            p->fin->winsize)) == -1)

    return csound->InitError(csound,
                             Str("pvsfwrite: could not open file %s\n"),
                             fname);
#ifndef __EMSCRIPTEN__

  if (parm->realtime) {
    int32_t bufframes = 16;
    p->csound = csound;
    if (p->frame.auxp == NULL || p->frame.size < sizeof(cs_float) * (N + 2))
      csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float), &p->frame);
    if (p->buf.auxp == NULL || p->buf.size < sizeof(cs_float) * (N + 2))
      csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float), &p->buf);
    if (p->dframe.auxp == NULL || p->dframe.size < sizeof(cs_float32) * (N + 2))
      csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float32), &p->dframe);
    p->cb = csound->CreateCircularBuffer(csound, (N+2)*sizeof(cs_float32)*bufframes,
                                         sizeof(cs_float));
    // PTHREAD: change
    //pthread_create(&p->thread, NULL, pvs_io_thread, (void *) p);
          p->thread = csound->CreateThread (pvs_io_thread, (void*)p);
    p->async = 1;
  } else
#endif
    {
      if (p->frame.auxp == NULL || p->frame.size < sizeof(cs_float32) * (N + 2))
        csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float32), &p->frame);
      p->async = 0;
    }
  p->lastframe = 0;
  return OK;
}

static int32_t pvsfwriteset(CSOUND *csound, PVSFWRITE *p){
  return pvsfwriteset_(csound,p,0);
}

static int32_t pvsfwriteset_S(CSOUND *csound, PVSFWRITE *p){
  return pvsfwriteset_(csound,p,1);
}


static uintptr_t pvs_io_thread(void *pp){
  PVSFWRITE *p = (PVSFWRITE *) pp;
  CSOUND *csound = p->csound;
  cs_float  *buf = (cs_float *) p->buf.auxp;
  cs_float32  *frame = (cs_float32 *) p->dframe.auxp;
  int32_t  *on = &p->async;
  int32_t lc,n, N2=p->N+2;
  //  _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);
  while (*on) {
    lc = csound->ReadCircularBuffer(csound, p->cb, buf, N2);
    if (lc) {
      for (n=0; n < N2; n++) frame[n] = (cs_float32) buf[n];
      csound->PVOC_PutFrames(csound, p->pvfile, frame, 1);
    }
  }
  return (uintptr_t)0;
}


static int32_t pvsfwrite(CSOUND *csound, PVSFWRITE *p)
{
  cs_float32 *fin = p->fin->frame.auxp;

  if (p->lastframe < p->fin->framecount) {
    int32 framesize = p->fin->N+2,i;
    if (p->async == 0) {
      cs_float32 _0dbfs = (cs_float32) csound->Get0dBFS(csound);
      cs_float32 *fout = p->frame.auxp;
      for (i=0;i < framesize; i+=2) {
        fout[i] =   fin[i]/_0dbfs;
        fout[i+1] = fin[i+1];
      }
      if (UNLIKELY(!csound->PVOC_PutFrames(csound, p->pvfile, fout, 1)))
        return csound->PerfError(csound, &(p->h),
                                 "%s\n", Str("pvsfwrite: could not write data\n"));
    }
    else {
      cs_float *fout = p->frame.auxp;
      cs_float _0dbfs = csound->Get0dBFS(csound);
      for (i=0;i < framesize; i+=2){
        fout[i] = (cs_float) fin[i]/_0dbfs;
        fout[i+1] = (cs_float) fin[i+1];
      }
      csound->WriteCircularBuffer(csound, p->cb, fout, framesize);
    }
    p->lastframe = p->fin->framecount;
  }
  return OK;
}

typedef struct _pvsdiskin {
  OPDS h;
  PVSDAT *fout;
  cs_float  *file;
  cs_float  *kspeed;
  cs_float  *kgain;
  cs_float *ioff;
  cs_float *ichn;
  cs_float *interp;
  cs_double  pos, rate;
  uint32 oldpos;
  int32_t chans, chn;
  int32_t pvfile, opened;
  int32_t scnt;
  uint32  flen;
  AUXCH buffer;
} pvsdiskin;

#define FSIGBUFRAMES 2

static int32_t pvsdiskin_destroy(CSOUND *csound, void *pp)
{
  pvsdiskin *p = (pvsdiskin *) pp;
  if (p->opened) {
    csound->PVOC_CloseFile(csound, p->pvfile);
    p->opened = 0;
  }
  return OK;
}

static int32_t pvsdiskinset_(CSOUND *csound, pvsdiskin *p, int32_t stringname)
{
  int32_t N, frames;
  size_t framebytes;
  WAVEFORMATEX fmt;
  PVOCDATA   pvdata;
  char generated_name[MAXNAME];
  const char *fname;

  pvsdiskin_destroy(csound, p);
  if (stringname==0){
    if (IsStringCode(*p->file))
      fname = csound->GetArgString(csound, *p->file);
    else {
      strarg2name_bounded(csound, generated_name, sizeof(generated_name), p->file, "pvoc.", 0);
      fname = generated_name;
    }
  }
  else fname = ((STRINGDAT *)p->file)->data;

  if (UNLIKELY(p->fout->sliding))
    return csound->InitError(csound,
                             "%s\n", Str("SDFT Not implemented in this case yet"));
  if ((p->pvfile  = csound->PVOC_OpenFile(csound, fname,
                                          &pvdata, &fmt)) < 0)
    return csound->InitError(csound,
                           Str("pvsdiskin: could not open file %s\n"),
                             fname);

  p->opened = 1;
  frames = csound->PVOC_FrameCount(csound, p->pvfile);
  if (UNLIKELY(fmt.nChannels == 0 || frames < fmt.nChannels ||
               frames % fmt.nChannels != 0 || fmt.nSamplesPerSec == 0 ||
               pvdata.dwOverlap < CS_KSMPS || pvdata.dwOverlap < 10)) {
    pvsdiskin_destroy(csound, p);
    return csound->InitError(csound, "%s\n",
                            Str("pvsdiskin: invalid frame count or analysis rate"));
  }
  N = (pvdata.nAnalysisBins-1)*2;
  p->chans = fmt.nChannels;

  if (p->fout->frame.auxp == NULL ||
      p->fout->frame.size < sizeof(cs_float32) * (N + 2))
    csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float32), &p->fout->frame);

  framebytes = (size_t)(N + 2) * sizeof(cs_float32) * p->chans;
  if (p->buffer.auxp == NULL || p->buffer.size < framebytes * FSIGBUFRAMES)
    csound->AuxAlloc(csound, framebytes * FSIGBUFRAMES, &p->buffer);

  p->flen = frames / p->chans;
  p->rate = (cs_double)fmt.nSamplesPerSec / CS_ESR;

  p->fout->N = N;
  p->fout->overlap =  pvdata.dwOverlap;
  p->fout->winsize = pvdata.dwWinlen;
  switch ((pv_wtype) pvdata.wWindowType) {
  case PVOC_HAMMING:
    p->fout->wintype = PVS_WIN_HAMMING;
    break;
  case PVOC_HANN:
    p->fout->wintype = PVS_WIN_HANN;
    break;
  case PVOC_KAISER:
    p->fout->wintype = PVS_WIN_KAISER;
    break;
  default:
    p->fout->wintype = PVS_WIN_HAMMING;
    break;
  }
  p->fout->format = pvdata.wAnalFormat;
  p->fout->framecount = 1;
  p->scnt = p->fout->overlap;
  p->pos = (cs_double)*p->ioff * ((cs_double)fmt.nSamplesPerSec / pvdata.dwOverlap);
  p->oldpos = -1;

  p->chn = (int32_t) (*p->ichn <= p->chans ? *p->ichn : p->chans) -1;
  if (p->chn < 0) p->chn = 0;
  return OK;
}

static int32_t pvsdiskinset(CSOUND *csound, pvsdiskin *p){
  return pvsdiskinset_(csound, p, 0);
}

static int32_t pvsdiskinset_S(CSOUND *csound, pvsdiskin *p){
  return pvsdiskinset_(csound, p, 1);
}

static int32_t pvsdiskinproc(CSOUND *csound, pvsdiskin *p)
{
  int32_t overlap = p->fout->overlap, i;
  uint32_t posi;
  cs_double pos = p->pos;
  int32 N = p->fout->N;
  cs_float frac;
  cs_float32 *fout = (cs_float32 *)  p->fout->frame.auxp;
  cs_float32 *buffer = (cs_float32 *) p->buffer.auxp;
  cs_float32 *frame1 = buffer + (N+2)*p->chn;
  cs_float32 *frame2 = buffer + (N+2)*(p->chans + p->chn);
  cs_float32 amp = (cs_float32) (*p->kgain * csound->Get0dBFS(csound));

  if (p->scnt >= overlap) {
    if (UNLIKELY(!isfinite(pos)))
      return csound->PerfError(csound, &p->h, "%s\n",
                              Str("pvsdiskin: non-finite playback position"));
    if (pos >= p->flen || pos < 0.0) {
      pos -= p->flen * floor(pos / p->flen);
      if (pos >= p->flen) pos = 0.0;
    }
    posi = (uint32_t) pos;
    if (posi != p->oldpos) {
      int32_t count = posi + 1 < p->flen ? 2 * p->chans : p->chans;
      if (UNLIKELY(csound->PVOC_fseek(csound, p->pvfile, posi * p->chans) != 0 ||
                   csound->PVOC_GetFrames(csound, p->pvfile, buffer, count) != count))
        goto read_error;
      if (count == p->chans) {
        /* The final frame interpolates into the first frame of the loop. */
        if (UNLIKELY(csound->PVOC_fseek(csound, p->pvfile, 0) != 0 ||
                     csound->PVOC_GetFrames(csound, p->pvfile,
                         buffer + (size_t)(N + 2) * p->chans,
                         p->chans) != p->chans))
          goto read_error;
      }
      p->oldpos = posi;
    }
    if (*p->interp) {
      /* interpolate */
      frac = pos - posi;
      for (i=0; i < N+2; i+=2) {
        fout[i] = amp*(frame1[i] + frac*(frame2[i] - frame1[i]));
        fout[i+1] =  frame1[i+1] + frac*(frame2[i+1] - frame1[i+1]);
      }
    } else  /* do not */
      for (i=0; i < N+2; i+=2) {
        fout[i] = amp*(frame1[i]);
        fout[i+1] =  frame1[i+1];
      }


    p->pos = pos + (cs_double)*p->kspeed * p->rate;
    p->scnt -= overlap;
    p->fout->framecount++;
  }
  p->scnt += CS_KSMPS;

  return OK;
read_error:
  return csound->PerfError(csound, &p->h, "%s\n",
                          Str("pvsdiskin: could not read analysis frame"));
}

/* Called only at initialization. */
static int32_t pvstanal_sizes(CSOUND *csound, cs_double fftsize, cs_double hop,
                             uint32_t ksmps, int32_t *N, int32_t *hsize)
{
  if (fftsize <= 0.0) fftsize = 2048;
  if (hop <= 0.0) hop = 512;
  if (UNLIKELY(!(fftsize >= 2.0 && fftsize <= (INT32_MAX + 0.0) - 2)))
    return csound->InitError(csound, "%s\n", Str("pvstanal: invalid FFT size"));
  *N = (int32_t) fftsize;
  if (UNLIKELY(*N != fftsize || (*N & (*N - 1)) != 0 ||
               (size_t)(*N + 2) > SIZE_MAX/sizeof(cs_float)))
    return csound->InitError(csound, "%s\n",
                            Str("pvstanal: FFT size must be a power of two"));
  if (UNLIKELY(!(hop >= ksmps && hop <= (INT32_MAX + 0.0))))
    return csound->InitError(csound, "%s\n",
                            Str("pvstanal: hop size must be at least ksmps"));
  *hsize = (int32_t) hop;
  return OK;
}

typedef struct _pvst {
  OPDS h;
  PVSDAT *fout[MAXOUTS];
  cs_float  *ktime;
  cs_float  *kamp;
  cs_float  *kpitch;
  cs_float  *knum;
  cs_float  *konset;
  cs_float  *wrap, *offset;
  cs_float  *fftsize, *hsize, *dbthresh;
  uint32 scnt;
  int32_t tscale;
  cs_float accum;
  cs_double pos;
  cs_float32 factor, fund, rotfac, scale;
  AUXCH bwin[MAXOUTS];
  AUXCH fwin[MAXOUTS], nwin[MAXOUTS];
  AUXCH win;
  int32_t nchans;
  int32_t init;
  void *fwdsetup;
} PVST;

static int32_t pvstanalset(CSOUND *csound, PVST *p)
{

  int32_t i, N, hsize, nChannels;
  if (pvstanal_sizes(csound, *p->fftsize, *p->hsize, CS_KSMPS,
                    &N, &hsize) != OK)
    return NOTOK;
  p->init = 0;
  nChannels = GetOutputArgCnt((OPDS *)p);
  if (UNLIKELY(nChannels < 1 || nChannels > MAXOUTS))
    return csound->InitError(csound, "%s\n", Str("invalid number of output arguments"));
  p->nchans = nChannels;
  for (i=0; i < p->nchans; i++) {
    p->fout[i]->N = N;
    p->fout[i]->overlap = hsize;
    p->fout[i]->wintype = PVS_WIN_HANN;
    p->fout[i]->winsize = N;
    p->fout[i]->framecount = 1;
    if (p->fout[i]->frame.auxp == NULL ||
        p->fout[i]->frame.size < sizeof(cs_float32) * (N + 2))
      csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float32), &p->fout[i]->frame);
    else
      memset(p->fout[i]->frame.auxp, 0, sizeof(cs_float32)*(N+2));
    if (p->bwin[i].auxp == NULL ||
        p->bwin[i].size < sizeof(cs_float) * (N + 2))
      csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float), &p->bwin[i]);
    else
      memset(p->bwin[i].auxp, 0, p->bwin[i].size);
    if (p->fwin[i].auxp == NULL ||
        p->fwin[i].size < sizeof(cs_float) * (N + 2))
      csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float), &p->fwin[i]);
    else
      memset(p->fwin[i].auxp, 0, sizeof(cs_float)*(N+2));
    if (p->nwin[i].auxp == NULL ||
        p->nwin[i].size < sizeof(cs_float) * (N + 2))
      csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float), &p->nwin[i]);
    else
      memset(p->nwin[i].auxp, 0, sizeof(cs_float)*(N+2));
  }

  if (p->win.auxp == NULL ||
      p->win.size < sizeof(cs_float) * (N))
    csound->AuxAlloc(csound, (N) * sizeof(cs_float), &p->win);
  p->scale = 0.0f;
  for (i=0; i < N; i++)
    p->scale += (((cs_float *)p->win.auxp)[i] = 0.5 - 0.5*cos(i*2*PI/N));
  for (i=0; i < N; i++)
    ((cs_float *)p->win.auxp)[i] *= 2./p->scale;

  p->rotfac = hsize*TWOPI/N;
  p->factor = CS_ESR/(hsize*TWOPI);
  p->fund = CS_ESR/N;
  p->scnt = p->fout[0]->overlap;
  p->tscale  = 1;
  p->pos =  *p->offset*CS_ESR;
  //printf("off: %f\n", *p->offset);
  p->accum = 0.0;
  p->fwdsetup = csound->RealFFTSetup(csound,N,FFT_FWD);
  return OK;
}

typedef struct _pvst1 {
  OPDS h;
  PVSDAT *fout[1];
  cs_float  *ktime;
  cs_float  *kamp;
  cs_float  *kpitch;
  cs_float  *knum;
  cs_float  *konset;
  cs_float  *wrap, *offset;
  cs_float  *fftsize, *hsize, *dbthresh;
  uint32 scnt;
  int32_t tscale;
  cs_float accum;
  cs_double pos;
  cs_float32 factor, fund, rotfac, scale;
  AUXCH bwin[MAXOUTS];
  AUXCH fwin[MAXOUTS], nwin[MAXOUTS];
  AUXCH win;
  int32_t nchans;
  int32_t init;
  void *fwdsetup;
} PVST1;

static int32_t pvstanalset1(CSOUND *csound, PVST1 *p)
{

  int32_t i, N, hsize, nChannels;
  if (pvstanal_sizes(csound, *p->fftsize, *p->hsize, CS_KSMPS,
                    &N, &hsize) != OK)
    return NOTOK;
  p->init = 0;
  nChannels = GetOutputArgCnt((OPDS *)p);
  if (UNLIKELY(nChannels < 1 || nChannels > 1))
    return csound->InitError(csound, "%s\n", Str("invalid number of output arguments"));
  p->nchans = nChannels;
  for (i=0; i < p->nchans; i++) {
    p->fout[i]->N = N;
    p->fout[i]->overlap = hsize;
    p->fout[i]->wintype = PVS_WIN_HANN;
    p->fout[i]->winsize = N;
    p->fout[i]->framecount = 1;
    if (p->fout[i]->frame.auxp == NULL ||
        p->fout[i]->frame.size < sizeof(cs_float32) * (N + 2))
      csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float32), &p->fout[i]->frame);
    else
      memset(p->fout[i]->frame.auxp, 0, sizeof(cs_float32)*(N+2));
    if (p->bwin[i].auxp == NULL ||
        p->bwin[i].size < sizeof(cs_float) * (N + 2))
      csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float), &p->bwin[i]);
    else
      memset(p->bwin[i].auxp, 0, p->bwin[i].size);
    if (p->fwin[i].auxp == NULL ||
        p->fwin[i].size < sizeof(cs_float) * (N + 2))
      csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float), &p->fwin[i]);
    else
      memset(p->fwin[i].auxp, 0, sizeof(cs_float)*(N+2));
    if (p->nwin[i].auxp == NULL ||
        p->nwin[i].size < sizeof(cs_float) * (N + 2))
      csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float), &p->nwin[i]);
    else
      memset(p->nwin[i].auxp, 0, sizeof(cs_float)*(N+2));
  }

  if (p->win.auxp == NULL ||
      p->win.size < sizeof(cs_float) * (N))
    csound->AuxAlloc(csound, (N) * sizeof(cs_float), &p->win);
  p->scale = 0.0f;
  for (i=0; i < N; i++)
    p->scale += (((cs_float *)p->win.auxp)[i] = 0.5 - 0.5*cos(i*2*PI/N));
  for (i=0; i < N; i++)
    ((cs_float *)p->win.auxp)[i] *= 2./p->scale;

  p->rotfac = hsize*TWOPI/N;
  p->factor = CS_ESR/(hsize*TWOPI);
  p->fund = CS_ESR/N;
  p->scnt = p->fout[0]->overlap;
  p->tscale  = 1;
  p->pos =  *p->offset*CS_ESR;
  //printf("off: %f\n", *p->offset);
  p->accum = 0.0;
  p->fwdsetup = csound->RealFFTSetup(csound,N,FFT_FWD);
  return OK;
}

int32_t pvstanal(CSOUND *csound, PVST *p)
{
  int32_t hsize = p->fout[0]->overlap, i, k;
  uint32_t j;
  uint32_t sizefrs, nchans = p->nchans;
  int32 N = p->fout[0]->N, post, size;
  cs_double frac, spos = p->pos, pos;
  cs_float *tab, dbtresh = *p->dbthresh;
  FUNC *ft;
  cs_float32 *fout;
  cs_float *bwin, *fwin, *nwin, *win = (cs_float *) p->win.auxp;
  cs_float32 amp = (cs_float32) (*p->kamp), factor = p->factor, fund = p->fund;
  cs_float32 pitch = (cs_float32) (*p->kpitch), rotfac = p->rotfac;
  cs_float time = *p->ktime;
  cs_float32 tmp_real, tmp_im, powrat;

  if ((int32_t)p->scnt >= hsize) {
    cs_double resamp;
    /* audio samples are stored in a function table */
    ft = csound->FTFind(csound,p->knum);
    if (ft == NULL){
      csound->PerfError(csound, &(p->h),
                        Str("could not find table number %d\n"), (int32_t) *p->knum);
      return NOTOK;

    }
    resamp = ft->gen01args.sample_rate/CS_ESR;
    pitch *= resamp;
    time *= resamp;
    tab = ft->ftable;
    size = ft->flen;

    /* nchans = ft->nchanls; */
    /* spos is the reading position in samples, hsize is hopsize,
       time is current read rate
       esr is sampling rate
    */
    if (UNLIKELY(ft->nchanls != (int32)nchans))
      return csound->PerfError(csound, &(p->h),
                               "%s\n", Str("number of output arguments "
                                   "inconsistent with number of "
                                   "sound file channels"));

    sizefrs = size/nchans;
    if (!*p->wrap && spos == 0.0)
      spos += hsize;
    if (!*p->wrap && spos >= sizefrs) {
      for (j=0; j < nchans; j++) {
        memset(p->fout[j]->frame.auxp, 0, sizeof(cs_float32)*(N+2));
        p->fout[j]->framecount++;
      }
      goto end;
    }

    while (spos >= sizefrs) spos -= sizefrs;
    while (spos < hsize)  spos += (sizefrs + hsize);
    pos = spos;

    for (j=0; j < nchans; j++) {

      fout = (cs_float32 *)  p->fout[j]->frame.auxp;
      bwin = (cs_float *) p->bwin[j].auxp;
      fwin = (cs_float *) p->fwin[j].auxp;
      nwin = (cs_float *) p->nwin[j].auxp;

      /* this loop fills two frames/windows with samples from table,
         reading is linearly-interpolated,
         frames are separated by 1 hopsize
      */
      for (i=0; i < N; i++) {
        /* front window, fwin */
        cs_float in;
        post = (int32_t) pos;
        frac = pos  - post;
        post *= nchans;
        post += j;
        while (post >= size ) post -= size;
        while (post < 0) post += size;
        in = tab[post] + frac*(tab[post+nchans] - tab[post]);
        fwin[i] = amp * in * win[i]; /* window it */
        /* back windo, bwin */
        post = (int32_t) (pos - hsize*pitch);
        post *= nchans;
        post += j;
        while (post >= size ) post -= size;
        while (post < 0) post += size;
        in =  tab[post] + frac*(tab[post+nchans] - tab[post]);
        bwin[i] = in * win[i];  /* window it */
        if (*p->konset){
          post = (int32_t) pos + hsize;
          post *= nchans;
          post += j;
          while (post >= size ) post -= size;
          while (post < 0) post += size;
          in =  tab[post];
          nwin[i] = amp * in * win[i];
        }
        /* increment read pos according to pitch transposition */
        pos += pitch;
      }
      /* take the FFT of both frames */
      csound->RealFFT(csound, p->fwdsetup, bwin);
      csound->RealFFT(csound, p->fwdsetup, fwin);
      if (*p->konset){
        csound->RealFFT(csound,p->fwdsetup, nwin);
        tmp_real = tmp_im = 1e-20f;
        for (i=2; i < N; i++) {
          tmp_real += nwin[i]*nwin[i] + nwin[i+1]*nwin[i+1];
          tmp_im += fwin[i]*fwin[i] + fwin[i+1]*fwin[i+1];
        }
        powrat = FL(20.0)*LOG10(tmp_real/tmp_im);
        if (powrat > dbtresh) p->tscale=0;
      } else p->tscale=1;

      /* RealFFT packs DC at 0 and Nyquist at 1, both purely real. */
      fout[0] = (cs_float32) FABS(fwin[0]);
      fout[1] = 0.0f;
      fout[N] = (cs_float32) FABS(fwin[1]);
      fout[N+1] = (cs_float32) (CS_ESR*0.5);

      for (i=2,k=1; i < N; i+=2, k++) {
        cs_double bph, fph, dph;
        /* freqs */
        bph = ATAN2(bwin[i+1],bwin[i]);
        fph = ATAN2(fwin[i+1],fwin[i]);
        /* pdiff, compensate for rotation */
        dph = fph - bph - rotfac*k;
        while(dph > PI) dph -= TWOPI;
        while(dph < -PI) dph += TWOPI;
        fout[i+1] = (cs_float32) (dph*factor + k*fund);
        /* mags */
        fout[i] = (cs_float32) HYPOT(fwin[i],fwin[i+1]);
      }

      p->fout[j]->framecount++;
    }
    if (time < 0 || time >= 1 || !*p->konset) {
      spos += hsize*time;
    }
    else if (p->tscale) {
      spos += hsize*(time/(1+p->accum));
      p->accum=0.0;
    }
    else  {
      spos += hsize;
      p->accum++;
      p->tscale = 1;
    }
  end:
    p->scnt -= hsize;
    p->pos = spos;
  }
  p->scnt += CS_KSMPS;
  return OK;

}

static int32_t pvstanal1(CSOUND *csound, PVST1 *p)
{
  int32_t hsize = p->fout[0]->overlap, i, k;
  uint32_t j;
  uint32_t sizefrs, nchans = p->nchans;
  int32 N = p->fout[0]->N, post, size;
  cs_double frac, spos = p->pos, pos;
  cs_float *tab, dbtresh = *p->dbthresh;
  FUNC *ft;
  cs_float32 *fout;
  cs_float *bwin, *fwin, *nwin, *win = (cs_float *) p->win.auxp;
  cs_float32 amp = (cs_float32) (*p->kamp), factor = p->factor, fund = p->fund;
  cs_float32 pitch = (cs_float32) (*p->kpitch), rotfac = p->rotfac;
  cs_float time = *p->ktime;
  cs_float32 tmp_real, tmp_im, powrat;

  if ((int32_t)p->scnt >= hsize) {
    cs_double resamp;
    /* audio samples are stored in a function table */
    ft = csound->FTFind(csound,p->knum);
    if (ft == NULL){
      csound->PerfError(csound, &(p->h),
                        Str("could not find table number %d\n"), (int32_t) *p->knum);
      return NOTOK;

    }
    resamp = ft->gen01args.sample_rate/CS_ESR;
    pitch *= resamp;
    time *= resamp;
    tab = ft->ftable;
    size = ft->flen;

    /* nchans = ft->nchanls; */
    /* spos is the reading position in samples, hsize is hopsize,
       time is current read rate
       esr is sampling rate
    */
    if (UNLIKELY(ft->nchanls != (int32)nchans))
      return csound->PerfError(csound, &(p->h),
                               "%s\n", Str("number of output arguments "
                                   "inconsistent with number of "
                                   "sound file channels"));

    sizefrs = size/nchans;
    if (!*p->wrap && spos == 0.0)
      spos += hsize;
    if (!*p->wrap && spos >= sizefrs) {
      for (j=0; j < nchans; j++) {
        memset(p->fout[j]->frame.auxp, 0, sizeof(cs_float32)*(N+2));
        p->fout[j]->framecount++;
      }
      goto end;
    }

    while (spos >= sizefrs) spos -= sizefrs;
    while (spos < hsize)  spos += (sizefrs + hsize);
    pos = spos;

    for (j=0; j < nchans; j++) {

      fout = (cs_float32 *)  p->fout[j]->frame.auxp;
      bwin = (cs_float *) p->bwin[j].auxp;
      fwin = (cs_float *) p->fwin[j].auxp;
      nwin = (cs_float *) p->nwin[j].auxp;

      /* this loop fills two frames/windows with samples from table,
         reading is linearly-interpolated,
         frames are separated by 1 hopsize
      */
      for (i=0; i < N; i++) {
        /* front window, fwin */
        cs_float in;
        post = (int32_t) pos;
        frac = pos  - post;
        post *= nchans;
        post += j;
        while (post >= size ) post -= size;
        while (post < 0) post += size;
        in = tab[post] + frac*(tab[post+nchans] - tab[post]);
        fwin[i] = amp * in * win[i]; /* window it */
        /* back windo, bwin */
        post = (int32_t) (pos - hsize*pitch);
        post *= nchans;
        post += j;
        while (post >= size ) post -= size;
        while (post < 0) post += size;
        in =  tab[post] + frac*(tab[post+nchans] - tab[post]);
        bwin[i] = in * win[i];  /* window it */
        if (*p->konset){
          post = (int32_t) pos + hsize;
          post *= nchans;
          post += j;
          while (post >= size ) post -= size;
          while (post < 0) post += size;
          in =  tab[post];
          nwin[i] = amp * in * win[i];
        }
        /* increment read pos according to pitch transposition */
        pos += pitch;
      }
      /* take the FFT of both frames */
      csound->RealFFT(csound, p->fwdsetup, bwin);
      csound->RealFFT(csound, p->fwdsetup, fwin);
      if (*p->konset){
        csound->RealFFT(csound,p->fwdsetup, nwin);
        tmp_real = tmp_im = 1e-20f;
        for (i=2; i < N; i++) {
          tmp_real += nwin[i]*nwin[i] + nwin[i+1]*nwin[i+1];
          tmp_im += fwin[i]*fwin[i] + fwin[i+1]*fwin[i+1];
        }
        powrat = FL(20.0)*LOG10(tmp_real/tmp_im);
        if (powrat > dbtresh) p->tscale=0;
      } else p->tscale=1;

      /* RealFFT packs DC at 0 and Nyquist at 1, both purely real. */
      fout[0] = (cs_float32) FABS(fwin[0]);
      fout[1] = 0.0f;
      fout[N] = (cs_float32) FABS(fwin[1]);
      fout[N+1] = (cs_float32) (CS_ESR*0.5);

      for (i=2,k=1; i < N; i+=2, k++) {
        cs_double bph, fph, dph;
        /* freqs */
        bph = ATAN2(bwin[i+1],bwin[i]);
        fph = ATAN2(fwin[i+1],fwin[i]);
        /* pdiff, compensate for rotation */
        dph = fph - bph - rotfac*k;
        while(dph > PI) dph -= TWOPI;
        while(dph < -PI) dph += TWOPI;
        fout[i+1] = (cs_float32) (dph*factor + k*fund);
        /* mags */
        fout[i] = (cs_float32) HYPOT(fwin[i],fwin[i+1]);
      }

      p->fout[j]->framecount++;
    }
    if (time < 0 || time >= 1 || !*p->konset) {
      spos += hsize*time;
    }
    else if (p->tscale) {
      spos += hsize*(time/(1+p->accum));
      p->accum=0.0;
    }
    else  {
      spos += hsize;
      p->accum++;
      p->tscale = 1;
    }
  end:
    p->scnt -= hsize;
    p->pos = spos;
  }
  p->scnt += CS_KSMPS;
  return OK;

}

static int32_t pvsfreezeset(CSOUND *csound, PVSFREEZE *p)
{
  int32 N = p->fin->N;
  size_t state_bytes = (size_t)(N + 2) *
    (p->fin->sliding ? sizeof(cs_float) : sizeof(cs_float32));
  size_t output_bytes = state_bytes * (p->fin->sliding ? CS_KSMPS : 1);

  if (UNLIKELY(p->fin == p->fout))
    csound->Warning(csound, "%s\n", Str("Unsafe to have same fsig as in and out"));
  p->fout->N = N;
  p->fout->overlap = p->fin->overlap;
  p->fout->winsize = p->fin->winsize;
  p->fout->wintype = p->fin->wintype;
  p->fout->format = p->fin->format;
  p->fout->framecount = 1;
  p->lastframe = 0;
  p->fout->NB = (N / 2) + 1;
  p->fout->sliding = p->fin->sliding;

  if (UNLIKELY(!((p->fout->format == PVS_AMP_FREQ) ||
                 (p->fout->format == PVS_AMP_PHASE))))
    return csound->InitError(csound, "%s\n", Str("pvsfreeze: signal format "
                                             "must be amp-phase or amp-freq."));
  if (p->fout->frame.auxp == NULL || p->fout->frame.size < output_bytes)
    csound->AuxAlloc(csound, output_bytes, &p->fout->frame);
  if (p->freez.auxp == NULL || p->freez.size < state_bytes)
    csound->AuxAlloc(csound, state_bytes, &p->freez);
  /* Each note starts without a captured spectrum, including reused instances.
     Sliding mode also needs only one stored amplitude/frequency pair per bin. */
  memset(p->freez.auxp, 0, state_bytes);
  memset(p->fout->frame.auxp, 0, output_bytes);
  return OK;
}

static int32_t pvssfreezeprocess(CSOUND *csound, PVSFREEZE *p)
{
   IGN(csound);
  int32_t i;
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early = p->h.insdshead->ksmps_no_end;
  uint32_t n, nsmps = CS_KSMPS;
  int32_t NB = p->fin->NB;
  cs_float freeza = *p->kfra, freezf = *p->kfrf;
  CMPLX *fz = (CMPLX*)p->freez.auxp;
  CMPLX *fout = (CMPLX*)p->fout->frame.auxp;

  if (UNLIKELY(offset))
    memset(fout, 0, (size_t)offset * NB * sizeof(CMPLX));
  if (UNLIKELY(early)) {
    nsmps -= early;
    memset(fout + (size_t)nsmps * NB, 0,
           (size_t)early * NB * sizeof(CMPLX));
  }
  for (n=offset; n<nsmps; n++) {
    CMPLX *fo = fout + (size_t)n * NB;
    CMPLX *fi = (CMPLX*)p->fin->frame.auxp + (size_t)n * NB;
    for (i = 0; i < NB; i++) {
      if (freeza < 1)
        fz[i].re = fi[i].re;
      if (freezf < 1)
        fz[i].im = fi[i].im;
      fo[i] = fz[i];
    }
  }
  return OK;
}

static int32_t pvsfreezeprocess(CSOUND *csound, PVSFREEZE *p)
{
  int32_t     i;
  int32    framesize;
  cs_float   freeza, freezf;
  cs_float32   *fout, *fin, *freez;
  if (p->fin->sliding)
    return pvssfreezeprocess(csound, p);
  freeza = *p->kfra;
  freezf = *p->kfrf;
  fout = (cs_float32 *) p->fout->frame.auxp;
  fin = (cs_float32 *) p->fin->frame.auxp;
  freez = (cs_float32 *) p->freez.auxp;

  framesize = p->fin->N + 2;

  if (p->lastframe < p->fin->framecount) {
    for (i = 0; i < framesize; i += 2) {
      if (freeza < 1)
        freez[i] = fin[i];
      if (freezf < 1)
        freez[i + 1] = fin[i + 1];
      fout[i] = freez[i];
      fout[i + 1] = freez[i + 1];
    }
    p->fout->framecount = p->lastframe = p->fin->framecount;
  }
  return OK;
}

static int32_t pvsoscset(CSOUND *csound, PVSOSC *p)
{
  cs_double size = *p->framesize;
  cs_double overlap = *p->olap, winsize = *p->winsize;
  int32_t N, i;

  if (UNLIKELY(!(size >= 2.0 && size <= (INT32_MAX + 0.0) - 2 &&
                 size <= (cs_double)SIZE_MAX / sizeof(cs_float32) - 2)))
    return csound->InitError(csound, "%s\n", Str("pvsosc: invalid frame size"));
  N = (int32_t)size;
  if (UNLIKELY(N & 1))
    return csound->InitError(csound, "%s\n", Str("pvsosc: frame size must be even"));
  if (overlap == 0.0)
    overlap = N / 4;
  if (winsize == 0.0)
    winsize = N;
  if (UNLIKELY(!(overlap >= 1.0 && overlap <= (INT32_MAX + 0.0) &&
                 winsize >= 1.0 && winsize <= (INT32_MAX + 0.0))))
    return csound->InitError(csound, "%s\n",
                             Str("pvsosc: invalid overlap or window size"));
  if (UNLIKELY(!(*p->wintype >= INT32_MIN && *p->wintype <= (INT32_MAX + 0.0))))
    return csound->InitError(csound, "%s\n", Str("pvsosc: invalid window type"));
  if (UNLIKELY(*p->format != PVS_AMP_FREQ))
    return csound->InitError(csound, "%s\n", Str("pvsosc: format must be amp-freq"));

  p->fout->N = N;
  p->fout->NB = N / 2 + 1;
  p->fout->overlap = (int32_t)overlap;
  p->fout->winsize = (int32_t)winsize;
  p->fout->wintype = (int32_t)*p->wintype;
  p->fout->format = PVS_AMP_FREQ;
  p->fout->framecount = 0;
  p->fout->sliding = 0;
  if (UNLIKELY(p->fout->overlap < (int32_t)CS_KSMPS ||
               p->fout->overlap <= 10))
    return csound->InitError(csound, "%s\n",
                             Str("pvsosc does not work while sliding"));

  if (p->fout->frame.auxp == NULL ||
      p->fout->frame.size < sizeof(cs_float32) * (size_t)(N + 2))
    csound->AuxAlloc(csound, (size_t)(N + 2) * sizeof(cs_float32),
                     &p->fout->frame);
  {
    cs_float32 *bframe = (cs_float32 *)p->fout->frame.auxp;
    for (i = 0; i < N + 2; i += 2) {
      bframe[i] = 0.0f;
      bframe[i + 1] = (i / 2) * (CS_ESR / N);
    }
  }
  /* Produce the first frame immediately, then keep the hop remainder. */
  p->samplecount = p->fout->overlap;
  return OK;
}

static int32_t pvsoscprocess(CSOUND *csound, PVSOSC *p)
{
  if (p->samplecount >= (uint32_t)p->fout->overlap) {
    int32_t i, n, k, cbin, harm = 1;
    int32_t framesize = p->fout->N + 2;
    cs_double wave = *p->type;
    int32_t type = (wave >= 0.5 && wave <= 3.5) ?
      (int32_t)CS_FLOAT2LRND(wave) : 0;
    cs_float famp = *p->ka;
    cs_double ffun = *p->kf;
    cs_float w = CS_ESR / p->fout->N;
    cs_float32 *fout = (cs_float32 *)p->fout->frame.auxp;
    int32_t step = type == 2 ? 2 : 1;

    if (UNLIKELY(!(ffun >= 0.0)))
      return csound->PerfError(csound, &(p->h), "%s\n",
                               Str("pvsosc: frequency must be non-negative"));
    memset(fout, 0, sizeof(cs_float32) * (size_t)framesize);
    /* Zero and above-Nyquist fundamentals have no oscillating partials. */
    if (ffun > 0.0 && ffun <= CS_ESR * 0.5) {
      if (type >= 1 && type <= 3) {
        cs_double count = (CS_ESR * 0.5) / ffun;
        if (UNLIKELY(!(count < (INT32_MAX + 0.0))))
          return csound->PerfError(csound, &(p->h), "%s\n",
                                   Str("pvsosc: frequency is too low"));
        harm = (int32_t)count;
      }
      if (type == 1)
        famp *= FL(1.456) / pow(harm, FL(1.0) / FL(2.4));
      else if (type == 2)
        famp *= FL(1.456) / POWER((cs_float)harm, FL(0.25));
      else if (type == 3)
        famp *= FL(1.456) / POWER((cs_float)harm, FL(1.0) / FL(160.0));
      else
        famp *= FL(1.456);

      for (n = 1; n <= harm; n += step) {
        cs_float32 amp = (type == 3 ? famp / harm : famp / n);
        cs_float32 freq = ffun * n;
        cs_double cfbin = freq / w;
        cbin = (int32_t)CS_FLOAT2LRND(cfbin);
        if (cbin != 0) {
          for (i = cbin - 1, k = i * 2;
               i < cbin + 3 && i < framesize / 2; i++, k += 2) {
            cs_double distance = i - cfbin;
            cs_double a = (distance == 0.0 ? 1.0 : sin(distance) / distance);
            fout[k] = amp * a * a * a;
            fout[k + 1] = freq;
          }
        }
      }
    }
    p->fout->framecount++;
    p->samplecount -= p->fout->overlap;
  }
  p->samplecount += CS_KSMPS;
  return OK;
}


static int32_t pvsbinset(CSOUND *csound, PVSBIN *p)
{
  IGN(csound);
  p->lastframe = 0;
  p->amp = p->freq = FL(0.0);
  return OK;
}

static int32_t pvsbinprocess(CSOUND *csound, PVSBIN *p)
{
  if (!p->fin->sliding && p->lastframe >= p->fin->framecount) {
    *p->kamp = p->amp;
    *p->kfreq = p->freq;
    return OK;
  }
  cs_double bin = *p->kbin;
  int32_t NB = p->fin->sliding ? p->fin->NB : p->fin->N / 2 + 1;
  int32_t pos;
  if (UNLIKELY(!(bin >= 0.0 && bin < NB)))
    return csound->PerfError(csound, &(p->h), "%s\n",
                             Str("pvsbin: bin index out of range"));
  pos = (int32_t)bin;
  if (p->fin->sliding) {
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t end = CS_KSMPS - p->h.insdshead->ksmps_no_end;
    CMPLX *fin = (CMPLX *)p->fin->frame.auxp;
    if (UNLIKELY(offset >= end)) {
      *p->kamp = *p->kfreq = FL(0.0);
      return OK;
    }
    /* A control-rate output reads the first active sample. */
    fin += (size_t)offset * NB + pos;
    *p->kamp = fin->re;
    *p->kfreq = fin->im;
  }
  else {
    cs_float32 *fin = (cs_float32 *)p->fin->frame.auxp;
    *p->kamp = p->amp = (cs_float)fin[2 * pos];
    *p->kfreq = p->freq = (cs_float)fin[2 * pos + 1];
    p->lastframe = p->fin->framecount;
  }
  return OK;
}

static int32_t pvsbinprocessa(CSOUND *csound, PVSBIN *p)
{
  cs_double bin = *p->kbin;
  int32_t NB = p->fin->sliding ? p->fin->NB : p->fin->N / 2 + 1;
  int32_t pos = 0;
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early = p->h.insdshead->ksmps_no_end;
  uint32_t n, nsmps = CS_KSMPS;
  if (p->fin->sliding || p->lastframe < p->fin->framecount) {
    if (UNLIKELY(!(bin >= 0.0 && bin < NB)))
      return csound->PerfError(csound, &(p->h), "%s\n",
                               Str("pvsbin: bin index out of range"));
    pos = (int32_t)bin;
  }
  if (UNLIKELY(offset)) {
    memset(p->kamp, 0, offset * sizeof(cs_float));
    memset(p->kfreq, 0, offset * sizeof(cs_float));
  }
  if (UNLIKELY(early)) {
    nsmps -= early;
    memset(p->kamp + nsmps, 0, early * sizeof(cs_float));
    memset(p->kfreq + nsmps, 0, early * sizeof(cs_float));
  }
  if (p->fin->sliding) {
    CMPLX *fin = (CMPLX *)p->fin->frame.auxp;
    for (n = offset; n < nsmps; n++) {
      p->kamp[n] = fin[pos + (size_t)NB * n].re;
      p->kfreq[n] = fin[pos + (size_t)NB * n].im;
    }
  }
  else {
    if (p->lastframe < p->fin->framecount) {
      cs_float32 *fin = (cs_float32 *)p->fin->frame.auxp;
      p->amp = (cs_float)fin[2 * pos];
      p->freq = (cs_float)fin[2 * pos + 1];
      p->lastframe = p->fin->framecount;
    }
    /* Hold the bin chosen at the last PVS frame update. */
    for (n = offset; n < nsmps; n++) {
      p->kamp[n] = p->amp;
      p->kfreq[n] = p->freq;
    }
  }
  return OK;
}

static int32_t pvsmoothset(CSOUND *csound, PVSMOOTH *p)
{
  int32    N = p->fin->N;
  size_t state_bytes = (size_t)(N + 2) *
    (p->fin->sliding ? sizeof(cs_float) : sizeof(cs_float32));

  if (UNLIKELY(p->fin == p->fout))
    csound->Warning(csound, "%s\n", Str("Unsafe to have same fsig as in and out"));
  p->fout->NB = (N/2)+1;
  p->fout->sliding = p->fin->sliding;
  if (p->fin->sliding) {
    if (p->fout->frame.auxp == NULL ||
        p->fout->frame.size < sizeof(cs_float) * CS_KSMPS * (N + 2))
      csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float) * CS_KSMPS,
                       &p->fout->frame);
  }
  else
    {
      if (p->fout->frame.auxp == NULL ||
          p->fout->frame.size < sizeof(cs_float32) * (N + 2))
        csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float32), &p->fout->frame);
    }
  /* Keep one previous value per bin, independent of the control block size. */
  if (p->del.auxp == NULL || p->del.size < state_bytes)
    csound->AuxAlloc(csound, state_bytes, &p->del);
  memset(p->del.auxp, 0, state_bytes);
  p->fout->N = N;
  p->fout->overlap = p->fin->overlap;
  p->fout->winsize = p->fin->winsize;
  p->fout->wintype = p->fin->wintype;
  p->fout->format = p->fin->format;
  p->fout->framecount = 1;
  p->lastframe = 0;
  if (UNLIKELY(!((p->fout->format == PVS_AMP_FREQ) ||
                 (p->fout->format == PVS_AMP_PHASE))))
    return csound->InitError(csound, "%s\n", Str("pvsmooth: signal format "
                                         "must be amp-phase or amp-freq."));
  return OK;
}

static int32_t pvsmoothprocess(CSOUND *csound, PVSMOOTH *p)
{
   IGN(csound);
  int32_t     i;
  int32    framesize;
  cs_double  ffa, ffr;

  ffa = (cs_double) *p->kfra;
  ffr = (cs_double) *p->kfrf;


  framesize = p->fin->N + 2;

  if (p->fin->sliding) {
    CMPLX *fout, *fin, *del;
    cs_double  costh1, costh2, coef1 = 0.0, coef2 = 0.0;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    int32_t NB = p->fin->NB;
    int32_t amp_audio = IS_ASIG_ARG(p->kfra);
    int32_t freq_audio = IS_ASIG_ARG(p->kfrf);
    if (!amp_audio) {
      ffa = ffa < 0.0 ? 0.0 : (ffa > 1.0 ? 1.0 : ffa);
      costh1 = 2.0 - cos(PI * ffa);
      coef1 = sqrt(costh1 * costh1 - 1.0) - costh1;
    }
    if (!freq_audio) {
      ffr = ffr < 0.0 ? 0.0 : (ffr > 1.0 ? 1.0 : ffr);
      costh2 = 2.0 - cos(PI * ffr);
      coef2 = sqrt(costh2 * costh2 - 1.0) - costh2;
    }

    fout = (CMPLX*)p->fout->frame.auxp;
    if (UNLIKELY(offset))
      memset(fout, 0, (size_t)offset * NB * sizeof(CMPLX));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(fout + (size_t)nsmps * NB, 0,
             (size_t)early * NB * sizeof(CMPLX));
    }
    del = (CMPLX*)p->del.auxp;
    for (n=offset; n<nsmps; n++) {
      fout = (CMPLX*) p->fout->frame.auxp +NB*n;
      fin = (CMPLX*) p->fin->frame.auxp +NB*n;
      if (amp_audio) {
        ffa = (cs_double)  p->kfra[n];
        ffa = ffa < 0.0 ? 0.0 : (ffa > 1.0 ? 1.0 : ffa);
        costh1 = 2.0 - cos(PI * ffa);
        coef1 = sqrt(costh1 * costh1 - 1.0) - costh1;
      }
      if (freq_audio) {
        ffr = (cs_double)  p->kfrf[n];
        ffr = ffr < 0.0 ? 0.0 : (ffr > 1.0 ? 1.0 : ffr);
        costh2 = 2.0 - cos(PI * ffr);
        coef2 = sqrt(costh2 * costh2 - 1.0) - costh2;
      }
      for (i=0; i<NB; i++) {
        /* amp smoothing */
        fout[i].re = fin[i].re * (1.0 + coef1) - del[i].re * coef1;
        /* freq smoothing */
        fout[i].im = fin[i].im * (1.0 + coef2) - del[i].im * coef2;
        del[i] = fout[i];
      }
    }
    return OK;
  }
  if (p->lastframe < p->fin->framecount) {
    cs_float32   *fout, *fin, *del;
    cs_double  costh1, costh2, coef1, coef2;
    fout = (cs_float32 *) p->fout->frame.auxp;
    fin = (cs_float32 *) p->fin->frame.auxp;
    del = (cs_float32 *) p->del.auxp;

    ffa = ffa < FL(0.0) ? FL(0.0) : (ffa > FL(1.0) ? FL(1.0) : ffa);
    ffr = ffr < FL(0.0) ? FL(0.0) : (ffr > FL(1.0) ? FL(1.0) : ffr);
    costh1 = 2.0 - cos(PI * ffa);
    costh2 = 2.0 - cos(PI * ffr);
    coef1 = sqrt(costh1 * costh1 - 1.0) - costh1;
    coef2 = sqrt(costh2 * costh2 - 1.0) - costh2;

    for (i = 0; i < framesize; i += 2) {
      /* amp smoothing */
      fout[i] = (cs_float32) (fin[i] * (1.0 + coef1) - del[i] * coef1);
      /* freq smoothing */
      fout[i + 1] = (cs_float32) (fin[i + 1] * (1.0 + coef2) - del[i + 1] * coef2);
      del[i] = fout[i];
      del[i + 1] = fout[i + 1];
    }
    p->fout->framecount = p->lastframe = p->fin->framecount;
  }
  return OK;
}

#define PVSMIX_SAME_FORMAT(a, b) \
  ((a)->N == (b)->N && (a)->overlap == (b)->overlap && \
   (a)->winsize == (b)->winsize && (a)->wintype == (b)->wintype && \
   (a)->format == (b)->format && (a)->sliding == (b)->sliding && \
   (!(a)->sliding || (a)->NB == (b)->NB))

static int32_t pvsmixset(CSOUND *csound, PVSMIX *p)
{
  int32_t N = p->fa->N;
  size_t samples = p->fa->sliding ? CS_KSMPS : 1;
  size_t sample_size = p->fa->sliding ? sizeof(cs_float) : sizeof(cs_float32);
  size_t frame_bytes;

  if (UNLIKELY(p->fa->format != PVS_AMP_FREQ &&
               p->fa->format != PVS_AMP_PHASE))
    return csound->InitError(csound, "%s\n", Str("pvsmix: signal format "
                                         "must be amp-phase or amp-freq."));
  if (UNLIKELY(!PVSMIX_SAME_FORMAT(p->fa, p->fb)))
    return csound->InitError(csound, "%s\n", Str("pvsmix: formats are different."));
  if (UNLIKELY(N < 2 || N > INT32_MAX - 2 || (N & 1) ||
               (size_t)(N + 2) > SIZE_MAX / sample_size / samples ||
               (p->fa->sliding && p->fa->NB != N / 2 + 1)))
    return csound->InitError(csound, "%s\n", Str("pvsmix: invalid frame size"));
  frame_bytes = (size_t)(N + 2) * sample_size * samples;
  if (UNLIKELY(p->fa->frame.auxp == NULL || p->fb->frame.auxp == NULL ||
               p->fa->frame.size < frame_bytes || p->fb->frame.size < frame_bytes))
    return csound->InitError(csound, "%s\n", Str("pvsmix: source is not initialised"));
  if (p->fout->frame.auxp == NULL || p->fout->frame.size < frame_bytes)
    csound->AuxAlloc(csound, frame_bytes, &p->fout->frame);
  memset(p->fout->frame.auxp, 0, frame_bytes);
  p->fout->N = N;
  p->fout->NB = N / 2 + 1;
  p->fout->sliding = p->fa->sliding;
  p->fout->overlap = p->fa->overlap;
  p->fout->winsize = p->fa->winsize;
  p->fout->wintype = p->fa->wintype;
  p->fout->format = p->fa->format;
  /* Publish initialization without moving the output counter backwards.
     Mix the current inputs on the first performance pass after each init. */
  p->fout->framecount++;
  p->lastframe_a = p->fa->framecount - 1;
  p->lastframe_b = p->fb->framecount - 1;
  return OK;
}

static int32_t pvsmix(CSOUND *csound, PVSMIX *p)
{
  int32_t     i;
  int32    framesize;
  int32_t     test;
  cs_float32   *fout, *fa, *fb;

  if (UNLIKELY(!PVSMIX_SAME_FORMAT(p->fa, p->fb))) goto err1;
  if (UNLIKELY(!PVSMIX_SAME_FORMAT(p->fa, p->fout)))
    return csound->PerfError(csound, &p->h, "%s\n",
                             Str("pvsmix: source format changed; reinitialise"));
  if (p->fa->sliding) {
    CMPLX * fout, *fa, *fb;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    int32_t NB = p->fa->NB;
    for (n=0; n<offset; n++) {
      fout = (CMPLX*) p->fout->frame.auxp +NB*n;
      for (i = 0; i < NB; i++) fout[i].re = fout[i].im = FL(0.0);
    }
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset((CMPLX *) p->fout->frame.auxp + (size_t)nsmps*NB, 0,
             (size_t)early*NB*sizeof(CMPLX));
    }
    for (n=offset; n<nsmps; n++) {
      fout = (CMPLX*) p->fout->frame.auxp +NB*n;
      fa = (CMPLX*) p->fa->frame.auxp +NB*n;
      fb = (CMPLX*) p->fb->frame.auxp +NB*n;
      for (i = 0; i < NB; i++) {
        fout[i] = (fa[i].re >= fb[i].re) ? fa[i] : fb[i];
      }
    }
    return OK;
  }
  fout = (cs_float32 *) p->fout->frame.auxp;
  fa = (cs_float32 *) p->fa->frame.auxp;
  fb = (cs_float32 *) p->fb->frame.auxp;

  framesize = p->fa->N + 2;

  if (p->lastframe_a != p->fa->framecount ||
      p->lastframe_b != p->fb->framecount) {
    for (i = 0; i < framesize; i += 2) {
      test = fa[i] >= fb[i];
      if (test) {
        fout[i] = fa[i];
        fout[i + 1] = fa[i + 1];
      }
      else {
        fout[i] = fb[i];
        fout[i + 1] = fb[i + 1];
      }
    }
    p->lastframe_a = p->fa->framecount;
    p->lastframe_b = p->fb->framecount;
    /* Either producer can restart while downstream opcodes keep running. */
    p->fout->framecount++;
  }
  return OK;
 err1:
  return csound->PerfError(csound, &(p->h),
                           "%s\n", Str("pvsmix: formats are different."));
}

#undef PVSMIX_SAME_FORMAT

/* pvsfilter  */

#define PVSFILTER_SAME_FORMAT(a, b) \
  ((a)->N == (b)->N && (a)->overlap == (b)->overlap && \
   (a)->winsize == (b)->winsize && (a)->wintype == (b)->wintype && \
   (a)->format == (b)->format && (a)->sliding == (b)->sliding && \
   (!(a)->sliding || (a)->NB == (b)->NB))

static int32_t pvsfilterset(CSOUND *csound, PVSFILTER *p)
{
  int32    N = p->fin->N;
  size_t samples = p->fin->sliding ? CS_KSMPS : 1;
  size_t sample_size = p->fin->sliding ? sizeof(cs_float) : sizeof(cs_float32);
  size_t bytes;

  if (UNLIKELY(p->fin == p->fout || p->fil == p->fout))
    csound->Warning(csound, "%s\n", Str("Unsafe to have same fsig as in and out"));
  if (UNLIKELY(!((p->fin->format == PVS_AMP_FREQ) ||
                 (p->fin->format == PVS_AMP_PHASE))))
    return csound->InitError(csound, "%s\n", Str("pvsfilter: signal format "
                                         "must be amp-phase or amp-freq."));
  if (UNLIKELY(!PVSFILTER_SAME_FORMAT(p->fin, p->fil)))
    return csound->InitError(csound, "%s\n", Str("pvsfilter: formats are different."));
  if (UNLIKELY(N < 2 || N > INT32_MAX - 2 || (N & 1) ||
               (size_t)(N + 2) > SIZE_MAX / sample_size / samples ||
               (p->fin->sliding && p->fin->NB != N / 2 + 1)))
    return csound->InitError(csound, "%s\n", Str("pvsfilter: invalid frame size"));
  bytes = (size_t)(N + 2) * sample_size * samples;
  if (UNLIKELY(p->fin->frame.auxp == NULL || p->fil->frame.auxp == NULL ||
               p->fin->frame.size < bytes || p->fil->frame.size < bytes))
    return csound->InitError(csound, "%s\n", Str("pvsfilter: source is not initialised"));
  if (p->fout->frame.auxp == NULL || p->fout->frame.size < bytes)
    csound->AuxAlloc(csound, bytes, &p->fout->frame);
  memset(p->fout->frame.auxp, 0, bytes);
  p->fout->N = N;
  p->fout->NB = N / 2 + 1;
  p->fout->sliding = p->fin->sliding;
  p->fout->overlap = p->fin->overlap;
  p->fout->winsize = p->fin->winsize;
  p->fout->wintype = p->fin->wintype;
  p->fout->format = p->fin->format;
  /* Publish initialization and process both current inputs on the next pass. */
  p->fout->framecount++;
  p->lastframe_in = p->fin->framecount - 1;
  p->lastframe_fil = p->fil->framecount - 1;

  return OK;
}

static int32_t pvsfilter(CSOUND *csound, PVSFILTER *p)
{
  int32    i, N = p->fout->N;
  cs_float32   g = (cs_float32) *p->gain;
  cs_float   dirgain, kdepth = *p->kdepth;
  cs_float32   *fin = (cs_float32 *) p->fin->frame.auxp;
  cs_float32   *fout = (cs_float32 *) p->fout->frame.auxp;
  cs_float32   *fil = (cs_float32 *) p->fil->frame.auxp;

  if (UNLIKELY(fout == NULL)) goto err1;
  if (UNLIKELY(!PVSFILTER_SAME_FORMAT(p->fin, p->fil))) goto err2;
  if (UNLIKELY(!PVSFILTER_SAME_FORMAT(p->fin, p->fout)))
    return csound->PerfError(csound, &p->h, "%s\n",
                             Str("pvsfilter: source format changed; reinitialise"));

  if (p->fin->sliding) {
    int32_t NB = p->fout->NB;
    int32_t asig = IS_ASIG_ARG(p->kdepth);
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    CMPLX *fin, *fout, *fil;
    cs_float g = *p->gain;
    kdepth = kdepth >= FL(0.0) ? (kdepth <= FL(1.0) ? kdepth*g : g) : FL(0.0);
    /* Both the direct and filtered parts receive the output gain once. */
    dirgain = g - kdepth;
    if (UNLIKELY(offset))
      memset(p->fout->frame.auxp, 0, sizeof(CMPLX)*(size_t)NB*offset);
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset((CMPLX *)p->fout->frame.auxp + (size_t)NB*nsmps, 0,
             sizeof(CMPLX)*(size_t)NB*early);
    }
    for (n=offset; n<nsmps; n++) {
      fin = (CMPLX *)p->fin->frame.auxp + (size_t)NB*n;
      fout = (CMPLX *)p->fout->frame.auxp + (size_t)NB*n;
      fil = (CMPLX *)p->fil->frame.auxp + (size_t)NB*n;
      if (asig) {
        kdepth = p->kdepth[n] >= FL(0.0) ?
          (p->kdepth[n] <= FL(1.0) ? p->kdepth[n]*g : g) : FL(0.0);
        dirgain = g - kdepth;
      }
      for (i = 0; i < NB; i++) {
        fout[i].re = fin[i].re * (dirgain + fil[i].re * kdepth);
        fout[i].im = fin[i].im;
      }
    }
    return OK;
  }
  if (p->lastframe_in != p->fin->framecount ||
      p->lastframe_fil != p->fil->framecount) {
    kdepth = kdepth >= 0 ? (kdepth <= 1 ? kdepth : 1) : FL(0.0);
    dirgain = (1 - kdepth);
    for (i = 0; i < N + 2; i += 2) {
      fout[i] = (cs_float32) (fin[i] * (dirgain + fil[i] * kdepth))*g;
      fout[i + 1] = fin[i + 1];
    }

    p->lastframe_in = p->fin->framecount;
    p->lastframe_fil = p->fil->framecount;
    /* Either source can change or restart while downstream opcodes run. */
    p->fout->framecount++;
  }
  return OK;
 err1:
  return csound->PerfError(csound, &(p->h),
                           "%s\n", Str("pvsfilter: not initialised"));
 err2:
  return csound->PerfError(csound, &(p->h),
                           "%s\n", Str("pvsfilter: formats are different."));
}

#undef PVSFILTER_SAME_FORMAT

/* pvscale  */
typedef struct _pvscale {
  OPDS    h;
  PVSDAT  *fout;
  PVSDAT  *fin;
  cs_float   *kscal;
  cs_float   *keepform;
  cs_float   *gain;
  cs_float   *coefs;
  AUXCH   fenv, ceps, ftmp;
  void *fwdsetup, *invsetup;
  uint32  lastframe;
} PVSSCALE;

static int32_t pvsscaleset(CSOUND *csound, PVSSCALE *p)
{
  int32    N = p->fin->N, tmp;

  if (UNLIKELY(p->fin == p->fout))
    csound->Warning(csound, "%s\n", Str("Unsafe to have same fsig as in and out"));
  p->fout->NB = p->fin->NB;
  p->fout->sliding = p->fin->sliding;
  if (p->fin->sliding) {
    if (p->fout->frame.auxp == NULL ||
        p->fout->frame.size < CS_KSMPS * sizeof(cs_float) * (N + 2))
      csound->AuxAlloc(csound, CS_KSMPS * sizeof(cs_float) * (N + 2),
                       &p->fout->frame);
  }
  else
    {
      if (p->fout->frame.auxp == NULL ||
          p->fout->frame.size < sizeof(cs_float32) * (N + 2))  /* RWD MUST be 32bit */
        csound->AuxAlloc(csound, sizeof(cs_float32) * (N + 2), &p->fout->frame);
    }

  if (p->ftmp.auxp == NULL ||
      p->ftmp.size < sizeof(cs_float32) * (N+4))
    csound->AuxAlloc(csound, sizeof(cs_float32) * (N + 2), &p->ftmp);

  p->fout->N = N;
  p->fout->overlap = p->fin->overlap;
  p->fout->winsize = p->fin->winsize;
  p->fout->wintype = p->fin->wintype;
  p->fout->format = p->fin->format;
  p->fout->framecount = 1;
  p->lastframe = 0;
  tmp = N + N%2;
  if (p->ceps.auxp == NULL ||
      p->ceps.size < sizeof(cs_float) * (tmp+2))
    csound->AuxAlloc(csound, sizeof(cs_float) * (tmp + 2), &p->ceps);
  memset(p->ceps.auxp, 0, sizeof(cs_float)*(tmp+2));
  if (p->fenv.auxp == NULL ||
      p->fenv.size < sizeof(cs_float) * (N+2))
    csound->AuxAlloc(csound, sizeof(cs_float) * (N + 2), &p->fenv);
  memset(p->fenv.auxp, 0, sizeof(cs_float)*(N+2));
  p->fwdsetup = csound->RealFFTSetup(csound, N/2, FFT_FWD);
  p->invsetup = csound->RealFFTSetup(csound, N/2, FFT_INV);
  return OK;
}


static int32_t pvsscale(CSOUND *csound, PVSSCALE *p)
{
  int32_t     i, chan, N = p->fout->N;
  cs_float32   max = 0.0f;
  cs_float   pscal = FABS(*p->kscal);
  int32_t     keepform = (int32_t) *p->keepform;
  cs_float32   g = (cs_float32) *p->gain;
  cs_float32   *fin = (cs_float32 *) p->fin->frame.auxp;
  cs_float32   *fout = (cs_float32 *) p->fout->frame.auxp;
  cs_float   *fenv = (cs_float *) p->fenv.auxp;
  cs_float32   *ftmp = (cs_float32 *) p->ftmp.auxp;
  cs_float   *ceps = (cs_float *) p->ceps.auxp;

  if (UNLIKELY(fout == NULL)) goto err1;

  if (p->fout->sliding) {
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    int32_t NB    = p->fout->NB;
    cs_float   g = *p->gain;
    for (n=0; n<offset; n++) {
      CMPLX   *fout = (CMPLX *) p->fout->frame.auxp + n*NB;
      for (i = 0; i < NB; i++) fout[i].re = fout[i].im = FL(0.0);
    }
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset((CMPLX *) p->fout->frame.auxp + nsmps*NB, 0,
             early*NB*sizeof(CMPLX));
    }
    for (n=offset; n<nsmps; n++) {
      cs_float    max = FL(0.0);
      CMPLX   *fin = (CMPLX *) p->fin->frame.auxp + n*NB;
      CMPLX   *fout = (CMPLX *) p->fout->frame.auxp + n*NB;

      fout[0] = fin[0];
      fout[NB-1] = fin[NB-1];
      if (IS_ASIG_ARG(p->kscal)) {
        pscal = FABS(p->kscal[n]);
      }
      if (keepform)
        for (i = 1; i < NB-1; i++) {
          max = max < fin[i].re ? fin[i].re : max;
        }

      for (i = 1; i < NB-1; i++) {
        if (keepform == 0 || keepform == 1 || !max)
          fout[i].re = fin[i].re;
        else
          fout[i].re = fin[i].re * (fin[i].re / max);
        fout[i].im = fin[i].im * pscal;
        /* Remove aliases */
        if (fout[i].im>=CS_ESR*0.5 ||
            fout[i].im<= -CS_ESR*0.5)
          fout[i].re=0.0;
      }

      for (i = 0; i < NB; i++) {
        fout[i].re *= g;
      }
    }
    return OK;
  }
  if (p->lastframe < p->fin->framecount) {
    fout[0] = fin[0]*g;
    fout[1] = fin[1];
    fout[N] = fin[N]*g;
    fout[N + 1] = fin[N + 1];
    memcpy(ftmp,fin,sizeof(cs_float32)*(N+2));

    for (i = 2; i < N; i += 2) {
      fout[i] = 0.0f;
      fout[i + 1] = -1.0f;
    }

    if (keepform) {
      int32_t cond = 1;
      int32_t j;
      for (i=j=0; i < N; i+=2, j++)
        fenv[j] = LOG(ftmp[i] > 0.0 ? ftmp[i] : 1e-20);


      if (keepform > 2) { /* experimental mode 3 */
        int32_t w = 5, w2  = w*2;
        /* Keep both edges unchanged where the averaging window cannot fit. */
        for (i=0; i < N/2; i++) ceps[i] = fenv[i];
        for (i=w; i < N/2-w; i++) {
          ceps[i] = 0.0;
          for (j=-w; j < w; j++)
            ceps[i] += fenv[i+j];
          ceps[i] /= w2;
        }
        for (i=0; i<N/2; i++) {
          fenv[i] = EXP(ceps[i]);
          max = max < fenv[i] ? fenv[i] : max;
        }
      }
      else {  /* new modes 1 & 2 */
        cs_float requested = *p->coefs >= 1 ? *p->coefs : FL(80.0);
        int32_t coefs = requested < N/2 ? (int32_t) requested : N/2;
        while(cond) {
          cond = 0;
          for (i=0; i < N/2; i++) {
            ceps[i] = fenv[i];
          }
          csound->RealFFT(csound, p->fwdsetup, ceps);
          for (i=coefs; i < N/2; i++) ceps[i] = 0.0;
          csound->RealFFT(csound, p->invsetup, ceps);
          for (i=j=0; i < N/2; i++, j+=2) {
            if (keepform > 1) {
              if (fenv[i] < ceps[i])
                fenv[i] = ceps[i];
              if ((LOG(ftmp[j]) - ceps[i]) > FL(0.23)) cond = 1;
            }
            else
              {
                fenv[i] = EXP(ceps[i]);
                max = max < fenv[i] ? fenv[i] : max;
              }
          }
        }
        if (keepform > 1)
          for (i=0; i<N/2; i++) {
            fenv[i] = EXP(ceps[i]);
            max = max < fenv[i] ? fenv[i] : max;
          }
      }
      /* Normalize and whiten matching bins, including high source bins
         that can move below Nyquist when the pitch ratio is less than one. */
      if (max)
        for (i=1, j=2; i<N/2; i++, j+=2) {
          fenv[i]/=max;
          if (fenv[i])
            ftmp[j] /= fenv[i];
        }
    }
    if(keepform) {
      for (i = 2, chan = 1; i < N; chan++, i += 2) {
        cs_double bin = (chan * pscal) + 0.5;
        if (bin >= 1 && bin < N/2) {
          int32_t newchan = 2*(int32_t) bin;
          fout[newchan] = ftmp[i]*fenv[newchan>>1];
          fout[newchan + 1] = (cs_float32) (ftmp[i + 1] * pscal);
        }
      }
    } else {
      for (i = 2, chan = 1; i < N; chan++, i += 2) {
        cs_double bin = (chan * pscal) + 0.5;
        if (bin >= 1 && bin < N/2) {
          int32_t newchan = 2*(int32_t) bin;
          fout[newchan] = ftmp[i];
          fout[newchan + 1] = (cs_float32) (ftmp[i + 1] * pscal);
        }
      }
    }

    for (i = 2; i < N; i += 2) {
      if (isnan(fout[i])) fout[i] = 0.0f;
      if (fout[i + 1] == -1.0f) {
        fout[i] = 0.f;
      }
      else
        fout[i] *= g;
    }
    p->fout->framecount = p->lastframe = p->fin->framecount;
  }
  return OK;
 err1:
  return csound->PerfError(csound, &(p->h),
                           "%s\n", Str("pvscale: not initialised"));
}

/* pvshift */

typedef struct _pvshift {
  OPDS    h;
  PVSDAT  *fout;
  PVSDAT  *fin;
  cs_float   *kshift;
  cs_float   *lowest;
  cs_float   *keepform;
  cs_float   *gain;
  cs_float   *coefs;
  AUXCH   fenv, ceps, ftmp;
  uint32  lastframe;
} PVSSHIFT;

static int32_t pvsshiftset(CSOUND *csound, PVSSHIFT *p)
{
  int32_t    N = p->fin->N;

  if (UNLIKELY(p->fin == p->fout))
    csound->Warning(csound, "%s\n", Str("Unsafe to have same fsig as in and out"));
  if (p->fin->sliding) {
    if (p->fout->frame.auxp==NULL ||
        CS_KSMPS*(N+2)*sizeof(cs_float) > (uint32_t)p->fout->frame.size)
      csound->AuxAlloc(csound, CS_KSMPS*(N+2)*sizeof(cs_float),&p->fout->frame);
    else memset(p->fout->frame.auxp, 0, CS_KSMPS*(N+2)*sizeof(cs_float));
  }
  else
    {
      if (p->fout->frame.auxp == NULL ||
          p->fout->frame.size < sizeof(cs_float32) * (N + 2))  /* RWD MUST be 32bit */
        csound->AuxAlloc(csound, (N + 2) * sizeof(cs_float32), &p->fout->frame);
      else memset(p->fout->frame.auxp, 0, (N+2)*sizeof(cs_float32));
    }
  p->fout->N = N;
  p->fout->overlap = p->fin->overlap;
  p->fout->winsize = p->fin->winsize;
  p->fout->wintype = p->fin->wintype;
  p->fout->format = p->fin->format;
  p->fout->framecount = 1;
  p->lastframe = 0;
  p->fout->sliding = p->fin->sliding;
  p->fout->NB = p->fin->NB;

  if (p->ceps.auxp == NULL ||
      p->ceps.size < sizeof(cs_float) * (N+2))
    csound->AuxAlloc(csound, sizeof(cs_float) * (N + 2), &p->ceps);
  else
    memset(p->ceps.auxp, 0, sizeof(cs_float)*(N+2));
  if (p->fenv.auxp == NULL ||
      p->fenv.size < sizeof(cs_float) * (N+2))
    csound->AuxAlloc(csound, sizeof(cs_float) * (N + 2), &p->fenv);
  else
    memset(p->fenv.auxp, 0, sizeof(cs_float)*(N+2));
  if (p->ftmp.auxp == NULL ||
      p->ftmp.size < sizeof(cs_float32) * (N+4))
    csound->AuxAlloc(csound, sizeof(cs_float32) * (N + 2), &p->ftmp);

  return OK;
}

static int32_t pvsshift(CSOUND *csound, PVSSHIFT *p)
{
  int32_t    i, chan, newchan, N = p->fout->N;
  cs_float   pshift = (cs_float) *p->kshift;
  cs_float   lowestbin = FABS(*p->lowest) * N * CS_ONEDSR;
  int32_t lowest = N/2 + 1;
  cs_float32   max = 0.0f;
  int32_t     keepform = (int32_t) *p->keepform;
  cs_float32   g = (cs_float32) *p->gain;
  cs_float32   *fin = (cs_float32 *) p->fin->frame.auxp;
  cs_float32   *fout = (cs_float32 *) p->fout->frame.auxp;
  cs_float32  *ftmp = (cs_float32 *) p->ftmp.auxp;
  cs_float   *fenv = (cs_float *) p->fenv.auxp;
  cs_float   *ceps = (cs_float *) p->ceps.auxp;

  if (UNLIKELY(fout == NULL)) goto err1;
  /* Clamp in bins before converting to an interleaved frame offset. */
  if (lowestbin < 1)
    lowest = 1;
  else if (lowestbin < N/2 + 1)
    lowest = (int32_t) lowestbin;

  if (p->fin->sliding) {
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    int32_t NB  = p->fout->NB;
    cs_float g = *p->gain;

    for (n=0; n<offset; n++) {
      CMPLX *fout = (CMPLX *) p->fout->frame.auxp + n*NB;
      for (i = 0; i < NB; i++) fout[i].re = fout[i].im = FL(0.0);
    }
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset((CMPLX *) p->fout->frame.auxp + nsmps*NB, 0,
             early*NB*sizeof(CMPLX));
    }
    for (n=offset; n<nsmps; n++) {  cs_float max = FL(0.0);
      CMPLX *fin = (CMPLX *) p->fin->frame.auxp + n*NB;
      CMPLX *fout = (CMPLX *) p->fout->frame.auxp + n*NB;
      fout[0] = fin[0];
      fout[NB-1] = fin[NB-1];
      if (IS_ASIG_ARG(p->kshift)) {
        pshift = (p->kshift)[n];
      }
      for (i = 1; i < NB-1; i++) {
        if (keepform && (max < fin[i].re)) max = fin[i].re;
        if (i < lowest) {
          fout[i] = fin[i];
        }
      }
      for (i = lowest; i < NB; i++) {
        if (keepform == 0 || keepform == 1 || !max)
          fout[i].re = fin[i].re;
        else
          fout[i].re = fin[i].re * (fin[i].re / max);
        fout[i].im = (fin[i].im + pshift);
        /* Remove aliases */
        if (fout[i].im>=CS_ESR*0.5 ||
            fout[i].im<= -CS_ESR*0.5)
          fout[i].re = 0.0;
      }
      if (g!=1.0f)
        for (i = 0; i < NB; i++) {
          fout[i].re *= g;
        }
    }
    return OK;
  }
  if (p->lastframe < p->fin->framecount) {
    int32_t j, cshift = N/2;
    cs_float shiftbins = pshift * N * CS_ONEDSR;
    /* A shift of half the FFT size already moves every eligible bin out.
       Bound the conversion and use multiplication for negative offsets. */
    if (shiftbins <= -N/2)
      cshift = -N/2;
    else if (shiftbins < N/2)
      cshift = (int32_t) shiftbins;
    lowest = lowest > N/2 ? N : 2*lowest;

    fout[0] = fin[0];
    fout[1] = fin[1];
    fout[N] = fin[N];
    fout[N + 1] = fin[N + 1];
    memcpy(ftmp, fin, sizeof(cs_float32)*(N+2));

    for (i = 2; i < N; i += 2) {
      if (i < lowest) {
        fout[i] = fin[i];
        fout[i + 1] = fin[i + 1];
      }
      else {
        fout[i] = 0.0f;
        fout[i + 1] = -1.0f;
      }
    }
    if (keepform) { /* new modes 1 & 2 */
      int32_t cond = 1;
      cs_float requested = *p->coefs >= 1 ? *p->coefs : FL(80.0);
      int32_t coefs = requested < N/2 ? (int32_t) requested : N/2;
      for (i=j=0; i < N; i+=2, j++)
        fenv[j] = LOG(fin[i] > FL(0.0) ? fin[i] : FL(1e-20));
      while(cond) {
        cond = 0;
        for (j=i=0; i < N; i+=2, j++) {
          ceps[i] = fenv[j];
          ceps[i+1] = FL(0.0);
        }
        csound->InverseComplexFFT(csound, ceps, N/2);
        for (i=coefs; i < N-coefs; i++) ceps[i] = 0.0;
        csound->ComplexFFT(csound, ceps, N/2);
        for (i=j=0; i < N; i+=2, j++) {
          if (keepform > 1) {
            if (fenv[j] < ceps[i])
              fenv[j] = ceps[i];
            if ((LOG(fin[i]) - ceps[i]) > 0.23) cond = 1;
          }
          else
            {
              fenv[j] = EXP(ceps[i]);
              max = max < fenv[j] ? fenv[j] : max;
            }
        }
      }
      if (keepform > 1)
        for (i=0; i<N/2; i++) {
          fenv[i] = EXP(fenv[i]);
          max = max < fenv[i] ? fenv[i] : max;
        }
      if (max)
        for (i=lowest, j=lowest/2; i<N; i+=2, j++) {
          fenv[j]/=max;
          if (fenv[j])
            ftmp[i] /= fenv[j];
        }
    }

    if(keepform) {
      for (i = lowest, chan = lowest >> 1; i < N; chan++, i += 2) {
        newchan = 2*(chan + cshift);
        if (newchan < N && newchan >= lowest) {
          fout[newchan] = ftmp[i] * fenv[newchan>>1];
          fout[newchan + 1] = (cs_float32) (ftmp[i + 1] + pshift);
        }
      }
    } else {
      for (i = lowest, chan = lowest >> 1; i < N; chan++, i += 2) {
        newchan = 2*(chan + cshift);
        if (newchan < N && newchan >= lowest) {
          fout[newchan] = ftmp[i];
          fout[newchan + 1] = (cs_float32) (ftmp[i + 1] + pshift);
        }
      }

    }

    for (i = 0; i <= N; i += 2)
      fout[i] *= g;

    p->fout->framecount = p->lastframe = p->fin->framecount;
  }
  return OK;
 err1:
  return csound->PerfError(csound, &(p->h),
                           "%s\n", Str("pvshift: not initialised"));
}

/* pvswarp  */
typedef struct _pvswarp {
  OPDS    h;
  PVSDAT  *fout;
  PVSDAT  *fin;
  cs_float   *kscal;
  cs_float   *kshift;
  cs_float   *klowest;
  cs_float   *keepform;
  cs_float   *gain;
  cs_float   *coefs;
  AUXCH   fenv, ceps;
  uint32  lastframe;
} PVSWARP;

static int32_t pvswarpset(CSOUND *csound, PVSWARP *p)
{
  int32    N = p->fin->N;

  if (UNLIKELY(p->fin->sliding))
    return csound->InitError(csound, "%s\n",
                             Str("pvswarp: sliding analysis is not supported"));
  if (UNLIKELY(N < 2 || N > INT32_MAX - 2 || (N & 1) ||
               (size_t)(N + 2) > SIZE_MAX / sizeof(cs_float)))
    return csound->InitError(csound, "%s\n", Str("pvswarp: invalid frame size"));
  if (UNLIKELY(p->fin->format != PVS_AMP_FREQ &&
               p->fin->format != PVS_AMP_PHASE))
    return csound->InitError(csound, "%s\n",
                             Str("pvswarp: format must be amp-freq or amp-phase"));
  if (UNLIKELY(p->fin == p->fout))
    csound->Warning(csound, "%s\n", Str("Unsafe to have same fsig as in and out"));
  {
    if (p->fout->frame.auxp == NULL ||
        p->fout->frame.size < sizeof(cs_float32) * (N + 2))  /* RWD MUST be 32bit */
      csound->AuxAlloc(csound, sizeof(cs_float32) * (N + 2), &p->fout->frame);
  }
  p->fout->N = N;
  p->fout->overlap = p->fin->overlap;
  p->fout->winsize = p->fin->winsize;
  p->fout->wintype = p->fin->wintype;
  p->fout->format = p->fin->format;
  p->fout->sliding = 0;
  p->fout->NB = N/2 + 1;
  p->fout->framecount = 1;
  p->lastframe = 0;

  if (p->ceps.auxp == NULL ||
      p->ceps.size < sizeof(cs_float) * (N+2))
    csound->AuxAlloc(csound, sizeof(cs_float) * (N + 2), &p->ceps);
  else
    memset(p->ceps.auxp, 0, sizeof(cs_float)*(N+2));
  if (p->fenv.auxp == NULL ||
      p->fenv.size < sizeof(cs_float) * (N+2))
    csound->AuxAlloc(csound, sizeof(cs_float) * (N + 2), &p->fenv);
  else
    memset(p->fenv.auxp, 0, sizeof(cs_float)*(N+2));

  return OK;
}




static int32_t pvswarp(CSOUND *csound, PVSWARP *p)
{
  int32_t     i,j, chan, N = p->fout->N;
  cs_float   pscal = FABS(*p->kscal);
  int32_t     keepform = (int32_t) *p->keepform;
  cs_float32   g = (cs_float32) *p->gain;
  const cs_float32 *fin = (const cs_float32 *) p->fin->frame.auxp;
  cs_float32   *fout = (cs_float32 *) p->fout->frame.auxp;
  cs_float   *fenv = (cs_float *) p->fenv.auxp;
  cs_float   *ceps = (cs_float *) p->ceps.auxp;

  if (UNLIKELY(fout == NULL)) goto err1;

  if (p->lastframe < p->fin->framecount) {
    cs_float lowestbin = FABS(*p->klowest) * N * CS_ONEDSR;
    cs_float requested = *p->coefs >= 1 ? *p->coefs : FL(80.0);
    int32_t lowest = N/2;
    int32_t coefs = requested < N/2 ? (int32_t) requested : N/2;
    /* Retain integer-bin shifts without converting an unbounded value to int. */
    cs_double cshift = trunc((cs_double)*p->kshift * N * CS_ONEDSR);
    if (lowestbin < 1)
      lowest = 1;
    else if (lowestbin < N/2)
      lowest = (int32_t) lowestbin;

    /* Warping changes amplitudes only; keep every input frequency or phase. */
    for (i = 0; i <= N; i += 2) {
      fout[i] = 0.0f;
      fout[i + 1] = fin[i + 1];
    }
    fout[0] = fin[0];
    fout[N] = fin[N];

    {
      int32_t cond = 1;
      for (j=i=0; i < N; i+=2, j++) {
        fenv[j] = LOG(fin[i] > 0.0 ? fin[i] : 1e-20);
      }
      if (keepform > 2) { /* experimental mode 3 */
        int32_t w = 5;
        /* Keep both edges unchanged where the averaging window cannot fit. */
        for (i=0; i < N/2; i++) ceps[i] = fenv[i];
        for (i=w; i < N/2-w; i++) {
          ceps[i] = 0.0;
          for (j=-w; j < w; j++)
            ceps[i] += fenv[i+j];
          ceps[i]  /= 2*w;
        }
        for (i=0; i<N/2; i++) {
          fenv[i] = EXP(ceps[i]);
        }
      }
      else {  /* new modes 1 & 2 */
        while(cond) {
          cond = 0;
          for (j=i=0; i < N; i+=2, j++) {
            ceps[i] = fenv[j];
            ceps[i+1] = 0.0;
          }
          csound->InverseComplexFFT(csound, ceps, N/2);
          for (i=coefs; i < N-coefs; i++) ceps[i] = 0.0;
          csound->ComplexFFT(csound, ceps, N/2);
          for (j=i=0; i < N; i+=2, j++) {
            if (keepform > 1) {
              if (fenv[j] < ceps[i])
                fenv[j] = ceps[i];
              if ((LOG(fin[i]) - ceps[i]) > 0.23) cond = 1;
            }
            else
              {
                fenv[j] = EXP(ceps[i]);
              }
          }
        }
        if (keepform > 1)
          for (j=i=0; i<N; i+=2, j++) {
            fenv[j] = EXP(ceps[i]);
          }
      }
    }
    for (chan = 1; chan < N/2; chan++) {
      /* The cutoff applies to shifting, not to envelope scaling. */
      cs_double bin = chan * pscal + (chan >= lowest ? cshift : 0.0) + 0.5;
      if (bin >= 1 && bin < N/2) {
        int32_t dest = (int32_t) bin;
        /* Whiten the destination and apply the source envelope without
           changing the shared input. Envelope normalization cancels here. */
        if (fenv[dest] > 0)
          fout[2*dest] = (fin[2*dest] / fenv[dest]) * fenv[chan];
      }
    }

    for (i = 0; i <= N; i += 2) {
      if (isnan(fout[i])) fout[i] = 0.0f;
      else fout[i] *= g;
    }

    p->fout->framecount = p->lastframe = p->fin->framecount;
  }
  return OK;
 err1:
  return csound->PerfError(csound, &(p->h),
                           "%s\n", Str("pvswarp: not initialised"));
}




/* pvsblur */

static int32_t pvsblurset(CSOUND *csound, PVSBLUR *p)
{
  int32_t N = p->fin->N, olap = p->fin->overlap;
  int32_t i, j, capacity;
  cs_double maxdel = *p->maxdel, frames;
  size_t frame_bytes, delay_bytes;
  cs_float32 *delay;

  if (UNLIKELY(p->fin == p->fout))
    csound->Warning(csound, "%s\n", Str("Unsafe to have same fsig as in and out"));
  if (UNLIKELY(p->fin->sliding))
    return csound->InitError(csound, "%s\n",
                             Str("pvsblur does not work sliding yet"));
  if (UNLIKELY(N < 2 || N > INT32_MAX - 2 || (N & 1) || olap <= 0 ||
               (size_t)(N + 2) > SIZE_MAX / sizeof(cs_float32)))
    return csound->InitError(csound, "%s\n", Str("pvsblur: invalid frame size"));
  if (UNLIKELY(p->fin->format != PVS_AMP_FREQ &&
               p->fin->format != PVS_AMP_PHASE))
    return csound->InitError(csound, "%s\n",
                             Str("pvsblur: format must be amp-freq or amp-phase"));

  p->frpsec = (cs_double)CS_ESR / olap;
  frames = maxdel * p->frpsec;
  if (UNLIKELY(!(maxdel >= 0.0 && frames <= (INT32_MAX + 0.0))))
    return csound->InitError(csound, "%s\n", Str("pvsblur: invalid maximum delay"));
  p->maxframes = (int32_t)frames;
  capacity = p->maxframes > 0 ? p->maxframes : 1;
  frame_bytes = (size_t)(N + 2) * sizeof(cs_float32);
  if (UNLIKELY((size_t)capacity > SIZE_MAX / frame_bytes))
    return csound->InitError(csound, "%s\n", Str("pvsblur: delay buffer too large"));
  delay_bytes = frame_bytes * capacity;

  if (p->fout->frame.auxp == NULL || p->fout->frame.size < frame_bytes)
    csound->AuxAlloc(csound, frame_bytes, &p->fout->frame);
  if (p->delframes.auxp == NULL || p->delframes.size < delay_bytes)
    csound->AuxAlloc(csound, delay_bytes, &p->delframes);
  memset(p->fout->frame.auxp, 0, frame_bytes);
  delay = (cs_float32 *)p->delframes.auxp;
  for (j = 0; j < capacity; j++) {
    cs_float32 *frame = delay + (size_t)j * (N + 2);
    for (i = 0; i < N + 2; i += 2) {
      frame[i] = 0.0f;
      frame[i + 1] = p->fin->format == PVS_AMP_FREQ ?
        (i / 2) * ((cs_double)CS_ESR / N) : 0.0f;
    }
  }

  p->fout->N = N;
  p->fout->overlap = olap;
  p->fout->winsize = p->fin->winsize;
  p->fout->wintype = p->fin->wintype;
  p->fout->format = p->fin->format;
  p->fout->framecount = 1;
  p->lastframe = 0;
  p->count = 0;
  p->fout->sliding = 0;
  p->fout->NB = N / 2 + 1;
  return OK;
}

static int32_t pvsblur(CSOUND *csound, PVSBLUR *p)
{
  cs_float32 *fin = (cs_float32 *)p->fin->frame.auxp;
  cs_float32 *fout = (cs_float32 *)p->fout->frame.auxp;
  cs_float32 *delay = (cs_float32 *)p->delframes.auxp;

  if (UNLIKELY(fout == NULL || delay == NULL))
    return csound->PerfError(csound, &(p->h), "%s\n",
                             Str("pvsblur: not initialised"));

  if (p->lastframe < p->fin->framecount) {
    int32_t i, first, delayframes, framesize = p->fout->N + 2;
    int32_t capacity = p->maxframes > 0 ? p->maxframes : 1;
    cs_double frames = (cs_double)*p->kdel * p->frpsec;
    cs_float32 *current = delay + (size_t)p->count * framesize;

    frames = frames < 0.0 ? 0.0 :
      (frames > p->maxframes ? p->maxframes : frames);
    if (UNLIKELY(!(frames >= 0.0)))
      return csound->PerfError(csound, &(p->h), "%s\n",
                               Str("pvsblur: invalid blur time"));
    delayframes = (int32_t)frames;
    first = p->count - delayframes;
    if (first < 0)
      first += capacity;

    for (i = 0; i < framesize; i += 2) {
      cs_double amp = fin[i], freq = fin[i + 1];
      if (delayframes > 0) {
        int32_t j, frame = first;
        amp = freq = 0.0;
        for (j = 0; j < delayframes; j++) {
          const cs_float32 *past = delay + (size_t)frame * framesize + i;
          amp += past[0];
          freq += past[1];
          if (++frame == capacity)
            frame = 0;
        }
        amp /= delayframes;
        freq /= delayframes;
      }
      /* At the maximum window, this slot still holds the oldest frame.
         Read it before replacing it with the current input. */
      current[i] = fin[i];
      current[i + 1] = fin[i + 1];
      fout[i] = (cs_float32)amp;
      fout[i + 1] = (cs_float32)freq;
    }
    p->fout->framecount = p->lastframe = p->fin->framecount;
    if (++p->count == capacity)
      p->count = 0;
  }
  return OK;
}

/* pvstencil  */

static int32_t pvstencilset(CSOUND *csound, PVSTENCIL *p)
{
  int32    N = p->fin->N;
  uint32_t i;
  int32    chans = N / 2 + 1;
  cs_float   *ftable;
  size_t bytes;

  if (UNLIKELY(p->fin->format != PVS_AMP_FREQ &&
               p->fin->format != PVS_AMP_PHASE))
    return csound->InitError(csound, "%s\n", Str("pvstencil: signal format "
                                         "must be amp-phase or amp-freq."));

  p->fout->N = N;
  p->fout->overlap = p->fin->overlap;
  p->fout->winsize = p->fin->winsize;
  p->fout->wintype = p->fin->wintype;
  p->fout->format = p->fin->format;
  p->fout->framecount = 1;
  p->lastframe = 0;

  p->fout->NB = chans;
  p->fout->sliding = p->fin->sliding;
  bytes = ((size_t)N + 2) * (p->fin->sliding ?
          sizeof(cs_float) * CS_KSMPS : sizeof(cs_float32));
  if (p->fout->frame.auxp == NULL || p->fout->frame.size < bytes)
    csound->AuxAlloc(csound, bytes, &p->fout->frame);
  else
    memset(p->fout->frame.auxp, 0, bytes);

  p->func = csound->FTFind(csound, p->ifn);
  if (UNLIKELY(p->func == NULL))
    return NOTOK;

  if (UNLIKELY(p->func->flen + 1 < (uint32_t)chans))
    return csound->InitError(csound, "%s\n", Str("pvstencil: ftable needs to equal "
                                         "the number of bins"));

  ftable = p->func->ftable;
  for (i = 0; i < p->func->flen + 1; i++)
    if (ftable[i] < FL(0.0))
      ftable[i] = FL(0.0);

  return OK;
}

static int32_t pvstencil(CSOUND *csound, PVSTENCIL *p)
{
  cs_float   *ftable;
  if (p->fin->sliding) {
    cs_float g = FABS(*p->kgain);
    cs_float masklevel = FABS(*p->klevel);
    int32_t NB = p->fin->NB, i;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    p->fout->NB = NB;
    p->fout->N = p->fin->N;
    p->fout->format = p->fin->format;
    p->fout->wintype = p->fin->wintype;
    ftable = p->func->ftable;
    for (n=0; n<offset; n++) {
      CMPLX *fout = (CMPLX *) p->fout->frame.auxp + (size_t)n*NB;
      for (i = 0; i < NB; i++) fout[i].re = fout[i].im = FL(0.0);
    }
    for (n=nsmps-early; n<nsmps; n++) {
      CMPLX *fout = (CMPLX *) p->fout->frame.auxp + (size_t)n*NB;
      for (i = 0; i < NB; i++) fout[i].re = fout[i].im = FL(0.0);
    }
    nsmps -= early;
    for (n=offset; n<nsmps; n++) {
      CMPLX *fout = (CMPLX *) p->fout->frame.auxp + (size_t)n*NB;
      CMPLX *fin  = (CMPLX *) p->fin->frame.auxp  + (size_t)n*NB;
      for (i = 0; i < NB; i++) {
        if (fin[i].re > ftable[i] * masklevel)
          fout[i].re = fin[i].re;   /* Just copy */
        else {
          fout[i].re = fin[i].re * g; /* or apply gain */
        }
        fout[i].im = fin[i].im;
      }
    }
  }
  else
    {
      int32    framesize, i, j;
      int32_t     test;
      cs_float32   *fout, *fin;
      cs_float32   g = fabsf((cs_float32)*p->kgain);
      cs_float32   masklevel = fabsf((cs_float32)*p->klevel);

      fout = (cs_float32 *) p->fout->frame.auxp;
      fin = (cs_float32 *) p->fin->frame.auxp;
      ftable = p->func->ftable;

      framesize = p->fin->N + 2;

      if (UNLIKELY(fout == NULL)) goto err1;

      if (p->lastframe < p->fin->framecount) {

        for (i = 0, j = 0; i < framesize; i += 2, j++) {
          test = fin[i] > ftable[j] * masklevel;
          if (test)
            fout[i] = fin[i];
          else
            fout[i] = fin[i] * g;

          fout[i + 1] = fin[i + 1];
        }
        p->fout->framecount = p->lastframe = p->fin->framecount;
      }
    }
  return OK;
 err1:
  return csound->PerfError(csound, &(p->h),
                           "%s\n", Str("pvstencil: not initialised"));
}

typedef struct _pvsenvw {
  OPDS    h;
  cs_float  *kflag;
  PVSDAT  *fin;
  cs_float   *ftab;
  cs_float   *keepform;
  cs_float   *gain;
  cs_float   *coefs;
  AUXCH   fenv, ceps;
  uint32  lastframe;
} PVSENVW;

static int32_t pvsenvwset(CSOUND *csound, PVSENVW *p)
{
  int32    N = p->fin->N;

  if (UNLIKELY(p->fin->sliding))
    return csound->InitError(csound, "%s\n",
                             Str("pvsenvftw: cannot use sliding PVS"));
  if (UNLIKELY(p->fin->format != PVS_AMP_FREQ &&
               p->fin->format != PVS_AMP_PHASE))
    return csound->InitError(csound, "%s\n",
                             Str("pvsenvftw: format must be amp-freq or amp-phase"));
  if (UNLIKELY(N < 2 || N > INT32_MAX - 2 || (N & 1) ||
               (size_t)(N + 2) > SIZE_MAX / sizeof(cs_float)))
    return csound->InitError(csound, "%s\n", Str("pvsenvftw: invalid frame size"));

  p->lastframe = 0;

  if (p->ceps.auxp == NULL ||
      p->ceps.size < sizeof(cs_float) * (N+2))
    csound->AuxAlloc(csound, sizeof(cs_float) * (N + 2), &p->ceps);
  else
    memset(p->ceps.auxp, 0, sizeof(cs_float)*(N+2));
  if (p->fenv.auxp == NULL ||
      p->fenv.size < sizeof(cs_float) * (N+2))
    csound->AuxAlloc(csound, sizeof(cs_float) * (N + 2), &p->fenv);
  else
    memset(p->fenv.auxp, 0, sizeof(cs_float)*(N+2));

  return OK;
}

static int32_t pvsenvw(CSOUND *csound, PVSENVW *p)
{
  int32_t i, j, N = p->fin->N;
  cs_float g = *p->gain;
  const cs_float32 *fin = (const cs_float32 *) p->fin->frame.auxp;
  cs_float   *fenv = (cs_float *) p->fenv.auxp;
  cs_float   *ceps = (cs_float *) p->ceps.auxp;
  FUNC  *ft = csound->FTFind(csound, p->ftab);
  cs_float *ftab;

  *p->kflag = FL(0.0);
  if (ft == NULL) {
    csound->PerfError(csound, &(p->h),
                     Str("could not find table number %d\n"), (int32_t) *p->ftab);
    return NOTOK;
  }
  /* The envelope contains N/2 bins, without Nyquist or a guard point.
     ktable can change, so validate each selected table before writing. */
  if (UNLIKELY(ft->flen != (uint32_t)(N / 2)))
    return csound->PerfError(csound, &(p->h), "%s\n",
                             Str("pvsenvftw: table length must equal N/2"));
  ftab = ft->ftable;

  if (p->lastframe < p->fin->framecount) {
    int32_t keepform = *p->keepform >= FL(3.0) ? 3 :
      (*p->keepform >= FL(2.0) ? 2 : 1);
    cs_float requested = *p->coefs >= FL(1.0) ? *p->coefs : FL(80.0);
    int32_t coefs = requested < N/2 ? (int32_t) requested : N/2;
    {
      int32_t cond = 1;
      for (i=j=0; i < N; i+=2, j++) {
        fenv[j] = LOG(fin[i] > 0.0 ? fin[i] : 1e-20);
      }
      if (keepform > 2) { /* experimental mode 3 */
        int32_t w = 5;
        /* Preserve both edges where the averaging window cannot fit.
           Copy all bins so small frames and method changes work too. */
        for (i=0; i < N/2; i++) ceps[i] = fenv[i];
        for (i=w; i < N/2-w; i++) {
          ceps[i] = 0.0;
          for (j=-w; j < w; j++)
            ceps[i] += fenv[i+j];
          ceps[i]  /= 2*w;
        }
        for (i=0; i<N/2; i++) {
          fenv[i] = EXP(ceps[i]);
        }
      }
      else {  /* new modes 1 & 2 */
        while(cond) {
          cond = 0;
          for (j=i=0; i < N; i+=2, j++) {
            ceps[i] = fenv[j];
            ceps[i+1] = 0.0;
          }
          csound->InverseComplexFFT(csound, ceps, N/2);
          for (i=coefs; i < N-coefs; i++) ceps[i] = 0.0;
          csound->ComplexFFT(csound, ceps, N/2);
          for (i=j=0; i < N; i+=2, j++) {
            if (keepform > 1) {
              if (fenv[j] < ceps[i])
                fenv[j] = ceps[i];
              if ((LOG(fin[i]) - ceps[i]) > 0.23) cond = 1;
            }
            else
              {
                fenv[j] = EXP(ceps[i]);
              }
          }
        }
        if (keepform > 1)
          for (j=i=0; i<N; i+=2, j++) {
            fenv[j] = EXP(ceps[i]);
          }
      }
    }
    for (i = 0; i < N/2; i++) ftab[i] = fenv[i]*g;
    p->lastframe = p->fin->framecount;
    *p->kflag = FL(1.0);
  }
  return OK;

}

typedef struct pvs2tab_t {
  OPDS h;
  cs_float *framecount;
  ARRAYDAT *ans;
  PVSDAT *fsig;
} PVS2TAB_T;

static int32_t pvs2tab_init(CSOUND *csound, PVS2TAB_T *p)
{
    if (UNLIKELY(!((p->fsig->format == PVS_AMP_FREQ) ||
                   (p->fsig->format == PVS_AMP_PHASE))))
    return csound->InitError(csound, "%s\n", Str("pvs2tab: signal format "
                                         "must be amp-phase or amp-freq."));
    if (UNLIKELY(p->fsig->sliding))
        return csound->InitError(csound, "%s\n", Str("pvs2tab: cannot use sliding PVS"));

  if (LIKELY(p->ans->data)) return OK;
  return csound->InitError(csound, "%s\n", Str("array-variable not initialised"));
}

static int32_t  pvs2tab(CSOUND *csound, PVS2TAB_T *p){
   IGN(csound);
  int32_t size = p->ans->sizes[0], N = p->fsig->N, i;
  cs_float32 *fsig = (cs_float32 *) p->fsig->frame.auxp;
  for(i = 0; i < size && i < N+2; i++)
    p->ans->data[i] = (cs_float) fsig[i];
  *p->framecount = (cs_float) p->fsig->framecount;
  return OK;
}

typedef struct pvs2tabsplit_t {
  OPDS h;
  cs_float *framecount;
  ARRAYDAT *mags;
  ARRAYDAT *freqs;
  PVSDAT *fsig;
} PVS2TABSPLIT_T;

static int32_t pvs2tabsplit_init(CSOUND *csound, PVS2TABSPLIT_T *p)
{
    if (UNLIKELY(!((p->fsig->format == PVS_AMP_FREQ) ||
                   (p->fsig->format == PVS_AMP_PHASE))))
    return csound->InitError(csound, "%s\n", Str("pvs2tab: signal format "
                                         "must be amp-phase or amp-freq."));

    if (UNLIKELY(p->fsig->sliding))
        return csound->InitError(csound, "%s\n", Str("pvs2tab: cannot use sliding PVS"));

  if (LIKELY(p->mags->data) && LIKELY(p->freqs->data))
    return OK;

  return csound->InitError(csound, "%s\n", Str("array-variable not initialised"));
}

static int32_t  pvs2tabsplit(CSOUND *csound, PVS2TABSPLIT_T *p){

   IGN(csound);
  int32_t mags_size = p->mags->sizes[0], freqs_size = p->freqs->sizes[0],
    N = p->fsig->N, i, j;
  cs_float32 *fsig = (cs_float32 *) p->fsig->frame.auxp;
  for(i = 0, j = 0; j < mags_size && i < N+2; i += 2, j++) {
    p->mags->data[j] = (cs_float) fsig[i];
  }

  for(i = 1, j = 0; j < freqs_size && i < N+2; i += 2, j++)
    p->freqs->data[j] = (cs_float) fsig[i];

  *p->framecount = (cs_float) p->fsig->framecount;
  return OK;
}

/* Both array forms produce ordinary amp/freq frames, never sliding frames. */
#define TAB2PVS_ARRAY(a) \
  ((a)->data != NULL && (a)->sizes != NULL && (a)->dimensions == 1)

static int32_t tab2pvs_setframe(CSOUND *csound, PVSDAT *out, int32_t N,
                              cs_double overlap, cs_double winsize, cs_double wintype,
                              uint32_t ksmps)
{
  size_t bytes;
  if (overlap == 0.0)
    overlap = N / 4;
  if (winsize == 0.0)
    winsize = N;
  if (UNLIKELY(!(overlap >= ksmps && overlap <= (INT32_MAX + 0.0))))
    return csound->InitError(csound, "%s\n",
                             Str("tab2pvs: hop size must be at least ksmps "
                                 "and fit in a 32-bit integer"));
  if (UNLIKELY(!(winsize >= 1.0 && winsize <= (INT32_MAX + 0.0) &&
                 wintype >= INT32_MIN && wintype <= (INT32_MAX + 0.0))))
    return csound->InitError(csound, "%s\n",
                             Str("tab2pvs: invalid window size or type"));
  if (UNLIKELY((size_t)N + 2 > SIZE_MAX / sizeof(cs_float32)))
    return csound->InitError(csound, "%s\n", Str("tab2pvs: frame size is too large"));

  out->N = N;
  out->NB = N / 2 + 1;
  out->overlap = (int32_t)overlap;
  out->winsize = (int32_t)winsize;
  out->wintype = (int32_t)wintype;
  out->format = PVS_AMP_FREQ;
  out->sliding = 0;
  out->framecount = 1;
  bytes = ((size_t)N + 2) * sizeof(cs_float32);
  if (out->frame.auxp == NULL || out->frame.size < bytes)
    csound->AuxAlloc(csound, bytes, &out->frame);
  else
    memset(out->frame.auxp, 0, bytes);
  return OK;
}

typedef struct tab2pvs_t {
  OPDS h;
  PVSDAT *fout;
  ARRAYDAT *in;
  cs_float  *olap, *winsize, *wintype, *format;
  int32_t size;
  uint32 ktime;
  uint32  lastframe;
} TAB2PVS_T;

static int32_t tab2pvs_init(CSOUND *csound, TAB2PVS_T *p)
{
  if (UNLIKELY(!TAB2PVS_ARRAY(p->in) || p->in->sizes[0] < 4 ||
               (p->in->sizes[0] & 1)))
    return csound->InitError(csound, "%s\n",
                             Str("tab2pvs: expected a one-dimensional array "
                                 "of at least two amplitude/frequency pairs"));
  p->size = p->in->sizes[0];
  p->lastframe = 0;
  p->ktime = 0;
  return tab2pvs_setframe(csound, p->fout, p->size - 2,
                         *p->olap, *p->winsize, *p->wintype, CS_KSMPS);
}

int32_t  tab2pvs(CSOUND *csound, TAB2PVS_T *p)
{
  int32_t size = p->size, i;
  cs_float32 *fout = (cs_float32 *) p->fout->frame.auxp;

  if (UNLIKELY(!TAB2PVS_ARRAY(p->in) || p->in->sizes[0] != size))
    return csound->PerfError(csound, &(p->h), "%s\n",
                             Str("tab2pvs: array shape changed; reinitialise"));
  /* Count elapsed samples before this block, not through its end. */
  if (p->ktime >= (uint32) p->fout->overlap) {
    p->fout->framecount++;
    p->ktime -= p->fout->overlap;
  }

  if (p->lastframe < p->fout->framecount){
    for (i = 0; i < size; i++){
      fout[i] = (cs_float32) p->in->data[i];
    }
    p->lastframe = p->fout->framecount;
  }
  p->ktime += CS_KSMPS;
  return OK;
}

typedef struct tab2pvssplit_t {
  OPDS h;
  PVSDAT *fout;
  ARRAYDAT *mags;
  ARRAYDAT *freqs;
  cs_float  *olap, *winsize, *wintype, *format;
  int32_t size;
  uint32 ktime;
  uint32  lastframe;
} TAB2PVSSPLIT_T;

static int32_t tab2pvssplit_init(CSOUND *csound, TAB2PVSSPLIT_T *p)
{
  if (UNLIKELY(!TAB2PVS_ARRAY(p->mags) || !TAB2PVS_ARRAY(p->freqs) ||
               p->mags->sizes[0] < 2 || p->mags->sizes[0] > INT32_MAX / 2 ||
               p->mags->sizes[0] != p->freqs->sizes[0]))
    return csound->InitError(csound, "%s\n",
                             Str("tab2pvs: expected matching one-dimensional "
                                 "magnitude and frequency arrays of at least two bins"));
  p->size = p->mags->sizes[0];
  p->lastframe = 0;
  p->ktime = 0;
  return tab2pvs_setframe(csound, p->fout, p->size * 2 - 2,
                         *p->olap, *p->winsize, *p->wintype, CS_KSMPS);
}

static int32_t  tab2pvssplit(CSOUND *csound, TAB2PVSSPLIT_T *p)
{
  int32_t size = p->size, i;
  cs_float32 *fout = (cs_float32 *) p->fout->frame.auxp;

  if (UNLIKELY(!TAB2PVS_ARRAY(p->mags) || !TAB2PVS_ARRAY(p->freqs) ||
               p->mags->sizes[0] != size || p->freqs->sizes[0] != size))
    return csound->PerfError(csound, &(p->h), "%s\n",
                             Str("tab2pvs: array shape changed; reinitialise"));
  if (p->ktime >= (uint32) p->fout->overlap) {
    p->fout->framecount++;
    p->ktime -= p->fout->overlap;
  }

  if (p->lastframe < p->fout->framecount){
    for (i = 0; i < size; i++){
      fout[i * 2] = (cs_float32) p->mags->data[i];
      fout[i * 2 + 1] = (cs_float32) p->freqs->data[i];
    }
    p->lastframe = p->fout->framecount;
  }
  p->ktime += CS_KSMPS;
  return OK;
}

#undef TAB2PVS_ARRAY

static OENTRY localops[] = {
  {"pvsfwrite", sizeof(PVSFWRITE),0, "", "fS", (SUBR) pvsfwriteset_S,
   (SUBR) pvsfwrite, (SUBR)  pvsfwrite_destroy},
  {"pvsfwrite.i", sizeof(PVSFWRITE),0, "", "fi", (SUBR) pvsfwriteset,
   (SUBR) pvsfwrite, (SUBR)  pvsfwrite_destroy},
  {"pvsfilter", sizeof(PVSFILTER),0, "f", "ffxp", (SUBR) pvsfilterset,
   (SUBR) pvsfilter},
  {"pvscale", sizeof(PVSSCALE),0, "f", "fxOPO", (SUBR) pvsscaleset,
   (SUBR) pvsscale},
  {"pvshift", sizeof(PVSSHIFT),0, "f", "fxkOPO", (SUBR) pvsshiftset,
   (SUBR) pvsshift},
  {"pvsfilter", sizeof(PVSFILTER),0, "f", "fffp", (SUBR) pvsfilterset,
   (SUBR) pvsfilter},
  {"pvscale", sizeof(PVSSCALE),0, "f", "fkOPO",
   (SUBR) pvsscaleset, (SUBR) pvsscale},
  {"pvshift", sizeof(PVSSHIFT),0, "f", "fkkOPO", (SUBR) pvsshiftset,
   (SUBR) pvsshift},
  {"pvsmix", sizeof(PVSMIX),0, "f", "ff", (SUBR) pvsmixset, (SUBR)pvsmix, NULL},
  {"pvsfilter", sizeof(PVSFILTER),0, "f", "ffxp", (SUBR) pvsfilterset,
   (SUBR) pvsfilter},
  {"pvsblur", sizeof(PVSBLUR),0, "f", "fki", (SUBR) pvsblurset, (SUBR) pvsblur,
   NULL},
  {"pvstencil", sizeof(PVSTENCIL), TR, "f", "fkki", (SUBR) pvstencilset,
   (SUBR) pvstencil},
  {"pvsinit", sizeof(PVSINI),0,  "f", "ioopo", (SUBR) pvsinit, NULL, NULL},
  {"pvsbin", sizeof(PVSBIN),0, "kk", "fk", (SUBR) pvsbinset, (SUBR) pvsbinprocess},
  {"pvsbin", sizeof(PVSBIN),0, "aa", "fk", (SUBR) pvsbinset, (SUBR) pvsbinprocessa},
  {"pvsfreeze", sizeof(PVSFREEZE),0, "f", "fkk", (SUBR) pvsfreezeset,
   (SUBR) pvsfreezeprocess, NULL},
  {"pvsmooth", sizeof(PVSMOOTH),0, "f", "fxx", (SUBR) pvsmoothset,
   (SUBR) pvsmoothprocess, NULL},
  {"pvsosc", sizeof(PVSOSC),0, "f", "kkkioopo", (SUBR) pvsoscset,
   (SUBR) pvsoscprocess, NULL},
  {"pvsdiskin", sizeof(pvsdiskin),0, "f", "SkkopP",(SUBR) pvsdiskinset_S,
   (SUBR) pvsdiskinproc, (SUBR) pvsdiskin_destroy},
  {"pvsdiskin.i", sizeof(pvsdiskin),0, "f", "ikkopP",(SUBR) pvsdiskinset,
   (SUBR) pvsdiskinproc, (SUBR) pvsdiskin_destroy},
  {"pvstanal", sizeof(PVST1),0, "f", "kkkkPPoooP",
   (SUBR) pvstanalset1, (SUBR) pvstanal1, NULL},
  {"pvstanal", sizeof(PVST),0, "FFFFFFFFFFFFFFFF", "kkkkPPoooP",
   (SUBR) pvstanalset, (SUBR) pvstanal, NULL},
  {"pvswarp", sizeof(PVSWARP),0, "f", "fkkOPPO",
   (SUBR) pvswarpset, (SUBR) pvswarp},
  {"pvsenvftw", sizeof(PVSENVW),0, "k", "fkPPO",
   (SUBR) pvsenvwset, (SUBR) pvsenvw},
  {"pvsgain", sizeof(PVSGAIN), 0,  "f", "fk",
   (SUBR) pvsgainset, (SUBR) pvsgain, NULL},
  {"pvs2tab", sizeof(PVS2TAB_T), 0, "k", "k[]f",
   (SUBR) pvs2tab_init, (SUBR) pvs2tab, NULL},
  {"pvs2tab", sizeof(PVS2TABSPLIT_T), 0, "k", "k[]k[]f",
   (SUBR) pvs2tabsplit_init, (SUBR) pvs2tabsplit, NULL},
  {"tab2pvs", sizeof(TAB2PVS_T), 0, "f", "k[]oop", (SUBR) tab2pvs_init,
   (SUBR) tab2pvs, NULL},
  {"tab2pvs", sizeof(TAB2PVSSPLIT_T), 0, "f", "k[]k[]oop",
   (SUBR) tab2pvssplit_init, (SUBR) tab2pvssplit, NULL},
  {"pvs2array", sizeof(PVS2TAB_T), 0, "k", "k[]f",
   (SUBR) pvs2tab_init, (SUBR) pvs2tab, NULL},
  {"pvs2array", sizeof(PVS2TABSPLIT_T), 0, "k", "k[]k[]f",
   (SUBR) pvs2tabsplit_init, (SUBR) pvs2tabsplit, NULL},
  {"pvsfromarray", sizeof(TAB2PVS_T), 0, "f", "k[]oop",
   (SUBR) tab2pvs_init, (SUBR) tab2pvs, NULL},
  {"pvsfromarray", sizeof(TAB2PVSSPLIT_T), 0, "f", "k[]k[]oop",
   (SUBR) tab2pvssplit_init, (SUBR) tab2pvssplit, NULL}
};

int32_t pvsbasic_init_(CSOUND *csound)
{
  return csound->AppendOpcodes(csound, &(localops[0]),
                               (int32_t) (sizeof(localops) / sizeof(OENTRY)));
}
