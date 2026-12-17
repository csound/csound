/*  pvscent.c:
    Calculation of spectral centroid as Beauchamp

    Copyright (c) John ffitch, 2005
    Copyright (c) Alan OCinneide, 2005
    Copyright (c) V Lazzarini, 2012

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

#include "pvs_ops.h"
#include "pstream.h"

typedef struct {
  OPDS    h;
  cs_float   *ans;
  PVSDAT  *fin;
  uint32  lastframe;
  cs_float   old;
} PVSCENT;

static int32_t pvscentset(CSOUND *csound, PVSCENT *p)
{
    *p->ans = FL(0.0);
    p->lastframe = 0;
    p->old = FL(0.0);
    if (UNLIKELY(!((p->fin->format==PVS_AMP_FREQ) ||
                   (p->fin->format==PVS_AMP_PHASE))))
      return csound->InitError(csound,
                               "%s\n", Str("pvscent: format must be amp-phase"
                                   " or amp-freq.\n"));
    return OK;
}

static int32_t pvscent(CSOUND *csound, PVSCENT *p)
{
    int32 i,N = p->fin->N;
    cs_float c = FL(0.0);
    cs_float d = FL(0.0);
    cs_float j, binsize = CS_ESR/(cs_float)N;
    if (p->fin->sliding) {
      int32_t NB = p->fin->NB;
      CMPLX *fin = (CMPLX*) p->fin->frame.auxp +
        p->h.insdshead->ksmps_offset*NB;
      for (i=0, j=FL(0.0); i<NB; i++, j += binsize) {
        c += fin[i].re*j;
        d += fin[i].re;
      }
      *p->ans = (d==FL(0.0) ? FL(0.0) : c/d);
    }
    else {
      cs_float32 *fin = (cs_float32 *) p->fin->frame.auxp;
      /* Reinitializing a producer can restart its frame counter. */
      if (p->lastframe != p->fin->framecount) {
        for (i=0,j=FL(0.0); i<N+2; i+=2, j += binsize) {
          c += fin[i]*j;         /* This ignores phase */
          d += fin[i];
        }
        p->lastframe = p->fin->framecount;
        p->old = (d==FL(0.0) ? FL(0.0) : c/d);
      }
      *p->ans = p->old;
    }


    return OK;
}

static int32_t pvsscent(CSOUND *csound, PVSCENT *p)
{
    cs_float *a = p->ans;
    if (p->fin->sliding) {
      uint32_t offset = p->h.insdshead->ksmps_offset;
      uint32_t early  = p->h.insdshead->ksmps_no_end;
      uint32_t n, nsmps = CS_KSMPS;
      int32 i,N = p->fin->N;

      cs_float j, binsize = CS_ESR/(cs_float)N;
      int32_t NB = p->fin->NB;
      if (UNLIKELY(offset)) memset(a, '\0', offset*sizeof(cs_float));
      if (UNLIKELY(early)) {
        nsmps -= early;
        memset(&a[nsmps], '\0', early*sizeof(cs_float));
      }
      for (n=offset; n<nsmps; n++) {
        CMPLX *fin = (CMPLX*) p->fin->frame.auxp + n*NB;
        cs_float c = FL(0.0), d = FL(0.0);
        for (i=0,j=FL(0.0); i<NB; i++, j += binsize) {
          c += j*fin[i].re;         /* This ignores phase */
          d += fin[i].re;
        }
        a[n] = (d==FL(0.0) ? FL(0.0) : c/d);
      }
    }
    else {
      uint32_t offset = p->h.insdshead->ksmps_offset;
      uint32_t early  = p->h.insdshead->ksmps_no_end;
      uint32_t n, nsmps = CS_KSMPS;
      cs_float old = p->old;
      int32 i,N = p->fin->N;
      cs_float c = FL(0.0);
      cs_float d = FL(0.0);
      cs_float j, binsize = CS_ESR/(cs_float)N;
      cs_float32 *fin = (cs_float32 *) p->fin->frame.auxp;
      if (UNLIKELY(offset)) memset(a, '\0', offset*sizeof(cs_float));
      if (UNLIKELY(early)) {
        nsmps -= early;
        memset(&a[nsmps], '\0', early*sizeof(cs_float));
      }
      if (p->lastframe != p->fin->framecount) {
        for (i=0,j=FL(0.0); i<N+2; i+=2, j += binsize) {
          c += fin[i]*j;         /* This ignores phase */
          d += fin[i];
        }
        old = (d==FL(0.0) ? FL(0.0) : c/d);
        p->lastframe = p->fin->framecount;
      }
      for (n=offset; n<nsmps; n++) a[n] = old;
      p->old = old;
    }
    return OK;
}

