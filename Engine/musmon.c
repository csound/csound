/*
  musmon.c:

  Copyright (C) 1991,2002 Barry Vercoe, John ffitch,
  Istvan Varga, rasmus ekman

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

#include "csoundCore.h"         /*                         MUSMON.C     */
#include "engine_clock.h"
#include "midiops.h"
#include "midifile.h"
#include "soundfile.h"
#include "soundio.h"
#include "namedins.h"
#include "oload.h"
#include "remote.h"
#include <math.h>
#include "corfile.h"
#include "fgens.h"
#include "csdebug.h"
#include "opcode.h"
#ifdef USE_JIT
#include "jit.h"
#endif

/* The line readers' list, which a host's first line links a reader into from
   its own thread (linevent.c): taken with acquire loads */
#if defined(MSVC)
#define LOAD_LINK(link) \
  _InterlockedCompareExchangePointer((void *volatile *) &(link), NULL, NULL)
#elif defined(HAVE_ATOMIC_BUILTIN)
#define LOAD_LINK(link) __atomic_load_n(&(link), __ATOMIC_ACQUIRE)
#else
#define LOAD_LINK(link) (link)
#endif

#define SEGAMPS CS_AMPLMSG
#define SORMSG  CS_RNGEMSG

#if CSOUND_SPINLOCK_AVAILABLE
#define RT_SPIN_TRYLOCK { int32_t trylock = CSOUND_SUCCESS; \
  if(csound->realtime_locks_initialized)                         \
    trylock = csoundSpinTryLock(&csound->alloc_spinlock);      \
  if(trylock == CSOUND_SUCCESS) {
#else
#define RT_SPIN_TRYLOCK {
#endif

#if CSOUND_SPINLOCK_AVAILABLE
#define RT_SPIN_UNLOCK \
  if(csound->realtime_locks_initialized) \
    csoundSpinUnLock(&csound->alloc_spinlock); \
  trylock = CSOUND_SUCCESS; } }
#else
#define RT_SPIN_UNLOCK }
#endif

#define STA(x)   (csound->musmonStatics.x)

static inline int32_t rt_event_locks(const CSOUND *csound)
{
  return csound->realtime_locks_initialized || csound->parcs_instance_lock;
}

void csound_rt_event_lock(CSOUND *csound)
{
  /* Realtime init opcodes produce events while the performance thread
     consumes them, and with -j the threads that perform notes all do.
     Hold this lock only for list pointer changes, and a due
     turnoff's look at the allocation queue, whose lock takes no other. */
  if (rt_event_locks(csound))
    csoundSpinLock(&csound->rt_event_spinlock);
}

static inline int32_t rt_event_try_lock(CSOUND *csound)
{
  return !rt_event_locks(csound) ||
         csoundSpinTryLock(&csound->rt_event_spinlock) == CSOUND_SUCCESS;
}

void csound_rt_event_unlock(CSOUND *csound)
{
  if (rt_event_locks(csound))
    csoundSpinUnLock(&csound->rt_event_spinlock);
}

static void recycle_rt_event(CSOUND *csound, EVTNODE *event)
{
  csound_rt_event_lock(csound);
  event->nxt = csound->freeEvtNodes;
  csound->freeEvtNodes = event;
  csound_rt_event_unlock(csound);
}

void csound_recycle_rt_event_list(CSOUND *csound, EVTNODE *events)
{
  EVTNODE *tail;

  if (events == NULL)
    return;
  tail = events;
  while (tail->nxt != NULL)
    tail = tail->nxt;
  csound_recycle_rt_event_list_with_tail(csound, events, tail);
}

void csound_recycle_rt_event_list_with_tail(CSOUND *csound, EVTNODE *events,
                                            EVTNODE *tail)
{
  if (events == NULL)
    return;
  csound_rt_event_lock(csound);
  tail->nxt = csound->freeEvtNodes;
  csound->freeEvtNodes = events;
  csound_rt_event_unlock(csound);
}

/* A d, or an i whose p1, a number or a name, is negative */
static int32_t is_turnoff(const EVTBLK *evt)
{
  if (evt->opcod == 'd')
    return 1;
  if (evt->opcod != 'i')
    return 0;
  if (IsStringCode(evt->p[1]))
    return evt->strarg != NULL && *evt->strarg == '-';
  return evt->p[1] < FL(0.0);
}

/* The instrument a name's number, or a p1, names, or 0 if none. A name that
   remove() left still finds its number, and a tag adds to the number:
   "Name.1e9" is 1e8 past it. So the number is bounded before it is
   converted, and its definition checked, as a numbered p1's is. */
static int32_t named_insno(CSOUND *csound, cs_float n)
{
  cs_float a = FABS(n);
  int32_t  insno;

  if (UNLIKELY(!(a >= FL(1.0) &&
                 a < (cs_float) csound->engineState.maxinsno + FL(1.0))))
    return 0;
  insno = (int32_t) a;
  return csound->engineState.instrtxtp[insno] != NULL ? insno : 0;
}

/* Under --realtime a note is inserted, and a reinit run, on the allocation
   thread, and a turnoff looks for its note among the instances when it is
   read. It waits while a note it would turn off, as indef_off matches one,
   is still to be inserted by a request queued before it first waited, or
   is in an init. With no such note active, it also waits for any earlier
   request of its instrument, whose init may set p1 to its own. Polled each
   k-cycle, with the allocation lock held, so that no insert or reinit ends
   meanwhile. */
static int32_t turnoff_waits(CSOUND *csound, const EVTBLK *evt,
                             int32_t *waiting, uint64_t *ticket)
{
  const INSDS *ip;
  cs_float n, p1;
  int32_t  insno, active = 0, in_init = 0;

  if (!csound->oparms->realtime || !is_turnoff(evt))
    return 0;
  n = IsStringCode(evt->p[1]) && evt->strarg != NULL ?
    named_instr_find(csound, evt->strarg) : evt->p[1];
  p1 = FABS(n);
  if ((insno = named_insno(csound, n)) == 0) {
    *waiting = 0;                     /* refused when it is processed */
    return 0;
  }
  /* a reinit clears actflg as it queues the pass, which restores it */
  for (ip = csound->engineState.instrtxtp[insno]->instance; ip != NULL;
       ip = ip->nxtinstance)
    if (ip->p1.value == p1 && ip->offtim < 0.0) {
      if (ATOMIC_GET(ip->init_running) > 0)
        in_init = 1;
      else if (ATOMIC_GET8(ip->actflg))
        active = 1;
    }
  if (alloc_queue_holds_note(csound, insno, p1, !active, waiting, ticket) ||
      in_init)
    return 1;
  *waiting = 0;
  return 0;
}

/* A turnoff that waits stays at the head, and the events after it with it */
static EVTNODE *rt_event_take_due(CSOUND *csound)
{
  EVTNODE *event;

  if (!rt_event_try_lock(csound))
    return NULL;
  event = csound->OrcTrigEvts;
  if (event != NULL && event->start_kcnt <=
      (uint32_t) engine_global_kcounter(csound) &&
      !turnoff_waits(csound, &event->evt, &event->turnoff_waiting,
                     &event->turnoff_ticket)) {
    csound->OrcTrigEvts = event->nxt;
    event->nxt = NULL;
  }
  else
    event = NULL;
  csound_rt_event_unlock(csound);
  return event;
}

static int32_t realtime_engine_locks_init(CSOUND *csound)
{
#if !defined(MSVC) && !defined(HAVE_ATOMIC_BUILTIN)
  IGN(csound);
  return CSOUND_ERROR;
#else
  if (csound->realtime_locks_initialized)
    return CSOUND_SUCCESS;
  if (alloc_queue_lock_init(csound) != CSOUND_SUCCESS)
    return CSOUND_ERROR;
  if (realtime_spin_lock_init(&csound->alloc_spinlock) != OK)
    goto fail_alloc;
  if (realtime_spin_lock_init(&csound->instance_spinlock) != OK)
    goto fail_instance;
  if (realtime_spin_lock_init(&csound->async_ref_spinlock) != OK)
    goto fail_async_ref;
  if (realtime_spin_lock_init(&csound->rt_event_spinlock) != OK)
    goto fail_rt_event;
  csound->realtime_locks_initialized = 1;
  return CSOUND_SUCCESS;

 fail_rt_event:
  realtime_spin_lock_destroy(&csound->async_ref_spinlock);
 fail_async_ref:
  realtime_spin_lock_destroy(&csound->instance_spinlock);
 fail_instance:
  realtime_spin_lock_destroy(&csound->alloc_spinlock);
 fail_alloc:
  alloc_queue_lock_destroy(csound);
  return CSOUND_ERROR;
#endif
}

static void realtime_engine_locks_destroy(CSOUND *csound)
{
  if (!csound->realtime_locks_initialized)
    return;
  csound->realtime_locks_initialized = 0;
  realtime_spin_lock_destroy(&csound->rt_event_spinlock);
  realtime_spin_lock_destroy(&csound->async_ref_spinlock);
  realtime_spin_lock_destroy(&csound->instance_spinlock);
  realtime_spin_lock_destroy(&csound->alloc_spinlock);
  alloc_queue_lock_destroy(csound);
}

/**
  Open and Initialises the input/output
  returns the HW sampling rate if it has been
  set, -1.0 otherwise.
*/
cs_float initialise_io(CSOUND *csound) {
    OPARMS *O = csound->oparms;
    if (csound->enableHostImplementedAudioIO &&
        csound->hostRequestedBufferSize) {
      int32_t bufsize    = (int32_t) csound->hostRequestedBufferSize;
      int32_t ksmps      = (int32_t) csound->ksmps;
      bufsize        = (bufsize + (ksmps >> 1)) / ksmps;
      bufsize        = (bufsize ? bufsize * ksmps : ksmps);
      O->outbufsamps = O->inbufsamps = bufsize;
    }
    else {
      if (!O->oMaxLag)
        O->oMaxLag = IODACSAMPS;
      if (!O->outbufsamps)
        O->outbufsamps = IOBUFSAMPS;
      else if (UNLIKELY(O->outbufsamps < 0)) { /* if k-aligned iobufs requested  */
        /* set from absolute value */
        O->outbufsamps *= -((int64_t)csound->ksmps);
        csound->ErrorMsg(csound, Str("k-period aligned audio buffering\n"));
        if (O->oMaxLag <= O->outbufsamps)
          O->oMaxLag = O->outbufsamps << 1;
      }
      /* else keep the user values */
      /* IV - Feb 04 2005: make sure that buffer sizes for real time audio */
      /* are usable */
      if (check_rtaudio_name(O->infilename, NULL, 0) >= 0 ||
          check_rtaudio_name(O->outfilename, NULL, 1) >= 0) {
        O->oMaxLag = ((O->oMaxLag + O->outbufsamps - 1) / O->outbufsamps)
          * O->outbufsamps;
        if (O->oMaxLag <= O->outbufsamps && O->outbufsamps > 1)
          O->outbufsamps >>= 1;
      }
      O->inbufsamps = O->outbufsamps;
    }
    /* Host/embedded IO skips the rtaudio block above, so default -b can
       stay below ksmps. Raise -b and scale -B to keep the original ratio. */
    if (O->outbufsamps > 0 && O->outbufsamps < (int32_t) csound->ksmps) {
      int32_t old_b = (int32_t) O->outbufsamps;
      int32_t new_b = (int32_t) csound->ksmps;
      if (!O->oMaxLag)
        O->oMaxLag = IODACSAMPS;
      csound->Warning(csound, Str(
        "-b (%d) < ksmps (%d); increasing -b to %d and scaling -B to preserve b:B\n"),
                      old_b, new_b, new_b);
      O->oMaxLag = (int32_t) (((int64_t) O->oMaxLag * new_b) / old_b);
      O->outbufsamps = new_b;
      O->inbufsamps = new_b;
    }
    if (O->msglevel > 0) {
      csound->Message(csound, Str("audio buffered in %d sample-frame blocks\n"),
                     (int32_t) O->outbufsamps);
    }
    O->inbufsamps  *= csound->inchnls;    /* now adjusted for n channels  */
    O->outbufsamps *= csound->nchnls;
    set_io_backend(csound);          /* point recv & tran to audio formatter */
    /* open audio file or device for input first, and then for output */
    if (!csound->enableHostImplementedAudioIO) {
      if (O->sfread)
        sf_open_in(csound);
      if (O->sfwrite && !csound->initonly) {
	if(csound->esr == -1.0 &&
	   check_rtaudio_name(O->outfilename, NULL, 1))
	  csound->esr = csound->GetSystemSr(csound, 0);
        sf_open_out(csound);
      }
      else
       sf_open_nosound(csound);
    }
    csound->io_initialised = 1;
    return csound->GetSystemSr(csound, 0);
 }


