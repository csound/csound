/*
    swritestr.c:

    Copyright (C) 2011 John ffitch (after Barry Vercoe)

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

#include "csoundCore.h"                                  /*    SWRITESTR.C  */
#include "engine_clock.h"
#include <math.h>
#include <stdlib.h>
#include <ctype.h>
#include "corfile.h"
#include "sread.h"

static SRTBLK *nxtins(SRTBLK *), *prvins(SRTBLK *);
static char   *pfout(CSOUND *,SRTBLK *, char *, int32_t,  int32_t,  CORFIL *sco);
static char   *nextp(CSOUND *,SRTBLK *, char *, int32_t,  int32_t,  CORFIL *sco);
static char   *prevp(CSOUND *,SRTBLK *, char *, int32_t,  int32_t,  CORFIL *sco);
static char   *ramp(CSOUND *,SRTBLK *, char *, int32_t,  int32_t,  CORFIL *sco);
static char   *expramp(CSOUND *,SRTBLK *, char *, int32_t,  int32_t,CORFIL *sco);
static char   *randramp(CSOUND *,SRTBLK *, char *, int32_t,  int32_t,  CORFIL *sco);
static char   *pfStr(CSOUND *,char *, int32_t,  int32_t,  CORFIL *sco);
static char   *fpnum(CSOUND *,char *, int32_t,  int32_t,  CORFIL *sco);

static void fltout(CSOUND *csound, cs_float n, CORFIL *sco)
{
    char *c, buffer[1024]; 
#if defined(__MINGW32__)
#ifdef USE_DOUBLE
    CS_SPRINTF(buffer, "%.17lg", n);
#else
    CS_SPRINTF(buffer, "%.9g", n);
#endif
#else
    CS_SPRINTF(buffer, "%a", (cs_double)n);
#endif
    /* corfile_puts(buffer, sco); */
    for (c = buffer; *c != '\0'; c++)
      corfile_putc(csound, *c, sco);      
}

/*
   The 'first' parameter was added so that the
   copies of p2 and p3 are made only in scores
   loaded before the first compilation before
   performance starts; in this case swritestr()
   is called with first = 1;
   In the case of scores passed in after Csound
   is running, events are scheduled as RT events
   through the linevent mechanism (linevent.c)
   and in that scenario, cannot contain duplicate
   p2 and p3 values. In this case, swritestr() is
   called with first = 0;
   VL - new in Csound 6.
*/

