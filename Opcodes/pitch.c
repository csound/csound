
/*
    pitch.c:

    Copyright (C) 1999 John ffitch, Istvan Varga, Peter Neubäcker,
                       rasmus ekman, Phil Burk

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


#ifdef BUILD_PLUGINS
#include "csdl.h"
#else
#include "csoundCore.h"
#endif
#include <math.h>
#define CS_PHASE_IMPLEMENTATION
#include "phase_accum.h"
#undef CS_PHASE_IMPLEMENTATION
#include <limits.h>
#include "cwindow.h"
#include "spectra.h"
#include "pitch.h"
#include "uggab.h"
#include "csound_smoothing.h"
#include <inttypes.h>

#define STARTING  1
#define PLAYING   2
#define LOGTWO    (0.69314718055994530942)

static inline int32 MYFLOOR(cs_float x) {
  if (x >= 0.0) {
    return (int32) x;
  } else {
    return (int32) (x - FL(0.99999999));
  }
}

static const cs_float bicoefs[] = {
    -FL(0.2674054), FL(0.7491305), FL(0.7160484), FL(0.0496285), FL(0.7160484),
     FL(0.0505247), FL(0.3514850), FL(0.5257536), FL(0.3505025), FL(0.5257536),
     FL(0.3661840), FL(0.0837990), FL(0.3867783), FL(0.6764264), FL(0.3867783)
};

#define rand_31(x) (x->Rand31(csound->RandSeed31(csound)) - 1)

/* Clamp octave positions before forming pointers into the analysis arrays. */
static int32_t pitch_bin(cs_float octave, int32_t nfreqs, int32_t base,
                         int32_t low, int32_t high)
{
    cs_float bin = octave * nfreqs;
    if (!(bin > base + low)) return low;
    if (bin >= base + high) return high;
    return (int32_t)bin - base;
}

int32_t pitchset(CSOUND *csound, PITCH *p)  /* pitch - uses spectra technology */
{
    cs_double  b;                          /* For RMS */
    int32_t     n, nocts, nfreqs, ncoefs;
    cs_float   Q, *fltp;
    OCTDAT  *octp;
    DOWNDAT *dwnp = &p->downsig;
    SPECDAT *specp = &p->wsig;
    int32   npts, nptls, nn;
    int32_t     *dstp, ptlmax;
    cs_float   fnfreqs, rolloff;
    cs_float   weight, weightsum, dbthresh, ampthresh;

                                /* RMS of input signal */
    b = 2.0 - cos(10.0*(cs_double)CS_TPIDSR);
    p->c2 = b - sqrt(b * b - 1.0);
    p->c1 = 1.0 - p->c2;
    if (!*p->istor) p->prvq = 0.0;
                                /* End of rms */
                                /* Initialise spectrum */
    /* for mac roundoff */
    cs_double period = CS_EKR * *p->iprd + 0.001;
    if (UNLIKELY(!(period >= 1.0 && period <= (INT32_MAX + 0.0))))
      return csound->InitError(csound, "%s\n", Str("illegal iprd"));
    p->timcount = (int32_t)period;
    if (UNLIKELY(!(*p->iocts < MAXOCTS + 1)))
      return csound->InitError(csound, "%s\n", Str("illegal iocts"));
    if (UNLIKELY(!(*p->ifrqs < MAXFRQS + 1)))
      return csound->InitError(csound, "%s\n", Str("illegal ifrqs"));
    nocts = *p->iocts < FL(1.0) ? 6 : (int32_t)*p->iocts;
    nfreqs = *p->ifrqs < FL(1.0) ? 12 : (int32_t)*p->ifrqs;
    ncoefs = nocts * nfreqs;
    Q = *p->iq; if (UNLIKELY(Q<=FL(0.0))) Q = FL(15.0);

    if (nocts != dwnp->nocts ||
        nfreqs != p->nfreqs  || /* if anything has changed */
        Q != p->curq ) {        /*     make new tables */
      cs_double      basfrq, curfrq, frqmlt, Qfactor;
      cs_double      theta, a, windamp, onedws, pidws;
      cs_float       *sinp, *cosp;
      int32_t     k, windsiz, halfsiz, *wsizp, *woffp;
      int32_t     bufsiz, majr, minr;
      int64_t     sumk, auxsiz, totsamps;
      cs_double      hicps,locps,oct;      /*   must alloc anew */

      dwnp->srate = CS_ESR;
      hicps = dwnp->srate * 0.375;            /* top freq is 3/4 pi/2 ...   */
      oct = log(hicps / ONEPT) / LOGTWO;      /* octcps()  (see aops.c)     */
      dwnp->looct = (cs_float)(oct - nocts);     /* true oct val of lowest frq */
      locps = hicps / (1L << nocts);
      basfrq = hicps * 0.5;                   /* oct below retuned top */
      frqmlt = pow(2.0,1.0/(cs_double)nfreqs);   /* nfreq interval mult */
      Qfactor = Q * dwnp->srate;
      curfrq = basfrq;
      for (sumk=0,wsizp=p->winlen,woffp=p->offset,n=nfreqs; n--; ) {
        cs_double length = Qfactor / curfrq;
        if (UNLIKELY(!(length >= 2.0 && length < (INT32_MAX + 0.0))))
          return csound->InitError(csound, "%s\n", Str("illegal iq"));
        *wsizp++ = k = (int32_t)length | 01;  /* calc odd wind sizes */
        *woffp++ = (*(p->winlen) - k) / 2;          /* & symmetric offsets */
        sumk += k;                                  /*    and find total   */
        curfrq *= frqmlt;
      }
      windsiz = *(p->winlen);
      auxsiz = (windsiz + 2*sumk) * sizeof(cs_float);   /* calc lcl space rqd */

      minr = windsiz >> 1;
      majr = windsiz - minr;
      totsamps = (int64_t)majr * nocts + ((int64_t)minr << nocts) - minr;
      if (UNLIKELY(auxsiz > INT32_MAX ||
                   totsamps > INT32_MAX / (int32_t)sizeof(cs_float)))
        return csound->InitError(csound, "%s\n", Str("pitch: analysis size too large"));
      csound->AuxAlloc(csound, (size_t)auxsiz, &p->auxch1); /* & alloc auxspace  */

      fltp = (cs_float *) p->auxch1.auxp;
      p->linbufp = fltp;      fltp += windsiz; /* linbuf must take nsamps */
      p->sinp = sinp = fltp;  fltp += sumk;
      p->cosp = cosp = fltp;                         /* cos gets rem sumk  */
      wsizp = p->winlen;
      curfrq = basfrq * TWOPI / dwnp->srate;
      for (n = nfreqs; n--; ) {                      /* now fill tables */
        windsiz = *wsizp++;                          /*  (odd win size) */
        halfsiz = windsiz >> 1;
        onedws = 1.0 / (windsiz-1);
        pidws = PI / (windsiz-1);
        for (k = -halfsiz; k<=halfsiz; k++) {        /*   with sines    */
          a = cos(k * pidws);
          windamp = 0.08 + 0.92 * a * a;             /*   times hamming */
          windamp *= onedws;                         /*   scaled        */
          theta = k * curfrq;
          *sinp++ = (cs_float)(windamp * sin(theta));
          *cosp++ = (cs_float)(windamp * cos(theta));
        }
        curfrq *= frqmlt;                        /*   step by log freq  */
      }
      dwnp->hifrq = (cs_float)hicps;
      dwnp->lofrq = (cs_float)locps;
      dwnp->nsamps = windsiz = *(p->winlen);
      dwnp->nocts = nocts;
      minr = windsiz >> 1;                  /* sep odd windsiz into maj, min */
      majr = windsiz - minr;                /*      & calc totsamps reqd     */
      DOWNset(csound, dwnp, (int32_t)totsamps);      /* csoundAuxalloc in DOWNDAT struct */
      fltp = (cs_float *) dwnp->auxch.auxp;    /*  & distrib to octdata */
      for (n=nocts,octp=dwnp->octdata+(nocts-1); n--; octp--) {
        bufsiz = majr + minr;
        octp->begp = fltp;  fltp += bufsiz; /*        (lo oct first) */
        octp->endp = fltp;  minr *= 2;
      }
      SPECset(csound, specp, (int32)ncoefs);/* prep the spec dspace */
      specp->downsrcp = dwnp;               /*  & record its source */
      p->nfreqs = nfreqs;
      p->curq = Q;
      p->ncoefs = ncoefs;
    }
    for (octp=dwnp->octdata; nocts--; octp++) { /* reset all oct params, &  */
      octp->curp = octp->begp;
      memset(octp->feedback, '\0', 6*sizeof(cs_float));
      octp->scount = 0;
    }
    memset(dwnp->auxch.auxp, 0, dwnp->npts * sizeof(cs_float));
    memset(specp->auxch.auxp, 0, specp->npts * sizeof(cs_float));
    specp->nfreqs = p->nfreqs;               /* save the spec descriptors */
    specp->dbout = 0;
    specp->ktimstamp = 0;                    /* init specdata to not new  */
    specp->ktimprd = p->timcount;
    p->scountdown = p->timcount;             /* prime the spect countdown */
                                             /* Start specptrk */
    if ((npts = specp->npts) != p->winpts) {        /* if size has changed */
      SPECset(csound, &p->wfund, (int32)npts);       /*   realloc for wfund */
      p->wfund.downsrcp = specp->downsrcp;
      p->fundp = (cs_float *) p->wfund.auxch.auxp;
      p->winpts = npts;
    }
    if (UNLIKELY(*p->inptls<=FL(0.0))) nptls = 4;
    else if (*p->inptls >= FL(1.0) && *p->inptls < MAXPTL + 1)
      nptls = (int32)*p->inptls;
    else {
      return csound->InitError(csound, "%s\n", Str("illegal no of partials"));
    }
    if (UNLIKELY(*p->irolloff<=FL(0.0))) p->rolloff = FL(0.6);
    else p->rolloff = *p->irolloff;
    p->nptls = nptls;        /* number, whether all or odd */
    ptlmax = nptls;
    dstp = p->pdist;
    fnfreqs = (cs_float)specp->nfreqs;
    for (nn = 1; nn <= ptlmax; nn++)
      *dstp++ = (int32_t) ((LOG((cs_float) nn) / (cs_float)LOGTWO) * fnfreqs + FL(0.5));
    if (UNLIKELY((rolloff = p->rolloff) == FL(0.0) ||
                 rolloff == FL(1.0) || nptls == 1)) {
      p->rolloff = FL(0.0);
      weightsum = (cs_float)nptls;
    }
    else {
      cs_float *fltp = p->pmult;
      cs_float octdrop = (FL(1.0) - rolloff) / fnfreqs;
      weightsum = FL(0.0);
      for (dstp = p->pdist, nn = nptls; nn--; ) {
        weight     = FL(1.0) - octdrop * *dstp++; /* rolloff * octdistance */
        weightsum += weight;
        *fltp++    = weight;
      }
      if (UNLIKELY(*--fltp < FL(0.0))) {
        return csound->InitError(csound, "%s\n", Str("per octave rolloff too steep"));
      }
      p->rolloff = 1;
    }
    p->basebin = (int32_t)(specp->downsrcp->looct * fnfreqs);
    p->lowbin = pitch_bin(*p->ilo, specp->nfreqs, p->basebin, 0, npts);
    p->highbin = pitch_bin(*p->ihi, specp->nfreqs, p->basebin, 0, npts);
    if (UNLIKELY(p->lowbin >= p->highbin))
      return csound->InitError(csound, "%s\n", Str("illegal lo-hi values"));
    memset(p->fundp, 0, npts * sizeof(cs_float));

    dbthresh = *p->idbthresh;           /* thresholds: */
    ampthresh = (cs_float)exp((cs_double)dbthresh * LOG10D20);
    p->threshon = ampthresh;            /* mag */
    p->threshoff = ampthresh * FL(0.5);
    p->threshon *= weightsum;
    p->threshoff *= weightsum;
    p->confact = *p->iconf;
    p->playing = 0;
    p->kvalsav = (*p->istrt>=FL(0.0) ? *p->istrt : (*p->ilo+*p->ihi)*FL(0.5));
    /* A broad requested range may extend beyond the available spectrum. */
    cs_float low = (cs_float)(p->basebin + p->lowbin) / p->nfreqs;
    cs_float high = (cs_float)(p->basebin + p->highbin - 1) / p->nfreqs;
    if (!(p->kvalsav >= low)) p->kvalsav = low;
    if (p->kvalsav > high) p->kvalsav = high;
    p->kval = p->kinc = FL(0.0);
    p->kavl = p->kanc = FL(0.0);
    p->jmpcount =  0;
    return OK;
}

