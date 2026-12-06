/*
  pvsanal.c:

  Copyright (C) 2002 Richard Dobson
  (C) 2007 John ffitch/Richard Dobson (SDFT)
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

/* pvsanal.c */
/* functions based on CARL pvoc.c (c) Mark Dolson.
   The CARL software distribution is due to be released under the GNU LPGL.
*/

#include <math.h>
#include "csoundCore.h"
#include "pstream.h"

cs_double  besseli(cs_double x);
static  void    hamming(cs_float *win, int32_t winLen, int32_t even);
static  void    vonhann(cs_float *win, int32_t winLen, int32_t even);

static  void    generate_frame(CSOUND *, PVSANAL *p);
static  void    process_frame(CSOUND *, PVSYNTH *p);

/* generate half-window */

static CS_NOINLINE int32_t PVS_CreateWindow(CSOUND *csound, cs_float *buf,
                                            int32_t type, int32_t winLen)
{
  cs_double  fpos, inc;
  cs_float   *ftable;
  int32_t     i, n, flen, even;

  even = (winLen + 1) & 1;
  switch (type) {
  case 0:   /* Hamming */
    hamming(buf, (winLen >> 1), even);
    return OK;
  case 1:   /* Hanning */
    vonhann(buf, (winLen >> 1), even);
    return OK;
  case 2:   /* Kaiser */
    {
      cs_double  beta = 6.8;
      cs_double  x, flen2, besbeta;
      flen2 = 1.0 / ((cs_double)(winLen >> 1) * (cs_double)(winLen >> 1));
      besbeta = 1.0 / besseli(beta);
      n = winLen >> 1;
      x = (even ? 0.5 : 0.05);
      for (i = 0; i < n; i++, x += 1.0)
        buf[i] = (cs_float)(besseli(beta * sqrt(1.0 - x * x * flen2))
                         * besbeta);
      buf[i] = FL(0.0);
    }
    return OK;
  default:
    if (UNLIKELY(type >= 0))
      return csound->InitError(csound, Str("invalid window type\n"));
  }
  /* use table created with GEN20 */
  flen = csoundGetTable(csound, &ftable, -(type));
  if (UNLIKELY(flen < 0))
    return csound->InitError(csound, Str("ftable for window not found\n"));
  inc = (cs_double)flen / (cs_double)(winLen & (~1));
  fpos = ((cs_double)flen + (cs_double)even * inc) * 0.5;
  n = winLen >> 1;
  /* this assumes that for a window with even size, space for an extra */
  /* sample is allocated */
  for (i = 0; i < n; i++) {
    cs_double  frac, tmp;
    int32_t     pos;
    frac = cs_modf(fpos, &tmp);
    pos = (int32_t) tmp;
    buf[i] = ftable[pos] + ((ftable[pos + 1] - ftable[pos]) * (cs_float) frac);
    fpos += inc;
  }
  buf[n] = (even ? FL(0.0) : ftable[flen]);
  return OK;
}


typedef struct {
  cs_double re, im, re_error, im_error;
} SDFT_SUM;

/* Add the entering or leaving term to the main sum first. This keeps
   the residual when a large term cancels the main sum. */
#define SDFT_ADD(value, error, increment) do {                              \
  const cs_double sd_term = (increment);                                   \
  const cs_double sd_main = (value);                                       \
  const int32_t sd_ordered = fabs(sd_main) >= fabs(sd_term);                \
  const cs_double sd_large = sd_ordered ? sd_main : sd_term;                \
  const cs_double sd_small = sd_ordered ? sd_term : sd_main;                \
  volatile cs_double sd_sum = sd_large + sd_small;                          \
  volatile cs_double sd_applied = sd_sum - sd_large;                         \
  volatile cs_double sd_residual = sd_small - sd_applied;                    \
  volatile cs_double sd_low = sd_residual - (error);                         \
  const int32_t sd_high_first = fabs(sd_sum) >= fabs(sd_low);             \
  const cs_double sd_high = sd_high_first ? sd_sum : sd_low;               \
  const cs_double sd_tail = sd_high_first ? sd_low : sd_sum;               \
  volatile cs_double sd_next = sd_high + sd_tail;                           \
  volatile cs_double sd_back = sd_next - sd_high;                           \
  (error) = sd_back - sd_tail;                                                 \
  (value) = sd_next;                                                          \
} while (0)

/* The half-table also describes the conjugate half of each period. */
#define SDFT_COEFFICIENT(re, im, index) do {                                \
  const int32_t sd_index = (index);                                         \
  if (sd_index < NB) { (re) = c[sd_index]; (im) = s[sd_index]; }            \
  else { (re) = c[N-sd_index]; (im) = -s[N-sd_index]; }                     \
} while (0)