void swritestr(CSOUND *csound, CORFIL *sco, int32_t first)
{
    SRTBLK *bp;
    char   *p, c, isntAfunc;
    int32_t    lincnt, pcnt=0;

    if (UNLIKELY((bp = csound->frstbp) == NULL))
      return;

    lincnt = 0;
    if ((c = bp->text[0]) != 'w'
        && c != 's' && c != 'e') {      /*   if no warp stmnt but real data,  */
      /* create warp-format indicator */
      if (first) corfile_puts(csound, "w 0 60\n", sco);
      lincnt++;
    }
 nxtlin:
    lincnt++;                           /* now for each line:           */
    p = bp->text;
    c = *p++;
    isntAfunc = 1;
    switch ((int32_t) c) {
    case 'z':
      csound->DebugMsg(csound, "skip z\n");
      //corfile_putc('\n', sco);
      break;
    case 'f':
      isntAfunc = 0;
      /* fall through */
    case 'q':
    case 'i':
    case 'd':
    case 'a':
      corfile_putc(csound, c, sco);
      corfile_putc(csound, *p, sco);
      if (*p++ == LF)                                /* no p-field   */
        break;
      while ((c = *p++) != SP && c != LF)
        corfile_putc(csound, c, sco);                /* put p1       */
      corfile_putc(csound, c, sco);
      if (c == LF)
        break;
      fltout(csound, bp->p2val, sco);                        /* put p2val,   */
      corfile_putc(csound, SP, sco);
      if (first) fltout(csound, bp->newp2, sco);             /*   newp2,     */
      while ((c = *p++) != SP && c != LF)
        ;
      corfile_putc(csound, c, sco);                /*   and delim  */
      if (c == LF)
        break;
      pcnt = 3;
      if (isntAfunc) {
        fltout(csound, bp->p3val, sco);                      /* put p3val,   */
        corfile_putc(csound, SP, sco);
        if (first) fltout(csound, bp->newp3, sco);           /*   newp3,     */
        while ((c = *p++) != SP && c != LF)
          ;
      }
      else { /*make sure p3s (table length) are ints */
        char temp[256];
        snprintf(temp,256,"%d ",(int32)bp->p3val);   /* put p3val  */
        fpnum(csound,temp, lincnt, pcnt, sco);
        corfile_putc(csound, SP, sco);
        if (first) {
          snprintf(temp,256,"%d ",(int32)bp->newp3);   /* put newp3  */
          fpnum(csound,temp, lincnt, pcnt, sco);
        }
        while ((c = *p++) != SP && c != LF)
          ;
      }
      while (c != LF) {
        pcnt++;
        corfile_putc(csound, SP, sco);
        p = pfout(csound,bp,p,lincnt,pcnt, sco);     /* now put each pfield  */
        c = *p++;
      }
      corfile_putc(csound, '\n', sco);
      break;
    case 's':
      if (bp->pcnt > 0) {
        char buffer[80];
        if(engine_status(csound) & CS_STATE_COMP) // realtime event
        CS_SPRINTF(buffer, "e  %f %f\n", bp->p2val, bp->newp2);
        else // score event
        CS_SPRINTF(buffer, "f 0  %f %f\n", bp->p2val, bp->newp2);
        corfile_puts(csound, buffer, sco);
      }
      corfile_putc(csound, c, sco);
      corfile_putc(csound, LF, sco);
      break;
    case 'e':
      if (bp->pcnt > 0) {
        char buffer[80];
        if(engine_status(csound) & CS_STATE_COMP) // realtime event
        CS_SPRINTF(buffer, "e  %f %f\n", bp->p2val, bp->newp2);
        else // score event
        CS_SPRINTF(buffer, "f 0  %f %f\n", bp->p2val, bp->newp2);
        corfile_puts(csound, buffer, sco);
      }
      /* Before the start, the score of an async compile after the first
         one is queued as realtime events, where an e ends the performance
         at once. */
      else if (first || (engine_status(csound) & CS_STATE_COMP))
        corfile_putc(csound, c, sco);
      corfile_putc(csound, LF, sco);
      break;
    case 'w':
    case 't':
      corfile_putc(csound, c, sco);
      while ((c = *p++) != LF)        /* put entire line      */
        corfile_putc(csound, c, sco);
      corfile_putc(csound, LF, sco);
      break;
    case 'x':
    case 'y':
    case -1:
      break;
    default:
      csound->Message(csound,
                      Str("swrite: unexpected opcode %c, section %d line %d\n"),
                      c, csound->sectcnt, lincnt);
      break;
    }
    if ((bp = bp->nxtblk) != NULL)
      goto nxtlin;
}

static char *pfout(CSOUND *csound, SRTBLK *bp, char *p,
                   int32_t lincnt, int32_t pcnt, CORFIL *sco)
{
    switch (*p) {
    case 'n':
      p = nextp(csound, bp,p, lincnt, pcnt, sco);
      break;
    case 'p':
      p = prevp(csound, bp,p, lincnt, pcnt, sco);
      break;
    case '<':
    case '>':
      p = ramp(csound, bp,p, lincnt, pcnt, sco);
      break;
    case '(':
    case ')':
      p = expramp(csound, bp, p, lincnt, pcnt, sco);
      break;
    case '~':
      p = randramp(csound, bp, p, lincnt, pcnt, sco);
      break;
    case '"':
      p = pfStr(csound, p, lincnt, pcnt, sco);
      break;
    default:
      p = fpnum(csound, p, lincnt, pcnt, sco);
      break;
    }
    return(p);
}

static SRTBLK *nxtins(SRTBLK *bp) /* find nxt note with same p1 */
{
    cs_float p1;
    p1 = bp->p1val;
    if(!IsStringCode(p1)) {
    while ((bp = bp->nxtblk) != NULL
           && (bp->p1val != p1 || bp->text[0] != 'i'))
      ;
    } else  { // if str use insno as p1val is nan
           int insno = bp->insno;
           while ((bp = bp->nxtblk) != NULL
             && (bp->insno != insno || bp->text[0] != 'i'))
      ;   
    }
    return(bp);
}
static SRTBLK *prvins(SRTBLK *bp) /* find prv note with same p1 */
{
{
  cs_float p1;
  p1 = bp->p1val;
  if(!IsStringCode(p1)) {
    while ((bp = bp->prvblk) != NULL
           && (bp->p1val != p1 || bp->text[0] != 'i'))
      ;
   } else { // if str use insno as p1val is nan
    int insno = bp->insno;
    while ((bp = bp->prvblk) != NULL
           && (bp->insno != insno || bp->text[0] != 'i'))
      ;
   }
    return(bp);
}
}

