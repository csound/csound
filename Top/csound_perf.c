/*
    csound_perf.c: engine performance

    Copyright (C) 2025 The Csound Developers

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
#include "rendered_note.h"
#include "cs_par_base.h"
#include "opcode.h"
#ifdef USE_JIT
#include "jit.h"
#endif

int32_t dag_get_task(CSOUND *csound, int32_t index, int32_t numThreads,
                     int32_t next_task);
int32_t dag_end_task(CSOUND *csound, int32_t task);
int32_t dag_build(CSOUND *csound, INSDS *chain);
void dag_reinit(CSOUND *csound);
void message_dequeue(CSOUND *csound);
int32_t sense_events(CSOUND *);


inline static void mix_out(cs_float *out, const cs_float *in, uint32_t smps) {
  uint32_t i;
  for (i = 0; i < smps; i++)
    out[i] += in[i];
}

#ifdef PARCS
#define INVALID (-1)
#define WAIT (-2)
/* The master and workers run the same vertex kernel. */
static inline int32_t node_perf_instance(CSOUND *csound, INSDS *insds,
                                        int32_t index, cs_double time_end,
                                        OPCODE_EXECUTION *execution)
{
  if (!note_render_begin(csound, insds, index))
    return 0;
  execution->instrument = insds;
  cs_double end = note_end_time(csound, insds);
  if (end > 0 && time_end > end) {
    /* this is the last cycle of performance */
    insds->ksmps_no_end = insds->no_end;
  }
  OPDS *opstart = (OPDS *)insds;
  int32_t error = 0;
  insds->spin = csound->spin;
  insds->spout = csound->spout_tmp + index * csound->nspout;
  if (insds->ksmps == csound->ksmps) {
    insds->kcounter = csound->kcounter;
#ifdef USE_JIT
    jit_instr_run(csound, insds, 1, &opstart, &error);
#endif
    /* The chain belongs to insds; callbacks may redirect its pds. */
    while (error == 0 && opstart != NULL && ATOMIC_GET8(insds->actflg) &&
           (opstart = opstart->nxtp) != NULL) {
      /* In case of jumping need this repeat of opstart */
      insds->pds = opstart;
      error = (*opstart->perf)(csound, opstart); /* run each opcode */
      opstart = insds->pds;
    }
  } else {
    int32_t i, n = csound->nspout, start = 0;
    int32_t lksmps = insds->ksmps;
    int32_t incr = csound->nchnls * lksmps;
    int32_t insmps = csound->inchnls * lksmps;
    int32_t offset = insds->ksmps_offset;
    int32_t early = insds->ksmps_no_end;
    OPDS *opstart;

    insds->kcounter = ((csound->kcounter - 1) * csound->ksmps / lksmps) + 1;
    /* we have to deal with sample-accurate code
       whole CS_KSMPS blocks are offset here, the
       remainder is left to each opcode to deal with.
    */
    while (offset >= lksmps) {
      offset -= lksmps;
      start += incr;
      insds->spin += csound->inchnls * lksmps;
      insds->spout += lksmps;
    }
    insds->ksmps_offset = offset;
    n -= early * csound->nchnls;
    for (i = start; i < n;
         i += incr, insds->spin += insmps, insds->spout += lksmps) {
      insds->ksmps_no_end = i + incr >= n ? early % lksmps : 0;
      opstart = (OPDS *)insds;
#ifdef USE_JIT
      if (error == 0)
        i += incr * jit_instr_run(csound, insds, (n - i) / incr, &opstart,
                                  &error);
#endif
      while (error == 0 && opstart != NULL && ATOMIC_GET8(insds->actflg) &&
             (opstart = opstart->nxtp) != NULL) {
        insds->pds = opstart;
        error = (*opstart->perf)(csound, opstart); /* run each opcode */
        opstart = insds->pds;
      }
      insds->ksmps_offset = 0;
      insds->kcounter++;
    }
  }
  insds->ksmps_offset = 0; /* reset sample-accuracy offset */
  insds->ksmps_no_end = 0; /* reset end of loop samples */
  note_render_end(csound, index);
  return error;
}

