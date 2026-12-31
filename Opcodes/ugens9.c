/*
  ugens9.c:

  Copyright (C) 1996 Greg Sullivan, 2004 ma++ ingalls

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

#include "stdopcod.h"   /*                                      UGENS9.C        */
#include <math.h>
#include "convolve.h"
#include "ugens9.h"
#include "soundio.h"
#include <inttypes.h>

static int32_t cvset_(CSOUND *csound, CONVOLVE *p, int32_t stringname)
{
  char     *cvfilnam, *allocatedName = NULL;
  MEMFIL   *mfp;
  cs_float    *fltp;
  CVSTRUCT *cvh;
  uint64_t      siz;
  int32     Hlenpadded = 1, obufsiz, Hlen;
  uint32_t  nchanls;
  uint32_t  nsmps = CS_KSMPS;
  
  if (UNLIKELY(csound->GetDebug(csound) & DEBUG_OPCODES))
    csound->Message(csound, CONVOLVE_VERSION_STRING);

  if (stringname==0){
    if (IsStringCode(*p->ifilno))
      cvfilnam = csound->GetArgString(csound, *p->ifilno);
    else cvfilnam = allocatedName =
      csound->StringArg2Name(csound, NULL, p->ifilno, "convolve.", 0);
  }
  else cvfilnam = ((STRINGDAT *)p->ifilno)->data;

  if (UNLIKELY(cvfilnam == NULL))
    return csound->InitError(csound, "%s\n", Str("convolve: missing file name"));
  if ((mfp = p->mfp) == NULL || strcmp(mfp->filename, cvfilnam) != 0) {
    /* if file not already readin */
    if (UNLIKELY((mfp = csound->LoadMemoryFile(csound, cvfilnam,
                                               CSFTYPE_CVANAL,NULL))
                 == NULL)) {
      int32_t status = csound->InitError(csound,
                                         Str("CONVOLVE cannot load %s\n"), cvfilnam);
      if (allocatedName != NULL)
        csound->Free(csound, allocatedName);
      return status;
    }
  }
  if (allocatedName != NULL)
    csound->Free(csound, allocatedName);
  p->mfp = mfp;
  cvfilnam = mfp->filename;
  if (UNLIKELY(mfp->length < (int32_t) sizeof(CVSTRUCT)))
    return csound->InitError(csound, "%s\n", Str("convolve: truncated file header"));
  cvh = (CVSTRUCT *)mfp->beginp;
  if (UNLIKELY(cvh->magic != CVMAGIC)) {
    return csound->InitError(csound,
                             Str("%s not a CONVOLVE file (magic %"PRIi32")\n"),
                             cvfilnam, cvh->magic);
  }

  if (UNLIKELY(cvh->headBsize < (int32_t) sizeof(CVSTRUCT) ||
               cvh->headBsize > mfp->length ||
               cvh->headBsize % sizeof(cs_float) != 0 ||
               cvh->src_chnls < 1 ||
               (cvh->channel != ALLCHNLS &&
                (cvh->channel < 1 || cvh->channel > cvh->src_chnls)) ||
               cvh->Format != CVRECT))
    return csound->InitError(csound, "%s\n", Str("convolve: invalid file header"));

  nchanls = (cvh->channel == ALLCHNLS ? cvh->src_chnls : 1);

  if (*p->channel == FL(0.0)) {
    if (LIKELY(p->OUTOCOUNT == nchanls))
      p->nchanls = nchanls;
    else {
      return csound->InitError(csound,
                               "%s\n", Str("CONVOLVE: output channels not equal "
                                         "to number of channels in source"));
    }
  }
  else {
    if (*p->channel >= FL(1.0) && *p->channel <= nchanls) {
      if (UNLIKELY(p->OUTOCOUNT != 1)) {
        return csound->InitError(csound,
                                 "%s\n", Str("CONVOLVE: output channels not equal "
                                           "to number of channels in source"));
      }
      else
        p->nchanls = 1;
    }
    else {
      return csound->InitError(csound,
                               "%s\n", Str("CONVOLVE: channel number greater than "
                                         "number of channels in source"));
    }
  }
  Hlen = p->Hlen = cvh->Hlen;
  if (UNLIKELY(Hlen < 1 || Hlen > (1 << 29)))
    return csound->InitError(csound, "%s\n", Str("convolve: invalid impulse length"));
  while (Hlenpadded < 2*Hlen-1)
    Hlenpadded <<= 1;
  /* Use the loaded size: text files can come from a different cs_float build. */
  siz = ((uint64_t) Hlenpadded + 2) * nchanls * sizeof(cs_float);
  if (UNLIKELY(siz > (uint64_t) (mfp->length - cvh->headBsize)))
    return csound->InitError(csound, "%s\n", Str("convolve: truncated spectrum data"));
  p->Hlenpadded = Hlenpadded;
  p->H = (cs_float *) ((char *)cvh+cvh->headBsize);
  if ((p->nchanls == 1) && (*p->channel > 0))
    p->H += (size_t)(Hlenpadded + 2) * (int32_t)(*p->channel - 1);

  if (UNLIKELY(cvh->samplingRate != CS_ESR)) {
    /* & chk the data */
    csound->Warning(csound, Str("%s's srate = %8.0f, orch's srate = %8.0f\n"),
                    cvfilnam, cvh->samplingRate, CS_ESR);
  }
  if (UNLIKELY(cvh->dataFormat != CVMYFLT)) {
    return csound->InitError(csound,
                             Str("unsupported CONVOLVE data "
                                 "format %"PRIi32" in %s\n"),
                             cvh->dataFormat, cvfilnam);
  }

  /* Round up in samples without losing precision for long impulses. */
  int64_t outputSize = Hlen >= (int32_t)nsmps ?
    ((int64_t)Hlen + nsmps - 1) / nsmps * nsmps :
    ((int64_t)nsmps + Hlen - 1) / Hlen * Hlen;
  if (UNLIKELY(outputSize > INT32_MAX))
    return csound->InitError(csound, "%s\n", Str("convolve: output buffer is too large"));
  obufsiz = (int32_t)outputSize;
  siz = (uint64_t)Hlenpadded + 2 + nsmps +
    (uint64_t)p->nchanls * ((uint64_t)Hlen - 1 + obufsiz) +
    (p->nchanls > 1 ? (uint64_t)Hlenpadded + 2 : 0);
  if (UNLIKELY(siz > SIZE_MAX / sizeof(cs_float)))
    return csound->InitError(csound, "%s\n", Str("convolve: buffer size is too large"));
  if (p->auxch.auxp == NULL || p->auxch.size < siz * sizeof(cs_float))
    csound->AuxAlloc(csound, siz * sizeof(cs_float), &p->auxch);
  else
    memset(p->auxch.auxp, 0, siz * sizeof(cs_float));
  /* Rebuild the layout even when reinitialization reuses a larger allocation. */
  fltp = (cs_float *)p->auxch.auxp;
  p->fftbuf = fltp; fltp += Hlenpadded + 2;
  p->olap = fltp; fltp += (size_t)p->nchanls * (Hlen - 1);
  p->outbuf = fltp; fltp += (size_t)p->nchanls * obufsiz;
  p->input = fltp; fltp += nsmps;
  p->X = fltp;
  p->obufsiz = obufsiz;
  p->outcnt = obufsiz;
  p->incount = 0;
  p->obufend = p->outbuf + obufsiz - 1;
  p->outhead = p->outail = p->outbuf;
  p->fwdsetup = csound->RealFFTSetup(csound, Hlenpadded, FFT_FWD);
  p->invsetup = csound->RealFFTSetup(csound, Hlenpadded, FFT_INV);
  return OK;
}

