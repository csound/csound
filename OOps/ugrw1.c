/*
    ugrw1.c:

    Copyright (C) 1997 Robin Whittle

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

/* These files are based on Robin Whittle's
 *       ugrw1.c of 27 August 1996
 * and   ugrw1.h of 7 January 1995
 *
 * In February 1997, John Fitch reformatted the comments and
 * cleaned up some code in printksset() - which was working fine
 * but was inelegantly coded.
 * In February 1998, John Fitch modified the code wrt types so it
 * compiled with MicroSoft C without warnings.
 *
 *
 * Copyright notice - Robin Whittle  25 February 1997
 *
 * Documentation files, and the original .c and .h files, with more
 * spaced out comments, are available from http://www.firstpr.com.au
 *
 * The code in both ugrw1 and ugrw2 is copyright Robin Whittle.
 * Permission is granted to use this in whole or in part for any
 * purpose, provided this copyright notice remains intact and
 * any alterations to the source code, including comments, are
 * clearly indicated as such.
 */

#include "csoundCore.h"
#include "engine_clock.h"
#include "ugrw1.h"
#include <math.h>
#include <ctype.h>
#include "csound_standard_types.h"

/*****************************************************************************/
/*****************************************************************************/
/*****************************************************************************/
/*****************************************************************************/

/* Subroutines for reading absolute time. */

/* timek()
 *
 * Called at i rate or k rate, by timek, itimek, timesr or itemes.
 *
 * This is based on global variable kcounter in insert.c.
 * Since is apparently is not declared in a header file, we must declare it
 * an external.
 * Actually moved to the glob structure -- JPff march 2002
 */

int32_t timek(CSOUND *csound, RDTIME *p)
{
    IGN(csound);
    /* Read the global variable kcounter and turn it into a float.   */
    *p->rslt = (cs_float) CS_KCNT;
    return OK;
}

/* timesr() */
int32_t timesr(CSOUND *csound, RDTIME *p)
{
    /* Read the global variable kcounter divide it by the k rate.    */
    IGN(csound);
    *p->rslt = (cs_float) CS_KCNT * CS_ONEDKR;
    return OK;
}

int32_t elapsedcycles(CSOUND *csound, RDTIME *p)
{
    IGN(csound);
    /* Read the global variable kcounter and turn it into a float.   */
    *p->rslt = (cs_float) CS_KCNT - 1;
    return OK;
}

/* timesr() */
int32_t elapsedtime(CSOUND *csound, RDTIME *p)
{
    /* Read the global variable kcounter divide it by the k rate.    */
    IGN(csound);
    *p->rslt = (cs_float) (CS_KCNT - 1) * CS_ONEDKR;
    return OK;
}


/*-----------------------------------*/

/* Subroutines to read time for this instance of the instrument. */

/* instimset() runs at init time and keeps a record of the time then
 * in the RDTIME data structure.
 * Returns 0.
 */
int32_t instimset(CSOUND *csound, RDTIME *p)
{
   IGN(csound);
   p->instartk = CS_KCNT;
    *p->rslt = FL(0.0);
    return OK;
}

/* instimek()
 *
 * Read difference between the global variable kcounter and the starting
 * time of this instance. Return it as a float.
 */
int32_t instimek(CSOUND *csound, RDTIME *p)
{
    IGN(csound);
    *p->rslt = (cs_float) (CS_KCNT - p->instartk);
    return OK;
}


/* eventcycles()
 *
 * Read difference between the global variable kcounter and the starting
 * time of this instance. Return it as a float.
 */
int32_t eventcycles(CSOUND *csound, RDTIME *p)
{
    IGN(csound);
    *p->rslt = (cs_float) (CS_KCNT - p->instartk - 1);
    return OK;
}

/* insttimes()
 *
 * Read difference between the global variable kcounter and the starting
 * time of this instance.  Return it as a float in seconds.
 */
int32_t instimes(CSOUND *csound, RDTIME *p)
{
    IGN(csound);
    *p->rslt = (cs_float) (CS_KCNT - p->instartk) * CS_ONEDKR;
    return OK;
}

