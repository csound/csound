/*
  inst_ops.c: instrument and instance opcodes

  Copyright (C) 2025 Victor Lazzarini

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
#include "inst_ops.h"
#include "namedins.h"
#include "interlocks.h"
#include "csound_type_system.h"
#include "csound_standard_types.h"
#ifdef USE_JIT
#include "jit.h"
#endif
#include <inttypes.h>


void free_inactive_instances(CSOUND *csound);

int32_t free_instances(CSOUND *csound, void *p) {
  // non-op in multithreaded & realtime
  if (!(csound->oparms->numThreads > 1 &&
        csound->oparms->realtime))   
       free_inactive_instances(csound);
  else csound->Message(csound, "freeinactive: no-op at time %f\n", engine_kcounter(csound)/csound->ekr);
  return OK;
}

int32_t kill_instance(CSOUND *csound, KILLOP *p) {
  INSDS *insds = instance_live_hold(csound, p->inst->instance);
  if (LIKELY(insds != NULL)) {
    if (insds->actflg != 0)
      xturnoff(csound, insds);
    instance_live_release(csound, insds);
  }
  else csound->Warning(csound, Str("instance not valid\n"));
  return OK;
}


int32_t kill_instancek(CSOUND *csound, KILLOP *p) {
  int32_t res = OK;
  if((int32_t) *p->ktrig != 0)
    res = kill_instance(csound, p);
  if (!p->h.insdshead->actflg) {  /* if current note was deactivated: */
    while (CS_PDS->nxtp != NULL)
      CS_PDS = CS_PDS->nxtp;    /* loop to last opds */
  }
  return res;
}

int32_t nstrnumset(CSOUND *csound, NSTRNUM *p)
{
  /* IV - Oct 31 2002 */
  int32_t res = csoundStringArg2Insno(csound, p->iname, 0);
  if (UNLIKELY(res == NOT_AN_INSTRUMENT)) {
    *p->i_insno = -FL(1.0); return NOTOK;
  }
  else {
    *p->i_insno = (cs_float)res; return OK;
  }
}

int32_t nstrnumset_S(CSOUND *csound, NSTRNUM *p)
{
  /* IV - Oct 31 2002 */
  int32_t res = csoundStringArg2Insno(csound, ((STRINGDAT *)p->iname)->data, 1);
  if (UNLIKELY(res == NOT_AN_INSTRUMENT)) {
    *p->i_insno = -FL(1.0); return NOTOK;
  }
  else {
    *p->i_insno = (cs_float)res; return OK;
  }
}

int32_t nstrstr(CSOUND *csound, NSTRSTR *p)
{
  const char *ss = named_instr_name(csound, (int32_t)*p->num);
  csoundFree(csound,p->ans->data);
  p->ans->data = csoundStrdup(csound, ss);
  p->ans->size = strlen(ss);
  return OK;
}

static int32_t prealloc_(CSOUND *csound, AOP *p, int32_t instname)
{
  int32_t     n, a;

  if (instname)
    n = (int32_t) string_arg_to_opcno(csound, ((STRINGDAT*)p->r)->data, 1,
                               (*p->b == FL(0.0) ? 0 : 1));
  else {
    if (IsStringCode(*p->r))
      n = (int32_t) string_arg_to_opcno(csound, csoundGetArgString(csound,*p->r), 1,
                                 (*p->b == FL(0.0) ? 0 : 1));
    else n = *p->r;
  }
  if (UNLIKELY(n == NOT_AN_INSTRUMENT)) return NOTOK;
  if (csound->oparms->realtime)
    csoundSpinLock(&csound->alloc_spinlock);
  a = (int32_t) *p->a - PERF_ATOMIC_GET(csound->engineState.instrtxtp[n]->active);
  for ( ; a > 0; a--)
    instance(csound, n);
  if (csound->oparms->realtime)
    csoundSpinUnLock(&csound->alloc_spinlock);
  return OK;
}

int32_t prealloc(CSOUND *csound, AOP *p){
  return prealloc_(csound,p,0);
}

int32_t prealloc_S(CSOUND *csound, AOP *p){
  return prealloc_(csound,p,1);
}