/* IV - Jan 28 2005 */
void print_benchmark_info(CSOUND *csound, const char *s)
{
  cs_double  rt, ct;

  if ((csound->oparms->msglevel & CS_TIMEMSG) == 0 || csound->csRtClock == NULL)
    return;
  rt = csoundGetRealTime(csound->csRtClock);
  ct = csoundGetCPUTime(csound->csRtClock);
  csound->MessageS(csound, CSOUNDMSG_INFO,
                  Str("Elapsed time at %s: real: %.3fs, CPU: %.3fs\n"),
                  (char*) s, rt, ct);
}

static void set_tempo(CSOUND *csound, cs_double tempo)
{
    if (tempo <= 0.0) return;
    if (csound->oparms->Beatmode==1)
      csound->ibeatTime = (int64_t)(csound->esr*60.0 / tempo);
    csound->curBeat_inc = tempo / (60.0 * (cs_double) csound->ekr);
}

int32_t get_tempo(CSOUND *csound, GTEMPO *p)
{
    if (LIKELY(csound->oparms->Beatmode)) {
      *p->ans = FL(60.0) * csound->esr / (cs_float)csound->ibeatTime;
    }
    else
      *p->ans = FL(60.0);
    return OK;
}

int32_t tempo_set(CSOUND *csound, TEMPO *p)
{
    cs_double tempo;

    if (UNLIKELY((tempo = (cs_double)*p->istartempo) <= FL(0.0))) {
      return csound->InitError(csound, Str("illegal istartempo value\n"));
    }
    if (UNLIKELY(csound->oparms->Beatmode==0))
      return csound->InitError(csound, Str("Beat mode not in force\n"));
    set_tempo(csound, tempo);
    p->prvtempo = (cs_float)tempo;
    return OK;
}

int32_t tempo(CSOUND *csound, TEMPO *p)
{
    if (*p->ktempo != p->prvtempo) {
      set_tempo(csound, (cs_double)*p->ktempo);
      p->prvtempo = *p->ktempo;
    }
    return OK;
}

static void print_maxamp(CSOUND *csound, cs_float x)
{
    int32_t   attr = 0;
    if (!(csound->oparms->msglevel & 0x60)) {   /* 0x00: raw amplitudes */
      if (csound->oparms->msglevel & 0x300) {
        cs_float y = x / csound->e0dbfs;     /* relative level */
        if (UNLIKELY(y >= FL(1.0)))                    /* >= 0 dB: red */
          attr = CSOUNDMSG_FG_BOLD | CSOUNDMSG_FG_RED;
        else if (csound->oparms->msglevel & 0x200) {
          if (y >= FL(0.5))                            /* -6..0 dB: yellow */
            attr = CSOUNDMSG_FG_BOLD | CSOUNDMSG_FG_CYAN; /* was yellow but... */
          else if (y >= FL(0.125))                      /* -24..-6 dB: green */
            attr = CSOUNDMSG_FG_BOLD | CSOUNDMSG_FG_GREEN;
          else                                          /* -200..-24 dB: blue */
            attr = CSOUNDMSG_FG_BOLD | CSOUNDMSG_FG_BLUE;
        }
      }
      if (csound->e0dbfs > FL(3000.0))
        csoundMessageS(csound, attr, "%9.1f", x);
      else if (csound->e0dbfs < FL(3.0))
        csoundMessageS(csound, attr, "%9.5f", x);
      else if (csound->e0dbfs > FL(300.0))
       csoundMessageS(csound, attr, "%9.2f", x);
      else if (csound->e0dbfs > FL(30.0))
        csoundMessageS(csound, attr, "%9.3f", x);
      else
        csoundMessageS(csound, attr, "%9.4f", x);
    }
    else {                              /* dB values */
      cs_float y = x / csound->e0dbfs;     /* relative level */
      if (UNLIKELY(y < FL(1.0e-10))) {
        /* less than -200 dB: print zero */
        csound->Message(csound, "      0  ");
        return;
      }
      y = FL(20.0) * (cs_float) log10((cs_double) y);
      if (csound->oparms->msglevel & 0x40) {
        if (UNLIKELY(y >= FL(0.0)))                     /* >= 0 dB: red */
          attr = CSOUNDMSG_FG_BOLD | CSOUNDMSG_FG_RED;
        else if (csound->oparms->msglevel & 0x20) {
          if (y >= FL(-6.0))                            /* -6..0 dB: yellow */
            attr = CSOUNDMSG_FG_BOLD | CSOUNDMSG_FG_YELLOW;
          else if (y >= FL(-24.0))                      /* -24..-6 dB: green */
            attr = CSOUNDMSG_FG_BOLD | CSOUNDMSG_FG_GREEN;
          else                                          /* -200..-24 dB: blue */
            attr = CSOUNDMSG_FG_BOLD | CSOUNDMSG_FG_BLUE;
        }
      }
      csoundMessageS(csound, attr, "%+9.2f", y);
    }
}

void print_engine_parameters(CSOUND *csound);
void print_sndfile_version(CSOUND* csound);