/* eventtime()
 *
 * Read difference between the global variable kcounter and the starting
 * time of this instance.  Return it as a float in seconds.
 */
int32_t eventtime(CSOUND *csound, RDTIME *p)
{
    IGN(csound);
    *p->rslt = (cs_float) (CS_KCNT - p->instartk - 1) * CS_ONEDKR;
    return OK;
}

/*****************************************************************************/
/*****************************************************************************/

/* Printing at k rate - printk. */

/* printkset is called when the instance of the instrument is initialised. */

int32_t printkset(CSOUND *csound, PRINTK *p)
{
    /* Set up ctime so that if it was 0 or negative, it is set to a low value
     * to ensure that the print cycle happens every k cycle.  This low value is
     * 1 / ekr     */
    /* Not sure this mattersin revised version.  Would just work! -- JPff */
    if (*p->ptime < CS_ONEDKR)
      p->ctime = FL(0.0);
    else
      p->ctime = *p->ptime * CS_EKR;

    /* Set up the number of spaces.
       Limit to 120 for people with big screens or printers.
     */
    p->pspace = (int32_t) *p->space;
    if (UNLIKELY(p->pspace < 0L))
      p->pspace = 0L;
    else if (UNLIKELY(p->pspace > 120L))
      p->pspace = 120L;

    //printf("printkset: ctime = %f\n", p->ctime);
    p->printat = CS_KCNT;
    p->initialised = -1;
    return OK;
}
/*************************************/

/* printk
 *
 * Called on every k cycle. It must decide when to do a print operation.
 */
int32_t printk(CSOUND *csound, PRINTK *p)
{
    if (UNLIKELY(p->initialised != -1))
      csound->PerfError(csound, &(p->h), Str("printk not initialised\n"));

    //printf("printk: KCNT = %llu\n", CS_KCNT);
    //printf("printat = %lf\n", p->printat);
    /* Now test if the cycle number has reached the next print time */
    if (p->printat <= CS_KCNT-1) {
      /* Do the print cycle.
       * Print instrument number and time. Instrument number stuff from
       * printv() in disprep.c.
       */
      if(p->h.insdshead->instr->opcode_info == NULL)
         csound->MessageS(csound, CSOUNDMSG_ORCH, "instr %d:",
                               (int32_t)p->h.insdshead->p1.value);
       else
        csound->MessageS(csound, CSOUNDMSG_ORCH,
                         "UDO %s:", p->h.insdshead->instr->opcode_info->name); //
 
       csound->MessageS(csound, CSOUNDMSG_ORCH, Str("\ttime %11.5f: "),
                               engine_time_samples(csound)/CS_ESR-CS_ONEDKR);
      /* Print spaces and then the value we want to read.   */
      if (p->pspace > 0L) {
        char  s[128];   /* p->pspace is limited to 120 in printkset() above */
        memset(s, ' ', 128 /*(size_t) p->pspace */);
        s[p->pspace] = '\0';
        csound->MessageS(csound, CSOUNDMSG_ORCH, "%s", s);
      }
      if (*p->named)
        csound->MessageS(csound, CSOUNDMSG_ORCH, "%s = %11.5f\n",
                         p->h.optext->t.inlist->arg[1], *p->val);
      else
        csound->MessageS(csound, CSOUNDMSG_ORCH, "%11.5f\n", *p->val);
      p->printat = CS_KCNT + p->ctime - 1;
    }
    return OK;
}

/*---------------------------------------------------------------------------*/

/* printks() and printksset() */

/* Printing at k rate with a string * and up to four variables - printks. */

#define ESC (0x1B)

/* printksset_ reads a format into txtstring, at init and when printks'
   format changes during performance. A format that does not fit is NOTOK,
   for the caller to report. */
