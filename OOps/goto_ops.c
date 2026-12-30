/*
  goto_ops.c:

  Copyright (C) 1991, 1997, 1999, 2002, 2005
  Barry Vercoe, Istvan Varga, John ffitch,
  Gabriel Maldonado, matt ingalls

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

#include "csoundCore.h" 
#include "engine_clock.h"
#include "udo.h"   
#include "goto_ops.h" 
#include "aops.h"      
#include "csound_standard_types.h"
extern int32_t csoundStringArg2Insno(CSOUND *, void *p, int32_t is_string);

int32_t igoto(CSOUND *csound, GOTO *p)
{
  CSOUND_INIT_OP(csound) = p->lblblk->prvi;
  return OK;
}


int32_t kgoto(CSOUND *csound, GOTO *p)
{
  IGN(csound);
  CS_PDS = p->lblblk->prvp;
  return OK;
}

int32_t icgoto(CSOUND *csound, CGOTO *p)
{
  if (*p->cond)
    CSOUND_INIT_OP(csound) = p->lblblk->prvi;
  return OK;
}

int32_t kcgoto(CSOUND *csound, CGOTO *p)
{
  IGN(csound);
  if (*p->cond)
    CS_PDS = p->lblblk->prvp;

  return OK;
}

/* an 'if-then' variant of 'if-goto' */
int32_t ingoto(CSOUND *csound, CGOTO *p)
{
    /* Make sure we have an i-time conditional */
    if (csoundGetTypeForArg(p->cond) == &CS_VAR_TYPE_b && !*p->cond)
      CSOUND_INIT_OP(csound) = p->lblblk->prvi;
    return OK;
}

int32_t kngoto(CSOUND *csound, CGOTO *p)
{
  IGN(csound);
  if (!*p->cond)
    CS_PDS = p->lblblk->prvp;
  return OK;
}

int32_t timset(CSOUND *csound, TIMOUT *p)
{
  if (UNLIKELY((p->cnt1 = (int32_t)(*p->idel * CS_EKR + FL(0.5))) < 0L ||
               (p->cnt2 = (int32_t)(*p->idur * CS_EKR + FL(0.5))) < 0L))
    return csoundInitError(csound, Str("negative time period\n"));
  return OK;
}

int32_t timout(CSOUND *csound, TIMOUT *p)
{
  IGN(csound);
  if (p->cnt1)                            /* once delay has expired, */
    p->cnt1--;
  else if (--p->cnt2 >= 0L)               /*  br during idur countdown */
    CS_PDS = p->lblblk->prvp;
  return OK;
}

int32_t rireturn(CSOUND *csound, LINK *p)
{
  IGN(p);
  IGN(csound);
  return OK;
}

int32_t reinit(CSOUND *csound, GOTO *p)
{
  p->h.insdshead->reinitflag = 1;
  if (csound->oparms->realtime == 0) {
    reinit_pass(csound, p->h.insdshead, p->lblblk->prvi);
  }
  else {
    int32_t init_done = ATOMIC_GET(p->h.insdshead->init_done);
    int32_t actflg = ATOMIC_GET8(p->h.insdshead->actflg);
    ALLOC_DATA data = { 0 };

    /* Publish the reinit lifecycle before the request enters the queue. A
       concurrent turnoff is retained until the event thread finishes it. */
    if (UNLIKELY(instance_init_begin(csound, p->h.insdshead) !=
                 CSOUND_SUCCESS)) {
      p->h.insdshead->reinitflag = 0;
      return csound->PerfError(csound, &p->h, "%s\n",
                               Str("reinit: instance is being turned off"));
    }
    ATOMIC_SET(p->h.insdshead->init_done, 0);
    if (csound->oparms->numThreads > 1) {
      PERF_ATOMIC_ADD(csound->dag_changed, 1);
    }
    ATOMIC_SET8(p->h.insdshead->actflg, 0);
    data.ip = p->h.insdshead;
    data.ids = p->lblblk->prvi;
    data.reinit_bounds.offset = p->h.insdshead->ksmps_offset;
    data.reinit_bounds.no_end = p->h.insdshead->ksmps_no_end;
    data.type = ALLOC_DATA_REINIT_PASS;

    if (UNLIKELY(alloc_queue_enqueue(csound, &data) != CSOUND_SUCCESS)) {
      INSTANCE_INIT_RESULT initResult;

      initResult = instance_init_finish(csound, p->h.insdshead);
      p->h.insdshead->reinitflag = 0;
      if (initResult != INSTANCE_INIT_TURNOFF) {
        ATOMIC_SET(p->h.insdshead->init_done, init_done);
        ATOMIC_SET8(p->h.insdshead->actflg, actflg);
      }
      return csound->PerfError(csound, &p->h, "%s\n",
                               Str("reinit: realtime allocation queue is full"));
    }
    return NOTOK;
  }
  return OK;
}

