/*
   fgens.c:

    Copyright (C) 1991, 1994, 1995, 1998, 2000, 2004
                  Barry Vercoe, John ffitch, Paris Smaragdis,
                  Gabriel Maldonado, Richard Karpen, Greg Sullivan,
                  Pete Moss, Istvan Varga, Victor Lazzarini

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

#include "csoundCore.h"         /*                      FGENS.C         */
#include <ctype.h>
#include "soundfile.h"
#include "soundio.h"
#include "cwindow.h"
#include "cmath.h"
#include "fgens.h"
#include "pstream.h"
#include "pvfileio.h"
#include <errno.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdlib.h>
#include "fftlib.h"
#include "strarg2name.h"

static int32_t gen01raw(FGDATA *, FUNC *);
static int32_t gen01(FGDATA *, FUNC *), gen02(FGDATA *, FUNC *);
static int32_t gen03(FGDATA *, FUNC *), gen04(FGDATA *, FUNC *);
static int32_t gen05(FGDATA *, FUNC *), gen06(FGDATA *, FUNC *);
static int32_t gen07(FGDATA *, FUNC *), gen08(FGDATA *, FUNC *);
static int32_t gen09(FGDATA *, FUNC *), gen10(FGDATA *, FUNC *);
static int32_t gen11(FGDATA *, FUNC *), gen12(FGDATA *, FUNC *);
static int32_t gen13(FGDATA *, FUNC *), gen14(FGDATA *, FUNC *);
static int32_t gen15(FGDATA *, FUNC *), gen17(FGDATA *, FUNC *);
static int32_t gen18(FGDATA *, FUNC *), gen19(FGDATA *, FUNC *);
static int32_t gen20(FGDATA *, FUNC *), gen21(FGDATA *, FUNC *);
static int32_t gen23(FGDATA *, FUNC *), gen24(FGDATA *, FUNC *);
static int32_t gen16(FGDATA *, FUNC *), gen25(FGDATA *, FUNC *);
static int32_t gen27(FGDATA *, FUNC *), gen28(FGDATA *, FUNC *);
static int32_t gen30(FGDATA *, FUNC *), gen31(FGDATA *, FUNC *);
static int32_t gen32(FGDATA *, FUNC *), gen33(FGDATA *, FUNC *);
static int32_t gen34(FGDATA *, FUNC *), gen40(FGDATA *, FUNC *);
static int32_t gen41(FGDATA *, FUNC *), gen42(FGDATA *, FUNC *);
static int32_t gen43(FGDATA *, FUNC *), gen44(FGDATA *, FUNC *);
static int32_t gn1314(FGDATA *, FUNC *, cs_float, cs_float);
static int32_t gen51(FGDATA *, FUNC *), gen52(FGDATA *, FUNC *);
static int32_t gen53(FGDATA *, FUNC *);
static int32_t GENUL(FGDATA *, FUNC *);
static int32_t gen49(FGDATA *, FUNC *);


static const GEN or_sub[GENMAX + 1] = {
    GENUL,
    gen01, gen02, gen03, gen04, gen05, gen06, gen07, gen08, gen09, gen10,
    gen11, gen12, gen13, gen14, gen15, gen16, gen17, gen18, gen19, gen20,
    gen21, GENUL, gen23, gen24, gen25, GENUL, gen27, gen28, GENUL, gen30,
    gen31, gen32, gen33, gen34, GENUL, GENUL, GENUL, GENUL, GENUL, gen40,
    gen41, gen42, gen43, gen44, GENUL, GENUL, GENUL, GENUL,
    gen49,
    GENUL,
    gen51, gen52, gen53, GENUL, GENUL, GENUL, GENUL, GENUL, GENUL, GENUL
};

typedef struct namedgen {
    char    *name;
    int32_t     genum;
    struct namedgen *next;
} NAMEDGEN;

#define tpd360  (FL(0.0174532925199433))

#define FTAB_SEARCH_BASE (100)

CS_NOINLINE int32_t  csoundFtError(const FGDATA *, const char *, ...);
static CS_NOINLINE void ftresdisp(const FGDATA *, FUNC *);
static CS_NOINLINE FUNC *ftalloc(const FGDATA *);

static int32_t GENUL(FGDATA *ff, FUNC *ftp)
{
    (void) ftp;
    return csoundFtError(ff, Str("unknown GEN number\n"));
}

/* Releases a function table and the two buffers its header owns. csoundFree
   ignores NULL, and args stays NULL until csoundFTCreate fills it in.
   The caller must have already cleared csound->flist[fno]. */
static void ftfree(CSOUND *csound, FUNC *ftp)
{
    if (ftp == NULL)
      return;
    csound->Free(csound, ftp->ftable);
    csound->Free(csound, ftp->args);
    csound->Free(csound, (void*) ftp);
}

/* Ensure that a table number has a slot before allocating its contents. */
static void ftgrow(CSOUND *csound, int32_t fno)
{
    if (UNLIKELY(fno > csound->maxfnum)) {
      int32_t i, size;
      for (size = csound->maxfnum; size < fno; size += MAXFNUM)
        ;
      csound->flist = (FUNC**) csound->ReAlloc(
          csound, csound->flist, (size + 1) * sizeof(FUNC*));
      for (i = csound->maxfnum + 1; i <= size; i++)
        csound->flist[i] = NULL;
      csound->maxfnum = size;
    }
}

/**
 * Create ftable using evtblk data, and store pointer to new table in *ftpp.
 * If mode is zero, a zero table number is ignored, otherwise a new table
 * number is automatically assigned.
 * Returns zero on success.
 * NB: pfields are dynamic, PMAX does not apply anymore anywhere here as a limit.
 */
int32_t csoundFTCreate(CSOUND *csound, FUNC **ftpp, const EVTBLK *evtblkp,
                              int32_t mode)
{
    int32    genum, ltest;
    int32_t  lobits, msg_enabled, i, gen02_auto, result = 0;
    FUNC    *ftp;
    FGDATA  ff;
    cs_float   flen;

    *ftpp = NULL;
    if (UNLIKELY(csound->gensub == NULL)) {
      csound->gensub = (GEN*) csound->Malloc(csound, sizeof(GEN) * (GENMAX + 1));
      memcpy(csound->gensub, or_sub, sizeof(GEN) * (GENMAX + 1));
      csound->genmax = GENMAX + 1;
    }
    msg_enabled = csound->oparms->msglevel & 7;
    memset(&ff, '\0', sizeof(ff)); /* for Valgrind */
    ff.csound = csound;

    memcpy(&(ff.e), evtblkp, sizeof(EVTBLK));
    /* csoundFtError reads p4 whatever the event gave: f -1 gives p1 alone. */
    ff.e.p = (cs_float *) csound->Calloc(csound, sizeof(cs_float) *
                                         ((evtblkp->pcnt < 3 ? 3 : evtblkp->pcnt) + 2));
    ff.e.p[1] = evtblkp->p[1];
    ff.fno = (int32_t) CS_FLOAT2LRND(ff.e.p[1]);
    if (!ff.fno) {
      if (!mode)
        goto cleanup;                           /*  fno = 0: return,        */
      ff.fno = FTAB_SEARCH_BASE;
      do {                                      /*      or automatic number */
        ++ff.fno;
      } while (ff.fno <= csound->maxfnum && csound->flist[ff.fno] != NULL);
      ff.e.p[1] = (cs_float) (ff.fno);
    }
    else if (ff.fno < 0) {                      /*  fno < 0: remove         */
      ff.fno = -(ff.fno);
      if (UNLIKELY(ff.fno > csound->maxfnum ||
                   (ftp = csound->flist[ff.fno]) == NULL)) {
        result = csoundFtError(&ff, Str("ftable does not exist\n"));
        goto cleanup;
      }
      csound->flist[ff.fno] = NULL;
      ftfree(csound, ftp);
      if (UNLIKELY(msg_enabled))
        csoundMessage(csound, Str("ftable %d now deleted\n"), ff.fno);
      goto cleanup;
    }
    ftgrow(csound, ff.fno);
    if (UNLIKELY(ff.e.pcnt <= 4)) {             /*  chk minimum arg count   */
      result = csoundFtError(&ff, Str("insufficient gen arguments\n"));
      goto cleanup;
    }
     memcpy(&(ff.e.p[2]), &(evtblkp->p[2]),
             sizeof(cs_float) * ((int32_t) ff.e.pcnt - 1));
    if (isstrcod(ff.e.p[4])) {
      /* A named gen given so search the list of extra gens */
      NAMEDGEN *n = (NAMEDGEN*) csound->namedgen;
      while (n) {
        if (strcmp(n->name, ff.e.strarg) == 0) {    /* Look up by name */
          ff.e.p[4] = genum = n->genum;
          break;
        }
        n = n->next;                            /*  and round again         */
      }
      if (UNLIKELY(n == NULL)) {
        result = csoundFtError(&ff, Str("Named gen \"%s\" not defined\n"),
                               ff.e.strarg);
        goto cleanup;
      }
    }
    else {
      genum = (int32) CS_FLOAT2LRND(ff.e.p[4]);
      if (genum < 0)
        genum = -genum;
      if (UNLIKELY(!genum || genum > csound->genmax)) { /*   & legal gen number x*/
        result = csoundFtError(&ff, Str("illegal gen number\n"));
        goto cleanup;
      }
    }
    flen =  ff.e.p[3];
    ff.flen = (int32) CS_FLOAT2LRND(flen);
    gen02_auto = (genum == 2 && ff.flen == 0);
    if (!ff.flen && !gen02_auto) {
      /* defer alloc to gen01|gen23|gen28 */
      ff.guardreq = 1;
      if (UNLIKELY(genum != 1 && genum != 23 &&
                   genum != 28 && genum != 44 && genum != 49 &&
                   genum != 53 && genum<=GENMAX)) {
        result = csoundFtError(&ff, Str("deferred size not supported\n"));
        goto cleanup;
      }
      if (UNLIKELY(msg_enabled))
        csoundMessage(csound, Str("ftable %d:\n"), ff.fno);
      i = (*csound->gensub[genum])(&ff, NULL);
      ftp = csound->flist[ff.fno];
      if (i != 0) {
        csound->flist[ff.fno] = NULL;
        ftfree(csound, ftp);
        result = -1;
        goto cleanup;
      }
      ftp->sr = csound->esr;
      *ftpp = ftp;
      goto end;
    }

    if (gen02_auto) {
      /* Every supplied value belongs to the table, including odd lengths. */
      ff.flen = ff.e.pcnt - 4;
      flen = (cs_float) ff.flen;
    }
    else if (ff.flen < 0L) {
      // flen < 0 means ALWAYS keep size as is
      ff.flen = -(ff.flen);
      flen = -flen;
     // Negative flen sets extended guard point by default
     // it can be suppressed by using a fractional flen
      ff.guardreq = (flen - (int32_t) flen) > 0 ? 0 : 1;
    }
    else if(IS_POW_TWO((ff.flen & ~1))) { // pow2 or pow2 + 1
      ff.guardreq = ff.flen & 01;       /*  set guard request flg   */
      ff.flen &= -2L;                   /*  flen now w/o guardpt    */
    }
    if (ff.flen >  MAXLEN) {
      result = csoundFtError(&ff, Str("illegal table length\n"));
      goto cleanup;
    }
    // now flen is set
    // test and set lobits
    for (ltest = ff.flen, lobits = 0;
           (ltest & MAXLEN) == 0L;
           lobits++) ltest <<= 1;
    // check flen again to set guard point
    if (UNLIKELY(ltest != MAXLEN)) { // np2 case
     lobits = 0;
     // NP2 flen sets extended guard point by default
     // it can be suppressed by using a fractional flen
     ff.guardreq = (flen - (int32_t) flen) > 0 ? 0 : 1;
    }

    if (gen02_auto)
      ff.guardreq = 0;              /* no explicit guard value was supplied */

    ftp = ftalloc(&ff);              /*  alloc ftable space now  */
    ftp->lenmask  = ((ff.flen & (ff.flen - 1L)) ?
                     0L : (ff.flen - 1L));      /*  init hdr w powof2 data  */
    ftp->lobits   = lobits;
    i = (1 << lobits);
    ftp->lomask   = (int32) (i - 1);
    ftp->lodiv    = FL(1.0) / (cs_float) i;        /*    & other useful vals   */
    ftp->nchanls  = 1;                          /*    presume mono for now  */
    ftp->gen01args.sample_rate = csound->esr;   /* set table SR to esr */
    ftp->flenfrms = ff.flen;
    if (!lobits) ftp->lenmask = 0xFFFFFFFF;

    if (UNLIKELY(msg_enabled))
      csoundMessage(csound, Str("ftable %d:\n"), ff.fno);
    if ((*csound->gensub[genum])(&ff, ftp) != 0) {
      csound->flist[ff.fno] = NULL;
      ftfree(csound, ftp);
      result = -1;
      goto cleanup;
    }

    /* VL 11.01.05 for deferred GEN01, it's called in gen01raw */
    if (ftp->flen != 0)
      ftresdisp(&ff, ftp);         /* rescale and display loaded tables */

    *ftpp = ftp;
    /* keep original arguments, from GEN number  */
    end:
    ftp->argcnt = ff.e.pcnt - 3;
    {
      int32_t size=ftp->argcnt;
      if(ftp->args != NULL) csound->Free(csound, ftp->args);
      ftp->args = csound->Calloc(csound, sizeof(cs_float)*size);
      memcpy(ftp->args, &(ff.e.p[4]), sizeof(cs_float)*size); /* is this right? */
    }
    cleanup:
    csound->Free(csound, ff.e.p);
    return result;
}

/**
 * Allocates space for 'tableNum' with a length (not including the guard
 * point32_t) of 'len' samples. The table data is not cleared to zero.
 * Return value is zero on success.
 */
int32_t csoundFTAlloc(CSOUND *csound, int32_t tableNum,
                                    int32_t len)
{
    int32_t   i;
    FUNC  *ftp;

    if (UNLIKELY(tableNum <= 0 || len <= 0 || len > (int32_t) MAXLEN))
      return -1;
    ftgrow(csound, tableNum);
    /* allocate space for table: the header must be zeroed, csoundFTCreate
       frees ftp->args before replacing it and would otherwise free garbage */
    ftp = csound->flist[tableNum];
    if (ftp == NULL) {
      csound->flist[tableNum] = (FUNC*) csound->Calloc(csound, sizeof(FUNC));
      csound->flist[tableNum]->ftable =
        (cs_float*)csound->Malloc(csound, sizeof(cs_float)*(len+1));
    }
    else if (len != (int32_t) ftp->flen) {
      if (UNLIKELY(csound->actanchor.nxtact != NULL)) { /*   & chk for danger    */
        /* return */  /* VL: changed this into a Warning */
          csound->Warning(csound, Str("ftable %d relocating due to size change"
                                        "\n         currently active instruments "
                                        "may find this disturbing\n"), tableNum);
      }
      csound->flist[tableNum] = NULL;
      ftfree(csound, ftp);
      csound->flist[tableNum] = (FUNC*) csound->Calloc(csound, sizeof(FUNC));
      csound->flist[tableNum]->ftable =
        (cs_float*)csound->Malloc(csound, sizeof(cs_float)*(len+1));
    }
    /* initialise table header */
    ftp = csound->flist[tableNum];
    ftp->flen = (int32) len;
    if (!(len & (len - 1))) {
      /* for power of two length: */
      ftp->lenmask = (int32) (len - 1);
      for (i = len, ftp->lobits = 0L; i < (int32_t) MAXLEN; ftp->lobits++, i <<= 1)
        ;
      i = (int32_t) MAXLEN / len;
      ftp->lomask = (int32) (i - 1);
      ftp->lodiv = FL(1.0) / (cs_float) i;
    }
    ftp->flenfrms = (int32) len;
    ftp->nchanls = 1L;
    ftp->fno = (int32) tableNum;
    ftp->sr = csound->esr;
    return 0;
}

/**
 * Deletes a function table.
 * Return value is zero on success.
 */

int32_t csoundFTFree(CSOUND *csound, int32_t tableNum)
{
    FUNC  *ftp;

    if (UNLIKELY((uint32_t) (tableNum - 1) >= (uint32_t) csound->maxfnum))
      return -1;
    ftp = csound->flist[tableNum];
    if (UNLIKELY(ftp == NULL))
      return -1;
    csound->flist[tableNum] = NULL;
    ftfree(csound, ftp);

    return 0;
}

/* read ftable values directly from p-args */

static int32_t gen02(FGDATA *ff, FUNC *ftp)
{
    cs_float   *fp, *pp = &(ff->e.p[5]);
    int32_t     nvals = ff->e.pcnt - 4;

    if (nvals > (int32_t) ff->flen)
      nvals = (int32_t) ff->flen + 1;               /* for all vals up to flen+1 */
    fp = ftp->ftable;
    while (nvals--) {
      *fp++ = *pp++;                            /*   copy into ftable   */
    }
    return OK;
}