static int32_t printksset_(PRINTKS *p, char *sarg)
{
    char        *sdest;
    /* The last byte stays the terminator the memset writes. */
    const char  *send = p->txtstring + sizeof(p->txtstring) - 1;
    char        temp, tempn;

    memset(p->txtstring, 0, 8192);   /* This line from matt ingalls */
    sdest = p->txtstring;
    /* Copy the string to the storage place in PRINTKS.
     *
     * We will look out for certain special codes and write special
     * bytes directly to the string.
     *
     * There is probably a more elegant way of doing this, then using
     * the look flag.  I could use goto - but I would rather not.      */
    /* This is really a if then else if...
     * construct and is currently grotty -- JPff */
    while (*sarg) {
      temp  = *sarg++;
      tempn = *sarg--;
      /* A backslash that ends the format escapes nothing. */
      if (temp == '\\' && tempn == '\0') break;
      /* Each case writes one byte, and a single tilde or %% two. */
      if (UNLIKELY(sdest >= send)) return NOTOK;
      /* Look for a single caret and insert an escape char.  */
      if ((temp  == '^') && (tempn != '^')) {
        *sdest++ = ESC;
      }
/* Look for a cs_double caret and insert a single caret - stepping forward  one */
      else if ((temp  == '^') && (tempn == '^')) {
        *sdest++ = '^';
        sarg++;
      }
/* Look for a single tilde and insert an escape followed by a '['.
 * ESC[ is the escape sequence for ANSI consoles */
      else if ((temp  == '~') && (tempn != '~')) {
        if (UNLIKELY(sdest + 1 >= send)) return NOTOK;
        *sdest++ = ESC;
        *sdest++ = '[';
      }
/* Look for a cs_double tilde and insert a tilde caret - stepping forward one.  */
      else if ((temp  == '~') && (tempn == '~')) {
        *sdest++ = '~';
        sarg++;
      }
      /* Look for \n, \N etc */
      else if (temp == '\\') {
        switch (tempn) {
        case 'r': case 'R':
          *sdest++ = '\r';
          sarg++;
          break;
        case 'n': case 'N':
          *sdest++ = '\n';
          sarg++;
          break;
        case 't': case 'T':
          *sdest++ = '\t';
          sarg++;
          break;
        case 'a': case 'A':
          *sdest++ = '\a';
          sarg++;
          break;
        case 'b': case 'B':
          *sdest++ = '\b';
          sarg++;
          break;
        case '\\':
          *sdest++ = '\\';
          sarg++;
          break;
        default:
          *sdest++ = tempn;
          sarg++;
          break;
        }
      }
      /* %% goes to sprints whole, which prints one percent sign, and the
         character after it is not an escape. */
      else if (temp == '%' && tempn == '%') {
        if (UNLIKELY(sdest + 1 >= send)) return NOTOK;
        *sdest++ = '%';
        *sdest++ = '%';
        sarg++;
      }
      /* This case is from matt ingalls */
      else if (temp == '%' && tempn != '%' ) {
        /* an extra option to specify tab and
           return as %t and %r*/
        /* allowing for %% escape -- VL */
        switch (tempn) {
        case 'r': case 'R':
          *sdest++ = '\r';
          sarg++;
          break;
        case 'n': case 'N':
          *sdest++ = '\n';
          sarg++;
          break;
        case 't': case 'T':
          *sdest++ = '\t';
          sarg++;
          break;
        case '!':     /* and a ';' */
          *sdest++ = ';';
          sarg++;
          break;
          // case '%':             /* Should we do this? JPff */
          // *sdest++ = '%';       /* No. VL */
          // sarg++;
          // break;
        default:
          *sdest++ = temp;
          break;
        }
      }
      else {
        /* If none of these match, then copy the character directly
         * and try again.      */
        *sdest++ = temp;
      }
      /* Increment pointer and process next character until end of string.  */
      ++sarg;
    }
    return OK;
}

/* printksset is called when the instance of the instrument is initialised.
   A format given then: none, or one too long, is an init error. */
static int32_t printksset_init(CSOUND *csound, PRINTKS *p, char *sarg)
{
    if (*p->ptime < CS_ONEDKR)
      p->ctime = CS_ONEDKR;
    else
      p->ctime = *p->ptime * CS_EKR;
    if(!p->h.insdshead->reinitflag)
       p->printat = CS_KCNT;
    if (sarg == NULL) return csoundInitError(csound, Str("null string\n"));
    if (UNLIKELY(printksset_(p, sarg) != OK))
      return csoundInitError(csound,
                             Str("format too long in formatted printing\n"));
    p->initialised = -1;
    return OK;
}

