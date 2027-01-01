/*
    prototyp.h:

    Copyright (C) 1991-2005 Barry Vercoe, John ffitch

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
/*  PROTOTYP.H  */

#if defined(__BUILDING_LIBCSOUND) && !defined(_CSOUND_PROTO_H)
#define _CSOUND_PROTO_H
#include <sysdep.h>
#ifdef __cplusplus
extern "C" {
#endif
  struct _alloc_data_;
  void *csoundMalloc(CSOUND *, size_t);
  void *csoundCalloc(CSOUND *, size_t);
  void *csoundCallocAligned(CSOUND *, size_t, size_t);  
  void *csoundRealloc(CSOUND *, void *, size_t);
  void csoundFree(CSOUND *, void *);
  /* Requested size of a live block owned by Engine/memalloc.c. */
  size_t csound_allocated_bytes(const void *);
  void *csoundMalloc_debug(CSOUND *, size_t, char*, int32_t);
  void *csoundCalloc_debug(CSOUND *, size_t, char*, int32_t);
  void *csoundRealloc_debug(CSOUND *, void *, size_t, char*, int32_t);
  void csoundFree_debug(CSOUND *, void *, char*, int32_t);
  /* For tests: the number of blocks Csound holds until a reset, and whether
     a pointer is the data of one of them. */
  size_t csound_tracked_block_count(CSOUND *);
  int32_t csound_is_tracked_block(CSOUND *, const void *);
  void csoundAuxAlloc(CSOUND *, size_t, AUXCH *);
  void csoundAuxAllocAligned(CSOUND *, size_t, size_t, AUXCH *);
  void auxchfree(CSOUND *, INSDS *);
  void auxchfree_chain(CSOUND *, AUXCH **);
  int32_t csoundAuxAllocAsync(CSOUND *, size_t , AUXCH *,
                         AUXASYNC *, aux_cb , void *);
  void csoundFDRecord(CSOUND *, FDCH *);
  void csoundFDClose(CSOUND *, FDCH *);
  void fdchclose(CSOUND *, INSDS *);
  void fdchclose_chain(CSOUND *, FDCH **);
  char *csoundStrdup(CSOUND*, const char*);
  char *cs_strndup(CSOUND*, const char*, size_t);
  /* Messaging functions never append a newline. Complete diagnostics must
     include their line endings in the caller's format or text. */
  CS_PRINTF2  void synterr(CSOUND *, const char *, ...);
  CS_NORETURN CS_PRINTF2  void csoundDie(CSOUND *, const char *, ...);
  CS_PRINTF2  int32_t csoundInitError(CSOUND *, const char *, ...);
  CS_PRINTF3  int32_t csoundPerfError(CSOUND *, OPDS *h, const char *, ...);
  CS_PRINTF2  void csoundWarning(CSOUND *, const char *, ...);
  CS_PRINTF2  void csoundDebugMsg(CSOUND *, const char *, ...);
  CS_PRINTF2  void csoundErrorMsg(CSOUND *, const char *, ...);
  void csoundErrorMsgS(CSOUND *, int32_t attr, const char *, ...);
  void csoundErrMsgV(CSOUND *, const char *, const char *, va_list);
  void message_defer_begin(void);
  void message_defer_end(void);
  int32_t message_defer_depth(void);
  void message_defer_reset(void);
  void message_defer_restore(int32_t depth);
  void line_event_unlock_if_owned(CSOUND *);
  /* csound_events.c. Callbacks can put one instance's calls inside another's
     on a thread. A jump must not pass another instance's frames, whose way out
     gives back what they hold: it becomes the error of the innermost one.
     jump_leaves gives the instance that then makes the jump, and where that
     is not the one asked for, lets go of what that one took since. */
  CSOUND *jump_leaves(CSOUND *);
  /* For each way that a jump begins: the innermost csoundReadScore() on this
     thread, if it is the instance's, takes it, and this does not return,
     unless a call or an init pass begun inside that read has a landing of its
     own. */
  void score_read_unwind(CSOUND *);
  int32_t score_read_runs(void);  /* any instance's, on this thread */
  void line_event_unlock_on_jump(CSOUND *);
  CS_NORETURN void csoundLongJmp(CSOUND *, int32_t retval);
  /* Passes on a jump that setjmp gives as n, as longjmp(exitjmp, n) did:
     to the innermost API call on this thread, or to exitjmp. For a frame
     that caught a jump to clean up, and the parser's NULL tree. */
  CS_NORETURN void jump_on(CSOUND *, int32_t n);
  TEXT *getoptxt(CSOUND *, int32_t *);
  void  csoundInitDisplay(CSOUND *);
  int32_t init0(CSOUND *);
  int32_t init0_pending(CSOUND *);
  void instr0_wait(CSOUND *, INSTRTXT *);
  void scsort(CSOUND *, FILE *, FILE *);
  char *scsortstr(CSOUND *, CORFIL *);
  char *scsortstr_events(CSOUND *, CORFIL *);
  void scsortstr_merge(CSOUND *);
  void scsortstr_forget(CSOUND *);
  int32_t scxtract(CSOUND *, CORFIL *, FILE *);
  int32_t rdscor(CSOUND *, EVTBLK *);
  int32_t start_engine(CSOUND *);
  void list_opcodes(CSOUND *, int32_t);
  void list_structs(CSOUND *);
  char  *csoundGetStrFormat(int32_t format);
  int32_t sndfileSampleSize(int32_t sf_format);
  char *csoundType2String(int32_t type);
  int32_t csoundType2CsfileType(int32_t type, int32_t encoding);
  int32_t csoundSndfileType2CsfileType(int32_t type);
  void  csoundRewriteHeader(CSOUND *csound, void *ofd);
  int32_t read_options(CSOUND *, CORFIL *, int32_t);
  int32_t argdecode(CSOUND *, int32_t, const char **);
  void  remove_tmpfiles(CSOUND *);
  void  add_tmpfile(CSOUND *, char *);
  void  xturnoff(CSOUND *, INSDS *);
  void  xturnoff_now(CSOUND *, INSDS *);
  void xturnoff_instance(CSOUND *, cs_float, int32_t, INSDS *, int32_t, int32_t);
  void link_active_after(CSOUND *, INSDS *ip, INSDS *previous);
  uint64_t instance_activation_order(const INSDS *ip);
  void  deinit_pass(CSOUND *, INSDS *);
  int32_t reinit_pass(CSOUND *, INSDS *, OPDS *);
  INSDS *instance(CSOUND *, int32_t);
  void instance_list_lock(CSOUND *);
  void instance_list_unlock(CSOUND *);
  INSDS *take_first_note_end(CSOUND *);
  int32_t instr_is_defined(CSOUND *, cs_double insno);
  void instr_set_muted(CSOUND *, int32_t insno, int16 muted);
  size_t instr_copy_name(CSOUND *, int32_t insno, char *name, size_t size);
  int32_t turnoff_selects(CSOUND *, INSDS *, int32_t insno, cs_float p1,
                          int32_t mode, int32_t allow_release);
  INSDS *allocate_or_take_instance(CSOUND *, INSTRTXT *, int32_t);
  void recycle_inactive_instance(CSOUND *, INSDS *);
  void link_live_instance(CSOUND *, INSDS *);
  INSDS *find_held_instance(CSOUND *, const INSTRTXT *, int32_t insno,
                            cs_float p1, int32_t *defer);
  int32_t instance_has_async_refs(const INSDS *);
  int32_t instance_is_reclaimable(CSOUND *, const INSDS *);
  void instance_registry_add(CSOUND *, INSDS *);
  void instance_registry_remove(CSOUND *, INSDS *);
  void instance_registry_free(CSOUND *);
  int32_t instance_detach_for_free(CSOUND *, const INSDS *);
  int32_t instance_detach_definition_instances(CSOUND *, const INSTRTXT *);
  int32_t instance_handle_state(CSOUND *, const INSDS *, int32_t *, int32_t *);
  INSDS *instance_live_hold(CSOUND *, const INSDS *);
  void instance_live_release(CSOUND *, INSDS *);
  int32_t instance_set_pause_if_live(CSOUND *, INSDS *, int32_t);
  int32_t instance_set_param_if_live(CSOUND *, const INSDS *, int32_t, cs_float);
  void *instance_output_create(CSOUND *, INSDS *, INSTANCEREF *);
  void instance_output_retain(CSOUND *, void *);
  void instance_output_deliver(CSOUND *, void *, const INSDS *);
  void instance_output_release(CSOUND *, void *);
  void instance_outputs_cancel(CSOUND *, const INSDS *);
  void instance_outputs_cancel_dest(CSOUND *, const INSDS *, const INSTANCEREF *);
  void instance_outputs_cancel_all(CSOUND *);
  int32_t note_is_over(const INSDS *);
  int32_t definition_in_use(CSOUND *, const INSTRTXT *);
  typedef enum {
    INSTANCE_INIT_DEFERRED = 0,
    INSTANCE_INIT_COMPLETE,
    INSTANCE_INIT_TURNOFF
  } INSTANCE_INIT_RESULT;
  typedef enum {
    INSTANCE_TURNOFF_NONE = 0,
    INSTANCE_TURNOFF_REQUESTED,
    INSTANCE_TURNOFF_FINALIZING,
    INSTANCE_TURNOFF_RECLAIM
  } INSTANCE_TURNOFF_STATE;
  int32_t instance_init_begin(CSOUND *, INSDS *);
  int32_t instance_reinit_begin(CSOUND *, INSDS *);
  int32_t perf_chain_is_current(CSOUND *, const INSDS *);
  INSTANCE_INIT_RESULT instance_init_finish(CSOUND *, INSDS *);
  void instance_native_callbacks_finished(CSOUND *, INSDS *);
  void instance_init_request_turnoff(CSOUND *, INSDS *);
  void instance_process_pending_turnoffs(CSOUND *);
  INSDS *create_instance(CSOUND *csound, int32_t insno);
  void free_instance(CSOUND *csound, INSDS *ip);
  int32_t csoundCreateInstanceVariable(CSOUND *, INSDS *, const char *, size_t);
  void *csoundQueryInstanceVariable(CSOUND *, const INSDS *, const char *);
  void reset_instance_variables(INSDS *);
  void free_instance_variables(CSOUND *, INSDS *);
  /* A reference goes by its number alone: the definition it points to may have
     been replaced and freed, or another thread may be overwriting both. That of
     a UDO (this_instr in its body) has this instead of a slot, which moves when
     the numbered instruments grow. */
  #define INSTREF_UDO(info) (-2 - (info)->id)
  int32_t instr_num(CSOUND *csound, INSTREF *reference);
  /* as instr_copy_name() */
  size_t instr_ref_copy_name(CSOUND *, INSTREF *, char *name, size_t size);
  void free_instr_var_memory(CSOUND* csound, INSDS* ip);
  void free_instr_template(CSOUND *csound, INSTRTXT *ip);
  void recycle_udo_instance(CSOUND* csound, INSDS* ip);
  int32_t init_instance(CSOUND *csound, INSDS *ip, EVTBLK *newevtp);
  int32_t instr_context_check(CSOUND *csound, INSDS *ip, INSDS *insdshead);
  int32_t alloc_queue_enqueue(CSOUND *csound,
                              const struct _alloc_data_ *data);
  int32_t alloc_queue_has_pending(CSOUND *csound);
  int32_t alloc_queue_holds_note(CSOUND *csound, int32_t insno, cs_float p1,
                                 int32_t any_p1, int32_t *waiting,
                                 uint64_t *ticket);
  int32_t alloc_queue_midi_ready(CSOUND *csound, int32_t wait_for_init);
  void alloc_queue_stop(CSOUND *csound);
  int32_t realtime_message_queue_start(CSOUND *csound);
  void realtime_message_queue_stop(CSOUND *csound);
  int32_t alloc_queue_lock_init(CSOUND *csound);
  void alloc_queue_lock_destroy(CSOUND *csound);
  int32_t realtime_spin_lock_init(spin_lock_t *);
  void realtime_spin_lock_destroy(spin_lock_t *);
  void async_instance_lock(CSOUND *csound);
  void async_instance_unlock(CSOUND *csound);
  void csound_rt_event_lock(CSOUND *csound);
  void csound_rt_event_unlock(CSOUND *csound);
  void csound_recycle_rt_event_list(CSOUND *csound, EVTNODE *events);
  void csound_recycle_rt_event_list_with_tail(CSOUND *csound,
                                              EVTNODE *events,
                                              EVTNODE *tail);
  /* Realtime events held for a rewind of the score (musmon.c): dropped;
     put in from the rewind's time origin; kept for the rewind; or put in
     by it. */
  void rt_events_drop(CSOUND *csound, EVTNODE *events);
  void rt_events_insert_held(CSOUND *csound, EVTNODE *events);
  void rt_events_keep_for_rewind(CSOUND *csound, EVTNODE *events);
  void rt_events_after_rewind(CSOUND *csound);
  int32_t diskin2_async_setup(CSOUND *csound);
  void diskin2_async_drain_deferred(CSOUND *csound);
  void diskin2_async_prepare_shutdown(CSOUND *csound);
  void diskin2_async_shutdown(CSOUND *csound);
  int32_t insert_midi_event(CSOUND *, int32_t,  MCHNBLK*, MEVENT*);
  int32_t insert_event(CSOUND *, int32_t,  EVTBLK*);
  int32_t insert_new(CSOUND *, int32_t, EVTBLK *, int32_t order);
  void free_inactive_instances(CSOUND*);
  void expire_due_notes(CSOUND *);
  int32_t first_note_end(CSOUND *, cs_double *time, cs_double *beat);
  int32_t insert_event_at_sample(CSOUND *, const EVTBLK *, const cs_float *, int64_t);
  MEMFIL *csoundLoadMemoryfile(CSOUND *csound, const char *filnam, int32_t csFileType,
                               int32_t (*callback)(CSOUND*, MEMFIL*));
  void    free_memfiles(CSOUND *);
  int32_t  delete_memfile(CSOUND *, const char *);
  char    *csoundTmpFileName(CSOUND *, const char *);
  void    *SAsndgetset(CSOUND *, char *, void *, cs_float *, cs_float *, cs_float *, int32_t);
  int32_t getsndin(CSOUND *, void *, cs_float *, int32_t, void *);
  void    *sndgetset(CSOUND *, void *);
  void    dbfs_init(CSOUND *, cs_float dbfs);
  int32_t csoundLoadExternals(CSOUND *);
  SNDMEMFILE *csoundLoadSoundFile(CSOUND *, const char *name, void *sfinfo);
  int32_t csoundPVOCEX_LoadFile(CSOUND *, const char *fname, PVOCEX_MEMFILE *p);
  void    print_opcodedir_warning(CSOUND *);
  int32_t check_rtaudio_name(char *fName, char **devName, int32_t isOutput);
  int32_t csoundLoadOpcodeDB(CSOUND *, const char *);
  void    csoundDestroyOpcodeDB(CSOUND *);
  int32_t csoundCheckOpcodePluginFile(CSOUND *, const char *);
  int32_t csoundLoadAndInitModule(CSOUND *, const char *);
  void    csoundNotifyFileOpened(CSOUND *, const char *, int32_t, int32_t, int32_t);
  char *csoundGetArgString(CSOUND *, cs_float);
  char *get_string_arg_from_evt(CSOUND *, cs_float, const EVTBLK *);
  int32_t pfield_string_index(cs_float);
  /* A numeric event can contain NaN. IsStringCode also accepts float infinities. */
  #define evtblk_is_string(evt, value) \
    ((evt)->strarg != NULL && pfield_string_index(value) >= 0)
  int32_t evtblk_string_count(const EVTBLK *);
  size_t evtblk_strarg_size(const EVTBLK *);
  int32_t inherit_reinit_event(CSOUND *, INSDS *);
  char *instance_string_arg(const INSDS *, int32_t);
  int32_t set_instance_strings(CSOUND *, INSDS *, int32_t,
                               const char *, size_t);
  void    linevent_open(CSOUND *);
  void    linevent_close(CSOUND *);
  void    sf_open_in(CSOUND *);
  void sf_open_out(CSOUND*);
  void sf_open_nosound(CSOUND*);
  void    set_io_backend(CSOUND *);
  void sf_close_in(CSOUND*);
  void sf_close_out(CSOUND*);
  void    midi_open(CSOUND *);
  void    midi_open_out(CSOUND *);
  void    midi_close(CSOUND *);
  void    m_chn_init_all(CSOUND *);
  void    print_csound_version(CSOUND*);
  int32_t realtset(CSOUND *, SRTBLK *);
  cs_float   realt(CSOUND *, cs_float);
  uintptr_t event_insert_thread(void *);
  /* PARCS dispatch uses compiler atomics even in serial-fallback builds. */
#if defined(PARCS) && !defined(MSVC) && !defined(HAVE_ATOMIC_BUILTIN)
#define PERF_ATOMIC_GET(var) __atomic_load_n(&(var), __ATOMIC_SEQ_CST)
#define PERF_ATOMIC_SET(var, val) __atomic_store_n(&(var), (val), __ATOMIC_SEQ_CST)
#define PERF_ATOMIC_ADD(var, val) __atomic_add_fetch(&(var), (val), __ATOMIC_SEQ_CST)
#define PERF_ATOMIC_CMP_XCH(ptr, val, old) \
  !__atomic_compare_exchange_n((ptr), &(old), (val), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)
#else
#define PERF_ATOMIC_GET ATOMIC_GET
#define PERF_ATOMIC_SET ATOMIC_SET
#define PERF_ATOMIC_ADD ATOMIC_ADD
#define PERF_ATOMIC_CMP_XCH ATOMIC_CMP_XCH
#endif

  typedef enum {
    OPCODE_IDLE,
    OPCODE_INIT,
    OPCODE_PERF
  } OPCODE_PHASE;
  typedef struct {
    volatile int32_t errors;
    const struct _alloc_data_ *request;
  } REINIT_EXECUTION;
  typedef struct opcode_execution_s {
    CSOUND *csound;
    struct opcode_execution_s *outer;
    struct opcode_execution_s **current;  /* this thread's innermost */
    OPCODE_PHASE phase;
    INSDS *instrument;
    OPDS *initOpcode;
    const struct init_event_scope *event;
    AUXCH **auxiliary;
    FDCH **files;
    /* Native opcode object callbacks: descriptors physically inside this
       owned allocation use the dataspace chains; caller-owned descriptors
       keep using the normal instrument chain. */
    const void *ownedBase;
    size_t ownedSize;
    AUXCH **ownedAuxiliary;
    FDCH **ownedFiles;
    REINIT_EXECUTION *reinit;
  } OPCODE_EXECUTION;
  void opcode_execution_enter(CSOUND *, OPCODE_EXECUTION *, OPCODE_PHASE,
                              INSDS *, OPDS *);
  void opcode_execution_leave(const OPCODE_EXECUTION *);
  void opcode_execution_copy(CSOUND *, OPCODE_EXECUTION *, INSDS *, AUXCH **);
  int32_t opcode_execution_invoke(CSOUND *, OPDS *, SUBR, OPCODE_PHASE);
  int32_t opcode_execution_init_depth(CSOUND *, INSTRTXT *);
  OPCODE_PHASE opcode_execution_phase(CSOUND *);
  INSDS *opcode_execution_instrument(CSOUND *);
  const EVTBLK *opcode_execution_event(CSOUND *);
  void opcode_execution_sample_bounds(CSOUND *, const INSDS *,
                                      uint32_t *, uint32_t *);
  OPDS **opcode_execution_init_cursor(CSOUND *);
  AUXCH **opcode_execution_auxiliary(CSOUND *);
  FDCH **opcode_execution_files(CSOUND *);
  AUXCH **opcode_execution_auxiliary_for(CSOUND *, AUXCH *);
  FDCH **opcode_execution_files_for(CSOUND *, FDCH *);
  void opcode_execution_unwind(const CSOUND *);
#ifdef CSOUND_WASI_REALTIME
  OPCODE_EXECUTION *opcode_execution_current(void);
  void opcode_execution_restore(OPCODE_EXECUTION *);
#endif
  #define CSOUND_INIT_OP(csound) (*opcode_execution_init_cursor(csound))

  /* The landings of the init passes for a fatal jump, on the realtime init
     thread and in an API call (insert.c). The unwind does not return inside
     such a pass. */
  typedef struct init_landing_s {
    CSOUND *csound;
    jmp_buf target;
    struct init_landing_s *outer;
    int32_t opcodeCallbackDepth;
    OPCODE_EXECUTION *execution;
  } INIT_LANDING;
  void init_pass_unwind(CSOUND *, int32_t n);
  /* Sets a landing, if this thread lands this instance's jumps, and says
     whether it did; a frame that runs init opcodes of its own (a UDO's)
     takes the jumps made in them too. Pop it on every way out. */
  int32_t init_landing_push(CSOUND *, INIT_LANDING *);
  void init_landing_pop(const INIT_LANDING *);
  const INIT_LANDING *init_landing_of(const CSOUND *);
  INIT_LANDING *init_landing_current(void);
  /* Whether an init pass on this thread must stop: a pass took a jump. A
     loop that runs init opcodes of its own (a UDO's, subinstr's) stops too. */
  int32_t init_jump_pending(const CSOUND *);
  /* On the thread that performs: makes the jump the init thread took, if
     any, and does not return then. */
  void init_thread_jump_make(CSOUND *);
  /* In an item the realtime init thread runs for the instance (an init, a
     reinit, global code, and any API call they make), beside the
     performance: records that the item asks for a rewind of the score,
     which the performance makes once the item is done, and returns 1. */
  int32_t init_item_asks_rewind(CSOUND *);
  /* Whether this is such an item, which asked, and no rewind came since,
     or the one that serves it is under way: it holds the events it
     schedules (init_item_holds_event), which go in from the rewind's new
     time origin. */
  int32_t init_item_rewinding(const CSOUND *);
  void init_item_holds_event(CSOUND *, EVTNODE *);
  /* Whether this thread runs such an item, asking or not. */
  int32_t init_item_runs(const CSOUND *);
  /* A rewind since the ask served it and is done: what the item held goes
     in now, before what it schedules next, or is dropped if a later
     rewind came too. */
  void init_item_release_served(CSOUND *);
  /* The init pass of a note the score or MIDI started, or a reinit, on
     this thread: entered (giving what to restore) and left; whether one of
     the instance's runs; reset as a performance starts, at each period
     and at each item of the realtime init thread, as a jump can leave
     one. */
  const CSOUND *note_init_enter(const CSOUND *);
  void note_init_leave(const CSOUND *outer);
  int32_t note_init_runs(const CSOUND *);
  void note_inits_reset(const CSOUND *);
  typedef enum {
    OUTPUT_INACTIVE, OUTPUT_DELIVERING, OUTPUT_WAITING
  } OUTPUT_STATE;
  /* A call that takes the jumps made inside it, on its own thread, as its
     error: csound_compile_orc, csoundCompileTree, csoundCompileCSD, the
     plugin loaders and csoundCatchJump, csoundRunUtility, argdecode's for an
     options file and for csoundSetOption, csoundScoreSort and
     csoundScoreExtract, and the calls below made inside another call on
     their thread (api_call_nested), and each performance call. A jump
     lands at the innermost target on its thread. In a compile's (api_call_begin), an init pass takes its own
     jump and the call gives it (jumped), and the init thread's landings
     stand aside while it runs. A call that reads jumped after a jump makes
     its setjmp in a frame of its own, under the record's. linevent.c's
     input_message takes its jumps on an init landing inside its call.
     A forwarding call owns pass landings and restores its context before
     passing other jumps to its enclosing performance call. */
  typedef struct api_call_s {
    CSOUND *csound;
    struct api_call_s *outer;
    CSOUND *initThread;
    INIT_LANDING *initLanding;
    OPCODE_EXECUTION *execution;
    const CSOUND *noteInitOf;
    int32_t initJumped;
    int32_t jumped;             /* the jump a pass inside the call took */
    OUTPUT_STATE output;       /* only the current performer can lend API_lock */
    int32_t catching;           /* api_call_catch's */
    int32_t forwardJumpDepth;   /* callback depth for a forwarded jump, or -1 */
    CSOUND *ownerBefore;        /* api_call_nested's, when it gave exitjmp */
    const INIT_LANDING *scoreReadLanding; /* its own landing, if a score read
                                   around the call takes the jumps instead */
    jmp_buf target;             /* where a jump inside the call lands */
  } API_CALL;
  /* Performance sets a target for every control period. On macOS setjmp()
     also saves the signal mask, with system calls, and Csound never jumps out
     of a signal handler. API_CALL_LONGJMP can also use a target that plain
     setjmp() set. exitjmp is public, so it stays with setjmp and longjmp. */
#ifdef __APPLE__
#define API_CALL_SETJMP(target) _setjmp(target)
#define API_CALL_LONGJMP(target, n) _longjmp(target, n)
#else
#define API_CALL_SETJMP(target) setjmp(target)
#define API_CALL_LONGJMP(target, n) longjmp(target, n)
#endif
  void api_call_begin(CSOUND *, API_CALL *);
  void api_call_end(const API_CALL *);
  void api_call_unwind(const API_CALL *);
  void api_call_unwind_to(const API_CALL *);
  API_CALL *api_call_current(void);
  API_CALL *api_call_of(const CSOUND *);
  /* The other calls catch their jumps as the frame that held exitjmp for
     their length did (api_call_catch): they stand aside for the passes and
     the compile around them, and the init context is reset as for exitjmp
     unless a compile's call is open around them (api_call_takes_passes). */
  void api_call_catch(CSOUND *, API_CALL *);
  int32_t api_call_takes_passes(const CSOUND *);
  /* For the calls that set exitjmp and keep it when they run on their own
     (csoundCompile, csoundStart, csoundSetOption). Inside another call or a
     score read on this thread, of any instance, they catch in a call of their
     own instead, and exitjmp stays. api_call_running gives whether a call of
     this instance runs on the thread. api_call_nested gives the landing, exitjmp or the target
     of a call it began, and marks the thread while it runs on its own;
     api_call_nested_end ends that, on every way out, after a jump to its
     landing too. */
  int32_t api_call_running(const CSOUND *);
  CSOUND *exitjmp_owner_current(void);
  jmp_buf *api_call_nested(CSOUND *, API_CALL *);
  void api_call_nested_end(const API_CALL *);
  int32_t sens_midi(CSOUND *);
  void sort(CSOUND*);
  void twarp(CSOUND*);
  void add_csobj(CSOUND *csound, TYPE_POOL* pool);

/**
 * Register a function to be called by csoundReset(), in reverse order
 * of registration, before unloading external modules. The function takes
 * the Csound instance pointer as the first argument, and the pointer
 * passed here as 'userData' as the second, and is expected to return zero
 * on success.
 * The return value of csoundRegisterResetCallback() is zero on success.
 */
int32_t csoundRegisterResetCallback(CSOUND *, void *userData,
                                int32_t (*func)(CSOUND *, void *));

/**
 * Returns the name of the opcode of which the data structure
 * is pointed to by 'p'.
 */
char *csoundGetOpcodeName(void *p);

/**
 * Returns the number of input arguments for opcode 'p'.
 */
int32_t csoundGetInputArgCnt(void *p);


/** Returns the CS_TYPE for an opcode's arg pointer */

const CS_TYPE* csoundGetTypeForArg(const void* argPtr);

/* Display text only; never use these strings for type matching or OENTRYs.
   Each result belongs to the caller and must be freed with csound->Free().
   A single name may use compiler array syntax; dimensions adds array suffixes
   when the caller has separate runtime or variable metadata. */
char *csoundFormatTypeName(CSOUND *csound, const char *name, int32_t dimensions);
char *csoundFormatArgumentType(CSOUND *csound, void *arg);
/* Takes an OENTRY-style signature, e.g. ":Point;[]k", and adds separators. */
char *csoundFormatTypeList(CSOUND *csound, const char *signature);

/**
 * Returns a binary value of which bit 0 is set if the first input
 * argument is a string, bit 1 is set if the second input argument is
 * a string, and so on.
 * Only the first 31 arguments are guaranteed to be reported correctly.
 */
unsigned long csoundGetInputArgSMask(void *p);

/**
 * Returns the name of input argument 'n' (counting from 0) for opcode 'p'.
 */
char *csoundGetInputArgName(void *p, int32_t n);

/**
 * Returns the number of output arguments for opcode 'p'.
 */
int32_t csoundGetOutputArgCnt(void *p);

/**
 * Returns a binary value of which bit 0 is set if the first output
 * argument is a string, bit 1 is set if the second output argument is
 * a string, and so on.
 * Only the first 31 arguments are guaranteed to be reported correctly.
 */
unsigned long csoundGetOutputArgSMask(void *p);

/**
 * Returns the name of output argument 'n' (counting from 0) for opcode 'p'.
 */
char *csoundGetOutputArgName(void *p, int32_t n);

/**
 * Set release time in control periods (1 / csound->ekr second units)
 * for opcode 'p' to 'n'. If the current release time is longer than
 * the specified value, it is not changed.
 * Returns the new release time.
 */
int32_t csoundSetReleaseLength(void *p, int32_t n);

/**
 * Set release time in seconds for opcode 'p' to 'n'.
 * If the current release time is longer than the specified value,
 * it is not changed.
 * Returns the new release time in seconds.
 */
cs_float csoundSetReleaseLengthSeconds(void *p, cs_float n);



/**
 * Returns pointer to a string constant storing an error massage
 * for error code 'errcode'.
 */
const char *csoundExternalMidiErrorString(CSOUND *, int32_t errcode);

/**
 * Appends a list of opcodes implemented by external software to Csound's
 * internal opcode list. The list should either be terminated with an entry
 * that has a NULL opname, or the number of entries (> 0) should be specified
 * in 'n'.
 * Returns zero on success.
 */
int32_t csoundAppendOpcodes(CSOUND *, const OENTRY *opcodeList, int32_t n);

/**
 * Prepends a list of opcodes to Csound's internal opcode list.
 * Used for UDO redefinitions so new definitions are found first.
 * Returns zero on success.
 */
int32_t csoundPrependOpcodes(CSOUND *, const OENTRY *opcodeList, int32_t n);


/**
 * Register utility with the specified name.
 * Returns zero on success.
 */
int32_t csoundAddUtility(CSOUND *, const char *name,
                     int32_t (*UtilFunc)(CSOUND *, int32_t, char **));

/**
 * Set description text for the specified utility.
 * Returns zero on success.
 */
int32_t csoundSetUtilityDescription(CSOUND *, const char *utilName,
                                const char *utilDesc);

/**
 * Remove all configuration variables of Csound instance 'csound',
 * and free database. This function is called by csoundReset().
 * Return value is CSOUNDCFG_SUCCESS in case of success.
 */
int32_t csoundDeleteAllConfigurationVariables(CSOUND *);

/* Initialize channels before render and control workers can publish entries. */
int32_t csoundInitChannelDb(CSOUND *);

#ifdef __cplusplus
}
#endif
 