int32_t start_engine(CSOUND *csound)
{
    OPARMS  *O = csound->oparms;
    if (O->odebug > 0)
      print_sndfile_version(csound);

    /* initialise search path cache */
    csoundGetSearchPathFromEnv(csound, "SNAPDIR");
    csoundGetSearchPathFromEnv(csound, "SFDIR;SSDIR;INCDIR");
    csoundGetSearchPathFromEnv(csound, "SFDIR");
    csoundGetSearchPathFromEnv(csound, "SADIR");
    csoundGetSearchPathFromEnv(csound, "SFDIR;SSDIR");

    m_chn_init_all(csound);     /* allocate MIDI channels */
    csoundInitDisplay(csound);           /* initialise graphics or character display*/

    /* Initialize unit test counters */
    if (csound->oparms->runUnitTests) {
        PERF_ATOMIC_SET(csound->total_assert_cnt, 0);
        PERF_ATOMIC_SET(csound->perferrcnt, 0);
    }

    dbfs_init(csound, csound->e0dbfs);
    csound->nspout = csound->ksmps * csound->nchnls;  /* alloc spin & spout */
    csound->nspin = csound->ksmps * csound->inchnls; /* JPff: in preparation */
    csound->spin  = (cs_float *) csound->Calloc(csound, csound->nspin*sizeof(cs_float));
    csound->spout_tmp = (cs_float *)
      csound->Calloc(csound,(csound->oparms->numThreads+1)*csound->nspout*sizeof(cs_float));
    csound->spout = (cs_float *) csound->Calloc(csound, csound->nspout*sizeof(cs_float));
    csound->auxspin = (cs_float *) csound->Calloc(csound, csound->nspin*sizeof(cs_float));
    /* memset(csound->maxamp, '\0', sizeof(cs_float)*MAXCHNLS); */
    /* memset(csound->smaxamp, '\0', sizeof(cs_float)*MAXCHNLS); */
    /* memset(csound->omaxamp, '\0', sizeof(cs_float)*MAXCHNLS); */

    /* initialise sense_events state */
    note_inits_reset(csound);
    csound->prvbt = csound->curbt = csound->nxtbt = 0.0;
    csound->curp2 = csound->nxtim = csound->timeOffs = csound->beatOffs = 0.0;
    ENGINE_CLOCK_SET(csound, icurTimeSamples, 0);
    if (O->Beatmode && O->cmdTempo > 0.0) {
      /* if performing from beats, set the initial tempo */
      csound->curBeat_inc = O->cmdTempo / (60.0 * (cs_double) csound->ekr);
      csound->ibeatTime = (int64_t)(csound->esr*60.0 / O->cmdTempo);
    }
    else {
      csound->curBeat_inc = 1.0 / (cs_double) csound->ekr;
      csound->ibeatTime = 1;
    }
    csound->cyclesRemaining = 0;
    STA(score_segment_polling) = 0;
    memset(&(csound->evt), 0, sizeof(EVTBLK));

    if(O->msglevel > 0)
      print_engine_parameters(csound);

    /* Enable musmon to handle external MIDI input, if it has been enabled.
       called before init() so that any file passed -F is the first on the
       list.
    */
    if (O->Midiin || O->FMidiin || O->RMidiin) {
      O->RTevents = 1;
      midi_open(csound);                 /*   alloc bufs & open files    */
    }

    if (O->Linein)
      linevent_open(csound);  /* if realtime input expected   */

    /* Instrument 0 and its UDOs may allocate instances before the realtime
       event thread starts, so their list locks must already be usable. */
#ifndef __EMSCRIPTEN__
    if (O->realtime &&
        UNLIKELY(realtime_engine_locks_init(csound) != CSOUND_SUCCESS)) {
#if !defined(MSVC) && !defined(HAVE_ATOMIC_BUILTIN)
      csound->ErrorMsg(csound, "%s", Str("Realtime mode requires atomic "
                                           "operations in this build\n"));
#else
      csound->ErrorMsg(csound, "%s", Str("Failed to initialise realtime "
                                           "engine locks\n"));
#endif
      return CSOUND_ERROR;
    }
#ifdef PARCS
    if (!O->realtime && O->numThreads > 1) {
      if (UNLIKELY(realtime_spin_lock_init(&csound->async_ref_spinlock) != OK)) {
        csound->ErrorMsg(csound, "%s",
                         Str("Failed to initialise parallel instance lock\n"));
        return CSOUND_ERROR;
      }
      if (UNLIKELY(realtime_spin_lock_init(&csound->instance_spinlock) != OK)) {
        realtime_spin_lock_destroy(&csound->async_ref_spinlock);
        csound->ErrorMsg(csound, "%s",
                         Str("Failed to initialise parallel inactive instance lock\n"));
        return CSOUND_ERROR;
      }
      if (UNLIKELY(realtime_spin_lock_init(&csound->rt_event_spinlock) != OK)) {
        realtime_spin_lock_destroy(&csound->instance_spinlock);
        realtime_spin_lock_destroy(&csound->async_ref_spinlock);
        csound->ErrorMsg(csound, "%s",
                         Str("Failed to initialise parallel event lock\n"));
        return CSOUND_ERROR;
      }
      csound->parcs_instance_lock = 1;
    }
#endif
#endif

    /* diskin2 may be used by instr 0 before the realtime queue is started. */
    if (O->realtime &&
        UNLIKELY(diskin2_async_setup(csound) != CSOUND_SUCCESS)) {
      csound->ErrorMsg(csound, "%s",
                       Str("Failed to initialise realtime diskin2 "
                           "synchronization\n"));
      return CSOUND_ERROR;
    }

    /* run instr 0 inits: those of every compilation so far, in order */
    if (UNLIKELY(init0_pending(csound) != 0))
      csoundDie(csound, Str("header init errors\n"));

    /* open MIDI output (moved here from argdecode) */
    if (O->Midioutname != NULL && O->Midioutname[0] == (char) '\0')
      O->Midioutname = NULL;
    if (O->FMidioutname != NULL && O->FMidioutname[0] == (char) '\0')
      O->FMidioutname = NULL;
    if (O->Midioutname != NULL || O->FMidioutname != NULL)
      midi_open_out(csound);

    csound->multichan = (csound->nchnls > 1 ? 1 : 0);
    STA(segamps) = O->msglevel & SEGAMPS;
    STA(sormsg)  = O->msglevel & SORMSG;

    // VL 01-05-2019
    // if --use-system-sr, this gets called earlier to override
    // the sampling rate. Otherwise it gets called here.
    if(!csound->io_initialised)
         initialise_io(csound);

    if (csound->scstr != NULL) corfile_flush(csound, csound->scstr);
    ++STA(sectno);
    if (O->msglevel > 0)
      csound->Message(csound, Str("SECTION %d:\n"), STA(sectno));
    /* apply score offset if non-zero */
    if (csound->csoundScoreOffsetSeconds_ > FL(0.0))
      csoundSetScoreOffsetSeconds(csound, csound->csoundScoreOffsetSeconds_);

    /* Startup modules and global init code can register opcodes after the
       first parse. Publish their definitions before realtime notes start. */
    if (UNLIKELY(add_opcode_defs(csound) != CSOUND_SUCCESS))
      return CSOUND_ERROR;

#ifndef __EMSCRIPTEN__
    if (csound->oparms->realtime && ATOMIC_GET(csound->event_insert_loop) == 0){
      /* Init-time compile opcodes re-enter this lock while merging state. */
      csound->init_pass_threadlock = csoundCreateMutex(1);
      if (UNLIKELY(csound->init_pass_threadlock == NULL)) {
        csound->ErrorMsg(csound, "%s", Str("Failed to initialise realtime "
                                             "init lock\n"));
        return CSOUND_ERROR;
      }
      csound->ErrorMsg(csound, "Initialising realtime allocation queue...\n");
      csound->alloc_queue = (ALLOC_DATA *)
        csound->Calloc(csound, sizeof(ALLOC_DATA)*MAX_ALLOC_QUEUE);
      if (UNLIKELY(csound->alloc_queue == NULL)) {
        csound->ErrorMsg(csound, "%s", Str("Failed to allocate realtime "
                                             "allocation queue\n"));
        csoundDestroyMutex(csound->init_pass_threadlock);
        csound->init_pass_threadlock = NULL;
        return CSOUND_MEMORY;
      }
      int32_t message_queue_result = realtime_message_queue_start(csound);
      if (message_queue_result != CSOUND_SUCCESS) {
        csoundDestroyMutex(csound->init_pass_threadlock);
        csound->init_pass_threadlock = NULL;
        csound->Free(csound, csound->alloc_queue);
        csound->alloc_queue = NULL;
        return message_queue_result;
      }
      ATOMIC_SET(csound->event_insert_loop, 1);
      csound->event_insert_thread =
        csound->CreateThread(event_insert_thread,
                             (void*)csound);
      if (UNLIKELY(csound->event_insert_thread == NULL)) {
        ATOMIC_SET(csound->event_insert_loop, 0);
        realtime_message_queue_stop(csound);
        csoundDestroyMutex(csound->init_pass_threadlock);
        csound->init_pass_threadlock = NULL;
        csound->Free(csound, csound->alloc_queue);
        csound->alloc_queue = NULL;
        csound->ErrorMsg(csound, "%s", Str("Failed to start realtime "
                                             "allocation queue thread\n"));
        return CSOUND_ERROR;
      }
      csound->ErrorMsg(csound, "Starting realtime mode queue: %p thread: %p\n",
                      csound->alloc_queue, csound->event_insert_thread );
    }
#endif

    /* since we are running in components, we exit here to playevents later */
    return 0;
}

static void deactivate_all_notes(CSOUND *csound)
{
    INSDS *ip = csound->actanchor.nxtact;

    while (ip != NULL) {
      INSDS *nxt = ip->nxtact;
      if(csound->GetDebug(csound))
      csound->Message(csound, "deativate: ip, nxt = %p , %p\n", ip, nxt);
      xturnoff_now(csound, ip);
      // should not be needed -- if (ip == nxt) break;
      ip = nxt;
    }
}

void rt_events_drop(CSOUND *csound, EVTNODE *events)
{
  EVTNODE *ep = events, *tail = NULL;

  while (ep != NULL) {
    if (ep->evt.strarg != NULL) {
      csound->Free(csound,ep->evt.strarg);
      ep->evt.strarg = NULL;
    }
    tail = ep;
    ep = ep->nxt;
  }
  if (events != NULL)
    csound_recycle_rt_event_list_with_tail(csound, events, tail);
}

static void delete_pending_rt_events(CSOUND *csound)
{
  EVTNODE *events;

  csound_rt_event_lock(csound);
  events = csound->OrcTrigEvts;
  csound->OrcTrigEvts = NULL;
  csound_rt_event_unlock(csound);
  rt_events_drop(csound, events);
}

void delete_selected_rt_events(CSOUND *csound, cs_float instr)
{
  EVTNODE *ep;
  EVTNODE *last = NULL;
  EVTNODE *removed = NULL;
  EVTNODE *removedTail = NULL;

  csound_rt_event_lock(csound);
  ep = csound->OrcTrigEvts;
  while (ep != NULL) {
    EVTNODE *nxt = ep->nxt;
    //printf("*** delete_selected_rt_events: instr = %f, p[1] = %f\n",
    //instr, ep->evt.p[1]);
    if (ep->evt.opcod=='i' &&
        (((int)(ep->evt.p[1]) == instr) || (ep->evt.p[1] == instr))) {
      //printf(" ** found\n");
      // Found an event to cancel
      if (last) last->nxt = nxt; else csound->OrcTrigEvts = nxt;
      if (removed == NULL)
        removedTail = ep;
      ep->nxt = removed;
      removed = ep;
    }
    else last = ep;
    ep = nxt;
  }
  csound_rt_event_unlock(csound);

  for (ep = removed; ep != NULL; ep = ep->nxt) {
    if (ep->evt.strarg != NULL) {
      csound->Free(csound,ep->evt.strarg);
      ep->evt.strarg = NULL;
    }
  }
  csound_recycle_rt_event_list_with_tail(csound, removed, removedTail);
}

#ifndef __EMSCRIPTEN__
static void stop_event_insert_thread(CSOUND *csound)
{
    if (csound->event_insert_thread != NULL) {
      alloc_queue_stop(csound);
      csound->JoinThread(csound->event_insert_thread);
      realtime_message_queue_stop(csound);
      /* Complete the context reset that csoundLongJmp deferred while this
         thread could still be traversing an init chain. */
      if (csound->engineStatus & CS_STATE_JMP) {
        csound->curip = NULL;
        csound->ids = NULL;
        csound->reinitflag = 0;
        csound->tieflag = 0;
        PERF_ATOMIC_ADD(csound->perferrcnt, csound->inerrcnt);
        csound->inerrcnt = 0;
      }
      csound->Free(csound, csound->alloc_queue);
      csound->alloc_queue = NULL;
      ATOMIC_SET(csound->alloc_queue_items, 0);
      csound->alloc_queue_active = 0;
      /* a jump can leave a request uncompleted: no turnoff waits for it */
      csound->alloc_queue_queued = 0;
      csound->alloc_queue_work_insno = 0;
      csound->score_turnoff_waiting = 0;
      ATOMIC_SET(csound->alloc_queue_midi, 0);
      csound->midi_event_pending = 0;
      csound->alloc_queue_wp = 0;
      csoundDestroyMutex(csound->init_pass_threadlock);
      csound->init_pass_threadlock = NULL;
      csound->event_insert_thread = 0;
    }
}
#endif

static inline void cs_beep(CSOUND *csound)
{
    csound->ErrorMsg(csound, Str("%c\tbeep!\n"), '\a');
}

void csound_close_audio(CSOUND *csound)
{
    /* This is intentionally idempotent. reset() closes audio before worker
       teardown; csound_cleanup() repeats the call as a fallback for callers
       that invoke cleanup directly. */
    if (!csound->enableHostImplementedAudioIO) {
      sf_close_in(csound);
      sf_close_out(csound);
    }
}