/* Keep a copy of the format in space reserved to fit about twice its size
   (at least 256 bytes), so changes to a format of similar or smaller size
   during performance do not need to allocate again. */
static int32_t printksset_saveformat(CSOUND *csound, PRINTKS *p,
                                     const char *sarg)
{
    size_t len = strlen(sarg);
    if (p->old == NULL || p->oldsize < len + 1) {
      size_t size = 2 * len + 1;
      char *buf;
      if (size < 256)
        size = 256;
      buf = (char *) csound->ReAlloc(csound, p->old, size);
      if (UNLIKELY(buf == NULL))
        return NOTOK;
      p->old = buf;
      p->oldsize = size;
    }
    memcpy(p->old, sarg, len + 1);
    return OK;
}

/* Followup (async realtime): an init-time turnoff (e.g. turnoff2i) can run
   deinit_pass on the event-insertion thread while the audio thread is still
   inside printks_S, because Engine sets retired_epoch and clears actflg only
   after deinit_pass returns. Freeing p->old here can then race an in-flight
   printks_S. No lock-free, non-leaking fix fits in this file alone: deferring
   the free still has to outlast render users, and not freeing it leaks when
   free_inactive_instances reclaims INSDS. Engine should defer opcode buffer
   deinit past its retirement check, or the saved format should live inline
   in PRINTKS with no deinit so INSDS reclamation governs its lifetime.
   Open PR #3842 addresses the Engine side with put_off_deactivation /
   note_is_rendered, deferring deactivation while another thread renders
   the note until between blocks on the performance side.
   */
int32_t printksset_deinit(CSOUND *csound, PRINTKS *p)
{
    csound->Free(csound, p->old);
    p->old = NULL;
    p->oldsize = 0;
    return OK;
}

/* printks keeps a copy of its format, to see when it changes. */
int32_t printksset_S(CSOUND *csound, PRINTKS *p){
    char *sarg = ((STRINGDAT*)p->ifilcod)->data;
    int32_t err = printksset_init(csound, p, sarg);
    if (UNLIKELY(err != OK)) return err;
    /* An earlier note of this instance, or a reinit, may have made room. */
    if (UNLIKELY(printksset_saveformat(csound, p, sarg) != OK))
      return csoundInitError(csound, Str("memory allocation failure\n"));
    return OK;
}

int32_t printksset(CSOUND *csound, PRINTKS *p){
    return printksset_init(csound, p, csoundGetArgString(csound, *p->ifilcod));
}


//perform a sprintf-style format  -- matt ingalls
/* void sprints_local(char *outstring, char *fmt, cs_float **kvals, int32_t numVals) */
/* { */
/*     char strseg[8192]; */
/*     int32_t i = 0, j = 0; */
/*     char *segwaiting = 0; */
/*     puts(fmt); */
/*     while (*fmt) { */
/*       if (*fmt == '%') { */
/*         /\* if already a segment waiting, then lets print it *\/ */
/*         if (segwaiting) { */
/*           cs_float xx = (j>=numVals? FL(0.0) : *kvals[j]); */
/*           /\* printf("***xx = %f (int32_t)(xx+.5)=%d round=%d mode=%d\n", *\/ */
/*           /\*        xx, (int32_t)(xx+.5), CS_FLOAT2LRND(xx), fegetround()); *\/ */
/*           strseg[i] = '\0'; */

/*           switch (*segwaiting) { */
/*           case 'd': */
/*           case 'i': */
/*           case 'o': */
/*           case 'x': */
/*           case 'X': */
/*           case 'u': */
/*           case 'c': */
/*             snprintf(outstring, 8196, strseg, (int32_t)CS_FLOAT2LRND(xx)); */
/*             break; */
/*           case 'h': */
/*             snprintf(outstring, 8196, strseg, (int32_t16)CS_FLOAT2LRND(xx)); */
/*             break; */
/*           case 'l': */
/*             snprintf(outstring, 8196, strseg, (int32_t32)CS_FLOAT2LRND(xx)); */
/*             break; */