/* Fatal exits and deferred turnoffs run after the partition's readers finish. */
static inline void parcs_finish(CSOUND *csound)
{
  int32_t jump = (int32_t)PERF_ATOMIC_GET(csound->parcs_jump);
  if (UNLIKELY(jump != 0)) {
    PERF_ATOMIC_SET(csound->parcs_jump, 0);
    csoundLongJmp(csound, CSOUND_EXITJMP_SUCCESS - jump);
  }
  if (UNLIKELY(PERF_ATOMIC_GET(csound->parcs_perf_error))) {
    PERF_ATOMIC_SET(csound->parcs_perf_error, 0);
    instance_process_pending_turnoffs(csound);
  }
}

/**
   Perform one partition of multicore execution
   essentially containing similar code as
   in kperf() single thread, with the extra
   PARCS dispatching
*/
inline static int32_t node_perf(CSOUND *csound, int32_t index,
                                int32_t numThreads,
                                OPCODE_EXECUTION *execution) {
  int32_t errorcnt = 0;
  int32_t which_task;
  INSDS **task_map = (INSDS **)csound->dag_task_map;
  cs_double time_end;
  int32_t next_task = INVALID;

  while (1) {
    if (UNLIKELY(PERF_ATOMIC_GET(csound->parcs_jump) || init_jump_pending(csound)))
      return errorcnt;
    which_task = dag_get_task(csound, index, numThreads, next_task);
    if(csoundGetDebug(csound) & DEBUG_PARCS)
      csound->Message(csound, "Select task %d %d\n", which_task, index);
    if (which_task == WAIT)
      continue;
    if (which_task == INVALID)
      return errorcnt;
    /* VL: the validity of icurTime needs to be checked */
    time_end = (csound->ksmps + csound->icurTimeSamples) / csound->esr;
    int32_t error = node_perf_instance(csound, task_map[which_task], index,
                                       time_end, execution);
    if(csoundGetDebug(csound) & DEBUG_PARCS)
      csound->Message(csound, "Finished task %d\n", which_task);
    next_task = dag_end_task(csound, which_task);
    errorcnt += error; // update error count
  }
  return errorcnt;
}

/* A dispatched partition must report its exit and finish the barrier. */
static CS_NOINLINE int32_t parcs_run_dag(CSOUND *csound, int32_t index,
                                        int32_t numThreads, API_CALL *call)
{
  int32_t jump;
  if ((jump = API_CALL_SETJMP(call->target)) == 0) {
    OPCODE_EXECUTION execution;
    opcode_execution_enter(csound, &execution, OPCODE_PERF, NULL, NULL);
    int32_t errors = node_perf(csound, index, numThreads, &execution);
    opcode_execution_leave(&execution);
    return errors;
  }
  call->jumped = jump;
  return 0;
}

static int32_t parcs_partition(CSOUND *csound, int32_t index,
                               int32_t numThreads, INSDS *sole)
{
  API_CALL call;
  int32_t callbackDepth = opcode_dataspace_callback_depth();
  int32_t errors;
  api_call_begin(csound, &call);
  if (sole != NULL) {
    /* Init passes still need a local owner. With workers waiting for the next
       dispatch, a fatal exit can unwind to the host's performance landing. */
    call.forwardJumpDepth = callbackDepth;
    OPCODE_EXECUTION execution;
    opcode_execution_enter(csound, &execution, OPCODE_PERF, NULL, NULL);
    cs_double time_end =
      (csound->ksmps + csound->icurTimeSamples) / csound->esr;
    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_PARCS))
      csound->Message(csound, "Select task 0 0\n");
    errors = node_perf_instance(csound, sole, 0, time_end, &execution);
    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_PARCS))
      csound->Message(csound, "Finished task 0 0\n");
    opcode_execution_leave(&execution);
  } else {
    errors = parcs_run_dag(csound, index, numThreads, &call);
  }
  long jump = call.jumped;
  if (UNLIKELY(jump != 0)) {
    long expected = 0;
    (void)PERF_ATOMIC_CMP_XCH(&csound->parcs_jump, jump, expected);
    opcode_dataspace_unwind_to(callbackDepth);
  }
  api_call_end(&call);
  return errors;
}