int32_t csound_cleanup(CSOUND *csound)
{
    void    *p;
    cs_float   *maxp;
    int32   *rngp;
    uint32_t n;

#if defined(CSOUND_WASI_REALTIME) && defined(CSOUND_WASI_BROWSER)
    /* The control worker can hold the init mutex or publish new instruments.
       Join it before cleanup closes the init queue or destroys either lock. */
    csoundRealtimeApiStopWasi(csound);
#endif

    csoundLockMutex(csound->API_lock);
    if (csound->QueryGlobalVariable(csound,"::UDPCOM")
        != NULL) csoundUDPServerClose(csound);



    while (csound->evtFuncChain != NULL) {
      p = (void*) csound->evtFuncChain;
      csound->evtFuncChain = ((EVT_CB_FUNC*) p)->nxt;
      csound->Free(csound,p);
    }

    /* check if we have already cleaned up */
    if (!(csound->engineStatus & CS_STATE_CLN)){
      csoundUnlockMutex(csound->API_lock);
      return 0;
    }
    /* will not clean up more than once */
    csound->engineStatus &= ~(CS_STATE_CLN);

    /* Close real-time audio before the rest of cleanup can leave a device
       queue to drain while the audio state is still intact. */
    if (!csound->enableHostImplementedAudioIO) {
      csound_close_audio(csound);
      if (UNLIKELY(!csound->oparms->sfwrite)) {
        if(csound->oparms->msglevel ||csoundGetDebug(csound) & DEBUG_RUNTIME)
         csound->MessageS(csound, CSOUNDMSG_INFO,
                          Str("no sound written to disk\n"));
      }
    }

    diskin2_async_prepare_shutdown(csound);
#ifndef __EMSCRIPTEN__
    stop_event_insert_thread(csound);
#endif

    /* The queue thread only publishes terminal init results. Once it has
       drained and stopped, this thread owns active-chain finalization. */
    instance_process_pending_turnoffs(csound);
    deactivate_all_notes(csound);
    instance_process_pending_turnoffs(csound);

    if (csound->engineState.instrtxtp &&
        csound->engineState.instrtxtp[0] &&
        csound->engineState.instrtxtp[0]->instance &&
        csound->engineState.instrtxtp[0]->instance->actflg)
      xturnoff_now(csound, csound->engineState.instrtxtp[0]->instance);
    diskin2_async_shutdown(csound);
    /* Unlinked deletes can wait non-blockingly for the final diskin2 borrow. */
    instance_process_pending_turnoffs(csound);
    /* Native opcode deinit can still use its last bound note. Finish it
       before freeing inactive instances and their locks. */
    opcode_dataspace_drain(csound);
    delete_pending_rt_events(csound);
    /* kept for a rewind that was never made */
    rt_events_drop(csound, csound->rewind_events);
    csound->rewind_events = NULL;

    while (csound->freeEvtNodes != NULL) {
      EVTNODE *node = csound->freeEvtNodes;
      csound->freeEvtNodes = node->nxt;
      if (node->evt.p != NULL && node->evt.p != node->pfields)
        csound->Free(csound, node->evt.p);
      csound->Free(csound, node);
    }

    free_inactive_instances(csound);
#ifdef PARCS
    dag_cleanup_active_snapshots(csound);
#endif
#ifndef __EMSCRIPTEN__
    realtime_engine_locks_destroy(csound);
#ifdef PARCS
    if (csound->parcs_instance_lock) {
      realtime_spin_lock_destroy(&csound->rt_event_spinlock);
      realtime_spin_lock_destroy(&csound->instance_spinlock);
      realtime_spin_lock_destroy(&csound->async_ref_spinlock);
      csound->parcs_instance_lock = 0;
    }
#endif
#endif
    corfile_rm(csound, &csound->scstr);
#ifdef USE_JIT
    jit_counts_print(csound);
#endif

    /* print stats only if musmon was actually run */
    /* NOT SURE HOW   ************************** */
    // if(csound->oparms->msglevel)
    if(!csound->info_message_request) {
      corfile_rm(csound, &csound->expanded_sco);
      for (n = 0; n < csound->nchnls; n++) {
        if (csound->smaxamp[n] > csound->omaxamp[n])
          csound->omaxamp[n] = csound->smaxamp[n];
        if (csound->maxamp[n] > csound->omaxamp[n])
          csound->omaxamp[n] = csound->maxamp[n];
        STA(orngcnt)[n] += (STA(srngcnt)[n] + csound->rngcnt[n]);
      }
      if(csound->oparms->msglevel > 0) {
        csound->MessageS(csound, CSOUNDMSG_INFO, Str("\t\t   overall amps:"));
        for (maxp = csound->omaxamp, n = csound->nchnls; n--; )
          print_maxamp(csound, *maxp++);
      }
      if (csound->oparms->outformat != AE_FLOAT) {
        // only print samples out of range if there were actually any
        size_t samples_out_of_range = 0;
        for (rngp = STA(orngcnt), n = csound->nchnls; n--; )
          samples_out_of_range += *rngp++;
        if (samples_out_of_range > 0) {
          csound->ErrorMsg(csound, Str("\n\t   overall samples out of range:"));
          for (rngp = STA(orngcnt), n = csound->nchnls; n--; ) {
            csound->ErrorMsg(csound, "%9d", *rngp++);
          }
        }
      }
      int32_t errors = PERF_ATOMIC_GET(csound->perferrcnt);
      if(errors > 0) {
        csound->ErrorMsg(csound, Str("\n%d errors in performance\n"),
                         errors);
      } else  csound->MessageS(csound, CSOUNDMSG_INFO, "\n");
      
      /* Print unit test report if enabled */
      if (csound->oparms->runUnitTests) {
        int32_t assertions = PERF_ATOMIC_GET(csound->total_assert_cnt);
        int32_t passed = assertions - errors;
        csound->ErrorMsg(csound, "\n");
        csound->ErrorMsg(csound, "=====================================\n");
        csound->ErrorMsg(csound, Str("         UNIT TEST REPORT            \n"));
        csound->ErrorMsg(csound, "=====================================\n");
        csound->ErrorMsg(csound, Str("  Total assertions: %d\n"), assertions);
        csound->ErrorMsg(csound, Str("  Passed: %d\n"), passed);
        csound->ErrorMsg(csound, Str("  Failed: %d\n"), errors);
        csound->ErrorMsg(csound, "\n");
        if (errors == 0) {
          csound->ErrorMsg(csound, Str("  Result: ✓ ALL TESTS PASSED\n"));
        } else {
          csound->ErrorMsg(csound, Str("  Result: ✗ TESTS FAILED\n"));
        }
        csound->ErrorMsg(csound, "=====================================\n");
      }
      print_benchmark_info(csound, Str("end of performance"));
      if (csound->print_version) print_csound_version(csound);
    }
    /* close line input (-L) */
    linevent_close(csound);
    /* close MIDI input */
    midi_close(csound);

    /* Audio was closed at the start of cleanup while its final samples were
       still available to the real-time backend. */
    /* close any remote_cleanup.c sockets */
    if (csound->remoteGlobals) remote_cleanup(csound);
    if (UNLIKELY(csound->oparms->ringbell))
      cs_beep(csound);

    csoundUnlockMutex(csound->API_lock);
    return csoundDeinitDisplay(csound);    /* hold or terminate the display output     */
}

/* make list to turn on instrs for indef */
/* perf called from i0 for execution in playevents */

int32_t turnon(CSOUND *csound, TURNON *p)
{
  EVTBLK  evt;
  int32_t insno;
  cs_float pfields[3]  = {0};
  memset(&evt, 0, sizeof(EVTBLK));
  evt.p = (cs_float *) pfields;
  evt.strarg = NULL; evt.scnt = 0;
  evt.opcod = 'i';
  evt.pcnt = 3;

  if (IsStringCode(*p->insno)) {
    char *ss = csoundGetArgString(csound,*p->insno);
    insno = csound->StringArg2Insno(csound,ss,1);
    if (insno == NOT_AN_INSTRUMENT)
      return NOTOK;
  } else insno = *p->insno;

    // VL prevent i-time infinite loop
  if(*p->insno == p->h.insdshead->insno &&
     *p->itime == 0)
    return csound->InitError(csound, Str("cannot turnon self with zero delay\n"));

  evt.p[0] = (cs_float) insno;
  evt.p[1] = *p->itime;
  evt.p[2] = FL(-1.0);
  return insert_event_at_sample(csound, &evt, pfields, engine_time_samples(csound));
}

/* make list to turn on instrs for indef */
/* perf called from i0 for execution in playevents */

int32_t turnon_S(CSOUND *csound, TURNON *p)
{
  EVTBLK  evt;
  int32_t     insno;
  cs_float pfields[3]  = {0};
  memset(&evt, 0, sizeof(EVTBLK));
  evt.strarg = NULL; evt.scnt = 0;
  evt.opcod = 'i';
  evt.p = (cs_float *) pfields;
  evt.pcnt = 3;
  insno = csound->StringArg2Insno(csound, ((STRINGDAT *)p->insno)->data, 1);
  if (UNLIKELY(insno == NOT_AN_INSTRUMENT))
    return NOTOK;

  // VL prevent i-time infinite loop
  if(*p->insno == p->h.insdshead->insno &&
     *p->itime == 0)
    return csound->InitError(csound, Str("cannot turnon self with zero delay\n"));

  evt.p[0] = (cs_float) insno;
  evt.p[1] = *p->itime;
  evt.p[2] = FL(-1.0);
  return insert_event_at_sample(csound, &evt, pfields, engine_time_samples(csound));
}

/* Print current amplitude values, and update section amps. A negative
   score_evt updates the totals without printing a segment. */

static void print_amp_values(CSOUND *csound, int32_t score_evt)
{
  CSOUND        *p = csound;
  cs_float         *maxp, *smaxp;
  uint32        *maxps, *smaxps;
  int32         *rngp, *srngp;
  int32_t           n;

  if (UNLIKELY(score_evt >= 0 &&
               (STA(segamps) || (p->rngflg && STA(sormsg))))) {
    if (score_evt > 0)
      p->Message(p, "B%7.3f ..%7.3f T%7.3f TT%7.3f M:",
                 p->prvbt - p->beatOffs,  p->curbt - p->beatOffs,
                 p->curp2 - p->timeOffs,  p->curp2);
    else
      p->Message(p, "\t   T%7.3f TT%7.3f M:",
                 p->curp2 - p->timeOffs,  p->curp2);

    for (n = p->nchnls, maxp = p->maxamp; n--; )
      print_maxamp(p, *maxp++);               /* IV - Jul 9 2002 */
    p->Message(p, "\n");
    if (UNLIKELY(p->rngflg)) {
      p->Message(p, Str("\t number of samples out of range:"));
      for (n = p->nchnls, rngp = p->rngcnt; n--; )
        p->Message(p, "%9d", *rngp++);
      p->Message(p, "\n");
    }
  }
  if (p->rngflg) {
    p->rngflg = 0;
    STA(srngflg)++;
  }
  /* Avoid pointer-underflow by starting at base and post-incrementing */
  maxp = p->maxamp;
  smaxp = p->smaxamp;
  maxps = p->maxpos;
  smaxps = p->smaxpos;
  rngp = p->rngcnt;
  srngp = STA(srngcnt);
  for (n = p->nchnls; n--; ) {
    if (*maxp > *smaxp) {
      *smaxp = *maxp;
      *smaxps = *maxps;
    }
    *maxp = FL(0.0);
    *maxps = 0;
    *srngp += *rngp;
    srngp++;
    *rngp = 0;
    rngp++;
    maxp++;
    smaxp++;
    maxps++;
    smaxps++;
  }
}

/* Update overall amplitudes from section values, */
/* and optionally print message (1: section end, 2: lplay end). */