static int32_t pvssanalset(CSOUND *csound, PVSANAL *p)
{
  /* opcode params */
  int32_t N;
  int32_t NB;
  int32_t i;
  int32_t wintype = CS_FLOAT2LRND(*p->wintype);

#ifdef USE_FLOAT
  /* The exclusive bound rounds up in float; every value below it is safe. */
  if (UNLIKELY(!(*p->winsize >= FL(1.0) &&
                 *p->winsize < FL(INT32_MAX - 3))))
#else
  if (UNLIKELY(!(*p->winsize >= FL(1.0) &&
                 *p->winsize <= (INT32_MAX + 0.0) - 3)))
#endif
    return csound->InitError(csound, Str("Invalid window size\n"));
  N = CS_FLOAT2LRND(*p->winsize);
  /* deal with iinit and iformat later on! */

  N = N + N%2;               /* Make N even */
  NB = N/2+1;                 /* Number of bins */
  if (UNLIKELY((size_t)(N+2) > SIZE_MAX / CS_KSMPS / sizeof(cs_float) ||
               (size_t)(NB+4) > SIZE_MAX / sizeof(CMPLX) ||
               (size_t)(2*NB) > SIZE_MAX / sizeof(cs_double)))
    return csound->InitError(csound, Str("pvsanal: window size too large\n"));

  if (UNLIKELY((size_t)NB > SIZE_MAX / sizeof(SDFT_SUM)))
    return csound->InitError(csound, Str("pvsanal: window size too large\n"));
  /* The FFT work buffer is free in sliding mode; reset it on every init. */
  csound->AuxAlloc(csound, (size_t)NB * sizeof(SDFT_SUM), &p->analbuf);

  /* Need space for NB complex numbers for each of ksmps */
  if (p->fsig->frame.auxp==NULL ||
      (size_t)CS_KSMPS*(N+2)*sizeof(cs_float) > p->fsig->frame.size)
    csound->AuxAlloc(csound, (size_t)CS_KSMPS*(N+2)*sizeof(cs_float),
                    &p->fsig->frame);
  else memset(p->fsig->frame.auxp, 0,
              (size_t)CS_KSMPS*(N+2)*sizeof(cs_float));
  /* Space for remembering samples */
  if (p->input.auxp==NULL ||
      (size_t)N*sizeof(cs_float) > p->input.size)
    csound->AuxAlloc(csound, N*sizeof(cs_float),&p->input);
  else memset(p->input.auxp, 0, N*sizeof(cs_float));
  csound->AuxAlloc(csound, NB * sizeof(cs_double), &p->oldInPhase);
  /* Two mirrored bins at each end let every three-term window use the
     same formula, including at DC, Nyquist, and their neighbouring bins. */
  if (p->analwinbuf.auxp==NULL ||
      (size_t)(NB+4)*sizeof(CMPLX) > p->analwinbuf.size)
    csound->AuxAlloc(csound, (size_t)(NB+4)*sizeof(CMPLX), &p->analwinbuf);
  else memset(p->analwinbuf.auxp, 0, (size_t)(NB+4)*sizeof(CMPLX));
  p->inptr = 0;                 /* Pointer in circular buffer */
  p->sliding_nonzero = 0;
  p->fsig->NB = p->Ii = NB;
  p->fsig->wintype = wintype;
  p->fsig->format = PVS_AMP_FREQ;      /* only this, for now */
  p->fsig->N = p->nI  = N;
  p->fsig->winsize = N;
  p->fsig->overlap = 1;
  p->fsig->framecount = 1;
  p->fsig->sliding = 1;
  /* Need space for NB sines and cosines. */
  if (p->trig.auxp==NULL ||
      (size_t)(2*NB)*sizeof(cs_double) > p->trig.size)
    csound->AuxAlloc(csound, (size_t)(2*NB)*sizeof(cs_double), &p->trig);
  {
    cs_double *c = (cs_double *)(p->trig.auxp);
    cs_double *s = c+NB;
    p->cosine = c;
    p->sine = s;
    c[0] = 1.0; s[0] = 0.0;
    /* Compute each rotation directly. Recurring from rounded coefficients
       builds a radius and phase error before analysis even begins. */
    for (i=1; i<NB; i++) {
#ifdef USE_FLOAT
      int32_t index = i > N/4 ? N/2-i : i;
      cs_double angle = (cs_double)TWOPI * index / N;
      c[i] = (i > N/4 ? -COS(angle) : COS(angle));
      s[i] = SIN(angle);
#else
      c[i] = cos(TWOPI * i / N);
      s[i] = sin(TWOPI * i / N);
#endif
    }
#ifdef USE_FLOAT
    if (N % 4 == 0) { c[N/4] = FL(0.0); s[N/4] = FL(1.0); }
#endif
    /* The endpoint coefficients of a real signal stay real. */
    c[NB-1] = -1.0;
    s[NB-1] = 0.0;
    /*       for (i=0; i<NB; i++)  */
    /*         printf("c[%d] = %f   \ts[%d] = %f\n", i, c[i], i, s[i]); */
  }
  return OK;
}