/*           default: */
/*          printf("strseg:%s - %c\n", strseg, *segwaiting); */
/*             CS_SPRINTF(outstring, strseg, xx); */
/*             break; */
/*           } */
/*           outstring += strlen(outstring); */

/*           i = 0; */
/*           segwaiting = 0; */

/* // prevent potential problems if user didnt give enough input params */
/*           if (j < numVals-1) */
/*             j++; */
/*         } */

/*         /\* copy the '%' *\/ */
/*         strseg[i++] = *fmt++; */

/*         /\* find the format code *\/ */
/*         segwaiting = fmt; */
/*         while (*segwaiting && !isalpha(*segwaiting)) */
/*           segwaiting++; */
/*       } */
/*       else */
/*         strseg[i++] = *fmt++; */
/*     } */

/*     if (i) { */
/*       strseg[i] = '\0'; */
/*       if (segwaiting) { */
/*         cs_float xx = (j>=numVals? FL(0.0) : *kvals[j]); */
/*            /\* printf("***xx = %f (int32_t)(xx+.5)=%d round=%d mode=%d\n", *\/ */
/*            /\*       xx, (int32_t)(xx+.5), CS_FLOAT2LRND(xx), fegetround()); *\/ */
/*        switch (*segwaiting) { */
/*         case 'd': */
/*         case 'i': */
/*         case 'o': */
/*         case 'x': */
/*         case 'X': */
/*         case 'u': */
/*         case 'c': */
/*           snprintf(outstring, 8196, strseg, (int32_t)CS_FLOAT2LRND(xx)); */
/*           break; */
/*         case 'h': */
/*           snprintf(outstring, 8196, strseg, (int16)CS_FLOAT2LRND(xx)); */
/*           break; */
/*         case 'l': */
/*           snprintf(outstring, 8196, strseg, (int32_t)CS_FLOAT2LRND(xx)); */
/*           break; */

/*         default: */
/*           CS_SPRINTF(outstring, strseg, xx); */
/*           break; */
/*         } */
/*       } */
/*       else */
/*         snprintf(outstring, 8196, "%s", strseg); */
/*     } */
/* } */
/* VL - rewritten 1/16
   escaping %% correctly now.
 */
static int32_t sprints(char *outstring,  char *fmt, cs_float **kvals, int32_t numVals)
{
    char tmp[64],cc;
    int32_t j = 0;
    /* What every caller's buffer holds, the terminator included. A conversion
       too long for tmp is an error, and so is anything that starts when the
       buffer is already full; a conversion's own output is cut to fit, as
       snprintf has always done. */
    int32_t len = 8192;
    while (*fmt) {
      if (*fmt == '%') {
        if (*(fmt+1) == '%') {
          if (UNLIKELY(len < 2)) return NOTOK;
          *outstring++ = *fmt++;
          /* *outstring++ = */ fmt++;
          len-=1;
        }
        else if (*(fmt+1) && isspace(*(fmt+1))) {
          if (UNLIKELY(len < 3)) return NOTOK;
          *outstring++ = *fmt++;
          *outstring++ = *fmt++;
          len-=2;
        }
        else {
          int32_t n = 1;
          int32_t written;
          char check='%';
          if (UNLIKELY(len < 2)) return NOTOK;
          tmp[0] = check;
          while (n < (int32_t) sizeof(tmp) - 1 && *(fmt+n) &&
                !isblank(*(fmt+n))) {
            tmp[n] = *(fmt+n);
            if (isalpha(tmp[n])) { check = tmp[n]; break;}
            n++;
          }
          if (UNLIKELY(n >= (int32_t) sizeof(tmp) - 1)) return NOTOK;
          tmp[n] = *(fmt+n);
          tmp[n+1] = '\0';
          if (*(fmt+n)) n++;    /* not past the format's own terminator */
          if (j>=numVals) return NOTOK;
          switch (check) {
          case 'd':
          case 'i':
          case 'o':
          case 'x':
          case 'X':
          case 'u':
            snprintf(outstring, len, tmp, CS_FLOAT2LRND(*kvals[j]));
            break;
          case 'c':
            cc  = (char) CS_FLOAT2LRND(*kvals[j]);
            snprintf(outstring, len, tmp, cc);
            break;
          case 's':
            {
              if (csoundGetTypeForArg(kvals[j]) == &CS_VAR_TYPE_S)
                snprintf(outstring, len, tmp,  ((STRINGDAT*)kvals[j])->data);
              else snprintf(outstring, len, tmp, "??");
              break;
            }
          default:
            //puts(fmt);
            snprintf(outstring, len, tmp, *kvals[j]);
            break;
          }
          if (j < numVals-1)
            j++;
          fmt += n;
          written = (int32_t) strlen(outstring);
          outstring += written;
          len -= written;
        }
      }
      else {
        if (UNLIKELY(len < 2)) return NOTOK;
        *outstring++ = *fmt++; *outstring = '\0';
        len--;
      }
    }
    *outstring = '\0';
    return OK;
}