int32_t pitch(CSOUND *csound, PITCH *p)
{
    cs_float       *asig;
    cs_double      q;
    cs_double      c1 = p->c1, c2 = p->c2;

    cs_float   a, b, *dftp, SIG, yt1, yt2;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    int32_t     nocts, winlen;
    DOWNDAT *downp = &p->downsig;
    OCTDAT  *octp;
    SPECDAT *specp;
    cs_float  c;
    cs_float  kvar;
                                /* RMS */
    q = p->prvq;
    asig = p->asig;
    if (UNLIKELY(offset)) memset(asig, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&asig[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++) {
      cs_float as = asig[n]*DFLT_DBFS/csound->Get0dBFS(csound); /* Normalise.... */
      q = c1 * as * as + c2 * q;
      SIG = as;                              /* for each source sample: */
      octp = downp->octdata;                /*   align onto top octave */
      nocts = downp->nocts;
      do {                                  /*   then for each oct:    */
        const cs_float *coefp;
        cs_float *ytp, *curp;
        int32_t   nfilt;
        curp = octp->curp;
        *curp++ = SIG;                      /*  write samp to cur buf  */
        if (UNLIKELY(curp >= octp->endp))
          curp = octp->begp;                /*    & modulo the pointer */
        octp->curp = curp;
        if (UNLIKELY(!(--nocts)))  break;   /*  if lastoct, break      */
        coefp = bicoefs;  ytp = octp->feedback;
        for (nfilt = 3; nfilt--; ) {        /*  apply triple biquad:   */
          yt2    = *ytp++; yt1 = *ytp--;          /* get prev feedback */
          SIG   -= (*coefp++ * yt1);              /* apply recurs filt */
          SIG   -= (*coefp++ * yt2);
          *ytp++ = yt1; *ytp++ = SIG;             /* stor nxt feedback */
          SIG   *= *coefp++;
          SIG   += (*coefp++ * yt1);              /* apply forwrd filt */
          SIG   += (*coefp++ * yt2);
        }
      } while (!(++octp->scount & 01) && octp++); /* send alt samps to nxtoct */
    }
    p->prvq = q;
    kvar = SQRT((cs_float)q);       /* End of spectrum part */

    specp = &p->wsig;
    if (LIKELY((--p->scountdown))) goto nxt;  /* if not yet time for new spec  */
    p->scountdown = p->timcount;          /* else reset counter & proceed: */
    downp = &p->downsig;
    nocts = downp->nocts;
    octp = downp->octdata + nocts;
    dftp = (cs_float *) specp->auxch.auxp;
    winlen = *(p->winlen);
    while (nocts--) {
      cs_float  *bufp, *sinp, *cosp;
      int32_t    len, *lenp, *offp, nfreqs;
      cs_float  *begp, *curp, *endp, *linbufp;
      int32_t    len2;
      octp--;                                 /* for each oct (low to high) */
      begp = octp->begp;
      curp = octp->curp;
      endp = octp->endp;
      if (UNLIKELY((len = (int32_t)(endp - curp)) >= winlen)) /*   if no wrap          */
        linbufp = curp;                       /*     use samples in circbuf */
      else {
        len2 = winlen - len;
        linbufp = bufp = p->linbufp;          /*   else cp crcbuf to linbuf */
        while (len--)
          *bufp++ = *curp++;
        curp = begp;
        while (len2--)
          *bufp++ = *curp++;
      }
      cosp = p->cosp;                         /*   get start windowed sines */
      sinp = p->sinp;
      lenp = p->winlen;
      offp = p->offset;
      for (nfreqs=p->nfreqs; nfreqs--; ) {    /*   now for ea. frq this oct */
        a = FL(0.0);
        b = FL(0.0);
        bufp = linbufp + *offp++;
        for (len = *lenp++; len--; bufp++) {  /* apply windowed sine seg */
          a += *bufp * *cosp++;
          b += *bufp * *sinp++;
        }
        c = HYPOT(a, b);                      /* get magnitude    */
        *dftp++ = c;                          /* store in out spectrum   */
      }
    }
      specp->ktimstamp = (uint32_t) CS_KCNT;      /* time-stamp the output   */

 nxt:
                                /* specptrk */
    {
      cs_float *inp = (cs_float *) specp->auxch.auxp;
      cs_float *endp = inp + specp->npts;
      cs_float *inp2, sum, *fp;
      int32_t   nn, *pdist, confirms;
      cs_float kval, fmax, *fmaxp, absdiff, realbin;
      cs_float *flop, *fhip, *ilop, *ihip, a, b, c, denom, delta;
      int32 lobin, hibin;

      if (UNLIKELY(inp==NULL)) goto err1;            /* RWD fix */
      kval = p->playing == PLAYING ? p->kval : p->kvalsav;
      lobin = pitch_bin(kval - kvar, specp->nfreqs, p->basebin,
                        p->lowbin, p->highbin);
      hibin = pitch_bin(kval + kvar, specp->nfreqs, p->basebin,
                        p->lowbin, p->highbin);
      if (UNLIKELY(lobin >= hibin)) goto silent;
      flop = p->fundp + lobin;
      fhip = p->fundp + hibin;
      ilop = inp + (flop - p->fundp);           /* similar for input bins   */
      ihip = inp + (fhip - p->fundp);
      inp = ilop;
      fp = flop;
      if (p->rolloff) {
        cs_float *pmult;
        do {
          sum = *inp;
          pdist = p->pdist + 1;
          pmult = p->pmult + 1;
          for (nn = p->nptls; --nn; ) {
            int32_t distance = *pdist++;
            if (distance >= endp - inp) break;
            inp2 = inp + distance;
            sum += *inp2 * *pmult++;
          }
          *fp++ = sum;
        } while (++inp < ihip);
      }
      else {
        do {
          sum = *inp;
          pdist = p->pdist + 1;
          for (nn = p->nptls; --nn; ) {
            int32_t distance = *pdist++;
            if (distance >= endp - inp) break;
            inp2 = inp + distance;
            sum += *inp2;
          }
          *fp++ = sum;
        } while (++inp < ihip);
      }
      fp = flop;                               /* now srch fbins for peak */
      for (fmaxp = fp, fmax = *fp; ++fp<fhip; )
        if (UNLIKELY(*fp > fmax)) {
          fmax = *fp;
          fmaxp = fp;
        }
      if (!p->playing) {
        if (fmax > p->threshon)         /* not playing & threshon? */
          p->playing = STARTING;        /*   prepare to turn on    */
        else goto output;
      }
      else {
        if (fmax < p->threshoff) {      /* playing & threshoff ? */
          goto silent;
        }
      }
      a = fmaxp>flop ? *(fmaxp-1) : FL(0.0);    /* calc a refined bin no */
      b = fmax;
      c = fmaxp<fhip-1 ? *(fmaxp+1) : FL(0.0);
      if (b < FL(2.0) * (a + c))
        denom = b + b - a - c;
      else denom = a + b + c;
      if (denom != FL(0.0))
        delta = FL(0.5) * (c - a) / denom;
      else delta = FL(0.0);
      realbin = (fmaxp - p->fundp + p->basebin) + delta;     /* get modified bin number  */
      kval = realbin / specp->nfreqs;           /*     & cvt to true decoct */

      if (p->playing == STARTING) {             /* STARTING mode:           */
        absdiff = FABS(kval - p->kvalsav);// < FL(0.0)) absdiff = -absdiff;
        cs_float count = absdiff * p->confact;
        confirms = !(count > FL(0.0)) ? 0 :
          (count < (INT32_MAX + 0.0) ? (int32_t)count : INT32_MAX); /* get interval dependency  */
        if (UNLIKELY(p->jmpcount < confirms)) {
          p->jmpcount += 1;               /* if not enough confirms,  */
          goto output;                    /*    must wait some more   */
        } else {
          p->playing = PLAYING;           /* else switch on playing   */
          p->jmpcount = 0;
          p->kval = kval;                 /*    but suppress interp   */
          p->kinc = FL(0.0);
        }
      } else {                                  /* PLAYING mode:            */
        absdiff = FABS(kval - p->kval);
        cs_float count = absdiff * p->confact;
        confirms = !(count > FL(0.0)) ? 0 :
          (count < (INT32_MAX + 0.0) ? (int32_t)count : INT32_MAX); /* get interval dependency  */
        if (p->jmpcount < confirms) {
          p->jmpcount += 1;               /* if not enough confirms,  */
          p->kinc = FL(0.0);              /*    must wait some more   */
        } else {
          p->jmpcount = 0;                /* else OK to jump interval */
          p->kval = kval;
        }
      }
      fmax += delta * (c - a) * FL(0.25); /* get modified amp */
      p->kavl = fmax;
    }
    goto output;
 silent:
    if (p->playing == PLAYING) p->kvalsav = p->kval;
    p->kval = p->kavl = p->kinc = p->kanc = FL(0.0);
    p->playing = 0;
 output:
    *p->koct = p->kval;                   /* output true decoct & amp */
    *p->kamp = p->kavl * FL(4.0);
    return OK;
 err1:
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("pitch: not initialised"));
}

/* Multiply and accumulate opcodes */

int32_t macset(CSOUND *csound, SUM *p)
{
    if (UNLIKELY((((int32_t)p->INOCOUNT)&1)==1)) {
      return csound->PerfError(csound, &(p->h),
                               "%s\n", Str("Must have even number of arguments in mac\n"));
    }
    return OK;
}

int32_t maca(CSOUND *csound, SUM *p)
{
    IGN(csound);
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t k, nsmps = CS_KSMPS;
    int32_t count=(int32_t) p->INOCOUNT, j;
    cs_float *ar = p->ar, **args = p->argums;

    if (UNLIKELY(offset)) memset(ar, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&ar[nsmps], '\0', early*sizeof(cs_float));
    }
    for (k=offset; k<nsmps; k++) {
      cs_float ans = FL(0.0);
      for (j=0; j<count; j +=2)
        ans += args[j][k] * args[j+1][k];
      ar[k] = ans;
    }
    return OK;
}

int32_t mac(CSOUND *csound, SUM *p)
{
    IGN(csound);
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t k, nsmps = CS_KSMPS;
    int32_t count=(int32_t) p->INOCOUNT, j;
    cs_float *ar = p->ar, **args = p->argums;
    if (UNLIKELY(offset)) memset(ar, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&ar[nsmps], '\0', early*sizeof(cs_float));
    }
    for (k=offset; k<nsmps; k++) {
      cs_float ans = FL(0.0);
      for (j=0; j<count; j +=2)
        ans += *args[j] * args[j+1][k];
      ar[k] = ans;
    }
    return OK;
}

typedef struct {
    RTCLOCK r;
    cs_double  counters[33];
    int32_t     running[33];
} CPU_CLOCK;

static void initClockStruct(CSOUND *csound, void **p)
{
    *p = csound->QueryGlobalVariable(csound, "readClock::counters");
    if (UNLIKELY(*p == NULL)) {
      csound->CreateGlobalVariable(csound, "readClock::counters",
                                           sizeof(CPU_CLOCK));
      *p = csound->QueryGlobalVariable(csound, "readClock::counters");
      csound->InitTimerStruct(&(((CPU_CLOCK*) (*p))->r));
    }
}

static inline CPU_CLOCK *getClockStruct(CSOUND *csound, void **p)
{
    if (UNLIKELY(*p == NULL))
      initClockStruct(csound, p);
    return (CPU_CLOCK*) (*p);
}

int32_t clockset(CSOUND *csound, CLOCK *p)
{
   IGN(csound);
    p->c = (int32_t)*p->cnt;
    if (UNLIKELY(p->c < 0 || p->c > 31))
      p->c = 32;
    return OK;
}

int32_t clockon(CSOUND *csound, CLOCK *p)
{
    CPU_CLOCK *clk = getClockStruct(csound, &(p->clk));
    if (LIKELY(!clk->running[p->c])) {
      clk->running[p->c] = 1;
      clk->counters[p->c] -= csound->GetCPUTime(&(clk->r));
    }
    return OK;
}

int32_t clockoff(CSOUND *csound, CLOCK *p)
{
    CPU_CLOCK *clk = getClockStruct(csound, &(p->clk));
    if (LIKELY(clk->running[p->c])) {
      clk->running[p->c] = 0;
      clk->counters[p->c] += csound->GetCPUTime(&(clk->r));
    }
    return OK;
}

int32_t clockread(CSOUND *csound, CLKRD *p)
{
    CPU_CLOCK *clk = getClockStruct(csound, &(p->clk));
    int32_t cnt = (int32_t) *p->a;
    if (UNLIKELY(cnt < 0 || cnt > 32)) cnt = 32;
    if (UNLIKELY(clk->running[cnt]))
      return csound->InitError(csound, "%s\n", Str("clockread: clock still running, "
                                           "call clockoff first"));
    /* result in ms */
#ifdef JPFF
    printf("readclock%d: %g\n", cnt, clk->counters[cnt]);
#endif
    *p->r = (cs_float) (clk->counters[cnt] * 1000.0);
    return OK;
}

int32_t scratchread(CSOUND *csound, SCRATCHPAD *p)
{
    int32_t index = CS_FLOAT2LRND(*p->index);
    if (index<0 || index>3)
      return csound->PerfError(csound, &(p->h),
                               "%s\n", Str("scratchpad index out of range"));
    *p->val = p->h.insdshead->scratchpad[index];
    return OK;
}

int32_t scratchwrite(CSOUND *csound, SCRATCHPAD *p)
{
    int32_t index = CS_FLOAT2LRND(*p->index);
    if (index<0 || index>3)
      return csound->PerfError(csound, &(p->h),
                               "%s\n", Str("scratchpad index out of range"));
    p->h.insdshead->scratchpad[index] = *p->val;
    return OK;
}


/* ************************************************************ */
/* Opcodes from Peter Neubäcker                                 */
/* ************************************************************ */

int32_t adsyntset(CSOUND *csound, ADSYNT *p)
{
    FUNC    *ftp;
    uint32_t     count;
    int32   *lphs;
    cs_double *fphs;

    p->inerr = 0;

    if (LIKELY((ftp = csound->FTFind(csound, p->ifn)) != NULL)) {
      p->ftp = ftp;
    }
    else {
      p->inerr = 1;
      return csound->InitError(csound, "%s\n", Str("adsynt: wavetable not found!"));
    }

    p->floatph = !(IS_POW_TWO(ftp->flen));

    count = (uint32_t)*p->icnt;
    if (UNLIKELY(count < 1))
      count = 1;
    p->count = count;

    if (LIKELY((ftp = csound->FTFind(csound, p->ifreqtbl)) != NULL)) {
      p->freqtp = ftp;
    }
    else {
      p->inerr = 1;
      return csound->InitError(csound, "%s\n", Str("adsynt: freqtable not found!"));
    }
    if (UNLIKELY(ftp->flen < count)) {
      p->inerr = 1;
      return csound->InitError(csound, "%s\n", Str(
                    "adsynt: partial count is greater than freqtable size!"));
    }

    if (LIKELY((ftp = csound->FTFind(csound, p->iamptbl)) != NULL)) {
      p->amptp = ftp;
    }
    else {
      p->inerr = 1;
      return csound->InitError(csound, "%s\n", Str("adsynt: amptable not found!"));
    }
    if (UNLIKELY(ftp->flen < count)) {
      p->inerr = 1;
      return csound->InitError(csound, "%s\n", Str(
                    "adsynt: partial count is greater than amptable size!"));
    }

    if (p->lphs.auxp==NULL || p->lphs.size < (size_t)sizeof(cs_double)*count)
      csound->AuxAlloc(csound, sizeof(cs_double)*count, &p->lphs);

    lphs = (int32*)p->lphs.auxp;
    fphs = (cs_double*)p->lphs.auxp;
    if (*p->iphs > 1) {
      do {
        if(p->floatph)
        *fphs++ = PHMOD1((csound->Rand31(csound->RandSeed31(csound)) - 1)/ 2147483645.0);
        else
         *lphs++ = ((int32) ((cs_float) ((cs_double)(csound->Rand31(csound->RandSeed31(csound)) - 1) / 2147483645.0)
                           * FMAXLEN)) & PHMASK;
      } while (--count);
    }
    else if (*p->iphs >= 0) {
      do {
        if(p->floatph)
        *fphs++ = *p->iphs;
        else
        *lphs++ = ((int32) (*p->iphs * FMAXLEN)) & PHMASK;
      } while (--count);
    }
    return OK;
}