static char *nextp(CSOUND *csound, SRTBLK *bp, char *p,
                   int32_t lincnt, int32_t pcnt, CORFIL *sco)
{
    char *q;
    int32_t n;

    q = p;
    p++;                                    /* 1st char     */
    if (UNLIKELY(*p != 'p'))                /* 2nd char     */
      goto error;
    p++;
    n = 999;
    if (isdigit(*p))
      n = *p++ - '0';
    if (isdigit(*p))                       /* n is np subscript no */
      n = 10*n + (*p++ - '0');
    if (UNLIKELY(*p != SP && *p != LF))
      goto error;
    if (LIKELY((bp = nxtins(bp)) != NULL   /* for nxtins, same p1  */
               && n <= bp->pcnt)) {
      char *field = bp->text;
      while (n--)
        while (*field++ != SP)             /*   go find the pfield */
          ;
      if (UNLIKELY(*field == '?'))         /* one being followed: a cycle */
        goto error;
      *q = '?';
      pfout(csound,bp,field,lincnt,pcnt,sco); /* and put it out    */
      *q = 'n';
    }
    else {
    error:
      csound->Message(csound,Str("swrite: output, sect%d line%d p%d makes"
                      " illegal reference to "),
        csound->sectcnt,lincnt,pcnt);
      while (q < p)
        csound->Message(csound,"%c", *q++);
      while (*p != SP && *p != LF)
        csound->Message(csound,"%c", *p++);
      csound->Message(csound,Str("   Zero substituted\n"));
      corfile_putc(csound, '0', sco);
    }
    return(p);
}

static char *prevp(CSOUND *csound, SRTBLK *bp, char *p,
                   int32_t lincnt, int32_t pcnt, CORFIL *sco)
{
    char *q;
    int32_t n;

    q = p;
    p++;                                    /* 1st char     */
    if (UNLIKELY(*p != 'p'))                /* 2nd char     */
      goto error;
    p++;
    n = 999;
    if (isdigit(*p))
      n = *p++ - '0';
    if (isdigit(*p))                /* n is np subscript no */
      n = 10*n + (*p++ - '0');
    if (UNLIKELY(*p != SP && *p != LF))
      goto error;
    if (LIKELY((bp = prvins(bp)) != NULL   /* for prvins, same p1, */
               && n <= bp->pcnt)) {
      char *field = bp->text;
      while (n--)
        while (*field++ != SP)      /*   go find the pfield */
          ;
      if (UNLIKELY(*field == '?'))  /* one being followed: a cycle */
        goto error;
      *q = '?';
      pfout(csound,bp,field,lincnt,pcnt, sco); /* and put it out */
      *q = 'p';
    }
    else {
    error:
      csound->Message(csound,
          Str("swrite: output, sect%d line%d p%d makes illegal reference to "),
          csound->sectcnt,lincnt,pcnt);
      while (q < p)
        csound->Message(csound,"%c", *q++);
      while (*p != SP && *p != LF)
        csound->Message(csound,"%c", *p++);
      csound->Message(csound,Str("   Zero substituted\n"));
      corfile_putc(csound, '0', sco);
    }
    return(p);
}

static char *ramp(CSOUND *csound, SRTBLK *bp, char *p,
                  int32_t lincnt, int32_t pcnt, CORFIL *sco)
  /* NB np's may reference a ramp but ramps must terminate in valid nums */
{
    char    *q;
    char    *psav;
    SRTBLK  *prvbp, *nxtbp;
    cs_float   pval, qval, rval, p2span;
    int32_t     pnum, n;

    psav = ++p;
    if (UNLIKELY(*psav != SP && *psav != LF))
      goto error1;
    pnum = 0;
    q = bp->text;
    while (q < p)
      if (*q++ == SP)
        pnum++;
    prvbp = bp;
 backup:
    if (LIKELY((prvbp = prvins(prvbp)) != NULL)) {
      if (UNLIKELY(pnum > prvbp->pcnt))
        goto error2;
      p = prvbp->text;
      n = pnum;
      while (n--)
        while (*p++ != SP)
          ;
      if (*p == '>' || *p == '<')
        goto backup;
    }
    else goto error2;
    nxtbp = bp;
 forwrd:
    if (LIKELY((nxtbp = nxtins(nxtbp)) != NULL)) {
      if (UNLIKELY(pnum > nxtbp->pcnt))
        goto error2;
      q = nxtbp->text;
      n = pnum;
      while (n--)
        while (*q++ != SP)
          ;
      if (*q == '>' || *q == '<')
        goto forwrd;
    }
    else goto error2;
    pval = stof(csound, p);     /* the error msgs generated by stof     */
    qval = stof(csound, q);                         /*   are misleading */
    if (UNLIKELY((p2span = nxtbp->newp2 - prvbp->newp2) <= 0))
      goto error2;
    rval = (qval - pval) * (bp->newp2 - prvbp->newp2) / p2span + pval;
    fltout(csound, rval, sco);
    return(psav);

 error1:
    csound->Message(csound,
        Str("swrite: output, sect%d line%d p%d has illegal ramp symbol\n"),
        csound->sectcnt,lincnt,pcnt);
    goto put0;
 error2:
    csound->Message(csound, Str("swrite: output, sect%d line%d p%d ramp "
                                "has illegal forward or backward ref\n"),
                            csound->sectcnt, lincnt, pcnt);
 put0:
    corfile_putc(csound, '0', sco);
    return(psav);
}