static int32_t cvset(CSOUND *csound, CONVOLVE *p){
  return cvset_(csound,p,0);

}

static int32_t cvset_S(CSOUND *csound, CONVOLVE *p){
  return cvset_(csound,p,1);

}
/* Write from a circular buffer into a linear output buffer without
   clearing data
   UPDATES SOURCE & DESTINATION POINTERS TO REFLECT NEW POSITIONS */
static void writeFromCircBuf(
                             cs_float   **sce,
                             cs_float   **dst,              /* Circular source and linear destination */
                             cs_float   *sceStart,
                             const cs_float   *sceEnd,            /* Address of start & end of source buffer */
                             int32    numToDo)            /* How many points to write (<= circBufSize) */
{
  cs_float   *srcindex = *sce;
  cs_float   *dstindex = *dst;
  int32_t    breakPoint;     /* how many points to add before having to wrap */

  breakPoint = (int32_t) (sceEnd - srcindex + 1);
  if (numToDo >= breakPoint) { /*  we will do 2 in 1st loop, rest in 2nd. */
    numToDo -= breakPoint;
    for (; breakPoint > 0; --breakPoint) {
      *dstindex++ = *srcindex++;
    }
    srcindex = sceStart;
  }
  for (; numToDo > 0; --numToDo) {
    *dstindex++ = *srcindex++;
  }
  *sce = srcindex;
  *dst = dstindex;
  return;
}