int32_t adsynt(CSOUND *csound, ADSYNT *p)
{
    FUNC    *ftp, *freqtp, *amptp;
    cs_float   *ar, *ftbl, *freqtbl, *amptbl;
    cs_float    amp0, amp, cps0, cps, incf;
    cs_double   phsf, *fphs;
    int32    phs, inc, lobits;
    int32   *lphs;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    int32_t   c, count, flen = p->ftp->flen, floatph = p->floatph;

    if (UNLIKELY(p->inerr)) {
      return csound->PerfError(csound, &(p->h),
                               "%s\n", Str("adsynt: not initialised"));
    }
    ftp = p->ftp;
    ftbl = ftp->ftable;
    lobits = ftp->lobits;
    freqtp = p->freqtp;
    freqtbl = freqtp->ftable;
    amptp = p->amptp;
    amptbl = amptp->ftable;
    if(floatph) fphs = (cs_double*) p->lphs.auxp;
    else lphs = (int32*) p->lphs.auxp;

    cps0 = *p->kcps;
    amp0 = *p->kamp;
    count = p->count;

    ar = p->sr;
    memset(ar, 0, nsmps*sizeof(cs_float));
    if (UNLIKELY(early)) nsmps -= early;

    for (c=0; c<count; c++) {
      amp = amptbl[c] * amp0;
      cps = freqtbl[c] * cps0;
      if(!floatph) {
       inc = (int32) (cps * CS_SICVT);
       phs = lphs[c];
      } else {
      incf = (cps * CS_ONEDSR);
      phsf = fphs[c];
      }
      for (n=offset; n<nsmps; n++) {
        if(!floatph) {
        ar[n] += *(ftbl + (phs >> lobits)) * amp;
        phs += inc;
        phs &= PHMASK;
        } else {
          ar[n] += ftbl[(int32_t) (phsf*flen)]*amp;
          phsf = PHMOD1(incf+phsf);
        }
      }
      if(!floatph) lphs[c] = phs;
      else fphs[c] = phsf;
    }
    return OK;
}

int32_t hsboscset(CSOUND *csound, HSBOSC *p)
{
    FUNC        *ftp;
    int32_t         octcnt, i;

    if (LIKELY((ftp = csound->FTFind(csound, p->ifn)) != NULL)) {
      p->ftp = ftp;
      if (UNLIKELY(*p->ioctcnt < 2))
        octcnt = 3;
      else
        octcnt = (int32_t)*p->ioctcnt;
      if (UNLIKELY(octcnt > 10))
        octcnt = 10;
      p->octcnt = octcnt;
      if (*p->iphs >= 0) {
        for (i=0; i<octcnt; i++)
          p->lphs[i] = ((int32)(*p->iphs * FMAXLEN)) & PHMASK;
      }
    }
    else p->ftp = NULL;
    if (LIKELY((ftp = csound->FTFind(csound, p->imixtbl)) != NULL)) {
      p->mixtp = ftp;
    }
    else p->mixtp = NULL;
    return OK;
}

int32_t hsboscil(CSOUND *csound, HSBOSC   *p)
{
    FUNC        *ftp, *mixtp;
    cs_float       fract, v1, amp0, amp, *ar, *ftab, *mtab;
    int32       phs, inc, lobits;
    int32       phases[10];
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    cs_float       tonal, bright, freq, ampscl;
    int32_t         octcnt = p->octcnt;
    cs_float       octstart, octoffs, octbase;
    int32_t         octshift, i, mtablen;
    cs_float       hesr = CS_ESR / FL(2.0);

    ftp = p->ftp;
    mixtp = p->mixtp;
    if (UNLIKELY(ftp==NULL || mixtp==NULL)) {
      return csound->PerfError(csound, &(p->h),
                               "%s\n", Str("hsboscil: not initialised"));
    }

    tonal = *p->ktona;
    tonal -= MYFLOOR(tonal);
    bright = *p->kbrite - tonal;
    octstart = bright - (cs_float)octcnt * FL(0.5);
    octbase = MYFLOOR(MYFLOOR(octstart) + FL(1.5));
    octoffs = octbase - octstart;

    mtab = mixtp->ftable;
    mtablen = mixtp->flen;
    freq = *p->ibasef * POWER(FL(2.0), tonal + octbase);

    ampscl = mtab[(int32_t)((1.0 / (cs_float)octcnt) * mtablen)];
    amp = mtab[(int32_t)((octoffs / (cs_float)octcnt) * mtablen)];
    if ((amp - p->prevamp) > (ampscl * FL(0.5)))
      octshift = 1;
    else if ((amp - p->prevamp) < (-(ampscl * FL(0.5))))
      octshift = -1;
    else
      octshift = 0;
    p->prevamp = amp;

    ampscl = FL(0.0);
    for (i=0; i<octcnt; i++) {
      phases[i] = p->lphs[(i+octshift+100*octcnt) % octcnt];
      ampscl += mtab[(int32_t)(((cs_float)i / (cs_float)octcnt) * mtablen)];
    }

    amp0 = *p->kamp / ampscl;
    lobits = ftp->lobits;
    ar = p->sr;
    memset(ar, 0, nsmps*sizeof(cs_float));
    if (UNLIKELY(early)) nsmps -= early;

    for (i=0; i<octcnt; i++) {
      phs = phases[i];
      amp = mtab[(int32_t)((octoffs / (cs_float)octcnt) * mtablen)] * amp0;
      if (UNLIKELY(freq > hesr))
        amp = FL(0.0);
      inc = (int32)(freq * CS_SICVT);
      for (n=offset; n<nsmps; n++) {
        fract = PFRAC(phs);
        ftab = ftp->ftable + (phs >> lobits);
        v1 = *ftab++;
        ar[n] += (v1 + (*ftab - v1) * fract) * amp;
        phs += inc;
        phs &= PHMASK;
      }
      p->lphs[i] = phs;

      octoffs += FL(1.0);
      freq *= FL(2.0);
    }
    return OK;
}

int32_t pitchamdfset(CSOUND *csound, PITCHAMDF *p)
{
    cs_float srate, downs;
    int32  size, minperi, maxperi, downsamp, upsamp;
    size_t msize, bufsize;
    cs_double minperiod, maxperiod, period, requested, blocksize, maxmedian;
    uint32_t interval;
    uint32_t nsmps = CS_KSMPS;

    p->inerr = 1;

    downs = *p->idowns;
    if (UNLIKELY(!(downs >= -(INT32_MAX + 0.0) + 1 &&
                   downs <= (INT32_MAX + 0.0) - 1)))
      return csound->InitError(csound, Str("pitchamdf: invalid resampling factor\n"));
    if (downs < (-FL(1.9))) {
      upsamp = (int32_t)CS_FLOAT2LONG((-downs));
      downsamp = 0;
      srate = CS_ESR * (cs_float)upsamp;
    }
    else {
      downsamp = (int32_t)CS_FLOAT2LONG(downs);
      if (UNLIKELY(downsamp < 1))
        downsamp = 1;
      srate = CS_ESR / (cs_float)downsamp;
      upsamp = 0;
    }

    if (UNLIKELY(!(*p->imincps > 0 && *p->imaxcps > *p->imincps)))
      return csound->InitError(csound, Str("pitchamdf: invalid frequency range\n"));
    minperiod = (cs_double)srate / *p->imaxcps;
    maxperiod = 0.5 + (cs_double)srate / *p->imincps;
    if (UNLIKELY(!(minperiod >= 1 && maxperiod < (INT32_MAX + 0.0))))
      return csound->InitError(csound, Str("pitchamdf: frequency range is too wide\n"));
    minperi = (int32_t)minperiod;
    maxperi = (int32_t)maxperiod;
    if (UNLIKELY(maxperi <= minperi)) {
      return csound->InitError(csound,
                               "%s\n", Str("pitchamdf: frequency range has no distinct periods"));
    }

    if (*p->iexcps < 1)
        requested = maxperi;
    else
        requested = (cs_double)srate / *p->iexcps;
    if (UNLIKELY(!(requested >= 0 && requested < (INT32_MAX + 0.0))))
      return csound->InitError(csound, Str("pitchamdf: invalid analysis interval\n"));
    /* At least one control block, measured at the resampled rate. */
    blocksize = downsamp ? ceil((cs_double)nsmps / downsamp) :
      (cs_double)nsmps * upsamp;
    if (requested < blocksize)
      requested = blocksize;
    if (UNLIKELY(requested > INT32_MAX - maxperi))
      return csound->InitError(csound, Str("pitchamdf: analysis window is too large\n"));
    interval = (uint32_t)requested;

    size = maxperi + interval;
    if (UNLIKELY((size_t)size > SIZE_MAX / sizeof(cs_float)))
      return csound->InitError(csound, Str("pitchamdf: analysis window is too large\n"));
    bufsize = sizeof(cs_float) * (size_t)size;

    p->srate = srate;
    p->downsamp = downsamp;
    p->upsamp = upsamp;
    p->minperi = minperi;
    p->maxperi = maxperi;
    p->size = size;
    p->readp = 0;
    p->index = 0;
    p->lastval = FL(0.0);
    if (*p->icps < 1)
        p->peri = minperi + (maxperi - minperi) / 2;
    else {
      period = (cs_double)srate / *p->icps;
      if (UNLIKELY(!(period >= minperi && period < (cs_double)maxperi + 1)))
        return csound->InitError(csound, Str("pitchamdf: initial pitch is outside the range\n"));
      p->peri = (int32_t)period;
    }

    /* Three arrays share each median allocation; validate before rounding. */
    maxmedian = (cs_double)(SIZE_MAX / sizeof(cs_float) / 3 - 1) / 2;
    if (maxmedian > ((INT32_MAX + 0.0) - 3) / 6)
      maxmedian = ((INT32_MAX + 0.0) - 3) / 6;
    if (UNLIKELY(!(*p->irmsmedi < maxmedian && *p->imedi < maxmedian)))
      return csound->InitError(csound, Str("pitchamdf: median window is too large\n"));

    if (*p->irmsmedi < 1)
        p->rmsmedisize = 0;
    else
      p->rmsmedisize = ((int32_t)CS_FLOAT2LONG(*p->irmsmedi))*2+1;
    p->rmsmediptr = 0;

    if (p->rmsmedisize) {
      msize = (size_t)p->rmsmedisize * 3 * sizeof(cs_float);
      if (p->rmsmedian.auxp==NULL || p->rmsmedian.size < (size_t)msize)
        csound->AuxAlloc(csound, msize, &p->rmsmedian);
      else {
        memset(p->rmsmedian.auxp, 0, msize);
      }
    }

    if (*p->imedi < 1)
      p->medisize = 0;
    else
      p->medisize = (int32_t)CS_FLOAT2LONG(*p->imedi)*2+1;
    p->mediptr = 0;

    if (p->medisize) {
      msize = (size_t)p->medisize * 3 * sizeof(cs_float);
      if (p->median.auxp==NULL || p->median.size < (size_t)msize)
        csound->AuxAlloc(csound, (size_t)msize, &p->median);
      else {
        memset(p->median.auxp, 0, msize);
      }
    }

    if (p->buffer.auxp==NULL || p->buffer.size < (size_t)bufsize) {
      csound->AuxAlloc(csound, bufsize, &p->buffer);
    }
    else
      memset(p->buffer.auxp, 0, bufsize);
    p->inerr = 0;
    return OK;
}

#define SWAP(a,b) temp=(a);(a)=(b);(b)=temp

static cs_float medianvalue(uint32 n, cs_float *vals)
{   /* vals must point to 1 below relevant data! */
    uint32 i, ir, j, l, mid;
    uint32 k = (n + 1) / 2;
    cs_float a, temp;

    l = 1;
    ir = n;
    while (1) {
      if (ir <= l+1) {
        if (ir == l+1 && vals[ir] < vals[l]) {
          SWAP(vals[l], vals[ir]);
        }
        return vals[k];
      }
      else {
        mid = (l+ir) >> 1;
        SWAP(vals[mid], vals[l+1]);
        if (vals[l+1] > vals[ir]) {
          SWAP(vals[l+1], vals[ir]);
        }
        if (vals[l] > vals[ir]) {
          SWAP(vals[l], vals[ir]);
        }
        if (vals[l+1] > vals[l]) {
          SWAP(vals[l+1], vals[l]);
        }
        i = l + 1;
        j = ir;
        a = vals[l];
        while (1) {
          do i++; while (vals[i] < a);
          do j--; while (vals[j] > a);
          if (UNLIKELY(j < i)) break;
          SWAP(vals[i], vals[j]);
        }
        vals[l] = vals[j];
        vals[j] = a;
        if (j >= k) ir = j-1;
        if (j <= k) l = i;
      }
    }
}
#undef SWAP