static int32_t gen03(FGDATA *ff, FUNC *ftp)
{
    int32_t     ncoefs, nargs = ff->e.pcnt - 4;
    cs_float   xintvl, xscale;
    int32_t     xloc, nlocs;
    cs_float   *fp = ftp->ftable, x, sum, *coefp, *coef0, *coeflim;

    if (UNLIKELY((ncoefs = nargs - 2) <= 0)) {
      return csoundFtError(ff, Str("no coefs present\n"));
    }
    coef0 = &ff->e.p[7];
    coeflim = coef0 + ncoefs;
    if (UNLIKELY((xintvl = ff->e.p[6] - ff->e.p[5]) <= 0)) {
      return csoundFtError(ff, Str("illegal x interval\n"));
    }
    xscale = xintvl / (cs_float)ff->flen;
    xloc = 0;
    nlocs = (int32_t) ff->flen + 1;
    do {                                       /* for each loc:        */
      x     = ff->e.p[5] + xloc++ * xscale;
      coefp = coeflim;
      sum   = *--coefp;                        /* init sum to coef(n)  */
      while (coefp > coef0) {
        sum *= x;                              /*  & accum by Horner's rule */
        sum += *--coefp;
      }
      *fp++ = sum;
    } while (--nlocs);

    return OK;
}

static int32_t gen04(FGDATA *ff, FUNC *ftp)
{
    CSOUND  *csound = ff->csound;
    cs_float   *table, *fp = ftp->ftable;
    int32_t     n, r = 1, limit, midpoint, span;
    FUNC    *srcftp;
    cs_float   val, max, maxinv;
    int32_t     srcno, srcpts;

    if (UNLIKELY(ff->e.pcnt < 6)) {
      return csoundFtError(ff, Str("insufficient arguments\n"));
    }
    if (UNLIKELY((srcno = (int)ff->e.p[5]) <= 0 || srcno > csound->maxfnum ||
                 (srcftp = csound->flist[srcno]) == NULL)) {
      return csoundFtError(ff, Str("unknown srctable number\n"));
    }
    if (!ff->e.p[6]) {
      srcpts = srcftp->flen;
      midpoint = 0;
    }
    else {
      srcpts = srcftp->flen >>1;
      midpoint = srcpts;
    }
    if (UNLIKELY(srcpts < ff->flen)) {
      return csoundFtError(ff, Str("table size too large\n"));
    }
    table = srcftp->ftable;
    span = srcftp->flen - midpoint;
    if ((val = table[midpoint])) {
      if (val < FL(0.0))      val = -val;
      max = val;
      maxinv = FL(1.0) / max;
    }
    else {
      max = FL(0.0);
      maxinv = FL(1.0);
    }
    *fp++ = maxinv;
    for (n = 1; n <= ff->flen; n++) {
      /* Map each output point across the full source, including its guard. */
      limit = (int32_t) ((int64_t) n * span / ff->flen);
      for ( ; r <= limit; r++) {
        if ((val = table[midpoint + r])) {
          if (val < FL(0.0)) val = -val;
          if (val > max) {
            max = val;
            maxinv = FL(1.0) / max;
          }
        }
        /* Odd source lengths have one more sample on the right. */
        if (r <= midpoint && (val = table[midpoint - r])) {
          if (val < 0.)   val = -val;
          if (val > max) {
            max = val;
            maxinv = FL(1.0) / max;
          }
        }
      }
      *fp++ = maxinv;
    }
    ff->guardreq = 1;                  /* disable new guard point */
    ff->e.p[4] = -FL(4.0);             /*   and rescaling         */

    return OK;
}

static int32_t gen05(FGDATA *ff, FUNC *ftp)
{
    int32_t     nsegs, seglen;
    cs_float   *valp, *fp, *finp;
    cs_float   amp1, mult;


    if ((nsegs = (ff->e.pcnt-5) >> 1) <= 0)    /* nsegs = nargs-1 /2 */
      return OK;
    valp = &ff->e.p[5];
    fp = ftp->ftable;
    finp = fp + ff->flen;
    if (UNLIKELY(*valp == 0)) goto gn5er2;
    do {
      amp1 = *valp++;
      if (!(seglen = (int)*valp++)) {
        continue;
        }
      if (UNLIKELY(seglen < 0)) goto gn5er1;
      if (UNLIKELY((mult = *valp/amp1) <= 0)) goto gn5er2;
      mult = POWER(mult, FL(1.0)/seglen);
      while (seglen--) {
        *fp++ = amp1;
        amp1 *= mult;
        if (fp > finp)
          return OK;
      }
    } while (--nsegs);
    if (fp == finp)                 /* if 2**n pnts, add guardpt */
      *fp = amp1;
    return OK;

 gn5er1:
    return csoundFtError(ff, Str("gen call has negative segment size:\n"));
 gn5er2:
    return csoundFtError(ff, Str("illegal input vals for gen call, beginning:\n"));
}

static int32_t gen07(FGDATA *ff, FUNC *ftp)
{
    int32_t     nsegs, seglen;
    cs_float   *valp, *fp, *finp;
    cs_float   amp1, incr;

    if ((nsegs = (ff->e.pcnt-5) >> 1) <= 0)         /* nsegs = nargs-1 /2 */
      return OK;
    valp = &ff->e.p[5];
    fp = ftp->ftable;
    finp = fp + ff->flen;
    do {
      amp1 = *valp++;
      if (!(seglen = (int)*valp++)) continue;
      if (UNLIKELY(seglen < 0)) goto gn7err;
      incr = (*valp - amp1) / seglen;
      while (seglen--) {
        *fp++ = amp1;
        amp1 += incr;
        if (fp > finp)
          return OK;
      }
    } while (--nsegs);
    if (fp == finp)                 /* if 2**n pnts, add guardpt */
      *fp = amp1;
    return OK;

 gn7err:
    return csoundFtError(ff, Str("gen call has negative segment size:\n"));
}

static int32_t gen06(FGDATA *ff, FUNC *ftp)
{
    cs_float   *segp, *extremp, *inflexp, *segptsp, *fp, *finp;
    cs_float   y, diff2;
    int32_t     pntno, pntinc, nsegs, npts;

    if (UNLIKELY((nsegs = ((ff->e.pcnt - 5) >> 1)) < 1)) {
      return csoundFtError(ff, Str("insufficient arguments\n"));
    }
    fp = ftp->ftable;
    finp = fp + ff->flen;
    pntinc = 1;
    for (segp = &ff->e.p[3], segptsp = &ff->e.p[4]; nsegs > 0; nsegs--) {
      segp += 1;
      segp += 1;
      segptsp = segp + 1;
      if (UNLIKELY((npts = (int)*segptsp) < 0)) {
        return csoundFtError(ff, Str("negative segsiz\n"));
      }
      if (pntinc > 0) {
        pntno   = 0;
        inflexp = segp + 1;
        inflexp++;
        extremp = segp;
      }
      else {
        pntno   = npts;
        inflexp = segp;
        extremp = segp + 1;
        extremp++;
      }
      diff2 = (*inflexp - *extremp) * FL(0.5);
      for ( ; npts > 0; pntno += pntinc, npts--) {
        y = (cs_float)pntno / *segptsp;
        *fp++ = (FL(3.0)-y) * y * y * diff2 + *extremp;
        if (fp > finp)                 /* include the guard point, then stop */
          return OK;
      }
      pntinc = -pntinc;
    }
    segp += 2;
    *fp = *(segp);                      /* write last target point */

    return OK;
}

static int32_t gen08(FGDATA *ff, FUNC *ftp)
{
    cs_float   R, x, c3, c2, c1, c0, *fp, *fplim, *valp;
    cs_float   f2 = FL(0.0), f1, f0, df1, df0, dx01, dx12 = FL(0.0), curx;
    cs_float   slope, resd1, resd0;
    int32_t     nsegs;


    if (UNLIKELY((nsegs = (ff->e.pcnt - 5) >> 1) <= 0)) {
      return csoundFtError(ff, Str("insufficient arguments\n"));
    }
    valp = &ff->e.p[5];
    fp = ftp->ftable;
    fplim = fp + ff->flen;
    f0 = *valp++;                    /* 1st 3 params give vals at x0, x1 */
    if (UNLIKELY((dx01 = *valp++) <= FL(0.0))) {      /* and dist between*/
      return csoundFtError(ff, Str("illegal x interval\n"));
    }
    f1 = *valp++;
    curx = df0 = FL(0.0);           /* init x to origin; slope at x0 = 0 */
    do {                            /* for each spline segmnt (x0 to x1) */
      if (nsegs > 1) {                      /* if another seg to follow  */
        cs_float dx02;
        if (UNLIKELY((dx12 = *valp++) <= FL(0.0))) {  /*  read its distance  */
          return csoundFtError(ff, Str("illegal x interval\n"));
        }
        f2 = *valp++;                       /*    and the value at x2    */
        dx02 = dx01 + dx12;
        df1 = ( f2*dx01*dx01 + f1*(dx12-dx01)*dx02 - f0*dx12*dx12 )
          / (dx01*dx02*dx12);
      }                                /* df1 is slope of parabola at x1 */
      else df1 = FL(0.0);
      if (curx < dx01) {                    /* segment contains a sample */
        slope = (f1 - f0) / dx01;           /*   get slope x0 to x1     */
        resd0 = df0 - slope;                /*   then residual slope    */
        resd1 = df1 - slope;                /*     at x0 and x1         */
        c3 = (resd0 + resd1) / (dx01*dx01);
        c2 = - (resd1 + FL(2.0)*resd0) / dx01;
        c1 = df0;                           /*   and calc cubic coefs   */
        c0 = f0;
        for (x = curx; x < dx01 && fp <= fplim; x += FL(1.0)) {
          R     = c3;
          R    *= x;
          R    += c2;            /* f(x) = ((c3 x + c2) x + c1) x + c0  */
          R    *= x;
          R    += c1;
          R    *= x;
          R    += c0;
          *fp++ = R;                        /* sample at integer positions */
        }
        curx = x;
      }
      curx -= dx01;                 /* back up x by length last segment */
      dx01  = dx12;                     /* relocate to the next segment */
      f0    = f1;                       /*   by assuming its parameters */
      f1    = f2;
      df0   = df1;
    } while (--nsegs && fp<=fplim);     /* include the table's guard point */
    while (fp <= fplim)
      *fp++ = f0;                       /* & repeat the last value      */
    return OK;
}

static int32_t gen09(FGDATA *ff, FUNC *ftp)
{
    int32_t     hcnt;
    cs_float   *valp, *fp, *finp;
    cs_double  phs, inc, amp;
    cs_double  tpdlen = TWOPI / (cs_double) ff->flen;


    if ((hcnt = (ff->e.pcnt - 4) / 3) <= 0)         /* hcnt = nargs / 3 */
      return OK;
    valp = &ff->e.p[5];
    finp = &ftp->ftable[ff->flen];
    do {
      inc = *(valp++) * tpdlen;
      amp = *(valp++);
      phs = *(valp++) * tpd360;
      for (fp = ftp->ftable; fp <= finp; fp++) {
        *fp += (cs_float) (sin(phs) * amp);
        if (UNLIKELY((phs += inc) >= TWOPI))
          phs -= TWOPI;
      }
    } while (--hcnt);

    return OK;
}

static int32_t gen10(FGDATA *ff, FUNC *ftp)
{
    int32   phs, hcnt;
    cs_float   amp, *fp, *finp;
    int32   flen = ff->flen;
    cs_double  tpdlen = TWOPI / (cs_double) flen;


    hcnt = ff->e.pcnt - 4;                              /* hcnt is nargs    */
    finp = &ftp->ftable[flen];
    do {
      cs_float *valp = &ff->e.p[hcnt + 4];
      if ((amp = *valp) != FL(0.0))         /* for non-0 amps,  */
        for (phs = 0, fp = ftp->ftable; fp <= finp; fp++) {
          *fp += (cs_float) sin(phs * tpdlen) * amp;         /* accum sin pts    */
          phs += hcnt;                                    /* phsinc is hno    */
          phs %= flen;
        }
    } while (--hcnt);

    return OK;
}

static int32_t gen11(FGDATA *ff, FUNC *ftp)
{
    cs_float   *fp, *finp;
    int32    phs;
    cs_double  x;
    cs_double  denom, r, scale;
    int32_t     n, k;
    int32_t     nargs = ff->e.pcnt - 4;

    if (UNLIKELY((n = (int32_t) ff->e.p[5]) < 1)) {
      return csoundFtError(ff, Str("nh partials < 1\n"));
    }
    k = 1;
    r = FL(1.0);
    if (ff->e.pcnt > 5)
      k = (int32_t) ff->e.p[6];
    if (nargs > 2)
      r = ff->e.p[7];
    fp = ftp->ftable;
    finp = fp + ff->flen;
    if (ff->e.pcnt == 5 || (k == 1 && r == FL(1.0))) {  /* simple "buzz" case */
      cs_double tnp1, pdlen;

      tnp1  = 2.0 * n + 1.0;
      scale = 0.5 / n;
      pdlen = PI / (cs_double) ff->flen;
      for (phs = 0; fp <= finp; phs++) {
        /* The cosine sum is even. Keep the sine quotient away from pi,
           where float rounding can swamp both numerator and denominator. */
        x = (phs <= ff->flen / 2 ? phs : ff->flen - phs) * pdlen;
        denom = sin(x);
        if (fabs(denom)<1.0e-10) //(!(denom = (cs_float) sin(x)))
          *fp++ = FL(1.0);
        else *fp++ = (sin(tnp1 * x) / denom - 1.0) * scale;
      }
    }
    else {                                   /* complex "gbuzz" case */
      cs_double  tpdlen = TWOPI / (cs_double) ff->flen;
      cs_double  numer, twor, rsqp1, rtn, rtnp1, absr;
      cs_double  km1, kpn, kpnm1;

      cs_double first = k, polarity = FL(1.0);
      if (fabs(r) > FL(1.0)) {
        /* Reverse the harmonics and normalize the reciprocal weights. */
        first = -((cs_double)k + (n - 1));
        if (r < FL(0.0) && !(n & 1)) polarity = FL(-1.0);
        r = FL(1.0) / r;
      }
      km1   = first - FL(1.0);
      kpn   = first + n;
      kpnm1 = kpn - FL(1.0);
      twor  = r * FL(2.0);
      rsqp1 = r * r + FL(1.0);
      rtn   = intpow(r, (int32) n);
      rtnp1 = rtn * r;
      if ((absr = fabs(r)) == 1.0)
        scale = 1.0 / n;
      else scale = (1.0 - absr) / (1.0 - fabs(rtn));
      scale *= polarity;
      for (phs = 0; fp <= finp; phs++) {
        x = (cs_double)(phs <= ff->flen / 2 ? phs : ff->flen - phs) * tpdlen;
        numer = cos(x*first) - r * cos(x*km1) - rtn*cos(x*kpn)
                + rtnp1 * cos(x*kpnm1);
        if ((denom = rsqp1 - twor * cos(x)) > FL(0.0001)
            || denom < -FL(0.0001))
          *fp++ = numer / denom * scale;
        else {
          /* Avoid cancellation in the quotient near r * exp(ix) == 1. */
          cs_double sum = 0.0, amp = scale;
          int32_t j;
          for (j = 0; j < n; j++) {
            sum += amp * cos(x * (first + j));
            amp *= r;
          }
          *fp++ = sum;
        }
      }
    }
    return OK;
}

static int32_t gen12(FGDATA *ff, FUNC *ftp)
{
    static const cs_double coefs[] = { 3.5156229, 3.0899424, 1.2067492,
                                    0.2659732, 0.0360768, 0.0045813 };
    /* Large-argument coefficients from besseli(), evaluated before exp(x). */
    static const cs_double largecoefs[] = {
      0.39894228, 0.01328592, 0.00225319, -0.00157565, 0.00916281,
      -0.02057706, 0.02635537, -0.01647633, 0.00392377
    };
    const cs_double *coefp, *cplim = coefs + 6;
    cs_double  x, sum, tsquare, evenpowr;
    int32_t     n, i;
    cs_float   *fp;
    cs_double  xint = fabs((cs_double) ff->e.p[5]);

    for (n = 0, fp = ftp->ftable; n <= ff->flen; n++) {
      x = xint * ((cs_double) n / ff->flen);
      if (x < 3.75) {
        tsquare = x / 3.75;
        tsquare *= tsquare;
        for (sum = 0.0, evenpowr = 1.0, coefp = coefs;
             coefp < cplim; coefp++) {
          evenpowr *= tsquare;
          sum += *coefp * evenpowr;
        }
        *fp++ = (cs_float) log1p(sum);
      }
      else {
        cs_double y = 3.75 / x;
        for (sum = largecoefs[8], i = 7; i >= 0; i--)
          sum = sum * y + largecoefs[i];
        /* log(exp(x) * sum / sqrt(x)), without forming exp(x). */
        *fp++ = (cs_float) (x - 0.5 * log(x) + log(sum));
      }
    }
    return OK;
}

