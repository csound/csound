/*
    opcode.h:

    Copyright (C) 2024 by Victor Lazzarini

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

#pragma once

#include "csoundCore.h"
#include "aops.h"
#include "engine_clock.h"

typedef struct _opinfo {
  OPDS h;
  OPCODEREF *ref;
} OPINFO;

typedef struct _oprun {
  OPDS h;
  cs_float *args[VARGMAX];
  AUXCH mem;    /* Opcode[] run: slot table, one entry per object and arg,
                   then the arguments of the last call */
  AUXCH slots;  /* Opcode[] run: storage for the split array elements */
  uint64_t serial; /* Opcode[] run: changes when the arguments move */
} OPRUN;

/* run(OpcodeDef, n, ...) creates its objects, then reuses the Opcode[] run
   machinery.  `run` is a scratch OPRUN with a synthetic header, while the
   actual compiler-provided arguments stay in `args`. */
typedef struct _opruncreate {
  OPDS h;
  cs_float *args[VARGMAX];
  OPRUN run;
  OPTXT layout;
  ARRAYDAT objects;
} OPRUNCREATE;

typedef struct _oparray {
  OPDS h;
  ARRAYDAT *r;
  OPCODEREF *ref;
  cs_float  *n;
  cs_float  *ovl;
} OPARRAY;

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __BUILDING_LIBCSOUND
#if defined(_MSC_VER)
#define ORC_THREAD_LOCAL __declspec(thread)
#elif defined(BARE_METAL)
#define ORC_THREAD_LOCAL
#else
#define ORC_THREAD_LOCAL _Thread_local
#endif

static inline void *opcode_registry_mutex(CSOUND *csound) {
  return csound->init_pass_threadlock != NULL ? csound->init_pass_threadlock
                                             : csound->API_lock;
}

/* The registry mutex again, around a short step on what parses and compiles
   share: the macros, the file names, the types. A note that compiles holds it
   already, so nothing longer may run under it and no other lock may come
   between. In plain mode it is the one a performance holds for each block, so
   a compile that asks for it waits long: only a few times in each, please.
   An allocation may fail under it. The jump then gives back each hold taken
   since the call, the init pass or the score read that it lands in began, of
   any instance, and leaves those of the callers. */
typedef struct tables_hold {
  CSOUND *csound;
  void *mutex;
  const void *call;            /* the innermost API_CALL when this was taken */
  const void *compile;         /* the WASI worker's jump context then */
  const void *landing;         /* the innermost init pass's then */
  struct tables_hold *outer;
  int32_t state;
  int32_t first;               /* held for a whole first compile */
  int32_t alloc;               /* alloc_spinlock is held too: a realtime merge */
} TABLES_HOLD;
void compile_tables_lock(CSOUND *csound, TABLES_HOLD *hold);
void compile_tables_unlock(TABLES_HOLD *hold);
/* For the jump: call is the one it lands in, or NULL for exitjmp, and landing
   that of the init pass that takes it first, or NULL. */
void compile_tables_unwind(CSOUND *csound, const void *call,
                           const void *landing);
/* For the score reader's landing: the innermost hold on this thread, and the
   release of each one taken since. */
TABLES_HOLD *compile_tables_current(void);
void compile_tables_unwind_to(const TABLES_HOLD *hold);

/* The first compile builds the engine's own state in place. Until it is done,
   each call that parses or compiles runs alone, with the registry mutex: no
   performance runs yet that could wait for it. begin gives whether end is due. */
int32_t first_compile_begin(CSOUND *csound, TABLES_HOLD *hold);
void first_compile_end(CSOUND *csound, TABLES_HOLD *hold);
/* For what runs between these. A message callback of the first compile can
   compile as well: that one finds instr 0 there. */
int32_t is_first_compile(CSOUND *csound);

/* Around one access to the opcode table or to csound->engineState's variable,
   constant, or string pool. Compiles read these for every name, and add to the
   last two, while a merge adds to them all. Take it last, and call nothing
   under it but the table and the allocator: it does not nest. Whoever changes
   the opcodes or the variables holds the registry mutex as well. */
int32_t live_tables_lock(CSOUND *csound);
void live_tables_unlock(CSOUND *csound, int32_t state);

/* Around a step on the table of definitions (insert.c). */
typedef struct instr_table_hold {
  int32_t instances;           /* the instance lock, which some modes have */
  int32_t state;
} INSTR_TABLE_HOLD;
void instr_table_lock(CSOUND *csound, INSTR_TABLE_HOLD *hold);
void instr_table_unlock(CSOUND *csound, const INSTR_TABLE_HOLD *hold);

/* For csoundLongJmp(): an allocation may fail under the lock. What it said is
   sent once the jump has given back its other locks too: a callback may wait
   for another thread that compiles, or have an error of its own. */
void live_tables_unwind(CSOUND *csound);
void live_tables_send_messages(void);

/* The entry of a compiled opcode. A merge can give one that a note runs the
   entry with a performance pass (restore_perf_getters). */
static inline OENTRY *text_entry(const TEXT *text) {
  return (OENTRY *) LOAD_LINK(text->oentry);
}

/* A UDO's entry can be in use by other compiles when a merge settles its
   rate. */
static inline SUBR entry_perf(const OENTRY *entry) {
#if defined(MSVC)
  return (SUBR) LOAD_LINK(entry->perf);
#elif defined(HAVE_ATOMIC_BUILTIN)
  return __atomic_load_n(&entry->perf, __ATOMIC_RELAXED);
#else
  return entry->perf;
#endif
}

int32_t with_opcode_registry_lock(CSOUND *csound,
                                 int32_t (*work)(CSOUND *, void *), void *data);