int32_t pvsanalset(CSOUND *csound, PVSANAL *p)
{
  cs_float *analwinhalf,*analwinbase;
  cs_float sum;
  int32_t halfwinsize,buflen;
  int32_t i,nBins,Mf/*,Lf*/;

  /* opcode params */
  uint32_t overlap, N, M;
  int32_t wintype;
  /* deal with iinit and iformat later on! */

  /* Keep integer bounds exact even when cs_double is float. */
  if (UNLIKELY(!(*p->overlap >= FL(0.0) &&
                 *p->overlap <= (INT32_MAX + 0.0))))
    return csound->InitError(csound, Str("pvsanal: invalid hop size\n"));
  if (UNLIKELY(!(*p->wintype >= (INT32_MIN + 0.0) + 1 &&
                 *p->wintype <= (INT32_MAX + 0.0) - 1)))
    return csound->InitError(csound, Str("pvsanal: invalid window type\n"));
  overlap = (uint32_t)*p->overlap;
  if (overlap<CS_KSMPS || overlap<=10) /* 10 is a guess.... */
    return pvssanalset(csound, p);
  if (UNLIKELY(!(*p->fftsize >= FL(0.0) &&
                 *p->fftsize <= (INT32_MAX + 0.0) - 2)))
    return csound->InitError(csound, Str("pvsanal: invalid FFT size\n"));
  if (UNLIKELY(!(*p->winsize >= FL(0.0) &&
                 *p->winsize <= (INT32_MAX + 0.0) - 2)))
    return csound->InitError(csound, Str("pvsanal: invalid window size\n"));
  N = (uint32_t)*p->fftsize;
  M = (uint32_t)*p->winsize;
  wintype = (int32_t)*p->wintype;
  if (UNLIKELY(N <= 32))
    return csound->InitError(csound,
                             Str("pvsanal: fftsize of 32 is too small!\n"));
  /* check N for powof2? CARL fft routines and FFTW are not limited to that */
  N = N  + N%2;       /* Make N even */
  if (UNLIKELY(M < N)) {
    csound->Warning(csound,
                    Str("pvsanal: window size too small for fftsize\n"));
    M = N;
  }
  if (UNLIKELY(overlap > N / 2))
    return csound->InitError(csound,
                             Str("pvsanal: overlap too big for fft size\n"));
  /* The circular input buffer has four windows, with signed indices.
     Its size also bounds the smaller analysis and phase buffers. */
  if (UNLIKELY(M > INT32_MAX / 4 ||
               (size_t)M > SIZE_MAX / 4 / sizeof(cs_float)))
    return csound->InitError(csound, Str("pvsanal: window size too large\n"));
#ifdef OLPC
  if (UNLIKELY(overlap < CS_KSMPS))
    return csound->InitError(csound,
                             Str("pvsanal: overlap must be >= ksmps\n"));
#endif
  halfwinsize = M/2;
  buflen = M*4;
  p->arate = (cs_float32)(CS_ESR / (cs_float) overlap);
  p->fund = (cs_float32)(CS_ESR / (cs_float) N);

  nBins = N/2 + 1;
  /* we can exclude/simplify all sorts of stuff in CARL
   * as we will never do time-scaling with this opcode
   */
  /*Lf =*/ Mf = 1 - M%2;

  csound->AuxAlloc(csound, overlap * sizeof(cs_float), &p->overlapbuf);
  csound->AuxAlloc(csound, (N+2) * sizeof(cs_float), &p->analbuf);
  csound->AuxAlloc(csound, (M+Mf) * sizeof(cs_float), &p->analwinbuf);
  csound->AuxAlloc(csound, nBins * sizeof(cs_float), &p->oldInPhase);
  csound->AuxAlloc(csound, buflen * sizeof(cs_float), &p->input);
  /* the signal itself */
  csound->AuxAlloc(csound, (N+2) * sizeof(cs_float), &p->fsig->frame);

  /* make the analysis window*/
  analwinbase = (cs_float *) (p->analwinbuf.auxp);
  analwinhalf = analwinbase + halfwinsize;

  if (UNLIKELY(PVS_CreateWindow(csound, analwinhalf, wintype, M) != OK))
    return NOTOK;

  for (i = 1; i <= halfwinsize; i++)
    *(analwinhalf - i) = *(analwinhalf + i - Mf);
  if (M > N) {
    cs_double dN = (cs_double)N;
    /*  sinc function */
    if (Mf)
      *analwinhalf *= (cs_float)(dN * sin(HALFPI/dN) / (HALFPI));
    for (i = 1; i <= halfwinsize; i++)
      *(analwinhalf + i) *= (cs_float)
        (dN * sin((cs_double)(PI*(i+0.5*Mf)/dN)) / (PI*(i+0.5*Mf)));
    for (i = 1; i <= halfwinsize; i++)
      *(analwinhalf - i) = *(analwinhalf + i - Mf);
  }
  /* get net amp */
  sum = FL(0.0);

  for (i = -halfwinsize; i <= halfwinsize; i++)
    sum += *(analwinhalf + i);
  sum = FL(2.0) / sum;  /* factor of 2 comes in later in trig identity */
  for (i = -halfwinsize; i <= halfwinsize; i++)
    *(analwinhalf + i) *= sum;


  /*    p->invR = (float)(FL(1.0) / CS_ESR); */
  p->RoverTwoPi = (cs_float32)(p->arate / TWOPI_F);
  p->TwoPioverR = (cs_float32)(TWOPI_F / p->arate);
  p->Fexact =  (cs_float32)(CS_ESR / (cs_float)N);
  p->nI = -((int32_t)(halfwinsize/overlap))*overlap; /* input time (in samples) */
  /*Dd = halfwinsize + p->nI + 1;                     */
  /* in streaming mode, Dd = ovelap all the time */
  p->Ii = 0;
  p->IOi = 0;
  p->buflen = buflen;
  p->nextIn = (cs_float *) p->input.auxp;
  p->inptr = 0;
  /* and finally, set up the output signal */
  p->fsig->N =  N;
  p->fsig->overlap = overlap;
  p->fsig->winsize = M;
  p->fsig->wintype = wintype;
  p->fsig->framecount = 1;
  p->fsig->format = PVS_AMP_FREQ;      /* only this, for now */
  p->fsig->sliding = 0;
  p->setup = csound->RealFFTSetup(csound,N,FFT_FWD);
  return OK;
}