static int32_t convolve(CSOUND *csound, CONVOLVE *p)
{
  int32_t    nsmpso=CS_KSMPS,nsmpsi=CS_KSMPS,outcnt_sav;
  int32_t    nchm1 = p->nchanls - 1,chn;
  int32  i,j;
  cs_float  *ar[4];
  cs_float  *ai = p->ain;
  cs_float  *fftbufind;
  int32  outcnt = p->outcnt;
  int32  incount=p->incount;
  int32  Hlen = p->Hlen;
  int32  Hlenm1 = Hlen - 1;
  int32  obufsiz = p->obufsiz;
  cs_float  *outhead = p->outhead;
  cs_float  *outail = p->outail;
  cs_float  *olap;
  cs_float  *X;
  int32  Hlenpadded = p->Hlenpadded;
  cs_float  scaleFac;
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  uint32_t nn = 0, nsmpso_sav;
  uint32_t end = CS_KSMPS - early;

  scaleFac = csound->GetInverseRealFFTScale(csound, (int32_t) Hlenpadded);
  ar[0] = p->ar1;
  ar[1] = p->ar2;
  ar[2] = p->ar3;
  ar[3] = p->ar4;

  if (UNLIKELY(p->auxch.auxp==NULL)) goto err1;
  /* Output may reuse input while previously buffered output is drained. */
  for (chn = 0; chn < p->nchanls; chn++) {
    if (ar[chn] == ai) {
      memcpy(p->input, ai, CS_KSMPS * sizeof(cs_float));
      ai = p->input;
      break;
    }
  }
  /* First dump as much pre-existing audio in output buffer as possible */
  if (outcnt > 0) {
    if (outcnt <= (int32_t)CS_KSMPS)
      i = outcnt;
    else
      i = CS_KSMPS;
    nsmpso -= i; outcnt -= i;
    for (chn = nchm1;chn >= 0;chn--) {
      outhead = p->outhead + (size_t)chn*obufsiz;
      writeFromCircBuf(&outhead,&ar[chn],p->outbuf+(size_t)chn*obufsiz,
                       p->obufend+(size_t)chn*obufsiz,i);
    }
    p->outhead = outhead;
  }
  while (nsmpsi > 0) {
    /* Read input audio and place into work buffer. */

    fftbufind = p->fftbuf + incount;
    if ((incount + nsmpsi) <= Hlen)
      i = nsmpsi;
    else
      i = Hlen - incount;
    nsmpsi -= i;
    incount += i;
    for (; i>0; nn++, i--) {
      if (nn < offset || nn >= end)
        *fftbufind++ = FL(0.0);
      else
        *fftbufind++ = scaleFac * ai[nn];
    }
    if (incount == Hlen) {
      /* We have enough audio for a convolution. */
      incount = 0;
      /* FFT the input (to create X) */
      /*csound->Message(csound, "CONVOLVE: ABOUT TO FFT\n"); */
      csound->RealFFT(csound, p->fwdsetup, p->fftbuf);
      p->fftbuf[Hlenpadded] = p->fftbuf[1];
      p->fftbuf[1] = p->fftbuf[Hlenpadded + 1L] = FL(0.0);
      /* save the result if multi-channel */
      if (nchm1) {
        fftbufind = p->fftbuf;
        X = p->X;
        for (i = Hlenpadded + 2;i > 0;i--)
          *X++ = *fftbufind++;
      }
      nsmpso_sav = nsmpso;
      outcnt_sav = outcnt;
      for (chn = nchm1;chn >= 0;chn--) {
        outhead = p->outhead + (size_t)chn*obufsiz;
        outail = p->outail + (size_t)chn*obufsiz;
        olap = p->olap + (size_t)chn*Hlenm1;
        if (chn < nchm1) {
          fftbufind = p->fftbuf;
          X = p->X;
          for (i = Hlenpadded + 2;i> 0;i--)
            *fftbufind++ = *X++;
        }
        /*csound->Message(csound, "CONVOLVE: ABOUT TO MULTIPLY\n");  */
        /* Multiply H * X, point for point */

        {
          cs_float *a, *b, re, im;
          int32_t   i;
          a = (cs_float*) p->H + (size_t)chn * (Hlenpadded + 2);
          b = (cs_float*) p->fftbuf;
          for (i = 0; i <= (int32_t) Hlenpadded; i += 2) {
            re = a[i + 0] * b[i + 0] - a[i + 1] * b[i + 1];
            im = a[i + 0] * b[i + 1] + a[i + 1] * b[i + 0];
            b[i + 0] = re;
            b[i + 1] = im;
          }
        }

        /*csound->Message(csound, "CONVOLVE: ABOUT TO IFFT\n"); */
        /* Perform inverse FFT on X */

        p->fftbuf[1] = p->fftbuf[Hlenpadded];
        p->fftbuf[Hlenpadded] = p->fftbuf[Hlenpadded + 1L] = FL(0.0);
        csound->RealFFT(csound, p->invsetup, p->fftbuf);

        /* Take the first Hlen output samples and output them to
           either the real audio output buffer or the local circular
           buffer */
        nsmpso = nsmpso_sav;
        outcnt = outcnt_sav;
        fftbufind = p->fftbuf;
        if ( (nsmpso > 0)&&(outcnt == 0) ) {
          /*    csound->Message(csound, "Outputting to audio buffer proper\n");*/
          /* space left in output buffer, and nothing currently in circular
             buffer, so write as much as possible to output buffer first */
          if (nsmpso >= Hlenm1) {
            nsmpso -= Hlenm1;
            for (i=Hlenm1;i > 0;--i)
              *ar[chn]++ = *fftbufind++ + *olap++;
            if (nsmpso > 0) {
              *ar[chn]++ = *fftbufind++;
              --nsmpso;
            }
          }
          else {
            for (;nsmpso > 0;--nsmpso)
              *ar[chn]++ = *fftbufind++ + *olap++;
          }
        }
        /* Any remaining output must go into circular buffer */
        /*csound->Message(csound, "Outputting to circ. buffer\n");*/
        i = (int32_t) (Hlen - (fftbufind - p->fftbuf));
        outcnt += i;
        if (i > 0) {
          i--; /* do first Hlen -1 samples with overlap */
          j = (int32_t) (p->obufend+(size_t)chn*obufsiz - outail + 1);
          if (i >= j) {
            i -= j;
            for (;j > 0;--j)
              *outail++ = *fftbufind++ + *olap++;
            outail = p->outbuf+(size_t)chn*obufsiz;
          }
          for (;i > 0;--i)
            *outail++ = *fftbufind++ + *olap++;
          /*  just need to do sample at Hlen now */
          *outail++ = *fftbufind++;
          if (outail > p->obufend+(size_t)chn*obufsiz)
            outail = p->outbuf+(size_t)chn*obufsiz;
        }

        /*  Pad the rest to zero, and save first remaining (Hlen - 1) to overlap
            buffer */
        olap = p->olap+(size_t)chn*Hlenm1;
        for (i = Hlenm1;i > 0;--i) {
          *olap++ = *fftbufind;
          *fftbufind++ = FL(0.0);
        }
        //olap = p->olap+chn*Hlenm1;
        /* Now pad the rest to zero as well. In theory, this shouldn't be
           necessary, however it's conceivable that rounding errors may
           creep in, and these cells won't be exactly zero. So, let's
           make absolutely sure */
        for (i = Hlenpadded - (Hlen+Hlenm1);i > 0;--i)
          *fftbufind++ = FL(0.0);
      } /* end main for loop */
      p->outhead = outhead;
      p->outail = outail;
    }
  } /* end while */

  for (chn = 0; chn < p->nchanls; chn++) {
    cs_float *output = chn == 0 ? p->ar1 : chn == 1 ? p->ar2 :
      chn == 2 ? p->ar3 : p->ar4;
    if (UNLIKELY(offset))
      memset(output, 0, offset * sizeof(cs_float));
    if (UNLIKELY(early))
      memset(output + end, 0, early * sizeof(cs_float));
  }

  /* update state in p */
  p->incount = incount;
  p->outcnt = outcnt;
  p->outhead = outhead;
  p->outail = outail;
  return OK;
 err1:
  return csound->PerfError(csound, &(p->h),
                           "%s\n", Str("convolve: not initialised"));
}