int32_t pitchamdf(CSOUND *csound, PITCHAMDF *p)
{
    cs_float *buffer = (cs_float*)p->buffer.auxp;
    cs_float *rmsmedian = (cs_float*)p->rmsmedian.auxp;
    int32  rmsmedisize = p->rmsmedisize;
    int32  rmsmediptr = p->rmsmediptr;
    cs_float *median = (cs_float*)p->median.auxp;
    int32  medisize = p->medisize;
    int32  mediptr = p->mediptr;
    int32  size = p->size;
    int32  index = p->index;
    int32  minperi = p->minperi;
    int32  maxperi = p->maxperi;
    cs_float *asig = p->asig;
    cs_float  srate = p->srate;
    int32  peri = p->peri;
    int32  upsamp = p->upsamp;
    cs_float  upsmp = (cs_float)upsamp;
    cs_float  lastval = p->lastval;
    cs_float  newval, delta;
    int64_t readp = p->readp + (int64_t)p->h.insdshead->ksmps_offset;
    int32  interval = size - maxperi;
    int32_t    nsmps = CS_KSMPS - p->h.insdshead->ksmps_no_end;
    int32_t    i;
    int32  i1, i2;
    cs_float  val, rms;
    cs_double sum;
    cs_float  acc, accmin, diff;

    if (UNLIKELY(p->inerr)) {
      return csound->PerfError(csound, &(p->h),
                               "%s\n", Str("pitchamdf: not initialised"));
    }
    if (UNLIKELY(p->h.insdshead->ksmps_offset >= (uint32_t)nsmps))
      return OK;

    if (upsamp) {
      while (readp < nsmps) {
        cs_float sample = asig[readp++];
        delta = (sample-lastval) / upsmp;
        newval = lastval;
        lastval = sample;

        for (i=0; i<upsamp; i++) {
          newval += delta;
          buffer[index++] = newval;

          if (index == size) {
            peri = minperi;
            accmin = FL(0.0);
            for (i2 = 0; i2 < interval; ++i2) {
              diff = buffer[i2+minperi] - buffer[i2];
              if (diff > 0) accmin += diff;
              else          accmin -= diff;
            }
            for (i1 = minperi + 1; i1 <= maxperi; ++i1) {
              acc = FL(0.0);
              for (i2 = 0; i2 < interval; ++i2) {
                diff = buffer[i1+i2] - buffer[i2];
                if (diff > 0) acc += diff;
                else          acc -= diff;
              }
              if (acc < accmin) {
                accmin = acc;
                peri = i1;
              }
            }

            for (i1 = 0; i1 < maxperi; i1++)
              buffer[i1] = buffer[i1+interval];
            index = maxperi;

            if (medisize) {
              median[mediptr] = (cs_float)peri;
              for (i1 = 0; i1 < medisize; i1++)
                median[medisize+i1] = median[i1];

              median[medisize*2+mediptr] =
                medianvalue(medisize, &median[medisize-1]);
              peri = (int32)median[medisize*2 +
                                 ((mediptr+medisize/2+1) % medisize)];

              mediptr = (mediptr + 1) % medisize;
              p->mediptr = mediptr;
            }
          }
        }
      }
      readp = 0;
      p->lastval = lastval;
    }
    else {
      int32  downsamp = p->downsamp;
      while (readp < nsmps) {
        buffer[index++] = asig[readp];
        readp += downsamp;

        if (index == size) {
          peri = minperi;
          accmin = FL(0.0);
          for (i2 = 0; i2 < interval; ++i2) {
            diff = buffer[i2+minperi] - buffer[i2];
            if (diff > FL(0.0)) accmin += diff;
            else                accmin -= diff;
          }
          for (i1 = minperi + 1; i1 <= maxperi; ++i1) {
            acc = FL(0.0);
            for (i2 = 0; i2 < interval; ++i2) {
              diff = buffer[i1+i2] - buffer[i2];
              if (diff > FL(0.0)) acc += diff;
              else                acc -= diff;
            }
            if (acc < accmin) {
              accmin = acc;
              peri = i1;
            }
          }

          for (i1 = 0; i1 < maxperi; i1++)
            buffer[i1] = buffer[i1+interval];
          index = maxperi;

          if (medisize) {
            median[mediptr] = (cs_float)peri;
            for (i1 = 0; i1 < medisize; i1++)
              median[medisize+i1] = median[i1];

            median[medisize*2+mediptr] =
              medianvalue(medisize, &median[medisize-1]);
            peri = (int32)median[medisize*2 +
                               ((mediptr+medisize/2+1) % medisize)];

            mediptr = (mediptr + 1) % medisize;
            p->mediptr = mediptr;
          }
        }
      }
      readp -= nsmps;
    }
    /* The buffer is linear history; samples before note onset are zero. */
    sum = 0.0;
    for (i1 = (index > peri ? index - peri : 0); i1 < index; i1++) {
      val = buffer[i1];
      sum += (cs_double)val * (cs_double)val;
    }
    if (UNLIKELY(peri==0))      /* How xould thus happen??? */
      rms = FL(0.0);
    else
      rms = (cs_float)sqrt(sum / (cs_double)peri);
    if (rmsmedisize) {
      rmsmedian[rmsmediptr] = rms;
      for (i1 = 0; i1 < rmsmedisize; i1++)
        rmsmedian[rmsmedisize+i1] = rmsmedian[i1];

      rmsmedian[rmsmedisize*2+rmsmediptr] =
        medianvalue(rmsmedisize, &rmsmedian[rmsmedisize-1]);
      rms = rmsmedian[rmsmedisize*2 +
                     ((rmsmediptr+rmsmedisize/2+1) % rmsmedisize)];

      rmsmediptr = (rmsmediptr + 1) % rmsmedisize;
      p->rmsmediptr = rmsmediptr;
    }

    if (UNLIKELY(peri==0)) {
      *p->kcps = FL(0.0);
    }
    else
      *p->kcps = srate / (cs_float)peri;
    *p->krms = rms;
    p->index = index;
    p->peri = peri;
    /* The remainder is smaller than the int32_t downsampling factor. */
    p->readp = (int32_t)readp;
    return OK;
}

/*==================================================================*/
/* phasorbnk                                                        */
/*==================================================================*/

/* Each bank keeps an exact binary phase through cancellation and wraps. */
static int32_t phasorbnkStep(CS_PHASE *step, cs_double increment)
{
    if (increment >= FL(1.0) || increment <= -FL(1.0)) {
      cs_double whole;
      increment = cs_modf(increment, &whole);
    }
    return csPhaseSplit(step, increment);
}

#define PHASORBNK_OUTPUT(phase) do {                                       \
    cs_float value = (cs_float)csPhaseValue(&curphs[index]);               \
    (phase) = value == FL(1.0) ? FL(0.0) : value;                           \
  } while (0)

int32_t phsbnkset(CSOUND *csound, PHSORBNK *p)
{
    cs_double  phs;
    int32_t    n, count;
    CS_PHASE *curphs;

    /* A strict bound also rejects INT32_MAX rounded up in float. */
    if (UNLIKELY(!(*p->icnt < FL(2147483647.0))))
      return csound->InitError(csound, "%s\n", Str("phasorbnk: invalid bank size"));
    count = *p->icnt < FL(2.0) ? 2 : (int32_t)CS_FLOAT2LONG(*p->icnt);
    if (UNLIKELY((size_t)count > SIZE_MAX / sizeof(CS_PHASE)))
      return csound->InitError(csound, "%s\n", Str("phasorbnk: bank size too large"));

    size_t bytes = sizeof(CS_PHASE)*(size_t)count;
    if (p->curphs.auxp==NULL || p->curphs.size < bytes) {
      /* AuxAlloc clears a resized buffer, even when initialization is skipped. */
      CS_PHASE *saved = NULL;
      size_t oldBytes = sizeof(CS_PHASE)*(size_t)p->count;
      if (*p->iphs < FL(0.0) && p->curphs.auxp != NULL) {
        saved = csound->Malloc(csound, oldBytes);
        memcpy(saved, p->curphs.auxp, oldBytes);
      }
      csound->AuxAlloc(csound, bytes, &p->curphs);
      if (saved != NULL) {
        memcpy(p->curphs.auxp, saved, oldBytes);
        csound->Free(csound, saved);
      }
    }
    else if (*p->iphs < FL(0.0) && count > p->count) {
      memset((CS_PHASE*)p->curphs.auxp + p->count, 0,
             sizeof(CS_PHASE)*(size_t)(count - p->count));
    }

    curphs = (CS_PHASE*)p->curphs.auxp;
    if (*p->iphs > 1) {
      for (n=0; n<count;n++) {
        phs = (cs_double) rand_31(csound) / (cs_double)2147483645;
        CS_PHASE_SET(curphs[n], phs < FL(1.0) ? phs : FL(0.0));
      }
    }
    else if ((phs = *p->iphs) >= 0) {
      if (phs == 1.0) phs = 0.0;
      CS_PHASE phase;
      CS_PHASE_SET(phase, phs);
      for (n=0; n<count;n++) curphs[n] = phase;
    }
    p->count = count;
    return OK;
}

int32_t kphsorbnk(CSOUND *csound, PHSORBNK *p)
{
    CS_PHASE step;
    CS_PHASE *curphs = (CS_PHASE*)p->curphs.auxp;
    cs_float   cps;
    int32_t     index;

    if (UNLIKELY(curphs == NULL)) {
      return csound->PerfError(csound, &(p->h),
                               "%s\n", Str("phasorbnk: not initialised"));
    }

    if (UNLIKELY(!(*p->kindx >= FL(0.0) && (cs_double)*p->kindx < p->count))) {
      *p->sr = FL(0.0);
      return csound->PerfError(csound, &p->h, "%s\n", Str("phasorbnk: invalid index"));
    }
    index = (int32_t)*p->kindx;

    /* Read the frequency before the output can overwrite it. */
    cps = *p->xcps;
    const int32_t negative = phasorbnkStep(&step, cps * CS_ONEDKR);
    PHASORBNK_OUTPUT(*p->sr);
    csPhaseAdvance(&curphs[index], &step, negative);
    return OK;
}

int32_t phsorbnk(CSOUND *csound, PHSORBNK *p)
{
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    cs_float   *rs;
    CS_PHASE step;
    CS_PHASE *curphs = (CS_PHASE*)p->curphs.auxp;
    int32_t     index;

    if (UNLIKELY(curphs == NULL)) {
      return csound->PerfError(csound, &(p->h),
                               "%s\n", Str("phasorbnk: not initialised"));
    }

    if (UNLIKELY(!(*p->kindx >= FL(0.0) && (cs_double)*p->kindx < p->count))) {
      memset(p->sr, 0, nsmps*sizeof(cs_float));
      return csound->PerfError(csound, &p->h, "%s\n", Str("phasorbnk: invalid index"));
    }
    index = (int32_t)*p->kindx;

    rs = p->sr;
    if (UNLIKELY(offset)) memset(rs, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&rs[nsmps], '\0', early*sizeof(cs_float));
    }
    if (IS_ASIG_ARG(p->xcps)) {
      cs_float *cps = p->xcps;
      for (n=offset; n<nsmps; n++) {
        const int32_t negative = phasorbnkStep(&step, cps[n] * CS_ONEDSR);
        PHASORBNK_OUTPUT(rs[n]);
        csPhaseAdvance(&curphs[index], &step, negative);
      }
    }
    else {
      const int32_t negative = phasorbnkStep(&step, *p->xcps * CS_ONEDSR);
#if defined(USE_FLOAT) && defined(BARE_METAL) && defined(__GNUC__) && \
    !defined(__clang__) && defined(__riscv_float_abi_single) && __riscv_xlen == 32
      CS_PHASE *phase = &curphs[index];
      /* One word is already an exact phase on the 2^-32 grid. Unsigned
         addition wraps without touching any lower phase words. */
      if (phase->used <= 1 && step.used <= 1) {
        uint32_t word = phase->words[0];
        const uint32_t stride = step.used == 0 ? 0 :
          (negative ? 0U - step.words[0] : step.words[0]);
        for (n = offset; n < nsmps; ++n) {
          cs_double value;
          /* Match the phase accumulator's round-to-nearest-even conversion. */
          __asm__("fcvt.s.wu %0, %1, rne" : "=f" (value) : "r" (word));
          value *= FL(0x1p-32);
          rs[n] = value == FL(1.0) ? FL(0.0) : value;
          word += stride;
        }
        phase->words[0] = word;
        phase->used = word != 0;
        return OK;
      }
#endif
      for (n=offset; n<nsmps; n++) {
        PHASORBNK_OUTPUT(rs[n]);
        csPhaseAdvance(&curphs[index], &step, negative);
      }
    }
    return OK;
}

#undef PHASORBNK_OUTPUT

/* Opcodes from rasmus ekman */

/* pinkish: Two methods for pink-type noise generation
   The Moore/Gardner method, coded by Phil Burke, optimised by James McCartney;
   Paul Kellet's  -3dB/octave white->pink filter bank, "refined" version;
   Paul Kellet's  -3dB/octave white->pink filter bank, "economy" version

   The Moore/Gardner method output seems to have bumps in the low-mid and
   mid-high ranges.
   The Kellet method (refined) has smooth spectrum, but goes up slightly
   at the far high end.
 */

#define GARDNER_PINK        FL(0.0)
#define KELLET_PINK         FL(1.0)
#define KELLET_CHEAP_PINK   FL(2.0)

int32_t GardnerPink_init(CSOUND *csound, PINKISH *p);
int32_t GardnerPink_perf(CSOUND *csound, PINKISH *p);

int32_t pinkset(CSOUND *csound, PINKISH *p)
{
        /* Check valid method */
    if (UNLIKELY(*p->imethod != GARDNER_PINK && *p->imethod != KELLET_PINK
                 && *p->imethod != KELLET_CHEAP_PINK)) {
      return csound->InitError(csound, "%s\n", Str("pinkish: Invalid method code"));
    }
    /* User range scaling can be a- or k-rate for Gardner, a-rate only
       for filter */
    if (IS_ASIG_ARG(p->xin)) {
      p->ampinc = 1;
    }
    else {
      /* Cannot accept k-rate input with filter method */
      if (UNLIKELY(*p->imethod != FL(0.0))) {
        return csound->InitError(csound, "%s\n", Str(
                      "pinkish: Filter method requires a-rate (noise) input"));
      }
      p->ampinc = 0;
    }
    /* Unless we're reinitializing a tied note, zero coefs */
    if (*p->iskip == FL(0.0)) {
      if (*p->imethod == GARDNER_PINK)
        return GardnerPink_init(csound,p);
      else                                      /* Filter method */
        p->b0 = p->b1 = p->b2 = p->b3 = p->b4 = p->b5 = p->b6 = FL(0.0);
    }
    return OK;
}