int32_t rigoto(CSOUND *csound, GOTO *p)
{
  if (p->h.insdshead->reinitflag)
    CSOUND_INIT_OP(csound) = p->lblblk->prvi;
  return OK;
}

int32_t tigoto(CSOUND *csound, GOTO *p)     /* I-time only, NOP at reinit */
{
  if (p->h.insdshead->tieflag && !p->h.insdshead->reinitflag)
    CSOUND_INIT_OP(csound) = p->lblblk->prvi;
  return OK;
}

int32_t tival(CSOUND *csound, EVAL *p)      /* I-time only, NOP at reinit */
{
  IGN(csound);
  if (!p->h.insdshead->reinitflag)
    *p->r = p->h.insdshead->tieflag;
  /* *p->r = (csound->tieflag ? FL(1.0) : FL(0.0)); */
  return OK;
}

int32_t ihold(CSOUND *csound, LINK *p)  /* make this note indefinit duration */
{                                       /* called by ihold statmnt at Itime  */
  IGN(csound);
  if (!p->h.insdshead->reinitflag) {  /* no-op at reinit                   */
    p->h.insdshead->offbet = -1.0;
    p->h.insdshead->offtim = -1.0;
  }
  return OK;
}

int32_t turnoff(CSOUND *csound, LINK *p)/* terminate the current instrument  */
{                                       /* called by turnoff statmt at Ptime */
  IGN(csound);
  INSDS *current = p->h.insdshead;
  INSDS *lcurip = p->h.insdshead;
  if (lcurip->actflg) {
    /* IV - Oct 16 2002: check for subinstr and user opcode */
    /* find top level instrument instance */
    while (lcurip->opcod_iobufs)
      lcurip = ((OPCOD_IOBUFS*) lcurip->opcod_iobufs)->parent_ip;
    xturnoff(csound, lcurip);
    if (current->xtratim <= 0) {
      OPDS* curOp = current->pds;
      while (curOp->nxtp != NULL)
        curOp = curOp->nxtp;                /* loop to last opds */
      current->pds = curOp;
    }
  }
  return OK;
}