static int32_t gen13(FGDATA *ff, FUNC *ftp)
{
    return gn1314(ff, ftp, FL(2.0), FL(0.5));
}

static int32_t gen14(FGDATA *ff, FUNC *ftp)
{
    return gn1314(ff, ftp, FL(1.0), FL(1.0));
}

static int32_t gn1314(FGDATA *ff, FUNC *ftp, cs_float mxval, cs_float mxscal)
{
    CSOUND  *csound = ff->csound;
    int32    nh, nn;
    cs_float   *mp, *mspace, *hp, *oddhp;
    cs_float   xamp, xintvl, scalfac, sum, prvm;


    if (UNLIKELY((nh = ff->e.pcnt - 6) <= 0)) {
      return csoundFtError(ff, Str("insufficient arguments\n"));
    }
    if (UNLIKELY((xintvl = ff->e.p[5]) <= 0)) {
      return csoundFtError(ff, Str("illegal xint value\n"));
    }
    if (UNLIKELY((xamp = ff->e.p[6]) <= 0)) {
      return csoundFtError(ff, Str("illegal xamp value\n"));
    }
    ff->e.p[5] = -xintvl;
    ff->e.p[6] = xintvl;
    nn = nh * sizeof(cs_float) / 2;              /* alloc spc for terms 3,5,7,..*/
    mp = mspace =
      (cs_float *) csound->Calloc(csound, nn);     /* of 1st row of matrix, and */
    for (nn = (nh + 1) >>1; --nn; )             /* form array of non-0 terms */
      *mp++ = mxval = -mxval;                   /*  -val, val, -val, val ... */
    scalfac = 2 / xamp;
    hp = &ff->e.p[7];                           /* beginning with given h0,  */
    do {
      mp = mspace;
      oddhp = hp;
      sum = *oddhp++;                           /* sum = diag(=1) * this h   */
      for (nn = (nh+1) >>1; --nn; ) {
        oddhp++;                                /*  + odd terms * h+2,h+4,.. */
        sum += *mp++ * *oddhp++;
      }
      *hp++ = sum * mxscal;                     /* repl this h w. coef (sum) */
      mp    = mspace;
      prvm  = FL(1.0);
      for (nn = nh>>1; --nn > 0; mp++)          /* calc nxt row matrix terms */
        *mp = prvm = *mp - prvm;
      mxscal *= scalfac;
    } while (--nh);                             /* loop til all h's replaced */
    csound->Free(csound,mspace);
    return gen03(ff, ftp);                      /* then call gen03 to write */
}

static int32_t gen15(FGDATA *ff, FUNC *ftp)
{
    cs_float   xint,  xamp, *hsin, h, angle;
    cs_float   *fp, *cosp, *sinp;
    int32_t     n, nh;
    void    *lp13;
    int32_t     nargs = ff->e.pcnt - 4;
    CSOUND  *csound = ff->csound;


    if (UNLIKELY(nargs & 01)) {
      return csoundFtError(ff, Str("uneven number of args\n"));
    }
    if (UNLIKELY(nargs < 4))
      return csoundFtError(ff, Str("insufficient arguments\n"));
    hsin = (cs_float*)csound->Malloc(csound,sizeof(cs_float)*((1+ff->e.pcnt)/2));
    nh = (nargs - 2) >>1;
    fp   = &ff->e.p[5];                         /* save p5, p6  */
    xint = *fp++;
    xamp = *fp++;
    for (n = nh, cosp = fp, sinp = hsin; n > 0; n--) {
      h = *fp++;                                /* rpl h,angle pairs */
      angle = (cs_float) (*fp++ * tpd360);
      *cosp++ = h * COS(angle);  /* with h cos angle */
      *sinp++ = h * SIN(angle);  /* and save the sine */
    }
    nargs -= nh;
    ff->e.pcnt = nargs + 4;            /* added by F. Pinot 16-01-2012 */
    if (UNLIKELY(gen13(ff, ftp) != OK)) {       /* call gen13   */
      csound->Free(csound,hsin);
      return NOTOK;
    }
    lp13 = (void*) ftp;
    ff->fno++;                                  /* alloc eq. space for fno+1 */
    ftp = ftalloc(ff);                          /* & copy header */
    /* Exclude the data pointer even when FUNC has trailing padding. */
    memcpy((void*) ftp, lp13, offsetof(FUNC, ftable));
    ftp->fno = (int32) ff->fno;
    fp    = &ff->e.p[5];
    *fp++ = xint;                               /* restore p5, p6,   */
    *fp++ = xamp;
    for (n = nh-1, sinp = hsin+1; n > 0; n--) { /* then skip h0*sin  */
      *fp++ = *sinp++;                          /* & copy rem hn*sin */
    }
    nargs--;
    ff->e.pcnt = nargs + 4; /* added by F. Pinot 16-01-2012 */
    csound->Free(csound,hsin);
    /* With only h0, the second table has no partials and stays zero. */
    n = nh > 1 ? gen14(ff, ftp) : OK;
    if (n == OK)
      ftresdisp(ff, ftp);
    else {
      csound->flist[ff->fno] = NULL;
      ftfree(csound, ftp);
    }
    ff->fno--;                /* F. Pinot, the first function table */
                              /* is scaled and displayed by csoundFTCreate */
    return n;
}

static int32_t gen16(FGDATA *ff, FUNC *ftp)
{
    cs_float   *fp, *valp, val;
    int32_t     nargs = ff->e.pcnt - 4;
    int32_t     nseg = nargs / 3;
    int32_t remaining;

    fp = ftp->ftable;
    /* p3 may be negative; use the allocated length and guard-point mode. */
    remaining = ff->flen + ff->guardreq;
    valp = &ff->e.p[5];
    *fp++ = val = *valp++;
    while (nseg-- > 0) {
      cs_float dur    = *valp++;
      cs_float alpha  = *valp++;
      cs_float nxtval = *valp++;
      int32 cnt = (int32) (dur + FL(0.5));
      if (alpha == FL(0.0)) {
        cs_float c1 = (nxtval-val)/dur;
        while (cnt-- > 0) {
          if (--remaining<=0) break;
          *fp++ = val = val + c1;
        }
      }
      else {
        cs_float c1 = (nxtval - val)/(FL(1.0) - EXP(alpha));
        cs_float x;
        alpha /= dur;
        x = alpha;
        while (cnt-->0) {
          if (--remaining<=0) break;
          *fp++ = val + c1 * (FL(1.0) - EXP(x));
          x += alpha;
        }
        val = *(fp-1);
      }
    }
    return OK;
}

static int32_t gen17(FGDATA *ff, FUNC *ftp)
{
    int32_t     nsegs, ndx, nxtndx;
    cs_float   *valp, *fp, *finp;
    cs_float   val;
    int32_t     nargs = ff->e.pcnt - 4;



    if ((nsegs = nargs >> 1) <= 0)       /* nsegs = nargs /2 */
      goto gn17err;
    valp = &ff->e.p[5];
    fp = ftp->ftable;
    finp = fp + ff->flen;
    if (UNLIKELY((ndx = (int)*valp++) != 0))
      goto gn17err;
    while (--nsegs) {
      val = *valp++;
      if (UNLIKELY((nxtndx = (int)*valp++) <= ndx))
        goto gn17err;
      do {
        *fp++ = val;
        if (fp > finp)
          return OK;
      } while (++ndx < nxtndx);
    }
    val = *valp;
    while (fp <= finp)                    /* include 2**n + 1 guardpt */
      *fp++ = val;
    return OK;

 gn17err:
    return csoundFtError(ff, Str("gen call has illegal x-ordinate values:\n"));
}

/* by pete moss (petemoss@petemoss.org), jan 2002 */

static int32_t gen18(FGDATA *ff, FUNC *ftp)
{
    CSOUND  *csound = ff->csound;
    int32_t     cnt, start, finish, fnlen, j;
    cs_float   *pp = &ff->e.p[5], fn, amp, *fp, *fp18 = ftp->ftable, f;
    uint32_t range;
    FUNC    *fnp;
    int32_t     nargs = ff->e.pcnt - 4;

    if (UNLIKELY(nargs < 4 || nargs % 4 != 0)) {
      return csoundFtError(ff, Str("wrong number of args\n"));
    }
    cnt = nargs / 4;
    while (cnt--) {
      fn=*pp++;
      amp=*pp++;
      if (UNLIKELY(!(pp[0] >= FL(0.0) && pp[1] >= pp[0] &&
                     pp[1] < ff->flen))) {
        return csoundFtError(ff, Str("GEN18: invalid destination range\n"));
      }
      start=(int32_t)*pp++;
      finish=(int32_t)*pp++;

      if (LIKELY((fnp=csoundFTFind(csound,&fn))!=NULL)) { /* make sure fn exists */
        fp = fnp->ftable, fnlen = fnp->flen-1;        /* and set it up */
      }
      else {
        return csoundFtError(ff, Str("an input function does not exist\n"));
      }

      /* A one-sample range contains only the start of the source. */
      if (start == finish) {
        fp18[start] += amp * fp[0];
        continue;
      }
      range = (uint32_t)(finish - start), j = start;
      while (j <= finish) {                      /* write the table */
        /* Keep the cell and exact knots independent of float rounding. */
        uint64_t position = (uint64_t)fnlen * (uint32_t)(j - start);
        uint32_t ii = (uint32_t)(position / range);
        uint32_t remainder = (uint32_t)(position % range);
        cs_double value = fp[ii];
        if (remainder != 0) {
          f = (cs_float)((cs_double)remainder / range);
          const cs_double next = fp[ii + 1];
          const cs_double slope = next - value;
          if (LIKELY(isfinite(slope)))
            value += f * slope;
          else
            value = (FL(1.0) - f) * value + f * next;
        }
        fp18[j++] += amp * value;
      }
    }
    return OK;
}

static int32_t gen19(FGDATA *ff, FUNC *ftp)
{
    int32_t     hcnt;
    cs_float   *valp, *fp, *finp;
    cs_double  phs, inc, amp, dc, tpdlen = TWOPI / (cs_double) ff->flen;
    int32_t     nargs = ff->e.pcnt - 4;

    if ((hcnt = nargs / 4) <= 0)                /* hcnt = nargs / 4 */
      return OK;
    valp = &ff->e.p[5];
    finp = &ftp->ftable[ff->flen];
    do {
      inc = *(valp++) * tpdlen;
      amp = *(valp++);
      phs = *(valp++) * tpd360;
      dc = *(valp++);
      for (fp = ftp->ftable; fp <= finp; fp++) {
        *fp += (cs_float) (sin(phs) * amp + dc);   /* dc after str scale */
        if ((phs += inc) >= TWOPI)
          phs -= TWOPI;
      }
    } while (--hcnt);

    return OK;
}

/*  GEN20 and GEN21 by Paris Smaragdis 1994 B.C.M. Csound development team  */

static int32_t gen20(FGDATA *ff, FUNC *ftp)
{
    cs_float   cf[4], *ft;
    cs_double  arg, x, xarg, beta = 0.0,varian = 1.0;
    int32_t     i, nargs = ff->e.pcnt - 4;

    ft = ftp->ftable;
    xarg = 1.0;

    if (ff->e.p[4] < FL(0.0)) {
      xarg = ff->e.p[6];
      if ( nargs < 2 ) xarg = 1.0;
    }

    if (nargs > 2) {
      beta = (cs_double) ff->e.p[7];
      varian = (cs_double) ff->e.p[7];
    }

    switch ((int32_t) ff->e.p[5])  {
    case 1:                     /* Hamming */
        cf[0] = FL(0.54);
        cf[1] = FL(0.46);
        cf[2] = cf[3] = FL(0.0);
        break;
    case 2:                     /* Hanning */
        cf[0] = cf[1] = FL(0.5);
        cf[2] = cf[3] = FL(0.0);
        break;
    case 3:                     /* Bartlett */
        arg = 2.0/ff->flen;
        for (i = 0, x = 0.0 ; i <= ((int32_t) ff->flen >> 1) ; i++, x++)
            ft[i] = (cs_float) (x * arg * xarg);
        for ( ; i < (int32_t) ff->flen ; i++, x++)
            ft[i] = (cs_float) ((2.0 - x * arg) * xarg);
        return OK;
    case 4:                     /* Blackman */
        cf[0] = FL(0.42);
        cf[1] = FL(0.5);
        cf[2] = FL(0.08);
        cf[3] = FL(0.0);
        break;
    case 5:                     /* Blackman-Harris */
        cf[0] = FL(0.35878);
        cf[1] = FL(0.48829);
        cf[2] = FL(0.14128);
        cf[3] = FL(0.01168);
        break;
    case 6:                     /* Gaussian */
        arg = 12.0 / ff->flen;
        for (i = 0; i <= (int32_t) ff->flen; i++) {
          x = (i - 0.5 * ff->flen) * arg;
          ft[i] = (cs_float)(xarg * exp(-(x*x)/(2.0*varian*varian)));
        }
        return OK;
    case 7:                     /* Kaiser */
      {
        cs_double flen2 = 4.0 / ((cs_double) ff->flen * (cs_double) ff->flen);
        cs_double besbeta = 1.0 / besseli(beta);
        x = (cs_double) ff->flen * (-0.5) + 1.0;
        ft[0] = ft[ff->flen] = (cs_float) (xarg * besbeta);
        for (i = 1 ; i < (int32_t) ff->flen ; i++, x += 1.0)
          ft[i] = (cs_float) (xarg * besseli(beta * sqrt(1.0 - x * x * flen2))
                                * besbeta);
        return OK;
      }
    case 8:                     /* Rectangular */
        for (i = 0; i <= (int32_t) ff->flen ; i++)
          ft[i] = FL(xarg);
        return OK;
    case 9:                     /* Sinc */
        arg = TWOPI * varian / ff->flen;
        for (i = 0; i <= (int32_t) ff->flen; i++) {
          x = (i - 0.5 * ff->flen) * arg;
          ft[i] = (cs_float) (x == 0.0 ? xarg : xarg * sin(x) / x);
        }
        return OK;
    default:
        return csoundFtError(ff, Str("No such window type!\n"));
    }

    arg = TWOPI / ff->flen;

    for (i = 0, x = 0.0 ; i <= (int32_t) ff->flen ; i++, x += arg)
      ft[i] = (cs_float) (xarg * (cf[0] - cf[1]*cos(x) + cf[2]*cos(2.0 * x)
                                     - cf[3]*cos(3.0 * x)));

    return OK;
}

static int32_t gen21(FGDATA *ff, FUNC *ftp)
{
    int32_t     retval = gen21_rand(ff, ftp);

    switch (retval) {
      case 0:   break;
      case -1:  return csoundFtError(ff, Str("Wrong number of input arguments\n"));
      case -2:  return csoundFtError(ff, Str("unknown distribution\n"));
      default:  return NOTOK;
    }
    /* GEN21 preserves the distribution's level rather than normalizing it. */
    ff->e.p[4] = -FL(21.0);
    return OK;
}

/* Return 1 for a value, 0 at EOF, and -1 for an overlong token. */
static int32_t nextval(FILE *f, cs_float *value)
{
    int32_t c;
    while ((c = getc(f)) != EOF) {
      if (c == ';' || c == '#' || c == '<') {
        while ((c = getc(f)) != '\n' && c != EOF)
          ;
      }
      else if (isdigit(c) || c=='e' || c=='E' || c=='+' || c=='-' || c=='.') {
        char buff[128];
        int32_t j = 0;
        do {
          if (UNLIKELY(j == sizeof(buff) - 1))
            return -1;
          buff[j++] = c;
          c = getc(f);
        } while (isdigit(c) || c=='e' || c=='E' || c=='+' || c=='-' || c=='.');
        buff[j] = '\0';
        if (c != EOF)
          ungetc(c, f);       /* let the next call handle a comment delimiter */
        *value = (cs_float) atof(buff);
        return 1;
      }
    }
    return 0;
}

