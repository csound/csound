/*
    pitch0.c:

    Copyright (C) 1999 John ffitch, Istvan Varga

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

// #include "csdl.h"
#include "csoundCore.h"       /*                                  PITCH.C       */
#include "cwindow.h"
#include <limits.h>
#include "pitch.h"

int32_t mute_inst(CSOUND *csound, MUTE *p)
{
    int32_t n;
    int32_t onoff = (*p->onoff == FL(0.0) ? 0 : 1);

    if (IsStringCode(*p->ins)) {
      char *ss = csoundGetArgString(csound,*p->ins);
      n = csound->StringArg2Insno(csound,ss,1);
    } else n = *p->ins;

    if (UNLIKELY(n < 1)) return NOTOK;
    if (onoff==0) {
      csound->Warning(csound, Str("Muting new instances of instr %d\n"), n);
    }
    else {
      csound->Warning(csound, Str("Allowing instrument %d to start\n"), n);
    }
    csound->engineState.instrtxtp[n]->muted = onoff;
    return OK;
}

int32_t mute_inst_S(CSOUND *csound, MUTE *p)
{
    int32_t n;
    int32_t onoff = (*p->onoff == FL(0.0) ? 0 : 1);

    n = csound->StringArg2Insno(csound, ((STRINGDAT *)p->ins)->data, 1);

    if (UNLIKELY(n < 1)) return NOTOK;
    if (onoff==0) {
      csound->Warning(csound, Str("Muting new instances of instr %d\n"), n);
    }
    else {
      csound->Warning(csound, Str("Allowing instrument %d to start\n"), n);
    }
    csound->engineState.instrtxtp[n]->muted = onoff;
    return OK;
}

/* With the instance lock: a merge may be replacing the definitions. */
static cs_float count_instances(CSOUND *csound, int32_t n, int32_t ever,
                                int32_t norel)
{
    const ENGINE_STATE *state = &csound->engineState;
    int32_t tot = 0, first = n, last = n;

    instance_list_lock(csound);
    if (n>=0 && n <= state->maxinsno && state->instrtxtp[n] != NULL) {
      if (n==0) {  /* Count all instruments */
        tot = 1;
        first = 1;
        last = state->maxinsno;
      }
      for (n=first; n<=last; n++) {
        INSTRTXT *tp = state->instrtxtp[n];
        if (tp == NULL) continue;
        if (ever)
          tot += PERF_ATOMIC_GET(tp->instcnt);
        else {
          tot += PERF_ATOMIC_GET(tp->active);
          if (norel)
            tot -= PERF_ATOMIC_GET(tp->pending_release);
        }
      }
    }
    instance_list_unlock(csound);
    return (cs_float) tot;
}

int32_t instcount(CSOUND *csound, INSTCNT *p)
{
    int32_t n;

    if (IsStringCode(*p->ins)) {
      char *ss = csoundGetArgString(csound,*p->ins);
      n = csound->StringArg2Insno(csound,ss,1);
    }
    else n = *p->ins;
    *p->cnt = count_instances(csound, n, *p->opt != FL(0.0), *p->norel != FL(0.0));
    return OK;
}

int32_t instcount_S(CSOUND *csound, INSTCNT *p)
{
    int32_t n = csound->StringArg2Insno(csound, ((STRINGDAT *)p->ins)->data, 1);
    *p->cnt = count_instances(csound, n, *p->opt != FL(0.0), *p->norel != FL(0.0));
    return OK;
}

/* After gabriel maldonado */

int32_t cpuperc(CSOUND *csound, CPU_PERC *p)
{
    int32_t n;

    if (IsStringCode(*p->instrnum)) {
      char *ss = csoundGetArgString(csound,*p->instrnum);
      n = csound->StringArg2Insno(csound,ss,1);
    } else n = *p->instrnum;

    if (n > 0 && n <= csound->engineState.maxinsno &&
        csound->engineState.instrtxtp[n] != NULL)
      /* If instrument exists */
      csound->engineState.instrtxtp[n]->cpuload = *p->ipercent;
    return OK;
}