int32_t pinkish(CSOUND *csound, PINKISH *p)
{
    cs_float       *aout, *ain;
    cs_double      c0, c1, c2, c3, c4, c5, c6, nxtin, nxtout;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    aout = p->aout;
    ain = p->xin;
    if (UNLIKELY(offset)) memset(aout, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&aout[nsmps], '\0', early*sizeof(cs_float));
    }
    if (*p->imethod == GARDNER_PINK) {  /* Gardner method (default) */
      GardnerPink_perf(csound,p);
    }
    else if (*p->imethod == KELLET_PINK) {
      /* Paul Kellet's "refined" pink filter */
      /* Get filter states */
      c0 = p->b0; c1 = p->b1; c2 = p->b2;
      c3 = p->b3; c4 = p->b4; c5 = p->b5; c6 = p->b6;
      for (n=offset;n<nsmps;n++) {
        nxtin = (cs_double)ain[n];
        c0 = c0 * 0.99886 + nxtin * 0.0555179;
        c1 = c1 * 0.99332 + nxtin * 0.0750759;
        c2 = c2 * 0.96900 + nxtin * 0.1538520;
        c3 = c3 * 0.86650 + nxtin * 0.3104856;
        c4 = c4 * 0.55000 + nxtin * 0.5329522;
        c5 = c5 * -0.7616 - nxtin * 0.0168980;
        nxtout = c0 + c1 + c2 + c3 + c4 + c5 + c6 + nxtin * 0.5362;
        aout[n] = (cs_float)(nxtout * 0.11);       /* (roughly) compensate for gain */
        c6 = nxtin * 0.115926;
      }
      /* Store back filter coef states */
      p->b0 = c0; p->b1 = c1; p->b2 = c2;
      p->b3 = c3; p->b4 = c4; p->b5 = c5; p->b6 = c6;
    }
    else if (*p->imethod == KELLET_CHEAP_PINK) {
      /* Get filter states */
      c0 = p->b0; c1 = p->b1; c2 = p->b2;

      for (n=offset;n<nsmps;n++) {      /* Paul Kellet's "economy" pink filter */
        nxtin = (cs_double)ain[n];
        c0 = c0 * 0.99765 + nxtin * 0.0990460;
        c1 = c1 * 0.96300 + nxtin * 0.2965164;
        c2 = c2 * 0.57000 + nxtin * 1.0526913;
        nxtout = c0 + c1 + c2 + nxtin * 0.1848;
        aout[n] = (cs_float)(nxtout * 0.11);       /* (roughly) compensate for gain */
      }

      /* Store back filter coef states */
      p->b0 = c0; p->b1 = c1; p->b2 = c2;
    }
    return OK;
}

/************************************************************/
/*
        GardnerPink_init() and GardnerPink_perf()

        Generate Pink Noise using Gardner method.
        Optimization suggested by James McCartney uses a tree
        to select which random value to replace.

    x x x x x x x x x x x x x x x x
     x   x   x   x   x   x   x   x
       x       x       x       x
           x               x
                   x

    Tree is generated by counting trailing zeros in an increasing index.
        When the index is zero, no random number is selected.

    Author: Phil Burk, http://www.softsynth.com

        Revision History:
                Csound version by rasmus ekman May 2000
                Several changes, some marked "(re)"

    Copyright 1999 Phil Burk - No rights reserved.
*/

/************************************************************/

/* Yet another pseudo-random generator. Could probably be changed
   for any of the other available ones in Csound */

#define PINK_RANDOM_BITS       (24)
/* Left-shift one bit less 24 to allow negative values (re) */
#define PINK_RANDOM_SHIFT      (7)

/* Calculate pseudo-random 32 bit number based on linear congruential method. */
static int32 GenerateRandomNumber(uint32 randSeed)
{
    randSeed = ((uint32_t) randSeed * 196314165U) + 907633515UL;
    return (int32) ((int32_t) ((uint32_t) randSeed));
}

/************************************************************/

/* Set up for user-selected number of bands of noise generators. */
int32_t GardnerPink_init(CSOUND *csound, PINKISH *p)
{
    int32_t i;
    cs_float pmax;
    int32 numRows;

    /* Set number of rows to use (default to 20) */
    if (*p->iparam1 >= 4 && *p->iparam1 <= GRD_MAX_RANDOM_ROWS)
      p->grd_NumRows = (int32)*p->iparam1;
    else {
      p->grd_NumRows = 20;
      /* Warn if user tried but failed to give sensible number */
      if (UNLIKELY(*p->iparam1 != FL(0.0)))
        csound->Warning(csound, Str("pinkish: Gardner method requires 4-%d bands. "
                                    "Default %"PRIi32" substituted for %g.\n"),
                        GRD_MAX_RANDOM_ROWS, p->grd_NumRows,
                        (cs_double) *p->iparam1);
    }

    /* Seed random generator by user value or by time (default) */
    if (*p->iseed != FL(0.0)) {
      cs_double seed = *p->iseed;
      if (UNLIKELY(!isfinite(seed)))
        return csound->InitError(csound, "%s\n", Str("pinkish: invalid seed"));
      if (seed > -1.0 && seed < 1.0)
        seed *= 2147483648.0;
      /* Convert the truncated seed modulo 2^32, including negative seeds. */
      seed = fmod(trunc(seed), 4294967296.0);
      if (seed < 0.0) seed += 4294967296.0;
      p->randSeed = (uint32_t) seed;
    }
    else p->randSeed = (uint32) csound->GetRandomSeedFromTime();

    numRows = p->grd_NumRows;
    p->grd_Index = 0;
    p->grd_IndexMask = UINT32_MAX >> (32 - numRows);

    /* Calculate reasonable maximum signed random value. */
    /* Tweaked to get sameish peak value over all numRows values (re) */
    pmax = (cs_float)((numRows + 30) * (1<<(PINK_RANDOM_BITS-2)));
    p->grd_Scalar = FL(1.0) / pmax;

/* Warm up by filling all rows (re) (original zeroed all rows, and runningSum) */
    {
      int32 randSeed, newRandom, runningSum = 0;
      randSeed = p->randSeed;
      for (i = 0; i < numRows; i++) {
        randSeed = GenerateRandomNumber(randSeed);
        newRandom = randSeed >> PINK_RANDOM_SHIFT;
        runningSum += newRandom;
        p->grd_Rows[i] = newRandom;
      }
      p->grd_RunningSum = runningSum;
      p->randSeed = randSeed;
    }
    return OK;
}

/* Generate numRows octave-spaced white bands and sum to pink noise. */
int32_t GardnerPink_perf(CSOUND *csound, PINKISH *p)
{
    IGN(csound);
    cs_float *aout, *amp, scalar;
    int32 *rows, randSeed, newRandom;
    uint32_t rowIndex, indexMask;
    int32 runningSum, sum, ampinc;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t n, nsmps = CS_KSMPS - p->h.insdshead->ksmps_no_end;

    aout        = p->aout;
    amp         = p->xin;
    ampinc      = p->ampinc;    /* Used to increment user amp if a-rate */
    if (ampinc) amp += offset;
    scalar      = p->grd_Scalar;
    rowIndex    = p->grd_Index;
    indexMask   = p->grd_IndexMask;
    runningSum  = p->grd_RunningSum;
    rows        = &(p->grd_Rows[0]);
    randSeed    = p->randSeed;

    for (n=offset; n<nsmps;n++) {
      /* Increment and mask index. */
      rowIndex = (rowIndex + 1) & indexMask;

      /* If index is zero, do not update any random values. */
      if ( rowIndex != 0 ) {
        /* Determine how many trailing zeros in PinkIndex. */
        /* This algorithm will hang if n==0 so test first. */
        int32_t numZeros = 0;
        uint32_t n = rowIndex;
        while( (n & 1) == 0 ) {
          n = n >> 1;
          numZeros++;
        }

        /* Replace the indexed ROWS random value.
         * Subtract and add back to RunningSum instead of adding all
         * the random values together. Only one changes each time.
         */
        runningSum -= rows[numZeros];
        randSeed = GenerateRandomNumber(randSeed);
        newRandom = randSeed >> PINK_RANDOM_SHIFT;
        runningSum += newRandom;
        rows[numZeros] = newRandom;
      }

      /* Add extra white noise value. */
      randSeed = GenerateRandomNumber(randSeed);
      newRandom = randSeed >> PINK_RANDOM_SHIFT;
      sum = runningSum + newRandom;

      /* Scale to range of +/-p->xin (user-selected amp) */
      aout[n] = *amp * sum * scalar;
      amp += ampinc;            /* Increment if amp is a-rate */
    }

    p->grd_RunningSum = runningSum;
    p->grd_Index = rowIndex;
    p->randSeed = randSeed;
    return OK;
}

/* ************************************************************ */
/* A collection of clipping techniques    -- JPff               */
/* Method 0: Bram de Jong <Bram.DeJong@rug.ac.be>               */
/* x > a:  f(x) = a + (x-a)/(1+((x-a)/(1-a))^2)                 */
/* x > 1:  f(x) = (a+1)/2                                       */
/* JPff scaled this to a limit and a fraction                   */
/* Method 1:                                                    */
/* |x|<limit f(x) = limit * sin(pi x/(2*limit)                  */
/*           f(x) = limit * sign(x)                             */
/* Method 2:                                                    */
/* |x|<limit f(x) = limit * tanh(x/limit)/tanh(1)               */
/*           f(x) = limit * sign(x)                             */
/* ************************************************************ */

/* cs_float is either 32 or 64 bits wide. These helpers select and copy the
   sign through masks, which keeps the curves below branchless. */
#ifdef USE_DOUBLE
typedef uint64_t clip_bits;
#define CLIP_SIGN_BIT ((clip_bits)1 << 63)
#define CLIP_MAX_SCALE_EXP 1022
#else
typedef uint32_t clip_bits;
#define CLIP_SIGN_BIT ((clip_bits)1 << 31)
#define CLIP_MAX_SCALE_EXP 126
#endif

static inline cs_float clip_blend(clip_bits mask, cs_float if_true,
                                  cs_float if_false)
{
    clip_bits t, f, out;
    cs_float result;
    memcpy(&t, &if_true, sizeof t);
    memcpy(&f, &if_false, sizeof f);
    out = (t & mask) | (f & ~mask);
    memcpy(&result, &out, sizeof result);
    return result;
}

static inline cs_float clip_copy_sign(cs_float value, cs_float sign)
{
    clip_bits v, s;
    memcpy(&v, &value, sizeof v);
    memcpy(&s, &sign, sizeof s);
    v = (v & ~CLIP_SIGN_BIT) | (s & CLIP_SIGN_BIT);
    memcpy(&value, &v, sizeof value);
    return value;
}

static void clip_setup(CLIP *p)
{
    // Select the fallback before calculating its coefficients. Check the
    // range before converting so every unsupported value can use method 0. */
    cs_float method = *p->imethod;
    int32_t meth = (method >= FL(0.0) && method < FL(3.0))
      ? (int32_t)CS_FLOAT2LONG(method) : 0;
    p->meth = meth > 2 ? 0 : meth;
    p->arg = FABS(*p->iarg);
    p->lim = *p->limit;
    p->cmethod = method;
    p->climit = p->lim;
    p->cshape = *p->iarg;
    switch (p->meth) {
    case 0:                     /* Bram de Jong method */
      if (!(p->arg <= FL(1.0))) p->arg = FL(0.999);
      p->arg = p->lim * p->arg;
      p->k1 = p->lim - p->arg;
      p->k2 = p->arg + p->k1*FL(0.5);
      /* Scale k1 by a power of two so the curve can be evaluated with
         normal-range numbers. Forming 1/k1 directly would underflow when
         the limit is near the largest value of cs_float. */
      {
        int exp = 0, shift;
        frexp(p->k1, &exp);
        shift = -exp;
        if (shift > CLIP_MAX_SCALE_EXP)
          shift = CLIP_MAX_SCALE_EXP;
        else if (shift < -CLIP_MAX_SCALE_EXP)
          shift = -CLIP_MAX_SCALE_EXP;
        p->kscale = (cs_float)ldexp(1.0, shift);
        p->k1n = p->k1 * p->kscale;
        /* Evaluate the curve as a + d/(1 + (d/k1)^2). Keeping the
           reciprocal of k1n squared avoids a product whose intermediate
           can overflow when the limit is near the largest cs_float. */
        p->k1n2inv = p->k1n != FL(0.0)
          ? FL(1.0)/(p->k1n*p->k1n) : FL(0.0);
      }
      break;
    case 2:
      p->k1 = FL(1.0)/TANH(FL(1.0));
      break;
    }
}

int32_t clip_set(CSOUND *csound, CLIP *p)
{
    if (UNLIKELY(*p->limit < FL(0.0) || !isfinite(*p->limit)))
      return csound->InitError(csound, "%s\n",
                              Str("clip: limit must be finite and non-negative"));
    clip_setup(p);
    return OK;
}

/* The caller has made sure the coefficients in p and the
   limit match the current inputs. */
static void clip_process(CLIP *p, cs_float limit)
{
    cs_float *aout = p->aout, *ain = p->ain;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    cs_float a = p->arg, k1 = p->k1, k2 = p->k2;

    if (UNLIKELY(offset)) memset(aout, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&aout[nsmps], '\0', early*sizeof(cs_float));
    }
    switch (p->meth) {
    case 0: {                   /* Soft clip with division */
      /* k1 was scaled at setup so that the curve can be evaluated in
         normal-range units, without forming the reciprocal of a very large
         k1 (which fast-math would make subnormal). */
      cs_float kscale = p->kscale, k1n2inv = p->k1n2inv;
      for (n=offset;n<nsmps;n++) {
        cs_float x = ain[n];
        cs_float magnitude = FABS(x);
        // Make the loop branchless. This is the same as
        // a + d/(1 + (d/k1)^2), d and k1 scaled by kscale.
        cs_float distance = magnitude-a;
        cs_float scaled = distance*kscale;
        cs_float ratio2 = scaled*scaled*k1n2inv;
        /* Division by the bounded denominator keeps fast-math from
           forming distance*k1n2, which overflows for a limit near the
           largest cs_float. */
        cs_float soft = a + distance/(FL(1.0)+ratio2);
        clip_bits above = -(clip_bits)(magnitude > limit);
        clip_bits knee  = -(clip_bits)(magnitude > a);
        cs_float y = clip_blend(knee, soft, magnitude);
        y = clip_blend(above, k2, y);
        aout[n] = clip_copy_sign(y, x);
      }
      return;
    }
    case 1: {
      /* Keep fast-math from replacing this division with a multiplication by
         a reciprocal, which underflows for very large finite limits. */
      volatile cs_float limit_div = limit;
      for (n=offset;n<nsmps;n++) {
        cs_float x = ain[n];
        if (UNLIKELY(x>=limit))
            x = limit;
        else if (UNLIKELY(x<= -limit))
          x = -limit;
        else {
            /* Keep fast-math from reassociating the angle into
               (PI/2*x)/limit, whose numerator can overflow. */
            volatile cs_float normalized = x/limit_div;
            x = limit*SIN((PI_F*FL(0.5))*normalized);
        }
        aout[n] = x;
      }
      return;
    }
    case 2: {
      /* Keep fast-math from replacing this division with a multiplication by
         a reciprocal, which underflows for very large finite limits. */
      volatile cs_float limit_div = limit;
      for (n=offset;n<nsmps;n++) {
        cs_float x = ain[n];
        if (UNLIKELY(x>=limit))
          x = limit;
        else if (UNLIKELY(x<= -limit))
          x = -limit;
        else {
          /* Keep fast-math from forming limit*k1, which can overflow. */
          volatile cs_float normalized = k1*TANH(x/limit_div);
          x = limit*normalized;
        }
        aout[n] = x;
      }
      return;
    }
    }
}