static void generate_frame(CSOUND *csound, PVSANAL *p) {
  int32_t got, i,j,k,ii;
  int64_t tocp;
  int32_t N = p->fsig->N;
  int32_t N2 = N/2;
  int32_t buflen = p->buflen;
  int32_t analWinLen = p->fsig->winsize/2;
  int32_t synWinLen = analWinLen;
  cs_float32 *ofp;                 /* RWD MUST be 32bit */
  cs_float *fp;
  cs_float *anal = (cs_float *) (p->analbuf.auxp);
  cs_float *input = (cs_float *) (p->input.auxp);
  cs_float *analWindow = (cs_float *) (p->analwinbuf.auxp) + analWinLen;
  cs_float *oldInPhase = (cs_float *) (p->oldInPhase.auxp);
  cs_float angleDif,real,imag,phase;
  cs_float rratio;

  got = p->fsig->overlap;      /*always assume */
  fp = (cs_float *) (p->overlapbuf.auxp);
  tocp = (got<= input + buflen - p->nextIn ? got : input + buflen - p->nextIn);
  got -= tocp;
  while (tocp-- > 0)
    *(p->nextIn++) = *fp++;

  if (got > 0) {
    p->nextIn -= buflen;
    while (got-- > 0)
      *p->nextIn++ = *fp++;
  }
  if (p->nextIn >= (input + buflen))
    p->nextIn -= buflen;

  /* analysis: The analysis subroutine computes the complex output at
     time n of (N/2 + 1) of the phase vocoder channels.  It operates
     on input samples (n - analWinLen) thru (n + analWinLen) and
     expects to find these in input[(n +- analWinLen) mod ibuflen].
     It expects analWindow to point to the center of a
     symmetric window of length (2 * analWinLen +1).  It is the
     responsibility of the main program to ensure that these values
     are correct!  The results are returned in anal as succesive
     pairs of real and imaginary values for the lowest (N/2 + 1)
     channels.   The subroutines fft and reals together implement
     one efficient FFT call for a real input sequence.  */
    
  memset(anal, 0, sizeof(cs_float)*(N+2));
  j = (p->nI - analWinLen - 1 + buflen) % buflen;     /*input pntr*/

  k = p->nI - analWinLen - 1;                 /*time shift*/
  while (k < 0)
    k += N;
  k = k % N;
  for (i = -analWinLen; i <= analWinLen; i++) {
    if (UNLIKELY(++j >= buflen))
      j -= buflen;
    if (UNLIKELY(++k >= N))
      k -= N;
    anal[k] += analWindow[i] * input[j];
  }
  csound->RealFFT(csound, p->setup, anal);
  /* unpack FFT data */
  anal[N] = anal[1];
  anal[1] = anal[N+1] = FL(0.0);
    /* conversion: The real and imaginary values in anal are converted to
       magnitude and angle-difference-per-second (assuming an
       intermediate sampling rate of rIn) and are returned in
       anal. */      
    for (i=ii=0; i <= N2; i++,ii+=2) {
      real = anal[ii];
      imag = anal[ii+1];
      anal[ii] = HYPOT(real, imag);

      if (UNLIKELY(anal[ii] < FL(1.0E-10)))
        angleDif = FL(0.0);
      else {
        rratio = ATAN2(imag,real);
        angleDif  = (phase = rratio) - oldInPhase[i];
        oldInPhase[i] = phase;
      }

      if (angleDif > PI_F)
        angleDif = angleDif - TWOPI_F;
      if (angleDif < -PI_F)
        angleDif = angleDif + TWOPI_F;

      /* add in filter center freq.*/
      anal[ii+1]  = angleDif * p->RoverTwoPi + ((cs_float) i * p->Fexact);
    }
  fp = anal;
  ofp = (cs_float32 *) (p->fsig->frame.auxp);      /* RWD MUST be 32bit */
#ifdef USE_DOUBLE    
  for (i=0;i < N+2;i++)
    ofp[i] = (cs_float32) fp[i];
#else 
  memcpy(ofp, fp, sizeof(cs_float32)*(N+2));
#endif    
  p->nI += p->fsig->overlap;                          /* increment time */
  if (p->nI > (synWinLen + p->fsig->overlap))
    p->Ii = p->fsig->overlap;
  else
    if (p->nI > synWinLen)
      p->Ii = p->nI - synWinLen;
    else {
      p->Ii = 0;
    }

  p->IOi = p->Ii;
}



static inline cs_double mod2Pi(cs_double x)
{
  x = fmod(x,TWOPI);
  if (x <= -PI) {
    return x + TWOPI;
  }
  else if (x > PI) {
    return x - TWOPI;
  }
  else
    return x;
}

/* w[n] = a0 - a1*cos(2*pi*n/N) + a2*cos(4*pi*n/N).
   Extend the real signal's spectrum by conjugate symmetry. For N=2 the
   second neighbours wrap back to the same bin. Keep this in the sample
   loop as a macro so the window coefficients remain compile-time constants. */
#define SDFT_THREE_TERM_WINDOW(a0, a1, a2) do {                         \
  const cs_float w0 = FL(a0), w1 = FL(a1)*FL(0.5), w2 = FL(a2)*FL(0.5);   \
  int32_t low = NB > 2 ? 2 : 0, high = NB > 2 ? NB-3 : 1;            \
  fw[-1].re = fw[1].re;       fw[-1].im = -fw[1].im;                 \
  fw[-2].re = fw[low].re;     fw[-2].im = -fw[low].im;               \
  fw[NB].re = fw[NB-2].re;    fw[NB].im = -fw[NB-2].im;              \
  fw[NB+1].re = fw[high].re;  fw[NB+1].im = -fw[high].im;            \
  for (j = 0; j < NB; j++) {                                         \
    ff[j].re = w0*fw[j].re - w1*(fw[j-1].re + fw[j+1].re)            \
                          + w2*(fw[j-2].re + fw[j+2].re);           \
    ff[j].im = w0*fw[j].im - w1*(fw[j-1].im + fw[j+1].im)            \
                          + w2*(fw[j-2].im + fw[j+2].im);           \
  }                                                                 \
} while (0)