int32_t csound_node_perf(CSOUND *csound, int32_t index, int32_t numThreads)
{
  return parcs_partition(csound, index, numThreads, NULL);
}

/**
    Thread function for multicore performance
    for N-1 threads in parallel with the
    master thread.
*/
unsigned long kperf_thread(void *cs) {
  PARCS_WORKER_ARG *arg = (PARCS_WORKER_ARG *)cs;
  CSOUND *csound = arg->csound;
  int32_t index = arg->index;
  int32_t numThreads;
  csound->Free(csound, arg);
  CSOUND_WORKER_SUBNORMAL_MODE(csound);

  csound->WaitBarrier(csound->barrier2);
  numThreads = csound->oparms->numThreads;
  if (UNLIKELY(index <= 0 || index >= numThreads)) {
    csound->Die(csound, Str("Bad ThreadId\n"));
    return ULONG_MAX;
  }
  if (csoundGetDebug(csound) & DEBUG_PARCS)
    csound->Message(csound,
                  Str("Multithread performance:thread %d of "
                      "%d starting.\n"),
                  index, numThreads);
  int32_t parflag, taskflag = 0, err = 0;
  while (1) {
#ifdef PARCS_USE_LOCK_BARRIER
    csound->WaitBarrier(csound->barrier1);
#else
    do parflag = PERF_ATOMIC_GET(csound->parflag);
    while(parflag == taskflag);
    taskflag = parflag;
#endif
    if (PERF_ATOMIC_GET(csound->multiThreadedComplete) == 1) {
      // exit thread on performance end
      return 0UL;
    }
    err = csound_node_perf(csound, index, numThreads);
    if(err)
      csoundErrorMsg(csound, "%s %d \n",  Str("error in thread"), index);
#ifdef PARCS_USE_LOCK_BARRIER
    csound->WaitBarrier(csound->barrier2);
#else
    PERF_ATOMIC_SET(csound->taskflag[index], parflag);
#endif
  }
  return 0UL;
}
#endif // PARCS

/**
   Run one active instrument instance for a single control cycle.
*/
/* Ready an instance for this control period. */
static inline void kperf_begin_instance(CSOUND *csound, INSDS *ip,
                                        cs_double time_end) {
    cs_double end = csound->oparms->sampleAccurate ? note_end_time(csound, ip) : 0;
    if (UNLIKELY(end > 0 && time_end > end)) {
      /* this is the last cycle of performance */
      if (csoundGetDebug(csound) & DEBUG_RUNTIME)
        csound->Message(csound, "last cycle %d: %f %f %d\n",
                        ip->insno, csound->icurTimeSamples / csound->esr,
                        end, ip->no_end);
      ip->ksmps_no_end = ip->no_end;
    }
    ip->spin = csound->spin;
    ip->spout = csound->spout_tmp;
    ip->kcounter = csound->kcounter;
}

