/*
    csound_events.c: engine events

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
#include "corfile.h"
#include "opcode.h"
#include "sread.h"

void score_event_async(CSOUND *csound, char type, const cs_float *pfields,
                           long numFields);
void read_score_async(CSOUND *csound, const char *message);
void async_refused(CSOUND *csound);
void csoundInputMessage(CSOUND *csound, const char *message);

void rewind_score(CSOUND *csound);   /* musmon.c */
void midifile_rewind_score(CSOUND *csound); /* midifile.c */


int32_t csound_score_event(CSOUND *csound, char type,
                                 const cs_float *pfields, long numFields) {
  if ((engine_status(csound) & CS_STATE_COMP) == 0) {
      csound->Message(csound,
                    Str("Csound has not started yet, no events scheduled.\n"));
    return CSOUND_ERROR;
  }
  EVTBLK evt;
  int32_t ret;
  memset(&evt, 0, sizeof(EVTBLK));
  evt.strarg = NULL;
  evt.scnt = 0;
  evt.opcod = type;
  evt.pcnt = (int16)numFields;
  ret = insert_event_at_sample(csound, &evt, pfields, engine_time_samples(csound));
  return ret;
}

int32_t csound_score_event_absolute(CSOUND *csound, char type,
                                         const cs_float *pfields, long numFields,
                                         cs_double time_ofs) {
  if ((engine_status(csound) & CS_STATE_COMP) == 0) {
      csound->Message(csound,
                    Str("Csound has not started yet, no events scheduled.\n"));
    return CSOUND_ERROR;
  }
  EVTBLK evt;
  int32_t ret;
  memset(&evt, 0, sizeof(EVTBLK));
  evt.strarg = NULL;
  evt.scnt = 0;
  evt.opcod = type;
  evt.pcnt = (int16)numFields;
  ret = insert_event_at_sample(csound, &evt, pfields, time_ofs*csound->esr);
  return ret;
}



#if defined(_MSC_VER)
#define SCORE_READ_LOCAL __declspec(thread)
#elif defined(BARE_METAL)
#define SCORE_READ_LOCAL
#else
#define SCORE_READ_LOCAL _Thread_local
#endif

/* Where a fatal error in the score reader lands during csoundReadScore().
   exitjmp cannot serve: it is the frame of a call that has returned when a host
   calls from outside a performance, it belongs to the performance thread when
   a host calls beside one, and a jump to it ends that performance. So each
   thread has its own target, and another thread's fatal error never finds it. */
typedef struct score_read_s {
  CSOUND *csound;
  jmp_buf target;
  struct score_read_s *outer;
  const API_CALL *apiCall;
  const INIT_LANDING *initLanding;
  const TABLES_HOLD *tables;
#ifdef CSOUND_WASI_REALTIME
  const void *compile;         /* the worker's compile around the read */
#endif
  int32_t deferDepth;
} SCORE_READ;

static SCORE_READ_LOCAL SCORE_READ *score_read;

int32_t score_read_runs(void) {
  return score_read != NULL;
}

/* The instance whose frame is the innermost that takes jumps on this thread:
   a score read, an init pass, a call, or one that set exitjmp. */
static CSOUND *innermost_frame_of(void) {
  if (score_read != NULL && score_read->apiCall == api_call_current() &&
      score_read->initLanding == init_landing_current())
    return score_read->csound;
  if (init_landing_current() != NULL)
    return init_landing_current()->csound;
  if (api_call_current() != NULL)
    return api_call_current()->csound;
  return exitjmp_owner_current();
}

CSOUND *jump_leaves(CSOUND *csound) {
  CSOUND *owner;
#ifdef CSOUND_WASI_REALTIME
  /* a worker's compile takes its jumps itself */
  if (csoundWasiCompileJumpContext(csound) != NULL)
    return csound;
#endif
  owner = innermost_frame_of();
  if (owner == NULL || owner == csound)
    return csound;
  /* What csound took since that frame began. The jump gives back the holds on
     the tables, but knows only its own instance's when it goes to exitjmp. */
  live_tables_unwind(csound);
  if (!score_read_runs() && api_call_current() == NULL &&
      init_landing_current() == NULL)
    compile_tables_unwind(csound, NULL, NULL);
  line_event_unlock_if_owned(csound);
  return owner;
}