/* partitioned (low latency) overlap-save convolution.
   we break up the IR into separate blocks, then perform
   an FFT on each partition.  For this reason we ONLY accept
   soundfiles as input, and do all of the traditional 'cvanal'
   processing at i-time.  it would be nice to eventually
   have cvanal create a partitioned format, which in turn would
   allow this opcode to accept .con files.
   -ma++ april 2004 */

static int32_t pconvset_(CSOUND *csound, PCONVOLVE *p, int32_t stringname)
{
  int32_t channel = (*p->channel <= 0 || *p->channel == ALLCHNLS ? ALLCHNLS :
                     *p->channel <= 4 ? (int32_t)*p->channel : 0);
  SNDFILE *infd;
  SFLIB_INFO info = {0};
  void *file;
  cs_float *inbuf = NULL, *IRblock;
  char *sfname, *allocatedName = NULL;
  const char *error;
  int32_t i, j, part;
  cs_double partitionSize;
  size_t spectrumSize, inputSize;

  if (stringname)
    sfname = ((STRINGDAT *)p->ifilno)->data;
  else if (IsStringCode(*p->ifilno))
    sfname = csound->GetArgString(csound, *p->ifilno);
  else
    sfname = allocatedName =
      csound->StringArg2Name(csound, NULL, p->ifilno, "soundin.", 0);

  if (UNLIKELY(sfname == NULL))
    return csound->InitError(csound, "%s\n", Str("pconvolve: missing file name"));
  if (UNLIKELY(channel < 1 && channel != ALLCHNLS)) {
    if (allocatedName != NULL)
      csound->Free(csound, allocatedName);
    return csound->InitError(csound, Str("channel request %d illegal\n"), channel);
  }
  file = csound->FileOpen(csound, &infd, CSFILE_SND_R, sfname, &info,
                          "SFDIR;SSDIR;SADIR", CSFTYPE_UNKNOWN_AUDIO, 0);
  if (allocatedName != NULL)
    csound->Free(csound, allocatedName);
  if (UNLIKELY(file == NULL))
    return csound->InitError(csound, "%s\n",
                             Str("pconvolve: error while opening impulse file"));
  if (UNLIKELY(info.frames <= 0 || info.channels <= 0 || info.samplerate <= 0)) {
    error = Str("pconvolve: impulse file must contain audio frames");
    goto err;
  }
  if (UNLIKELY(channel != ALLCHNLS && channel > info.channels)) {
    error = Str("pconvolve: requested channel is not in the impulse file");
    goto err;
  }
  p->nchanls = channel != ALLCHNLS ? 1 : info.channels;
  if (UNLIKELY(p->nchanls != (int32_t)p->OUTOCOUNT)) {
    error = Str("PCONVOLVE: number of output channels not equal to input channels");
    goto err;
  }
  if (UNLIKELY(info.samplerate != (int32_t)CS_ESR))
    csound->Warning(csound, "%s\n", Str("IR srate != orch's srate"));
  if (csound->GetDebug(csound) & DEBUG_OPCODES)
    csound->Warning(csound, Str("analyzing %ld sample frames (%3.1f secs)\n"),
                     (long)info.frames, (cs_double)info.frames / info.samplerate);

  partitionSize = *p->partitionSize <= 0 ?
    csound->GetOParms(csound)->outbufsamps / csound->GetNchnls(csound) :
    (cs_double)*p->partitionSize;
  /* Leave room for the doubled FFT length and its two extra slots. */
  if (UNLIKELY(!(partitionSize > 0.0 && partitionSize <= (1U << 29)))) {
    error = Str("pconvolve: invalid partition size");
    goto err;
  }
  p->Hlen = 1;
  while (p->Hlen < partitionSize)
    p->Hlen <<= 1;
  p->Hlenpadded = 2 * p->Hlen;
  int64_t partitions = (info.frames - 1) / p->Hlen + 1;
  if (UNLIKELY(partitions > INT32_MAX / p->nchanls)) {
    error = Str("pconvolve: impulse file is too long");
    goto err;
  }
  p->numPartitions = (int32_t)partitions;
  spectrumSize = (size_t)(p->Hlenpadded + 2);
  if (UNLIKELY((size_t)p->nchanls > SIZE_MAX / sizeof(cs_float) / spectrumSize ||
               (size_t)info.channels > SIZE_MAX / sizeof(cs_float) / p->Hlen)) {
    error = Str("pconvolve: buffer size is too large");
    goto err;
  }
  spectrumSize *= p->nchanls;
  inputSize = (size_t)p->Hlen * info.channels;
  if (UNLIKELY((size_t)partitions > SIZE_MAX / sizeof(cs_float) / spectrumSize)) {
    error = Str("pconvolve: buffer size is too large");
    goto err;
  }
  spectrumSize *= (size_t)partitions * sizeof(cs_float);
  inbuf = (cs_float *)csound->Malloc(csound, inputSize * sizeof(cs_float));
  csound->AuxAlloc(csound, spectrumSize, &p->H);
  IRblock = (cs_float *)p->H.auxp;
  p->fwdsetup = csound->RealFFTSetup(csound, p->Hlenpadded, FFT_FWD);
  p->invsetup = csound->RealFFTSetup(csound, p->Hlenpadded, FFT_INV);
  cs_float scaleFac = CS_ONEDDBFS *
    csound->GetInverseRealFFTScale(csound, p->Hlenpadded);
  for (part = 0; part < p->numPartitions; part++) {
    int32_t start = channel != ALLCHNLS ? channel - 1 : 0;
    int64_t nframes = csound->SndfileRead(csound, infd, inbuf, p->Hlen);
    if (UNLIKELY(nframes <= 0)) {
      error = Str("PCONVOLVE: less sound than expected!");
      goto err;
    }
    for (i = 0; i < p->nchanls; i++) {
      /* SndfileRead returns frames; stride by the source channel count. */
      for (j = 0; j < nframes; j++)
        IRblock[j] = inbuf[(size_t)j * info.channels + start + i] * scaleFac;
      csound->RealFFT(csound, p->fwdsetup, IRblock);
      IRblock[p->Hlenpadded] = IRblock[1];
      IRblock[1] = IRblock[p->Hlenpadded + 1] = FL(0.0);
      IRblock += p->Hlenpadded + 2;
    }
  }
  csound->Free(csound, inbuf);
  csound->FileClose(csound, file, CSFILE_CLOSE_SYNC);

  csound->AuxAlloc(csound, (size_t)p->Hlen * sizeof(cs_float), &p->savedInput);
  p->inCount = 0;
  csound->AuxAlloc(csound, (size_t)(p->Hlenpadded + 2) * sizeof(cs_float), &p->workBuf);
  p->workWrite = (cs_float *)p->workBuf.auxp + p->Hlen;
  csound->AuxAlloc(csound, spectrumSize, &p->convBuf);
  p->curPart = 0;
  p->outBufSiz = sizeof(cs_float) * p->nchanls *
    (p->Hlen >= (int32_t)CS_KSMPS ? (size_t)p->Hlenpadded : 2 * (size_t)CS_KSMPS);
  csound->AuxAlloc(csound, p->outBufSiz, &p->output);
  p->outRead = (cs_float *)p->output.auxp;
  /* Preserve the existing buffering latency when a partition exceeds ksmps. */
  if (p->Hlen > (int32_t)CS_KSMPS) {
    p->outCount = p->Hlen + CS_KSMPS;
    p->outWrite = p->outRead + (size_t)p->nchanls * p->outCount;
  }
  else {
    p->outCount = 0;
    p->outWrite = p->outRead;
  }
  return OK;
err:
  if (inbuf != NULL)
    csound->Free(csound, inbuf);
  csound->FileClose(csound, file, CSFILE_CLOSE_SYNC);
  return csound->InitError(csound, "%s\n", error);
}