static inline void kperf_run_instance(CSOUND *csound, INSDS *ip,
                                      cs_double time_end,
                                      OPCODE_EXECUTION *execution) {
  if (note_render_begin(csound, ip, 0)) { /* if init-pass has been done */
    execution->instrument = ip;
    kperf_begin_instance(csound, ip, time_end);
    int32_t error = 0;
    OPDS *opstart = (OPDS *)ip;
    if (ip->ksmps == csound->ksmps) {
#ifdef USE_JIT
      jit_instr_run(csound, ip, 1, &opstart, &error);
#endif
      /* Keep the owner, but reread pds after callbacks for jumps. */
      while (error == 0 && opstart != NULL &&
             (opstart = opstart->nxtp) != NULL && ip->actflg) {
        ip->pds = opstart;
        error = (*opstart->perf)(csound, opstart); /* run each opcode */
        opstart = ip->pds;
      }
    } else {
      int32_t inner_error = 0;
      int32_t i, n = csound->nspout, start = 0;
      int32_t lksmps = ip->ksmps;
      int32_t incr = csound->nchnls * lksmps;
      int32_t insmps = csound->inchnls * lksmps;
      int32_t offset = ip->ksmps_offset;
      int32_t early = ip->ksmps_no_end;
      OPDS *local_opstart;
      ip->kcounter = (csound->kcounter - 1) * csound->ksmps / lksmps;

      /* we have to deal with sample-accurate code
         whole CS_KSMPS blocks are offset here, the
         remainder is left to each opcode to deal with.
      */
      while (offset >= lksmps) {
        offset -= lksmps;
        start += incr;
        ip->spin += csound->inchnls * lksmps;
        ip->spout += lksmps;
      }
      ip->ksmps_offset = offset;
      n -= early * csound->nchnls;
      for (i = start; i < n;
           i += incr, ip->spin += insmps, ip->spout += lksmps) {
        ip->ksmps_no_end = i + incr >= n ? early % lksmps : 0;
        ip->kcounter++;
        local_opstart = (OPDS *)ip;
#ifdef USE_JIT
        if (inner_error == 0)
          i += incr * jit_instr_run(csound, ip, (n - i) / incr,
                                    &local_opstart, &inner_error);
#endif
        while (inner_error == 0 && local_opstart != NULL &&
               (local_opstart = local_opstart->nxtp) != NULL &&
               ip->actflg) {
          ip->pds = local_opstart;
          inner_error = (*local_opstart->perf)(csound, local_opstart); /* run each opcode */
          local_opstart = ip->pds;
        }
        ip->ksmps_offset = 0;
      }
    }
    ip->ksmps_offset = 0; /* reset sample-accuracy offset */
    ip->ksmps_no_end = 0; /* reset end of loop samples */
    note_render_end(csound, 0);
  }
}

#ifdef USE_JIT
_Static_assert(JIT_MAX_VOICES == RENDERED_NOTE_GROUP,
               "each note of a group needs a place to be shown");

/* Run the notes from ip on that can run together. Returns the last of them,
   or NULL if ip has to run by itself. *next is the instance after them, from
   before they ran. */
static INSDS *kperf_run_voices(CSOUND *csound, INSDS *ip, INSDS **next,
                               cs_double time_end,
                               OPCODE_EXECUTION *execution) {
  INSDS *voices[JIT_MAX_VOICES];
  int32_t count = jit_voices_find(csound, ip, voices);
  if (count < 2) {
    note_group_render_end(csound, count);
    return NULL;
  }
  *next = LOAD_LINK(voices[count - 1]->nxtact);
  for (int32_t i = 0; i < count; i++)
    kperf_begin_instance(csound, voices[i], time_end);
  jit_voices_run(csound, voices, count, execution);
  for (int32_t i = 0; i < count; i++) {
    voices[i]->ksmps_offset = 0;
    voices[i]->ksmps_no_end = 0;
  }
  note_group_render_end(csound, count);
  return voices[count - 1];
}
#endif