static int32_t pvssanal(CSOUND *csound, PVSANAL *p)
{
  cs_float *ain;
  int32_t NB = p->Ii, loc;
  int32_t N = p->fsig->N;
  cs_float *data = (cs_float*)(p->input.auxp);
  CMPLX *output = (CMPLX*)p->fsig->frame.auxp;
  CMPLX *fw = (CMPLX*)(p->analwinbuf.auxp) + 2;
  cs_double *c = p->cosine;
  cs_double *s = p->sine;
  SDFT_SUM *sum = (SDFT_SUM *)p->analbuf.auxp;
  cs_double *h = (cs_double*)p->oldInPhase.auxp;
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  uint32_t i, nsmps = CS_KSMPS;
  int32_t wintype = p->fsig->wintype;
  if (UNLIKELY(data==NULL)) {
    return csound->PerfError(csound,&(p->h),
                             Str("pvsanal: Not Initialised.\n"));
  }
  ain = p->ain + offset;      /* The active input samples */
  loc = p->inptr;             /* Circular buffer */
  int32_t nonzero = p->sliding_nonzero;
  nsmps -= early;
  /* Each inactive audio sample contains NB amplitude-frequency pairs. */
  if (offset)
    memset(output, 0, (size_t)offset * NB * sizeof(CMPLX));
  if (early)
    memset(output + (size_t)nsmps * NB, 0,
           (size_t)early * NB * sizeof(CMPLX));
  for (i=offset; i < nsmps; i++) {
    CMPLX* ff;
    int32_t j;

    ff = output + (size_t)i*NB;
    const cs_double input = *ain++, previous = data[loc];
    /* S[k] sums x[t]*exp(-i*2*pi*k*t/N). The ring position supplies
       the periodic index; F[k] = exp(i*2*pi*k*(t+1)/N)*S[k]. */
    int32_t phase = 0;
    const int32_t old_nonzero = nonzero;
    nonzero += (input != FL(0.0)) - (previous != FL(0.0));
    if (nonzero == 0 && old_nonzero != 0)
      memset(sum, 0, (size_t)NB * sizeof(*sum));
    data[loc] = input;
    for (j = 0; j < NB; j++) {
      cs_double ci, si;
      /* An unchanged sample needs no update. Removing and adding it can
         round away a small sum even with compensated addition. */
      if (nonzero != 0 && input != previous) {
        SDFT_COEFFICIENT(ci, si, phase);
        /* Round entering and leaving products identically so they can
           cancel when the sample leaves the window. */
        volatile cs_double incoming_re = input * ci;
        volatile cs_double outgoing_re = previous * ci;
        volatile cs_double incoming_im = -input * si;
        volatile cs_double outgoing_im = -previous * si;
        SDFT_ADD(sum[j].re, sum[j].re_error, -outgoing_re);
        SDFT_ADD(sum[j].re, sum[j].re_error, incoming_re);
        SDFT_ADD(sum[j].im, sum[j].im_error, -outgoing_im);
        SDFT_ADD(sum[j].im, sum[j].im_error, incoming_im);
      }
      int32_t rotation = phase >= N-j ? phase-(N-j) : phase+j;
      SDFT_COEFFICIENT(ci, si, rotation);
      cs_double real = sum[j].re - sum[j].re_error;
      cs_double imag = sum[j].im - sum[j].im_error;
      fw[j].re = ci * real - si * imag;
      fw[j].im = ci * imag + si * real;
      /* Keep the accumulated spectrum in a fixed frame; rotating only the
         output cannot feed coefficient radius or phase error back into it. */
      if (phase >= N-loc) phase -= N-loc;
      else phase += loc;
    }
    loc++; if (UNLIKELY(loc==p->nI)) loc = 0; /* Circular buffer */
    /* apply window and transfer to ff buffer*/
    /* Rectang :Fw_t =     F_t                          */
    /* Hamming :Fw_t = 0.54F_t - 0.23[ F_{t-1}+F_{t+1}] */
    /* Hamming :Fw_t = 0.5 F_t - 0.25[ F_{t-1}+F_{t+1}] */
    /* Blackman:Fw_t = 0.42F_t - 0.25[ F_{t-1}+F_{t+1}]+0.04[F_{t-2}+F_{t+2}] */
    /* Blackman_exact:Fw_t = 0.42659071367153912296F_t
       - 0.24828030954428202923 [F_{t-1}+F_{t+1}]
       + 0.038424333619948409286 [F_{t-2}+F_{t+2}]      */
    /* Nuttall_C3:Fw_t = 0.375  F_t - 0.25[ F_{t-1}+F_{t+1}] +
       0.0625 [F_{t-2}+F_{t+2}] */
    /* BHarris_3:Fw_t = 0.44959 F_t - 0.24682[ F_{t-1}+F_{t+1}] +
       0.02838 [F_{t-2}+F_{t+2}] */
    /* BHarris_min:Fw_t = 0.42323 F_t - 0.2486703 [ F_{t-1}+F_{t+1}] +
       0.0391396 [F_{t-2}+F_{t+2}] */
    switch (wintype) {
    case PVS_WIN_HAMMING:
      for (j=0; j<NB; j++) {
        ff[j].re = FL(0.54)*fw[j].re;
        ff[j].im = FL(0.54)*fw[j].im;
      }
      for (j=1; j<NB-1; j++) {
        ff[j].re -= FL(0.23)*(fw[j+1].re + fw[j-1].re);
        ff[j].im -= FL(0.23)*(fw[j+1].im + fw[j-1].im);
      }
      ff[0].re -= FL(0.46)*fw[1].re;
      ff[NB-1].re -= FL(0.46)*fw[NB-2].re;
      break;
    case PVS_WIN_HANN:
      for (j=0; j<NB; j++) {
        ff[j].re = FL(0.5)*fw[j].re;
        ff[j].im = FL(0.5)*fw[j].im;
      }
      for (j=1; j<NB-1; j++) {
        ff[j].re -= FL(0.25)*(fw[j+1].re + fw[j-1].re);
        ff[j].im -= FL(0.25)*(fw[j+1].im + fw[j-1].im);
      }
      ff[0].re -= FL(0.5)*fw[1].re;
      ff[NB-1].re -= FL(0.5)*fw[NB-2].re;
      break;
    default:
      csound->Warning(csound,
                      Str("Unknown window type; replaced by rectangular\n"));
      /* FALLTHRU */
    case PVS_WIN_RECT:
      memcpy(ff, fw, NB*sizeof(CMPLX));
      /* for (j=0; j<NB; j++) { */
      /*   ff[j].re = fw[j].re; */
      /*   ff[j].im = fw[j].im; */
      /* } */
      break;
    case PVS_WIN_BLACKMAN:
      SDFT_THREE_TERM_WINDOW(0.42, 0.5, 0.08);
      break;
    case PVS_WIN_BLACKMAN_EXACT:
      SDFT_THREE_TERM_WINDOW(0.42659071367153912296,
                             0.49656061908856405847,
                             0.076848667239896818573);
      break;
    case PVS_WIN_NUTTALLC3:
      SDFT_THREE_TERM_WINDOW(0.375, 0.5, 0.125);
      break;
    case PVS_WIN_BHARRIS_3:
      SDFT_THREE_TERM_WINDOW(0.44959, 0.49364, 0.05677);
      break;
    case PVS_WIN_BHARRIS_MIN:
      SDFT_THREE_TERM_WINDOW(0.42323, 0.4973406, 0.0782793);
      break;
    }
    /*       if (i==9) { */
    /*         printf("Frame as Amp/Freq %d\n", i); */
    /*         for (j = 0; j < NB; j++) */
    /*           printf("%d: %f\t%f\n", j, ff[j].re, ff[j].im); */
    /*       } */
    for (j = 0; j < NB; j++) { /* Convert to AMP_FREQ */
      cs_double thismag = HYPOT(ff[j].re, ff[j].im);
      cs_double phase = ATAN2(ff[j].im, ff[j].re);
      cs_double angleDif  = phase -  h[j];
      h[j] = phase;
      /*subtract expected phase difference */
#ifdef USE_FLOAT
      angleDif -= (cs_double)j * (cs_double)TWOPI / N;
      angleDif = FMOD(angleDif, (cs_double)TWOPI);
      if (angleDif <= -(cs_double)PI) angleDif += (cs_double)TWOPI;
      else if (angleDif > (cs_double)PI) angleDif -= (cs_double)TWOPI;
      angleDif = angleDif * N / (cs_double)TWOPI;
#else
      angleDif -= (cs_double)j * TWOPI/N;
      angleDif = mod2Pi(angleDif);
      angleDif = angleDif * N /TWOPI;
#endif
      ff[j].re = thismag;
      ff[j].im = CS_ESR * (j + angleDif)/N;
    }
    /*       if (i==9) { */
    /*         printf("Frame as Amp/Freq %d\n", i); */
    /*         for (j = 0; j < NB; j++) */
    /*           printf("%d: %f\t%f\n", j, ff[j].re, ff[j].im); */
    /*       } */
  }

  p->inptr = loc;
  p->sliding_nonzero = nonzero;
  return OK;
}