#ifdef __cplusplus
extern "C" {
#endif
int64_t csoundSndfileWrite(CSOUND *csound, void *h, cs_float *p, int64_t frames);
int64_t csoundSndfileRead(CSOUND *csound, void *h, cs_float *p, int64_t frames);
int64_t csoundSndfileWriteSamples(CSOUND *csound, void *h, cs_float *p,
                                  int64_t samples);
int64_t csoundSndfileReadSamples(CSOUND *csound, void *h, cs_float *p,
                                 int64_t samples);
int64_t csoundSndfileSeek(CSOUND *csound, void *h, int64_t frames,
                          int32_t whence);
void *csoundSndfileOpen(CSOUND *csound, const char *path, int32_t mode,
                        SFLIB_INFO *sfinfo);
void *csoundSndfileOpenFd(CSOUND *csound, int32_t fd, int32_t mode,
                          SFLIB_INFO *sfinfo, int32_t close_desc);
int32_t csoundSndfileClose(CSOUND *csound, void *sndfile);
int32_t csoundSndfileSetString(CSOUND *csound, void *sndfile, int32_t str_type,
                               const char *str);
const char *csoundSndfileStrError(CSOUND *csound, void *sndfile);
int32_t csoundSndfileCommand(CSOUND *csound, void *handle, int32_t cmd,
                             void *data, int32_t datasize);
#ifdef __cplusplus
}
#endif

#endif  /* __BUILDING_LIBCSOUND && !_CSOUND_PROTO_H */