/**
   Perform one k-cycle
   either in a single thread
   or as the master thread for multicore
*/
int32_t kperf(CSOUND *csound) {
  INSDS *ip;
  /* update orchestra time */
  engine_advance_clock(csound);
  engine_set_beat(csound, csound->curBeat + csound->curBeat_inc);

  /* call message_dequeue to run API calls */
  message_dequeue(csound);

  /* if skipping time on request by 'a' score statement: */
  if (UNLIKELY(UNLIKELY(csound->advanceCnt))) {
    csound->advanceCnt--;
    return 1;
  }
  /* if i-time only, return now */
  if (UNLIKELY(csound->initonly))
    return 1;

  /* for one kcnt: */
  if (csound->oparms_.sfread) /*   if audio_infile open  */
    csound->spinrecv(csound); /*      fill the spin buf  */
  /* clear spout */
  memset(csound->spout, 0, csound->nspout * sizeof(cs_float));
  memset(csound->spout_tmp, 0,
         sizeof(cs_float) * csound->nspout * csound->oparms->numThreads);

#ifdef PARCS
  if (csound->multiThreadedThreadInfo != NULL) {
    /* multicore performance (must avoid unsynchronized actanchor walks) */
    int32_t use_multicore = 1;
    if (PERF_ATOMIC_GET(csound->dag_changed)) {
      if (!dag_build(csound, NULL))
        use_multicore = 0;
    } else if (csound->dag_num_active > 1) {
      dag_reinit(csound); /* set to initial state */
    }

    if (use_multicore && csound->dag_num_active == 1) {
      /* Keep workers parked at the same phase through a sole-vertex block.
         The master still owns a landing for init entered from performance. */
      int32_t error = parcs_partition(csound, 0, 1, csound->dag_task_map[0]);
      if (UNLIKELY(error != 0))
        csoundErrorMsg(csound, "%s", Str("error in thread 1\n"));
      parcs_finish(csound);
      csound->multiThreadedDag = NULL;
    } else if (use_multicore) {
      if (csound->dag_num_active > 0) {
        int32_t k, error = 0;
        int32_t n = csound->oparms->numThreads;
        /* process this partition */
#ifdef PARCS_USE_LOCK_BARRIER
        csound->WaitBarrier(csound->barrier1);
#else
        int32_t parflag = !PERF_ATOMIC_GET(csound->parflag);
        PERF_ATOMIC_SET(csound->parflag, parflag);
#endif
        error = csound_node_perf(csound, 0, n);
        if (error)
          csoundErrorMsg(csound, "%s", Str("error in thread 1\n"));

        /* wait until partition is complete */
#ifdef PARCS_USE_LOCK_BARRIER
        csound->WaitBarrier(csound->barrier2);
#else
        {
          int32_t i;
          do {
            for (i = 1; i < n; i++)
              if (PERF_ATOMIC_GET(csound->taskflag[i]) != parflag)
                break;
          } while (i < n);
        }
#endif
        parcs_finish(csound);

        /* do the mixing of thread buffers */
        for (k = 1; k < csound->oparms->numThreads; k++)
          mix_out(csound->spout_tmp, csound->spout_tmp +
                  k * csound->nspout, csound->nspout);
        csound->multiThreadedDag = NULL;
      }
    } else {
      /* Contended dirty-DAG serial fallback: read published snapshot safely. */
      const DAG_ACTIVE_SNAPSHOT *snap = dag_load_active_snapshot(csound);
      if (snap != NULL && snap->count > 0) {
        OPCODE_EXECUTION execution;
        opcode_execution_enter(csound, &execution, OPCODE_PERF, NULL, NULL);
        int32_t idx;
        cs_double time_end =
          (csound->ksmps + csound->icurTimeSamples) / csound->esr;
        for (idx = 0; idx < snap->count; idx++) {
          kperf_run_instance(csound, snap->items[idx], time_end, &execution);
        }
        opcode_execution_leave(&execution);
      }
    }
    csound->spoutran(csound); /* send to audio_out */
    return 0;
  }
#endif /* PARCS */

  ip = LOAD_LINK(csound->actanchor.nxtact);
  if (ip != NULL) {
    OPCODE_EXECUTION execution;
    opcode_execution_enter(csound, &execution, OPCODE_PERF, NULL, NULL);
    cs_double time_end = (csound->ksmps + csound->icurTimeSamples) / csound->esr;

#ifdef USE_JIT
    const INSTRTXT *before = NULL; /* what the last note is an instance of */
#endif
    while (ip != NULL) { /* for each instr active:  */
      INSDS *nxt = LOAD_LINK(ip->nxtact);
#ifdef USE_JIT
      const INSTRTXT *instr = ip->instr;
      INSDS *last = kperf_run_voices(csound, ip, &nxt, time_end, &execution);
      if (last == NULL && UNLIKELY(csoundGetDebug(csound) & DEBUG_OPTIMIZER))
        jit_count_alone(csound, ip, before);
      before = instr;
      if (last != NULL)
        ip = last;
      else
#endif
      kperf_run_instance(csound, ip, time_end, &execution);
      if (nxt == NULL) {
        ip = LOAD_LINK(ip->nxtact);
      /* VL 13.04.21 this allows for deletions to operate
         correctly on the active list at perf time.
         This allows for turnoff2 to work correctly
      */
      } else {
        ip = nxt;
        /* now check again if there is nothing nxt
           in the chain making sure turnoff also works  */
      }
    }
    opcode_execution_leave(&execution);
  }
  /* The serial performer can lend API_lock to the
     output driver after DSP, never on input, disk output or close. */
  API_CALL *call = NULL;
  if (!csound->oparms->realtime && csound->oparms->numThreads == 1 &&
      csound->libsndStatics.pipdevout == 2 &&
      csound->audtran == csound->rtplay_callback)
    call = api_call_of(csound);
  if (call) call->output = OUTPUT_DELIVERING;
  csound->spoutran(csound);
  if (call) {
    if (call->output == OUTPUT_WAITING)
      csound->SetOutputWait(csound, 0);
    call->output = OUTPUT_INACTIVE;
  }
  return 0;
}