#undef SDFT_THREE_TERM_WINDOW
#undef SDFT_ADD
#undef SDFT_COEFFICIENT

int32_t pvsanal(CSOUND *csound, PVSANAL *p)
{
  cs_float *ain;
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  uint32_t i, nsmps = CS_KSMPS;
  cs_float *inbuf = (cs_float *) (p->overlapbuf.auxp);

  ain = p->ain;
  if (UNLIKELY(p->input.auxp==NULL)) {
    return csound->PerfError(csound,&(p->h),
                             Str("pvsanal: not Initialised.\n"));
  }
  if (p->fsig->sliding) return pvssanal(csound, p);
  nsmps -= early;
  for (i=offset; i < nsmps; i++) {
    if (p->inptr == p->fsig->overlap) {
      generate_frame(csound, p);
      p->fsig->framecount++;
      p->inptr = 0;
    }
    inbuf[p->inptr++] = ain[i];
  }
  return OK;
}

int32_t pvsynthset(CSOUND *csound, PVSYNTH *p)
{
  cs_float *analwinhalf;
  cs_float *synwinhalf;
  cs_float sum;
  int32_t halfwinsize,buflen;
  int32_t i,nBins,Mf,Lf;
  cs_double IO;

  /* get params from input fsig */
  /* we TRUST they are legal */
  int32_t N = p->fsig->N;
  int32_t overlap = p->fsig->overlap;
  int32_t M = p->fsig->winsize;
  int32_t wintype = p->fsig->wintype;

  p->fftsize = N;
  p->winsize = M;
  p->overlap = overlap;
  p->wintype = wintype;
  p->format = p->fsig->format;
  if(p->format != PVS_AMP_FREQ)
    return csound->InitError(csound, Str("PVS format not supported\n"));
  
  if (p->fsig->sliding) {
    /* get params from input fsig */
    /* we TRUST they are legal */
    int32_t wintype = p->fsig->wintype;
    /* and put into locals */
    p->wintype = wintype;
    p->format = p->fsig->format;
    csound->AuxAlloc(csound, p->fsig->NB * sizeof(cs_double), &p->oldOutPhase);
    csound->AuxAlloc(csound, p->fsig->NB * sizeof(cs_double), &p->output);
    return OK;
  }
  /* and put into locals */
  halfwinsize = M/2;
  buflen = M*4;
  IO = (cs_double)overlap;         /* always, no time-scaling possible */

  p->arate = CS_ESR / (cs_float) overlap;
  p->fund = CS_ESR / (cs_float) N;
  nBins = N/2 + 1;
  Lf = Mf = 1 - M%2;
  /* deal with iinit later on! */
  csound->AuxAlloc(csound, overlap * sizeof(cs_float), &p->overlapbuf);
  csound->AuxAlloc(csound, (N+2) * sizeof(cs_float), &p->synbuf);
  csound->AuxAlloc(csound, (M+Mf) * sizeof(cs_float), &p->analwinbuf);
  csound->AuxAlloc(csound, (M+Mf) * sizeof(cs_float), &p->synwinbuf);
  csound->AuxAlloc(csound, nBins * sizeof(cs_float), &p->oldOutPhase);
  csound->AuxAlloc(csound, buflen * sizeof(cs_float), &p->output);

  synwinhalf = (cs_float *) (p->synwinbuf.auxp) + halfwinsize;
  /* synthesis windows */
  if (M <= N) {
    if (UNLIKELY(PVS_CreateWindow(csound, synwinhalf, wintype, M) != OK))
      return NOTOK;

    for (i = 1; i <= halfwinsize; i++)
      *(synwinhalf - i) = *(synwinhalf + i - Lf);


    sum = FL(0.0);
    for (i = -halfwinsize; i <= halfwinsize; i++)
      sum += *(synwinhalf + i);
    sum = FL(2.0) / sum;

    for (i = -halfwinsize; i <= halfwinsize; i++)
      *(synwinhalf + i) *= sum;

    sum = FL(0.0);
    /* no timescaling, so I(nterpolation) will always = D(ecimation) = overlap */
    for (i = -halfwinsize; i <= halfwinsize; i+=overlap)
      sum += *(synwinhalf + i) * *(synwinhalf + i);
  }
  else {
    /* have to make analysis window to get amp scaling */
    /* so this ~could~ be a local alloc and free...*/
    cs_double dN = (cs_double)N;
    analwinhalf = (cs_float *) (p->analwinbuf.auxp) + halfwinsize;
    if (UNLIKELY(PVS_CreateWindow(csound, analwinhalf, wintype, M) != OK))
      return NOTOK;

    for (i = 1; i <= halfwinsize; i++){
      analwinhalf[-i] = analwinhalf[i - Mf];
    }

    // sinc function
    if (Mf) {
      *analwinhalf *= (cs_float)(dN * sin(HALFPI/dN) / ( HALFPI));
    }
    for (i = 1; i <= halfwinsize; i++)
      *(analwinhalf + i) *= (cs_float)
        (dN * sin((cs_double)(PI*(i+0.5*Mf)/dN)) / (PI*(i+0.5*Mf)));
    for (i = 1; i <= halfwinsize; i++)
      *(analwinhalf - i) = *(analwinhalf + i - Mf);

    /* get net amp */
    sum = FL(0.0);
    for (i = -halfwinsize; i <= halfwinsize; i++)
      sum += *(analwinhalf + i);
    sum = FL(2.0) / sum;  /* factor of 2 comes in later in trig identity */

    if (UNLIKELY(PVS_CreateWindow(csound, synwinhalf, wintype, M) != OK))
      return NOTOK;

    for (i = 1; i <= halfwinsize; i++)
      *(synwinhalf - i) = *(synwinhalf + i - Lf);

    if (Lf)
      *synwinhalf *= (cs_float)(IO * sin((cs_double)(HALFPI/IO)) / (HALFPI));
    for (i = 1; i <= halfwinsize; i++)
      *(synwinhalf + i) *= (cs_float)
        ((cs_double)IO * sin((cs_double)(PI*(i+0.5*Lf)/IO)) /
         (PI*(i+0.5*(cs_double)Lf)));
    for (i = 1; i <= halfwinsize; i++)
      *(synwinhalf - i) = *(synwinhalf + i - Lf);
  }


  if (!(N & (N - 1L)))
    sum = csound->GetInverseRealFFTScale(csound, (int32_t) N)/ sum;
  else
    sum = FL(1.0) / sum;

  for (i = -halfwinsize; i <= halfwinsize; i++)
    *(synwinhalf + i) *= sum;

  p->RoverTwoPi = p->arate / TWOPI_F;
  p->TwoPioverR = TWOPI_F / p->arate;
  p->Fexact =  CS_ESR / (cs_float)N;
  p->nO = -(halfwinsize / overlap) * overlap; /* input time (in samples) */
  p->Ii = 0;                          /* number of new outputs to write */
  p->IOi = 0;
  p->outptr = 0;
  p->nextOut = (cs_float *) (p->output.auxp);
  p->buflen = buflen;
  p->setup = csound->RealFFTSetup(csound,N,FFT_INV);
  return OK;
}