static int32_t gen23(FGDATA *ff, FUNC *ftp)
                                /* ASCII file table read Gab 17-feb-98*/
                                /* Modified after Paris Smaragdis by JPff */
{                               /* And further hacked 2009 by JPff */
    CSOUND  *csound = ff->csound;
    cs_float   *fp;
    FILE    *infile;
    void    *fd;
    int32_t     j, status, deferred = (ftp == NULL);
    cs_float   tmp;

    fd = csound->FileOpen(csound, &infile, CSFILE_STD, ff->e.strarg, "r",
                           "SFDIR;SSDIR;INCDIR", CSFTYPE_FLOATS_TEXT, 0);
    if (UNLIKELY(fd == NULL)) {
      return csoundFtError(ff, Str("error opening ASCII file\n"));
    }
    if (ftp == NULL) {
      /* Start counting elements */
      ff->flen = 0;
      while ((status = nextval(infile, &tmp)) > 0) {
        if (UNLIKELY(++ff->flen > MAXLEN)) {
          csound->FileClose(csound, fd, CSFILE_CLOSE_SYNC);
          return csoundFtError(ff, Str("GEN23: table too large\n"));
        }
      }
      if (UNLIKELY(status < 0 || ferror(infile)))
        goto readerr;
      if (UNLIKELY(ff->flen == 0)) {
        csound->FileClose(csound, fd, CSFILE_CLOSE_SYNC);
        return csoundFtError(ff, Str("GEN23: no numeric values\n"));
      }
      csoundMessage(csound, Str("%ld elements in %s\n"),
                    (long) ff->flen, ff->e.strarg);
      rewind(infile);
      /* Allocate memory and read them in now */
      ftp           = ftalloc(ff);
      ftp->flenfrms = ff->flen;
      ftp->nchanls = 1;
      ftp->gen01args.sample_rate = csound->esr;
      ftp->lenmask = 0xFFFFFFFF;
      if (IS_POW_TWO(ff->flen)) {
        ftp->lenmask = ff->flen - 1;
        for (j = ff->flen; j < MAXLEN; j <<= 1)
          ftp->lobits++;
      }
      j = 1 << ftp->lobits;
      ftp->lomask = j - 1;
      ftp->lodiv = FL(1.0) / (cs_float) j;
    }
    fp = ftp->ftable;
    j = 0;
    status = 0;
    while (j < ff->flen && (status = nextval(infile, &tmp)) > 0)
      fp[j++] = tmp;
    if (j == ff->flen)
      status = nextval(infile, &tmp);
    if (UNLIKELY(status < 0 || ferror(infile)))
      goto readerr;
    if (UNLIKELY(status > 0))
      csound->Warning(csound,
                      Str("Number(s) after table full in GEN23, starting %f\n"), tmp);
    csound->FileClose(csound, fd, CSFILE_CLOSE_SYNC);
    fp[ff->flen] = fp[0];  /* guard point */
    if (deferred)
      ftresdisp(ff, ftp);       /* VL: 11.01.05  for deferred alloc tables */
    return OK;

 readerr:
    csound->FileClose(csound, fd, CSFILE_CLOSE_SYNC);
    return csoundFtError(ff, Str("GEN23: error reading numeric data\n"));
}

static int32_t gen24(FGDATA *ff, FUNC *ftp)
{
    CSOUND  *csound = ff->csound;
    cs_float   *fp = ftp->ftable, *fp_source;
    FUNC    *srcftp;
    int32_t     srcno, srcpts, j;
    cs_float   max, min, new_max, new_min, source_amp, target_amp, amp_ratio;
    int32_t     nargs = ff->e.pcnt - 4;

    if (UNLIKELY(nargs < 3)) {
      return csoundFtError(ff, Str("insufficient arguments\n"));
    }
    if (UNLIKELY((srcno = (int32_t) ff->e.p[5]) <= 0 ||
        srcno > csound->maxfnum         ||
                 (srcftp = csound->flist[srcno]) == NULL)) {
      return csoundFtError(ff, Str("unknown srctable number\n"));
    }
    fp_source = srcftp->ftable;

    new_min = ff->e.p[6];
    new_max = ff->e.p[7];
    srcpts = srcftp->flen;
    if (UNLIKELY(srcpts!= ff->flen)) {
      return csoundFtError(ff, Str("table size must be the same of source table\n"));
    }
    max = min = fp_source[0];
    for (j = 0; j < srcpts; j++) {
      if (fp_source[j] > max ) max = fp_source[j];
      if (fp_source[j] < min ) min = fp_source[j];
    }

    source_amp = max - min;
    target_amp = new_max - new_min;
    /* A constant source maps to the requested minimum, as in scalearray. */
    amp_ratio = source_amp == FL(0.0) ? FL(0.0) : target_amp/source_amp;

    for (j = 0; j < srcpts; j++) {
      fp[j] = (fp_source[j]-min) * amp_ratio + new_min;
    }
    fp[j] = fp[j-1];

    return OK;
}

static int32_t gen25(FGDATA *ff, FUNC *ftp)
{
    int32_t     nsegs, ndx;
    cs_float   *valp, *fp;
    cs_float   x1, x2, y1, y2, yy, mult;
    int32_t     nargs = ff->e.pcnt - 4;

    if ((nsegs = ((nargs / 2) - 1)) <= 0)
      return OK;
    valp = &ff->e.p[5];
    fp = ftp->ftable;
    x2 = *valp++; y2 = *valp++;
    if (UNLIKELY(!(x2 >= 0 && x2 <= ff->flen))) goto gn25err2;
    ndx = (int32_t) CEIL(x2);
    do {
      x1 = x2; y1 = y2;
      x2 = *valp++; y2 = *valp++;
      if (UNLIKELY(x2 < x1)) goto gn25err;
      if (UNLIKELY(!(x2 >= 0 && x2 <= ff->flen))) goto gn25err2;
      if (UNLIKELY(!((y1 > 0 && y2 > 0) || (y1 < 0 && y2 < 0))))
        goto gn25err3;
      if (x2 == x1) continue;
      mult = POWER(y2/y1, FL(1.0)/(x2-x1));
      yy = y1;
      if (ndx > x1) yy *= POWER(mult, ndx-x1);
      while (ndx < x2) {
        fp[ndx++] = yy;
        yy *= mult;
      }
    } while (--nsegs);
    if (ndx == x2)                     /* include the final breakpoint */
      fp[ndx] = y2;
    return OK;

 gn25err:
    return csoundFtError(ff, Str("x coordinates must all be in increasing order:\n"));

 gn25err2:
    return csoundFtError(ff, Str("x coordinate outside function table:\n"));

 gn25err3:
    return csoundFtError(ff,
                   Str("GEN25 y values must be nonzero and have the same sign\n"));
}

static int32_t gen27(FGDATA *ff, FUNC *ftp)
{
    int32_t     nsegs, ndx;
    cs_float   *valp, *fp;
    cs_float   x1, x2, y1, y2, yy, incr;
    int32_t     nargs = ff->e.pcnt - 4;

    if ((nsegs = ((nargs / 2) - 1)) <= 0)
      return OK;
    valp = &ff->e.p[5];
    fp = ftp->ftable;
    x2 = *valp++; y2 = *valp++;
    if (UNLIKELY(!(x2 >= 0 && x2 <= ff->flen))) goto gn27err2;
    ndx = (int32_t) CEIL(x2);
    do {
      x1 = x2; y1 = y2;
      x2 = *valp++;
      if (LIKELY(nsegs > 1)) {
        y2 =  *valp++;
      }
      else {
        y2 = *valp;
      }
      if (UNLIKELY(x2 < x1)) goto gn27err;
      if (UNLIKELY(!(x2 >= 0 && x2 <= ff->flen))) goto gn27err2;
      if (x2 == x1) continue;
      incr = (y2 - y1) / (x2 - x1);
      /* Sample each segment at its actual table coordinates. */
      yy = y1 + (ndx - x1) * incr;
      while (ndx < x2) {
        fp[ndx++] = yy;
        yy += incr;
      }
    } while (--nsegs);
    if (ndx == x2)                     /* include the final breakpoint */
      fp[ndx] = y2;
    return OK;

 gn27err:
    return csoundFtError(ff, Str("x coordinates must all be in increasing order:\n"));
 gn27err2:
    return csoundFtError(ff, Str("x coordinate outside function table:\n"));
}

/* read X Y values directly from ascii file */

static void gen28free(CSOUND *csound, void *fd,
                      cs_float *x, cs_float *y, cs_float *z)
{
    csound->Free(csound, x);
    csound->Free(csound, y);
    csound->Free(csound, z);
    if (fd != NULL)
      csound->FileClose(csound, fd, CSFILE_CLOSE_SYNC);
}

static int32_t gen28(FGDATA *ff, FUNC *ftp)
{
    CSOUND  *csound = ff->csound;
    cs_float   *fp, *finp;
    int32_t     seglen, resolution = 100;
    FILE    *filp;
    void    *fd;
    int32_t     i=0, j=0, nread;
    cs_float   *x, *y, *z;
    int32_t     arraysize = 1000;
    cs_float   x1, y1, z1, x2, y2, z2, incrx, incry;

    if (UNLIKELY(ff->flen))
      return csoundFtError(ff, Str("GEN28 requires zero table length\n"));
    fd = csound->FileOpen(csound, &filp, CSFILE_STD, ff->e.strarg, "r",
                          "SFDIR;SSDIR;INCDIR", CSFTYPE_FLOATS_TEXT, 0);
    if (UNLIKELY(fd == NULL))
      goto gen28err1;

    x = (cs_float*)csound->Calloc(csound,arraysize*sizeof(cs_float));
    y = (cs_float*)csound->Calloc(csound,arraysize*sizeof(cs_float));
    z = (cs_float*)csound->Calloc(csound,arraysize*sizeof(cs_float));
    for (;;) {
#if defined(USE_DOUBLE)
      nread = fscanf(filp, "%" CS_DOUBLE_SCAN "%" CS_DOUBLE_SCAN "%" CS_DOUBLE_SCAN, &z[i], &x[i], &y[i]);
#else
      nread = fscanf(filp, "%f%f%f", &z[i], &x[i], &y[i]);
#endif
      if (nread == EOF)
        break;
      if (UNLIKELY(nread != 3))
        goto gen28err2;
      i++;
      if (UNLIKELY(i >= arraysize)) {
        arraysize += 1000;
        x = (cs_float*)csound->ReAlloc(csound, x,
                                    arraysize*sizeof(cs_float));
        y = (cs_float*)csound->ReAlloc(csound, y,
                                    arraysize*sizeof(cs_float));
        z = (cs_float*)csound->ReAlloc(csound, z,
                                    arraysize*sizeof(cs_float));
      }
    }
    if (UNLIKELY(ferror(filp)))
      goto gen28err3;
    if (UNLIKELY(i < 2))
      goto gen28err4;
    --i;

    ff->flen      = (int32) (z[i] * resolution * 2);
    ff->flen      = ff->flen + 2;       /* ??? */
    ftp           = ftalloc(ff);
    fp            = ftp->ftable;
    finp          = fp + ff->flen;

    do {
      x1 = x[j];
      y1 = y[j];
      x2 = x[j+1];
      y2 = y[j+1];
      z1 = z[j];
      z2 = z[j+1];

      if (UNLIKELY(z2 < z1)) goto gen28err5;
      /* points closer together than the resolution produce an empty
         segment; skip it instead of dividing by zero */
      seglen = (int)((z2-z1) * resolution);
      if (seglen > 0) {
        incrx = (x2 - x1) / (cs_float)seglen;
        incry = (y2 - y1) / (cs_float)seglen;
        /* fp < finp bounds every pair write: the table holds flen + 1
           cs_float values, so the last pair may land on the guard point but
           never beyond it */
        while (seglen-- && fp < finp) {
          *fp++ = x1;
          x1   += incrx;
          *fp++ = y1;
          y1   += incry;
        }
      }

      j++;
    } while (--i);
    while (fp < finp) {
      *fp++ = x[j];
      *fp++ = y[j];
    }

    gen28free(csound, fd, x, y, z);

    return OK;

 gen28err1:
    return csoundFtError(ff, Str("could not open space file\n"));
 gen28err2:
    gen28free(csound, fd, x, y, z);
    return csoundFtError(ff, Str("GEN28: malformed trajectory point %d\n"), i + 1);
 gen28err3:
    gen28free(csound, fd, x, y, z);
    return csoundFtError(ff, Str("GEN28: error reading trajectory file\n"));
 gen28err4:
    gen28free(csound, fd, x, y, z);
    return csoundFtError(ff, Str("GEN28 requires at least two trajectory points\n"));
 gen28err5:
    gen28free(csound, fd, x, y, z);
    return csoundFtError(ff, Str("Time values must be in increasing order\n"));
}

/* gen30: extract a range of harmonic partials from source table */

static int32_t gen30(FGDATA *ff, FUNC *ftp)
{
    CSOUND  *csound = ff->csound;
    cs_float   *x, *f1, *f2;
    int32_t     l1, l2, minh = 0, maxh = 0, i;
    cs_float   xsr, minfrac, maxfrac;
    int32_t     nargs = ff->e.pcnt - 4;

    if (UNLIKELY(nargs < 3)) {
      return csoundFtError(ff, Str("insufficient gen arguments\n"));
    }
    xsr = FL(1.0);
    if ((nargs > 3) && (ff->e.p[8] > FL(0.0)))
      xsr = csound->esr / ff->e.p[8];
    l2 = csoundGetTable(csound, &f2, (int32_t) ff->e.p[5]);
    if (UNLIKELY(l2 < 0)) {
      return csoundFtError(ff, Str("GEN30: source ftable not found\n"));
    }
    f1 = ftp->ftable;
    l1 = (int32_t) ftp->flen;
    minfrac = ff->e.p[6];           /* lowest harmonic partial number */
    maxfrac = ff->e.p[7] * xsr;     /* highest harmonic partial number */
    i = (l1 < l2 ? l1 : l2) >> 1;   /* sr/2 limit */
    /* limit to 0 - sr/2 range */
    if ((maxfrac < FL(0.0)) || (minfrac > (cs_float) i))
      return OK;
    if (maxfrac > (cs_float) i)
      maxfrac = (cs_float) i;
    if (minfrac < FL(0.0))
      minfrac = FL(0.0);
    if ((nargs > 4) && (ff->e.p[9] != FL(0.0))) {
      minh     = (int32_t) minfrac;     /* "interpolation" mode */
      minfrac -= (cs_float) minh;
      minfrac  = FL(1.0) - minfrac;
      maxh     = (int32_t) maxfrac;
      maxfrac -= (cs_float) (maxh++);
      if (maxh > i) {
        maxh = i; maxfrac = FL(1.0);
      }
    }
    else {
      minh = (int32_t) ((cs_double) minfrac + (i < 10000 ? 0.99 : 0.9));
      maxh = (int32_t) ((cs_double) maxfrac + (i < 10000 ? 0.01 : 0.1));
      minfrac = maxfrac = FL(1.0);
    }
    if (minh > maxh)
      return OK;
    i = (l1 > l2 ? l1 : l2) + 2;
    x = (cs_float*) csound->Malloc(csound,sizeof(cs_float) * i);
    /* read src table with amplitude scale */
    xsr = csound->GetInverseRealFFTScale(csound, l1) * (cs_float) l1 / (cs_float) l2;
    for (i = 0; i < l2; i++)
      x[i] = xsr * f2[i];
    /* filter */
    csound->RealFFT(csound, csound->RealFFTSetup(csound,l2,FFT_FWD), x);
    x[l2] = x[1];
    x[1] = x[l2 + 1] = FL(0.0);
    /* When enlarging, split the source Nyquist bin into a conjugate pair. */
    if (l1 > l2) x[l2] *= FL(0.5);
    for (i = 0; i < (minh << 1); i++)
      x[i] = FL(0.0);
    x[i++] *= minfrac;
    x[i] *= minfrac;
    i = maxh << 1;
    x[i++] *= maxfrac;
    x[i++] *= maxfrac;
    for ( ; i < (l1 + 2); i++)
      x[i] = FL(0.0);
    /* When shrinking, merge the pair that becomes the destination Nyquist. */
    if (l1 < l2) x[l1] *= FL(2.0);
    x[1] = x[l1];
    x[l1] = x[l1 + 1] = FL(0.0);
    csound->RealFFT(csound, csound->RealFFTSetup(csound,l1,FFT_INV), x);
    /* write dest. table */
    /* memcpy(f1, x, l1*sizeof(cs_float)); */
    for (i = 0; i < l1; i++)
      f1[i] = x[i];
    f1[l1] = f1[0];     /* write guard point */
    csound->Free(csound,x);

    return OK;
}

/* gen31: transpose, phase shift, and mix source table */