/* Both normal and debugger traversal retain successors across callbacks.
   The call returns only after PARCS workers finish, so one interval covers
   every render reader. The host must use one performance thread per instance
   and must not re-enter from callbacks. The odd-epoch entry check catches
   render re-entry; it does not synchronize concurrent callers. Keep rejection
   silent because a message callback could try to enter performance again. */
static int32_t perform_control_period(CSOUND *csound)
{
  long epoch = ATOMIC_GET(csound->performance_epoch);
  int32_t result;
  ATOMIC_SET(csound->performance_epoch,
             (long) ((unsigned long) epoch + 1UL));
  result = csound->kperf(csound);
  ATOMIC_SET(csound->performance_epoch,
             (long) ((unsigned long) epoch + 2UL));
  opcode_dataspace_reclaim(csound);
  return result;
}

/* Where a jump out of a performance's k-cycles lands: what it gives. */
static int32_t performance_jumped(CSOUND *csound, int32_t returnValue,
                                  int32_t callbackDepth)
{
  opcode_dataspace_unwind_to(callbackDepth);
  long epoch = ATOMIC_GET(csound->performance_epoch);
  if (epoch & 1L)
    ATOMIC_SET(csound->performance_epoch,
               (long) ((unsigned long) epoch + 1UL));
  for (int32_t i = 0; i < rendered_note_slots(csound); i++)
    note_render_end(csound, i);
#ifdef USE_JIT
  note_group_render_end(csound, JIT_MAX_VOICES);
#endif
  /* the jump left the k-cycles below, which hold API_lock */
  if (!csound->oparms->realtime)
    csoundUnlockMutex(csound->API_lock);
#ifdef PARCS
  if (csound->oparms->numThreads > 1)
    PERF_ATOMIC_ADD(csound->dag_changed, 1);
#endif
  return ((returnValue - CSOUND_EXITJMP_SUCCESS) | CSOUND_EXITJMP_SUCCESS);
}

 int32_t csoundPerformKsmps(CSOUND *csound) {
  int32_t done, returnValue;
  int32_t callbackDepth = opcode_dataspace_callback_depth();
  API_CALL call;
  if (UNLIKELY(ATOMIC_GET(csound->performance_epoch) & 1L))
    return CSOUND_ERROR;
  /* VL: 1.1.13 if not compiled (csoundStart() not called)  */
  if (UNLIKELY(!(csound->engineStatus & CS_STATE_COMP))) {
    csound->Warning(csound,
                    Str("Csound not ready for performance: csoundStart() "
                        "has not been called\n"));
    return CSOUND_ERROR;
  }
  /* nor after a csoundStart() that failed, and said why */
  if (UNLIKELY(csound->engineStatus & CS_STATE_START_FAILED))
    return CSOUND_ERROR;
  /* Each performance call owns its landing for the life of its frame. */
  api_call_catch(csound, &call);
  if (UNLIKELY((returnValue = API_CALL_SETJMP(call.target)))) {
    api_call_end(&call);
    return performance_jumped(csound, returnValue, callbackDepth);
  }
  if (!csound->oparms->realtime) // no API lock in realtime mode
    csoundLockMutex(csound->API_lock);
  do {
    done = sense_events(csound);
    if (UNLIKELY(done)) {
      /* or one it took while the score ended */
      init_thread_jump_make(csound);
      if (!csound->oparms->realtime) // no API lock in realtime mode
        csoundUnlockMutex(csound->API_lock);
      if (csound->oparms->numThreads > 1) {
        PERF_ATOMIC_SET(csound->multiThreadedComplete, 1);
#ifdef PARCS_USE_LOCK_BARRIER
        csound->WaitBarrier(csound->barrier1);
#else
        PERF_ATOMIC_SET(csound->parflag, !PERF_ATOMIC_GET(csound->parflag));
#endif
      }
      csoundMessage(csound, Str("end of Performance\n"));
      api_call_end(&call);
      return done;
    }
  } while (perform_control_period(csound));
  if (!csound->oparms->realtime) // no API lock in realtime mode
    csoundUnlockMutex(csound->API_lock);
  api_call_end(&call);
  return 0;
}