static void section_amps(CSOUND *csound, int32_t enable_msgs)
{
  CSOUND        *p = csound;
  cs_float         *maxp, *smaxp;
  uint32        *maxps, *smaxps;
  int32         *rngp, *srngp;
  int32_t           n;

  if (enable_msgs) {
    if (enable_msgs == 1)
      p->Message(p, Str("end of section %d\t sect peak amps:"), STA(sectno));
    else if (enable_msgs == 2)
      p->Message(p, Str("end of lplay event list\t      peak amps:"));
    for (n = p->nchnls, maxp = p->smaxamp; n--; )
      print_maxamp(p, *maxp++);               /* IV - Jul 9 2002 */
    p->Message(p, "\n");
    if (UNLIKELY(STA(srngflg))) {
      p->Message(p, Str("\t number of samples out of range:"));
      for (n = p->nchnls, srngp = STA(srngcnt); n--; )
        p->Message(p, "%9d", *srngp++);
      p->Message(p, "\n");
    }
  }
  STA(srngflg) = 0;
  /* Avoid pointer-underflow by starting at base and post-incrementing */
  smaxp = p->smaxamp;
  maxp = p->omaxamp;
  smaxps = p->smaxpos;
  maxps = p->omaxpos;
  srngp = STA(srngcnt);
  rngp = STA(orngcnt);
  for (n = p->nchnls; n--; ) {
    if (UNLIKELY(*smaxp > *maxp)) {
      *maxp = *smaxp;                 /* keep ovrl maxamps */
      *maxps = *smaxps;               /* And where */
    }
    *smaxp = FL(0.0);
    *smaxps = 0;
    *rngp += *srngp;                  /*   and orng counts */
    *srngp = 0;
    smaxp++;
    maxp++;
    smaxps++;
    maxps++;
    srngp++;
    rngp++;
  }
}

/* turn off an indef copy of instr insno, whose p1 is p1 */
static void indef_off(CSOUND *csound, int32_t insno, cs_float p1)
{
  INSDS *ip;

  if (LIKELY((ip = (csound->engineState.instrtxtp[insno])->instance) != NULL)) {
    do {
      if (ip->insno == insno          /* if find the insno */
          && ip->actflg               /*      active       */
          && ip->offtim < 0.0         /*  but indef, VL: currently this condition
                                          cannot be removed, as it breaks turning
                                          off extratime instances */
          && ip->p1.value == p1) {
        if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME))
          csound->Message(csound, "turning off inf copy of instr %d\n",
                          insno);
        xturnoff(csound, ip);
        return;                       /*      turn it off  */
      }
    } while ((ip = ip->nxtinstance) != NULL);
  }
  csound->Message(csound,
                  Str("could not find playing instr %f\n"),
                  p1);
}



static CS_NOINLINE void print_score_error(CSOUND *p, int32_t rtEvt,
                                        const char *fmt, ...)
{
  va_list args;

  if (rtEvt)
    p->Message(p, "\t\t   T%7.3f", p->curp2 - p->timeOffs);
  else
    p->Message(p, "\t  B%7.3f", p->curbt - p->beatOffs);
  va_start(args, fmt);
  p->ErrMsgV(p, NULL, fmt, args);
  va_end(args);
  PERF_ATOMIC_ADD(p->perferrcnt, 1);
}

static const char *realtime_event_error_reason(int32_t status)
{
  switch (status) {
  case CSOUND_ERROR:
    return Str("realtime allocation queue is full");
  case CSOUND_MEMORY:
    return Str("out of memory while copying realtime event");
  default:
    return NULL;
  }
}

static int32_t process_score_event(CSOUND *csound, EVTBLK *evt, int32_t rtEvt)
{
  EVTBLK  *saved_currevent;
  int32_t     insno, rfd, n;

  saved_currevent = csound->currevent;
  csound->currevent = evt;
  switch (evt->opcod) {                       /* scorevt or Linevt:     */
  case 'e':           /* quit realtime */
    if (csound->oparms->realtime)
      alloc_queue_stop(csound);
    /* fall through */
  case 'l':
  case 's':
    while (csound->frstoff != NULL) {
      INSDS *nxt = csound->frstoff->nxtoff;
      xturnoff_now(csound, csound->frstoff);
      csound->frstoff = nxt;
    }
    csound->currevent = saved_currevent;
    return (evt->opcod == 'l' ? 3 : (evt->opcod == 's' ? 1 : 2));
  case 'q':
    if (IsStringCode(evt->p[1]) && evt->strarg) {    /* IV - Oct 31 2002 */
      cs_float n = named_instr_find(csound, evt->strarg);
      if (UNLIKELY((insno = named_insno(csound, n)) == 0)) {
        print_score_error(csound, rtEvt,
                        Str(" - note deleted. instr %s undefined\n"),
                        evt->strarg);
        break;
      }
      evt->p[1] = n;
      csound->ErrorMsg(csound, Str("Setting instrument %s %s\n"),
                      evt->strarg, (evt->p[3] == 0 ? Str("off") : Str("on")));
      csound->engineState.instrtxtp[insno]->muted = (int16) evt->p[3];
    }
    else {                                        /* IV - Oct 31 2002 */
      insno = abs((int32_t) evt->p[1]);
      if (UNLIKELY((unsigned int) insno >
                   (uint32_t) csound->engineState.maxinsno ||
                   csound->engineState.instrtxtp[insno] == NULL)) {
        print_score_error(csound, rtEvt,
                        Str(" - note deleted. instr %d(%d) undefined\n"),
                        insno, csound->engineState.maxinsno);
        break;
      }
      csound->ErrorMsg(csound, Str("Setting instrument %d %s\n"),
                      insno, (evt->p[3] == 0 ? Str("off") : (Str("on"))));
      csound->engineState.instrtxtp[insno]->muted = (int16) evt->p[3];
    }
    break;
  case 'i':
  case 'd':
    if (IsStringCode(evt->p[1]) && evt->strarg) {    /* IV - Oct 31 2002 */
      cs_float n = named_instr_find(csound, evt->strarg);
      if (UNLIKELY((insno = named_insno(csound, n)) == 0)) {
        print_score_error(csound, rtEvt,
                        Str(" - note deleted. instr %s undefined\n"),
                        evt->strarg);
        break;
      }
      evt->p[1] = n;
      if (n < FL(0.0) || evt->opcod == 'd') evt->p[1] = -insno;
      if ((rfd = getRemoteInsRfd(csound, insno))) {
        /* RM: if this note labeled as remote_cleanup */
        if (rfd == GLOBAL_REMOT)
          insGlobevt(csound, evt);  /* RM: do a global send and allow local */
        else {
          insSendevt(csound, evt, rfd);/* RM: or send to single remote_cleanup Csound */
          break;                       /* RM: and quit */
        }
      }
      evt->p[1] = n;
      if (n < FL(0.0) || evt->opcod == 'd') {  /* a turnoff, as below */
        indef_off(csound, insno, FABS(n));
        break;
      }
      if (csound->oparms->Beatmode && !rtEvt && evt->p3orig > FL(0.0))
        evt->p[3] = evt->p3orig * (cs_float) csound->ibeatTime/csound->esr;
      /* else alloc, init, activate */
      if (UNLIKELY((n = insert_event(csound, insno, evt)))) {
        /* Use a consistent INIT ERROR prefix so frontends can parse it */
        if (n < 0) {
          const char *reason = realtime_event_error_reason(n);
          if (reason != NULL)
            print_score_error(csound, rtEvt,
                              Str("\nINIT ERROR in instr %d (%s): note "
                                  "deleted (%s)\n"),
                              insno, evt->strarg, reason);
          else
            print_score_error(csound, rtEvt,
                              Str("\nINIT ERROR in instr %d (%s): note "
                                  "deleted (realtime event failed with status %d)\n"),
                              insno, evt->strarg, n);
        }
        else
          print_score_error(csound, rtEvt,
                            Str("\nINIT ERROR in instr %d (%s): note "
                                "deleted (%d init errors)\n"),
                            insno, evt->strarg, n);
      }
    }
    else {                                        /* IV - Oct 31 2002 */
      insno = abs((int32_t) evt->p[1]);
      if (UNLIKELY((unsigned int) insno >
                   (unsigned int)csound->engineState.maxinsno ||
                   csound->engineState.instrtxtp[insno] == NULL)) {
        print_score_error(csound, rtEvt,
                        Str(" - note deleted. instr %d(%d) undefined\n"),
                        insno, csound->engineState.maxinsno);
        break;
      }
      if ((rfd = getRemoteInsRfd(csound, insno))) {
        /* RM: if this note labeled as remote_cleanup  */
        if (rfd == GLOBAL_REMOT)
          insGlobevt(csound, evt);    /* RM: do a global send and allow local */
        else {
          insSendevt(csound, evt, rfd);/* RM: or send to single remote_cleanup Csound */
          break;                      /* RM: and quit              */
        }
      }
      if (evt->p[1] < FL(0.0) || evt->opcod == 'd') /* if p1 neg, or d, */
        indef_off(csound, insno, FABS(evt->p[1])); /* turnoff any infin cpy */
      else {
        if (csound->oparms->Beatmode && !rtEvt && evt->p3orig > FL(0.0))
          evt->p[3] = evt->p3orig * (cs_float) csound->ibeatTime/csound->esr;
        if (UNLIKELY((n = insert_event(csound, insno, evt)))) {
          /* Use a consistent INIT ERROR prefix so frontends can parse it */
          if (n < 0) {
            const char *reason = realtime_event_error_reason(n);
            if (reason != NULL)
              print_score_error(csound, rtEvt,
                                Str("\nINIT ERROR in instr %d: note deleted "
                                    "(%s)\n"),
                                insno, reason);
            else
              print_score_error(csound, rtEvt,
                                Str("\nINIT ERROR in instr %d: note deleted "
                                    "(realtime event failed with status %d)\n"),
                                insno, n);
          }
          else
            print_score_error(csound, rtEvt,
                              Str("\nINIT ERROR in instr %d: note deleted "
                                  "(%d init errors)\n"),
                              insno, n);
        }
      }
    }
    break;
  case 'f':                   /* f event: */
    {
      FUNC  *dummyftp;
      csoundFTCreate(csound, &dummyftp, evt, 0); /* construct locally */
      if (getRemoteInsRfdCount(csound))
        insGlobevt(csound, evt); /* RM: & optionally send to all remote_cleanups      */
    }
    break;
  case 'a':
    {
      int64_t kCnt;
      kCnt = (int64_t) ((cs_double) csound->ekr * (cs_double) evt->p[3] + 0.5);
      if (kCnt > csound->advanceCnt) {
        csound->advanceCnt = kCnt;
        csound->ErrorMsg(csound,
                        Str("time advanced %5.3f beats by score request\n"),
                         kCnt*csound->onedkr);
      }
    }
    break;
  }
  csound->currevent = saved_currevent;
  return 0;
}