static void process_frame(CSOUND *csound, PVSYNTH *p)
{
  int32_t i,j,k,ii,NO,NO2;
    cs_float32 *anal;
  cs_float *syn, *output;
  cs_float *oldOutPhase = (cs_float *) (p->oldOutPhase.auxp);
  cs_float *obufptr,*outbuf,*synWindow;
  cs_float mag,angledif, the_phase;
  int32_t synWinLen = p->fsig->winsize / 2;
  int32_t overlap = p->fsig->overlap;
#ifndef USE_DOUBLE
  cs_float ft = -1.;
  FUNC *ftp = csound->FTFind(csound, &ft);
  cs_float *tab = ftp->ftable;
  int32_t flen = ftp->flen;
  cs_float conv = flen/TWOPI;
  int32_t off = flen/4, phase;
#endif  

  /* fsigs MUST be correct format, as we offer no mechanism for
     assignment to a different one*/
  NO = p->fsig->N;        /* always the same  */
  NO2 = NO/2;
  syn = (cs_float *) (p->synbuf.auxp);
  anal = (cs_float32 *) (p->fsig->frame.auxp);             /* RWD MUST be 32bit */
  output = (cs_float *) (p->output.auxp);
  outbuf = (cs_float *) (p->overlapbuf.auxp);
  synWindow = (cs_float *) (p->synwinbuf.auxp) + synWinLen;

  /* reconversion: The magnitude and angle-difference-per-second in syn
     (assuming an intermediate sampling rate of rOut) are
     converted to real and imaginary values and are returned in syn.
     This automatically incorporates the proper phase scaling for
     time modifications. */
#ifdef USE_DOUBLE      
  for (i = 0; i < NO+2; i++)
    syn[i] = (cs_float) anal[i];
#else
  memcpy(syn, anal, sizeof(cs_float)*(NO+2));
#endif

  for (i=ii=0 ; i<= NO2; i++, ii+=2) {
    mag = syn[ii]; 
    angledif = p->TwoPioverR * (syn[ii+1] - (i * p->Fexact));
    the_phase =  oldOutPhase[i] + angledif;
    while(the_phase >= TWOPI) the_phase = (cs_float)(the_phase - TWOPI);
    while(the_phase < 0) the_phase = (cs_float)(the_phase + TWOPI);
    oldOutPhase[i] = the_phase;
#ifdef USE_DOUBLE
   syn[ii+1] = mag * SIN(the_phase);
   syn[ii]  = mag * COS(the_phase);
#else
    phase = (int32_t) (the_phase*conv);
    syn[ii+1] = mag * tab[phase];
    phase += off;
    syn[ii]  = mag * tab[phase < flen ? phase : phase - flen];
#endif
    
  }
  
  /* synthesis: The synthesis subroutine uses the Weighted Overlap-Add
     technique to reconstruct the time-domain signal.  The (N/2 + 1)
     phase vocoder channel outputs at time n are inverse Fourier
     transformed, windowed, and added into the output array.  The
     subroutine thinks of output as a shift register in which
     locations are referenced modulo obuflen.  Therefore, the main
     program must take care to zero each location which it "shifts"
     out (to standard output). The subroutines reals and fft
     together perform an efficient inverse FFT.  
     NB: csound->RealFFT() always expects packed-FFT data
  */
  syn[1] = syn[NO];
  csound->RealFFT(csound,p->setup,syn);
  syn[NO] = syn[NO + 1] = FL(0.0);

  j = p->nO - synWinLen - 1;
  while (j < 0)
    j += p->buflen;
  j = j % p->buflen;

  k = p->nO - synWinLen - 1;
  while (k < 0)
    k += NO;
  k = k % NO;

  for (i = -synWinLen; i <= synWinLen; i++) { /*overlap-add*/
    if (++j >= p->buflen)
      j -= p->buflen;
    if (++k >= NO)
      k -= NO;
    output[j] += syn[k] * synWindow[i];
  }

  obufptr = outbuf;

  for (i = 0; i < p->IOi;) {  /* shift out next IOi values */
    int64_t todo = (p->IOi-i <= output+p->buflen - p->nextOut ?
                    p->IOi-i : output+p->buflen - p->nextOut);
    memcpy(obufptr, p->nextOut, sizeof(cs_float)*todo);
    obufptr += todo;
    i += todo;

    memset(p->nextOut, 0, sizeof(cs_float)*todo);
    p->nextOut += todo;

    if (p->nextOut >= (output + p->buflen))
      p->nextOut -= p->buflen;
  }

  /* increment time */
  p->nO += overlap;
  if (p->nO > (synWinLen + overlap))
    p->Ii = overlap;
  else
    if (p->nO > synWinLen)
      p->Ii = p->nO - synWinLen;
    else {
      p->Ii = 0;
      for (i=p->nO+synWinLen; i<p->buflen; i++)
        if (i > 0)
          output[i] = FL(0.0);
    }
  p->IOi =  p->Ii;
}