static int32_t inst_ops_refresh_snapshot_for_delete(CSOUND *csound)
{
#ifdef PARCS
  if (csound->oparms->numThreads > 1) {
    int32_t snapRes;
    int32_t hasSnap;
#if CSOUND_SPINLOCK_AVAILABLE
    if (csound->realtime_locks_initialized)
      csoundSpinLock(&csound->alloc_spinlock);
#endif
    snapRes = dag_publish_active_snapshot_locked(csound);
    hasSnap = (dag_load_active_snapshot(csound) != NULL);
#if CSOUND_SPINLOCK_AVAILABLE
    if (csound->realtime_locks_initialized)
      csoundSpinUnLock(&csound->alloc_spinlock);
#endif
    if (snapRes != CSOUND_SUCCESS && hasSnap)
      return CSOUND_MEMORY;
  }
#else
  IGN(csound);
#endif
  return CSOUND_SUCCESS;
}

int32_t delete_instr(CSOUND *csound, DELETEIN *p)
{
  int32_t       n;
  INSTRTXT  *ip;
  INSDS     *active;
  INSTRTXT  *txtp;

  if (IS_STR_ARG(p->insno))
    n = csound->StringArg2Insno(csound, ((STRINGDAT *)p->insno)->data, 1);
  else if (GetTypeForArg(p->insno) == &CS_VAR_TYPE_INSTR) {
    n = instr_num(csound, (INSTREF *)p->insno);
  }
  else
    n = (int32_t) (*p->insno + FL(0.5));

  if (UNLIKELY(n == NOT_AN_INSTRUMENT ||
               n > csound->engineState.maxinsno ||
               csound->engineState.instrtxtp[n] == NULL))
    return OK;                /* Instrument does not exist so noop */
  ip = csound->engineState.instrtxtp[n];
  if (UNLIKELY(inst_ops_refresh_snapshot_for_delete(csound) != CSOUND_SUCCESS))
    return csound->InitError(
        csound,
        Str("Cannot update active chain snapshot before deleting instrument %d\n"),
        n);
  active = ip->instance;
  if (UNLIKELY(definition_in_use(csound, ip) ||
               !instance_detach_definition_instances(csound, ip))) {
    char *name = ip->insname;
    if (name)
      return csound->InitError(csound,
                               Str("Instrument %s is still active\n"), name);
    else
      return csound->InitError(csound,
                               Str("Instrument %d is still active\n"), n);
  }
  while (active != NULL) {
    INSDS   *nxt = active->nxtinstance;
#if 0
    if (active->opcod_iobufs && active->insno > csound->engineState.maxinsno)
      csound->Free(csound, active->opcod_iobufs);        /* IV - Nov 10 2002 */
#endif
    if (active->fdchp != NULL)
      fdchclose(csound, active);
    if (active->auxchp != NULL)
      auxchfree(csound, active);
    free_instr_var_memory(csound, active);
    free_instance_variables(csound, active);
    instance_outputs_cancel(csound, active);
    csound->Free(csound, active);
    active = nxt;
  }
  instance_list_lock(csound);
  csound->engineState.instrtxtp[n] = NULL;
  instance_list_unlock(csound);
  /* Now patch it out */
  for (txtp = &(csound->engineState.instxtanchor);
       txtp != NULL;
       txtp = txtp->nxtinstxt)
    if (txtp->nxtinstxt == ip) {
      OPTXT *t = ip->nxtop;
      txtp->nxtinstxt = ip->nxtinstxt;
      while (t) {
        OPTXT *s = t->nxtop;
        csound->Free(csound, t);
        t = s;
      }
      free_instr_template(csound, ip);
      return OK;
    }
  return NOTOK;
}