/* RM: this now broken out for access from process_rt_event & sense_events -- bv  */
static int32_t process_midi_event(CSOUND *csound, MEVENT *mep, MCHNBLK *chn,
                                  int32_t retry_full)
{
  int32_t n, insno = chn->insno;
  if (mep->type == NOTEON_TYPE && mep->dat2) {      /* midi note ON: */
    if (UNLIKELY((n = insert_midi_event(csound, insno, chn, mep)))) {
      /* Another producer may have filled the queue after the capacity check.
         Keep the parsed host event and retry before reading any more bytes. */
      if (n == CSOUND_ERROR && csound->oparms->realtime && retry_full)
        return n;
      /* alloc,init,activ */
      char *name = csound->engineState.instrtxtp[insno]->insname;
      csound->ErrorMsg(csound,
                      Str("\t\t   T%7.3f - note deleted. "), csound->curp2);
      if (n < 0) {
        const char *reason = realtime_event_error_reason(n);
        if (reason != NULL) {
          if (name)
            csound->ErrorMsg(csound,
                             Str("\nINIT ERROR in instr %s: note deleted "
                                 "(%s)\n"),
                             name, reason);
          else
            csound->ErrorMsg(csound,
                             Str("\nINIT ERROR in instr %d: note deleted "
                                 "(%s)\n"),
                             insno, reason);
        }
        else {
          if (name)
            csound->ErrorMsg(csound,
                             Str("\nINIT ERROR in instr %s: note deleted "
                                 "(realtime event failed with status %d)\n"),
                             name, n);
          else
            csound->ErrorMsg(csound,
                             Str("\nINIT ERROR in instr %d: note deleted "
                                 "(realtime event failed with status %d)\n"),
                             insno, n);
        }
      }
      else {
        if (name)
          csound->ErrorMsg(csound, Str("\nINIT ERROR in instr %s: note deleted (%d init errors)\n"),
                          name, n);
        else
          csound->ErrorMsg(csound, Str("\nINIT ERROR in instr %d: note deleted (%d init errors)\n"),
                          insno, n);
      }
      PERF_ATOMIC_ADD(csound->perferrcnt, 1);
    }
  }
  else {                                          /* else midi note OFF:    */

    INSDS *ip = chn->kinsptr[mep->dat1];
    if (ip == NULL)                               /*  if already off, done  */
      csound->Mxtroffs++;
    else if (chn->sustaining) {                   /*  if sustain pedal on   */
      while (ip != NULL && ip->m_sust)
        ip = ip->nxtolap;
      if (ip != NULL) {
        ip->m_sust = 1;                           /*    let the note ring   */
        chn->ksuscnt++;
      } else csound->Mxtroffs++;
    }
    else xturnoff(csound, ip);                    /*  else some kind of off */
  }
  return 0;
}

static int32_t process_rt_score_event(CSOUND *csound, EVTNODE *e)
{
  EVTBLK *evt = &e->evt;
  int32_t retval;

  if (csound->curp2 * csound->esr < (cs_double)engine_time_samples(csound)) {
    csound->curp2 = (cs_double)engine_time_samples(csound)/csound->esr;
    print_amp_values(csound, 0);
  }
  retval = process_score_event(csound, evt, 1);
  if (evt->strarg != NULL) {
    csound->Free(csound, evt->strarg);
    evt->strarg = NULL;
  }
  recycle_rt_event(csound, e);
  return retval;
}

static int32_t process_rt_event(CSOUND *csound, int32_t sensType)
{
  int32_t retval = 0, rfd;

  if (sensType == 3) {
    m_chanmsg(csound, csound->midiGlobals->Midevtblk);
    return 0;
  }
  if (csound->curp2 * csound->esr < (cs_double)engine_time_samples(csound)) {
    csound->curp2 = (cs_double)engine_time_samples(csound)/csound->esr;
    print_amp_values(csound, 0);
  }
  if (sensType == 2) {                           /* Midievent:    */
    MEVENT *mep;
    MCHNBLK *chn;
    /* realtime or Midifile  */
    mep = csound->midiGlobals->Midevtblk;
    chn = csound->m_chnbp[mep->chan];
    if ((rfd = getRemoteChnRfd(csound, mep->chan+1))) { /* RM: USE CHAN + 1 */
      if (rfd == GLOBAL_REMOT)
        MIDIGlobevt(csound, mep);
      else MIDIsendevt(csound, mep, rfd);
      return 0;
    }
    else  /* RM: this part is broken out  -- bv  */
      retval = process_midi_event(csound, mep, chn, 1);
  }
  return retval;
}

#define RNDINT64(x) ((int64_t) ((cs_double) (x) + ((cs_double) (x) < 0.0 ? -0.5 : 0.5)))