static char *expramp(CSOUND *csound, SRTBLK *bp, char *p,
                     int32_t lincnt, int32_t pcnt, CORFIL *sco)
  /* NB np's may reference a ramp but ramps must terminate in valid nums */
{
    char    *q;
    char    *psav;
    SRTBLK  *prvbp, *nxtbp;
    cs_float   pval, qval, rval;
    cs_double  p2span;
    int32_t     pnum, n;

    psav = ++p;
    if (UNLIKELY(*psav != SP && *psav != LF))
      goto error1;
    pnum = 0;
    q = bp->text;
    while (q < p)
      if (*q++ == SP)
        pnum++;
    prvbp = bp;
 backup:
    if (LIKELY((prvbp = prvins(prvbp)) != NULL)) {
      if (UNLIKELY(pnum > prvbp->pcnt))
        goto error2;
      p = prvbp->text;
      n = pnum;
      while (n--)
        while (*p++ != SP)
          ;
      if (*p == '}' || *p == '{' || *p == '(' || *p == ')')
        goto backup;
    }
    else goto error2;
    nxtbp = bp;
 forwrd:
    if (LIKELY((nxtbp = nxtins(nxtbp)) != NULL)) {
      if (UNLIKELY(pnum > nxtbp->pcnt))
        goto error2;
      q = nxtbp->text;
      n = pnum;
      while (n--)
        while (*q++ != SP)
          ;
      if (*q == '}' || *q == '{' || *q == '(' || *q == ')')
        goto forwrd;
    }
    else goto error2;
    pval = stof(csound, p);     /* the error msgs generated by stof     */
    qval = stof(csound, q);                         /*   are misleading */
    p2span = (cs_double)(nxtbp->newp2 - prvbp->newp2);
    if (UNLIKELY(p2span <= 0.0 || pval == FL(0.0) || (qval / pval) <= FL(0.0)))
      goto error2;
/*  printf("pval=%f qval=%f span = %f\n", pval, qval, p2span); */
    rval = pval * (cs_float)pow((cs_double)(qval/pval),
                             (cs_double)(bp->newp2 - prvbp->newp2) / p2span);
/*  printf("rval=%f bp->newp2=%f prvbp->newp2-%f\n",
           rval, bp->newp2, prvbp->newp2); */
    fltout(csound, rval, sco);
    return(psav);

 error1:
    csound->Message(csound,Str("swrite: output, sect%d line%d p%d has illegal"
                   " expramp symbol\n"),
               csound->sectcnt,lincnt,pcnt);
    goto put0;
 error2:
    csound->Message(csound, Str("swrite: output, sect%d line%d p%d expramp "
                                "has illegal forward or backward ref\n"),
                            csound->sectcnt, lincnt, pcnt);
 put0:
    corfile_putc(csound, '0', sco);
    return(psav);
}