static int32_t pvsbandw(CSOUND *csound, PVSCENT *p)
{
    int32 i,N = p->fin->N;
    cs_float c = FL(0.0);
    cs_float d = FL(0.0);
    cs_float j, binsize = CS_ESR/(cs_float)N;
    if (p->fin->sliding) {
      int32_t NB = p->fin->NB;
      CMPLX *fin = (CMPLX*) p->fin->frame.auxp +
        p->h.insdshead->ksmps_offset*NB;
      cs_float cd;
      for (i=0, j=FL(0.0); i<NB; i++, j += binsize) {
        c += fin[i].re*j;
        d += fin[i].re;
      }
      cd = (d==FL(0.0) ? FL(0.0) : c/d);
      c = FL(0.0);
      for (i=0,j=FL(0.0); i<NB; i++, j += binsize) {
        c += fin[i].re*(j - cd)*(j - cd);
      }
      *p->ans = (d==FL(0.0) ? FL(0.0) : SQRT(c/d));
    }
    else {
      cs_float32 *fin = (cs_float32 *) p->fin->frame.auxp;
      if (p->lastframe != p->fin->framecount) {
        // compute centroid
        cs_float cd;
        for (i=0,j=FL(0.0); i<N+2; i+=2, j += binsize) {
          c += fin[i]*j;         /* This ignores phase */
          d += fin[i];
        }
        cd = (d==FL(0.0) ? FL(0.0) : c/d);
        c = FL(0.0);
        for (i=0,j=FL(0.0); i<N+2; i+=2, j += binsize) {
          c += fin[i]*(j - cd)*(j - cd);
        }
        p->lastframe = p->fin->framecount;
        p->old = (d==FL(0.0) ? FL(0.0) : SQRT(c/d));
      }
      *p->ans = p->old;
    }
    return OK;
}

typedef struct _cent {
  OPDS    h;
  cs_float   *ans;
  cs_float  *asig, *ktrig, *ifftsize;
  uint32_t fsize, count;
  cs_float old;
  void *setup;
  AUXCH frame, windowed, win;
} CENT;

static int32_t cent_i(CSOUND *csound, CENT *p)
{
    cs_float requested = *p->ifftsize;
    uint32_t i;
    cs_float *win;
    if (UNLIKELY(!(requested >= FL(2.0) && requested <= (1U << 30))))
      return csound->InitError(csound, "%s\n", Str("centroid: FFT size out of range"));
    p->count = 0;
    p->fsize = 2;
    while (p->fsize < requested) p->fsize <<= 1;
    if (p->fsize != requested)
      csound->Warning(csound,
                      Str("centroid requested fftsize = %.0f, actual = %d\n"),
                      requested, p->fsize);
    if (UNLIKELY((size_t)p->fsize > SIZE_MAX / sizeof(cs_float)))
      return csound->InitError(csound, "%s\n", Str("centroid: FFT size out of range"));
    if (p->frame.auxp == NULL || p->frame.size < p->fsize*sizeof(cs_float))
      csound->AuxAlloc(csound, p->fsize*sizeof(cs_float), &p->frame);
    if (p->windowed.auxp == NULL || p->windowed.size < p->fsize*sizeof(cs_float))
      csound->AuxAlloc(csound, p->fsize*sizeof(cs_float), &p->windowed);
    if (p->win.auxp == NULL || p->win.size < p->fsize*sizeof(cs_float))
      csound->AuxAlloc(csound, p->fsize*sizeof(cs_float), &p->win);
    /* Rebuild even when a smaller transform reuses the allocation. */
    win = (cs_float *) p->win.auxp;
    for (i=0; i < p->fsize; i++)
      win[i] = 0.5 - 0.5*cos(i*TWOPI/p->fsize);
    p->old = 0;
    memset(p->frame.auxp, 0, p->fsize*sizeof(cs_float));
    memset(p->windowed.auxp, 0, p->fsize*sizeof(cs_float));
    p->setup = csound->RealFFTSetup(csound,p->fsize,FFT_FWD);
    return OK;
}