static int32_t pvssynth(CSOUND *csound, PVSYNTH *p)
{
  int32_t k;
  uint32_t i, offset = p->h.insdshead->ksmps_offset;
  uint32_t nsmps = CS_KSMPS - p->h.insdshead->ksmps_no_end;
  int32_t N = p->fsig->N;
  int32_t NB = p->fsig->NB;
  /* At the window centre, bin k contributes cos(pi*k). This includes
     Nyquist (k=N/2), whose sign is positive when N/2 is even. */
  const cs_double nyquist_sign = ((N/2) & 1) ? -1.0 : 1.0;
  cs_float *aout = p->aout;
  CMPLX *ff;
  cs_double *h = (cs_double*)p->oldOutPhase.auxp;
  cs_double *output = (cs_double*)p->output.auxp;

  /* Get real part from AMP/FREQ */
  for (i=offset; i<nsmps; i++) {
    cs_float a;
    ff = (CMPLX*)(p->fsig->frame.auxp) + (size_t)i*NB;
    for (k=0; k<NB; k++) {
      cs_double tmp, phase;

      tmp = ff[k].im; /* Actually frequency */
      /* subtract bin mid frequency */
      tmp -= (cs_double)k * CS_ESR/N;
      /* get bin deviation from freq deviation */
      tmp *= TWOPI /CS_ESR;
      /* add the overlap phase advance back in */
      tmp += (cs_double)k*TWOPI/N;
      h[k] = phase = mod2Pi(h[k] + tmp);
      output[k] = ff[k].re*cos(phase);
    }
    a = FL(0.0);
    for (k=1; k<NB-1; k++) {
      a -= output[k];
      if (k+1<NB-1) a+=output[++k];
    }
    aout[i] = (a+a+output[0]+nyquist_sign*output[NB-1])/N;
  }
  return OK;
}

int32_t pvsynth(CSOUND *csound, PVSYNTH *p)
{
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  uint32_t i, nsmps = CS_KSMPS;
  cs_float *aout = p->aout;
  cs_float *outbuf = (cs_float *) (p->overlapbuf.auxp);

  if (UNLIKELY(p->output.auxp==NULL)) {
    return csound->PerfError(csound,&(p->h),
                             Str("pvsynth: Not Initialised.\n"));
  }
  if (UNLIKELY(offset)) memset(aout, '\0', offset*sizeof(cs_float));
  if (UNLIKELY(early)) {
    nsmps -= early;
    memset(&aout[nsmps], '\0', early*sizeof(cs_float));
  }
  if (p->fsig->sliding) return pvssynth(csound, p);
  for (i=offset; i<nsmps; i++) {
   if (p->outptr== p->fsig->overlap) {
    process_frame(csound, p);
    p->outptr = 0;
   }
   aout[i] = outbuf[p->outptr++];
  }
  return OK;
}

static void hamming(cs_float *win, int32_t winLen, int32_t even)
{
  cs_double ftmp;
  int32_t i;

  ftmp = PI/winLen;

  if (even) {
    for (i=0; i<winLen; i++)
      win[i] = (cs_float)(0.54 + 0.46*cos(ftmp*((cs_double)i+0.5)));
    win[winLen] = FL(0.0);
  }
  else {
    win[0] = FL(1.0);
    for (i=1; i<=winLen; i++)
      win[i] = (cs_float)(0.54 + 0.46*cos(ftmp*(cs_double)i));
  }

}

cs_double besseli(cs_double x)
{
  cs_double ax, ans;
  cs_double y;

  if (( ax = fabs( x)) < 3.75)     {
    y = x / 3.75;
    y *= y;
    ans = (1.0 + y * ( 3.5156229 +
                       y * ( 3.0899424 +
                             y * ( 1.2067492 +
                                   y * ( 0.2659732 +
                                         y * ( 0.360768e-1 +
                                               y * 0.45813e-2))))));
  }
  else {
    y = 3.75 / ax;
    ans = ((exp ( ax) / sqrt(ax))
           * (0.39894228 +
              y * (0.1328592e-1 +
                   y * (0.225319e-2 +
                        y * (-0.157565e-2 +
                             y * (0.916281e-2 +
                                  y * (-0.2057706e-1 +
                                       y * (0.2635537e-1 +
                                            y * (-0.1647633e-1 +
                                                 y * 0.392377e-2)))))))));
  }
  return ans;
}

static void vonhann(cs_float *win, int32_t winLen, int32_t even)
{
  cs_float ftmp;
  int32_t i;

  ftmp = PI_F/winLen;

  if (even) {
    for (i=0; i<winLen; i++)
      win[i] = (cs_float)(0.5 + 0.5 * cos(ftmp*((cs_double)i+0.5)));
    win[winLen] = FL(0.0);
  }
  else {
    win[0] = FL(1.0);
    for (i=1; i<=winLen; i++)
      win[i] = (cs_float)(0.5 + 0.5 * cos(ftmp*(cs_double)i));
  }
}