/* i-rate inputs: the coefficients are fixed at init time. */
int32_t clip(CSOUND *csound, CLIP *p)
{
    IGN(csound);
    clip_process(p, p->lim);
    return OK;
}

/* k-rate inputs: the coefficients follow the k-rate values. */
int32_t clip_k(CSOUND *csound, CLIP *p)
{
    cs_float method = *p->imethod;
    cs_float limit = *p->limit;
    cs_float shape = *p->iarg;
    if (UNLIKELY(limit < FL(0.0) || !isfinite(limit)))
      return csound->PerfError(csound, &(p->h), "%s\n",
                              Str("clip: limit must be finite and non-negative"));
    /* The method, limit and shape are k-rate inputs. Rebuild the
       coefficients only when one of them changes. */
    if (UNLIKELY(method != p->cmethod || limit != p->climit ||
                 shape != p->cshape))
      clip_setup(p);
    clip_process(p, limit);
    return OK;
}

/* ********************************************************************** */
/* *************** IMPULSE ********************************************** */
/* ********************************************************************** */

int32_t impulse_set(CSOUND *csound, IMPULSE *p)
{
    cs_double delay = *p->offset;
    cs_double samples = delay < 0.0 ? -delay : delay * CS_ESR;
    if (UNLIKELY(!(samples < (cs_double)INT64_MAX)))
      return csound->InitError(csound, "%s\n", Str("mpulse: invalid initial delay"));
#if defined(USE_LRINT) || defined(MSVC)
    /* Preserve the initial-delay rounding used by CS_FLOAT2LONG. */
    samples = nearbyint(samples);
#endif
    p->next = (int64_t)samples;
    return OK;
}

int32_t impulse(CSOUND *csound, IMPULSE *p)
{
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n = offset, nsmps = CS_KSMPS - early;
    int64_t next = p->next, interval;
    cs_float *ar = p->ar;

    memset(ar, 0, CS_KSMPS*sizeof(cs_float));
    if (next < 0 || offset >= nsmps)
      return OK;
    if (next >= nsmps-offset) {
      p->next = next - (nsmps-offset);
      return OK;
    }

    /* Read the interval only in a block containing an impulse. */
    cs_double seconds = *p->freq;
    cs_double samples = seconds < 0.0 ? -seconds : seconds * CS_ESR;
    if (UNLIKELY(!(samples < (cs_double)INT64_MAX)))
      return csound->PerfError(csound, &p->h, "%s\n", Str("mpulse: invalid interval"));
    interval = (int64_t)samples;
    if (seconds != 0.0 && interval == 0)
      interval = 1; /* A nonzero interval cannot be shorter than one sample. */

    while (next < nsmps-n) {
      n += (uint32_t)next;
      ar[n++] = *p->amp;
      if (interval == 0) {
        p->next = -1; /* Zero interval means one impulse, with no countdown. */
        return OK;
      }
      next = interval - 1;
    }
    p->next = next - (nsmps-n);
    return OK;
}

/* ********************************************************************** */
/* Version of CMUSIC trans opcode                                         */
/* creates y0 + (y1 - y0) * (1 - exp( t*alpha )) / (1 - exp(alpha))       */
/* or                                                                     */
/*         y0 + (y1 - y0) * t if alpha is zero                            */
/* ********************************************************************** */
#ifdef USE_FLOAT
/* Keep the exact product through the old half-up sample rounding and the
   control-period truncation. Both inputs have 24-bit significands. */
static bool trnseg_release_count(cs_float duration, cs_float rate, bool audio,
                                 int32_t *count)
{
    *count = 0;
    if (duration <= FL(0.0))
      return true;
    if (UNLIKELY(!isfinite(duration)))
      return false;

    int dur_exp, rate_exp;
    const uint32_t dur_sig = (uint32_t)(frexpf(duration, &dur_exp) * 0x1p24f);
    const uint32_t rate_sig = (uint32_t)(frexpf(rate, &rate_exp) * 0x1p24f);
    const uint64_t product = (uint64_t)dur_sig * rate_sig;
    const int shift = 48 - dur_exp - rate_exp;
    if (shift >= 49)
      return true; /* Fewer than half a sample. */
    if (UNLIKELY(shift < 16))
      return false; /* At least 2^31 samples. */

    const uint32_t whole = (uint32_t)(product >> shift);
    const uint64_t rest = product - ((uint64_t)whole << shift);
    if (UNLIKELY(whole > MAXPOS - 1 || (whole == MAXPOS - 1 && rest != 0)))
      return false;
    *count = (int32_t)whole + (audio && (rest >> (shift - 1)) != 0);
    return true;
}

static void trnseg_coefficients(NSEG *segp, cs_float start, cs_float end,
                               cs_float curve, cs_float length, cs_float tail)
{
    segp->start = start;
    segp->span = end - start;
    segp->tail = tail;
    segp->inv_length = length > FL(0.0) ? FL(1.0) / length : FL(0.0);
    segp->curve = curve;
    segp->slope = FL(0.0);
    const cs_float bend = fabsf(curve);
    if (bend == FL(0.0) && length > FL(0.0)) {
      const cs_float slope = segp->span / length;
      if (isnormal(slope))
        segp->slope = slope;
    }
    else if (bend >= 0x1p-22f) {
      const cs_float norm = -expm1f(-bend);
      segp->inv_norm = FL(1.0) / norm;
      segp->midpoint = -log1pf(-FL(0.5) * norm);
      if (bend <= FL(80.0))
        segp->end_factor = expf(-bend) * segp->inv_norm;
    }
}

/* A wide span can overflow before multiplication even when the answer fits. */
static CS_NOINLINE cs_float trnseg_wide_mix(cs_float base, cs_float from,
                                          cs_float to, cs_float weight)
{
    CS_SMOOTH_ORDER
    CS_SMOOTH_ROUND(half_to, to * FL(0.5));
    CS_SMOOTH_ROUND(half_from, from * FL(0.5));
    CS_SMOOTH_ROUND(half_value, fmaf(half_to - half_from, weight,
                                   base * FL(0.5)));
    return half_value * FL(2.0);
}

#define TRNSEG_MIX(base, from, to, span, weight) \
    (LIKELY(isfinite(span)) ? (base) + (span) * (weight) \
                             : trnseg_wide_mix((base), (from), (to), (weight)))

static cs_float trnseg_linear(const NSEG *segp, cs_float base, cs_float t,
                             cs_float u)
{
    if (u < t && base == segp->start)
      return TRNSEG_MIX(segp->nxtpt, segp->nxtpt, segp->start, -segp->span, u);
    return TRNSEG_MIX(base, segp->start, segp->nxtpt, segp->span, t);
}

/* Apply a tiny exponential factor after scaling the endpoint span. This
   retains representable outputs even when the weight alone underflows. */
static cs_float trnseg_tiny_tail(cs_float from, cs_float to, cs_float span,
                                cs_float exponent, cs_float norm)
{
    CS_SMOOTH_ORDER
    if (exponent < FL(-194.0))
      return from;
    const cs_float factor = expf(exponent * FL(0.25));
    CS_SMOOTH_ROUND(scaled_to, to * factor);
    CS_SMOOTH_ROUND(scaled_from, from * factor);
    CS_SMOOTH_ROUND(first, isfinite(span) ? span * factor : scaled_to - scaled_from);
    CS_SMOOTH_ROUND(second, first * factor);
    CS_SMOOTH_ROUND(third, second * factor);
    return from + ((third * factor) * norm);
}

static CS_NOINLINE cs_float trnseg_curved(const NSEG *segp, cs_float t, cs_float u)
{
    const cs_float curve = segp->curve;
    const cs_float bend = fabsf(curve);
    if (u == FL(0.0) || (curve > FL(0.0) && u < FL(0.0)))
      return segp->nxtpt;
    if (bend < 0x1p-22f) {
      /* Keep the first-order correction separate from the linear weight.
         It can still matter when the linear part crosses zero. */
      CS_SMOOTH_ORDER
      CS_SMOOTH_ROUND(scaled_end, segp->nxtpt * curve);
      CS_SMOOTH_ROUND(scaled_start, segp->start * curve);
      const cs_float scaled_span = isfinite(segp->span) ? segp->span * curve
        : scaled_end - scaled_start;
      return trnseg_linear(segp, segp->start, t, u)
        - ((FL(0.5) * t * u) * scaled_span);
    }

    /* A positive curve runs backward from the endpoint. Use the closer
       endpoint so its small weight does not come from subtracting from one. */
    const bool reverse = curve > FL(0.0);
    const cs_float from = reverse ? segp->nxtpt : segp->start;
    const cs_float to = reverse ? segp->start : segp->nxtpt;
    const cs_float span = reverse ? -segp->span : segp->span;
    const cs_float distance = bend * (reverse ? u : t);
    const cs_float other = bend * (reverse ? t : u);
    if (distance <= segp->midpoint ||
        bend <= FL(64.0) || (bend <= FL(80.0) && other >= FL(0.125))) {
      const bool near_start = distance <= segp->midpoint;
      const cs_float argument = near_start ? -distance : other;
      const cs_float factor = near_start ? -segp->inv_norm : segp->end_factor;
      const cs_float weight = expm1f(argument) * factor;
      if (near_start)
        return TRNSEG_MIX(from, from, to, span, weight);
      return TRNSEG_MIX(to, to, from, -span, weight);
    }

    const cs_float exponent = other >= FL(0.0) ? -distance : -bend;
    const cs_float norm = (other >= FL(0.0) ? -expm1f(-other) : expm1f(other))
      * segp->inv_norm;
    if (UNLIKELY(exponent < FL(-64.0)))
      return trnseg_tiny_tail(to, from, -span, exponent, norm);
    const cs_float weight = expf(exponent) * norm;
    return TRNSEG_MIX(to, to, from, -span, weight);
}

#define TRNSEG_FLOAT_VALUE(value, segp, base, count, remaining) do { \
    const int32_t trn_remaining = (remaining); \
    const int32_t trn_elapsed = (count) - trn_remaining; \
    const cs_float trn_slope = (segp)->slope; \
    if (trn_slope != FL(0.0)) { \
      if (trn_remaining < trn_elapsed && (base) == (segp)->start) { \
        const cs_float u = (cs_float)trn_remaining + (segp)->tail; \
        (value) = (segp)->nxtpt - trn_slope * u; \
      } \
      else \
        (value) = (base) + trn_slope * (cs_float)trn_elapsed; \
    } \
    else if ((segp)->curve != FL(0.0)) { \
      const cs_float trn_inv_length = (segp)->inv_length; \
      const cs_float t = (cs_float)trn_elapsed * trn_inv_length; \
      const cs_float u = ((cs_float)trn_remaining + (segp)->tail) * trn_inv_length; \
      (value) = trnseg_curved((segp), t, u); \
    } \
    else { \
      const cs_float trn_inv_length = (segp)->inv_length; \
      const cs_float t = (cs_float)trn_elapsed * trn_inv_length; \
      const cs_float u = ((cs_float)trn_remaining + (segp)->tail) * trn_inv_length; \
      (value) = trnseg_linear((segp), (base), t, u); \
    } \
  } while (0)

static int32_t trnseg_plain_coefficients(CSOUND *csound, TRANSEG *p, NSEG *segp,
                                         cs_float dur, cs_float start,
                                         cs_float end, cs_float curve)
{
    const cs_float samples = dur * CS_ESR;
    const cs_float periods = dur * CS_EKR;
    if (UNLIKELY(isnan(samples) || samples >= 0x1p31f || periods >= 0x1p31f))
      return csound->InitError(csound, "%s\n", Str("transeg: invalid segment duration"));
    segp->acnt = samples > FL(0.0) ? (int32_t)CS_FLOAT2LONG(samples) : 0;
    segp->cnt = periods > FL(0.0) ? (int32_t)periods : 0;
    const bool audio = IS_ASIG_ARG(p->rslt);
    const cs_float length = audio ? samples : samples / (cs_float)CS_KSMPS;
    trnseg_coefficients(segp, start, end, curve, length,
                        length - (cs_float)(audio ? segp->acnt : segp->cnt));
    return OK;
}
#else
/* Positive curves run backward from the endpoint so all exponents stay
   nonpositive. expm1 preserves small curves without subtracting near equals. */
static void trnseg_coefficients(NSEG *segp, cs_float64 start, cs_float64 end,
                               cs_float64 curve, cs_float64 samples)
{
    segp->x = curve > 0.0 ? -curve : 0.0;
    segp->val = curve > 0.0 ? end : start;
    if (samples <= 0.0) {
      segp->alpha = segp->c1 = 0.0;
      return;
    }
    segp->alpha = curve / samples;
    if (curve == 0.0)
      segp->c1 = (end - start) / samples;
    else if (curve > 0.0)
      segp->c1 = (start - end) / -expm1(-curve);
    else
      segp->c1 = (end - start) / -expm1(curve);
}

/* A rounded segment length can advance a positive curve past its endpoint. */
#define TRNSEG_VALUE(p, segp) \
    ((segp)->val - (p)->curinc * \
     expm1((p)->curx < 0.0 ? (p)->curx : 0.0))
#endif