static int32_t cent_k(CSOUND *csound, CENT *p)
{
    uint32_t n = p->count, k;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t i, nsmps = CS_KSMPS;
    cs_float *frame = (cs_float *) p->frame.auxp, *asig = p->asig;

    uint32_t fsize = (uint32_t)p->fsize;
    if (UNLIKELY(early)) nsmps -= early;
    for (i=offset; i < nsmps; i++){
      frame[n] = asig[i];
      if (n == fsize-1) {
        n=0;
      }
      else n++;
    }

    if (*p->ktrig) {
      cs_float c = FL(0.0);
      cs_float d = FL(0.0);
      cs_float *windowed = (cs_float *) p->windowed.auxp;
      cs_float *win = (cs_float *) p->win.auxp;
      cs_float mag, cf, binsize = CS_ESR/(cs_float)fsize;
      for (i=0,k=n; i < fsize; i++){
        windowed[i] = frame[k]*win[i];
        if (k == fsize-1) k=0;
        else k++;
      }
      csound->RealFFT(csound, p->setup, windowed);
      /* Real FFT packing stores DC and Nyquist separately. */
      d = fabs(windowed[0])/fsize;
      mag = fabs(windowed[1])/fsize;
      c = mag * (FL(0.5)*CS_ESR);
      d += mag;
      cf = binsize;
      for (i=2; i < fsize; i+=2, cf += binsize) {
        windowed[i] /= fsize;
        windowed[i+1] /= fsize;
        mag = hypot(windowed[i], windowed[i+1]);
        c += mag*cf;
        d += mag;
      }
      p->old = *p->ans = (d==FL(0.0) ? FL(0.0) : c/d);
    } else *p->ans = p->old;
    p->count = n;
    return OK;
}




/* PVSPITCH opcode by Ala OCinneide */

typedef struct _pvspitch
{
  /* OPDS data structure */
  OPDS    h;

  /* Output */
  cs_float   *kfreq;
  cs_float   *kamp;

  /* Inputs */
  PVSDAT  *fin;
  cs_float   *ithreshold;

  /* Internal arrays */
  AUXCH peakfreq;
  AUXCH inharmonic;

  uint32 lastframe;

} PVSPITCH;


#if !defined(FALSE)
#define FALSE (0)
#endif
#if !defined(TRUE)
#define TRUE (!FALSE)
#endif

#define RoundNum(Number)  (int32_t)CS_FLOAT2LRND(Number)

/* Should one use remainder or drem ?? */
#define Remainder(Numerator, Denominator)               \
  Numerator/Denominator - (int32_t) (Numerator/Denominator)


static int32_t pvspitch_init(CSOUND *csound, PVSPITCH *p)
{
    /* Initialise frame count to zero. */
    uint32_t size;
    p->lastframe = 0;

    if (UNLIKELY(p->fin->sliding))
      return csound->InitError(csound, "%s\n", Str("SDFT case not implemented yet"));
    size = sizeof(cs_float)*(p->fin->N+2);
    if (p->peakfreq.auxp == NULL || p->peakfreq.size < size)
      csound->AuxAlloc(csound, size, &p->peakfreq);
    if (p->inharmonic.auxp == NULL || p->inharmonic.size < size)
      csound->AuxAlloc(csound, size, &p->inharmonic);
    if (UNLIKELY(p->fin->format!=PVS_AMP_FREQ)) {
      return csound->InitError(csound,
                               "%s\n", Str("PV Frames must be in AMP_FREQ format!\n"));
    }

    return OK;
}