/* Whether a call or an init pass that began inside the score read, as from
   its message callback, takes the jump itself. It has to: a compile, say,
   holds locks and state that only its own way out gives back. So a line
   event takes its own as well when another instance's call is between. */
static int32_t taken_inside(CSOUND *csound, const SCORE_READ *guard) {
  const INIT_LANDING *landing = init_landing_current();
  const API_CALL *call;
#ifdef CSOUND_WASI_REALTIME
  if (csoundWasiCompileJumpContext(csound) != guard->compile)
    return 1;
#endif
  for (call = api_call_current(); call != NULL && call != guard->apiCall;
       call = call->outer) {
    if (call->csound != csound || call->scoreReadLanding == NULL ||
        landing != call->scoreReadLanding)
      return 1;
    landing = call->initLanding;
  }
  return landing != guard->initLanding;
}

void score_read_unwind(CSOUND *csound) {
  SCORE_READ *guard = score_read;
  if (guard == NULL || guard->csound != csound || taken_inside(csound, guard))
    return;
  /* This jump skips input_message's landing and its API scope, and the end of
     a parse that passed its error on: release the locks, restore the
     enclosing call and init state, and deliver the deferred diagnostics
     before returning to the reader. */
  live_tables_unwind(csound);
  compile_tables_unwind_to(guard->tables);
  line_event_unlock_if_owned(csound);
  api_call_unwind_to(guard->apiCall);
  live_tables_send_messages();
  message_defer_restore(guard->deferDepth);
  longjmp(guard->target, 1);
}

int32_t csoundReadScore(CSOUND *csound, const char *str) {
  SCORE_READ guard;
  int32_t first;
  /* A host's lines are its own, counted from its first: none is a .csd's. */
  const int32_t offset = csound->scoLineOffset;
  char *sc;

  /* protect resource */
  if (csound->scorestr != NULL)
    corfile_rm(csound, &csound->scorestr);
  csound->scorestr = corfile_create_w(csound);
  corfile_puts(csound, (char *)str, csound->scorestr);
  if (engine_status(csound) & CS_STATE_COMP)
    corfile_puts(csound, "\n#exit\n", csound->scorestr);
  else
    corfile_puts(csound, "\ne\n#exit\n", csound->scorestr);
  corfile_flush(csound, csound->scorestr);
  first = csound->scstr == NULL && (engine_status(csound) & CS_STATE_COMP) == 0;
  guard.csound = csound;
  guard.outer = score_read;
  guard.apiCall = api_call_current();
  guard.initLanding = init_landing_current();
  guard.tables = compile_tables_current();
#ifdef CSOUND_WASI_REALTIME
  guard.compile = csoundWasiCompileJumpContext(csound);
#endif
  guard.deferDepth = message_defer_depth();
  if (setjmp(guard.target)) {
    score_read = guard.outer;
    csound->scoLineOffset = offset;
    sread_abandon(csound);
    if (first)
      corfile_rm(csound, &csound->scstr);
    csound->ErrorMsg(csound, Str("score refused: none of it was scheduled\n"));
    return CSOUND_ERROR;
  }
  score_read = &guard;
  csound->scoLineOffset = 0;
  sc = scsortstr(csound, csound->scorestr);
  csound->scoLineOffset = offset;
  score_read = guard.outer;
  if (!first && sc != NULL) { /* none for a later read before the start: kept */
    csoundInputMessage(csound, (const char *)sc);
    csound->Free(csound, sc);
    corfile_rm(csound, &(csound->scorestr));
  }
  return CSOUND_SUCCESS;
}

 void csoundEventString(CSOUND *csound, const char *message,
                              int32_t async) {
  if (async) {
    read_score_async(csound, message);
  } else
    csoundReadScore(csound, message);
}

 void csoundEvent(CSOUND *csound, int32_t type, const cs_float *params,
                        int32_t nparams, int32_t async) {
  char c;
  if (type == CS_INSTR_EVENT)
    c = 'i';
  else if (type == CS_TABLE_EVENT)
    c = 'f';
  else if (type == CS_END_EVENT)
    c = 'e';
  else if (type == CS_ADV_EVENT)
    c = 'a';
  else {
    if (async)
      async_refused(csound);
    return;
  }

  if (async)
    score_event_async(csound, c, params, nparams);
  else
    csound_score_event(csound, c, params, nparams);
}