/*************************************/

/* printks is called on every k cycle
 * It must decide when to do a
 * print operation.
 */
int32_t printks(CSOUND *csound, PRINTKS *p)
{
    char        string[8192]; /* matt ingals replacement */

    /*-----------------------------------*/
    if (UNLIKELY(p->initialised != -1))
      csound->PerfError(csound, &(p->h), Str("printks not initialised\n"));
    if (p->printat <= CS_KCNT-1) {
      //string[0]='\0';           /* incase of empty string */
      memset(string,0,8192);
      if (sprints(string, p->txtstring, p->kvals, p->INOCOUNT-2)!=OK)
        return
          csound->PerfError(csound,  &(p->h),
                            Str("Insufficient arguments, or a format too long, in formatted printing\n"));
      csound->MessageS(csound, CSOUNDMSG_ORCH, "%s", string);
      p->printat = CS_KCNT + p->ctime -1;
    }
    return OK;
}

/* The string overload may receive a new format during performance. */
int32_t printks_S(CSOUND *csound, PRINTKS *p)
{
    char *sarg = ((STRINGDAT *) p->ifilcod)->data;
    if (UNLIKELY(sarg == NULL))
      return csoundPerfError(csound, &(p->h), Str("null string\n"));
    if (p->old == NULL || strcmp(sarg, p->old) != 0) {
      if (UNLIKELY(printksset_(p, sarg) != OK))
        return csound->PerfError(csound, &(p->h),
                                 Str("format too long in formatted printing\n"));
      if (UNLIKELY(printksset_saveformat(csound, p, sarg) != OK))
        return csound->PerfError(csound, &(p->h),
                                 Str("memory allocation failure\n"));
    }
    return printks(csound, p);
}

/* matt ingalls --  i-rate prints */
int32_t printsset(CSOUND *csound, PRINTS *p)
{
  if(p->INOCOUNT > 1) {
    PRINTKS pk;
    char    string[8192];
    cs_float ptime = 1;
    string[0] = '\0';    /* necessary as sprints is not nice */
    pk.h = p->h;
    pk.ifilcod = p->ifilcod;
    pk.ptime = &ptime;
    int32_t err = printksset(csound, &pk);
    if (UNLIKELY(err != OK)) return err;
    memset(string,0,8192);
    if (sprints(string, pk.txtstring, p->kvals, p->INOCOUNT-1)!=OK)
        return
          csound->InitError(csound,
                            Str("Insufficient arguments, or a format too long, in formatted printing\n"));
    csound->MessageS(csound, CSOUNDMSG_ORCH, "%s", string);
  }
  else if(isstrcod(*p->ifilcod)) {
    const char *s = csound->GetArgString(csound, *p->ifilcod);
    if (UNLIKELY(s == NULL))
      return csound->InitError(csound, Str("null string\n"));
    csound->Message(csound, "%s", s);
  }
  else csound->Message(csound, "%f\n", *p->ifilcod);
    return OK;
}