static int32_t gen31(FGDATA *ff, FUNC *ftp)
{

    cs_float   *x, *y, *f1, *f2;
    cs_float   a, p;
    cs_double  d_re, d_im, p_re, p_im, ptmp;
    int32_t     i, j, k, n, l1, l2;
    int32_t     nargs = ff->e.pcnt - 4;
    cs_float   *valp = &ff->e.p[6];
    CSOUND  *csound = ff->csound;


    if (UNLIKELY(nargs < 4)) {
      return csoundFtError(ff, Str("insufficient gen arguments\n"));
    }
    l2 = csoundGetTable(csound, &f2, (int32_t) ff->e.p[5]);
    if (UNLIKELY(l2 < 0)) {
      return csoundFtError(ff, Str("GEN31: source ftable not found\n"));
    }
    f1 = ftp->ftable;
    l1 = (int32_t) ftp->flen;

    x = (cs_float*) csound->Calloc(csound, (l2 + 2)*sizeof(cs_float));
    y = (cs_float*) csound->Calloc(csound, (l1 + 2)*sizeof(cs_float));
    /* read and analyze src table, apply amplitude scale */
    a = csound->GetInverseRealFFTScale(csound, l1) * (cs_float) l1 / (cs_float) l2;
    for (i = 0; i < l2; i++)
      x[i] = a * f2[i];
    csoundRealFFT(csound, x, l2);
    /* Represent the source Nyquist bin as a conjugate pair for mixing. */
    x[l2] = x[1] * FL(0.5);
    x[1] = x[l2 + 1] = FL(0.0);

    for (j = 6; j < (nargs + 3); j+=3) {
      int64_t bin;
      n = (int32_t) (FL(0.5) + *valp++); if (n < 1) n = 1; /* frequency */
      a = *valp++;                                     /* amplitude */
      p = *valp++;                                       /* phase     */
      //p -= (cs_float) ((int32_t) p);
      { cs_float dummy = FL(0.0);
        p = MODF(p, &dummy);
      }
      if (UNLIKELY(p < FL(0.0))) p += FL(1.0);
      p *= TWOPI_F;
      d_re = cos((cs_double) p); d_im = sin((cs_double) p);
      p_re = 1.0; p_im = 0.0;   /* init. phase */
      for (bin = k = 0; bin <= l1 && k <= l2;
           bin += (int64_t) n * 2, k += 2) {
        /* mix to table */
        y[bin + 0] += a * (x[k + 0] * (cs_float) p_re - x[k + 1] * (cs_float) p_im);
        y[bin + 1] += a * (x[k + 1] * (cs_float) p_re + x[k + 0] * (cs_float) p_im);
        /* update phase */
        ptmp = p_re * d_re - p_im * d_im;
        p_im = p_im * d_re + p_re * d_im;
        p_re = ptmp;
      }
    }

    /* write dest. table */
    /* Merge the conjugate pair at the destination Nyquist frequency. */
    y[1] = y[l1] * FL(2.0);
    y[l1] = y[l1 + 1] = FL(0.0);
    csoundInverseRealFFT(csound, y, l1);
    /* memcpy(f1, y, l1*sizeof(cs_float)); */
    for (i = 0; i < l1; i++)
      f1[i] = y[i];
    f1[l1] = f1[0];     /* write guard point */

    csound->Free(csound,x);
    csound->Free(csound,y);

    return OK;
}

/* gen32: transpose, phase shift, and mix source tables */

static inline cs_float paccess(FGDATA *ff, int32_t i)
{
  return ff->e.p[i];
}

static int32_t gen32(FGDATA *ff, FUNC *ftp)
{
    CSOUND  *csound = ff->csound;
    cs_float   *x, *y, *f1, *f2;
    cs_float   a, p;
    cs_double  d_re, d_im, p_re, p_im, ptmp;
    int32_t     i, j, k, n, l1, l2, ntabl, *pnum, ft;
    int32_t     nargs = ff->e.pcnt - 4;

    if (UNLIKELY(ff->e.pcnt>=PMAX)) {
      csound->Warning(csound, Str("using extended arguments\n"));
    }
    if (UNLIKELY(nargs < 4)) {
      return csoundFtError(ff, Str("insufficient gen arguments\n"));
    }

    ntabl = nargs >> 2;         /* number of waves to mix */
    pnum  = (int32_t*) csound->Malloc(csound,sizeof(int32_t) * ntabl);
    for (i = 0; i < ntabl; i++)
      pnum[i] = (i << 2) + 5;   /* p-field numbers */
    do {
      i = k = 0;                        /* sort by table number */
      while (i < (ntabl - 1)) {
        if (paccess(ff,pnum[i]) > paccess(ff,pnum[i + 1])) {
          j = pnum[i]; pnum[i] = pnum[i + 1]; pnum[i + 1] = j;
          k = 1;
        }
        i++;
      }
    } while (k);

    f1 = ftp->ftable;
    l1 = (int32_t) ftp->flen;
    memset(f1, 0, l1*sizeof(cs_float));
    /* for (i = 0; i <= l1; i++) */
    /*   f1[i] = FL(0.0); */
    x = y = NULL;

    ft = 0x7FFFFFFF;            /* last table number */
    j  = -1;                    /* current wave number */

    while (++j < ntabl) {
      p = paccess(ff,pnum[j]);                /* table number */
      i = (int32_t) CS_FLOAT2LRND(p);
      l2 = csoundGetTable(csound, &f2, abs(i));
      if (UNLIKELY(l2 < 0)) {
        csoundFtError(ff, Str("GEN32: source ftable %d not found\n"), abs(i));
        if (x != NULL) csound->Free(csound,x);
        if (y != NULL) csound->Free(csound,y);
        csound->Free(csound,pnum);
        return NOTOK;
      }
      if (i < 0) {              /* use linear interpolation */
        ft = i;
        p_re  = (cs_double) paccess(ff,pnum[j] + 3);     /* start phase */
        p_re -= (cs_double) ((int32_t) p_re); if (p_re < 0.0) p_re++;
        p_re *= (cs_double) l2;
        d_re  = (cs_double) paccess(ff,pnum[j] + 1);     /* frequency */
        d_re *= (cs_double) l2 / (cs_double) l1;
        a     = paccess(ff,pnum[j] + 2);              /* amplitude */
        for (i = 0; i <= l1; i++) {
          k = (int32_t) p_re; p = (cs_float) (p_re - (cs_double) k);
          if (k >= l2) k -= l2;
          f1[i] += f2[k++] * a * (FL(1.0) - p);
          f1[i] += f2[k] * a * p;
          p_re += d_re;
          while (p_re < 0.0) p_re += (cs_double) l2;
          while (p_re >= (cs_double) l2) p_re -= (cs_double) l2;
        }
      }
      else {                    /* use FFT */
        int64_t bin;
        if (i != ft) {
          ft = i;               /* new table */
          if (y == NULL)
            y = (cs_float*) csound->Calloc(csound,(l1 + 2)*sizeof (cs_float));
          if (x != NULL) csound->Free(csound,x);
          x = (cs_float*) csound->Calloc(csound,(l2 + 2)*sizeof (cs_float));
          /* read and analyze src table */
          for (i = 0; i < l2; i++)
            x[i] = f2[i];
          csoundRealFFT(csound, x, l2);
          /* Represent the source Nyquist bin as a conjugate pair for mixing. */
          x[l2] = x[1] * FL(0.5);
          x[1] = x[l2 + 1] = FL(0.0);
        }
        n = (int32_t) (FL(0.5) + paccess(ff,pnum[j] + 1));         /* frequency */
        if (n < 1) n = 1;
        a = paccess(ff,pnum[j] + 2) * (cs_float) l1 / (cs_float) l2; /* amplitude */
        a *= csound->GetInverseRealFFTScale(csound, (int32_t) l1);
        p = paccess(ff,pnum[j] + 3);                           /* phase */
        p -= (cs_float) ((int32_t) p); if (p < FL(0.0)) p += FL(1.0); p *= TWOPI_F;
        d_re = cos ((cs_double) p); d_im = sin ((cs_double) p);
        p_re = 1.0; p_im = 0.0;         /* init. phase */
        if (y != NULL)
          for (bin = k = 0; bin <= l1 && k <= l2;
               bin += (int64_t) n * 2, k += 2) {
            /* mix to table */
            y[bin + 0] += a * (x[k + 0] * (cs_float) p_re - x[k + 1] * (cs_float) p_im);
            y[bin + 1] += a * (x[k + 1] * (cs_float) p_re + x[k + 0] * (cs_float) p_im);
            /* update phase */
            ptmp = p_re * d_re - p_im * d_im;
            p_im = p_im * d_re + p_re * d_im;
            p_re = ptmp;
          }
      }
    }
    /* write dest. table */
    if (y != NULL) {
      /* Merge the conjugate pair at the destination Nyquist frequency. */
      y[1] = y[l1] * FL(2.0); y[l1] = y[l1 + 1] = FL(0.0);
      csoundInverseRealFFT(csound, y, l1);
      for (i = 0; i < l1; i++)
        f1[i] += y[i];
      f1[l1] += y[0];           /* write guard point */
      csound->Free(csound,x);         /* free tmp memory */
      csound->Free(csound,y);
    }
    csound->Free(csound,pnum);

    return OK;
}

/* GEN33 by Istvan Varga */

static int32_t gen33(FGDATA *ff, FUNC *ftp)
{
    CSOUND  *csound = ff->csound;
    cs_float   fmode, *ft, *srcft, scl, amp, phs;
    cs_float   *x;
    int32_t     nh, flen, srclen, i, pnum, maxp;
    int32_t     nargs = ff->e.pcnt - 4;

    if (UNLIKELY(nargs < 3)) {
      return csoundFtError(ff, Str("insufficient gen arguments\n"));
    }
    if (nargs > 3)      /* check optional argument */
      fmode = ff->e.p[8];
    else
      fmode = FL(0.0);
    /* table length and data */
    ft = ftp->ftable; flen = (int32_t) ftp->flen;
    /* source table */
    srclen = csoundGetTable(csound, &srcft, (int32_t) ff->e.p[5]);
    if (UNLIKELY(srclen < 0)) {
      return csoundFtError(ff, Str("GEN33: source ftable not found\n"));
    }
    /* number of partials */
    nh = (int32_t) (ff->e.p[6] + FL(0.5));
    if (UNLIKELY(nh > (srclen / 3))) nh = srclen / 3;
    if (UNLIKELY(nh < 0)) nh = 0;
    /* amplitude scale */
    scl = FL(0.5) * (cs_float) flen * ff->e.p[7];
    scl *= csound->GetInverseRealFFTScale(csound, flen);
    /* frequency mode */
    if (fmode < FL(0.0)) {
      fmode = (cs_float) flen / (csound->esr * -fmode);  /* frequency in Hz */
    }
    else if (fmode > FL(0.0)) {
      fmode = (cs_float) flen / fmode;             /* ref. sample rate */
    }
    else {
      fmode = FL(1.0);                          /* partial number */
    }

    /* allocate memory for tmp data */
    x = (cs_float*) csound->Calloc(csound,(flen + 2)*sizeof(cs_float));

    maxp = flen >> 1;           /* max. partial number */
    i = nh;
    while (i--) {
      /* amplitude */
      amp = scl * *(srcft++);
      /* partial number */
      pnum = (int32_t) CS_FLOAT2LRND(fmode * *srcft);
      srcft++;
      if (UNLIKELY(pnum < (-maxp) || pnum > maxp)) {
        srcft++; continue;      /* skip partial with too high frequency */
      }
      /* initial phase */
      phs = TWOPI_F * *(srcft++);
      if (UNLIKELY(pnum < 0)) {
        phs = PI_F - phs; pnum = -pnum;         /* negative frequency */
      }
      /* mix to FFT data */
      if (pnum == 0 || pnum == maxp) {
        /* DC and Nyquist are real, unpaired bins packed in x[0] and x[1]. */
        x[pnum == 0 ? 0 : 1] += FL(2.0) * amp * SIN(phs);
      }
      else {
        x[pnum << 1] += amp * SIN(phs);
        x[(pnum << 1) + 1] -= amp * COS(phs);
      }
    }

    csoundInverseRealFFT(csound, x, flen);    /* iFFT */


    memcpy(ft, x, flen*sizeof(cs_float));
    /* for (i = 0; i < flen; i++)  /\* copy to output table *\/ */
    /*   ft[i] = x[i]; */
    ft[flen] = x[0];            /* write guard point */

    /* free tmp memory */
    csound->Free(csound,x);

    return OK;
}

/* GEN34 by Istvan Varga */

static int32_t gen34(FGDATA *ff, FUNC *ftp)
{
    CSOUND  *csound = ff->csound;
    cs_float   *ft, *srcft, scl;
    cs_double  fmode, divisor;
    cs_double  y0, x, c, v, *xn, *cn, *vn, *tmp, amp, frq, phs;
    int32    nh, flen, srclen, i, j, k, l, bs;
    FUNC    *src;
    uint8_t *reflect;
    cs_double *correction;
    int32_t     nargs = ff->e.pcnt - 4;

    if (UNLIKELY(nargs < 3)) {
      return csoundFtError(ff, Str("insufficient gen arguments\n"));
    }
    if (nargs > 3)      /* check optional argument */
      fmode = ff->e.p[8];
    else
      fmode = FL(0.0);
    /* table length and data */
    ft = ftp->ftable; flen = (int32) ftp->flen;
    /* source table */
    if (UNLIKELY((src = csoundFTFind(csound, &(ff->e.p[5]))) == NULL))
      return NOTOK;
    srcft = src->ftable; srclen = (int32) src->flen;
    /* number of partials */
    nh = (int32) (ff->e.p[6] + FL(0.5));
    if (UNLIKELY(nh > (srclen / 3L))) nh = srclen / 3L;
    if (UNLIKELY(nh < 0L)) nh = 0L;
    /* amplitude scale */
    scl = ff->e.p[7];
    /* frequency mode */
    if (fmode < FL(0.0)) {
      divisor = csound->esr * -fmode;    /* frequency in Hz */
    }
    else if (fmode > FL(0.0)) {
      divisor = fmode;                 /* ref. sample rate */
    }
    else {
      divisor = (cs_double) flen;      /* partial number */
    }

    /* use blocks of 256 samples (2048 bytes) for speed */
    bs = 256L;
    /* allocate memory for tmp data */
    tmp = (cs_double*) csound->Malloc(csound, sizeof(cs_double) * bs);
    xn  = (cs_double*) csound->Malloc(csound, sizeof(cs_double) * (nh + 1L));
    cn  = (cs_double*) csound->Malloc(csound, sizeof(cs_double) * (nh + 1L));
    vn  = (cs_double*) csound->Malloc(csound, sizeof(cs_double) * (nh + 1L));
    reflect = (uint8_t*)csound->Calloc(csound, (size_t)nh + 1);
    correction = (cs_double*)csound->Calloc(csound, 2 * ((size_t)nh + 1) * sizeof(cs_double));
    /* initialise oscillators */
    i = -1L;
    while (++i < nh) {
      amp = (cs_double) scl * (cs_double) *(srcft++);         /* amplitude */
      frq = (cs_double) *(srcft++);
      const cs_double magnitude = (cs_double) fabs(frq);
      /* Compare twice the magnitude with the divisor before taking the ratio.
         Fast-math can turn division into multiplication by a rounded reciprocal. */
      const cs_double remainder = divisor - magnitude;
      if (UNLIKELY(magnitude > remainder)) {
        xn[i] = cn[i] = vn[i] = 0.0;
        srcft++; continue;      /* skip partial with too high frequency */
      }
      phs = TWOPI * (cs_double) *(srcft++);                /* phase */
      /* calculate coeffs for fast sine oscillator */
      y0 = sin(phs);           /* sample 0 */
      xn[i] = y0 * amp;
      if (frq == FL(0.0)) {
        cn[i] = vn[i] = FL(0.0);
      }
      else if (magnitude == remainder) {
        /* Nyquist is a constant oscillator with alternating polarity. */
        cn[i] = vn[i] = FL(0.0);
        reflect[i] = 1;
      }
      else {
        /* Reflect around Nyquist before converting to radians. The small
           difference then remains in the coefficient instead of rounding
           into the repeated root at -1. */
        if (magnitude > divisor * FL(0.25)) {
          const cs_double distance = divisor - FL(2.0) * magnitude;
          const cs_double radians = (distance / divisor) * PI;
          reflect[i] = 1;
          frq = frq > FL(0.0) ? -radians : radians;
        }
        else frq = (frq / divisor) * TWOPI;
        const cs_double half = frq * FL(0.5);
        const cs_double step = FL(2.0) * sin(half);
        cn[i] = -step * step;
        vn[i] = step * cos(phs + half) * amp - cn[i] * xn[i];
      }
    }

    /* render output */
    j = flen + 1L;      /* include guard point */
    do {
      k = (j > bs ? bs : j);    /* block size */
      /* clear buffer */
      memset(tmp, 0, k*sizeof(cs_double));
      /* for (i = 0L; i < k; i++) tmp[i] = 0.0; */
      /* fast sine oscillator */
      i = -1L;
      while (++i < nh) {
        x = xn[i]; c = cn[i]; v = vn[i];
        l = k;
        if (reflect[i] && c != FL(0.0)) {
          cs_double xe = correction[2*i], ve = correction[2*i+1];
          do {
            *(tmp++) += (l & 1) == (k & 1) ? x : -x;
            /* The reflected increment can be much smaller than the
               accumulated state. Keep its rounding error across blocks. */
            volatile cs_double dv = c * (x - xe) - ve;
            volatile cs_double next_v = v + dv;
            volatile cs_double applied_v = next_v - v;
            ve = applied_v - dv;
            v = next_v;
            volatile cs_double dx = (v - ve) - xe;
            volatile cs_double next_x = x + dx;
            volatile cs_double applied_x = next_x - x;
            xe = applied_x - dx;
            x = next_x;
          } while (--l);
          correction[2*i] = xe; correction[2*i+1] = ve;
        }
        else if (reflect[i]) {
          do {
            *(tmp++) += (l & 1) == (k & 1) ? x : -x;
            x += v;
          } while (--l);
        }
        else {
          do {
            *(tmp++) += x;
            v += c * x;
            x += v;
          } while (--l);
        }
        tmp -= k;               /* restore pointer */
        xn[i] = x; vn[i] = v;   /* save oscillator state */
      }
      /* write to output table */
      for (i = 0L; i < k; i++) *(ft++) = (cs_float) tmp[i];
      j -= k;
    } while (j);

    /* free tmp buffers */
    csound->Free(csound,tmp); csound->Free(csound,xn);
    csound->Free(csound,cn); csound->Free(csound,vn);
    csound->Free(csound,reflect); csound->Free(csound,correction);

    return OK;
}