/*
 * SCORE HANDLING
 */

 int32_t csoundIsScorePending(CSOUND *csound) {
  return csound->csoundIsScorePending_;
}

 void csoundSetScorePending(CSOUND *csound, int32_t pending) {
  csound->csoundIsScorePending_ = pending;
}

static void set_score_offset(CSOUND *csound, cs_float offset) {
  cs_double aTime;
  cs_float prv = (cs_float)csound->csoundScoreOffsetSeconds_;

  csound->csoundScoreOffsetSeconds_ = offset;
  if (offset < FL(0.0))
    return;
  /* if csoundCompile() was not called yet, just store the offset */
  if (!(engine_status(csound) & CS_STATE_COMP))
    return;
  /* an init that asked for a rewind: the rewind takes the score there; a
     seek back asks again, as it would rewind */
  if (init_item_rewinding(csound)) {
    if (offset < prv)
      csoundRewindScore(csound);
    return;
  }
  /* otherwise seek to the requested time now */
  aTime = (cs_double)offset - (engine_time_samples(csound) / csound->esr);
  if (aTime < 0.0 || offset < prv) {
    csoundRewindScore(csound); /* will call csoundSetScoreOffsetSeconds */
    return;
  }
  if (aTime > 0.0) {
    EVTBLK evt;
    memset(&evt, 0, sizeof(EVTBLK));
    cs_float pfields[3];
    evt.strarg = NULL;
    evt.scnt = 0;
    evt.opcod = 'a';
    evt.pcnt = 3;
    pfields[1] =  pfields[0] = FL(0.0);
    pfields[2] = (cs_float)aTime;
    insert_event_at_sample(csound, &evt, pfields, engine_time_samples(csound));
  }
}

 void csoundSetScoreOffsetSeconds(CSOUND *csound, cs_float offset) {
  /* In an item of the realtime init thread, beside the performance: under
     the allocation lock, which the performance holds while it rewinds, so
     that no rewind reads the offset or resets the time in the middle. */
  const int32_t item = init_item_runs(csound);
  if (item)
    csoundSpinLock(&csound->alloc_spinlock);
  set_score_offset(csound, offset);
  if (item)
    csoundSpinUnLock(&csound->alloc_spinlock);
}

 cs_float csoundGetScoreOffsetSeconds(CSOUND *csound) {
  return csound->csoundScoreOffsetSeconds_;
}

 void csoundRewindScore(CSOUND *csound) {
  /* An item the realtime init thread runs (an init that calls rewindscore,
     or setscorepos) runs beside the performance, which would go on with the
     notes the rewind turns off: the performance makes the rewind once the
     item is done, at the start of a control period (sense_events). */
  if (init_item_asks_rewind(csound))
    return;
  /* this rewind serves the ones asked for so far */
  ATOMIC_SET(csound->score_rewind_served,
             ATOMIC_GET(csound->score_rewind_request));
  rewind_score(csound);
  midifile_rewind_score(csound);
  rt_events_after_rewind(csound);
  /* done: an init that asked puts in what it held from now on */
  ATOMIC_SET(csound->score_rewinds_done, ATOMIC_GET(csound->score_rewinds));
}