/* sense events for one k-period            */
/* return value is one of the following:    */
/*   0: continue performance                */
/*   1: terminate (e.g. end of MIDI file)   */
/*   2: normal end of score                 */
int32_t sense_events(CSOUND *csound)
{
  EVTBLK  *e;
  OPARMS  *O = csound->oparms;
  int32_t     retval =  0, sensType;
  int32_t     conn, *sinp;
  int32_t     waiting_for_realtime_work = 0;

  /* Forward any fatal init-thread jump to this performance call. */
  init_thread_jump_make(csound);

  csdebug_data_t *data = (csdebug_data_t *) csound->csdebug_data;
  if (UNLIKELY(data && data->status == CSDEBUG_STATUS_STOPPED)) {
    return 0; /* don't process events if we're in debug mode and stopped */
  }
  /* no note's init runs here now: what a jump out of one left is gone */
  note_inits_reset(csound);
  /* Rewinds an item of the realtime init thread asked for, once it is
     done: one rewind serves them. As with turnoffs, it takes a period in
     which this thread gets the allocation lock at the first try: the init
     thread links notes in under it. */
  if (UNLIKELY(ATOMIC_GET(csound->score_rewind_request) !=
               ATOMIC_GET(csound->score_rewind_served))) {
    RT_SPIN_TRYLOCK
    if (ATOMIC_GET(csound->score_rewind_request) !=
        ATOMIC_GET(csound->score_rewind_served))     /* not served since */
      csoundRewindScore(csound);
    RT_SPIN_UNLOCK
  }
  /* Clear realtime MIDI flags once per control cycle. sens_midi() may return
     for each note message, so clearing there loses flags from earlier bytes. */
  csound->midi_clock_pulse = 0;
  csound->midi_start = 0;
  csound->midi_continue = 0;
  csound->midi_stop = 0;
  csound->midiGlobals->devbytes = 0;  /* the device may give more again */
  if (UNLIKELY(csound->MTrkend && O->termifend)) {   /* end of MIDI file:  */
    deactivate_all_notes(csound);
    csound->ErrorMsg(csound, Str("terminating.\n"));
    return 1;                         /* abort with perf incomplete */
  }
  /* The performance thread owns active-chain removal. The handoff uses a
     non-blocking allocation-lock attempt and retries next cycle if busy. */
  instance_process_pending_turnoffs(csound);
  /* if turnoffs pending, remove any expired instrs */
  RT_SPIN_TRYLOCK
  if (UNLIKELY(csound->frstoff != NULL)) {
    cs_double  tval;
    /* the following comparisons must match those in schedofftim() */
    if (O->Beatmode) {
      tval = csound->curBeat + (0.505 * csound->curBeat_inc);
      if (csound->frstoff->offbet <= tval) beat_expire(csound, tval);
    }
    else {
      tval = ((cs_double)engine_time_samples(csound) + csound->ksmps * 0.505)/csound->esr;
      if (csound->frstoff->offtim <= tval)
        time_expire(csound, tval);
    }
  }
  RT_SPIN_UNLOCK

  e = &(csound->evt);
  if (--(csound->cyclesRemaining) <= 0) { /* if done performing score segment: */
    if (!csound->cyclesRemaining) {
      csound->prvbt = csound->curbt;      /* update beats and times */
      csound->curbt = csound->nxtbt;
      csound->curp2 = csound->nxtim;
      print_amp_values(csound, STA(score_segment_polling) ? -1 : 1);
    }
    else                                  /* this should only happen at */
      csound->cyclesRemaining = 0;        /* beginning of performance   */
    STA(score_segment_polling) = 0;
  }

 retest:
  /* in daemon mode, we will ignore the end of
     the score, but allow for a realtime event
     to stop Csound */
    while (csound->cyclesRemaining <= 0 &&
           (e->opcod != 'e' || !csound->oparms->daemon)){
      /* read each score event:     */
    if (e->opcod != '\0') {
      /* if there is a pending score event, handle it now */
      switch (e->opcod) {
      case 'e':                     /* end of score, */
      case 'l':                     /* lplay list,   */
      case 's':                     /* or section:   */
        /* Realtime score events are inserted on the allocation thread. Keep
           performance alive while an insertion is queued or in progress so
           the score cannot end before the new instance publishes its
           off-time. */
        if (O->realtime && (alloc_queue_has_pending(csound) ||
                            ATOMIC_GET(csound->score_rewind_request) !=
                            ATOMIC_GET(csound->score_rewind_served)))
          goto wait_realtime;
        if (csound->frstoff != NULL) {    /* if still have notes
                                             with finite length, wait
                                             until all are turned off */
          waiting_for_realtime_work = 1;
          RT_SPIN_TRYLOCK
          csound->nxtim = csound->frstoff->offtim;
          csound->nxtbt = csound->frstoff->offbet;
          RT_SPIN_UNLOCK
          break;
        }
        /* end of: 1: section, 2: score, 3: lplay list */
        retval = (e->opcod == 'l' ? 3 : (e->opcod == 's' ? 1 : 2));
        goto scode;
      default:                            /* q, i, d, f, a:           */
        /* A realtime turnoff is read under the allocation lock, as a line
           event's is: it waits for a note it turns off, and the score
           after it waits with it; a busy lock waits a k-cycle too. */
        if (O->realtime && is_turnoff(e)) {
          int32_t waits = 1;
          RT_SPIN_TRYLOCK
          waits = turnoff_waits(csound, e, &csound->score_turnoff_waiting,
                                &csound->score_turnoff_ticket);
          if (!waits)
            process_score_event(csound, e, 0);
          RT_SPIN_UNLOCK
          if (waits)
            goto wait_realtime;
          e->opcod = '\0';
          continue;
        }
        process_score_event(csound, e, 0);/*   handle event now       */
        e->opcod = '\0';                  /*   and get next one       */
        continue;
      wait_realtime:
        waiting_for_realtime_work = 1;
        /* Polling the init worker does not end a score segment. */
        STA(score_segment_polling) = 1;
        csound->nxtim =
          (engine_time_samples(csound) + csound->ksmps) / csound->esr;
        csound->nxtbt = csound->curBeat + csound->curBeat_inc;
        break;
      }
    }
    else {
      /* else read next score event */
        csound->score_turnoff_waiting = 0;  /* a new event, no ticket */
        if (!(rdscor(csound, e))){
          /* or rd nxt evt from scstr */
          e->opcod = 'e';
        }
      csound->currevent = e;

      switch (e->opcod) {
      case 'w':
        if (!O->Beatmode)                   /* Not beatmode: read 'w' */
          set_tempo(csound, (cs_double)e->p2orig); /* to init the tempo   */
        continue;                           /*   for this section     */
      case 'q':
      case 'i':
      case 'd':
      case 'f':
      case 'a':
        csound->nxtim = (cs_double) e->p[2] + csound->timeOffs;
        csound->nxtbt = (cs_double) e->p2orig + csound->beatOffs;
        if (e->opcod=='i'||e->opcod=='d')
          if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME))
            csound->ErrorMsg(csound, "new event: %16.13lf %16.13lf\n",
                            csound->nxtim, csound->nxtbt);
        break;
      case 'e':
      case 'l':
      case 's':
        continue;
      default:
        csound->ErrorMsg(csound,
                        Str("error in score.  illegal opcode %c (ASCII %d)\n"),
                        e->opcod, e->opcod);
        PERF_ATOMIC_ADD(csound->perferrcnt, 1);
        continue;
      }
    }
    /* calculate the number of k-periods remaining until next event */
    if (!O->sampleAccurate) {
      if (O->Beatmode)
        csound->cyclesRemaining =
          RNDINT64((csound->nxtbt - csound->curBeat) / csound->curBeat_inc);
      else {
        csound->cyclesRemaining =
          RNDINT64((csound->nxtim*csound->esr - engine_time_samples(csound))/csound->ksmps);
        csound->nxtim =
          (csound->cyclesRemaining*csound->ksmps+engine_time_samples(csound))/csound->esr;
      }
    }
    else {
      /* VL 30-11-2012
         new code for sample-accurate timing needs to truncate cyclesRemaining
      */
      if (O->Beatmode)
        csound->cyclesRemaining = (int64_t)
          ((csound->nxtbt - csound->curBeat) / csound->curBeat_inc);
      else {
        csound->cyclesRemaining = (int64_t)
          FLOOR((csound->nxtim*csound->esr -
                 engine_time_samples(csound)+csound->onedsr*0.5) / csound->ksmps);
        csound->nxtim =
          (csound->cyclesRemaining*csound->ksmps+engine_time_samples(csound))/csound->esr;
      }
    }
    /* A note initialised asynchronously in realtime mode can become active
       after the score reaches its end event. If its off-time is exactly the
       current sample, rounding produces zero cycles and retest would spin
       inside sense_events(), never reaching the note-expiration check at the
       top of the next control cycle. */
    if (waiting_for_realtime_work && csound->cyclesRemaining <= 0) {
      csound->cyclesRemaining = 1;
      STA(score_segment_polling) = 1;
    }
  }

  /* handle any real time events now: */
  /* FIXME: the initialisation pass of real time */
  /*   events is not sorted by instrument number */
  /*   (although it never was sorted anyway...)  */
  if (UNLIKELY(O->RTevents || getRemoteSocksIn(csound))) {
    int32_t nrecvd;
    /* run all registered callback functions */
    EVT_CB_FUNC *fp = (EVT_CB_FUNC*) LOAD_LINK(csound->evtFuncChain);
    if (fp != NULL && !csound->advanceCnt) {
      do {
        fp->func(csound, fp->userData);
        fp = (EVT_CB_FUNC*) LOAD_LINK(fp->nxt);
      } while (fp != NULL);
    }

    /* check for pending real time events */
    /* Do not inherit a section end (retval 1/2/3) from an earlier score read
       in this same call: the loop below only assigns retval when a due
       realtime event is actually dispatched. */
    retval = 0;
    {
      EVTNODE *event;
      int32_t locked = 0;
      int32_t ready = 1;
#if CSOUND_SPINLOCK_AVAILABLE
      if (csound->realtime_locks_initialized) {
        ready = csoundSpinTryLock(&csound->alloc_spinlock) == CSOUND_SUCCESS;
        locked = ready;
      }
#endif
      /* A merge may replace or resize the instrument table. Leave due events
         queued if publication is busy; never wait for it on the audio thread. */
      if (ready) {
        while ((event = rt_event_take_due(csound)) != NULL) {
          if ((retval = process_rt_score_event(csound, event)) != 0) break;
        }
      }
      if (locked) csoundSpinUnLock(&csound->alloc_spinlock);
      if (retval != 0) goto scode;
    }
    /* RM */
    if ((sinp = getRemoteSocksIn(csound))) {
      while ((conn = *sinp++)) {
        while ((nrecvd = SVrecv(csound, conn,
                                (void*)&(csound->SVrecvbuf),
                                sizeof(REMOT_BUF) )) > 0) {
          int32_t lentot = 0;
          do {
            REMOT_BUF *bp = (REMOT_BUF*)((char*)(&(csound->SVrecvbuf))+lentot);

            if (bp->type == SCOR_EVT) {
              EVTBLK *evt = (EVTBLK*)bp->data;
              evt->p[2] = (cs_double)engine_time_samples(csound)/csound->esr;
              if ((retval = process_score_event(csound, evt, 1)) != 0) {
                e->opcod = evt->opcod;        /* pass any s, e, or l */

                goto scode;
              }
            }
            else if (bp->type == MIDI_EVT) {
              MEVENT *mep = (MEVENT *)bp->data;
              MCHNBLK *chn = csound->m_chnbp[mep->chan];
              process_midi_event(csound, mep, chn, 0);
            }
            else if (bp->type == MIDI_MSG) {
              MEVENT *mep = (MEVENT *)bp->data;
              if (UNLIKELY(mep->type == 0xFF && mep->dat1 == 0x2F)) {
                csound->MTrkend = 1;                     /* catch a Trkend    */
                csound->ErrorMsg(csound, "SERVER%c: ", remoteID(csound));
                csound->ErrorMsg(csound, "caught a Trkend\n");
                return 2;  /* end of performance */
              }
              else m_chanmsg(csound, mep);               /* or a chan msg     */
            }
            lentot+=bp->len;
          } while (lentot < nrecvd);
        }
      }
    }

    /* File time advances even when ordered MIDI dispatch must wait for init. */
    if (O->FMidiin)
      csoundMIDIFileAdvance(csound);
    /* MIDI note messages */
    if (O->Midiin || O->FMidiin) {
      while (!O->realtime || alloc_queue_midi_ready(csound, 0)) {
        MEVENT *mep;
        sensType = csound->midi_event_pending ? csound->midi_event_pending :
                                               sens_midi(csound);
        if (sensType == 0)
          break;
        mep = csound->midiGlobals->Midevtblk;
        /* Consecutive note-ons may queue together. Keep the first note-off or
           controller here until all earlier note-ons have finished init.
           Holding it also delays later transport bytes and preserves parser state. */
        if (O->realtime &&
            (sensType == 3 || mep->type != NOTEON_TYPE || mep->dat2 == 0) &&
            !alloc_queue_midi_ready(csound, 1)) {
          csound->midi_event_pending = sensType;
          break;
        }
        retval = process_rt_event(csound, sensType);
        if (retval == CSOUND_ERROR && O->realtime) {
          csound->midi_event_pending = sensType;
          break;
        }
        csound->midi_event_pending = 0;
        if (retval != 0)
          goto scode;
      }
    }
  }
  /* no score event at this time, return to continue performance */

  return 0;
 scode:
  /* end of section (retval == 1), score (retval == 2), */
  /* or lplay list (retval == 3) */
  if (getRemoteInsRfdCount(csound))
    insGlobevt(csound, e);/* RM: send s,e, or l to any remote_cleanups */
  e->opcod = '\0';
  if (retval == 3) {
    section_amps(csound, 2);
    return 1;
  }
  /* for s, or e after s */
  if (retval == 1 || (retval == 2 && STA(sectno) > 1)) {
    delete_pending_rt_events(csound);
    if (O->Beatmode)
      csound->curbt = csound->curBeat;
    csound->curp2 = csound->nxtim =
      csound->timeOffs = engine_time_samples(csound)/csound->esr;
    csound->prvbt = csound->nxtbt = csound->beatOffs = csound->curbt;
    section_amps(csound, 1);
  }
  else{
    section_amps(csound, 0);
  }
  if (retval == 1) {                        /* if s code,        */
    RT_SPIN_TRYLOCK
    free_inactive_instances(csound);                      /*   rtn inactiv spc */
    if (csound->actanchor.nxtact == NULL)   /*   if no indef ins */
      free_memfiles(csound);                  /*    purge memfiles */
    STA(sectno)++;
    if (csound->oparms->msglevel > 0)
      csound->MessageS(csound, CSOUNDMSG_INFO, Str("SECTION %d:\n"), STA(sectno));
    RT_SPIN_UNLOCK
    goto retest;                            /*   & back for more */
  }

  return retval;                   /* done with entire score */
}

static inline uint64_t time2kcnt(CSOUND *csound, cs_double tval)
{
  if (tval > 0.0) {
    tval *= (cs_double) csound->ekr;
    return !csound->oparms->sampleAccurate ? CS_FLOAT2UINT64(tval) : (uint64_t) FLOOR(tval);
  }
  return 0UL;
}




static EVTNODE *copy_evtblk(CSOUND *csound, const EVTBLK *ep)
{
  EVTNODE *e;
  if (UNLIKELY(ep->pcnt < 0))
    return NULL;

  /* A few short event types still read or write p1 through p3. */
  size_t needed = (size_t)(ep->pcnt < 3 ? 3 : ep->pcnt) + 1;
  if (UNLIKELY(needed > SIZE_MAX / sizeof(cs_float)))
    return NULL;

  csound_rt_event_lock(csound);
  e = csound->freeEvtNodes;
  if (e != NULL)
    csound->freeEvtNodes = e->nxt;
  csound_rt_event_unlock(csound);
  if (e == NULL) {
    e = (EVTNODE *) csound->Calloc(csound, sizeof(EVTNODE));
    if (UNLIKELY(e == NULL))
      return NULL;
    e->evt.p = e->pfields;
    e->pfield_capacity = RT_EVENT_INLINE_PFIELDS;
  }

  if (needed > e->pfield_capacity) {
    cs_float *p = (cs_float *) csound->Malloc(csound, needed * sizeof(cs_float));
    if (UNLIKELY(p == NULL)) {
      recycle_rt_event(csound, e);
      return NULL;
    }
    if (e->evt.p != e->pfields)
      csound->Free(csound, e->evt.p);
    e->evt.p = p;
    e->pfield_capacity = needed;
  }

  e->nxt = NULL;
  e->evt.strarg = NULL;
  e->evt.scnt = 0;
  if (ep->strarg != NULL) {
    size_t bytes = evtblk_strarg_size(ep);
    e->evt.strarg = (char *) csound->Malloc(csound, bytes);
    if (UNLIKELY(e->evt.strarg == NULL)) {
      recycle_rt_event(csound, e);
      return NULL;
    }
    memcpy(e->evt.strarg, ep->strarg, bytes);
    e->evt.scnt = ep->scnt;
  }
  e->evt.pinstance = ep->pinstance;
  e->evt.opcod = ep->opcod;
  e->evt.pcnt = ep->pcnt;
  e->evt.p[0] = FL(0.0);
  for (int32_t i = ep->pcnt; i < 3; ++i)
    e->evt.p[i + 1] = FL(0.0);
  return e;
}

/* The checks insert_event_node makes of an event before it queues it,
   below, where it also takes what it checks: keep the two in step. */
static int32_t event_node_valid(CSOUND *csound, const EVTNODE *e)
{
  const EVTBLK *evt = &(e->evt);
  switch (evt->opcod) {
  case 'f':
    return !(evt->pcnt < 4 && evt->p[1] > 0);
  case 'a':
    return evt->pcnt >= 3;
  case 'i':
  case 'q':
    if (evt->pcnt < 3)
      return 0;
    /* fall through */
  case 'd':
    return evt->strarg == NULL || !IsStringCode(evt->p[1]) ||
      named_instr_find(csound, evt->strarg) != FL(0.0);
  case 'e':
  case 's':
    return 1;
  default:
    return 0;
  }
}