int32_t trnset(CSOUND *csound, TRANSEG *p)
{
    NSEG        *segp;
    int32_t         nsegs;
    cs_float       **argp, val;

    if (UNLIKELY(p->INOCOUNT%3!=1))
      return csound->InitError(csound, "%s\n", Str("Incorrect argument count in transeg"));
    nsegs = p->INOCOUNT / 3;            /* count segs & alloc if nec */
    if ((segp = (NSEG *) p->auxch.auxp) == NULL ||
        (uint32_t)p->auxch.size < nsegs*sizeof(NSEG)) {
      csound->AuxAlloc(csound, (int32)nsegs*sizeof(NSEG), &p->auxch);
      p->cursegp = segp = (NSEG *) p->auxch.auxp;
    }
#ifndef USE_FLOAT
    segp[nsegs-1].cnt = MAXPOS;       /* set endcount for safety */
    segp[nsegs-1].acnt = MAXPOS;       /* set endcount for safety */
#endif
    argp = p->argums;
    val = **argp++;
    if (**argp <= FL(0.0)) return OK; /* if idur1 <= 0, skip init  */
    p->curval = val;
    p->curcnt = 0;
    p->cursegp = segp - 1;            /* else setup null seg0 */
    p->segsrem = nsegs + 1;
#ifndef USE_FLOAT
    p->curx = FL(0.0);
#endif
    do {                              /* init each seg ..  */
      cs_float dur = **argp++;
      cs_float alpha = **argp++;
      cs_float nxtval = **argp++;
#ifdef USE_FLOAT
      if (trnseg_plain_coefficients(csound, p, segp, dur, val, nxtval, alpha) != OK)
        return NOTOK;
#else
      cs_float d = dur * CS_ESR;
      if ((segp->acnt = segp->cnt = (int32)CS_FLOAT2LONG(d)) < 0)
        segp->acnt = segp->cnt = 0;
      else
        segp->cnt = (int32)(dur * CS_EKR);
      segp->val = val;
      trnseg_coefficients(segp, val, nxtval, alpha, d);
#endif
      segp->nxtpt = nxtval;
      val = nxtval;
      segp++;
    } while (--nsegs);
    p->xtra = -1;
#ifndef USE_FLOAT
    p->alpha = ((NSEG*)p->auxch.auxp)[0].alpha;
    p->curinc = ((NSEG*)p->auxch.auxp)[0].c1;
#endif
    return OK;
}

int32_t trnset_bkpt(CSOUND *csound, TRANSEG *p)
{
    NSEG        *segp;
    int32_t         nsegs;
    cs_float       **argp, val;
    cs_float       totdur = FL(0.0);

    if (UNLIKELY(p->INOCOUNT%3!=1))
      return csound->InitError(csound, "%s\n", Str("Incorrect argument count in transegb"));
    nsegs = p->INOCOUNT / 3;            /* count segs & alloc if nec */
    if ((segp = (NSEG *) p->auxch.auxp) == NULL ||
        (uint32_t)p->auxch.size < nsegs*sizeof(NSEG)) {
      csound->AuxAlloc(csound, (int32)nsegs*sizeof(NSEG), &p->auxch);
      p->cursegp = segp = (NSEG *) p->auxch.auxp;
    }
#ifndef USE_FLOAT
    segp[nsegs-1].cnt = MAXPOS;       /* set endcount for safety */
#endif
    argp = p->argums;
    val = **argp++;
    if (**argp <= FL(0.0)) return OK; /* if idur1 <= 0, skip init  */
    p->curval = val;
    p->curcnt = 0;
    p->cursegp = segp - 1;            /* else setup null seg0 */
    p->segsrem = nsegs + 1;
#ifndef USE_FLOAT
    p->curx = FL(0.0);
#endif
    do {                              /* init each seg ..  */
      cs_float dur = **argp++;
      cs_float alpha = **argp++;
      cs_float nxtval = **argp++;
      dur -= totdur;
      totdur += dur;
#ifdef USE_FLOAT
      if (trnseg_plain_coefficients(csound, p, segp, dur, val, nxtval, alpha) != OK)
        return NOTOK;
#else
      cs_float d = dur * CS_ESR;
      if ((segp->acnt = segp->cnt = (int32)CS_FLOAT2LONG(d)) < 0)
        segp->acnt = segp->cnt = 0;
      else
        segp->cnt = (int32)(dur * CS_EKR);
      segp->val = val;
      trnseg_coefficients(segp, val, nxtval, alpha, d);
#endif
      segp->nxtpt = nxtval;
      val = nxtval;
      segp++;
    } while (--nsegs);
    p->xtra = -1;
#ifndef USE_FLOAT
    p->alpha = ((NSEG*)p->auxch.auxp)[0].alpha;
    p->curinc = ((NSEG*)p->auxch.auxp)[0].c1;
#endif
    return OK;
}

int32_t ktrnseg(CSOUND *csound, TRANSEG *p)
{
    *p->rslt = p->curval;               /* put the cur value    */
    if (UNLIKELY(p->auxch.auxp==NULL)) { /* RWD fix */
      return csound->PerfError(csound,&(p->h),
                        "%s\n", Str("Error: transeg not initialised (krate)\n"));
    }
    if (p->segsrem) {                   /* done if no more segs */
      if (--p->curcnt <= 0) {           /* if done cur segment  */
        NSEG *segp = p->cursegp;
      chk1:
        if (!(--p->segsrem))  {
          p->curval = segp->nxtpt;      /* advance the cur val  */
          return OK;
        }
        p->cursegp = ++segp;            /*   find the next      */
        if (!(p->curcnt = segp->cnt)) { /*   nonlen = discontin */
          p->curval = segp->nxtpt;      /*   poslen = new slope */
          goto chk1;
        }
#ifdef USE_FLOAT
        p->linear_start = p->curval;
#else
        p->curinc = segp->c1;
        p->alpha = segp->alpha;
        p->curx = segp->x;
#endif
      }
#ifdef USE_FLOAT
      const NSEG *segp = p->cursegp;
      TRNSEG_FLOAT_VALUE(p->curval, segp, p->linear_start, segp->cnt, p->curcnt - 1);
#else
      p->curx += (cs_float)CS_KSMPS*p->alpha;
      if (p->alpha == FL(0.0))
        p->curval += p->curinc*CS_KSMPS;   /* advance the cur val  */
      else
        p->curval = TRNSEG_VALUE(p, p->cursegp);
#endif
    }
    return OK;
}

int32_t trnseg(CSOUND *csound, TRANSEG *p)
{
#ifdef USE_FLOAT
    cs_float val;
#else
    cs_float64 val;
#endif
    cs_float *rs = p->rslt;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    NSEG        *segp = p->cursegp;
    if (UNLIKELY(p->auxch.auxp==NULL)) {
      return csound->PerfError(csound, &(p->h),
                               "%s\n", Str("transeg: not initialised (arate)\n"));
    }
    if (UNLIKELY(offset)) memset(rs, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&rs[nsmps], '\0', early*sizeof(cs_float));
    }
   val = p->curval;                      /* sav the cur value    */
   for (n=offset; n<nsmps; n++) {
    if (p->segsrem) {                     /* if no more segs putk */
      if (--p->curcnt <= 0) {             /*  if done cur segment */
        segp = p->cursegp;
      chk1:
        if (UNLIKELY(!--p->segsrem)) {    /*   if none left       */
          val = p->curval = segp->nxtpt;
          goto putk;                      /*      put endval      */
        }
        p->cursegp = ++segp;              /*   else find the next */
        if (!(p->curcnt = segp->acnt)) {
          val = p->curval = segp->nxtpt;  /*   nonlen = discontin */
          goto chk1;
        }                                 /*   poslen = new slope */
#ifdef USE_FLOAT
        p->linear_start = val;
#else
        p->curinc = segp->c1;
        p->alpha = segp->alpha;
        p->curx = segp->x;
#endif
        p->curval = val;
      }
#ifdef USE_FLOAT
      rs[n] = val;
      TRNSEG_FLOAT_VALUE(val, segp, p->linear_start, segp->acnt, p->curcnt - 1);
#else
      if (p->alpha == FL(0.0)) {
          rs[n] = val;
          val += p->curinc;
        }
      else {
          rs[n] = val;
          p->curx += p->alpha;
          val = TRNSEG_VALUE(p, segp);
       }
#endif
    }
    else{
    putk:
        rs[n] = val;
    }
   }
    p->curval = val;
    return OK;
}

/* MIDI aware version of transeg */
int32_t trnsetr(CSOUND *csound, TRANSEG *p)
{
    NSEG *segp;
    int32_t nsegs, release_periods;
    cs_float **argp = p->argums;
    int32_t audio = IS_ASIG_ARG(p->rslt);
#ifdef USE_FLOAT
    cs_float val;
#else
    cs_float64 val;
#endif

    if (UNLIKELY(p->INOCOUNT%3!=1))
      return csound->InitError(csound, "%s\n", Str("Incorrect argument count in transegr"));
    /* Skipping init must also preserve the release counts. */
    if (UNLIKELY(*argp[1] <= FL(0.0))) return OK;
    nsegs = p->INOCOUNT / 3;
    if ((segp = (NSEG *) p->auxch.auxp) == NULL ||
        (uint32_t)p->auxch.size < nsegs*sizeof(NSEG)) {
      csound->AuxAlloc(csound, (int32)nsegs*sizeof(NSEG), &p->auxch);
      segp = (NSEG *) p->auxch.auxp;
    }
    val = **argp++;
    p->curval = val;
    p->curcnt = 0;
    p->cursegp = segp - 1;
    p->segsrem = nsegs + 1;
#ifndef USE_FLOAT
    p->curx = 0.0;
#endif
    do {
#ifdef USE_FLOAT
      cs_float dur = **argp++;
      cs_float curve = **argp++;
      cs_float next = **argp++;
      if (UNLIKELY(!trnseg_release_count(dur, CS_ESR, true, &segp->acnt) ||
                   !trnseg_release_count(dur, CS_EKR, false, &segp->cnt)))
        return csound->InitError(csound, "%s\n", Str("transegr: invalid segment duration"));
      trnseg_coefficients(segp, val, next, curve,
                          (cs_float)(audio ? segp->acnt : segp->cnt), FL(0.0));
      segp->nxtpt = next;
#else
      cs_float64 dur = **argp++;
      cs_float64 curve = **argp++;
      cs_float next = **argp++;
      cs_float64 samples = dur * CS_ESR;
      if (UNLIKELY(!(samples <= (cs_float64)MAXPOS - 1.0)))
        return csound->InitError(csound, "%s\n",
                                Str("transegr: invalid segment duration"));
      /* Preserve sample rounding and control-period truncation. */
      segp->acnt = samples > 0.0 ? (int32_t)(samples + 0.5) : 0;
      segp->cnt = dur > 0.0 ? (int32_t)(dur * CS_EKR) : 0;
      segp->nxtpt = next;
      trnseg_coefficients(segp, val, next, curve,
                          audio ? segp->acnt : (cs_float64)segp->cnt * CS_KSMPS);
#endif
      val = next;
      p->lastalpha = curve;
      p->finalval = next;
      segp++;
    } while (--nsegs);
    segp--;
    p->xtra = segp->cnt;
    /* The endpoint needs an output period after the last release step. */
    release_periods = (audio ? segp->acnt / CS_KSMPS : segp->cnt) + 1;
    if (release_periods > p->h.insdshead->xtratim)
      p->h.insdshead->xtratim = release_periods;
    return OK;
}

int32_t ktrnsegr(CSOUND *csound, TRANSEG *p)
{
    if (UNLIKELY(p->auxch.auxp==NULL))
      return csound->PerfError(csound, &p->h, "%s\n",
                              Str("transegr: not initialised (krate)\n"));
    if (p->segsrem) {
      NSEG *segp;
      if (p->h.insdshead->relesing && p->segsrem > 1) {
        p->cursegp += p->segsrem - 1;
        p->segsrem = 1;
        segp = p->cursegp;
#ifdef USE_FLOAT
        trnseg_coefficients(segp, p->curval, p->finalval, p->lastalpha,
                            (cs_float)segp->cnt, FL(0.0));
#else
        trnseg_coefficients(segp, p->curval, p->finalval, p->lastalpha,
                            (cs_float64)segp->cnt * CS_KSMPS);
#endif
        goto newseg;
      }
      if (p->curcnt == 0) {
      nextseg:
        if (p->segsrem == 2) goto output; /* Hold until note-off. */
        if (--p->segsrem == 0) goto output;
        segp = ++p->cursegp;
      newseg:
        if ((p->curcnt = segp->cnt) == 0) {
          p->curval = segp->nxtpt;
          goto nextseg;
        }
#ifdef USE_FLOAT
        p->linear_start = p->curval;
#else
        p->curinc = segp->c1;
        p->alpha = segp->alpha;
        p->curx = segp->x;
#endif
      }
      *p->rslt = (cs_float)p->curval;
      if (--p->curcnt == 0)
        p->curval = p->cursegp->nxtpt;
#ifdef USE_FLOAT
      else {
        segp = p->cursegp;
        TRNSEG_FLOAT_VALUE(p->curval, segp, p->linear_start, segp->cnt, p->curcnt);
      }
#else
      else if (p->alpha == 0.0)
        p->curval += p->curinc * CS_KSMPS;
      else {
        p->curx += (cs_float64)CS_KSMPS * p->alpha;
        p->curval = TRNSEG_VALUE(p, p->cursegp);
      }
#endif
      return OK;
    }
output:
    *p->rslt = (cs_float)p->curval;
    return OK;
}

int32_t trnsegr(CSOUND *csound, TRANSEG *p)
{
#ifdef USE_FLOAT
    cs_float val;
#else
    cs_float64 val;
#endif
    cs_float *rs = p->rslt;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS - early;
    if (UNLIKELY(p->auxch.auxp==NULL))
      return csound->PerfError(csound, &p->h, "%s\n",
                              Str("transegr: not initialised (arate)\n"));
    if (UNLIKELY(offset)) memset(rs, 0, offset*sizeof(cs_float));
    if (UNLIKELY(early)) memset(&rs[nsmps], 0, early*sizeof(cs_float));
    val = p->curval;
    for (n=offset; n<nsmps; n++) {
      if (p->segsrem) {
        NSEG *segp;
        if (p->h.insdshead->relesing && p->segsrem > 1) {
          p->cursegp += p->segsrem - 1;
          p->segsrem = 1;
          segp = p->cursegp;
#ifdef USE_FLOAT
          trnseg_coefficients(segp, val, p->finalval, p->lastalpha,
                              (cs_float)segp->acnt, FL(0.0));
#else
          trnseg_coefficients(segp, val, p->finalval, p->lastalpha, segp->acnt);
#endif
          goto newseg;
        }
        if (p->curcnt == 0) {
        nextseg:
          if (p->segsrem == 2) goto output; /* Hold until note-off. */
          if (--p->segsrem == 0) goto output;
          segp = ++p->cursegp;
        newseg:
          if ((p->curcnt = segp->acnt) == 0) {
            val = segp->nxtpt;
            goto nextseg;
          }
#ifdef USE_FLOAT
          p->linear_start = val;
#else
          p->curinc = segp->c1;
          p->alpha = segp->alpha;
          p->curx = segp->x;
#endif
        }
        rs[n] = (cs_float)val;
        if (--p->curcnt == 0)
          val = p->cursegp->nxtpt;
#ifdef USE_FLOAT
        else {
          segp = p->cursegp;
          TRNSEG_FLOAT_VALUE(val, segp, p->linear_start, segp->acnt, p->curcnt);
        }
#else
        else if (p->alpha == 0.0)
          val += p->curinc;
        else {
          p->curx += p->alpha;
          val = TRNSEG_VALUE(p, p->cursegp);
        }
#endif
        continue;
      }
    output:
      rs[n] = (cs_float)val;
    }
    p->curval = val;
    return OK;
}