int32_t delete_instrdef_opcode(CSOUND *csound, DELETE_INSTRDEF *p)
{
  int32_t       n;
  INSTRTXT  *ip;
  INSDS     *active;
  INSTRTXT  *txtp;


  n = instr_num(csound, p->instr);


  if (UNLIKELY(n == NOT_AN_INSTRUMENT ||
               n > csound->engineState.maxinsno ||
               csound->engineState.instrtxtp[n] == NULL))
    return OK;                /* Instrument does not exist so noop */
  ip = csound->engineState.instrtxtp[n];
  if (UNLIKELY(inst_ops_refresh_snapshot_for_delete(csound) != CSOUND_SUCCESS))
    return csound->InitError(
        csound,
        Str("Cannot update active chain snapshot before deleting instrument %d\n"),
        n);
  active = ip->instance;
  if (UNLIKELY(definition_in_use(csound, ip) ||
               !instance_detach_definition_instances(csound, ip))) {
    char *name = ip->insname;
    if (name)
      return csound->InitError(csound,
                               Str("Instrument %s is still active\n"), name);
    else
      return csound->InitError(csound,
                               Str("Instrument %d is still active\n"), n);
  }
  while (active != NULL) {
    INSDS   *nxt = active->nxtinstance;
#if 0
    if (active->opcod_iobufs && active->insno > csound->engineState.maxinsno)
      csound->Free(csound, active->opcod_iobufs);        /* IV - Nov 10 2002 */
#endif
    if (active->fdchp != NULL)
      fdchclose(csound, active);
    if (active->auxchp != NULL)
      auxchfree(csound, active);
    free_instr_var_memory(csound, active);
    free_instance_variables(csound, active);
    instance_outputs_cancel(csound, active);
    csound->Free(csound, active);
    active = nxt;
  }
  instance_list_lock(csound);
  csound->engineState.instrtxtp[n] = NULL;
  instance_list_unlock(csound);
  /* Now patch it out */
  for (txtp = &(csound->engineState.instxtanchor);
       txtp != NULL;
       txtp = txtp->nxtinstxt)
    if (txtp->nxtinstxt == ip) {
      OPTXT *t = ip->nxtop;
      txtp->nxtinstxt = ip->nxtinstxt;
      while (t) {
        OPTXT *s = t->nxtop;
        csound->Free(csound, t);
        t = s;
      }
      free_instr_template(csound, ip);
      return OK;
    }
  return NOTOK;
}





/** offsetsmps
 *  returns the sample accurate offset at i or k time
 *
 *  [i/k]offs offsetsmps
*/
int32 sa_offset(CSOUND *csound, AOP *p){
  *p->r = p->h.insdshead->ksmps_offset;
  return OK;
}

/** earlysmps
 *  returns the sample accurate early exit length at k time
 *
 *  kearly earlysmps
*/
int32 sa_early(CSOUND *csound, AOP *p){
  *p->r = p->h.insdshead->ksmps_no_end;
  return OK;
}

/* performs one k-cycle for instance *ip
   - should only be called at perf time
   - should only be called on instances not in activ chain,
   that is, created by init_instance
   - checks for actflg so it's compatible with pause

   Returns CSOUND_SUCCESS or an error code.
*/
static int32_t perf_instance(CSOUND *csound, INSDS *ip) {
  OPCODE_EXECUTION execution;
  opcode_execution_enter(csound, &execution, OPCODE_PERF, ip, NULL);
  int32_t error = CSOUND_SUCCESS;
  OPDS  *opstart = (OPDS*) ip;
  ip->spin = csound->spin;
  ip->spout = csound->spout_tmp;
  ip->kcounter =  engine_kcounter(csound);
  if (ip->ksmps == csound->ksmps) {
#ifdef USE_JIT
    jit_instr_run(csound, ip, 1, &opstart, &error);
#endif
    while (error == 0 && opstart != NULL &&
           (opstart = opstart->nxtp) != NULL && ip->actflg) {
      opstart->insdshead->pds = opstart;
      error = (*opstart->perf)(csound, opstart); /* run each opcode */
      opstart = opstart->insdshead->pds;
    }
  } else {
    int32_t i, n = csound->nspout, start = 0;
    int32_t lksmps = ip->ksmps;
    int32_t incr = csound->nchnls*lksmps;
    ip->kcounter = (engine_kcounter(csound)-1)*csound->ksmps/lksmps;
    for (i=start; i < n; i+=incr, ip->spin+=incr, ip->spout+=incr) {
      ip->kcounter++;
      opstart = (OPDS*) ip;
#ifdef USE_JIT
      /* one at a time: this loop moves the channels in its own way */
      if (error == 0)
        jit_instr_run(csound, ip, 1, &opstart, &error);
#endif
      while (error ==  0 && opstart != NULL &&
             (opstart = opstart->nxtp) != NULL &&
             ip->actflg) {
        opstart->insdshead->pds = opstart;
        error = (*opstart->perf)(csound, opstart); /* run each opcode */
        opstart = opstart->insdshead->pds;
      }
    }
  }
  opcode_execution_leave(&execution);
  return error;
}