/** Perform a full buffer, for internal audio backends only.
    Uses the same single-thread, non-reentrant contract as csoundPerformKsmps.
    An active render interval returns CSOUND_ERROR without calling the host.
 */
int32_t perform_buffer(CSOUND *csound) {
  int32_t returnValue;
  int32_t done;
  int32_t callbackDepth = opcode_dataspace_callback_depth();
  API_CALL call;
  if (UNLIKELY(ATOMIC_GET(csound->performance_epoch) & 1L))
    return CSOUND_ERROR;
  /* VL: 1.1.13 if not compiled (csoundStart() not called)  */
  if (UNLIKELY(!(csound->engineStatus & CS_STATE_COMP))) {
    csound->Warning(csound,
                    Str("Csound not ready for performance: csoundStart() "
                        "has not been called\n"));
    return CSOUND_ERROR;
  }
  /* nor after a csoundStart() that failed, and said why */
  if (UNLIKELY(csound->engineStatus & CS_STATE_START_FAILED))
    return CSOUND_ERROR;
  api_call_catch(csound, &call);
  if (UNLIKELY((returnValue = API_CALL_SETJMP(call.target)))) {
    api_call_end(&call);
    returnValue = performance_jumped(csound, returnValue, callbackDepth);
#ifndef MACOSX
    csoundMessage(csound, Str("Early return from csoundPerformBuffer().\n"));
#endif
    return returnValue;
  }
  csound->sampsNeeded += csound->oparms_.outbufsamps;
  while (csound->sampsNeeded > 0) {
    if (!csound->oparms->realtime) { // no API lock in realtime mode
      csoundLockMutex(csound->API_lock);
    }
    do {
      if (UNLIKELY((done = sense_events(csound)))) {
        /* or one it took while the score ended */
        init_thread_jump_make(csound);
        if (!csound->oparms->realtime) // no API lock in realtime mode
          csoundUnlockMutex(csound->API_lock);
        if (csound->oparms->numThreads > 1) {
        PERF_ATOMIC_SET(csound->multiThreadedComplete, 1);
#ifdef PARCS_USE_LOCK_BARRIER
        csound->WaitBarrier(csound->barrier1);
#else
        PERF_ATOMIC_SET(csound->parflag, !PERF_ATOMIC_GET(csound->parflag));
#endif
        }
        api_call_end(&call);
        return done;
      }
    } while (perform_control_period(csound));
    if (!csound->oparms->realtime) { // no API lock in realtime mode
      csoundUnlockMutex(csound->API_lock);
    }
    csound->sampsNeeded -= csound->nspout;
  }
  api_call_end(&call);
  return 0;
}