static int32_t pconvset(CSOUND *csound, PCONVOLVE *p){
  return pconvset_(csound,p,0);
}

static int32_t pconvset_S(CSOUND *csound, PCONVOLVE *p){
  return pconvset_(csound,p,1);
}

static int32_t pconvolve(CSOUND *csound, PCONVOLVE *p)
{
  uint32_t nn, nsmps = CS_KSMPS;
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = nsmps - p->h.insdshead->ksmps_no_end;
  cs_float  *ai = p->ain;
  cs_float  *buf;
  cs_float  *input = (cs_float*) p->savedInput.auxp, *workWrite = p->workWrite;
  cs_float  *a1 = p->ar1, *a2 = p->ar2, *a3 = p->ar3, *a4 = p->ar4;
  int32  i, j, count = p->inCount;
  int32  hlenpaddedplus2 = p->Hlenpadded+2;

  for (nn=0; nn<nsmps; nn++) {
    /* Read input audio and place into buffer. */
    input[count++] = *workWrite++ = (nn<offset||nn>=early? FL(0.0) : ai[nn]);

    /* We have enough audio for a convolution. */
    if (count == p->Hlen) {
      cs_float *dest = (cs_float*) p->convBuf.auxp
        + (size_t)p->curPart * (p->Hlenpadded + 2) * p->nchanls;
      cs_float *h = (cs_float*) p->H.auxp;
      cs_float *workBuf = (cs_float*) p->workBuf.auxp;

      /* FFT the input (to create X) */
      *workWrite = FL(0.0); /* zero out nyquist bin from last fft result
                               - maybe is ignored for input(?) but just in case.. */
      csound->RealFFT(csound, p->fwdsetup, workBuf);
      workBuf[p->Hlenpadded] = workBuf[1];
      workBuf[1] = workBuf[p->Hlenpadded + 1L] = FL(0.0);

      /* for every IR partition convolve and add to previous convolves */
      for (i = 0; i < p->numPartitions*p->nchanls; i++) {
        cs_float *src = workBuf;
        int32_t n;
        for (n = 0; n <= (int32_t) p->Hlenpadded; n += 2) {
          dest[n + 0] += (h[n + 0] * src[n + 0]) - (h[n + 1] * src[n + 1]);
          dest[n + 1] += (h[n + 1] * src[n + 0]) + (h[n + 0] * src[n + 1]);
        }
        h += n; dest += n;
        if (UNLIKELY(dest == (cs_float*)p->convBuf.endp))
          dest = (cs_float*)p->convBuf.auxp;
      }

      /* Perform inverse FFT of the ondeck partion block */
      buf = (cs_float*) p->convBuf.auxp
        + (size_t)p->curPart * p->nchanls * hlenpaddedplus2;
      for (i = 0; i < p->nchanls; i++) {
        cs_float *bufp;
        bufp = buf + (size_t)i * hlenpaddedplus2;
        bufp[1] = bufp[p->Hlenpadded];
        bufp[p->Hlenpadded] = bufp[p->Hlenpadded + 1L] = FL(0.0);
        csound->RealFFT(csound, p->invsetup, bufp);
      }
      /* Copy the valid half of each channel and clear this partition. */
      cs_float *outp = p->outWrite;
      for (i = 0; i < p->Hlen; i++) {
        for (j = 0; j < p->nchanls; j++)
          *outp++ = buf[(size_t)j * hlenpaddedplus2 + p->Hlen + i];
        if (outp == (cs_float *)p->output.endp)
          outp = (cs_float *)p->output.auxp;
      }
      p->outWrite = outp;
      memset(buf, 0, (size_t)p->nchanls * hlenpaddedplus2 * sizeof(cs_float));
      p->outCount += p->Hlen;
      if (++p->curPart == p->numPartitions)
        /* advance to the next partition */
        p->curPart = 0;
      /* copy the saved input into the work buffer for next time around */
      memcpy(p->workBuf.auxp, input, p->Hlen * sizeof(cs_float));
      count = 0;
      workWrite = (cs_float *)p->workBuf.auxp + p->Hlen;
    }
  } /* end while */

    /* copy to output if we have enough samples [we always should
       except the first Hlen samples] */
  if (p->outCount >= (int32_t)CS_KSMPS) {
    uint32_t n;
    p->outCount -= CS_KSMPS;
    for (n=0; n < CS_KSMPS; n++) {
      switch (p->nchanls) {
      case 1:
        *a1++ = *p->outRead++;
        break;
      case 2:
        *a1++ = *p->outRead++;
        *a2++ = *p->outRead++;
        break;
      case 3:
        *a1++ = *p->outRead++;
        *a2++ = *p->outRead++;
        *a3++ = *p->outRead++;
        break;
      case 4:
        *a1++ = *p->outRead++;
        *a2++ = *p->outRead++;
        *a3++ = *p->outRead++;
        *a4++ = *p->outRead++;
        break;
      }
      if (p->outRead == p->output.endp)
        p->outRead = p->output.auxp;
    }
  }
  else {
    cs_float *outputs[4] = {p->ar1, p->ar2, p->ar3, p->ar4};
    for (j = 0; j < p->nchanls; j++)
      memset(outputs[j], 0, nsmps * sizeof(cs_float));
  }

  /* Clear inactive output after consuming input, which may share its buffer. */
  cs_float *outputs[4] = {p->ar1, p->ar2, p->ar3, p->ar4};
  for (j = 0; j < p->nchanls; j++) {
    if (UNLIKELY(offset))
      memset(outputs[j], 0, offset * sizeof(cs_float));
    if (UNLIKELY(early < nsmps))
      memset(outputs[j] + early, 0, (nsmps - early) * sizeof(cs_float));
  }

  /* update struct */
  p->inCount = count;
  p->workWrite = workWrite;
  return OK;
}

static OENTRY localops[] =
  {
   { "convolve", sizeof(CONVOLVE),   0, "mmmm", "aSo",
            (SUBR) cvset_S,    (SUBR) convolve   },
   { "convle",   sizeof(CONVOLVE),   0,  "mmmm", "aSo",
            (SUBR) cvset_S,    (SUBR) convolve   },
   { "pconvolve",sizeof(PCONVOLVE),  0,  "mmmm", "aSoo",
      (SUBR) pconvset_S,    (SUBR) pconvolve  },
   { "convolve.i", sizeof(CONVOLVE),   0,  "mmmm", "aio",
            (SUBR) cvset,    (SUBR) convolve   },
   { "convle.i",   sizeof(CONVOLVE),   0,  "mmmm", "aio",
            (SUBR) cvset,    (SUBR) convolve   },
   { "pconvolve.i",sizeof(PCONVOLVE),  0, "mmmm", "aioo",
            (SUBR) pconvset,    (SUBR) pconvolve  }
};


int32_t ugens9_init_(CSOUND *csound)
{
  return csound->AppendOpcodes(csound, &(localops[0]),
                               (int32_t) (sizeof(localops) / sizeof(OENTRY)));
}