static int32_t gen40(FGDATA *ff, FUNC *ftp)               /*gab d5*/
{
    CSOUND  *csound = ff->csound;
    cs_float   *fp = ftp->ftable, *fp_source;
    FUNC    *srcftp;
    int32_t     srcno, srcpts, j, k;
    cs_double  total = 0.0, cumulative;

    if (UNLIKELY((srcno = (int32_t) ff->e.p[5]) <= 0 ||
                 srcno > csound->maxfnum         ||
                 (srcftp = csound->flist[srcno]) == NULL)) {
      return csoundFtError(ff, Str("unknown source table number\n"));
    }
    fp_source = srcftp->ftable;
    srcpts = srcftp->flen;
    for (j = 0; j < srcpts; j++) {
      if (UNLIKELY(fp_source[j] < FL(0.0)))
        return csoundFtError(ff, Str("GEN40: negative histogram weight\n"));
      total += fp_source[j];
    }
    if (UNLIKELY(!(total > 0.0) || !isfinite(total)))
      return csoundFtError(ff,
                          Str("GEN40: histogram total must be positive and finite\n"));

    k = 0;
    cumulative = fp_source[0];
    for (j = 0; j < ff->flen; j++) {
      cs_double position = ((cs_double) j / ff->flen) * total;
      /* Use the first bin above this quantile, skipping zero-weight bins. */
      while (k < srcpts - 1 && cumulative <= position)
        cumulative += fp_source[++k];
      fp[j] = (cs_float) k;
    }
    fp[j] = fp[j-1];

    return OK;
}

static int32_t gen41(FGDATA *ff, FUNC *ftp)   /*gab d5*/
{
    cs_float   *fp = ftp->ftable, *pp = &ff->e.p[5];
    int32_t i, j, limit;
    cs_float   cumulative = FL(0.0), tot_prob = FL(0.0);
    int32_t nargs = ff->e.pcnt - 4;

    if (UNLIKELY(nargs < 2 || (nargs & 1)))
      return csoundFtError(ff,
                           Str("Gen41: Must have even number of arguments\n"));
    for (j = 0; j < nargs; j += 2) {
      if (UNLIKELY(!isfinite(pp[j + 1])))
        return csoundFtError(ff,
                             Str("Gen41: probability must be finite\n"));
      if (UNLIKELY(pp[j + 1] < FL(0.0)))
        return csoundFtError(ff,
                             Str("Gen41: negative probability not allowed\n"));
      tot_prob += pp[j + 1];
      if (UNLIKELY(!isfinite(tot_prob)))
        return csoundFtError(ff,
                             Str("Gen41: probability total must be finite\n"));
    }
    if (UNLIKELY(tot_prob <= FL(0.0)))
      return csoundFtError(ff,
                           Str("Gen41: probability total must be positive\n"));

    for (i = 0, j = 0; j < nargs; j += 2) {
      cumulative += pp[j + 1];
      limit = (j + 2 == nargs
                 ? ff->flen
                 : (int32_t) ((cumulative / tot_prob) * ff->flen + FL(0.5)));
      if (limit > ff->flen)
        limit = ff->flen;
      while (i < limit)
        fp[i++] = pp[j];
    }
    fp[ff->flen] = fp[ff->flen - 1];

    return OK;
}

static int32_t gen42(FGDATA *ff, FUNC *ftp) /*gab d5*/
{
    cs_float   *fp = ftp->ftable, *pp = &ff->e.p[5];
    cs_float   cumulative = FL(0.0), tot_prob = FL(0.0);
    int32_t i, j, k, limit, width;
    int32_t nargs = ff->e.pcnt - 4;

    if (UNLIKELY(nargs < 3 || nargs % 3 != 0))
      return csoundFtError(ff,
                           Str("Gen42: Must have a multiple of three arguments\n"));
    for (j = 0; j < nargs; j += 3) {
      if (UNLIKELY(!isfinite(pp[j + 2])))
        return csoundFtError(ff,
                             Str("Gen42: probability must be finite\n"));
      if (UNLIKELY(pp[j + 2] < FL(0.0)))
        return csoundFtError(ff,
                             Str("Gen42: negative probability not allowed\n"));
      tot_prob += pp[j + 2];
      if (UNLIKELY(!isfinite(tot_prob)))
        return csoundFtError(ff,
                             Str("Gen42: probability total must be finite\n"));
    }
    if (UNLIKELY(tot_prob <= FL(0.0)))
      return csoundFtError(ff,
                           Str("Gen42: probability total must be positive\n"));

    for (i = 0, j = 0; j < nargs; j += 3) {
      cumulative += pp[j + 2];
      limit = (j + 3 == nargs
                 ? ff->flen
                 : (int32_t) ((cumulative / tot_prob) * ff->flen + FL(0.5)));
      if (limit > ff->flen)
        limit = ff->flen;
      width = limit - i;
      if (width == 1) {
        fp[i++] = pp[j];
      }
      else if (width > 1) {
        cs_float inc = (pp[j + 1] - pp[j]) / (cs_float) (width - 1);
        for (k = 0; k < width; k++, i++)
          fp[i] = pp[j] + inc * k;
      }
    }
    fp[ff->flen] = fp[ff->flen - 1];

    return OK;
}

CS_NOINLINE int32_t csoundFtError(const FGDATA *ff, const char *s, ...)
{
    CSOUND  *csound = ff->csound;
    char    buf[64];
    va_list args;

    snprintf(buf, 64, Str("ftable %d: "), ff->fno);
    va_start(args, s);
    csound->ErrMsgV(csound, buf, s, args);
    va_end(args);
    csoundMessage(csound, "f%3.0f %8.2f %8.2f ",
                            ff->e.p[1], ff->e.p2orig, ff->e.p3orig);
    if (isstrcod(ff->e.p[4]))
      csoundMessage(csound,"%s ", ff->e.strarg);
    else
      csoundMessage(csound, "%8.2f", ff->e.p[4]);
    
    if (ff->e.pcnt > 4) {
     if(isstrcod(ff->e.p[5]))
      csoundMessage(csound, "  \"%s\" ...\n", ff->e.strarg);
     else
      csoundMessage(csound, "%8.2f ...\n", ff->e.p[5]);
    } else csoundMessage(csound, "\n");

    return -1;
}

/* set guardpt, rescale the function, and displayit */
static CS_NOINLINE void ftresdisp(const FGDATA *ff, FUNC *ftp)
{
    CSOUND  *csound = ff->csound;
    cs_float   *fp, *finp = &ftp->ftable[ff->flen];
    cs_float   abs, maxval;
    WINDAT  dwindow;
    char    strmsg[64];

    if (!ff->guardreq)                      /* if no guardpt yet, do it */
      ftp->ftable[ff->flen] = ftp->ftable[0];
    if (ff->e.p[4] > FL(0.0)) {             /* if genum positve, rescale */
      for (fp=ftp->ftable, maxval = FL(0.0); fp<=finp; ) {
        if ((abs = *fp++) < FL(0.0))
          abs = -abs;
        if (abs > maxval)
          maxval = abs;
      }
      if (maxval != FL(0.0) && maxval != FL(1.0))
        for (fp=ftp->ftable; fp<=finp; fp++)
          *fp /= maxval;
    }
    if (!csound->oparms->displays)
      return;
    memset(&dwindow, 0, sizeof(WINDAT));
    snprintf(strmsg, 64, Str("ftable %d:"), (int32_t) ff->fno);
    if (csound->csoundMakeGraphCallback_ == NULL) csoundInitDisplay(csound);
    csoundSetDisplay(csound, &dwindow, ftp->ftable, (int32) (ff->flen),
              strmsg, 0, "ftable");
    csoundDisplay(csound, &dwindow);
}

static void generate_sine_tab(CSOUND *csound)
{                               /* Assume power of 2 length */
    int32_t flen = csound->sinelength;
    FUNC    *ftp = (FUNC*) csound->Calloc(csound, sizeof(FUNC));
    ftp->ftable = (cs_float*) csound->Calloc(csound, sizeof(cs_float)*(flen+1));
    cs_double  tpdlen = TWOPI / (cs_double) flen;
    cs_float *ftable = ftp->ftable;
    uint32_t i;
    int32_t ltest, lobits;
    for (ltest = flen, lobits = 0;
           (ltest & MAXLEN) == 0L;
           lobits++, ltest <<= 1)
        ;
    ftp->lobits   = lobits;
    i = (1 << lobits);
    ftp->lomask   = (int32) (i - 1);
    ftp->lodiv    = FL(1.0) / (cs_float) i;        /*    & other useful vals   */
    ftp->flen = ftp->flenfrms = flen;
    ftp->fno = -1;
    ftp->lenmask = flen - 1;
    ftp->nchanls = 1;
    for (i = 1; i<ftp->flen; i++)
      ftable[i] = (cs_float) sin(i*tpdlen);
    ftable[0] = ftable[ftp->flen] = FL(0.0);
    csound->sinetable = ftp;
    return;
}

/* alloc ftable space for fno (or replace one) */
/*  set ftp to point to that structure         */

static CS_NOINLINE FUNC *ftalloc(const FGDATA *ff)
{
    CSOUND  *csound = ff->csound;
    FUNC    *ftp;

    ftgrow(csound, ff->fno);
    ftp = csound->flist[ff->fno];

    if (UNLIKELY(ftp != NULL)) {
      csound->Warning(csound, Str("replacing previous ftable %d\n"), ff->fno);
      if (ff->flen != (int32)ftp->flen) {       /* if redraw & diff len, */
        csound->flist[ff->fno] = NULL;
        ftfree(csound, ftp);                          /*   release old space   */
        ftp = NULL;
        if (UNLIKELY(csound->actanchor.nxtact != NULL)) { /*   & chk for danger */
          csound->Warning(csound, Str("ftable %d relocating due to size change"
                                      "\n         currently active instruments "
                                      "may find this disturbing\n"), ff->fno);
        }
      }
      else {
                                    /* else clear it to zero */
        cs_float *tmp = ftp->ftable;
        /* the memset below drops args on the floor: release it first */
        csound->Free(csound, ftp->args);
        memset((void*) ftp->ftable, 0, sizeof(cs_float)*(ff->flen+1));
        memset((void*) ftp, 0, sizeof(FUNC));
        ftp->ftable = tmp; /* restore table pointer */
      }
    }
    if (ftp == NULL) {                      /*   alloc space as reqd */
      csound->flist[ff->fno] = ftp = (FUNC*) csound->Calloc(csound, sizeof(FUNC));
      ftp->ftable = (cs_float*) csound->Calloc(csound, (1+ff->flen) * sizeof(cs_float));
    }
    ftp->fno = (int32) ff->fno;
    ftp->flen = ff->flen;
    return ftp;
}


static FUNC *gen01_defer_load(CSOUND *csound, int32_t fno);
int32_t csoundGetTable(CSOUND *csound, cs_float **tablePtr, int32_t tableNum)
{
    FUNC    *ftp;

    if (UNLIKELY((uint32_t) (tableNum - 1) >= (uint32_t) csound->maxfnum))
      goto err_return;
    ftp = csound->flist[tableNum];
    if (UNLIKELY(ftp == NULL))
      goto err_return;
    if (!ftp->flen) {
      ftp = gen01_defer_load(csound, tableNum);
      if (UNLIKELY(ftp == NULL))
        goto err_return;
    }
    *tablePtr = ftp->ftable;
    return (int32_t) ftp->flen;
 err_return:
    *tablePtr = (cs_float*) NULL;
    return -1;
}


int32_t csoundGetTableArgs(CSOUND *csound, cs_float **argsPtr, int32_t tableNum)
{
    FUNC    *ftp;
    if (UNLIKELY((uint32_t) (tableNum - 1) >= (uint32_t) csound->maxfnum))
      goto err_return;
    ftp = csound->flist[tableNum];
    if (UNLIKELY(ftp == NULL))
      goto err_return;
    *argsPtr = ftp->args;
    return (int32_t) ftp->argcnt;

 err_return:
    *argsPtr = (cs_float*) NULL;
    return -1;
}

int32_t csoundTableLength(CSOUND *csound, int32_t table) {
  cs_float *tablePtr;
  return csoundGetTable(csound, &tablePtr, table);
}

/************************************************/
/* New FT interface, subsumming all previous    */
/* functions into a single one, can be called   */
/* at any stage                                 */
/* find ptr to a deferred-size ftable structure */
/***********************************************/
/* Matches the public FTFind function pointer in CSOUND. */
/* NOLINTNEXTLINE(readability-non-const-parameter) */
FUNC *csoundFTFind(CSOUND *csound, cs_float *argp)
{
    FUNC    *ftp;
    int32_t     fno = CS_FLOAT2LONG(*argp);

    /* Built-in sine table access: historically both -1 and 0 refer to the global sine */
    if (UNLIKELY(fno == -1 || fno == 0)) {
      if (UNLIKELY(csound->sinetable==NULL)) generate_sine_tab(csound);
      return csound->sinetable;
    }
    if (UNLIKELY(fno < 0 ||
                 fno > csound->maxfnum    ||
                 (ftp = csound->flist[fno]) == NULL)) {
      csound->InitError(csound, Str("Invalid ftable no. %f\n"), *argp);
      return NULL;
    }
    if (ftp->flen == 0) {
     if (LIKELY(csound->oparms->gen01defer))
       ftp = gen01_defer_load(csound, fno);
       else {
        csound->InitError(csound, Str("Invalid ftable no. %f\n"), *argp);
        return NULL;
    }
      if (UNLIKELY(ftp == NULL))
      csound->inerrcnt++;
    }
    return ftp;
}

/* read ftable values from a sound file */
/* stops reading when table is full     */

static int32_t gen01(FGDATA *ff, FUNC *ftp)
{
    if (UNLIKELY(ff->e.pcnt < 8)) {
      return csoundFtError(ff, Str("insufficient arguments\n"));
    }
    if (ff->csound->oparms->gen01defer) {
      /* We're deferring the soundfile load until performance time,
         so allocate the function table descriptor, save the arguments,
         and get out */
      if (ftp == NULL)
        ftp = ftalloc(ff);
      ftp->gen01args.gen01 = ff->e.p[4];
      ftp->gen01args.ifilno = ff->e.p[5];
      ftp->gen01args.iskptim = ff->e.p[6];
      ftp->gen01args.iformat = ff->e.p[7];
      ftp->gen01args.channel = ff->e.p[8];
      if (ff->e.strarg != NULL)
        strNcpy(ftp->gen01args.strarg, ff->e.strarg, SSTRSIZ);
      ftp->gen01args.deferred_length = ff->flen;
      ftp->gen01args.deferred_guardreq = ff->guardreq;
      /* A zero length tells FTFind and csoundGetTable to load on first use. */
      ftp->flen = 0;
      return OK;
    }
    return gen01raw(ff, ftp);
}

static void needsiz(CSOUND *csound, FGDATA *ff, int32 maxend)
{
    int32 nxtpow;
    maxend -= 1; nxtpow = 2;
    while (maxend >>= 1)
      nxtpow <<= 1;
    csoundMessage(csound, Str("non-deferred ftable %d needs size %d\n"),
                            (int32_t) ff->fno, nxtpow);
}

static const int32_t gen01_format_table[10] = {
    0,
    AE_CHAR,    AE_ALAW,    AE_ULAW,    AE_SHORT,    AE_LONG,
    AE_FLOAT,   AE_UNCH,    AE_24INT,   AE_DOUBLE
};

/* read ftable values from a sound file */
/* stops reading when table is full     */