OENTRIES *find_opcode_entries(CSOUND *csound, char *shortName);
int32_t add_opcode_defs(CSOUND *csound);
int32_t add_opcode_def(CSOUND *csound, OENTRY *entry);
void opcode_def_namespace_changed(CSOUND *csound, char *name);
int32_t register_udo_entry(CSOUND *csound, const OENTRY *entry, int32_t prepend,
                           struct opcodinfo *info);
#endif

int32_t opcode_info(CSOUND *csound, OPINFO *p);
int32_t opcode_ref(CSOUND *csound, ASSIGN *p);
int32_t opcode_object_info(CSOUND *csound, OPINFO *p);
int32_t opcode_delete(CSOUND *csound, AOP *p);
int32_t create_opcode_simple(CSOUND *csound, AOP *p);
int32_t opcode_delete_array(CSOUND *csound, AOP *p);
int32_t create_opcode_array(CSOUND *csound, OPARRAY *p);
int32_t opcode_object_init(CSOUND *csound, OPRUN *p);
int32_t opcode_object_perf(CSOUND *csound, OPRUN *p);
int32_t opcode_run_perf(CSOUND *csound, OPRUN *p);
int32_t opcode_array_perf(CSOUND *csound, OPRUN *p);
typedef enum {
  OPCODE_COPY_OK = 0,
  OPCODE_COPY_EMPTY = 1,
  OPCODE_COPY_ENDED = 2,
  OPCODE_COPY_CONTEXT = 3,
  OPCODE_COPY_READONLY = 4,
  OPCODE_COPY_BUSY = 5
} OPCODE_COPY_STATUS;

int32_t opcode_dataspace_refcount(OPDS *dataspace);
int32_t opcode_dataspace_incref(OPDS *dataspace);
int32_t opcode_dataspace_decref(OPDS *dataspace);
void opcode_dataspace_setref(OPDS *dataspace, uint32_t count);
void opcode_dataspace_free(CSOUND *csound, OPDS *dataspace);
void opcode_dataspace_release_spare(CSOUND *csound, OPCODEOBJ *obj);
int32_t opcode_dataspace_release(CSOUND *csound, OPCODEOBJ *obj,
                                 int32_t runDeinit);
void opcode_dataspace_reclaim(CSOUND *csound);
void opcode_dataspace_drain(CSOUND *csound);
void opcode_dataspace_unwind_reclaim(CSOUND *csound);
void opcode_native_creator_end(CSOUND *csound, INSDS *creator);
int32_t opcode_native_creator_begin_turnoff(CSOUND *csound, INSDS *creator);
int32_t opcode_native_creator_active(CSOUND *csound, INSDS *creator);
void opcode_native_creator_cancel_turnoff(CSOUND *csound, INSDS *creator);
void opcode_dataspace_release_acquired(CSOUND *csound, OPCODEOBJ *owner,
                                       OPDS *dataspace, int32_t runDeinit);
OPCODE_COPY_STATUS opcode_dataspace_assign_copy(CSOUND *csound,
                                                 OPCODEOBJ *obj,
                                                 OPDS *dataspace, size_t size,
                                                 cs_float **outargp,
                                                 cs_float **inargp,
                                                 uint32_t udo_flag);
void opcode_set_copy_publish_hook(void (*hook)(CSOUND *, OPCODEOBJ *));
void opcode_set_create_publish_hook(void (*hook)(CSOUND *, OPCODEOBJ *));
typedef void (*OPCODE_ACQUIRE_HOOK)(CSOUND *, OPCODEOBJ *, OPDS *);
void opcode_set_acquire_hook(OPCODE_ACQUIRE_HOOK hook);
void opcode_set_reuse_hook(OPCODE_ACQUIRE_HOOK hook);
typedef void (*OPCODE_RECLAIM_HOOK)(CSOUND *, void *);
void opcode_set_reclaim_hook(OPCODE_RECLAIM_HOOK hook);
OPCODE_COPY_STATUS opcode_dataspace_acquire_copy(CSOUND *csound,
                                                 OPCODEOBJ *src, INSDS *ctx,
                                                 OPDS **dataspace,
                                                 size_t *size,
                                                 cs_float ***outargp,
                                                 cs_float ***inargp,
                                                 uint32_t *udo_flag);
OPCODE_COPY_STATUS opcode_copy_value_checked(CSOUND *csound, OPCODEOBJ *dest,
                                             OPCODEOBJ *src, INSDS *ctx);
int32_t context_check(CSOUND *csound, OPDS *dataspace, INSDS *insds);
int32_t opcode_udo_ended(OPCODEOBJ *obj);
/* the opcode objects a run or perf call runs: how many, and each one's
   dataspace */
int32_t opcode_run_count(OPDS *op);
OPDS *opcode_run_dataspace_acquire(CSOUND *csound, OPDS *op, int32_t i);
void opcode_run_dataspace_release(CSOUND *csound, OPDS *dataspace);
int32_t opcode_dataspace_callback_depth(void);
void opcode_dataspace_unwind_to(int32_t depth);
int32_t opcode_array_init(CSOUND *csound, OPRUN *p);
int32_t create_run_init(CSOUND *csound, OPRUNCREATE *p);
int32_t create_run_perf(CSOUND *csound, OPRUNCREATE *p);
int32_t create_run_deinit(CSOUND *csound, OPRUNCREATE *p);
int32_t copy_opcode_obj(CSOUND *csound, ASSIGN *p);
int32_t set_opcode_param(CSOUND *csound, AOP *p);
int32_t get_opcode_output_init(CSOUND *csound, AOP *p);
int32_t get_opcode_output(CSOUND *csound, AOP *p); 

#ifdef __cplusplus
}
#endif