/* Splice instance ip before ipnxt
   returns CSOUND_SUCCESS or CSOUND_ERROR
*/
static int32_t splice_before_instance(CSOUND *csound,
                                      INSDS *ip, INSDS *ipnxt){
  INSDS *nxtp, *prvp;
  if(ip == NULL) return CSOUND_ERROR;
  // Validate the target before unlinking; a failed splice must leave ip active.
  nxtp = &(csound->actanchor);
  while ((prvp = nxtp) && (nxtp = prvp->nxtact) != NULL) {
    if (nxtp == ipnxt)
      break;
  }
  if(nxtp == NULL) return CSOUND_ERROR;
  if(nxtp == ip || prvp == ip) return CSOUND_SUCCESS;
  link_active_after(csound, ip, prvp);
  return CSOUND_SUCCESS;
}

/* Splice instance ip after ipprev
   returns CSOUND_SUCCESS or CSOUND_ERROR
*/
static int32_t splice_after_instance(CSOUND *csound,
                                  INSDS *ip, INSDS *ipprev){
  INSDS *nxtp;
  if(ip == NULL) return CSOUND_ERROR;
  // Validate the target before unlinking, including self and adjacent moves.
  nxtp = &(csound->actanchor);
  while (nxtp != NULL && nxtp != ipprev)
    nxtp = nxtp->nxtact;
  if(nxtp == NULL) return CSOUND_ERROR;
  if(nxtp == ip || nxtp->nxtact == ip) return CSOUND_SUCCESS;
  link_active_after(csound, ip, nxtp);
  return CSOUND_SUCCESS;
}


// Instance manipulation opcodes
/* play opcode
   plays an instrument given as an instrument definition reference
   indefinitely and returns an instance ref

   var:Instr play InstrRef[, p4, ...]

   runs only at i-time

   NB: instance is added to the end of activ chain regardless of instr number.
   Instance is NOT added to instr act_instance chain and can be deleted.
*/
int32_t play_instr(CSOUND *csound, LINEVENT2 *p) {
  if(p->inst->readonly)
    return
      csound->InitError(csound, Str("cannot write to instance ref for instr %d\n"
                        "- read-only variable\n"),
                        instr_num(csound, (INSTREF *) p->args[0]));
  else {
    EVTBLK  evt;
    INSDS *ip;
    int32_t res, i;
    INSTREF *ref = (INSTREF *) p->args[0];
    cs_float pfields[PMAX+1] = {0};
    evt.p = pfields;
    res = instr_num(csound, ref);
    evt.strarg = NULL; evt.scnt = 0;
    evt.opcod = 'i';
    evt.pcnt = p->INOCOUNT + 2;
    if (UNLIKELY(evt.pcnt > PMAX))
      return csound->InitError(csound, Str("too many pfields\n"));
    evt.p[1] = FL(res);
    evt.p[2] = FL(0.0);
    evt.p[3] = -1;
    for (i = 4; i <= evt.pcnt; i++)
      evt.p[i] = *p->args[i-3];

    ip = create_instance(csound, res);
    if(ip != NULL) {
      int32_t err = init_instance(csound, ip, &evt);
      if(err == 0) {
        INSDS *prvp, *nxtp;
#if CSOUND_SPINLOCK_AVAILABLE
        int32_t locked = 0;
        if (csound->realtime_locks_initialized) {
          csoundSpinLock(&csound->alloc_spinlock);
          locked = 1;
        }
#endif
        instance_list_lock(csound);
        nxtp = &(csound->actanchor);
        // splice at end of chain
        while ((prvp = nxtp) &&
               (nxtp = prvp->nxtact) != NULL)
          ;
        link_active_after(csound, ip, prvp);
        instance_list_unlock(csound);
#ifdef PARCS
        if (csound->oparms->numThreads > 1 &&
            dag_publish_active_snapshot_locked(csound) != CSOUND_SUCCESS) {
          instance_list_lock(csound);
          PUBLISH(ip->prvact->nxtact, ip->nxtact);
          if (ip->nxtact != NULL)
            ip->nxtact->prvact = ip->prvact;
          PUBLISH(ip->nxtact, NULL);
          ip->prvact = NULL;
          instance_list_unlock(csound);
          ATOMIC_SET(ip->init_done, 0);
          ATOMIC_SET8(ip->actflg, 0);
#if CSOUND_SPINLOCK_AVAILABLE
          if (locked)
            csoundSpinUnLock(&csound->alloc_spinlock);
#endif
          free_instance(csound, ip);
          return csound->InitError(
              csound, Str("could not publish active chain snapshot for instr %d\n"),
              res);
        }
#endif
        if (csound->oparms->numThreads > 1) {
          PERF_ATOMIC_ADD(csound->dag_changed, 1);
        }
#if CSOUND_SPINLOCK_AVAILABLE
        if (locked)
          csoundSpinUnLock(&csound->alloc_spinlock);
#endif
        ((INSTANCEREF *) p->inst)->instance = ip;
        const OPARMS* O = csound->GetOParms(csound);
        if (UNLIKELY(O->msglevel & CS_RNGEMSG)) {
          char *name = ip->instr->insname;
          if(csound->GetDebug(csound) & DEBUG_OPCODES) {
            if (UNLIKELY(name))
              csound->ErrorMsg(csound,
                               Str("instance %llu (instr %s): "
                                   "linked and active\n"),
                               (unsigned long long) ip->instance_id, name);
            else
              csound->ErrorMsg(csound,
                               Str("instance %llu (instr %d): "
                                   "linked and active\n"),
                               (unsigned long long) ip->instance_id, ip->insno);
          }
        }
        return OK;
      }
      /* No handle reached the caller. Release the instance and its
         reference to the instrument through the normal turnoff path. */
      free_instance(csound, ip);
      return csound->InitError(csound, Str("could not initialise instr %d\n"),
                               res);
    } else return csound->InitError(csound,
                                    Str("could not instantiate instr %d\n"),
                                    res);
  }
}