static int32_t gen01raw(FGDATA *ff, FUNC *ftp)
{
    CSOUND  *csound = ff->csound;
    SOUNDIN *p;
    SOUNDIN tmpspace;
    SNDFILE *fd;
    int32_t     truncmsg = 0;
    int32   inlocs = 0;
    int32_t     def = 0, table_length = ff->flen + 1;

    p = &tmpspace;
    memset(p, 0, sizeof(SOUNDIN));
    {
      int32_t   fmt = (int32_t) CS_FLOAT2LRND(ff->e.p[7]);
      if (isstrcod(ff->e.p[5])) {
        if (ff->e.strarg[0] == '"') {
          int32_t len = (int32_t) strlen(ff->e.strarg) - 2;
          strNcpy(p->sfname, ff->e.strarg + 1, 512);
          if (len >= 0 && p->sfname[len] == '"')
            p->sfname[len] = '\0';
        }
        else {
          strNcpy(p->sfname, ff->e.strarg, 512);
        }
      }
      else {
        int32 filno = (int32) CS_FLOAT2LRND(ff->e.p[5]);
        if (filno >= 0 && filno <= csound->strsmax &&
            csound->strsets && csound->strsets[filno]) {
          strNcpy(p->sfname, csound->strsets[filno], 512);
        }
        else {
          snprintf(p->sfname, 512, "soundin.%d", filno);   /* soundin.filno */
        }
      }
      if (UNLIKELY(fmt < -9 || fmt > 9))
        return csoundFtError(ff, Str("invalid sample format: %d\n"), fmt);
      if (fmt<0)
        p->format = -gen01_format_table[-fmt];
      else p->format = 0;
    }
    p->skiptime = ff->e.p[6];
    p->channel  = (int32_t) CS_FLOAT2LRND(ff->e.p[8]);
    p->do_floatscaling = 0;
    if (UNLIKELY(p->channel < 0 /* || p->channel > ALLCHNLS-1 */)) {
      return csoundFtError(ff, Str("channel %d illegal\n"), (int32_t) p->channel);
    }
    if (p->channel == 0)                      /* snd is chan 1,2,..8 or all */
      p->channel = ALLCHNLS;
    p->analonly = 0;
    if (UNLIKELY(ff->flen == 0 && (csound->oparms->msglevel & 7))) {
      csoundMessage(csound, Str("deferred alloc for %s\n"), p->sfname);
    }
    if (UNLIKELY((fd = sndgetset(csound, p))==NULL)) {
      /* sndinset to open the file  */
      return csoundFtError(ff, Str("Failed to open file %s\n"), p->sfname);
    }
    if (ff->flen == 0) {                      /* deferred ftalloc requestd: */
      if (UNLIKELY((ff->flen = (int32_t) p->framesrem + 1) <= 0)) {
        /*   get minsize from soundin */
        return csoundFtError(ff, Str("deferred size, but filesize unknown\n"));
      }
      if (UNLIKELY(csound->oparms->msglevel & 7))
        csoundMessage(csound, Str("  defer length %d\n"), ff->flen - 1);
       if (p->channel == ALLCHNLS)
         ff->flen *= p->nchanls;
      ff->guardreq  = 1;                      /* presum this includes guard */
      ftp           = ftalloc(ff);            /*   alloc now, and           */
      ftp->lenmask  = 0L;                     /*   mark hdr partly filled   */
      def           = 1;
      ff->flen -= 1;
      table_length = ff->flen;
    }
    if (p->channel==ALLCHNLS) {
      ftp->nchanls  = p->nchanls;
    }
    else ftp->nchanls  = 1;
    ftp->flenfrms = ff->flen / ftp->nchanls;  /* VL fixed 8/10/19: using table nchnls */
    ftp->gen01args.sample_rate = (cs_float) p->sr;
    ftp->cvtbas =  p->sr * csound->onedsr;
    {
      SFLIB_INSTRUMENT lpd;
      int32_t ans = csound->SndfileCommand(csound,fd, SFC_GET_INSTRUMENT, &lpd, sizeof(SFLIB_INSTRUMENT));
      if (ans) {
        cs_double natcps;
#ifdef BETA
        if ((csound->oparms_.msglevel & 7) == 7) {
          csoundMessage(csound,
                  Str("Base Note : %u\tDetune    : %u\n"
                  "Low  Note : %u\tHigh Note : %u\n"
                  "Low  Vel. : %u\tHigh Vel. : %u\n"
                  "Gain      : %d\tCount     : %d\n"
                  "mode      : %d\n"
                  "start     : %d\tend       : %d\tcount  :%d\n"
                  "mode      : %d\n"
                  "start     : %d\tend       : %d\tcount  :%d\n\n"),
                  lpd.basenote, 0U, lpd.key_lo, lpd.key_hi,
                  lpd.velocity_lo, lpd.velocity_hi, lpd.gain, lpd.loop_count,
                  lpd.loops[0].mode, lpd.loops[0].start, lpd.loops[0].end,
                  lpd.loops[0].count, lpd.loops[1].mode, lpd.loops[1].start,
                  lpd.loops[1].end, lpd.loops[1].count);
        }
#endif
        natcps = pow(2.0, ((cs_double) ((int32_t) lpd.basenote - 69)
                           + (cs_double) lpd.detune * 0.01) / 12.0) * csound->A4;
        ftp->cpscvt = ftp->cvtbas / natcps;
        ftp->loopmode1 = (lpd.loops[0].mode == SF_LOOP_NONE ? 0 :
                          lpd.loops[0].mode == SF_LOOP_FORWARD ? 1 :
                          2);
        ftp->loopmode2 = (lpd.loops[1].mode == SF_LOOP_NONE ? 0 :
                          lpd.loops[1].mode == SF_LOOP_FORWARD ? 1 :
                          2);
         ftp->begin1 = lpd.loops[0].start;
        ftp->begin2 = lpd.loops[1].start;
        if (ftp->loopmode1)             /* Greg Sullivan */
          ftp->end1 = lpd.loops[0].end;
        else
          ftp->end1 = ftp->flenfrms;    /* Greg Sullivan */
        ftp->end2 = lpd.loops[1].end;
        if (UNLIKELY(ftp->end1 > ff->flen || ftp->end2 > ff->flen)) {
          int32 maxend;
          csound->Warning(csound,
                          Str("GEN1: input file truncated by ftable size\n"));
          if ((maxend = ftp->end1) < ftp->end2)
            maxend = ftp->end2;
          csoundMessage(csound,
                          Str("\tlooping endpoint %d exceeds ftsize %d\n"),
                          maxend, ff->flen);
          needsiz(csound, ff, maxend);
          truncmsg = 1;
        }
      }
      else {
        ftp->cpscvt = FL(0.0);          /* else no looping possible   */
        ftp->loopmode1 = 0;
        ftp->loopmode2 = 0;
        ftp->end1 = ftp->flenfrms;      /* Greg Sullivan */
      }
    }
    /* read sound with opt gain */

    if (UNLIKELY((inlocs=getsndin(csound, fd, ftp->ftable, table_length, p)) < 0)) {
      return csoundFtError(ff, Str("GEN1 read error\n"));
    }

    if (UNLIKELY(p->audrem > 0 && !truncmsg && p->framesrem > ff->flen)) {
      /* Reduce msg */
      csound->Warning(csound, Str("GEN1: file truncated by ftable size\n"));
      csound->Warning(csound, Str("\taudio samps %d exceeds ftsize %d\n"),
                              (int32) p->framesrem, (int32) ff->flen);
      needsiz(csound, ff, (int32_t) p->framesrem);
    }
    ftp->soundend = inlocs / ftp->nchanls;   /* record end of sound samps */
    csound->FileClose(csound, p->fd, CSFILE_CLOSE_SYNC);
    if (def) {
      cs_float *tab = ftp->ftable;
      ftresdisp(ff, ftp);       /* VL: 11.01.05  for deferred alloc tables */
      tab[ff->flen] = tab[0];  /* guard point */
      ftp->flen -= 1;  /* exclude guard point */
    }
    return OK;
}

/* GEN 43 (c) Victor Lazzarini, 2004 */

static int32_t gen43(FGDATA *ff, FUNC *ftp)
{
    CSOUND          *csound = ff->csound;
    cs_float           *fp = ftp->ftable;
    cs_float           *filno;
    int32_t             nvals = ff->e.pcnt - 4;
    cs_float           channel;
    char            filename[MAXNAME];
    PVOCEX_MEMFILE  pp;
    uint32          framesize, bins;
    size_t          blockalign;
    uint32          frames, i, j;
    const cs_float32     *startp;
    cs_double          accum = 0.0;

    if (UNLIKELY(nvals != 2)) {
      return csoundFtError(ff, Str("wrong number of ftable arguments\n"));
    }

    filno = &ff->e.p[5];
    if (isstrcod(ff->e.p[5]))
      strname_bounded(csound, filename, MAXNAME, ff->e.strarg);
    else
      strarg2name_bounded(csound, filename, sizeof(filename), filno, "pvoc.", 0);

    if (UNLIKELY(csoundPVOCEX_LoadFile(csound, filename, &pp) != 0))
      return csoundFtError(ff, Str("Failed to load PVOC-EX file\n"));
    if (UNLIKELY(pp.chans <= 0 || pp.nframes % pp.chans != 0))
      return csoundFtError(ff, Str("incomplete PVOC-EX channel frames\n"));

    channel = ff->e.p[6];
    if (UNLIKELY(!(channel >= FL(0.0) && channel <= pp.chans) ||
                 channel != (int32_t) channel))
      return csoundFtError(ff, Str("illegal channel number\n"));

    framesize = pp.fftsize+2;
    bins = framesize/2;
    frames = pp.nframes;

    if (channel > 0) {
      startp = pp.data + (size_t) framesize * ((int32_t) channel - 1);
      blockalign = (size_t) framesize * pp.chans;
      frames /= pp.chans;                 /* frames in the selected channel */
    }
    else {
      startp = pp.data;
      blockalign = framesize;             /* read all channels */
    }

    if (UNLIKELY(bins > (uint32) (ftp->flen+1))) {
      return csoundFtError(ff, Str("ftable size too small\n"));
    }

    for (i=0; i<framesize; i+=2) {
      for (j=0; j < frames; j++) {
        accum += startp[j * blockalign + i];
      }
      fp[i/2] = (cs_float) (accum/frames);
      accum = 0.0;
    }
    if (bins == ftp->flen + 1)
      ff->guardreq = 1;                    /* preserve the Nyquist bin */
    return OK;
}

static int32_t gen44(FGDATA *ff, FUNC *ftp)
{
    /*
      This Gen routine calculates a stiffness matrix for scanu/scanu2.
    */

    cs_float   *fp;
    CSOUND  *csound = ff->csound;
    FILE    *filp;
    void    *fd;
    char buff[80];
    char *sizeText, *end;
    intmax_t parsedSize;
    uint64_t matrixLength64;
    size_t matrixIndex;
    int32_t matrixSize, matrixLength, foundClose;
    int32_t i, j, n, result = OK;
    cs_float stiffness;

    if (isstrcod(ff->e.p[5])) {
      strname_bounded(csound, buff, sizeof(buff), ff->e.strarg);
    }
    else
      strarg2name_bounded(csound, buff, sizeof(buff), &(ff->e.p[5]), "stiff.", 0);
    fd = csound->FileOpen(csound, &filp, CSFILE_STD, buff, "r",
                           "SFDIR;SSDIR;INCDIR", CSFTYPE_FLOATS_TEXT, 0);
    if (UNLIKELY(fd == NULL))
      return csoundFtError(ff, Str("GEN44: Failed to open file %s\n"), buff);
    if (UNLIKELY(fgets(buff, sizeof(buff), filp) == NULL)) {
      result = csoundFtError(ff, Str("GEN44: Failed to read matrix file\n"));
      goto gen44done;
    }
    if (strncmp(buff, "<MATRIX", 7) != 0) {
      result = csoundFtError(ff, Str("GEN44: No header in matrix file\n"));
      goto gen44done;
    }
    sizeText = &buff[7];
    while (isspace((unsigned char)*sizeText))
      sizeText++;
    if (strncmp(sizeText, "size=", 5) != 0) {
      result = csoundFtError(ff, Str("GEN44: No header in matrix file\n"));
      goto gen44done;
    }
    sizeText += 5;
    errno = 0;
    parsedSize = strtoimax(sizeText, &end, 10);
    foundClose = 0;
    while (isspace((unsigned char)*end))
      end++;
    if (*end == '>') {
      end++;
      foundClose = 1;
      while (isspace((unsigned char)*end))
        end++;
    }
    if (UNLIKELY(end == sizeText || errno == ERANGE ||
                 !foundClose || *end != '\0' || parsedSize <= 0 ||
                 parsedSize > INT32_MAX)) {
      result = csoundFtError(ff, Str("GEN44: Invalid matrix size\n"));
      goto gen44done;
    }
    matrixSize = (int32_t) parsedSize;
    matrixLength64 = (uint64_t) matrixSize * (uint64_t) matrixSize;
    if (UNLIKELY(matrixLength64 > INT32_MAX ||
                 matrixLength64 + 1 > SIZE_MAX / sizeof(cs_float))) {
      result = csoundFtError(ff, Str("GEN44: Matrix size is too large\n"));
      goto gen44done;
    }
    matrixLength = (int32_t) matrixLength64;
    if (ftp == NULL) {
      ff->flen = matrixLength;
      ftp = ftalloc(ff);
      fp = ftp->ftable;
    }
    else if (ff->flen < matrixLength) {
      fp = csound->Calloc(csound,
                          ((size_t) matrixLength + 1) * sizeof(cs_float));
      csound->Free(csound, ftp->ftable);
      ftp->ftable = fp;
      ftp->flen = ff->flen = matrixLength;
      ftp->flenfrms = matrixLength;
      if (matrixLength <= MAXLEN && IS_POW_TWO(matrixLength)) {
        ftp->lenmask = matrixLength - 1;
        for (i = matrixLength, ftp->lobits = 0;
             i < MAXLEN;
             ftp->lobits++, i <<= 1)
          ;
      }
      else {
        ftp->lenmask = 0xFFFFFFFF;
        ftp->lobits = 0;
      }
      i = 1 << ftp->lobits;
      ftp->lomask = i - 1;
      ftp->lodiv = FL(1.0) / (cs_float) i;
    }
    else {
      fp = ftp->ftable;
      memset(fp, '\0', (size_t) ff->flen * sizeof(cs_float));
    }
    while (fgets(buff, sizeof(buff), filp) != NULL) {
      if (strncmp(buff, "</MATRIX>", 8) == 0)
        break;
#if defined(USE_DOUBLE)
      n = sscanf(buff, " %d %d %" CS_DOUBLE_SCAN " \n", &i, &j, &stiffness);
#else
      n = sscanf(buff, " %d %d %f \n", &i, &j, &stiffness);
#endif
      if (n == 2)
        stiffness = FL(1.0);
      else if (n != 3) {
        result = csoundFtError(ff, Str("GEN44: format error\n"));
        goto gen44done;
      }
      if (i < 1 || i > matrixSize || j < 1 || j > matrixSize) {
        result = csoundFtError(ff, Str("GEN44: Out of range\n"));
        goto gen44done;
      }
      matrixIndex =
        (size_t) (i - 1) * (size_t) matrixSize + (size_t) (j - 1);
      fp[matrixIndex] = stiffness;
    }
    if (UNLIKELY(ferror(filp))) {
      result = csoundFtError(ff, Str("GEN44: Failed to read matrix file\n"));
      goto gen44done;
    }
    if (ff->e.p[4] > 0)
      ff->e.p[4] = -44;
 gen44done:
    csound->FileClose(csound, fd, CSFILE_CLOSE_SYNC);
    return result;
}

static int32_t gen51(FGDATA *ff, FUNC *ftp)    /* Gab 1/3/2005 */
{
    int32_t     j, grade, numgrades, basekeymidi, nvals;
    int64_t     notenum;
    cs_float   basefreq, factor, interval;
    cs_float   *fp = ftp->ftable, *pp;
    CSOUND  *csound = ff->csound;

    if (UNLIKELY(ff->e.pcnt>=PMAX)) {
      csound->Warning(csound, Str("using extended arguments\n"));
    }
    nvals       = ff->flen;
    pp          = &(ff->e.p[5]);
    if (UNLIKELY(ff->e.pcnt < 9))
      return csoundFtError(ff, Str("GEN51: insufficient arguments\n"));
    if (UNLIKELY(!(pp[0] >= FL(1.0) &&
                   (cs_double) pp[0] <= ff->e.pcnt - 8) ||
                 pp[0] != (int32_t) pp[0]))
      return csoundFtError(ff,
                           Str("GEN51: invalid grade count or too few ratios\n"));
    if (UNLIKELY(!((cs_double) pp[3] >= INT32_MIN &&
                   (cs_double) pp[3] <= (INT32_MAX + 0.0)) ||
                 pp[3] != (int32_t) pp[3]))
      return csoundFtError(ff, Str("GEN51: base key must be a 32-bit integer\n"));
    numgrades   = (int32_t) pp[0];
    interval    = pp[1];
    basefreq    = pp[2];
    basekeymidi = (int32_t) pp[3];
    pp += 4;

    /* A distance from a valid base key can exceed the 32-bit range. */
    for (j = 0; j < nvals; j++) {
      cs_float x;
      notenum = j;
      if (notenum < basekeymidi) {
        notenum = basekeymidi - notenum;
        grade  = (numgrades - (notenum % numgrades)) % numgrades;
        factor = -(cs_float) ((notenum + numgrades - 1) / numgrades);
      }
      else {
        notenum = notenum - basekeymidi;
        grade  = notenum % numgrades;
        factor = (cs_float) (notenum / numgrades);
      }
      factor = POWER(interval, factor);
      x = pp[grade];
      fp[j] = x * factor * basefreq;
    }
    return OK;
}