#undef TRNSEG_VALUE
#undef TRNSEG_FLOAT_VALUE
#undef TRNSEG_MIX

extern int32 randint31(int32);

int32_t varicolset(CSOUND *csound, VARI *p)
{
   IGN(csound);
    p->last = FL(0.0);
    p->lastbeta = *p->beta;
    p->sq1mb2 = SQRT(FL(1.0)-p->lastbeta * p->lastbeta);
    p->ampmod = FL(0.785)/(FL(1.0)+p->lastbeta);
    p->ampinc = IS_ASIG_ARG(p->kamp) ? 1 : 0;
    return OK;
}

int32_t varicol(CSOUND *csound, VARI *p)
{
    uint32_t    offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t    n, nsmps = CS_KSMPS;
    cs_float       beta = *p->beta;
    cs_float       sq1mb2 = p->sq1mb2;
    cs_float       lastx = p->last;
    cs_float       ampmod = p->ampmod;
    cs_float       *kamp = p->kamp;
    int32_t         ampinc = p->ampinc;
    cs_float       *rslt = p->rslt;

    if (beta != p->lastbeta) {
       beta = p->lastbeta = *p->beta;
       sq1mb2 = p->sq1mb2 =  SQRT(FL(1.0)-p->lastbeta * p->lastbeta);
       ampmod = p->ampmod = FL(0.785)/(FL(1.0)+p->lastbeta);
    }

    if (UNLIKELY(offset)) memset(rslt, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&rslt[nsmps], '\0', early*sizeof(cs_float));
    }
    if (ampinc) kamp += offset;
    for (n=offset; n<nsmps; n++) {
      cs_float rnd = FL(2.0) * (cs_float) rand_31(csound) / FL(2147483645) - FL(1.0);
      lastx = lastx * beta + sq1mb2 * rnd;
      rslt[n] = lastx * *kamp * ampmod;
      kamp += ampinc;
    }
    p->last = lastx;
    return OK;
}

/* ************************************************************************ */
/* ***** Josep Comajuncosas' 18dB/oct resonant 3-pole LPF with tanh dist ** */
/* ***** Coded in C by John ffitch, 2000 Dec 17 *************************** */
/* ************************************************************************ */
#include <math.h>

/* This code is transcribed from a Csound macro, so no real comments */

int32_t lpf18set(CSOUND *csound, LPF18 *p)
{
    IGN(csound);
    /* Initialise delay lines */
    if (*p->istor==FL(0.0)) {
        p->ay1 = FL(0.0);
        p->ay2 = FL(0.0);
        p->aout = FL(0.0);
        p->lastin = FL(0.0);
    }
    return OK;
}

int32_t lpf18db(CSOUND *csound, LPF18 *p)
{
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    cs_float ay1 = p->ay1;
    cs_float ay2 = p->ay2;
    cs_float aout = p->aout;
    cs_float *ain = p->ain;
    cs_float *ar = p->ar;
    cs_float lastin = p->lastin;
    cs_double value = 0.0;
    int32_t   flag = 1;
    cs_float lfc=0, lrs=0, kres=0, kfcn=0, kp=0, kp1=0,  kp1h=0;
    cs_double lds = 0.0;
    cs_float zerodb = csound->Get0dBFS(csound);
    int32_t   asgf = IS_ASIG_ARG(p->fco), asgr = IS_ASIG_ARG(p->res),
          asgd = IS_ASIG_ARG(p->dist);

    if (UNLIKELY(offset)) memset(ar, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&ar[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset;n<nsmps;n++) {
      cs_float fco, res, dist;
      cs_float ax1  = lastin;
      cs_float ay11 = ay1;
      cs_float ay31 = ay2;
      fco        = (asgf ? p->fco[n] : *p->fco);
      res        = (asgr ? p->res[n] : *p->res);
      dist       = (cs_double)(asgd ? p->dist[n] : *p->dist);
      if (fco != lfc || flag) {
        lfc = fco;
        kfcn = FL(2.0) * fco * CS_ONEDSR;
        kp   = ((-FL(2.7528)*kfcn + FL(3.0429))*kfcn +
                FL(1.718))*kfcn - FL(0.9984);
        kp1 = kp+FL(1.0);
        kp1h = FL(0.5)*kp1;
        flag = 1;
      }
      if (res != lrs || flag) {
        lrs = res;
        kres = res * (((-FL(2.7079)*kp1 + FL(10.963))*kp1
                           - FL(14.934))*kp1 + FL(8.4974));
        flag = 1;
      }
      if (dist != lds || flag) {
        lds = dist;
        value = 1.0+(dist*(1.5+2.0*(cs_double)kres*(1.0-(cs_double)kfcn)));
      }
      flag = 0;
      lastin     = ain[n]/zerodb - TANH(kres*aout);
      ay1        = kp1h * (lastin + ax1) - kp*ay1;
      ay2        = kp1h * (ay1 + ay11) - kp*ay2;
      aout       = kp1h * (ay2 + ay31) - kp*aout;

      ar[n] = TANH(aout*value)*zerodb;
    }
    p->ay1 = ay1;
    p->ay2 = ay2;
    p->aout = aout;
    p->lastin = lastin;
    return OK;
}

/* ************************************************** */
/* **** Wishart wavesets     ************************ */
/* **** from Trevor and CDP  ************************ */
/* **** John ffitch Jan 2001 ************************ */
/* ************************************************** */

int32_t wavesetset(CSOUND *csound, BARRI *p)
{
    cs_double length = *p->len;
    if (length == 0.0)
      length = p->h.insdshead->p3.value * CS_ESR * 0.5;
    if (length < 1.0)
      length = CS_ESR;
    else
      length = floor(length) + 1.0;
    if (UNLIKELY(!(length >= 2.0 && length <= (INT32_MAX + 0.0) &&
                   length <= (cs_double)(SIZE_MAX / sizeof(cs_float)))))
      return csound->InitError(csound, Str("waveset: invalid buffer length\n"));
    p->length = (int32_t)length;
    csound->AuxAlloc(csound, (size_t)p->length * sizeof(cs_float), &p->auxch);
    p->cnt = 1;
    p->start = 0;
    p->current = 0;
    p->end = 0;
    p->direction = 1;
    /* The first nonzero sample establishes the initial sign. */
    p->lastsamp = FL(0.0);
    p->noinsert = 0;
    return OK;
}

int32_t waveset(CSOUND *csound, BARRI *p)
{
    IGN(csound);
    cs_float *in = p->ain;
    cs_float *out = p->ar;
    int32_t   index = p->end;
    cs_float *insert = (cs_float*)(p->auxch.auxp) + index;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    if (UNLIKELY(offset)) memset(out, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&out[nsmps], '\0', early*sizeof(cs_float));
    }
    if (p->noinsert) goto output;
    for (n=offset;n<nsmps;n++) {                        /* Deal with inputs */
      *insert++ = in[n];
      if (++index == p->length) {   /* Input wrapping */
        index = 0;
        insert = (cs_float*)(p->auxch.auxp);
      }
      if (index == p->start) {
        p->noinsert = 1;
        break;
      }
    }
 output:
    p->end = index;
    index = p->current;
    insert = (cs_float*)(p->auxch.auxp) + index;
    for (n=offset;n<nsmps;n++) {
      cs_float samp = *insert;
      if ((samp > FL(0.0) && p->lastsamp < FL(0.0)) ||
          (samp < FL(0.0) && p->lastsamp > FL(0.0))) {
        if (p->direction == 1)
          p->direction = -1;    /* First cross */
        else {                  /* Second cross */
          p->direction = 1;
          if (++p->cnt > *p->rep) {
            p->cnt = 1;
            p->start = index;
            p->noinsert = 0;
          }
          else {
            /* This crossing starts the next cycle.  Emit the first
               sample of the repeated cycle instead. */
            index = p->start;
            insert = (cs_float*)(p->auxch.auxp) + index;
            samp = *insert;
            p->lastsamp = FL(0.0);
          }
        }
      }
      if (samp != FL(0.0)) p->lastsamp = samp;
      out[n] = samp;
      if (++index == p->length) {
        index = 0;
        insert = (cs_float*)(p->auxch.auxp);
      }
      else
        insert++;
    }
    p->current = index;
    return OK;
}

int32_t medfiltset(CSOUND *csound, MEDFILT *p)
{
    int32_t maxwind;
    size_t auxsize;

    if (*p->iskip != FL(0.0) && p->b.auxp != NULL)
      return OK;
    if (UNLIKELY(!(*p->imaxsize >= FL(1.0) &&
                   (cs_double)*p->imaxsize <= (INT32_MAX + 0.0) &&
                   (cs_double)*p->imaxsize <= (cs_double)(SIZE_MAX / (2 * sizeof(cs_float))))))
      return csound->InitError(csound,
                               Str("median: invalid maximum window size\n"));
    maxwind = CS_FLOAT2LONG(*p->imaxsize);
    auxsize = 2 * sizeof(cs_float) * (size_t)maxwind;
    p->ind = 0;
    p->maxwind = maxwind;

    if (p->b.auxp == NULL || p->b.size < auxsize)
      csound->AuxAlloc(csound, auxsize, &p->b);
    else
      memset(p->b.auxp, 0, auxsize);
    p->buff = (cs_float*)p->b.auxp;
    p->med = &(p->buff[maxwind]);
    return OK;
}

int32_t medfilt(CSOUND *csound, MEDFILT *p)
{
    cs_float *aout = p->ans;
    cs_float *asig = p->asig;
    cs_float *buffer = p->buff;
    cs_float *med = p->med;
    int32_t maxwind = p->maxwind;
    int32_t kwind;
    int32_t index = p->ind;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    if (UNLIKELY(p->b.auxp==NULL)) {
      return csound->PerfError(csound, &(p->h),
                               "%s\n", Str("median: not initialised (arate)\n"));
    }
    if (UNLIKELY(!(*p->kwind >= FL(1.0))))
      return csound->PerfError(csound, &(p->h),
                               Str("median: window size must be at least 1\n"));
    if (UNLIKELY((cs_double)*p->kwind > maxwind)) {
      csound->Warning(csound,
                      Str("median: window (%g) larger than maximum (%d); truncated\n"),
                      *p->kwind, maxwind);
      kwind = maxwind;
    }
    else
      kwind = CS_FLOAT2LONG(*p->kwind);
    if (UNLIKELY(offset)) memset(aout, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&aout[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++) {
      cs_float x = asig[n];
      buffer[index++] = x;

      if (kwind<=index) {        /* all in centre */
        memcpy(&med[0], &buffer[index-kwind], kwind*sizeof(cs_float));
        /* printf("memcpy: 0 <- %d (%d)\n", index-kwind, kwind); */
      }
      else {                    /* or in two parts */
        memcpy(&med[0], &buffer[0], index*sizeof(cs_float));
        /* printf("memcpy: 0 <- 0 (%d)\n", index); */
        memcpy(&med[index], &buffer[maxwind+index-kwind],
               (kwind-index)*sizeof(cs_float));
        /* printf("memcpy: %d <- %d (%d)\n",
           index, maxwind+index-kwind, kwind-index); */
      }
      /* { int32_t i; */
      /*   for (i=0; i<8; i++) printf(" %f", buffer[i]); */
      /*   printf("\n\t:"); */
      /*   for (i=0; i<5; i++) printf(" %f", med[i]); */
      /*   printf("\n"); */
      /* } */
      aout[n] = medianvalue(kwind, med-1); /* -1 as should point below data */
      /* printf("%d/$%d: %f -> %f\n", n, index-1, x, aout[n]); */
      if (index>=maxwind) index = 0;
    }
    p->ind = index;
    return OK;
}

int32_t kmedfilt(CSOUND *csound, MEDFILT *p)
{
    cs_float *buffer = p->buff;
    cs_float *med = p->med;
    cs_float x = *p->asig;
    int32_t maxwind = p->maxwind;
    int32_t kwind;
    int32_t index = p->ind;
    if (UNLIKELY(p->b.auxp==NULL)) {
      return csound->PerfError(csound, &(p->h),
                               "%s\n", Str("median: not initialised (krate)\n"));
    }
    if (UNLIKELY(!(*p->kwind >= FL(1.0))))
      return csound->PerfError(csound, &(p->h),
                               Str("median: window size must be at least 1\n"));
    if (UNLIKELY((cs_double)*p->kwind > maxwind)) {
      csound->Warning(csound,
                      Str("median: window (%g) larger than maximum (%d); truncated\n"),
                      *p->kwind, maxwind);
      kwind = maxwind;
    }
    else
      kwind = CS_FLOAT2LONG(*p->kwind);
    buffer[index++] = x;
    if (kwind<=index) {        /* all in centre */
      memcpy(&med[0], &buffer[index-kwind], kwind*sizeof(cs_float));
    }
    else {                    /* or in two parts */
      memcpy(&med[0], &buffer[0], index*sizeof(cs_float));
      memcpy(&med[index], &buffer[maxwind+index-kwind],
             (kwind-index)*sizeof(cs_float));
    }
    *p->ans = medianvalue(kwind, med-1); /* -1 as should point below data */
    if (index>=maxwind) index = 0;
    p->ind = index;
    return OK;
}