int32_t instr_num(CSOUND *csound, INSTREF *reference);
/* turnoff2 opcode */
int32_t turnoff2(CSOUND *csound, TURNOFF2 *p, int32_t isStringArg)
{
  cs_float p1;                     /* Shoud e a float */
  INSDS *ip, *ip2, *nip;
  int32_t   mode, insno, allow_release;

  if (isStringArg == 1) {
    p1 = (cs_float) csoundStringArg2Insno(csound, ((STRINGDAT *)p->kInsNo)->data, 1);
  }
  else if (isStringArg == 2) {
    INSTREF *ref = (INSTREF *) p->kInsNo;
    p1 = (cs_float) instr_num(csound, ref);
  }
  else if (IsStringCode(*p->kInsNo)) {
    p1 = (cs_float) csoundStringArg2Insno(csound, csoundGetArgString(csound, *p->kInsNo), 1);
  }
  else p1 = *(p->kInsNo);

  if (p1 <= FL(0.0))
    return OK;    /* not triggered */

  insno = (int32_t) p1;
  if (UNLIKELY(insno < 1 || insno > (int32_t) csound->engineState.maxinsno ||
               csound->engineState.instrtxtp[insno] == NULL)) {
    if(p->h.init == NULL)
      return csoundPerfError(csound, &(p->h),
                             Str("turnoff2: invalid instrument number\n"));
    else return csoundInitError(csound,
                                Str("turnoff2: invalid instrument number\n"));

  }
  mode = (int32_t) (*(p->kFlags) + FL(0.5));
  allow_release = (*(p->kRelease) == FL(0.0) ? 0 : 1);
  if (UNLIKELY(mode < 0 || mode > 15 || (mode & 3) == 3)) {
    if(p->h.init == NULL)
      return csoundPerfError(csound, &(p->h),
                             Str("turnoff2: invalid mode parameter\n"));
    else csoundInitError(csound,
                         Str("turnoff2: invalid mode parameter\n"));
  }
  ip = &(csound->actanchor);
  ip2 = NULL;
  /*     if ((mode & 4) && !ip->p1){ */
  /*       return csoundPerfError(csound, &(p->h), */
  /*                              Str("turnoff2: invalid instrument number")); */
  /*     }   */
  while ((ip = LOAD_LINK(ip->nxtact)) != NULL && (int32_t) ip->insno != insno);
  if (ip == NULL)
    return OK;
  do {                        /* This loop does not terminate in mode=0 */
    nip = LOAD_LINK(ip->nxtact);
    if (((mode & 8) && ip->offtim >= 0.0) ||
        ((mode & 4) && ip->p1.value != p1) ||
        (allow_release && ip->relesing)) {
      ip = nip;
      continue;
    }
    if (!(mode & 3)) {
      if (allow_release) {
        xturnoff(csound, ip);
      }
      else {
        nip = LOAD_LINK(ip->nxtact);
        xturnoff_now(csound, ip);
      }
    }
    else {
      ip2 = ip;
      if ((mode & 3) == 1)
        break;
    }
    ip = nip;
  } while (ip != NULL && (int32_t) ip->insno == insno);
  if (ip2 != NULL) {
    if (allow_release) {
      xturnoff(csound, ip2);
    }
    else {
      xturnoff_now(csound, ip2);
    }



    if (!p->h.insdshead->actflg) {  /* if current note was deactivated: */
      while (CS_PDS->nxtp != NULL)
        CS_PDS = CS_PDS->nxtp;            /* loop to last opds */
    }
  }
  return OK;
}

int32_t turnoff2S(CSOUND *csound, TURNOFF2 *p){
  return turnoff2(csound, p, 1);
}

int32_t turnoff2Instr(CSOUND *csound, TURNOFF2 *p){
  return turnoff2(csound, p, 2);
}

int32_t turnoff2k(CSOUND *csound, TURNOFF2 *p){
  return turnoff2(csound, p, 0);
}

extern void delete_selected_rt_events(CSOUND*, cs_float);
int32_t turnoff3(CSOUND *csound, TURNOFF2 *p, int32_t isStringArg)
{
  cs_float p1;
  int32_t   insno;

  if (isStringArg) {
    p1 = (cs_float) csoundStringArg2Insno(csound, ((STRINGDAT *)p->kInsNo)->data, 1);
  }
  else if (isStringArg == 2) {
    INSTREF *ref = (INSTREF *) p->kInsNo;
    p1 = (cs_float) instr_num(csound, ref);
  }
  else if (IsStringCode(*p->kInsNo)) {
    p1 = (cs_float) csoundStringArg2Insno(csound, csoundGetArgString(csound, *p->kInsNo), 1);
  }
  else p1 = *(p->kInsNo);

  if (p1 <= FL(0.0))
    return OK;    /* not triggered */

  insno = (int32_t) p1;
  //printf("*** turnoff3: insno = %d, p1 = %f\n", insno, p1);
  if (UNLIKELY(insno < 1 || insno > (int32_t) csound->engineState.maxinsno ||
               csound->engineState.instrtxtp[insno] == NULL)) {
    return csoundPerfError(csound, &(p->h),
                           Str("turnoff3: invalid instrument number\n"));
  }
  delete_selected_rt_events(csound, p1);
  return OK;
}

int32_t turnoff3S(CSOUND *csound, TURNOFF2 *p){
  return turnoff3(csound, p, 1);
}

int32_t turnoff3Instr(CSOUND *csound, TURNOFF2 *p){
  return turnoff3(csound, p, 2);
}