int32_t printsset_S(CSOUND *csound, PRINTS *p)
{
  if(p->INOCOUNT > 1) {
    PRINTKS pk;
    char   string[8192];
    cs_float ptime = 1;
    string[0] = '\0';    /* necessary as sprints is not nice */
    pk.h = p->h;
    pk.ifilcod = p->ifilcod;
    pk.ptime = &ptime;
    int32_t err = printksset_init(csound, &pk,
                                  ((STRINGDAT*)p->ifilcod)->data);
    if (UNLIKELY(err != OK)) return err;
    memset(string,0,8192);
    if (sprints(string, pk.txtstring, p->kvals, p->INOCOUNT-1)!=OK)
        return
          csound->InitError(csound,
                            Str("Insufficient arguments, or a format too long, in formatted printing\n"));
    csound->MessageS(csound, CSOUNDMSG_ORCH, "%s", string);
  } else csound->Message(csound, "%s", ((STRINGDAT*)p->ifilcod)->data);
    return OK;
}

int32_t printset_S(CSOUND *csound, PRINTS *p)
{
  csound->Message(csound, "%s\n", ((STRINGDAT*)p->ifilcod)->data);
  return OK;
}




/*****************************************************************************/

/* peakk and peak ugens */

/* peakk()
 *
 * Write the absolute value of the input argument to the output if the former
 * is higher. */
int32_t peakk(CSOUND *csound, PEAK *p)
{
   IGN(csound);
    if (*p->kpeakout < FABS(*p->xsigin)) {
      *p->kpeakout = FABS(*p->xsigin);
    }
    return OK;
}

/* peaka()
 *
 * Similar to peakk, but looks at an a rate input variable. */
int32_t peaka(CSOUND *csound, PEAK *p)
{
    IGN(csound);
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    cs_float   *peak, pp;
    cs_float   *asigin;

    asigin = p->xsigin;
    peak = p->kpeakout;
    pp = *peak;
    if (UNLIKELY(early)) nsmps -= early;
    for (n=offset;n<nsmps;n++) {
      cs_float x = FABS(asigin[n]);
      if (pp < x) pp = x;
    }
    *peak = pp;
    return OK;
}

/*****************************************************************************/

/* Gab 21-8-97 */
/* print a k variable each time it changes (useful for MIDI control sliders) */

int32_t printk2set(CSOUND *csound, PRINTK2 *p)
{
    IGN(csound);
    p->pspace = (int32_t)*p->space;
    if (UNLIKELY(p->pspace < 0))
      p->pspace = 0;
    else if (UNLIKELY(p->pspace > 120))
      p->pspace = 120;
    p->oldvalue = FL(-1.12123e35);  /* hack to force printing first value */
    return OK;
}

/* Gab 21-8-97 */
/* print a k variable each time it changes (useful for MIDI control sliders) */

int32_t printk2(CSOUND *csound, PRINTK2 *p)
{
    cs_float   value = *p->val;

    if (p->oldvalue != value) {
     if(p->h.insdshead->instr->opcode_info == NULL)      
       csound->MessageS(csound, CSOUNDMSG_ORCH, "instr %d:",
                                               (int32_t)p->h.insdshead->p1.value);
     else
     csound->MessageS(csound, CSOUNDMSG_ORCH,
                      "UDO %s:", p->h.insdshead->instr->opcode_info->name);
      if (p->pspace > 0) {
        char  s[128];   /* p->pspace is limited to 120 in printk2set() above */
        memset(s, ' ', (size_t) p->pspace);
        s[p->pspace] = '\0';
        csound->MessageS(csound, CSOUNDMSG_ORCH, "\t%s", s);
      }
      if (*p->named)
        csound->MessageS(csound, CSOUNDMSG_ORCH, "\t%s = %11.5f\n",
                         *p->h.optext->t.inlist->arg, *p->val);
      else
        csound->MessageS(csound, CSOUNDMSG_ORCH, "\t%11.5f\n", *p->val);
      p->oldvalue = value;
    }
    return OK;
}