/** Instance create opcode
    creates a read-only instance ref of instr ref

    var:Instr  init  InstrRef

    runs only i-time
*/
int32_t create_instance_opcode(CSOUND *csound, CREATE_INSTANCE *p) {
  if(p->out->readonly) return
                         csound->InitError(csound, Str("cannot write to instance ref for instr %d\n"
                                           "- read-only variable\n"),
                                           instr_num(csound, p->in));
  INSDS *ip = create_instance(csound, instr_num(csound, p->in));
  if(ip != NULL) {
    p->out->instance = ip;
    return OK;
  } else return csound->InitError(csound,
                                  Str("could not instantiate instr %d\n"),
                                  instr_num(csound, p->in));
}

/** Instance init opcode
    runs init-pass on instr instance ref

    error:i  init  Instr[,p4, ...]

    runs only at i-time
*/
int32_t init_instance_opcode(CSOUND *csound, INIT_INSTANCE *p) {
  EVTBLK evt;
  cs_float pfields[PMAX+1] = {0};
  evt.p = pfields;
  INSTANCEREF *ref = (INSTANCEREF *) p->args[0];
  int32_t i;
  INSDS *insds = instance_live_hold(csound, ref->instance);
  if(insds != NULL) {
    evt.p[1] = FL(insds->insno);
    evt.p[2] = FL(0.0);
    evt.p[3] = -1;
    evt.strarg = NULL;
    evt.scnt = 0;
    evt.opcod = 'i';
    evt.pcnt = p->INOCOUNT + 2;
    if (UNLIKELY(evt.pcnt > PMAX)) {
      // an error code, as for the instance's own init errors
      csound->ErrorMsg(csound, Str("too many pfields\n"));
      *p->err = NOTOK;
      instance_live_release(csound, insds);
      return OK;
    }
    for (i = 4; i <= evt.pcnt; i++)
      evt.p[i] = *p->args[i-3];
    // pass on any init errors to output, do not act on them
    *p->err = init_instance(csound, insds, &evt);
    instance_live_release(csound, insds);
    return OK;
  } else
    return csound->InitError(csound, Str("NULL instance\n"));
}