static int32_t gen52(FGDATA *ff, FUNC *ftp)
{
    CSOUND  *csound = ff->csound;
    cs_float   *src, *dst;
    FUNC    *f;
    int32_t     nchn, len, len2, i, j, k, n;
    int32_t     nargs = (int32_t) ff->e.pcnt - 4;

    if (UNLIKELY(ff->e.pcnt>=PMAX)) {
      csound->Warning(csound, Str("using extended arguments\n"));
    }
    if (UNLIKELY(nargs < 4)) {
      return csoundFtError(ff, Str("insufficient gen arguments\n"));
    }
    nchn = CS_FLOAT2LRND(ff->e.p[5]);
    if (UNLIKELY(((nchn * 3) + 1) != nargs)) {
      return csoundFtError(ff, Str("number of channels "
                             "inconsistent with number of args\n"));
    }
    len = ((int32_t) ftp->flen / nchn) * nchn;
    dst = ftp->ftable;
    memset(dst, 0, ftp->flen*sizeof(cs_float));
    /* for (i = len; i <= (int32_t) ftp->flen; i++) */
    /*   dst[i] = FL(0.0); */
    for (n = 0; n < nchn; n++) {
      cs_float *pp;
      pp = &(ff->e.p[(n * 3) + 6]);;
      f = csoundFTFind(csound, pp);
      if (UNLIKELY(f == NULL))
        return NOTOK;
      len2 = (int32_t) f->flen;
      src = f->ftable;
      i = n;
      j = CS_FLOAT2LRND(ff->e.p[(n * 3) + 7]);
      k = CS_FLOAT2LRND(ff->e.p[(n * 3) + 8]);
      while (i < len) {
        if (j >= 0 && j < len2)
          dst[i] = src[j];
        else
          dst[i] = FL(0.0);
        i += nchn;
        j += k;
      }
    }
    return OK;
}

static void gen53_apply_window(cs_float *buf, const cs_float *w,
                               int32_t npts, int32_t wpts, int32_t minphase)
{
    int64_t ph, ph_inc;
    int32_t     i, j;
    cs_float   pfrac;

    for (i = 1, j = 0; i < npts; i <<= 1, j++)
      ;
    if (!minphase) {
      ph = (int64_t) 0;
      ph_inc = ((int64_t) wpts << 32) >> j;
    }
    else {
      ph = (int64_t) wpts << 31;
      ph_inc = ((int64_t) wpts << 31) >> j;
    }
    for (i = 0; i <= npts; i++) {
      j = (int32_t) (ph >> 32);
      pfrac = (cs_float) ((int32_t) (((uint32_t) ph) >> 1));
      if (j >= wpts) {
        buf[i] *= w[wpts];
      }
      else {
        pfrac *= (FL(0.5) / (cs_float) 0x40000000);
        buf[i] *= (w[j] + ((w[j + 1] - w[j]) * pfrac));
      }
      ph += ph_inc;
    }
}

static void gen53_freq_response_to_ir(CSOUND *csound,
                                      cs_float *obuf, cs_float *ibuf, cs_float *wbuf,
                                      int32_t npts, int32_t wpts, int32_t mode)
{
    cs_float   *buf1, *buf2;
    cs_double  tmp;
    cs_float   scaleFac;
    int32_t     i, j, npts2 = (npts << 1);
    void *setup;

    scaleFac = csound->GetInverseRealFFTScale(csound, npts);
    /* ---- linear phase impulse response ---- */
    i = j = 0;
    do {
      obuf[i++] = (FABS(ibuf[j])) * scaleFac; j++;
      obuf[i++] = FL(0.0);
      obuf[i++] = -(FABS(ibuf[j]) * scaleFac); j++;
      obuf[i++] = FL(0.0);
    } while (i < npts);
    obuf[1] = FABS(ibuf[j]) * scaleFac;
    setup = csound->RealFFTSetup(csound, npts, FFT_INV);
    csound->RealFFT(csound, setup, obuf);
    obuf[npts] = FL(0.0);               /* clear guard point */
    if (wbuf != NULL && !(mode & 4))    /* apply window if requested */
      gen53_apply_window(obuf, wbuf, npts, wpts, 0);
    if (!(mode & 1)) {
      csound->Message(csound, Str("linear-phase output\n"));
      return;
    }
    /* ---- minimum phase impulse response ---- */
    scaleFac = csound->GetInverseRealFFTScale(csound, npts2);
    buf1 = (cs_float*) csound->Malloc(csound, sizeof(cs_float) * (size_t) npts2);
    buf2 = (cs_float*) csound->Malloc(csound, sizeof(cs_float) * (size_t) npts2);
    /* upsample magnitude response by a factor of 2, */
    /* and store result in obuf[0]...obuf[npts]      */
    for (j = 0; j < (npts >> 1); j++)
      buf1[j] = FL(0.0);
    for (i = 0; i < npts; i++, j++)
      buf1[j] = obuf[i];
    for ( ; j < npts2; j++)
      buf1[j] = FL(0.0);
    setup = csound->RealFFTSetup(csound, npts2, FFT_FWD);
    csound->RealFFT(csound, setup, buf1);
    for (i = j = 0; i < npts; i++, j += 2) {
      tmp = (cs_double) buf1[j];
      tmp = sqrt(tmp * tmp + 1.0e-20);
      obuf[i] = (cs_float) tmp;
    }
    tmp = (cs_double) buf1[1];
    tmp = sqrt(tmp * tmp + 1.0e-20);
    obuf[i] = (cs_float) tmp;
    /* calculate logarithm of magnitude response, */
    for (i = 0; i <= npts; i++) {
      buf1[i] = LOG(obuf[i]);
    }
    for (j = i - 2; i < npts2; i++, j--)    /* need full spectrum,     */
      buf1[i] = buf1[j];                    /* not just the lower half */
    csound->RealFFT(csound, setup, buf1);
    /* and convolve with 1/tan(x) impulse response */
    buf2[0] = FL(0.0);
    buf2[1] = FL(0.0);
    for (i = 2; i < npts2; i += 2) {
      buf2[i] = FL(0.0);
      buf2[i + 1] = (cs_float) (npts2 - i) / (cs_float) npts2;
    }
    csoundRealFFTMult(csound, buf1, buf1, buf2, npts2, scaleFac);
    /* store unwrapped phase response in buf1 */
    setup = csound->RealFFTSetup(csound, npts2, FFT_INV);
    csound->RealFFT(csound, setup, buf1);
    /* convert from magnitude/phase format to real/imaginary */
    for (i = 2; i < npts2; i += 2) {
      cs_double  ph;
      ph = (cs_double) buf1[i >> 1] / TWOPI;
      ph = TWOPI * cs_modf(ph, &tmp);
      ph = (ph < 0.0 ? ph + PI : ph - PI);
      tmp = -((cs_double) scaleFac * (cs_double) obuf[i >> 1]);
      buf2[i] = (cs_float) (tmp * cos(ph));
      buf2[i + 1] = (cs_float) (tmp * sin(ph));
    }
    buf2[0] = scaleFac * obuf[0];
    buf2[1] = scaleFac * obuf[npts];
    /* perform inverse FFT to get impulse response */
    setup = csound->RealFFTSetup(csound, npts2, FFT_INV);
    csound->RealFFT(csound, setup, buf2);
    /* copy output, truncating to table length + guard point */
    for (i = 0; i <= npts; i++)
      obuf[i] = buf2[i];
    csound->Free(csound, buf2);
    csound->Free(csound, buf1);
     csound->Message(csound, Str("minimum-phase output\n"));
    if (wbuf != NULL && !(mode & 8))    /* apply window if requested */
      gen53_apply_window(obuf, wbuf, npts, wpts, 1);
}

static int32_t gen53(FGDATA *ff, FUNC *ftp)
{
    CSOUND  *csound = ff->csound;
    cs_float   *srcftp, *dstftp, *winftp = NULL;
    int32_t     nargs = ff->e.pcnt - 4;
    int32_t     mode = 0, srcftno, winftno = 0,
      srcflen, dstflen = 0, winflen = 0;
    int32_t flag = 0, i;

    if (UNLIKELY(nargs < 1)) { // fail if src is not given,
                               // ignore any extra args
      return csoundFtError(ff,
                     Str("GEN53: invalid number of gen arguments\n"));
    }
    srcftno = (int32_t) CS_FLOAT2LRND(ff->e.p[5]);
    if (nargs > 1)
      mode = (int32_t) CS_FLOAT2LRND(ff->e.p[6]);
    if (nargs > 2)
      winftno = (int32_t) CS_FLOAT2LRND(ff->e.p[7]);
    srcflen = csoundGetTable(csound, &srcftp, srcftno);
    if (UNLIKELY(srcflen < 0)) {
      return csoundFtError(ff, Str("GEN53: invalid source table number\n"));
    }
    if (UNLIKELY(mode & (~15))) {
      return
        csoundFtError(ff, Str("GEN53: mode must be in the range 0 to 15\n"));
    }
    if (UNLIKELY(!(mode & 2) && srcflen > MAXLEN / 2))
      return csoundFtError(ff, Str("GEN53: source table too large\n"));
    dstflen = (mode & 2) ? srcflen : srcflen * 2;
    if (UNLIKELY(dstflen < 4 || !IS_POW_TWO(dstflen)))
      return csoundFtError(ff,
                          Str("GEN53: output size must be a power of two and at least 4\n"));
    if (winftno) {
      winflen = csoundGetTable(csound, &winftp, winftno);
      if (UNLIKELY(winflen <= 0)) {
        return csoundFtError(ff, Str("GEN53: invalid window table\n"));
      }
    }
    ff->flen = dstflen;
    if (ftp == NULL) {
      ftp = ftalloc(ff);
      flag = 1;
    }
    else if (ftp->flen != (uint32_t) dstflen) {
      ftp->ftable = (cs_float *) csound->ReAlloc(csound, ftp->ftable,
                                             sizeof(cs_float) * (dstflen + 1));
    }
    /* Deferred allocation and resizing must also update the lookup header. */
    ftp->flen = ftp->flenfrms = dstflen;
    ftp->nchanls = 1;
    ftp->gen01args.sample_rate = csound->esr;
    ftp->lenmask = dstflen - 1;
    for (i = dstflen, ftp->lobits = 0; i < MAXLEN; i <<= 1)
      ftp->lobits++;
    i = 1 << ftp->lobits;
    ftp->lomask = i - 1;
    ftp->lodiv = FL(1.0) / (cs_float) i;
    dstftp = ftp->ftable;
    if (mode & 2) {     /* if input data is impulse response: */
      cs_float *tmpft;
      int32_t   i, j;
      void *setup;
      tmpft = (cs_float*) csound->Calloc(csound, sizeof(cs_float)
                                              * (size_t) ((dstflen >> 1) + 1));
      memcpy(dstftp, srcftp, sizeof(cs_float) * (size_t) dstflen);
      setup = csound->RealFFTSetup(csound, dstflen, FFT_FWD);
      csound->RealFFT(csound, setup, dstftp);
      tmpft[0] = dstftp[0];
      for (i = 2, j = 1; i < dstflen; i += 2, j++)
        tmpft[j] = HYPOT(dstftp[i], dstftp[i + 1]);
      tmpft[j] = dstftp[1];
      csound->Message(csound,Str("GEN 53: impulse response input, "));
      gen53_freq_response_to_ir(csound, dstftp, tmpft, winftp,
                                        dstflen, winflen, mode);
      csound->Free(csound, tmpft);
    }
    else  {              /* input is frequency response: */
      csound->Message(csound, Str("GEN 53: amplitude response input, "));
      gen53_freq_response_to_ir(csound, dstftp, srcftp, winftp,
                                        dstflen, winflen, mode);
    }
    if(flag)
      ftresdisp(ff, ftp);
    return OK;
}

int32_t allocgen(CSOUND *csound, char *s, GEN fn)
{
    NAMEDGEN *n = (NAMEDGEN*) csound->namedgen;

    while (n != NULL) {
      if (strcmp(s, n->name) == 0)
        return n->genum;
      n = n->next;
    }
    /* Need to allocate */
    n = (NAMEDGEN*) csound->Malloc(csound, sizeof(NAMEDGEN));
    n->genum = csound->genmax++;
    n->next = (NAMEDGEN*) csound->namedgen;
    n->name = csound->Malloc(csound, strlen(s) + 1);
    strcpy(n->name, s);
    csound->namedgen = (void*) n;
    if (LIKELY(csound->gensub == NULL)) {
      csound->gensub = (GEN*) csound->Malloc(csound, csound->genmax * sizeof(GEN));
      memcpy(csound->gensub, or_sub, sizeof(or_sub));
    }
    else
      csound->gensub = (GEN*) csound->ReAlloc(csound, csound->gensub,
                                               csound->genmax * sizeof(GEN));
    csound->gensub[csound->genmax-1] = fn;
    return csound->genmax-1;
}


int32_t csoundIsNamedGEN(CSOUND *csound, int32_t num) {
    NAMEDGEN *n = (NAMEDGEN*) csound->namedgen;
    while (n != NULL) {
      if (n->genum == abs(num))
        return (int32_t) strlen(n->name);
      n = n->next;
    }
    return 0;
}



/* ODDITY:  does not stop when num found but continues to end; also not used!
   But has API use
 */
void csoundGetNamedGEN(CSOUND *csound, int32_t num, char *name, int32_t len) {
    NAMEDGEN *n = (NAMEDGEN*) csound->namedgen;
    while (n != NULL) {
      if (n->genum == abs(num)) {
        strNcpy(name,n->name,len+1);
        return;
      }
      n = n->next;
    }
}

// GEN49 used to be internal, now external named so we're calling it here
static int32_t gen49(FGDATA *ff, FUNC *ftp) {
  // need to call named gen49 here
  CSOUND *csound = ff->csound;
   NAMEDGEN *n = (NAMEDGEN*) csound->namedgen;
   int32_t genum;
    while (n) {
     if (strcmp(n->name, "gen49") == 0) {    /* Look up by name */
          ff->e.p[4] = genum = n->genum;
          break;
        }
        n = n->next;                            /*  and round again         */
      }
   if (UNLIKELY(n == NULL)) {
     return csoundFtError(ff, "%s\n", Str("GEN49 not defined"));
   }
   return csound->gensub[genum](ff,ftp);
}



#include "resize.h"

static int32_t warned = 0;          /* Thread Safe */
int32_t resize_table(CSOUND *csound, RESIZE *p)
{
    uint32_t fsize  = (uint32_t) CS_FLOAT2LRND(*p->nsize);
    int32_t fno  = (int32_t) CS_FLOAT2LRND(*p->fn);
    FUNC *ftp;

    if (UNLIKELY(warned==0)) {
      printf(Str("WARNING: EXPERIMENTAL CODE\n"));
      warned = 1;
    }
    if (UNLIKELY((ftp = csoundFTFind(csound, p->fn)) == NULL))
      return NOTOK;
    if (ftp->flen<fsize)
      ftp->ftable = (cs_float *) csound->ReAlloc(csound, ftp->ftable,
                                              sizeof(cs_float)*(fsize+1));
    ftp->flen = fsize+1;
    csound->flist[fno] = ftp;
    return OK;
}

static CS_NOINLINE FUNC *gen01_defer_load(CSOUND *csound, int32_t fno)
{
    FGDATA  ff;
    cs_float   pfields[9] = { FL(0.0) };
    char    strarg[SSTRSIZ];
    FUNC    *ftp = csound->flist[fno];
    cs_float   *args = ftp->args;
    int32_t argcnt = ftp->argcnt, result;

    /* The soundfile hasn't been loaded yet, so call GEN01 */
    strNcpy(strarg, ftp->gen01args.strarg, sizeof(strarg));
    memset(&ff, 0, sizeof(FGDATA));
    ff.csound = csound;
    ff.fno = fno;
    ff.flen = ftp->gen01args.deferred_length;
    ff.guardreq = ftp->gen01args.deferred_guardreq;
    ff.e.strarg = strarg;
    ff.e.opcod = 'f';
    ff.e.pcnt = 8;
    ff.e.p = pfields;
    ff.e.p[1] = (cs_float) fno;
    ff.e.p[3] = (cs_float) ff.flen;
    ff.e.p[4] = ftp->gen01args.gen01;
    ff.e.p[5] = ftp->gen01args.ifilno;
    ff.e.p[6] = ftp->gen01args.iskptim;
    ff.e.p[7] = ftp->gen01args.iformat;
    ff.e.p[8] = ftp->gen01args.channel;
    /* A deferred-size load replaces the table header. Keep its arguments
       alive across that replacement and attach them to the loaded table. */
    ftp->args = NULL;
    ftp->flen = ff.flen;
    result = gen01raw(&ff, ftp);
    ftp = csound->flist[fno];
    ftp->args = args;
    ftp->argcnt = argcnt;
    ftp->sr = csound->esr;
    if (UNLIKELY(result != 0)) {
      ftp->flen = 0;
      csoundErrorMsg(csound,
                        Str("Deferred load of '%s' failed\n"), strarg);
      return NULL;
    }
    if (ff.e.p[3] != FL(0.0))
      ftresdisp(&ff, ftp);
    return ftp;
}