static int32_t pvspitch_process(CSOUND *csound, PVSPITCH *p)
{
    /* Initialised inputs */
    cs_float32 *Frame            = (cs_float32 *) p->fin->frame.auxp;
    cs_float *PeakFreq         = (cs_float *) p->peakfreq.auxp;
    cs_float *inharmonic       = (cs_float *) p->inharmonic.auxp;
    cs_float Threshold         = (cs_float) *p->ithreshold;
    int32_t fftsize             = (int32_t) p->fin->N;
    int32_t numBins             = fftsize/2 + 1;

    cs_float f0Cand, Frac, Freq = FL(0.0);
    int32_t i, j,  P1, P2, maxPartial;
    cs_float lowHearThreshold  = FL(20.0);
    cs_float Amp               = FL(0.0);
    int32_t Partial             = 0;
    int32_t     numPeaks        = 0;
    int32_t maxAdj              = 3;
    int32_t Adj                 = FALSE;
    int32_t PrevNotAdj          = FALSE;

    /* Un-normalise the threshold value */
    Threshold *= csound->Get0dBFS(csound);

    /* If a new frame is ready... */
    if (p->lastframe < p->fin->framecount) {
      /* Finds the peaks in the frame. */
      for (i=1; i<(numBins-1) && numPeaks<numBins/2; i++) {
        /* A peak is defined as being above the threshold and */
        /* greater than both its neighbours... */
        if (Frame[2*i] > Threshold &&
            Frame[2*i] > Frame[2*(i-1)] &&
            Frame[2*i] > Frame[2*(i+1)]) {
          PeakFreq[numPeaks]=Frame[2*i+1];
          numPeaks++;
          i++; /* Impossible to have two peaks in a row, skip over the next. */
        }

        Amp += Frame[2*i];
      }

      Amp += Frame[0];
      Amp += Frame[2*numBins];
      Amp *= FL(0.5);

      if (UNLIKELY(numPeaks==0)) {
        /* If no peaks found return 0. */
        Partial = 0;
      }
      else {
        /* Threshold of hearing is 20 Hz, so no need to look beyond
           there for the fundamental. */
        maxPartial = (int32_t) (PeakFreq[0]/lowHearThreshold);

        /* Calculates the inharmonicity for each fundamental candidate */
        for (i=0; i<maxPartial && i < numBins/2; i++) {
          inharmonic[i] = FL(0.0);
          f0Cand = PeakFreq[0]/(i+1);

          for (j=1; j<numPeaks; j++) {
            Frac = Remainder(PeakFreq[j], f0Cand);
            if (Frac > FL(0.5)) Frac = FL(1.0) - Frac;
            Frac /= PeakFreq[j];

            inharmonic[i]+=Frac;
          }

          /* Test for the adjacency of partials... */
          for (j=0; j<numPeaks-1; j++) {
            P1 = RoundNum(PeakFreq[j]/f0Cand);
            P2 = RoundNum(PeakFreq[j+1]/f0Cand);

            if (P2-P1<maxAdj && P2-P1!=0) {
              Adj = TRUE;
              break;
            }
            else Adj = FALSE;
          }

          /* Search for the fundamental with the least inharmonicity */
          if (i==0 ||
              (i>0 && inharmonic[i]<inharmonic[Partial-1]) ||
              (i>0 && PrevNotAdj && Adj)) {
            /* The best candidate so far... */
            if (Adj) {
              Partial = i+1;
              PrevNotAdj = FALSE;
            }
            else if (i==0) {
              Partial = i+1;
              PrevNotAdj = TRUE;
            }
            else PrevNotAdj = TRUE;

          }
        }
      }

      /* Output the appropriate frequency values. */
      if (LIKELY(Partial!=0)) {
        f0Cand = PeakFreq[0]/Partial;
        /* Average frequency between partials */
        for (i=0; i<numPeaks; i++) {
          //f0Cand cannot be zero unless PeakFreq is zero which cannot be
          Freq += PeakFreq[i] / RoundNum(PeakFreq[i]/f0Cand);
        }
        Freq /= numPeaks;
        *p->kfreq = Freq;
      }
      else {
        *p->kfreq = FL(0.0);
      }

      *p->kamp  = Amp;

      /* Update the frame count */
      p->lastframe = p->fin->framecount;
    }

    return OK;
}

static OENTRY localops[] = {
  { "pvscent", sizeof(PVSCENT), 0,  "k", "f",
                             (SUBR)pvscentset, (SUBR)pvscent },
  { "pvsbandwidth", sizeof(PVSCENT), 0,  "k", "f",
                             (SUBR)pvscentset, (SUBR)pvsbandw },
  { "pvscent", sizeof(PVSCENT), 0,  "a", "f",
                             (SUBR)pvscentset, (SUBR)pvsscent },
  { "centroid", sizeof(CENT), 0,  "k", "aki", (SUBR)cent_i, (SUBR)cent_k, NULL},
  { "pvspitch", sizeof(PVSPITCH), 0,  "kk", "fk",
                            (SUBR)pvspitch_init, (SUBR)pvspitch_process, NULL}
};

int32_t pvscent_init_(CSOUND *csound)
{
  return csound->AppendOpcodes(csound, &(localops[0]),
                               (int32_t
                                ) (sizeof(localops) / sizeof(OENTRY)));
}