/** Instance performance opcode
    single perf-pass for instance

    err:k perf Instr[,p4,...]

    runs only at perf-time
*/
int32_t perf_instance_opcode(CSOUND *csound, PERF_INSTR *p) {
  INSDS *ip = instance_live_hold(csound, p->in->instance);
  int32_t res = OK;
  if(ip != NULL) {
    if(instr_context_check(csound, ip, p->h.insdshead) == OK){
        if(p->INOCOUNT > 1) {
         int32_t argn = p->INOCOUNT - 1, n;
         INSTRTXT *tp = ip->instr;
          int32_t pmax = tp->pmax - 4;
          CS_VAR_MEM* pfield = ((CS_VAR_MEM*) &ip->p0) + 4;

          for(n = 0; n < argn && n <= pmax; n++) {
            pfield[n].value = *p->args[n];
          }
        }
      // Ensure the instance is initialised; if not, try to initialise now using the same args
      if (!ip->init_done) {
        EVTBLK evt; cs_float pfields[PMAX+1] = {0}; evt.p = pfields;
        evt.p[1] = FL(ip->insno); evt.p[2] = FL(0.0); evt.p[3] = -1;
        evt.strarg = NULL; evt.scnt = 0; evt.opcod = 'i';
        evt.pcnt = p->INOCOUNT + 2;
        if (UNLIKELY(evt.pcnt > PMAX))
          res = csound->PerfError(csound, &(p->h), Str("too many pfields\n"));
        else {
          for (int32_t i = 4; i <= evt.pcnt; i++) evt.p[i] = *p->args[i-4];
          const CSOUND *outer = note_init_enter(csound);
          int32_t ierr = init_instance(csound, ip, &evt);
          note_init_leave(outer);
          if (UNLIKELY(ierr != OK))
            res = csound->PerfError(csound, &(p->h),
                                    Str("instr %d not initialised (init failed)\n"),
                                    ip->insno);
        }
      }
      if (res == OK)
        *p->out = FL(perf_instance(csound, ip));
    } else {
      res = csound->PerfError(csound, &(p->h), Str("context mismatch, "
                              "cannot perform instr %d instance\n"),
                              ip->insno);
    }
    instance_live_release(csound, ip);
  }
  else csound->PerfError(csound, &(p->h),
                         Str("NULL instance\n"));
  return res;
}
/** Instance deletion
    turns off and deletes instance (if possible)

    delete Instr

    runs only at deinit time
*/
int32_t delete_instance_opcode(CSOUND *csound, DEL_INSTR *p) {
  INSDS *ip = instance_live_hold(csound, p->in->instance);
  if(ip != NULL) {
    free_instance(csound, ip);
    instance_live_release(csound, ip);
  }
  p->in->instance = NULL;
  p->in->readonly = 0;
  return OK;
}

/** Instance performance pause
    pauses/unpauses instrument according to off

    pause Instr, off:k

    runs only at perf-time
*/
int32_t pause_instance_opcode(CSOUND *csound, PAUSE_INSTR *p) {
  instance_set_pause_if_live(csound, p->in->instance, *p->pause != 0);
  return OK;
}

/** Instance parameter setting
    set instance pfield at perf-time

    setp Instr, pfield:k, val:k

    runs only at perf-time
*/
int32_t set_instance_parameter(CSOUND *csound, PARM_INSTR *p){
  cs_float n = *p->par;
  if(n > -1 && n < FL(2147483648.0))
    instance_set_param_if_live(csound, p->in->instance,
                               (int32_t) n, *p->val);
  return OK;
}

/** Instance reference retrieval
    get instance of current instr

    var:Instr getinstance

    runs only at i-time
*/
int32_t get_instance(CSOUND *csound, DEL_INSTR *p) {
  p->in->instance = p->h.insdshead;
  return OK;
}

/** Instance active check

    stat:{b,B} isactive inst:Instr
*/
int32_t isactive(CSOUND *csound, INSTRACT *p) {
  int32_t act = 0;
  instance_handle_state(csound, p->in->instance, &act, NULL);
  *p->rb = act != 0 ? 1 : 0;
  return OK;
}

/** Instance release check

    stat:{b,B} isreleasing inst:Instr
*/
int32_t isreleasing(CSOUND *csound, INSTRACT *p) {
  int32_t rel = 0;
  instance_handle_state(csound, p->in->instance, NULL, &rel);
  *p->rb = rel != 0 ? 1 : 0;
  return OK;
}



int32_t release_set(CSOUND *csound, REL *p)
{
    IGN(csound);
    if (p->h.insdshead->xtratim < EXTRA_TIME)
      /* if not initialised by another opcode */
      p->h.insdshead->xtratim = EXTRA_TIME;
    return OK;
}

int32_t release(CSOUND *csound, REL *p)
{
    IGN(csound);
    if (ATOMIC_GET8(p->h.insdshead->relesing))
      *p->r = FL(1.0); /* TRUE */
    else
      *p->r = FL(0.0); /* FALSE */
    return OK;
}