static int32_t insert_event_node(CSOUND *csound, EVTNODE *e, int64_t time_ofs) {
  cs_double        start_time;
  EVTNODE       *prv;
  CSOUND        *st = csound;
  uint32        start_kcnt;
  int32_t       i = 0, retval = -1;
  EVTBLK        *evt = &(e->evt);
  cs_float         *pf = evt->p;

  /* scheduled by an init that asked for a rewind: it comes after it */
  if (init_item_rewinding(csound) && event_node_valid(csound, e)) {
    init_item_holds_event(e);
    return 0;
  }
  init_item_release_served(csound);

   /* check for required p-fields */
  switch (evt->opcod) {
  case 'f':
    if (UNLIKELY((evt->pcnt < 4) && (pf[1]>0)))
      goto pfld_err;
    goto cont;
  case 'i':
  case 'q':
  case 'a':
    if (UNLIKELY(evt->pcnt < 3))
      goto pfld_err;
    /* fall through */
  case 'd':
  cont:
    /* calculate actual start time in seconds and k-periods */
    start_time = (cs_double) pf[2] + (cs_double)time_ofs/csound->esr;
    start_kcnt = (uint32_t) time2kcnt(csound, start_time);
    /* correct p2 value for section offset */
    pf[2] = (cs_float) (start_time - st->timeOffs);
    if (pf[2] < FL(0.0))
      pf[2] = FL(0.0);
    /* start beat: this is possibly wrong */
    evt->p2orig = (cs_float) (((start_time - engine_time_samples(st)/st->esr) /
                            st->ibeatTime)
                           + (st->curBeat - st->beatOffs));
    if (evt->p2orig < FL(0.0))
      evt->p2orig = FL(0.0);
    evt->p3orig = pf[3];
    break;
  default:
    start_kcnt = 0UL;   /* compiler only */
  }

  switch (evt->opcod) {
  case 'i':                         /* note event */
  case 'd':
    /* calculate the length in beats */
    if (evt->p3orig > FL(0.0))
      evt->p3orig = (cs_float) ((cs_double) evt->p3orig / st->ibeatTime);
    /* fall through */
  case 'q':                         /* mute instrument */
    /* check for a valid instrument number or name: a name not found is 0,
       which in p1 would be a note for instr 0, the global code run again */
    if (evt->strarg != NULL && IsStringCode(pf[1])) {
      cs_float n = named_instr_find(csound, evt->strarg);
      if (UNLIKELY(n == FL(0.0)))
        goto missing_name;
      /* A tag can take the number past the table, and past an int: it is
         bounded before it is converted. Under realtime locks the dispatch
         checks it against the table, as a number, and here it must only be
         an int. */
      if (!csound->realtime_locks_initialized) {
        if (UNLIKELY((i = named_insno(csound, n)) == 0))
          goto missing_name;
      }
      else if (UNLIKELY(!(FABS(n) < FL(2147483648.0))))
        goto missing_name;
      pf[1] = n;
    }
    else
      i = (int32_t) fabs((cs_double) pf[1]);
    if (evt->opcod=='d')            /* a turnoff, of the tagged note too */
      pf[1] = -FABS(pf[1]);

    /* Realtime dispatch checks this under the publication lock. A render
       opcode must not inspect the table halfway through a background merge. */
    if (!csound->realtime_locks_initialized &&
        UNLIKELY((uint32_t) i >
                 (uint32_t) csound->engineState.maxinsno ||
                 csound->engineState.instrtxtp[i] == NULL)) {
      if (i > INT32_MAX-10)
        csoundErrorMsg(csound, "%s",
                      Str("event insert: invalid named instrument\n"));
      else
        csoundErrorMsg(csound, Str("event: invalid instrument "
                                  "number or name %d\n" ), i);
      goto err_return;
    }
    break;
  case 'a':                         /* advance score time */
    /* calculate the length in beats */
    evt->p3orig = (cs_float) ((cs_double) evt->p3orig *csound->esr/ st->ibeatTime);
    /* fall through */
  case 'f':                         /* function table */
    break;
  case 'e':                         /* end of score, */
  case 's':                         /*   section:    */
    start_time = (cs_double)time_ofs/csound->esr;
    if (evt->pcnt >= 2)
      start_time += (cs_double) pf[2];
    evt->pcnt = 0;
    start_kcnt = (uint32_t)time2kcnt(csound, start_time);
    break;
  default:
    csoundErrorMsg(csound, Str("event insert: unknown opcode: %c\n"),
                  evt->opcod);
    goto err_return;
  }
  /* queue new event */
  e->start_kcnt = start_kcnt;
  e->turnoff_waiting = 0;          /* a turnoff takes its ticket when due */
  csound_rt_event_lock(csound);
  prv = csound->OrcTrigEvts;
  /* if list is empty, or at beginning of list: */
  if (prv == NULL || start_kcnt < prv->start_kcnt) {
    e->nxt = prv;
    csound->OrcTrigEvts = e;
  }
  else {                                      /* otherwise sort by time */
    while (prv->nxt != NULL && start_kcnt >= prv->nxt->start_kcnt)
      prv = prv->nxt;
    e->nxt = prv->nxt;
    prv->nxt = e;
  }
  /* Make sure sense_events() looks for RT events */
  csound->oparms->RTevents = 1;
  csound_rt_event_unlock(csound);

  return 0;

 missing_name:
  csoundErrorMsg(csound, Str("event: instrument %s undefined\n"), evt->strarg);
  goto err_return;
 pfld_err:
  csoundErrorMsg(csound, Str("event insert: insufficient p-fields\n"));
 err_return:
  /* clean up */
  if (e->evt.strarg != NULL)
    csound->Free(csound, e->evt.strarg);
  e->evt.strarg = NULL;
  recycle_rt_event(csound, e);
  return retval;

}

/* Held events go in as if scheduled at the rewind, from its time origin. */
void rt_events_insert_held(CSOUND *csound, EVTNODE *events)
{
  while (events != NULL) {
    EVTNODE *e = events;
    events = e->nxt;
    e->nxt = NULL;
    insert_event_node(csound, e, 0);
  }
}

/* An asking init's held events, kept for the rewind it asked for, newest
   first. */
void rt_events_keep_for_rewind(CSOUND *csound, EVTNODE *events)
{
  if (events == NULL)
    return;
  csound_rt_event_lock(csound);
  while (events != NULL) {
    EVTNODE *e = events;
    events = e->nxt;
    e->nxt = csound->rewind_events;
    csound->rewind_events = e;
  }
  csound_rt_event_unlock(csound);
}

/* After a rewind, the events the inits that asked for it scheduled since,
   oldest first. */
void rt_events_after_rewind(CSOUND *csound)
{
  EVTNODE *events, *ordered = NULL;

  csound_rt_event_lock(csound);
  events = csound->rewind_events;
  csound->rewind_events = NULL;
  csound_rt_event_unlock(csound);
  while (events != NULL) {
    EVTNODE *e = events;
    events = e->nxt;
    e->nxt = ordered;
    ordered = e;
  }
  rt_events_insert_held(csound, ordered);
}

/* Schedule new score event to be played. 'time_ofs' is the amount of */
/* time in samples to add to evt->p[2] to get the actual start time   */
/* of the event (measured from the beginning of performance, and not  */
/* section) in seconds.                                               */
/* Required parameters in 'evt':                                      */
/*   char   *strarg   string argument of event (NULL if none)         */
/*   char   opcod     event opcode (a, e, f, i, l, q, s)              */
/*   int16  pcnt      number of p-fields (>=3 for q, i, a; >=4 for f) */
/* Actual pfields are furnished in a separate array                   */
/*  p2orig and p3orig are calculated from p[2] and p[3].              */
/* The contents of 'evt', including the string argument, and 'pfields'*/
/* need not be preserved after calling this function, as a copy of    */
/* the event is made.                                                 */
/* Return value is zero on success.                                   */
int32_t insert_event_at_sample(CSOUND *csound, const EVTBLK *ep,
                                     const cs_float *pfields,
                                     int64_t time_ofs)
{

  cs_float *pf;
  int  i;
  EVTNODE *e = copy_evtblk(csound, ep);
  if (UNLIKELY(e == NULL))
    return CSOUND_MEMORY;
  pf = e->evt.p;
  for(i=0; i < ep->pcnt; i++)    /* copy p-field list */
    pf[i+1] = pfields[i];

  return insert_event_node(csound,e,time_ofs);
}


/** second version for argument pointers as pfields */
int32_t insert_score_args_at_sample(CSOUND *csound, const EVTBLK *ep,
                                     cs_float *pfields[VARGMAX],
                                     int64_t time_ofs)
{

  cs_float *pf;
  int  i;
  EVTNODE *e = copy_evtblk(csound, ep);
  if (UNLIKELY(e == NULL))
    return CSOUND_MEMORY;
  pf = e->evt.p;
  for(i=0; i < ep->pcnt; i++)    /* copy p-field list */
    pf[i+1] = *(pfields[i]);

  return insert_event_node(csound,e,time_ofs);
}






/* called by csoundRewindScore() to reset performance to time zero */
void rewind_score(CSOUND *csound)
{
  /* notes queued for a realtime init are dropped, as they are taken */
  ATOMIC_INCR(csound->score_rewinds);
  /* deactivate all currently playing notes */
  deactivate_all_notes(csound);
  /* flush any pending real time events */
  delete_pending_rt_events(csound);

  if (engine_global_kcounter(csound) != 0L) {
    /* reset score time */
    ENGINE_CLOCK_SET(csound, kcounter, 0);
    ENGINE_CLOCK_SET(csound, global_kcounter, 0);
    csound->nxtbt = csound->curbt = csound->prvbt = 0.0;
    csound->nxtim = csound->curp2 = 0.0;
    csound->beatOffs = csound->timeOffs = 0.0;
    csound->curBeat  = 0.0;
    ENGINE_CLOCK_SET(csound, icurTimeSamples, 0);
    csound->cyclesRemaining = 0;
    STA(score_segment_polling) = 0;
    csound->evt.strarg = NULL;
    csound->evt.scnt = 0;
    csound->evt.opcod  = '\0';
    /* reset tempo */
    if (csound->oparms->Beatmode)
      set_tempo(csound, csound->oparms->cmdTempo);
    else
      set_tempo(csound, 60.0);
    /* update section/overall amplitudes, reset to section 1 */
    section_amps(csound, 1);
    STA(sectno) = 1;
    if (csound->oparms->msglevel > 0)
      csound->MessageS(csound, CSOUNDMSG_INFO, Str("SECTION %d:\n"), STA(sectno));
  }

  /* apply score offset if non-zero */
  csound->advanceCnt = 0;
  if (csound->csoundScoreOffsetSeconds_ > FL(0.0))
    csoundSetScoreOffsetSeconds(csound, csound->csoundScoreOffsetSeconds_);
  if (csound->scstr)
    corfile_rewind(csound->scstr);
  else csound->Warning(csound, Str("cannot rewind score: no score in memory\n"));
}