int32_t printk3set(CSOUND *csound, PRINTK3 *p)
{
    IGN(csound);
    p->oldvalue = FL(-1.12123e35);  /* hack to force printing first value */
    return OK;
}

int32_t printk3(CSOUND *csound, PRINTK3 *p)
{
    cs_float   value = *p->val;

    if (p->oldvalue != value) {
      char buff[8196];
      cs_float *vv[1];
      vv[0] = &value;
      buff[0] = '\0';
      /* The format is read from its variable each time: a text that does
         not fit moves the variable's buffer. */
      if (sprints(buff, ((STRINGDAT*)p->iformat)->data, vv, 1)!=OK)
        return
          csound->PerfError(csound,  &(p->h),
                            Str("Insufficient arguments, or a format too long, in formatted printing\n"));
      csound->MessageS(csound, CSOUNDMSG_ORCH, "%s", buff);
      p->oldvalue = value;
    }
    //else printf("....%f %f\n", p->oldvalue, value);
    return OK;
}

#include "../Opcodes/zak.h"
static int64_t GetZaBounds(CSOUND *csound, cs_float **zastart){
    ZAK_GLOBALS *zz;
    zz = (ZAK_GLOBALS*) csound->QueryGlobalVariable(csound, "_zak_globals");
    if (zz==NULL) {
      *zastart = NULL;
      return -1;
    }
    *zastart = zz->zastart;
    return zz->zalast;
}

/* inz writes all input channels to consecutive ZAK audio locations. */
int32_t inz(CSOUND *csound, IOZ *p)
{
    uint32_t i, n, nchns = csound->inchnls;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t nsmps = CS_KSMPS;
    uint32_t end = nsmps - p->h.insdshead->ksmps_no_end;
    cs_float *zastart, *writeloc, *spin = CS_SPIN;
    int64_t zalast = GetZaBounds(csound, &zastart);
    cs_double index = (cs_double)*p->ndx;

    /* zalast is inclusive; preserve truncation of fractional indices. */
    if (UNLIKELY(zastart == NULL || nchns > zalast + 1 ||
                 !(index > -1.0 && index < (cs_double)(zalast + 2 - nchns))))
      return csound->PerfError(csound, &p->h, "%s\n",
                               Str("inz: channel range is outside ZAK audio space"));
    writeloc = zastart + (size_t)(int32_t)index * nsmps;
    for (i = 0; i < nchns; i++) {
      if (UNLIKELY(offset)) memset(writeloc, 0, offset * sizeof(cs_float));
      for (n = offset; n < end; n++)
        writeloc[n] = spin[(size_t)n * nchns + i];
      if (UNLIKELY(end < nsmps))
        memset(writeloc + end, 0, (nsmps - end) * sizeof(cs_float));
      writeloc += nsmps;
    }
    return OK;
}

/* outz reads consecutive ZAK audio locations into the instrument's output. */
int32_t outz(CSOUND *csound, IOZ *p)
{
    uint32_t i, n, nchns = csound->nchnls;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t nsmps = CS_KSMPS;
    uint32_t end = nsmps - p->h.insdshead->ksmps_no_end;
    cs_float *zastart, *readloc, *spout = CS_SPOUT;
    int64_t zalast = GetZaBounds(csound, &zastart);
    cs_double index = (cs_double)*p->ndx;

    if (UNLIKELY(zastart == NULL || nchns > zalast + 1 ||
                 !(index > -1.0 && index < (cs_double)(zalast + 2 - nchns))))
      return csound->PerfError(csound, &p->h, "%s\n",
                               Str("outz: channel range is outside ZAK audio space"));
    readloc = zastart + (size_t)(int32_t)index * nsmps;
    for (i = 0; i < nchns; i++) {
      for (n = offset; n < end; n++)
        spout[(size_t)i * csound->ksmps + n] += readloc[n];
      /* ZAK uses local blocks; output channels use the global block stride. */
      readloc += nsmps;
    }
    return OK;
}