int32_t turnoff3k(CSOUND *csound, TURNOFF2 *p){
  return turnoff3(csound, p, 0);
}

/* These loop opcodes take the back edge only when the step moved the
   counter. A step below the spacing of the counter's magnitude leaves it
   unchanged, so the limit test can stay true forever; exit in that case
   instead of looping on the back edge. The exit is a normal end of the loop:
   no diagnostic is printed from these performance-critical paths. */
#define LOOP_STEPPED(counter, before) ((counter) != (before))

int32_t loop_l_i(CSOUND *csound, LOOP_OPS *p)
{
  /* if ((indxvar += iincr) < ilimit) igoto l */
  cs_float before = *(p->ndxvar);
  *(p->ndxvar) += *(p->incr);
  if (LOOP_STEPPED(*(p->ndxvar), before) && *(p->ndxvar) < *(p->limit))
    CSOUND_INIT_OP(csound) = p->l->prvi;
  return OK;
}

int32_t loop_le_i(CSOUND *csound, LOOP_OPS *p)
{
  /* if ((indxvar += iincr) <= ilimit) igoto l */
  cs_float before = *(p->ndxvar);
  *(p->ndxvar) += *(p->incr);
  if (LOOP_STEPPED(*(p->ndxvar), before) && *(p->ndxvar) <= *(p->limit))
    CSOUND_INIT_OP(csound) = p->l->prvi;
  return OK;
}

int32_t loop_g_i(CSOUND *csound, LOOP_OPS *p)
{
  /* if ((indxvar -= idecr) > ilimit) igoto l */
  cs_float before = *(p->ndxvar);
  *(p->ndxvar) -= *(p->incr);
  if (LOOP_STEPPED(*(p->ndxvar), before) && *(p->ndxvar) > *(p->limit))
    CSOUND_INIT_OP(csound) = p->l->prvi;
  return OK;
}

int32_t loop_ge_i(CSOUND *csound, LOOP_OPS *p)
{
  /* if ((indxvar -= idecr) >= ilimit) igoto l */
  cs_float before = *(p->ndxvar);
  *(p->ndxvar) -= *(p->incr);
  if (LOOP_STEPPED(*(p->ndxvar), before) && *(p->ndxvar) >= *(p->limit))
    CSOUND_INIT_OP(csound) = p->l->prvi;
  return OK;
}

int32_t loop_l_p(CSOUND *csound, LOOP_OPS *p)
{
  /* if ((kndxvar += kincr) < klimit) kgoto l */
  cs_float before = *(p->ndxvar);
  IGN(csound);
  *(p->ndxvar) += *(p->incr);
  if (LOOP_STEPPED(*(p->ndxvar), before) && *(p->ndxvar) < *(p->limit))
    CS_PDS = p->l->prvp;
  return OK;
}

int32_t loop_le_p(CSOUND *csound, LOOP_OPS *p)
{
  /* if ((kndxvar += kincr) <= klimit) kgoto l */
  cs_float before = *(p->ndxvar);
  IGN(csound);
  *(p->ndxvar) += *(p->incr);
  if (LOOP_STEPPED(*(p->ndxvar), before) && *(p->ndxvar) <= *(p->limit))
    CS_PDS = p->l->prvp;
  return OK;
}

int32_t loop_g_p(CSOUND *csound, LOOP_OPS *p)
{
  /* if ((kndxvar -= kdecr) > klimit) kgoto l */
  cs_float before = *(p->ndxvar);
  IGN(csound);
  *(p->ndxvar) -= *(p->incr);
  if (LOOP_STEPPED(*(p->ndxvar), before) && *(p->ndxvar) > *(p->limit))
    CS_PDS = p->l->prvp;
  return OK;
}

int32_t loop_ge_p(CSOUND *csound, LOOP_OPS *p)
{
  /* if ((kndxvar -= kdecr) >= klimit) kgoto l */
  cs_float before = *(p->ndxvar);
  IGN(csound);
  *(p->ndxvar) -= *(p->incr);
  if (LOOP_STEPPED(*(p->ndxvar), before) && *(p->ndxvar) >= *(p->limit))
    CS_PDS = p->l->prvp;
  return OK;
}

#undef LOOP_STEPPED