int32_t cpuperc_S(CSOUND *csound, CPU_PERC *p)
{
    int32_t n = csound->StringArg2Insno(csound, ((STRINGDAT *)p->instrnum)->data, 1);
    if (n > 0 && n <= csound->engineState.maxinsno &&
        csound->engineState.instrtxtp[n] != NULL)
      /* If instrument exists */
      csound->engineState.instrtxtp[n]->cpuload = *p->ipercent;
    return OK;
}

int32_t maxalloc(CSOUND *csound, CPU_MAXALLOC *p)
{
    int32_t n;
    if (IsStringCode(*p->instrnum)) {
      char *ss = csoundGetArgString(csound,*p->instrnum);
      n = csound->StringArg2Insno(csound,ss,1);
    }
    else n = *p->instrnum;
    if (n > 0 && n <= csound->engineState.maxinsno &&
        csound->engineState.instrtxtp[n] != NULL) {
      /* If instrument exists */
      csound->engineState.instrtxtp[n]->maxalloc = (int32_t)*p->icount;

	  int32_t mode = (int32_t)*p->iturnoff_mode;
	  if (UNLIKELY(mode < 0 || mode > 2)) {
		  csoundInitError(csound, Str("maxalloc: invalid mode parameter\n"));
	  }

      csound->engineState.instrtxtp[n]->turnoff_mode = mode;
    }
    return OK;
}

int32_t maxalloc_S(CSOUND *csound, CPU_MAXALLOC *p)
{
    int32_t n = csound->StringArg2Insno(csound, ((STRINGDAT *)p->instrnum)->data, 1);
    if (n > 0 && n <= csound->engineState.maxinsno &&
        csound->engineState.instrtxtp[n] != NULL) {
      /* If instrument exists */
      csound->engineState.instrtxtp[n]->maxalloc = (int32_t)*p->icount;

	  int32_t mode = (int32_t)*p->iturnoff_mode;
	  if (UNLIKELY(mode < 0 || mode > 2)) {
		  csoundInitError(csound, Str("maxalloc: invalid mode parameter\n"));
	  }

      csound->engineState.instrtxtp[n]->turnoff_mode = mode;
    }
    return OK;
}

/* p() returns zero for missing fields, even when a reused buffer has
   spare capacity. Keep CS_FLOAT2LONG rounding for fractional indices. */
static cs_float read_pfield(const cs_float *fields, int32_t count, cs_float index)
{
    if (fields == NULL || count <= 0)
      return FL(0.0);
    if (!(index > FL(0.0) && (cs_double)index < (cs_double)count + 1.0))
      return FL(0.0);
    int32_t n = (int32_t)CS_FLOAT2LONG(index);
    return n >= 1 && n <= count ? fields[n] : FL(0.0);
}

int32_t pfun(CSOUND *csound, PFUN *p)
{
    const EVTBLK *event = opcode_execution_event(csound);
    if (event == NULL)
      return csoundInitError(csound, Str("no pfields available\n"));
    *p->ans = read_pfield(event->p, event->pcnt, *p->pnum);
    return OK;
}

int32_t pfunk(CSOUND *csound, PFUNK *p)
{
    IGN(csound);
    /* The saved event includes the unused p[0] slot. */
    int32_t count = p->pfield.size >= sizeof(cs_float)
                      ? (int32_t)(p->pfield.size / sizeof(cs_float) - 1)
                      : 0;
    *p->ans = read_pfield(p->pfield.auxp, count, *p->pnum);
    return OK;
}

int32_t pfunk_init(CSOUND *csound, PFUNK *p)
{
    const EVTBLK *event = opcode_execution_event(csound);
    if (event == NULL)
      return csoundInitError(csound, Str("no pfields available\n"));

    int32_t count = event->p != NULL && event->pcnt > 0 ? event->pcnt : 0;
    if (UNLIKELY((size_t)count >= SIZE_MAX / sizeof(cs_float)))
      return csoundInitError(csound, Str("pfield count out of range\n"));
    csound->AuxAlloc(csound, ((size_t)count + 1U) * sizeof(cs_float),
                     &p->pfield);
    if (count > 0 && p->pfield.auxp != NULL)
      memcpy((cs_float *)p->pfield.auxp + 1, event->p + 1,
             (size_t)count * sizeof(cs_float));
    return pfunk(csound, p);
}