int32_t release_bool(CSOUND *csound, REL *p)
{
    IGN(csound);
    int32_t *r = (int32_t *) p->r;
    if (ATOMIC_GET8(p->h.insdshead->relesing))
      *r = 1; /* TRUE */
    else
      *r = 0; /* FALSE */
    return OK;
}

int32_t xtratim(CSOUND *csound, XTRADUR *p)
{
    IGN(csound);
    int32_t *xtra = &(p->h.insdshead->xtratim);
    int32_t tim = (int32_t)(*p->extradur * p->h.insdshead->ekr);
    if (*xtra < tim)  /* gab-a5 revised */
      *xtra = tim;
    return OK;
}


/** Instance order manipulation
    splice instance before or after another instance

    err:i splice Instr1, Instr2, imode

    runs only at i-time
*/
int32_t splice_instance(CSOUND *csound, SPLICE_INSTR *p) {
  INSDS *ip = instance_live_hold(csound, p->in->instance);
  INSDS *nxt = instance_live_hold(csound, p->nxt->instance);
  if (ip != NULL && nxt != NULL) {
    int32_t res;
    INSDS *old_prv;
    INSDS *old_nxt;
#if CSOUND_SPINLOCK_AVAILABLE
    int32_t locked = 0;
    if (csound->realtime_locks_initialized) {
      csoundSpinLock(&csound->alloc_spinlock);
      locked = 1;
    }
#endif
    instance_list_lock(csound);
    old_prv = ip->prvact;
    old_nxt = ip->nxtact;
    res = ((int32_t) *p->mode == 0) ?
      splice_before_instance(csound, ip, nxt) :
      splice_after_instance(csound, ip, nxt);
    instance_list_unlock(csound);
#ifdef PARCS
    if (res == CSOUND_SUCCESS && csound->oparms->numThreads > 1 &&
        dag_publish_active_snapshot_locked(csound) != CSOUND_SUCCESS) {
      instance_list_lock(csound);
      if (ip->prvact != old_prv || ip->nxtact != old_nxt) {
        if (ip->prvact != NULL)
          PUBLISH(ip->prvact->nxtact, ip->nxtact);
        if (ip->nxtact != NULL)
          ip->nxtact->prvact = ip->prvact;
        ip->prvact = old_prv;
        PUBLISH(ip->nxtact, old_nxt);
        if (old_prv != NULL) {
          PUBLISH(old_prv->nxtact, ip);
          if (old_nxt != NULL)
            old_nxt->prvact = ip;
        }
      }
      instance_list_unlock(csound);
      res = CSOUND_MEMORY;
    }
#endif
    if (res == CSOUND_SUCCESS) {
      if (csound->oparms->numThreads > 1) {
        PERF_ATOMIC_ADD(csound->dag_changed, 1);
      }
    }
#if CSOUND_SPINLOCK_AVAILABLE
    if (locked)
      csoundSpinUnLock(&csound->alloc_spinlock);
#endif
    *p->out = (cs_float) res;
  }
  else *p->out = FL(-1.);
  instance_live_release(csound, nxt);
  instance_live_release(csound, ip);
  return OK;
}



cs_float initialise_io(CSOUND *csound);
/** experimental perf loop opcode to run on instr 0
    -- not for production --
    OENTRY entry =
    { "perfloop", S(PERF_INSTR), 0,  "", "i:Instr;",
    (SUBR) perf_loop_opcode, NULL, NULL };
*/
int32_t perf_loop_opcode(CSOUND *csound, PERF_INSTR *p) {
  INSDS *ip = instance_live_hold(csound, p->in->instance);
  int32_t err = 0;
  size_t count = (size_t) (*p->out*csoundGetKr(csound));
  if(p->h.insdshead->insno == 0) {
    if(csound->spoutran == NULL)
      initialise_io(csound);
  while(ip != NULL && --count && !err) {
    memset(csound->spout, 0, csound->nspout*sizeof(cs_float));
      memset(csound->spout_tmp,0,
             sizeof(cs_float)*csound->nspout*csound->oparms->numThreads);
      err = perf_instance(csound, ip);
      csound->spoutran(csound); /* send to audio_out */
    }
  } else csound->Warning(csound, Str("perfloop: only allowed in instr 0\n"));
  instance_live_release(csound, ip);
  return OK;
}