static char *randramp(CSOUND *csound, SRTBLK *bp, char *p,
                      int32_t lincnt, int32_t pcnt, CORFIL *sco)
  /* NB np's may reference a ramp but ramps must terminate in valid nums */
{
    char    *q;
    char    *psav;
    SRTBLK  *prvbp, *nxtbp;
    cs_float   pval, qval, rval;
    int32_t     pnum, n;

    psav = ++p;
    if (UNLIKELY(*psav != SP && *psav != LF))
      goto error1;
    pnum = 0;
    q = bp->text;
    while (q < p)
      if (*q++ == SP)
        pnum++;
    prvbp = bp;
 backup:
    if (LIKELY((prvbp = prvins(prvbp)) != NULL)) {
      if (UNLIKELY(pnum > prvbp->pcnt))
        goto error2;
      p = prvbp->text;
      n = pnum;
      while (n--)
        while (*p++ != SP)
          ;
      if (UNLIKELY(*p == '~'))
        goto backup;
    }
    else goto error2;
    nxtbp = bp;
 forwrd:
    if (LIKELY((nxtbp = nxtins(nxtbp)) != NULL)) {
      if (UNLIKELY(pnum > nxtbp->pcnt))
        goto error2;
      q = nxtbp->text;
      n = pnum;
      while (n--)
        while (*q++ != SP)
          ;
      if (*q == '~')
        goto forwrd;
    }
    else goto error2;
    pval = stof(csound, p);     /* the error msgs generated by stof     */
    qval = stof(csound, q);                         /*   are misleading */
    rval = (cs_float) (((cs_double) (csound->Rand31(&(csound->randSeed1)) - 1)
                     / 2147483645.0) * ((cs_double) qval - (cs_double) pval)
                    + (cs_double) pval);
    fltout(csound, rval, sco);
    return(psav);

 error1:
    csound->Message(csound,Str("swrite: output, sect%d line%d p%d has illegal"
                   " randramp symbol\n"),
               csound->sectcnt,lincnt,pcnt);
    goto put0;
 error2:
    csound->Message(csound,Str("swrite: output, sect%d line%d p%d randramp has"
                               " illegal forward or backward ref\n"),
               csound->sectcnt,lincnt,pcnt);
 put0:
    corfile_putc(csound, '0', sco);
    return(psav);
}

static char *pfStr(CSOUND *csound, char *p, int32_t lincnt, int32_t pcnt, CORFIL *sco)
{                             /* moves quoted ascii string to SCOREOUT file */
    char *q = p;              /*   with no internal format chk              */
    corfile_putc(csound, *p++, sco);
    while (*p != '"') {
      corfile_putc(csound, *p++, sco);
      if (*(p-1)=='\\') corfile_putc(csound, *p++, sco);
    }
    corfile_putc(csound, *p++, sco);
    if (UNLIKELY(*p != SP && *p != LF)) {
      csound->Message(csound, Str("swrite: output, sect%d line%d p%d "
                                  "has illegally terminated string   "),
                              csound->sectcnt, lincnt, pcnt);
      while (q < p)
        csound->Message(csound,"%c", *q++);
      while (*p != SP && *p != LF)
        csound->Message(csound,"%c", *p++);
      csound->Message(csound,"\n");
    }
    return(p);
}

static char *fpnum(CSOUND *csound, char *p,
                   int32_t lincnt, int32_t pcnt, CORFIL *sco) /* moves ascii string */
  /* to SCOREOUT file with fpnum format chk */
/* CONSIDER USING SIMPLER CODE */
{
    char *q;
    int32_t dcnt = 0;
    //printf(">>>>%20s\n", p);
    q = p;
    if (*p == '+')
      p++;
    if (*p == '-')
      corfile_putc(csound, *p++, sco);
    if (*p=='0' && *(p+1)=='x') {
      while (!isspace(*p)) {
        corfile_putc(csound, *p++, sco);
        //dcnt++;                 /* Not used so delete? */
      }
      return p;
    }
    while (isdigit(*p)) {
      //      printf("*p=%c\n", *p);
      corfile_putc(csound, *p++, sco);
      dcnt++;
    }
    //    printf("%d:output: %s<<\n", __LINE__, sco);
    if (*p == '.')
      corfile_putc(csound, *p++, sco);
    while (isdigit(*p)) {
      corfile_putc(csound, *p++, sco);
      dcnt++;
    }
    //    printf("%d:output: %s<<\n", __LINE__, sco);
    if (*p == 'E' || *p == 'e') { /* Allow exponential notation */
      corfile_putc(csound, *p++, sco);
      dcnt++;
      if (*p == '+' || *p == '-') {
        corfile_putc(csound, *p++, sco);
        dcnt++;
      }
      while (isdigit(*p)) {
        corfile_putc(csound, *p++, sco);
        dcnt++;
      }
    }
    //    printf("%d:output: %s<<\n", __LINE__, sco);
    if (UNLIKELY((*p != SP && *p != LF) || !dcnt)) {
      csound->Message(csound,Str("swrite: output, sect%d line%d p%d has "
                                 "illegal number  "),
                      csound->sectcnt,lincnt,pcnt);
      while (q < p)
        csound->Message(csound,"%c", *q++);
      while (*p != SP && *p != LF)
        csound->Message(csound,"%c", *p++);
      csound->Message(csound,Str("    String truncated\n"));
      if (!dcnt)
        corfile_putc(csound, '0', sco);
    }
    return(p);
}
