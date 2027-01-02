/*
  opcode.c: opcode manipulation

  Copyright (C) 1997 John ffitch
  (C) 2005 Istvan Varga
  (C) 2024 V Lazzarini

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
#include "csound_standard_types.h"
#include "arrays.h"
#include "arrays_internal.h"
#include "csound_orc_structs.h"
#include "opcode.h"
#include "engine_clock.h"
#include "pstream.h"
#include "udo.h"
#include <ctype.h>
/* Defined in Engine/csound_orc_semantics.c; declared locally to avoid
   widening the shared semantics header for a single Top/ caller. */
extern OENTRY *resolve_opcode(CSOUND *csound, OENTRIES *entries,
                              char *outArgTypes, char *inArgTypes);
#include "interlocks.h"
#include "find_opcode.h"
#include "prototyp.h"

#if defined(_MSC_VER)
#define OPCODE_THREAD_LOCAL __declspec(thread)
#elif defined(BARE_METAL)
#define OPCODE_THREAD_LOCAL
#else
#define OPCODE_THREAD_LOCAL _Thread_local
#endif

#if defined(MSVC)
#define OPCODE_ATOMIC_LOAD_PTR(var) \
  ((void *) InterlockedCompareExchangePointer((void **) &(var), NULL, NULL))
#define OPCODE_ATOMIC_STORE_PTR(var, val) \
  ((void) InterlockedExchangePointer((void **) &(var), (void *) (val)))
#define OPCODE_ATOMIC_CAS_PTR(var, newVal, oldVal) \
  (InterlockedCompareExchangePointer((void **) &(var), (void *) (newVal), \
                                     (void *) (oldVal)) == (void *) (oldVal))
#define OPCODE_ATOMIC_XCHG_PTR(var, val) \
  ((void *) InterlockedExchangePointer((void **) &(var), (void *) (val)))
#define OPCODE_ATOMIC_CAS_U32(var, newVal, oldVal) \
  (InterlockedCompareExchange((volatile long *) &(var), (long) (newVal), \
                              (long) (oldVal)) == (long) (oldVal))
#elif defined(HAVE_ATOMIC_BUILTIN)
#define OPCODE_ATOMIC_LOAD_PTR(var) __atomic_load_n(&(var), __ATOMIC_SEQ_CST)
#define OPCODE_ATOMIC_STORE_PTR(var, val) \
  ((void) __atomic_store_n(&(var), (val), __ATOMIC_SEQ_CST))
#define OPCODE_ATOMIC_CAS_PTR(var, newVal, oldVal) \
  __atomic_compare_exchange_n(&(var), &(oldVal), (newVal), 0, \
                              __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)
#define OPCODE_ATOMIC_XCHG_PTR(var, val) \
  __atomic_exchange_n(&(var), (val), __ATOMIC_SEQ_CST)
#define OPCODE_ATOMIC_CAS_U32(var, newVal, oldVal) \
  __atomic_compare_exchange_n(&(var), &(oldVal), (newVal), 0, \
                              __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)
#else
#define OPCODE_ATOMIC_LOAD_PTR(var) (var)
#define OPCODE_ATOMIC_STORE_PTR(var, val) ((var) = (val))
#define OPCODE_ATOMIC_CAS_PTR(var, newVal, oldVal) \
  (((var) != (oldVal)) ? 0 : ((var) = (newVal), 1))
#define OPCODE_ATOMIC_XCHG_PTR(var, val) \
  (__extension__ ({ void *opcode_old_ = (void *) (var); (var) = (val); opcode_old_; }))
#define OPCODE_ATOMIC_CAS_U32(var, newVal, oldVal) \
  (((var) != (oldVal)) ? 0 : ((var) = (newVal), 1))
#endif

typedef struct opcode_retired OPCODE_RETIRED;
typedef struct opcode_dataspace_header OPCODE_DATASPACE_HEADER;
typedef struct {
  OPDS *head;
  uint32_t state;
  uint64_t instance_id;
} OPCODE_NATIVE_OWNER_LIST;

#define OPCODE_NATIVE_OWNER_KEY "_csound_native_opcode_objects"
#define OPCODE_INIT_ONLY_NOTE_KEY "_csound_init_only_opcode_note"
#define OPCODE_NATIVE_ENDING 0x80000000u
#define OPCODE_NATIVE_ACTIVE 0x7fffffffu

struct opcode_retired {
  OPCODE_RETIRED *next;
  int32_t kind;
  int32_t runDeinit;
  int32_t freeAfter;
  void *ptr;
};

typedef struct opcode_setp_slot OPCODE_SETP_SLOT;
typedef struct opcode_setp_entry OPCODE_SETP_ENTRY;

struct opcode_setp_slot {
  OPCODE_RETIRED retire;
  OPCODE_SETP_SLOT *next;
  CS_VAR_MEM *storage;
  cs_float *value;
  AUXCH *auxchp;
};

struct opcode_setp_entry {
  OPCODE_RETIRED retire;
  OPCODE_SETP_ENTRY *next;
  OPCODE_SETP_SLOT *slot;
  uint32_t ndx;
};

enum {
  OPCODE_RETIRE_DATASPACE = 1,
  OPCODE_RETIRE_SETP = 2,
  OPCODE_RETIRE_SETP_SLOT = 3,
  OPCODE_RETIRE_NATIVE_DEINIT = 4,
  OPCODE_RETIRE_NATIVE_OWNER = 5
};

enum {
  OPCODE_DATASPACE_RETIRING = 1u,
  OPCODE_DATASPACE_FREED = 2u,
  OPCODE_DATASPACE_RUN_DEINIT = 4u,
  OPCODE_DATASPACE_FREE_AFTER = 8u,
  OPCODE_DATASPACE_DEINIT_STARTED = 16u,
  OPCODE_DATASPACE_FREE_WAIT = 32u
};

typedef struct {
  OPDS *dataspace;
  cs_float **outargp;
  cs_float **inargp;
  size_t size;
  uint32_t udo_flag;
} OPCODE_SNAPSHOT;

static OPCODE_THREAD_LOCAL int32_t opcode_reclaiming;
static OPCODE_THREAD_LOCAL CSOUND *opcode_reclaim_csound;
/* Nodes taken from the queue but not yet freed must survive LongJmp. */
static OPCODE_THREAD_LOCAL OPCODE_RETIRED *opcode_reclaim_pending;
static OPCODE_THREAD_LOCAL OPCODE_RETIRED *opcode_reclaim_deferred;
static OPCODE_THREAD_LOCAL OPDS *opcode_native_deinit_current;
static volatile long opcode_acquire_readers;
static OPCODE_ACQUIRE_HOOK opcode_acquire_hook;
static OPCODE_ACQUIRE_HOOK opcode_reuse_hook;
static void (*opcode_copy_publish_hook)(CSOUND *, OPCODEOBJ *);
static void (*opcode_create_publish_hook)(CSOUND *, OPCODEOBJ *);
static OPCODE_RECLAIM_HOOK opcode_reclaim_hook;

void opcode_set_reclaim_hook(OPCODE_RECLAIM_HOOK hook) {
  opcode_reclaim_hook = hook;
}

void opcode_set_acquire_hook(OPCODE_ACQUIRE_HOOK hook) {
  opcode_acquire_hook = hook;
}

void opcode_set_reuse_hook(OPCODE_ACQUIRE_HOOK hook) {
  opcode_reuse_hook = hook;
}

void opcode_set_copy_publish_hook(void (*hook)(CSOUND *, OPCODEOBJ *)) {
  opcode_copy_publish_hook = hook;
}

void opcode_set_create_publish_hook(void (*hook)(CSOUND *, OPCODEOBJ *)) {
  opcode_create_publish_hook = hook;
}

static void opcode_acquire_readers_enter(void) {
  ATOMIC_INCR(opcode_acquire_readers);
}

static void opcode_acquire_readers_leave(void) {
  ATOMIC_DECR(opcode_acquire_readers);
}

void opcode_dataspace_free(CSOUND *csound, OPDS *dataspace);
static void opcode_dataspace_free_now(CSOUND *csound, OPDS *dataspace);
static OPCODE_DATASPACE_HEADER *opcode_dataspace_header(OPDS *dataspace);
static void opcode_setp_storage_free(CSOUND *csound, CS_VAR_MEM *storage,
                                      AUXCH *auxchp);
static void opcode_setp_slot_free(CSOUND *csound, OPCODE_SETP_SLOT *slot);
static void opcode_dataspace_free_setp(CSOUND *csound, OPDS *dataspace);
static void opcode_dataspace_retire_stale_slots(CSOUND *csound,
                                                 OPDS *dataspace);
static void opcode_native_end(CSOUND *csound, OPDS *dataspace,
                              int32_t creatorTurnoff);
static void opcode_native_unlink_creator_locked(OPDS *dataspace);
static int32_t opcode_dataspace_drop_owner(CSOUND *csound, OPCODEOBJ *owner,
                                            OPDS *dataspace,
                                            int32_t runDeinit);
static int32_t opcode_dataspace_decref_cas(OPDS *dataspace);
static void opcode_dataspace_release_last(CSOUND *csound, OPCODEOBJ *owner,
                                           OPDS *dataspace, int32_t runDeinit);
static int32_t opcode_dataspace_needs_rebind(OPDS *dataspace);
static int32_t opcode_dataspace_is_udo(OPDS *dataspace);
static void opcode_dataspace_set_binding(OPDS *dataspace,
                                          cs_float **outargs,
                                          cs_float **inargs);
static void opcode_dataspace_set_binding_owner(OPDS *dataspace,
                                                INSDS *owner);
static void opcode_dataspace_invalidate_binding(OPDS *dataspace);
static void opcode_dataspace_release_binding_owner(OPDS *dataspace);
static int32_t opcode_dataspace_binding_matches(OPDS *dataspace,
                                                 const INSDS *caller);
static void opcode_snapshot_from_dataspace(OPCODE_SNAPSHOT *snap,
                                            OPDS *dataspace);

static void opcode_retired_push(CSOUND *csound, OPCODE_RETIRED *node) {
  void *head;
  if(node == NULL) return;
  do {
    head = OPCODE_ATOMIC_LOAD_PTR(csound->opcode_retired_head);
    node->next = (OPCODE_RETIRED *) head;
  } while(!OPCODE_ATOMIC_CAS_PTR(csound->opcode_retired_head, node, head));
}

static OPCODE_RETIRED *opcode_retired_take(CSOUND *csound) {
  return (OPCODE_RETIRED *) OPCODE_ATOMIC_XCHG_PTR(
    csound->opcode_retired_head, NULL);
}

static void opcode_retired_repush(CSOUND *csound, OPCODE_RETIRED *list) {
  while(list != NULL) {
    OPCODE_RETIRED *next = list->next;
    opcode_retired_push(csound, list);
    list = next;
  }
}

/* Print opcodes in system */
/* John ffitch -- 26 Jan 97 */
/*  4 april 02 -- ma++ */
/*  restructure to retrieve externally  */
/* And suppressing deprecated Oct 2015 -- JPff */
static int opcode_cmp_func(const void *a, const void *b) {
  opcodeListEntry *ep1 = (opcodeListEntry *)a;
  opcodeListEntry *ep2 = (opcodeListEntry *)b;
  int32_t retval;

  if ((retval = strcmp(ep1->opname, ep2->opname)) != 0)
    return retval;
  if ((retval = strcmp(ep1->outypes, ep2->outypes)) != 0)
    return retval;
  if ((retval = strcmp(ep1->intypes, ep2->intypes)) != 0)
    return retval;
  if (ep1 < ep2)
    return -1;
  if (ep1 > ep2)
    return 1;

  return 0;
}

static int32_t opcode_name_listed(const char *opname, int32_t synthetic) {
  if (opname == NULL || opname[0] == '\0')
    return 0;
  if (isalpha((unsigned char) opname[0]))
    return 1;
  return synthetic && opname[0] == '#' && opname[1] == '#';
}

static int32_t new_opcode_list(CSOUND *csound, opcodeListEntry **lstp,
                               int32_t synthetic) {
  void *lst = NULL;
  OENTRY *ep;
  char *s;
  size_t nBytes = (size_t)0;
  int32_t i, cnt = 0;
  CONS_CELL *head, *items, *temp;

  (*lstp) = NULL;
  if (UNLIKELY(csound->opcodes == NULL))
    return -1;

  int32_t state = live_tables_lock(csound); /* a parse may add some */
  head = items = cs_hash_table_values(csound, csound->opcodes);

  /* count the number of opcodes, and bytes to allocate */
  while (items != NULL) {
    temp = items->value;
    while (temp != NULL) {
      ep = temp->value;
      if (opcode_name_listed(ep->opname, synthetic) &&
          ep->outypes != NULL && ep->intypes != NULL) {
        cnt++;
#ifdef JPFF
        if (strchr(ep->intypes, 'x'))
          printf("%s, type %d %s -> %s\n", ep->opname,
                 (ep->init && ep->perf ? 3
                  : ep->init           ? 1
                                       : 2) ep->intypes,
                 ep->outypes);
#endif
        nBytes += sizeof(opcodeListEntry);
        for (i = 0; ep->opname[i] != '\0' && ep->opname[i] != '.'; i++)
          ;
        nBytes += (size_t)i;
        nBytes += strlen(ep->outypes);
        nBytes += strlen(ep->intypes);
        nBytes += 3; /* for null characters */
      }
      temp = temp->next;
    }
    items = items->next;
  }
  nBytes += sizeof(opcodeListEntry);
  /* allocate memory for opcode list */
  lst = csound->Malloc(csound, nBytes);
  if (UNLIKELY(lst == NULL)) {
    live_tables_unlock(csound, state);
    return CSOUND_MEMORY;
  }
  (*lstp) = (opcodeListEntry *)lst;
  /* store opcodes in list */
  items = head;
  s = (char *)lst + ((int32_t)sizeof(opcodeListEntry) * (cnt + 1));
  cnt = 0;
  while (items != NULL) {
    temp = items->value;
    while (temp != NULL) {
      ep = temp->value;

      if (opcode_name_listed(ep->opname, synthetic) &&
          ep->outypes != NULL && ep->intypes != NULL) {
        for (i = 0; ep->opname[i] != '\0' && ep->opname[i] != '.'; i++)
          s[i] = ep->opname[i];
        s[i++] = '\0';
        ((opcodeListEntry *)lst)[cnt].opname = s;
        s += i;
        strcpy(s, ep->outypes);
        ((opcodeListEntry *)lst)[cnt].outypes = s;
        s += ((int32_t)strlen(ep->outypes) + 1);
#ifdef JPFF
        if (strlen(ep->outypes) == 0)
          printf("***potential WI opcode %s\n", ep->opname);
#endif
        strcpy(s, ep->intypes);
        ((opcodeListEntry *)lst)[cnt].intypes = s;
        s += ((int32_t)strlen(ep->intypes) + 1);
        ((opcodeListEntry *)lst)[cnt].flags = ep->flags;
        ((opcodeListEntry *)lst)[cnt].deprecated =
          ep->deprecated ? ep->deprecated : ((ep->flags & _QQ) ? 1 : 0);
        ((opcodeListEntry *)lst)[cnt].callbacks =
          (ep->init ? 1 : 0) | (ep->perf ? 2 : 0) | (ep->deinit ? 4 : 0);
        cnt++;
      }
      temp = temp->next;
    }
    items = items->next;
  }
  ((opcodeListEntry *)lst)[cnt].opname = NULL;
  ((opcodeListEntry *)lst)[cnt].outypes = NULL;
  ((opcodeListEntry *)lst)[cnt].intypes = NULL;
  ((opcodeListEntry *)lst)[cnt].flags = 0;
  ((opcodeListEntry *)lst)[cnt].deprecated = 0;
  ((opcodeListEntry *)lst)[cnt].callbacks = 0;

  cs_cons_free(csound, head);
  live_tables_unlock(csound, state);

  /* sort list */
  qsort(lst, (size_t)cnt, sizeof(opcodeListEntry), opcode_cmp_func);

  /* return the number of opcodes */
  return cnt;
}

/**
 * Gets an alphabetically sorted list of all opcodes.
 * Should be called after externals are loaded by csoundCompile().
 * Returns the number of opcodes, or a negative error code on failure.
 * Make sure to call csoundDisposeOpcodeList() when done with the list.
 */

 int32_t csoundNewOpcodeList(CSOUND *csound, opcodeListEntry **lstp) {
  return new_opcode_list(csound, lstp, 0);
}

 void csoundDisposeOpcodeList(CSOUND *csound, opcodeListEntry *lst) {
  csound->Free(csound, lst);
}

void list_opcodes(CSOUND *csound, int32_t level) {
  opcodeListEntry *lst;
  const char *sp = "                    "; /* length should be 20 */
  int32_t j, k;
  int32_t cnt, len = 0, xlen = 0;
  int32_t count = 0;
  int32_t show_callbacks = (level & 2) != 0;
  int32_t show_synthetic = (level & 4) != 0;
  int32_t show_variants = show_callbacks || show_synthetic ||
                          (level & 1) != 0;

  cnt = new_opcode_list(csound, &lst, show_synthetic);
  if (UNLIKELY(cnt <= 0)) {
    csound->ErrorMsg(csound, Str("Error creating opcode list"));
    csoundDisposeOpcodeList(csound, lst);
    return;
  }

  for (j = 0, k = -1; j < cnt; j++) {

    //continue;
    if (!show_variants) { /* Print in 4 columns */
      if (j > 0 && strcmp(lst[j - 1].opname, lst[j].opname) == 0)
        continue;
      if ((lst[j].flags & _QQ) != 0 || lst[j].deprecated) {
        // printf("dropping %s\n", lst[j].opname);
        continue;
      }
      k++;
      xlen = 0;
      if (!(k & 3))
        csound->Message(csound, "\n");
      else {
        if (len > 19) {
          xlen = len - 19;
          len = 19;
        }
        csound->Message(csound, "%s", sp + len);
      }
      csound->Message(csound, "%s", lst[j].opname);
      len = (int32_t)strlen(lst[j].opname) + xlen;
    } else {
      char *ans = lst[j].outypes, *arg = lst[j].intypes;
      if ((lst[j].flags & _QQ) != 0 || lst[j].deprecated) {
        // printf("dropping %s\n", lst[j].opname);
        continue;
      }
      csound->Message(csound, "%s", lst[j].opname);
      len = (int32_t)strlen(lst[j].opname);
      if (len > 11) {
        xlen = len - 11;
        len = 11;
      }
      csound->Message(csound, "%s", sp + (len + 8));
      if (ans == NULL || *ans == '\0')
        ans = "(null)";
      if (arg == NULL || *arg == '\0')
        arg = "(null)";
      csound->Message(csound, "%s", ans);
      len = (int32_t)strlen(ans) + xlen;
      len = (len < 11 ? len : 11);
      xlen = 0;
      csound->Message(csound, "%s", sp + (len + 8));
      csound->Message(csound, "%s", arg);
      if (show_callbacks) {
        char cbs[4];
        int32_t ncb = 0;
        if (lst[j].callbacks & 1)
          cbs[ncb++] = 'i';
        if (lst[j].callbacks & 2)
          cbs[ncb++] = 'k';
        if (lst[j].callbacks & 4)
          cbs[ncb++] = 'd';
        cbs[ncb] = '\0';
        if (ncb > 0) {
          len = (int32_t)strlen(arg);
          if (len > 11)
            len = 11;
          csound->Message(csound, "%s", sp + (len + 8));
          csound->Message(csound, "%s", cbs);
        }
      }
      csound->Message(csound, "\n");
    }
    count++;
  }
  csound->Message(csound, "\n");
  csound->Message(csound, Str("%d opcodes\n\n"), count);
  csoundDisposeOpcodeList(csound, lst);
}

/* The type pool stores struct names as :Name; */
static void print_type_name(CSOUND *csound, const char *name) {
  size_t len = strlen(name);
  if (len > 2 && name[0] == ':' && name[len - 1] == ';')
    csound->Message(csound, "%.*s", (int)(len - 2), name + 1);
  else
    csound->Message(csound, "%s", name);
}

/* Print the user-defined types known to this Csound, in orchestra syntax */
void list_structs(CSOUND *csound) {
  const CS_TYPE_ITEM *item;
  int32_t count = 0;

  for (item = LOAD_LINK(csound->typePool->head); item != NULL;
       item = LOAD_LINK(item->next)) {
    const CS_TYPE *type = item->cstype;
    const CONS_CELL *member;
    if (!type->userDefinedType)
      continue;
    csound->Message(csound, "struct ");
    print_type_name(csound, type->varTypeName);
    csound->Message(csound, " ");
    for (member = type->members; member != NULL; member = member->next) {
      const CS_VARIABLE *var = (const CS_VARIABLE *)member->value;
      csound->Message(csound, "%s:", var->varName);
      if (var->varType == &CS_VAR_TYPE_ARRAY) {
        int32_t dimensions = var->dimensions > 0 ? var->dimensions : 1;
        print_type_name(csound, var->subType->varTypeName);
        while (dimensions-- > 0)
          csound->Message(csound, "[]");
      } else {
        print_type_name(csound, var->varType->varTypeName);
      }
      if (member->next != NULL)
        csound->Message(csound, ", ");
    }
    csound->Message(csound, "\n");
    count++;
  }
  csound->Message(csound, "\n");
  csound->Message(csound, Str("%d structs\n\n"), count);
}

/**
 * Opcodes for OpcodeDef and Opcode types
 *
 **/
struct oentries *find_opcode2(CSOUND *, char *);
void *find_or_add_constant(CSOUND *csound, CS_HASH_TABLE *constantsPool,
                           const char *name, cs_float value);

/** exclude some names
 */
static int32_t  check_name(const char *name) {
  const char *exs[] = { "in", "out", "xin", "xout",
                        "instr", "endin", "opcode", "endop",
                        "pset", "subinstr", "goto", "igoto",
                        "cigoto", "ckgoto", "cggoto", "reinit",
                        "timout","kgoto", "declare","setksmps",
                        "oversample", "undersample", "create",
                        "delete", "rigoto", "rireturn", "tigoto",
                        "passign",
                        ""};
  int i = 0;
  for(i = 0; *exs[i] != '\0'; i++)
    if(strcmp(exs[i], name) == 0) return NOTOK;
  return OK;
}

/** check opcodes without any inputs or *only* optional inputs
 */
static int32_t check_oentry(OENTRY *ep) {
  const char *types = LOAD_LINK(ep->intypes);
  if(types &&
     *types != 'o' &&
     *types != 'p' &&
     *types != 'q' &&
     *types != 'h' &&
     *types != 'j' &&
     *types != 'v' &&
     *types != 'O' &&
     *types != 'J' &&
     *types != 'V' &&
     *types != 'P' &&
     *types != '\0'
     )
    return 1;
  else return 0;
}

CS_VARIABLE *add_global_variable(CSOUND *csound, ENGINE_STATE *engineState,
                                 const CS_TYPE *type, char *name,
                                 const void *typeArg);

/* Never unwind past a held lock on a WASI worker. */
static int32_t hold_compile_jump(CSOUND *csound) {
#ifdef CSOUND_WASI_REALTIME
  CSOUND_WASI_COMPILE_JUMP *compile = csoundWasiCompileJumpContext(csound);
  if (compile != NULL) {
    int32_t state = compile->enabled;
    compile->enabled = 0;
    return state;
  }
#else
  IGN(csound);
#endif
  return 0;
}

static void release_compile_jump(CSOUND *csound, int32_t state) {
#ifdef CSOUND_WASI_REALTIME
  CSOUND_WASI_COMPILE_JUMP *compile = csoundWasiCompileJumpContext(csound);
  if (compile != NULL)
    compile->enabled = state;
#else
  IGN(csound);
  IGN(state);
#endif
}

static void *compile_jump_of(CSOUND *csound) {
#ifdef CSOUND_WASI_REALTIME
  return csoundWasiCompileJumpContext(csound);
#else
  IGN(csound);
  return NULL;
#endif
}

static ORC_THREAD_LOCAL TABLES_HOLD *tables_hold; /* the innermost */

void compile_tables_lock(CSOUND *csound, TABLES_HOLD *hold) {
  hold->csound = csound;
  hold->first = 0;
  hold->alloc = 0;
  hold->compile = compile_jump_of(csound);
  hold->state = hold_compile_jump(csound);
  hold->mutex = opcode_registry_mutex(csound);
  hold->call = api_call_current();
  hold->landing = init_landing_current();
  if (hold->mutex != NULL)
    csoundLockMutex(hold->mutex);
  hold->outer = tables_hold;
  tables_hold = hold;
}

void compile_tables_unlock(TABLES_HOLD *hold) {
  tables_hold = hold->outer;
  if (hold->alloc)
    csoundSpinUnLock(&hold->csound->alloc_spinlock);
  if (hold->mutex != NULL)
    csoundUnlockMutex(hold->mutex);
  release_compile_jump(hold->csound, hold->state);
}

void compile_tables_unwind(CSOUND *csound, const void *call,
                           const void *landing) {
  /* a WASI worker's compile takes its jumps itself */
  const void *compile = compile_jump_of(csound);
  /* a call or a landing tells its holds apart, whichever instance's they are */
  const int32_t any = call != NULL || landing != NULL;
  while (tables_hold != NULL && (any || tables_hold->csound == csound) &&
         (call == NULL || tables_hold->call == call) &&
         (landing == NULL || tables_hold->landing == landing) &&
         (compile == NULL || tables_hold->compile == compile))
    compile_tables_unlock(tables_hold);
}

TABLES_HOLD *compile_tables_current(void) {
  return tables_hold;
}

void compile_tables_unwind_to(const TABLES_HOLD *hold) {
  while (tables_hold != NULL && tables_hold != hold)
    compile_tables_unlock(tables_hold);
}

int32_t first_compile_begin(CSOUND *csound, TABLES_HOLD *hold) {
  if (ATOMIC_GET(csound->firstCompileDone))
    return 0;
  /* a message callback of the first one compiles too */
  for (TABLES_HOLD *outer = tables_hold; outer != NULL; outer = outer->outer) {
    if (outer->first && outer->csound == csound)
      return 0;
  }
  compile_tables_lock(csound, hold);
  if (ATOMIC_GET(csound->firstCompileDone)) {
    compile_tables_unlock(hold);
    return 0;
  }
  hold->first = 1;
  return 1;
}

int32_t is_first_compile(CSOUND *csound) {
  return !ATOMIC_GET(csound->firstCompileDone) && csound->instr0 == NULL;
}

void first_compile_end(CSOUND *csound, TABLES_HOLD *hold) {
  if (csound->instr0 != NULL)
    ATOMIC_SET(csound->firstCompileDone, 1);
  compile_tables_unlock(hold);
}

static ORC_THREAD_LOCAL CSOUND *live_tables_holder;
static ORC_THREAD_LOCAL int32_t live_tables_state; /* what its unlock restores */
static ORC_THREAD_LOCAL int32_t live_tables_messages; /* a jump has them to send */

/* A message sent in here, such as that memory ran out, waits for the unlock: a
   callback may compile, and the lock is not recursive. */
int32_t live_tables_lock(CSOUND *csound) {
  int32_t state = hold_compile_jump(csound);
  message_defer_begin();
  csoundSpinLock(&csound->spinlock1);
  live_tables_holder = csound;
  live_tables_state = state;
  return state;
}

static void live_tables_release(CSOUND *csound, int32_t state) {
  live_tables_holder = NULL;
  csoundSpinUnLock(&csound->spinlock1);
  release_compile_jump(csound, state);
}

void live_tables_unlock(CSOUND *csound, int32_t state) {
  live_tables_release(csound, state);
  message_defer_end();
}

void live_tables_unwind(CSOUND *csound) {
  if (live_tables_holder == csound) {
    live_tables_release(csound, live_tables_state);
    live_tables_messages = 1;
  }
}

void live_tables_send_messages(void) {
  if (live_tables_messages) {
    live_tables_messages = 0;
    message_defer_end();
  }
}

int32_t with_opcode_registry_lock(CSOUND *csound,
                                  int32_t (*work)(CSOUND *, void *), void *data) {
  if (opcode_registry_mutex(csound) == NULL)
    return work(csound, data);
  TABLES_HOLD hold;
  int32_t result;
#ifdef CSOUND_WASI_REALTIME
  if (csoundWasiIsWorkerThread()) { /* the lock keeps its jumps off */
    compile_tables_lock(csound, &hold);
    result = work(csound, data);
    compile_tables_unlock(&hold);
    return result;
  }
#endif
  API_CALL call;
  if (note_init_runs(csound))
    api_call_begin(csound, &call);
  else
    api_call_catch(csound, &call);
  /* Locked inside the call: a jump to it then gives the lock back before it
     sends what was said under the live tables' one. */
  if (setjmp(call.target) == 0) {
    compile_tables_lock(csound, &hold);
    result = work(csound, data);
    compile_tables_unlock(&hold);
  } else
    result = CSOUND_ERROR;
  api_call_end(&call);
  return result;
}

void opcode_def_namespace_changed(CSOUND *csound, char *name) {
  if (*name == '_')
    name++;
  if (isalpha((unsigned char)*name) && name[1] != '\0' &&
      check_name(name) == OK) {
    int32_t state = live_tables_lock(csound);
    void *entries = cs_hash_table_get(csound, csound->opcodes, name);
    live_tables_unlock(csound, state);
    if (entries != NULL)
      ATOMIC_INCR(csound->opcode_def_generation);
  }
}

static void publish_opcode_entries(CSOUND *csound, const char *name,
                                   OPCODEREF *dest, OENTRIES *entries) {
#ifdef CSOUND_WASI_REALTIME
  /* Copies in orchestra variables share this array even after parse failure. */
  csoundWasiReleaseAllocation(csound, entries);
#endif
  dest->entries = entries;
  if (strcmp(name, "init") == 0)
    csound->published_init_entries = entries;
}

/** This function takes an OENTRY and adds a corresponding
 *   OpcodeDef global var, if the variable does not exist.
 *   skipping the ones with non-alphabetic names
 */
int32_t add_opcode_def(CSOUND *csound, OENTRY *ep) {
  char *name = get_opcode_short_name(csound, ep->opname);
  const CS_TYPE *type = &CS_VAR_TYPE_OPCODEREF;
  int32_t result = OK;
  if (isalpha((unsigned char)*name) && name[1] != '\0' &&
      check_name(name) == OK) {
    size_t size = strlen(name) + 2;
    char *varName = csound->Calloc(csound, size);
    // add underscore to opcodes with no inputs
    CS_VARIABLE *var;
    snprintf(varName, size, check_oentry(ep) ? "%s" : "_%s", name);
    if ((var = csoundFindVariableWithName(csound, csound->engineState.varPool,
                                          varName)) == NULL) {
      // printf("var: %s \n", varName);
      // create new variable
      var = add_global_variable(csound, &csound->engineState, type, varName,
                              NULL);
      if (var != NULL)
        ((OPCODEREF *)&var->memBlock->value)->readonly = 1;
    }
    csound->Free(csound, varName);
    /* A global of the orchestra's own with this name shadows the opcode: it
       is not an opcode reference, and is not to be written as one. */
    if (var != NULL && var->varType == type) {
      OPCODEREF *dest = (OPCODEREF *) &var->memBlock->value;
      if (dest->readonly) {
        OENTRIES *entries = find_opcode_entries(csound, name);
        if (dest->entries == NULL || dest->entries->count != entries->count ||
            memcmp(dest->entries->entries, entries->entries,
                   entries->count * sizeof(OENTRY *)) != 0) {
          publish_opcode_entries(csound, name, dest, entries);
        } else {
          csound->Free(csound, entries);
        }
      }
    } else if (var == NULL) {
      csound->Warning(csound, Str("could not create opcode ref for %s\n"), name);
      result = NOTOK;
    }
  }
  if (name != ep->opname)
    csound->Free(csound, name);
  return result;
}

/**
 * this function looks at all opcodes in the system
 * and creates read-only variables for all opcodes
 * skipping the ones with non-alphabetic names
 * Variables are initialised to the OENTRIES found.
 */
static int32_t scan_opcode_defs(CSOUND *csound, void *data) {
  CONS_CELL **values = data;
  long generation = ATOMIC_GET(csound->opcode_def_generation);
  if (generation == ATOMIC_GET(csound->opcode_def_scanned_generation))
    return OK;
  *values = cs_hash_table_values(csound, csound->opcodes);
  int32_t result = OK;
  for (CONS_CELL *cell = *values; cell != NULL; cell = cell->next) {
    CONS_CELL *entries = cell->value;
    if (add_opcode_def(csound, entries->value) != OK) {
      result = NOTOK;
      break;
    }
  }
  if (result == OK && generation == ATOMIC_GET(csound->opcode_def_generation))
    ATOMIC_SET(csound->opcode_def_scanned_generation, generation);
  return result;
}

int32_t add_opcode_defs(CSOUND *csound) {
#if defined(MSVC) || defined(HAVE_ATOMIC_BUILTIN)
  if (ATOMIC_GET(csound->opcode_def_generation) ==
      ATOMIC_GET(csound->opcode_def_scanned_generation))
    return OK;
#endif
  CONS_CELL *values = NULL;
  int32_t result = with_opcode_registry_lock(csound, scan_opcode_defs, &values);
  cs_cons_free(csound, values);
  return result;
}

/**
 * create opcodeRef from an opcode name
 *
 * opcoderef opname:s
 */
static int32_t lookup_opcode_ref(CSOUND *csound, void *data) {
  ASSIGN *p = data;
  STRINGDAT *str = (STRINGDAT *) p->a;
  char *name = get_opcode_short_name(csound, str->data);
  OENTRIES *entries = find_opcode_entries(csound, name);
  int32_t found = entries->count != 0;
  if (found)
    publish_opcode_entries(csound, name, (OPCODEREF *)p->r, entries);
  else
    csound->Free(csound, entries);
  if (name != str->data)
    csound->Free(csound, name);
  return found ? OK : NOTOK;
}

int32_t opcode_ref(CSOUND *csound, ASSIGN *p) {
  STRINGDAT *str = (STRINGDAT *) p->a;
  if ((str->data[0] == '\0' || isdigit((unsigned char)str->data[0])) ||
      with_opcode_registry_lock(csound, lookup_opcode_ref, p) != OK)
    return csound->InitError(csound, Str("could not find opcode %s\n"), str->data);
  return OK;
}

/**
 * print info on OpcodeDef (overloads, types)
 *
 * opcodeinfo opc:OpcodeDef
 */
int32_t opcode_info(CSOUND *csound, OPINFO *p) {
  if (p->ref == NULL || p->ref->entries == NULL ||
      p->ref->entries->count <= 0 || p->ref->entries->entries[0] == NULL) {
    return csound->InitError(csound, Str("uninitialized OpcodeDef\n"));
  }
  OENTRY *ep = p->ref->entries->entries[0];
  int n, nep = p->ref->entries->count;
  char *shortName = get_opcode_short_name(csound, ep->opname);
  csound->Message(csound, Str("%s: %d overloads\n"),
                  shortName,
                  nep);
  if (shortName != ep->opname) {
    csound->Free(csound, shortName);
  }
  for(n = 0; n < nep; n++) {
    ep = p->ref->entries->entries[n];
    csound->Message(csound, Str("(%d)\t%s\tout-types: %s\tin-types: %s\n"),
                    n, ep->opname, LOAD_LINK(ep->outypes), LOAD_LINK(ep->intypes));
  }
  return OK;
}



/**
 * Set a constant (for optional arguments)
 */
static cs_float *set_constant(CSOUND *csound, const char *name, cs_float value) {
  return (cs_float *)
    ((char *)find_or_add_constant(csound, csound->engineState.constantsPool,
                          name, value) + CS_VAR_TYPE_OFFSET);
}

/**
 * Check arg type directly or from types list
 * an argument the call did not give is NULL, and has no type
 */
static const CS_TYPE *check_arg_type(void *arg, const CS_TYPE **types, int32_t n) {
  if(types == NULL)
  return arg != NULL ? csoundGetTypeForArg(arg) : NULL;
  else return types[n];
}

static void opcode_dataspace_publish_binding(OPCODEOBJ *obj, OPDS *dataspace,
                                             INSDS *binder,
                                             cs_float **outargs,
                                             cs_float **inargs) {
  opcode_dataspace_set_binding(dataspace, outargs, inargs);
  opcode_dataspace_set_binding_owner(dataspace, binder);
  if(OPCODE_ATOMIC_LOAD_PTR(obj->dataspace) == dataspace) {
    OPCODE_ATOMIC_STORE_PTR(obj->outargp, outargs);
    OPCODE_ATOMIC_STORE_PTR(obj->inargp, inargs);
  }
}

/**
 * whether type is the one a long name in a type list names: name is the
 * text between the ':' and the ';', len its length. A struct type's own
 * name is the long name ":Name;", a builtin type's the bare name
 */
static int32_t is_named_type(const CS_TYPE *type, const char *name, size_t len) {
  const char *t = type->varTypeName;
  size_t tlen = strlen(t);
  if(tlen > 2 && t[0] == ':' && t[tlen-1] == ';') {
    t++;
    tlen -= 2;
  }
  return tlen == len && strncmp(t, name, len) == 0;
}


/**
 * Set up arguments for opcode using OENTRY type lists
 * check every out and in arg and connect it
 * if types == NULL, check arg directly for type
 * expects inargs to follow outargs + 1 skip (for obj arg)
 * returns an error if args do not match
 */
typedef struct {
  cs_float *out[VARGMAX];
  cs_float *in[VARGMAX];
  cs_float **outBase;
  cs_float **inBase;
  int32_t outCount;
  int32_t inCount;
} OPCODE_ARGPLAN;

static uint32_t input_slots(const char *types, uint32_t given);

static int32_t setup_args_plan(CSOUND *csound, OPCODEOBJ *obj, OPDS *h, cs_float *args[],
                    const CS_TYPE **cstypes, int32_t no, int32_t ni,
                    OPCODE_SNAPSHOT *snap, OPCODE_ARGPLAN *plan){
  OPDS *dataspace;
  uint32_t udo_flag;
  TEXT *t;
  OENTRY *ep;
  char *opname;
  char *types;
  const CS_TYPE *argtype;
  int32_t n = 0, opt = 0;
  int32_t  len, i = 0;
  cs_float **outargs;
  cs_float **inargs;
  /* Not cleared, which would cost more than the rest of a rebind: every slot
     up to the final counts is set below, and only those are read. */
  cs_float *outTmp[VARGMAX];
  cs_float *inTmp[VARGMAX];
  uint32_t inSlots;
  (void) obj;
  (void) h;
  dataspace = snap->dataspace;
  udo_flag = snap->udo_flag;
  t = &(dataspace->optext->t);
  ep = t->oentry;
  opname = ep->opname;
  if(udo_flag) {
    // udo args located at the end of udo struct
    UOPCODE *udo = (UOPCODE *) dataspace;
    outargs = udo->ar;
  } else {
    // opcode args located after OPDS struct
    outargs = (cs_float **) (dataspace + 1);
  }
  inSlots = input_slots(LOAD_LINK(ep->intypes), (uint32_t) ni);
  if((uint32_t) no > VARGMAX || inSlots > VARGMAX) {
    csound->Message(csound,
                    Str("%s argument list too large for transactional bind\n"),
                    opname);
    return NOTOK;
  }
  // out args first
  types = LOAD_LINK(ep->outypes);
  while(*types != '\0') {
    // deal with multipe out args first
    if(*types == '*') {
      // expecting only a single char here
      // connect all args: with none, the opcode keeps one empty slot (as
      // oprun_args reads it), and the inputs follow either way
      for(;n < no; n++) outTmp[i++] = args[n];
      if(i == 0) outTmp[i++] = NULL;
      break;
    }
    // other multi output args have one letter
    // per optional output, indicating size
    // of output pointer array
    else if(*types == 'm') {
      // get the size of output array: one slot per letter left, after
      // the i slots of the outputs before them
      len = i + (int32_t) strlen(types);
      for(; i < len; i++) {
        if(n < no) {
          argtype = check_arg_type(args[n], cstypes, n);
          // if output arg exists, try to connect it
          if(argtype != &CS_VAR_TYPE_A) {
            csound->Message(csound, Str("%s outarg %d, expected type: "
                            "%s, got: %s\n"), opname, i+1,CS_VAR_TYPE_A.varTypeName,
                            argtype->varTypeName);
            return NOTOK;
          }
          outTmp[i] = args[n++];
        } else // otherwise set it to NULL
          outTmp[i] = NULL;
      }
      break; // no further output expected
    }
    // same for all other multi output types
    else if(*types == 'z') {
      len = i + (int32_t) strlen(types);
      for(; i < len; i++) {
        if(n < no) {
          argtype = check_arg_type(args[n], cstypes, n);
          if(argtype != &CS_VAR_TYPE_K){
            csound->Message(csound, Str("%s outarg %d, expected type: "
                            "%s, got: %s\n"), opname, i+1, CS_VAR_TYPE_K.varTypeName,
                            argtype->varTypeName);
            return NOTOK;
          }
          outTmp[i] = args[n++];
        } else outTmp[i] = NULL;
      }
      break;
    }
    else if(*types == 'I') {
      // 'I' = variable count of i-rate scalar outputs; semantics allows i or S
      // to support passign and similar opcodes that can write numbers or strings
      len = i + (int32_t) strlen(types);
      for(; i < len; i++) {
        if(n < no) {
          argtype = check_arg_type(args[n], cstypes, n);
          if(argtype != &CS_VAR_TYPE_I && argtype != &CS_VAR_TYPE_S &&
             argtype != &CS_VAR_TYPE_P){
            csound->Message(csound, Str("%s outarg %d, expected type: %s or %s, got: %s\n"),
                            opname, i+1, CS_VAR_TYPE_I.varTypeName, CS_VAR_TYPE_S.varTypeName,
                            argtype->varTypeName);
            return NOTOK;
          }
          outTmp[i] = args[n++];
        } else {
          outTmp[i] = NULL;
        }
      }
      break;
    }
    else if(*types == 'X') {
      len = i + (int32_t) strlen(types);
      for(; i < len; i++) {
        if(n < no) {
          argtype = check_arg_type(args[n], cstypes, n);
          if(argtype != &CS_VAR_TYPE_A && argtype != &CS_VAR_TYPE_K &&
             argtype != &CS_VAR_TYPE_I && argtype != &CS_VAR_TYPE_P){
            csound->Message(csound,
                            Str("%s outarg %d, expected types: "
                            "%s, %s, or %s, got: %s\n"),
                            opname, i+1, CS_VAR_TYPE_A.varTypeName,
                            CS_VAR_TYPE_K.varTypeName,
                            CS_VAR_TYPE_I.varTypeName, argtype->varTypeName);
            return NOTOK;
          }
          outTmp[i] = args[n++];
        } else outTmp[i] = NULL;
      }
      break;
    }
    else if(*types == 'N') {
      len = i + (int32_t) strlen(types);
      for(; i < len; i++) {
        if(n < no) {
          argtype = check_arg_type(args[n], cstypes, n);
          if(argtype != &CS_VAR_TYPE_A && argtype != &CS_VAR_TYPE_K &&
             argtype != &CS_VAR_TYPE_I && argtype != &CS_VAR_TYPE_S &&
             argtype != &CS_VAR_TYPE_P){
            csound->Message(csound,
                            Str("%s outarg %d, expected types: "
                            "%s, %s, %s, or %s, got: %s\n"),
                            opname, i+1, CS_VAR_TYPE_A.varTypeName,
                            CS_VAR_TYPE_K.varTypeName,
                            CS_VAR_TYPE_I.varTypeName,
                            CS_VAR_TYPE_S.varTypeName, argtype->varTypeName);
            return NOTOK;
          }

          outTmp[i] = args[n++];
        } else outTmp[i] = NULL;
      }
      break;
    }
    else if(*types == 'v' || *types == 'V') {
      // b or B outputs, as init has for booleans
      const CS_TYPE *want = *types == 'v' ? &CS_VAR_TYPE_b : &CS_VAR_TYPE_B;
      len = i + (int32_t) strlen(types);
      for(; i < len; i++) {
        if(n < no) {
          argtype = check_arg_type(args[n], cstypes, n);
          if(argtype != want) {
            csound->Message(csound, Str("%s outarg %d, expected type: "
                            "%s, got: %s\n"), opname, i+1, want->varTypeName,
                            argtype->varTypeName);
            return NOTOK;
          }
          outTmp[i] = args[n++];
        } else outTmp[i] = NULL;
      }
      break;
    }
    else if(*types == 'F') {
      len = i + (int32_t) strlen(types);
      for(; i < len; i++) {
        if(n < no) {
          argtype = check_arg_type(args[n], cstypes, n);
          if(argtype != &CS_VAR_TYPE_F) {
            csound->Message(csound, Str("%s outarg %d, expected type: "
                            "%s, got: %s\n"), opname, i+1, CS_VAR_TYPE_F.varTypeName,
                            argtype->varTypeName);
            return NOTOK;
          }
          outTmp[i] = args[n++];
        } else outTmp[i] = NULL;
      }
      break;
    }
    // now individual arg types: past the call's outputs come the object
    // and the inputs, which an output of their type would take
    if(n >= no) {
      csound->Message(csound, Str("missing %s outarg %d\n"), opname, i+1);
      return NOTOK;
    }
    // type delimiter
    if(*types == ':') {
      types++;
      size_t end = strchr(types, ';') - types;
      argtype = check_arg_type(args[n], cstypes, n);
      if(*(types+end+1) != '[' && !is_named_type(argtype, types, end)) {
        csound->Message(csound, Str("%s outarg %d, expect type: "
                        "%.*s, got %s\n"), opname, i+1, (int) end, types,
                        argtype->varTypeName);
        return NOTOK;
      }
      if(*(types+end+1) == '[' &&
         argtype != &CS_VAR_TYPE_ARRAY){
        csound->Message(csound, Str("%s outarg %d, expect array, got %s\n"),
                        opname, i+1, argtype->varTypeName);
        return NOTOK;
      }
      if(*(types+end+1) == '[') {
        ARRAYDAT *arg = (ARRAYDAT *) args[n];
        const CS_TYPE *atyp = arg->arrayType;
        if(!is_named_type(atyp, types, end)) {
          csound->Message(csound, Str("%s outarg %d, mismatching array subtype"
                          " expected %.*s, got %s\n"),
                          opname, i+1, (int) end, types, atyp->varTypeName);
          return NOTOK;
        }
      }
      types += (end+1);
      // skip array type chars
      while(types[0] == '[' && types[1] == ']') types += 2;
    } else {
    // single-char types: an i output takes a p-field too
    argtype = check_arg_type(args[n], cstypes, n);
    if(*(types+1) != '[' &&
       strncmp(argtype->varTypeName, types, 1) != 0 &&
       !(*types == 'i' && argtype == &CS_VAR_TYPE_P)) {
      csound->Message(csound, Str("%s outarg %d, expect type: "
                      "%c, got %s\n"), opname, i+1, *types, argtype->varTypeName);
      return NOTOK;
    }
    if(*(types+1) == '[' &&
       argtype != &CS_VAR_TYPE_ARRAY){
      csound->Message(csound, Str("%s outarg %d, expect array, got %s\n"),
                      opname, i+1, argtype->varTypeName);
      return NOTOK;
    }
    if(*(types+1) == '[') {
      ARRAYDAT *arg = (ARRAYDAT *) args[n];
      const CS_TYPE *atyp = arg->arrayType;
      if(strncmp(atyp->varTypeName, types, 1) != 0) {
        csound->Message(csound, Str("%s outarg %d, mismatching array subtype"
                        " expected %c, got %s\n"),
                        opname, i+1, *types, atyp->varTypeName);
        return NOTOK;
      }
    }
    types++;
    // skip array type chars
    while(types[0] == '[' && types[1] == ']') types += 2;
    }
    outTmp[i++] = args[n++];
  }
  // n is the outarg count
  if(n != no) {
    // arg number mismatch?
    csound->Message(csound, Str("%s outarg number mismatch, "
                    "expected %d, got %d\n"), opname, no, n);
    return NOTOK;
  }
  int32_t outSlots = i;

  // now check inargs
  n++;    // skip opc obj arg
  types = LOAD_LINK(ep->intypes);
  // opcode input args located after after outargs
  inargs = outargs + outSlots;
  i = 0;  // set inarg count to 0
  while(*types != '\0') {
    // now deal with multiple inargs
    // unlike input, these are single letter
    if(*types == '*') {
      // connect all remaining args
      for(; i < ni; n++, i++) {
        argtype = check_arg_type(args[n], cstypes, n);
        if(argtype == NULL) {
          csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
          return NOTOK;
        }
        inTmp[i] = args[n];
      }
      break; // no further inputs expected
    }
    // same for all other multi input types, but with type checks
    else if(*types == 'M') {
      for(; i < ni; n++, i++) {
        argtype = check_arg_type(args[n], cstypes, n);
         if(argtype == NULL) {
          csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
          return NOTOK;
        }
        if(argtype != &CS_VAR_TYPE_A && argtype != &CS_VAR_TYPE_K &&
           argtype != &CS_VAR_TYPE_I && argtype != &CS_VAR_TYPE_C &&
           argtype != &CS_VAR_TYPE_P && argtype != &CS_VAR_TYPE_R){
          csound->Message(csound, Str("%s inarg %d, expected types: "
                          "%s, %s, or %s, got: %s\n"),
                          opname, i+1,CS_VAR_TYPE_A.varTypeName,
                          CS_VAR_TYPE_K.varTypeName,
                          CS_VAR_TYPE_I.varTypeName, argtype->varTypeName);
          return NOTOK;
        }
        inTmp[i] = args[n];
      }
      break;
    }
    else if(*types == 'N') {
      for(; i < ni; n++, i++) {
        argtype = check_arg_type(args[n], cstypes, n);
        if(argtype == NULL) {
          csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
          return NOTOK;
        }
        if(argtype != &CS_VAR_TYPE_A && argtype != &CS_VAR_TYPE_K &&
           argtype != &CS_VAR_TYPE_I && argtype != &CS_VAR_TYPE_S &&
           argtype != &CS_VAR_TYPE_C && argtype != &CS_VAR_TYPE_P &&
           argtype != &CS_VAR_TYPE_R){
          csound->Message(csound,
                          Str("%s inarg %d, expected types: "
                          "%s, %s, %s, or %s, got: %s\n"),
                          opname, i+1,CS_VAR_TYPE_A.varTypeName,
                          CS_VAR_TYPE_K.varTypeName,
                          CS_VAR_TYPE_I.varTypeName, CS_VAR_TYPE_S.varTypeName,
                          argtype->varTypeName);
          return NOTOK;
        }
        inTmp[i] = args[n];
      }
      break;
    }
    else if(*types == 'm') {
      for(; i < ni; n++, i++) {
        argtype = check_arg_type(args[n], cstypes, n);
        if(argtype == NULL) {
          csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
          return NOTOK;
        }
        if(argtype != &CS_VAR_TYPE_I && argtype != &CS_VAR_TYPE_C &&
           argtype != &CS_VAR_TYPE_P && argtype != &CS_VAR_TYPE_R){
          csound->Message(csound, Str("%s inarg %d, expected type: %s, got: %s\n"),
                          opname, i+1,CS_VAR_TYPE_I.varTypeName, argtype->varTypeName);
          return NOTOK;
        }
        inTmp[i] = args[n];
      }
      break;
    }
    else if(*types == 'y') {
      for(; i < ni; n++, i++) {
        argtype = check_arg_type(args[n], cstypes, n);
        if(argtype == NULL) {
          csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
          return NOTOK;
        }
        if(argtype != &CS_VAR_TYPE_A){
          csound->Message(csound, Str("%s inarg %d, expected type: %s, got: %s\n"),
                          opname, i+1,CS_VAR_TYPE_A.varTypeName, argtype->varTypeName);
          return NOTOK;
        }
        inTmp[i] = args[n];
      }
      break;
    }
    else if(*types == 'z') {
      for(; i < ni; n++, i++) {
        argtype = check_arg_type(args[n], cstypes, n);
        if(argtype == NULL) {
          csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
          return NOTOK;
        }
        if(argtype != &CS_VAR_TYPE_K && argtype != &CS_VAR_TYPE_C &&
           argtype != &CS_VAR_TYPE_P && argtype != &CS_VAR_TYPE_I &&
           argtype != &CS_VAR_TYPE_R){
          csound->Message(csound, Str("%s inarg %d, expected type: %s, got: %s\n"),
                          opname, i+1,CS_VAR_TYPE_K.varTypeName, argtype->varTypeName);
          return NOTOK;
        }
        inTmp[i] = args[n];
      }
      break;
    }
    else if(*types == 'W') {
      for(; i < ni; n++, i++) {
        argtype = check_arg_type(args[n], cstypes, n);
        if(argtype == NULL) {
          csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
          return NOTOK;
        }
        if(argtype != &CS_VAR_TYPE_S){
          csound->Message(csound, Str("%s inarg %d, expected type: %s, got: %s\n"),
                          opname, i+1,CS_VAR_TYPE_S.varTypeName, argtype->varTypeName);
          return NOTOK;
        }
        inTmp[i] = args[n];
      }
      break;
    }
    else if(*types == 'Z') {
      for(; i < ni; n++, i++) {
        argtype = check_arg_type(args[n], cstypes, n);
        if(argtype == NULL) {
          csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
          return NOTOK;
        }
        // kaka...: the inputs alternate from the first, whatever the
        // number of outputs before them
        if(i%2 && argtype != &CS_VAR_TYPE_A) {
          csound->Message(csound, Str("%s inarg %d, expected type: %s, got: %s\n"),
                          opname, i+1, CS_VAR_TYPE_A.varTypeName,
                          argtype->varTypeName);
          return NOTOK;
        }
        if(i%2 == 0 && argtype != &CS_VAR_TYPE_K && argtype != &CS_VAR_TYPE_I
           && argtype != &CS_VAR_TYPE_C &&
           argtype != &CS_VAR_TYPE_P && argtype != &CS_VAR_TYPE_R) {
          csound->Message(csound, Str("%s inarg %d, expected type: %s, got: %s\n"),
                          opname, i+1, CS_VAR_TYPE_K.varTypeName, argtype->varTypeName);

          return NOTOK;
        }
        inTmp[i] = args[n];
      }
      break;
    }
    else if(*types == 'x') {
      argtype = check_arg_type(args[n], cstypes, n);
      if(argtype == NULL) {
        csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
        return NOTOK;
      }
      if(argtype != &CS_VAR_TYPE_A && argtype != &CS_VAR_TYPE_K &&
         argtype != &CS_VAR_TYPE_I && argtype != &CS_VAR_TYPE_C &&
         argtype != &CS_VAR_TYPE_P && argtype != &CS_VAR_TYPE_R){
        csound->Message(csound, Str("%s inarg %d, expected types: "
                        "%s, %s, or %s, got: %s\n"),
                        opname, i+1, CS_VAR_TYPE_A.varTypeName,
                        CS_VAR_TYPE_K.varTypeName,CS_VAR_TYPE_I.varTypeName,
                        argtype->varTypeName);
        return NOTOK;
      }
      inTmp[i++] = args[n++];
      types++;
    }
    else if(*types == 'T') {
      argtype = check_arg_type(args[n], cstypes, n);
      if(argtype == NULL) {
        csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
        return NOTOK;
      }
      if(argtype != &CS_VAR_TYPE_S && argtype != &CS_VAR_TYPE_I
         && argtype != &CS_VAR_TYPE_C && argtype != &CS_VAR_TYPE_P
         && argtype != &CS_VAR_TYPE_R){
        csound->Message(csound, Str("%s inarg %d, expected types: "
                        "%s or %s, got: %s\n"),
                        opname, i+1, CS_VAR_TYPE_I.varTypeName,
                        CS_VAR_TYPE_S.varTypeName,argtype->varTypeName);
        return NOTOK;
      }
      inTmp[i++] = args[n++];
      types++;
    }
    else if(*types == 'U') {
      argtype = check_arg_type(args[n], cstypes, n);
      if(argtype == NULL) {
        csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
        return NOTOK;
      }
      if(argtype != &CS_VAR_TYPE_S && argtype != &CS_VAR_TYPE_I &&
         argtype != &CS_VAR_TYPE_K && argtype != &CS_VAR_TYPE_C &&
         argtype != &CS_VAR_TYPE_P && argtype != &CS_VAR_TYPE_R){
        csound->Message(csound, Str("%s inarg %d, expected types: "
                        "%s, %s, or %s, got: %s\n"),
                        opname, i+1, CS_VAR_TYPE_K.varTypeName,
                        CS_VAR_TYPE_I.varTypeName,CS_VAR_TYPE_S.varTypeName,
                        argtype->varTypeName);
        return NOTOK;
      }
      inTmp[i++] = args[n++];
      types++;
    }
    // any type, but an array of any type is checked as an array below
    else if(*types == '.' && *(types+1) != '[') {
      inTmp[i++] = args[n++];
      types++;
    }
    // now deal with optional types
    // we have to connect to constants if
    // no arg is provided.
    else if(*types == '?') {
      // increment opt count if no args are passed
      int32_t hasArg = (n < no + 1 + ni && args[n] != NULL);
      opt += hasArg ? 0 : 1;
      // connect arg if passed, else lookup const
      inTmp[i++] = hasArg ? args[n++] :
        set_constant(csound, "0", 0);
      types++;
    }
    // same for other optional types
    else if(*types == 'o' || *types == 'O') {
      if(n < no + 1 + ni && args[n] != NULL) {
        argtype = check_arg_type(args[n], cstypes, n);
        if(argtype == NULL) {
         csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
         return NOTOK;
        }
        if(argtype != &CS_VAR_TYPE_I && argtype != &CS_VAR_TYPE_K &&
           argtype != &CS_VAR_TYPE_C && argtype != &CS_VAR_TYPE_P &&
           argtype != &CS_VAR_TYPE_R) {
          csound->Message(csound, Str("%s inarg %d, expected types: "
                          "%s or %s, got: %s\n"),
                          opname, i+1,CS_VAR_TYPE_I.varTypeName,
                          CS_VAR_TYPE_K.varTypeName,argtype->varTypeName);
          return NOTOK;
        }
        inTmp[i++] = args[n++];
      }
      else {
        inTmp[i++] = set_constant(csound, "0", 0);
        opt++;
      }
      types++;
    }
    else if(*types == 'p' || *types == 'P') {
      if(n < no + 1 + ni && args[n] != NULL) {
        argtype = check_arg_type(args[n], cstypes, n);
        if(argtype == NULL) {
          csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
          return NOTOK;
        }
        if(argtype != &CS_VAR_TYPE_I && argtype != &CS_VAR_TYPE_K &&
           argtype != &CS_VAR_TYPE_C && argtype != &CS_VAR_TYPE_P &&
           argtype != &CS_VAR_TYPE_R) {
          csound->Message(csound, Str("%s inarg %d, expected types: "
                          "%s or %s, got: %s\n"),
                          opname, i+1,CS_VAR_TYPE_I.varTypeName,
                          CS_VAR_TYPE_K.varTypeName,argtype->varTypeName);
          return NOTOK;
        }
        inTmp[i++] = args[n++];
      }
      else {
        inTmp[i++] = set_constant(csound, "1", 1);
        opt++;
      }
      types++;
    }
    else if(*types == 'q') {
      if(n < no + 1 + ni && args[n] != NULL) {
        argtype = check_arg_type(args[n], cstypes, n);
        if(argtype == NULL) {
          csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
          return NOTOK;
        }
        if(argtype != &CS_VAR_TYPE_I && argtype != &CS_VAR_TYPE_C &&
           argtype != &CS_VAR_TYPE_P && argtype != &CS_VAR_TYPE_R) {
          csound->Message(csound, Str("%s inarg %d, expected types: %s got: %s\n"),
                          opname, i+1,CS_VAR_TYPE_I.varTypeName, argtype->varTypeName);
          return NOTOK;
        }
        inTmp[i++] = args[n++];
      }
      else {
        inTmp[i++] = set_constant(csound, "10", 10);
        opt++;
      }
      types++;
    }
    else if(*types == 'v' || *types == 'V') {
      if(n < no + 1 + ni && args[n] != NULL) {
        argtype = check_arg_type(args[n], cstypes, n);
        if(argtype == NULL) {
          csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
          return NOTOK;
        }
        if(argtype != &CS_VAR_TYPE_I && argtype != &CS_VAR_TYPE_K &&
           argtype != &CS_VAR_TYPE_C && argtype != &CS_VAR_TYPE_P &&
           argtype != &CS_VAR_TYPE_R) {
          csound->Message(csound, Str("%s inarg %d, expected types: "
                          "%s or %s, got: %s\n"), opname, i+1,
                          CS_VAR_TYPE_I.varTypeName, CS_VAR_TYPE_K.varTypeName,
                          argtype->varTypeName);
          return NOTOK;
        }
        inTmp[i++] = args[n++];
      }
      else {
        inTmp[i++] = set_constant(csound, ".5", 0.5);
        opt++;
      }
      types++;
    }
    else if(*types == 'j' || *types == 'J') {
      if(n < no + 1 + ni && args[n] != NULL) {
        argtype = check_arg_type(args[n], cstypes, n);
        if(argtype == NULL) {
          csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
          return NOTOK;
        }
        if(argtype != &CS_VAR_TYPE_I && argtype != &CS_VAR_TYPE_K &&
           argtype != &CS_VAR_TYPE_C && argtype != &CS_VAR_TYPE_P &&
           argtype != &CS_VAR_TYPE_R) {
          csound->Message(csound, Str("%s inarg %d, expected types: "
                          "%s or %s, got: %s\n"),opname, i+1,
                          CS_VAR_TYPE_I.varTypeName, CS_VAR_TYPE_K.varTypeName,
                          argtype->varTypeName);
          return NOTOK;
        }
        inTmp[i++] = args[n++];
      }
      else {
        inTmp[i++] = set_constant(csound, "-1", -1);
        opt++;
      }
      types++;
    }
    else if(*types == 'h') {
      if(n < no + 1 + ni && args[n] != NULL) {
        argtype = check_arg_type(args[n], cstypes, n);
        if(argtype == NULL) {
          csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
          return NOTOK;
        }
        if(argtype != &CS_VAR_TYPE_I && argtype != &CS_VAR_TYPE_C &&
           argtype != &CS_VAR_TYPE_P && argtype != &CS_VAR_TYPE_R) {
          csound->Message(csound, Str("%s inarg %d, expected type: %s got: %s\n"),
                          opname, i+1,CS_VAR_TYPE_I.varTypeName, argtype->varTypeName);
          return NOTOK;
        }
        inTmp[i++] = args[n++];
      }
      else {
        inTmp[i++] = set_constant(csound, "127", 127);
        opt++;
      }
      types++;
    }
    else if(*types == 'k' && *(types+1) !=  '[') {
      argtype = check_arg_type(args[n], cstypes, n);
      if(argtype == NULL) {
        csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
        return NOTOK;
      }
      if(argtype != &CS_VAR_TYPE_P && argtype != &CS_VAR_TYPE_C
         && argtype != &CS_VAR_TYPE_I && argtype != &CS_VAR_TYPE_K
         && argtype != &CS_VAR_TYPE_R) {
        csound->Message(csound, Str("%s inarg %d, expected type: k got: %s\n"),
                        opname, i+1,argtype->varTypeName);
        return NOTOK;
      }
      inTmp[i++] = args[n++];
      types++;
    }
    else if(*types == 'i' && *(types+1) !=  '[') {
      argtype = check_arg_type(args[n], cstypes, n);
      if(argtype == NULL) {
        csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
        return NOTOK;
      }
      if(argtype != &CS_VAR_TYPE_P && argtype != &CS_VAR_TYPE_C
         && argtype != &CS_VAR_TYPE_I && argtype != &CS_VAR_TYPE_R) {
        csound->Message(csound, Str("%s inarg %d, expected type: i got: %s\n"),
                        opname, i+1,argtype->varTypeName);
        return NOTOK;
      }
      inTmp[i++] = args[n++];
      types++;
    }
    else {
      // now arg types with no special cases
      // long-name types first
      if(*types == ':') {
        types++;
        size_t end = strchr(types, ';') - types;
        argtype = check_arg_type(args[n], cstypes, n);
        if(argtype == NULL) {
          csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
          return NOTOK;
        }
        if(*(types+end+1) != '[' && !is_named_type(argtype, types, end)) {
          csound->Message(csound, Str("%s inarg %d, expect type: "
                          "%.*s, got %s\n"), opname, i+1, (int) end, types,
                          argtype->varTypeName);
          return NOTOK;
        }
        if(*(types+end+1) == '[' &&
           argtype != &CS_VAR_TYPE_ARRAY){
          csound->Message(csound, Str("%s inarg %d, expect array, got %s\n"),
                          opname, i+1, argtype->varTypeName);
          return NOTOK;
        }
        if(*(types+end+1) == '[') {
          ARRAYDAT *arg = (ARRAYDAT *) args[n];
          if(arg == NULL) {
           csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
           return NOTOK;
          }
          const CS_TYPE *atyp = arg->arrayType;
          if(!is_named_type(atyp, types, end)) {
            csound->Message(csound, Str("%s inarg %d, mismatching array subtype"
                            " expected %.*s, got %s\n"),
                            opname, i+1, (int) end, types, atyp->varTypeName);
            return NOTOK;
          }
        }
        types += (end+1);
        // skip array type chars
        while(types[0] == '[' && types[1] == ']') types += 2;
      } else {
        // single-char types
        argtype = check_arg_type(args[n], cstypes, n);
        if(argtype == NULL) {
         csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
         return NOTOK;
        }
        if(*(types+1) != '[' &&
           strncmp(argtype->varTypeName, types, 1) != 0) {
          csound->Message(csound, Str("%s inarg %d, expect type: "
                          "%c, got %s\n"), opname, i+1, *types, argtype->varTypeName);
          return NOTOK;
        }
        if(*(types+1) == '[' &&
           argtype != &CS_VAR_TYPE_ARRAY){
          csound->Message(csound, Str("%s inarg %d, expect array, got %s\n"),
                          opname, i+1, argtype->varTypeName);
          return NOTOK;
        }
        if(*(types+1) == '[') {
          ARRAYDAT *arg = (ARRAYDAT *) args[n];
          if(arg == NULL) {
           csound->Message(csound, Str("missing %s inarg %d"), opname, n - no);
           return NOTOK;
          }
          const CS_TYPE *atyp = arg->arrayType;
          /* Allow wildcard array subtype: ".[]" matches any array element type */
          if(*types != '.') {
            if(strncmp(atyp->varTypeName, types, 1) != 0) {
              csound->Message(csound, Str("%s inarg %d, mismatching array subtype"
                              " expected %c, got %s\n"),
                              opname, i+1, *types, atyp->varTypeName);
              return NOTOK;
            }
          }
        }
        types++;
        // skip array type chars
        while(types[0] == '[' && types[1] == ']') types += 2;
      }
      inTmp[i++] = args[n++];
    }
  }
  // check that input args match.
  // ni = number of provided arguments
  // i = total number of processed arguments (required + optional)
  // opt = number of optional arguments that used defaults
  // The number of provided arguments should equal the number of non-default arguments

  if(ni != i - opt) {
    csound->Message(csound, Str("%s inarg number mismatch, expected %d, got %d\n"),
                    opname, i - opt, ni);
    return NOTOK;
  }

  if(plan != NULL) {
    for(n = 0; n < outSlots; n++) plan->out[n] = outTmp[n];
    for(n = 0; n < i; n++) plan->in[n] = inTmp[n];
    plan->outBase = outargs;
    plan->inBase = inargs;
    plan->outCount = outSlots;
    plan->inCount = i;
  }
  return OK;
}

static void setup_args_commit(CSOUND *csound, OPCODEOBJ *obj, OPDS *h,
                              int32_t no, int32_t ni,
                              OPCODE_SNAPSHOT *snap,
                              const OPCODE_ARGPLAN *plan) {
  OPDS *dataspace = snap->dataspace;
  TEXT *t = &(dataspace->optext->t);
  int32_t n;
  (void) csound;
  // commit validated bindings: only mutate live state after full success
  opcode_dataspace_invalidate_binding(dataspace);
  for(n = 0; n < plan->outCount; n++) plan->outBase[n] = plan->out[n];
  for(n = 0; n < plan->inCount; n++) plan->inBase[n] = plan->in[n];
  snap->outargp = plan->outBase;
  snap->inargp = plan->inBase;
  // set argcount for opcode, and connect TEXT args: outlist marks a
  // dataspace a call has bound
  t->outArgCount = no;
  t->outArgs = h->optext->t.outArgs;
  t->outlist = h->optext->t.outlist;
  // connect TEXT args, skipping opcode obj
  t->inArgs = h->optext->t.inArgs->next;
  t->inlist->count = ni = t->inArgCount = ni;
  t->inlist->arg[0] = (char *) t->inArgs;
  opcode_dataspace_publish_binding(obj, dataspace, h->insdshead,
                                   plan->outBase, plan->inBase);
}

static int32_t setup_args(CSOUND *csound, OPCODEOBJ *obj, OPDS *h, cs_float *args[],
                    const CS_TYPE **cstypes, int32_t no, int32_t ni,
                    OPCODE_SNAPSHOT *snap){
  OPCODE_ARGPLAN plan;
  if(setup_args_plan(csound, obj, h, args, cstypes, no, ni, snap, &plan) != OK)
    return NOTOK;
  setup_args_commit(csound, obj, h, no, ni, snap, &plan);
  return OK;
}

/**
 *  the number of input slots setup_args fills for a call that gave
 *  so many inputs: one for each type in intypes, given or defaulted,
 *  and as many as were given for a list of variable length
 */
static uint32_t input_slots(const char *types, uint32_t given) {
  uint32_t slots = 0;
  while(*types != '\0') {
    if(strchr("*MNmyzWZ", *types) != NULL)
      return slots > given ? slots : given;
    if(*types == ':') types = strchr(types, ';');
    types++;
    while(types[0] == '[' && types[1] == ']') types += 2;
    slots++;
  }
  return slots;
}

/* Constant, p-field and reserved global type headers all bind as i values. */
static inline int32_t is_i_equivalent_arg_type(const CS_TYPE *type) {
  return type == &CS_VAR_TYPE_I || type == &CS_VAR_TYPE_C ||
         type == &CS_VAR_TYPE_R;
}

/**
 *  check the type of an existing argument, and set it
 *  this relies on arguments having been previously checked and set
 *  if types do not match or if object was not initialised,
 *  return an error
 */
static int32_t check_and_set_arg(CSOUND *csound, OPCODE_SNAPSHOT *snap,
                                 uint32_t ndx, cs_float *arg) {
  if(snap->inargp != NULL) {
    cs_float **inargp = snap->inargp;
    const TEXT *t = &(snap->dataspace->optext->t);
    const CS_TYPE *oldType, *newType;
    // the slots setup_args filled; one a failed call left empty is none
    if(ndx >= input_slots(LOAD_LINK(t->oentry->intypes), t->inArgCount) ||
       inargp[ndx] == NULL) return NOTOK;
    oldType = csoundGetTypeForArg(inargp[ndx]);
    newType = csoundGetTypeForArg(arg);
    if(oldType != newType) {
      // We check if set arg was k and now we send in a constant or ivar
      if(oldType == &CS_VAR_TYPE_K &&
         (newType == &CS_VAR_TYPE_I || newType == &CS_VAR_TYPE_C ||
          newType == &CS_VAR_TYPE_R)) inargp[ndx] = arg;
      // also for ivar and constant equivalence
      else if(is_i_equivalent_arg_type(oldType) &&
              is_i_equivalent_arg_type(newType)) inargp[ndx] = arg;
       // otherwise no cigar as we can't guarantee the opcode will take arg
      else return NOTOK;
    } else if(oldType == &CS_VAR_TYPE_ARRAY) {
      ARRAYDAT *src = (ARRAYDAT *) arg;
      ARRAYDAT *dest = (ARRAYDAT *) inargp[ndx];
      // matching array types only (no i-k equivalence test)
      if(src->arrayType == dest->arrayType) inargp[ndx] = arg;
      else return NOTOK;
    }
     else inargp[ndx] = arg;
    return OK;
  }
  return NOTOK;
}

static void opcode_dataspace_clear_bound(OPDS *dataspace);

/**
 * connect caller locn to opcode TXT; a run() that skips its checks because
 * it was the last caller relies on the locn being its own
 */
static void set_line_num_and_loc(OPDS *dataspace, OPRUN *p) {
  opcode_dataspace_clear_bound(dataspace);
  dataspace->optext->t.linenum = p->h.optext->t.linenum;
  dataspace->optext->t.locn = p->h.optext->t.locn;
}

static int32_t opcode_dataspace_was_initialized(OPDS *dataspace);
static cs_float *opcode_dataspace_setp_arg(OPDS *dataspace, uint32_t ndx);

static int32_t opcode_dataspace_ended(OPDS *dataspace, uint32_t udo_flag);

int32_t opcode_udo_ended(OPCODEOBJ *obj) {
  OPDS *dataspace;
  int32_t ended;
  if(obj == NULL) return 0;
  opcode_acquire_readers_enter();
  dataspace = (OPDS *) OPCODE_ATOMIC_LOAD_PTR(obj->dataspace);
  ended = opcode_dataspace_ended(dataspace,
                                  opcode_dataspace_is_udo(dataspace));
  opcode_acquire_readers_leave();
  return ended;
}

#define OPCODE_RUN_SCOPE_MAX 64
/* one for each callback, and one for each run() of an array */
#define OPCODE_CALLBACK_SCOPE_MAX (256 + OPCODE_RUN_SCOPE_MAX)
#define OPCODE_NATIVE_EXCLUSIVE_SPINS 100000u
#define OPCODE_NATIVE_REALTIME_SPINS 256u
#define OPCODE_ACQUIRE_BUSY (-2)
#define OPCODE_ACQUIRE_NESTED (-3)
#define OPCODE_ACQUIRE_RECURSIVE (-4)

typedef struct opcode_callback_scope OPCODE_CALLBACK_SCOPE;
struct opcode_callback_scope {
  CSOUND *csound;
  OPDS *dataspace;
  /* The scope of a run() of an array spans the calls of its elements. While
     it is open nothing is reclaimed, and it is one of the active calls of
     nativeList, the last element's, so the elements need not do either. */
  int32_t arrayRun;
  OPCODE_CALLBACK_SCOPE *array;   /* an element's: the scope of its run() */
  int32_t runScope;
  int32_t readPin;
  int32_t readerGuard;
  int32_t readDeinit;
  int32_t activeCounted;
  int32_t nativeExclusive;
  OPCODE_NATIVE_OWNER_LIST *nativeList;
  INSDS *nativeCreator;
};

/* One variable, since finding a thread's copy of each costs a call. */
static OPCODE_THREAD_LOCAL struct {
  int32_t depth;
  int32_t runDepth;
  OPCODE_CALLBACK_SCOPE stack[OPCODE_CALLBACK_SCOPE_MAX];
} opcode_callbacks;
#define opcode_callback_stack opcode_callbacks.stack
#define opcode_callback_depth opcode_callbacks.depth
#define opcode_run_depth opcode_callbacks.runDepth

int32_t opcode_dataspace_callback_depth(void) {
  return opcode_callback_depth;
}

static int32_t opcode_dataspace_is_running(OPDS *dataspace) {
  int32_t n;
  for(n = 0; n < opcode_callback_depth; n++)
    if(opcode_callback_stack[n].runScope &&
       opcode_callback_stack[n].dataspace == dataspace) return 1;
  return 0;
}

/**
 * check consistency of arg pointers (for perf-time)
 * returns OK if the args are those bound by setup_args, NOTOK otherwise
 */
static int32_t check_consistency(OPCODE_SNAPSHOT *snap, INSDS *caller,
                                 cs_float **args, int32_t no, int32_t ni) {
  int32_t n;
  if(!opcode_dataspace_binding_matches(snap->dataspace, caller)) return NOTOK;
  if(opcode_dataspace_needs_rebind(snap->dataspace)) return NOTOK;
  // setup_args stores these, in udo->ar for UDOs
  cs_float **oargs = snap->outargp, **iargs = snap->inargp;
  if(oargs == NULL || iargs == NULL) return NOTOK;
  for(n = 0; n < no; n++)
    if(oargs[n] != args[n]) return NOTOK;
  // inargs follow the opcode object arg; a recorded setp overrides the call
  for(n = 0; n < ni; n++) {
    cs_float *want = opcode_dataspace_setp_arg(snap->dataspace, (uint32_t) n);
    if(iargs[n] != (want != NULL ? want : args[no + 1 + n])) return NOTOK;
  }
  return OK;
}

struct opcode_dataspace_header {
  uint32_t refcount;
  uint32_t initialized;
  uint32_t retired;
  uint32_t isUdo;
  cs_float creator_esr;
  uint32_t creator_ksmps;
  size_t size;
  size_t allocationSize;
  cs_float **outargp;
  cs_float **inargp;
  INSDS *binding_owner;
  uint64_t binding_instance_id;
  uint64_t binding_init_pass;
  int32_t binding_valid;
  /* The run() of an Opcode[] that these bindings were last checked for: its
     argument serial, and which element of the array this object was. */
  const OPRUN *bound_run;
  const OENTRY *bound_entry;
  uint64_t bound_serial;
  int32_t bound_index;
  INSDS *init_only_owner;
  uint64_t init_only_instance_id;
  uint64_t init_only_init_pass;
  uint32_t pending_deinit;
  uint32_t deinit_done;
  volatile long active_callbacks;
  volatile long callback_epoch;
  volatile long needs_rebind;
  uint32_t native_exclusive;
  uint32_t native_ended;
  uint32_t native_deinit_queued;
  uint32_t native_deinit_complete;
  uint32_t native_turnoff;
  uint32_t native_owner_queued;
  uint32_t native_hold_released;
  OPDS *native_creator_next;
  OPCODE_NATIVE_OWNER_LIST *native_owner_list;
  OPCODE_RETIRED native_deinit_retire;
  OPCODE_RETIRED native_owner_retire;
  OPCODE_RETIRED retire;
  OPCODE_SETP_ENTRY *setp;
  OPCODE_SETP_SLOT *setp_stale;
  /* Auxiliary storage and files embedded in a native opcode dataspace must
     be owned here, not by the note that happened to initialise the object. */
  AUXCH *auxchp;
  FDCH *fdchp;
  void *allocation;
};


#define OPCODE_DATASPACE_ALIGNMENT 16u
#define OPCODE_DATASPACE_PREFIX \
  ((sizeof(OPCODE_DATASPACE_HEADER) + OPCODE_DATASPACE_ALIGNMENT - 1) / \
   OPCODE_DATASPACE_ALIGNMENT * OPCODE_DATASPACE_ALIGNMENT)

static OPCODE_DATASPACE_HEADER *opcode_dataspace_header(OPDS *dataspace) {
  return (OPCODE_DATASPACE_HEADER *)
    ((char *) dataspace - OPCODE_DATASPACE_PREFIX);
}

/* Invoke a callback on an opcode dataspace. Native opcode allocators may
   pass either AUXCH/FDCH descriptors embedded in the dataspace (such as
   vcomb's buffer) or descriptors owned by the caller (such as a PVSDAT output
   frame). Only descriptors inside this dataspace allocation are routed to the
   dataspace-owned chains; caller-owned ones stay on the normal chain. */
static int32_t opcode_dataspace_invoke(CSOUND *csound, INSDS *instrument,
                                       OPDS *dataspace, SUBR callback,
                                       OPCODE_PHASE phase) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  OPCODE_EXECUTION execution;
  opcode_execution_enter(csound, &execution, phase, instrument, dataspace);
  if(!header->isUdo) {
    execution.ownedBase = header->allocation;
    execution.ownedSize = header->allocationSize;
    execution.ownedAuxiliary = &header->auxchp;
    execution.ownedFiles = &header->fdchp;
  }
  int32_t result = callback(csound, dataspace);
  opcode_execution_leave(&execution);
  return result;
}

static int32_t opcode_native_list_enter(OPCODE_NATIVE_OWNER_LIST *list) {
  uint32_t old, updated;
  for(;;) {
    old = (uint32_t) ATOMIC_GET(list->state);
    if(old & OPCODE_NATIVE_ENDING ||
       (old & OPCODE_NATIVE_ACTIVE) == OPCODE_NATIVE_ACTIVE) return NOTOK;
    updated = old + 1;
    if(OPCODE_ATOMIC_CAS_U32(list->state, updated, old)) return OK;
  }
}

/* Leave the list this scope is active in, if any. The last call to leave an
   ending creator lets it finish. */
static void opcode_native_list_leave(CSOUND *csound,
                                     OPCODE_CALLBACK_SCOPE *scope) {
  OPCODE_NATIVE_OWNER_LIST *list = scope->nativeList;
  uint32_t old, updated;
  if(list == NULL) return;
  do {
    old = (uint32_t) ATOMIC_GET(list->state);
    updated = old - 1;
  } while(!OPCODE_ATOMIC_CAS_U32(list->state, updated, old));
  scope->nativeList = NULL;
  if((updated & OPCODE_NATIVE_ENDING) &&
     (updated & OPCODE_NATIVE_ACTIVE) == 0)
    instance_native_callbacks_finished(csound, scope->nativeCreator);
  scope->nativeCreator = NULL;
}

static int32_t opcode_native_scope_begin(CSOUND *csound, OPDS *dataspace,
                                         OPCODE_CALLBACK_SCOPE *scope,
                                         int32_t exclusive) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  OPCODE_NATIVE_OWNER_LIST *list;
  OPCODE_CALLBACK_SCOPE *active = scope->array != NULL ? scope->array : scope;
  uint32_t attempts = 0;
  int32_t holdsOtherNative = 0;
  scope->nativeList = NULL;
  scope->nativeCreator = NULL;
  scope->nativeExclusive = 0;
  if(header->isUdo) return OK;
  if(!scope->activeCounted) {
    ATOMIC_INCR(header->active_callbacks);
    ATOMIC_INCR(header->callback_epoch);
    ATOMIC_INCR(csound->opcode_active_callbacks);
    scope->activeCounted = 1;
  }
  if(ATOMIC_GET(header->native_ended)) return NOTOK;
  list = (OPCODE_NATIVE_OWNER_LIST *)
    OPCODE_ATOMIC_LOAD_PTR(header->native_owner_list);
  if(list == NULL) return NOTOK;
  if(active->nativeList != list) {
    opcode_native_list_leave(csound, active);
    if(opcode_native_list_enter(list) != OK) return NOTOK;
    active->nativeList = list;
    active->nativeCreator = dataspace->insdshead;
  }
  else if(ATOMIC_GET(list->state) & OPCODE_NATIVE_ENDING) return NOTOK;
  /* The dataspace pin and active native list now protect both objects.
     Drop the process-wide reader guard before waiting for this lock. */
  if(scope->readerGuard) {
    opcode_acquire_readers_leave();
    scope->readerGuard = 0;
  }
  if(exclusive) {
    /* A shared native dataspace has one mutable argument list and one set of
       opcode state. Only one callback may use either at a time. */
    for(int32_t n = 0; n < opcode_callback_depth - 1; n++) {
      if(!opcode_callback_stack[n].nativeExclusive) continue;
      if(opcode_callback_stack[n].dataspace == dataspace)
        return OPCODE_ACQUIRE_RECURSIVE;
      holdsOtherNative = 1;
    }
    for(;;) {
      uint32_t expected = 0;
      if(OPCODE_ATOMIC_CAS_U32(header->native_exclusive, 1, expected)) {
        scope->nativeExclusive = 1;
        break;
      }
      if(ATOMIC_GET(header->native_ended) ||
         (ATOMIC_GET(list->state) & OPCODE_NATIVE_ENDING)) return NOTOK;
      /* A nested call cannot wait on another native object: two threads
         could otherwise hold one object each and wait for the other. */
      if(holdsOtherNative) return OPCODE_ACQUIRE_NESTED;
      /* Give a finishing callback a brief chance to release the slot.
         Realtime cannot wait for another thread past this fixed limit. */
      if(++attempts == OPCODE_NATIVE_REALTIME_SPINS &&
         csound->oparms->realtime) return OPCODE_ACQUIRE_BUSY;
      if(attempts == OPCODE_NATIVE_EXCLUSIVE_SPINS) {
        attempts = 0;
        csoundSleep(1);
      }
    }
  }
  return !ATOMIC_GET(header->native_ended) &&
    !(ATOMIC_GET(list->state) & OPCODE_NATIVE_ENDING) &&
    active->nativeCreator != NULL
    ? OK : NOTOK;
}

static void opcode_native_scope_leave(CSOUND *csound, OPDS *dataspace,
                                      OPCODE_CALLBACK_SCOPE *scope) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  if(scope->nativeExclusive) {
    ATOMIC_SET(header->native_exclusive, 0);
    scope->nativeExclusive = 0;
  }
  opcode_native_list_leave(csound, scope);
  if(scope->activeCounted) {
    ATOMIC_INCR(header->callback_epoch);
    ATOMIC_DECR(header->active_callbacks);
    if(scope->array == NULL) ATOMIC_DECR(csound->opcode_active_callbacks);
    scope->activeCounted = 0;
  }
}

static int32_t opcode_dataspace_ended(OPDS *dataspace, uint32_t udo_flag) {
  UOPCODE *udo;
  if(dataspace == NULL) return 0;
  if(ATOMIC_GET(opcode_dataspace_header(dataspace)->native_ended)) return 1;
  if(!udo_flag) return 0;
  udo = (UOPCODE *) dataspace;
  return udo->ip == NULL && opcode_dataspace_was_initialized(dataspace);
}

static void opcode_dataspace_set_creator_context(CSOUND *csound,
                                                  OPDS *dataspace,
                                                  INSDS *creator) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  header->creator_esr = creator != NULL ? creator->esr : csound->esr;
  header->creator_ksmps = creator != NULL ? creator->ksmps : csound->ksmps;
}

int32_t context_check(CSOUND *csound, OPDS *dataspace, INSDS *insds) {
  OPCODE_DATASPACE_HEADER *header;
  if(insds == NULL) {
    csound->Warning(csound, Str("no valid context for opcode object\n"));
    return NOTOK;
  }
  header = opcode_dataspace_header(dataspace);
  if(header->creator_esr != insds->esr ||
     header->creator_ksmps < insds->ksmps) return NOTOK;
  return OK;
}

static int32_t opcode_dataspace_is_udo(OPDS *dataspace) {
  return dataspace != NULL && opcode_dataspace_header(dataspace)->isUdo;
}

static void opcode_dataspace_set_binding(OPDS *dataspace,
                                          cs_float **outargs,
                                          cs_float **inargs) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  OPCODE_ATOMIC_STORE_PTR(header->outargp, outargs);
  OPCODE_ATOMIC_STORE_PTR(header->inargp, inargs);
  if(outargs == NULL || inargs == NULL) header->binding_valid = 0;
}

static void opcode_dataspace_invalidate_binding(OPDS *dataspace) {
  opcode_dataspace_header(dataspace)->binding_valid = 0;
  opcode_dataspace_clear_bound(dataspace);
}

static void opcode_dataspace_clear_bound(OPDS *dataspace) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  if(!header->isUdo) header->bound_run = NULL;
}

static void opcode_dataspace_set_binding_owner(OPDS *dataspace,
                                                INSDS *owner) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  INSDS *old = header->binding_owner;
  if(owner == NULL || header->isUdo) return;
  if(old != owner) {
    /* setup_args runs in this caller's init or perf pass, which keeps it
       alive while we take the binding pin. */
    ATOMIC_INCR(owner->async_ref_count);
  }
  header->binding_instance_id = owner->instance_id;
  header->binding_init_pass = owner->init_pass;
  OPCODE_ATOMIC_STORE_PTR(header->binding_owner, owner);
  header->binding_valid = 1;
  if(old != NULL && old != owner) {
    /* The old pin keeps old alive through this final atomic drop. */
    ATOMIC_DECR(old->async_ref_count);
  }
}

static void opcode_dataspace_release_binding_owner(OPDS *dataspace) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  INSDS *owner;
  if(header->isUdo) return;
  header->binding_valid = 0;
  owner = (INSDS *) OPCODE_ATOMIC_XCHG_PTR(header->binding_owner, NULL);
  if(owner != NULL) {
    ATOMIC_DECR(owner->async_ref_count);
  }
}

static int32_t opcode_dataspace_binding_matches(OPDS *dataspace,
                                                 const INSDS *caller) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  if(header->isUdo) return 1;
  return caller != NULL && header->binding_valid &&
    OPCODE_ATOMIC_LOAD_PTR(header->binding_owner) == caller &&
    header->binding_instance_id == caller->instance_id &&
    header->binding_init_pass == caller->init_pass;
}

/**
 *  record that the bindings of a native object fit element i of this run,
 *  so that later calls need not check them again. The caller holds the
 *  object's exclusive scope, which UDO objects do not have
 */
static void opcode_dataspace_set_bound(OPDS *dataspace, const OPRUN *p,
                                       int32_t i) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  if(header->isUdo) return;
  header->bound_run = p;
  header->bound_entry = dataspace->optext->t.oentry;
  header->bound_serial = p->serial;
  header->bound_index = i;
}

/**
 *  whether nothing has changed the bindings since opcode_dataspace_set_bound
 *  recorded this element of this run. One object can be two elements of an
 *  array, each with its own arguments. After setp the full check decides
 */
static int32_t opcode_dataspace_is_bound(OPDS *dataspace, const OPRUN *p,
                                         int32_t i) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  const INSDS *caller = p->h.insdshead;
  return !header->isUdo && header->bound_run == p &&
    header->bound_serial == p->serial && header->bound_index == i &&
    !opcode_dataspace_needs_rebind(dataspace) &&
    OPCODE_ATOMIC_LOAD_PTR(header->setp) == NULL &&
    opcode_dataspace_binding_matches(dataspace, caller) &&
    header->creator_esr == caller->esr &&
    header->creator_ksmps >= caller->ksmps;
}

static void opcode_snapshot_from_dataspace(OPCODE_SNAPSHOT *snap,
                                            OPDS *dataspace) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  snap->dataspace = dataspace;
  snap->size = header->size;
  snap->udo_flag = header->isUdo;
  snap->outargp = (cs_float **) OPCODE_ATOMIC_LOAD_PTR(header->outargp);
  snap->inargp = (cs_float **) OPCODE_ATOMIC_LOAD_PTR(header->inargp);
}

static int32_t opcode_dataspace_needs_rebind(OPDS *dataspace) {
  return dataspace != NULL &&
    ATOMIC_GET(opcode_dataspace_header(dataspace)->needs_rebind) != 0;
}

static int32_t opcode_dataspace_process_retired(CSOUND *csound,
                                                OPCODE_RETIRED *list,
                                                size_t limit,
                                                int32_t blocking,
                                                OPCODE_RETIRED **remaining) {
  OPCODE_RETIRED *next, *other = NULL;
  int32_t processed = 0;
  size_t visited = 0;
  while(list != NULL && visited++ < limit) {
    next = list->next;
    if(list->kind == OPCODE_RETIRE_SETP) {
      opcode_reclaim_pending = next;
      csound->Free(csound, list->ptr);
      processed = 1;
    }
    else if(list->kind == OPCODE_RETIRE_SETP_SLOT) {
      opcode_reclaim_pending = next;
      opcode_setp_slot_free(csound, (OPCODE_SETP_SLOT *) list->ptr);
      processed = 1;
    }
    else if(list->kind == OPCODE_RETIRE_NATIVE_DEINIT) {
      OPDS *dataspace = (OPDS *) list->ptr;
      OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
      uint32_t expected = 0;
      if(ATOMIC_GET(header->active_callbacks) != 0 ||
         !OPCODE_ATOMIC_CAS_U32(header->native_deinit_complete, 1,
                                expected)) {
        if(ATOMIC_GET(header->native_deinit_complete) != 2) {
          list->next = other;
          other = list;
          opcode_reclaim_deferred = other;
          opcode_reclaim_pending = next;
          list = next;
          continue;
        }
      }
      else {
        expected = 0;
        opcode_native_deinit_current = dataspace;
        opcode_reclaim_pending = next;
        ATOMIC_SET(header->pending_deinit, 0);
        if(opcode_dataspace_was_initialized(dataspace) &&
           OPCODE_ATOMIC_CAS_U32(header->deinit_done, 1, expected) &&
           dataspace->deinit != NULL)
          opcode_dataspace_invoke(csound, dataspace->insdshead, dataspace,
                                  dataspace->deinit,
                                  opcode_execution_phase(csound));
        opcode_native_deinit_current = NULL;
        opcode_dataspace_release_binding_owner(dataspace);
        ATOMIC_SET(header->native_deinit_complete, 2);
      }
      processed = 1;
    }
    else if(list->kind == OPCODE_RETIRE_NATIVE_OWNER) {
      OPDS *dataspace = (OPDS *) list->ptr;
      OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
      int32_t locked = 0;
      if(ATOMIC_GET(header->active_callbacks) != 0 ||
         ATOMIC_GET(header->native_deinit_complete) != 2) {
        list->next = other;
        other = list;
        opcode_reclaim_deferred = other;
        opcode_reclaim_pending = next;
        list = next;
        continue;
      }
      if(csound->realtime_locks_initialized) {
        if(blocking) async_instance_lock(csound);
        else if(csoundSpinTryLock(&csound->async_ref_spinlock) !=
                CSOUND_SUCCESS) {
          list->next = other;
          other = list;
          opcode_reclaim_deferred = other;
          opcode_reclaim_pending = next;
          list = next;
          continue;
        }
        locked = 1;
      }
      uint32_t expected = 0;
      if(OPCODE_ATOMIC_CAS_U32(header->native_hold_released, 1, expected)) {
        INSDS *creator = dataspace->insdshead;
        int32_t rc;
        opcode_native_unlink_creator_locked(dataspace);
        dataspace->insdshead = NULL;
        ATOMIC_DECR(creator->async_ref_count);
        rc = opcode_dataspace_decref_cas(dataspace);
        if(locked) async_instance_unlock(csound);
        opcode_reclaim_pending = next;
        if(rc == 0)
          opcode_dataspace_release_last(csound, NULL, dataspace, 0);
      }
      else if(locked) async_instance_unlock(csound);
      processed = 1;
    }
    else if(list->kind == OPCODE_RETIRE_DATASPACE) {
      OPDS *dataspace = (OPDS *) list->ptr;
      OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
      if(opcode_dataspace_refcount(dataspace) != 0) {
        ATOMIC_SET(header->retired, 0);
      }
      else {
        uint32_t state, nextState;
        int32_t requeue = 0;
        for(;;) {
          state = (uint32_t) ATOMIC_GET(header->retired);
          if((state & OPCODE_DATASPACE_RUN_DEINIT) &&
             !(state & OPCODE_DATASPACE_DEINIT_STARTED)) {
            if(!OPCODE_ATOMIC_CAS_U32(header->retired,
                    (state | OPCODE_DATASPACE_DEINIT_STARTED) &
                      ~OPCODE_DATASPACE_RUN_DEINIT, state)) continue;
            uint32_t expected = 0;
            /* A deinit callback may jump out before it returns. */
            ATOMIC_SET(header->pending_deinit, 0);
            if(OPCODE_ATOMIC_CAS_U32(header->deinit_done, 1, expected) &&
               dataspace->deinit != NULL)
              opcode_dataspace_invoke(csound, dataspace->insdshead, dataspace,
                                      dataspace->deinit,
                                      opcode_execution_phase(csound));
            continue;
          }
          /* A free request added to a retirement already in flight needs
             a new reader check after the spare has been unpublished. */
          if(state & OPCODE_DATASPACE_FREE_WAIT) {
            if(!OPCODE_ATOMIC_CAS_U32(header->retired,
                    state & ~OPCODE_DATASPACE_FREE_WAIT, state)) continue;
            requeue = 1;
            processed = 1;
            break;
          }
          if((state & OPCODE_DATASPACE_FREE_AFTER) &&
             opcode_dataspace_is_udo(dataspace) &&
             ((UOPCODE *) dataspace)->ip != NULL) {
            requeue = 1;
            break;
          }
          nextState = (state & OPCODE_DATASPACE_FREE_AFTER) ?
            OPCODE_DATASPACE_FREED : 0;
          if(OPCODE_ATOMIC_CAS_U32(header->retired, nextState, state)) break;
        }
        if(requeue) {
          list->next = other;
          other = list;
          opcode_reclaim_deferred = other;
          opcode_reclaim_pending = next;
          list = next;
          continue;
        }
        processed = 1;
        if(nextState == OPCODE_DATASPACE_FREED) {
          opcode_reclaim_pending = next;
          opcode_dataspace_free_now(csound, dataspace);
        }
      }
    }
    opcode_reclaim_pending = next;
    list = next;
  }
  *remaining = list;
  opcode_retired_repush(csound, other);
  opcode_reclaim_deferred = NULL;
  return processed;
}

void opcode_dataspace_unwind_reclaim(CSOUND *csound) {
  if(!opcode_reclaiming || opcode_reclaim_csound != csound) return;
  if(opcode_native_deinit_current != NULL) {
    OPCODE_DATASPACE_HEADER *header =
      opcode_dataspace_header(opcode_native_deinit_current);
    opcode_dataspace_release_binding_owner(opcode_native_deinit_current);
    ATOMIC_SET(header->native_deinit_complete, 2);
    opcode_native_deinit_current = NULL;
  }
  /* The consumer owns the unvisited suffix. Keep it as one list so a jump
     cannot turn a large backlog into a long sequence of atomic pushes. */
  csound->opcode_retired_backlog = opcode_reclaim_pending;
  opcode_retired_repush(csound, opcode_reclaim_deferred);
  opcode_reclaim_pending = NULL;
  opcode_reclaim_deferred = NULL;
  opcode_reclaim_csound = NULL;
  opcode_reclaiming = 0;
  ATOMIC_SET(csound->opcode_reclaim_busy, 0);
}

#define OPCODE_RECLAIM_BATCH 64u

void opcode_dataspace_reclaim(CSOUND *csound) {
  OPCODE_RETIRED *list, *remaining;
  uint32_t expected = 0;
  if(csound == NULL || opcode_reclaiming) return;
  if(ATOMIC_GET(opcode_acquire_readers) != 0 ||
     ATOMIC_GET(csound->opcode_active_callbacks) != 0) return;
  if(!OPCODE_ATOMIC_CAS_U32(csound->opcode_reclaim_busy, 1, expected)) return;
  opcode_reclaiming = 1;
  opcode_reclaim_csound = csound;
  list = (OPCODE_RETIRED *) csound->opcode_retired_backlog;
  csound->opcode_retired_backlog = NULL;
  if(list == NULL) list = opcode_retired_take(csound);
  opcode_reclaim_pending = list;
  if(opcode_reclaim_hook != NULL)
    opcode_reclaim_hook(csound, list);
  if(ATOMIC_GET(opcode_acquire_readers) != 0 ||
     ATOMIC_GET(csound->opcode_active_callbacks) != 0) {
    csound->opcode_retired_backlog = list;
    opcode_reclaim_pending = NULL;
    opcode_reclaim_csound = NULL;
    opcode_reclaiming = 0;
    ATOMIC_SET(csound->opcode_reclaim_busy, 0);
    return;
  }
  opcode_dataspace_process_retired(csound, list, OPCODE_RECLAIM_BATCH, 0,
                                    &remaining);
  csound->opcode_retired_backlog = remaining;
  opcode_reclaim_pending = NULL;
  opcode_reclaim_csound = NULL;
  opcode_reclaiming = 0;
  ATOMIC_SET(csound->opcode_reclaim_busy, 0);
}

void opcode_dataspace_drain(CSOUND *csound) {
  OPCODE_RETIRED *list, *remaining;
  uint32_t expected;
  if(csound == NULL || opcode_reclaiming) return;
  do {
    expected = 0;
    if(OPCODE_ATOMIC_CAS_U32(csound->opcode_reclaim_busy, 1, expected)) break;
    csoundSleep(1);
  } while(1);
  opcode_reclaiming = 1;
  opcode_reclaim_csound = csound;
  for(;;) {
    list = (OPCODE_RETIRED *) csound->opcode_retired_backlog;
    csound->opcode_retired_backlog = NULL;
    int32_t fromBacklog = list != NULL;
    if(!fromBacklog) list = opcode_retired_take(csound);
    opcode_reclaim_pending = list;
    int32_t processed = opcode_dataspace_process_retired(csound, list,
                                                         SIZE_MAX, 1, &remaining);
    csound->opcode_retired_backlog = remaining;
    if(processed) continue;
    if(fromBacklog) {
      /* A deferred backlog may hide new, processable nodes on the head. */
      list = opcode_retired_take(csound);
      opcode_reclaim_pending = list;
      processed = opcode_dataspace_process_retired(csound, list,
                                                   SIZE_MAX, 1, &remaining);
      csound->opcode_retired_backlog = remaining;
      if(processed) continue;
    }
    break;
  }
  opcode_reclaim_pending = NULL;
  opcode_reclaim_csound = NULL;
  opcode_reclaiming = 0;
  ATOMIC_SET(csound->opcode_reclaim_busy, 0);
}

static char *opcode_dataspace_base(OPDS *dataspace) {
  return (char *) opcode_dataspace_header(dataspace)->allocation;
}

static int32_t opcode_dataspace_try_incref(OPDS *dataspace);
static void opcode_dataspace_release_temp(CSOUND *csound, OPCODEOBJ *owner,
                                          OPDS *dataspace, int32_t runDeinit);

#define OPCODE_HOLDER_RETRIES 8

/* getp needs a stable dataspace but does not run the opcode. */
static int32_t opcode_dataspace_acquire_read(CSOUND *csound, OPCODEOBJ *obj,
                                             OPCODE_SNAPSHOT *snap,
                                             int32_t runDeinit,
                                             int32_t exclusive) {
  OPDS *dataspace;
  OPCODE_CALLBACK_SCOPE *scope;
  int32_t attempts = 0;
  int32_t result = NOTOK;
  if(obj == NULL || snap == NULL) return NOTOK;
  if(opcode_callback_depth >= OPCODE_CALLBACK_SCOPE_MAX) return NOTOK;
  memset(snap, 0, sizeof(*snap));
  scope = &opcode_callback_stack[opcode_callback_depth++];
  scope->csound = csound;
  scope->dataspace = NULL;
  scope->arrayRun = 0;
  scope->array = NULL;
  scope->runScope = 0;
  scope->readPin = 0;
  scope->readerGuard = 1;
  scope->readDeinit = runDeinit;
  scope->activeCounted = 0;
  scope->nativeExclusive = 0;
  scope->nativeList = NULL;
  scope->nativeCreator = NULL;
  opcode_acquire_readers_enter();
  while(attempts++ < OPCODE_HOLDER_RETRIES) {
    dataspace = (OPDS *) OPCODE_ATOMIC_LOAD_PTR(obj->dataspace);
    if(dataspace == NULL) break;
    if(opcode_acquire_hook != NULL)
      opcode_acquire_hook(csound, obj, dataspace);
    if(!opcode_dataspace_try_incref(dataspace)) {
      if((OPDS *) OPCODE_ATOMIC_LOAD_PTR(obj->dataspace) == dataspace) break;
      continue;
    }
    opcode_snapshot_from_dataspace(snap, dataspace);
    if((OPDS *) OPCODE_ATOMIC_LOAD_PTR(obj->dataspace) == dataspace) {
      scope->dataspace = dataspace;
      scope->readPin = 1;
      int32_t nativeReady = opcode_native_scope_begin(csound, dataspace,
                                                       scope, exclusive);
      if(nativeReady == OK)
        result = OK;
      else {
        result = nativeReady;
        opcode_native_scope_leave(csound, dataspace, scope);
        scope->readPin = 0;
        scope->dataspace = NULL;
        opcode_dataspace_release_temp(csound, NULL, dataspace, runDeinit);
      }
      break;
    }
    opcode_dataspace_release_temp(csound, NULL, dataspace, 1);
  }
  if(scope->readerGuard) {
    opcode_acquire_readers_leave();
    scope->readerGuard = 0;
  }
  if(result == OK) {
    scope->dataspace = snap->dataspace;
    scope->readPin = 1;
  }
  else opcode_callback_depth--;
  return result;
}

static void opcode_dataspace_release_snapshot(CSOUND *csound,
                                               OPCODE_SNAPSHOT *snap);

static int32_t opcode_dataspace_acquire_snapshot(CSOUND *csound,
                                                 OPCODEOBJ *obj,
                                                 OPCODE_SNAPSHOT *snap,
                                                 int32_t runScope,
                                                 OPCODE_CALLBACK_SCOPE *array) {
  OPDS *dataspace;
  int32_t attempts = 0;
  int32_t result = NOTOK;
  /* An open array run already keeps what an object points to from being
     reclaimed. Only a UDO object can also be reset and used again at the
     same address, which the guard alone prevents. */
  int32_t readerGuard = array == NULL;
  if(obj == NULL || snap == NULL) return NOTOK;
  memset(snap, 0, sizeof(*snap));
  if(opcode_callback_depth >= OPCODE_CALLBACK_SCOPE_MAX ||
     (runScope && opcode_run_depth >= OPCODE_RUN_SCOPE_MAX)) return NOTOK;
  if(readerGuard) opcode_acquire_readers_enter();
  while(attempts++ < OPCODE_HOLDER_RETRIES) {
    dataspace = (OPDS *) OPCODE_ATOMIC_LOAD_PTR(obj->dataspace);
    if(dataspace == NULL) break;
    if(array != NULL && opcode_dataspace_is_udo(dataspace)) {
      /* Acquire it as a call of its own. It might end the last creator. */
      opcode_native_list_leave(csound, array);
      array = NULL;
      opcode_acquire_readers_enter();
      readerGuard = 1;
      attempts = 0;
      continue;
    }
    if(!opcode_dataspace_try_incref(dataspace)) {
      if((OPDS *) OPCODE_ATOMIC_LOAD_PTR(obj->dataspace) == dataspace) break;
      continue;
    }
    opcode_snapshot_from_dataspace(snap, dataspace);
    if((OPDS *) OPCODE_ATOMIC_LOAD_PTR(obj->dataspace) == dataspace) {
      OPCODE_CALLBACK_SCOPE *scope =
        &opcode_callback_stack[opcode_callback_depth++];
      memset(scope, 0, sizeof(*scope));
      scope->csound = csound;
      scope->dataspace = dataspace;
      scope->array = array;
      scope->runScope = runScope;
      scope->readerGuard = readerGuard;
      if(runScope) opcode_run_depth++;
      ATOMIC_INCR(opcode_dataspace_header(dataspace)->active_callbacks);
      ATOMIC_INCR(opcode_dataspace_header(dataspace)->callback_epoch);
      if(array == NULL) ATOMIC_INCR(csound->opcode_active_callbacks);
      scope->activeCounted = 1;
      int32_t nativeReady = opcode_native_scope_begin(csound, dataspace,
                                                      scope, 1);
      readerGuard = scope->readerGuard;
      if(nativeReady == OK)
        result = OK;
      else {
        result = nativeReady;
        opcode_native_scope_leave(csound, dataspace, scope);
        if(runScope) opcode_run_depth--;
        opcode_callback_depth--;
        opcode_dataspace_release_temp(csound, NULL, dataspace, 1);
      }
      break;
    }
    opcode_dataspace_release_temp(csound, NULL, dataspace, 1);
  }
  if(readerGuard) {
    opcode_acquire_readers_leave();
    if(result == OK)
      opcode_callback_stack[opcode_callback_depth - 1].readerGuard = 0;
  }
  return result;
}

static int32_t opcode_dataspace_acquire_run(CSOUND *csound, OPCODEOBJ *obj,
                                            OPCODE_SNAPSHOT *snap) {
  return opcode_dataspace_acquire_snapshot(csound, obj, snap, 1, NULL);
}

static int32_t opcode_dataspace_acquire_init(CSOUND *csound, OPCODEOBJ *obj,
                                             OPCODE_SNAPSHOT *snap) {
  return opcode_dataspace_acquire_snapshot(csound, obj, snap, 0, NULL);
}

/* Open the scope of a run() of an array. Its elements are acquired with it,
   and opcode_array_run_end or a jump out of them closes it. */
static OPCODE_CALLBACK_SCOPE *opcode_array_run_begin(CSOUND *csound) {
  OPCODE_CALLBACK_SCOPE *scope;
  if(opcode_callback_depth >= OPCODE_CALLBACK_SCOPE_MAX) return NULL;
  scope = &opcode_callback_stack[opcode_callback_depth++];
  memset(scope, 0, sizeof(*scope));
  scope->csound = csound;
  scope->arrayRun = 1;
  ATOMIC_INCR(csound->opcode_active_callbacks);
  return scope;
}

static void opcode_array_run_close(OPCODE_CALLBACK_SCOPE *scope) {
  opcode_native_list_leave(scope->csound, scope);
  ATOMIC_DECR(scope->csound->opcode_active_callbacks);
}

static void opcode_array_run_end(void) {
  opcode_array_run_close(&opcode_callback_stack[--opcode_callback_depth]);
}

/* Release an element of an array run. */
static void opcode_array_run_release(CSOUND *csound, OPCODE_SNAPSHOT *snap) {
  OPCODE_CALLBACK_SCOPE *scope =
    &opcode_callback_stack[opcode_callback_depth - 1];
  if(scope->array == NULL) {
    opcode_dataspace_release_snapshot(csound, snap);
    return;
  }
  /* A native object, whose list and reader guard are the array's. Finish
     with the scope before the last release, which can run other code. */
  opcode_native_scope_leave(csound, snap->dataspace, scope);
  opcode_callback_depth--;
  opcode_run_depth--;
  opcode_dataspace_release_temp(csound, NULL, snap->dataspace, 1);
}

static int32_t opcode_dataspace_acquire_error(CSOUND *csound, OPDS *call,
                                              int32_t status,
                                              int32_t initializing,
                                              const char *notReady) {
  const char *message = notReady;
  if(status == OPCODE_ACQUIRE_BUSY)
    message = Str("opcode object busy during realtime callback\n");
  else if(status == OPCODE_ACQUIRE_NESTED)
    message = Str("cannot wait for a busy opcode object inside another native opcode object\n");
  else if(status == OPCODE_ACQUIRE_RECURSIVE)
    message = Str("cannot call a native opcode object from itself\n");
  return initializing ? csound->InitError(csound, "%s", message)
    : csound->PerfError(csound, call, "%s", message);
}

static void opcode_dataspace_release_callback(CSOUND *csound,
                                              OPDS *dataspace,
                                              OPCODE_CALLBACK_SCOPE *scope) {
  if(scope != NULL)
    opcode_native_scope_leave(csound, dataspace, scope);
  else {
    ATOMIC_INCR(opcode_dataspace_header(dataspace)->callback_epoch);
    ATOMIC_DECR(opcode_dataspace_header(dataspace)->active_callbacks);
    ATOMIC_DECR(csound->opcode_active_callbacks);
  }
  opcode_dataspace_release_temp(csound, NULL, dataspace, 1);
}

static void opcode_dataspace_release_read(CSOUND *csound, OPDS *dataspace) {
  OPCODE_CALLBACK_SCOPE scope;
  if(opcode_callback_depth == 0 ||
     !opcode_callback_stack[opcode_callback_depth - 1].readPin ||
     opcode_callback_stack[opcode_callback_depth - 1].dataspace != dataspace)
    return;
  scope = opcode_callback_stack[--opcode_callback_depth];
  opcode_native_scope_leave(csound, dataspace, &scope);
  opcode_dataspace_release_temp(csound, NULL, dataspace, scope.readDeinit);
}

void opcode_dataspace_unwind_to(int32_t depth) {
  if(depth < 0) depth = 0;
  while(opcode_callback_depth > depth) {
    OPCODE_CALLBACK_SCOPE scope =
      opcode_callback_stack[--opcode_callback_depth];
    if(scope.arrayRun) {
      opcode_array_run_close(&scope);
      continue;
    }
    if(scope.readPin) {
      opcode_native_scope_leave(scope.csound, scope.dataspace, &scope);
      opcode_dataspace_release_temp(scope.csound, NULL, scope.dataspace,
                                    scope.readDeinit);
    }
    if(scope.readerGuard)
      opcode_acquire_readers_leave();
    if(!scope.readPin && !scope.readerGuard) {
      if(scope.runScope) opcode_run_depth--;
      opcode_dataspace_release_callback(scope.csound, scope.dataspace,
                                        &scope);
    }
  }
}

static void opcode_dataspace_release_snapshot(CSOUND *csound,
                                               OPCODE_SNAPSHOT *snap) {
  OPCODE_CALLBACK_SCOPE scope, *current = NULL;
  /* The holder may have moved after its dataspace was pinned. */
  if(snap == NULL || snap->dataspace == NULL) return;
  if(opcode_callback_depth > 0 &&
     !opcode_callback_stack[opcode_callback_depth - 1].readPin &&
     !opcode_callback_stack[opcode_callback_depth - 1].readerGuard &&
     opcode_callback_stack[opcode_callback_depth - 1].dataspace ==
       snap->dataspace) {
    scope = opcode_callback_stack[--opcode_callback_depth];
    if(scope.runScope)
      opcode_run_depth--;
    current = &scope;
  }
  opcode_dataspace_release_callback(csound, snap->dataspace, current);
}

static void opcode_dataspace_release_run(CSOUND *csound,
                                         OPCODE_SNAPSHOT *snap) {
  opcode_dataspace_release_snapshot(csound, snap);
}

static void opcode_dataspace_release_init(CSOUND *csound,
                                          OPCODE_SNAPSHOT *snap) {
  opcode_dataspace_release_snapshot(csound, snap);
}

static uint32_t *opcode_dataspace_refslot(OPDS *dataspace) {
  return &opcode_dataspace_header(dataspace)->refcount;
}

static int32_t opcode_dataspace_mark_initialized(CSOUND *csound,
                                                  OPDS *dataspace,
                                                  INSDS *caller) {
  if(dataspace != NULL) {
    OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
    if(header->isUdo && caller != NULL && dataspace->optext != NULL &&
       dataspace->optext->t.oentry != NULL &&
       entry_perf(dataspace->optext->t.oentry) == NULL) {
      uint64_t *noteToken;
      /* Init owns this caller while it creates the marker. Allocation may
         jump on failure, so keep it outside the async spin lock. */
      noteToken = (uint64_t *) csoundQueryInstanceVariable(
        csound, caller, OPCODE_INIT_ONLY_NOTE_KEY);
      if(noteToken == NULL) {
        if(csoundCreateInstanceVariable(csound, caller,
                                       OPCODE_INIT_ONLY_NOTE_KEY,
                                       sizeof(*noteToken)) != CSOUND_SUCCESS)
          return NOTOK;
        noteToken = (uint64_t *) csoundQueryInstanceVariable(
          csound, caller, OPCODE_INIT_ONLY_NOTE_KEY);
        if(noteToken == NULL) return NOTOK;
        *noteToken = caller->init_pass;
      }
      async_instance_lock(csound);
      header->init_only_instance_id = caller->instance_id;
      header->init_only_init_pass = *noteToken;
      header->init_only_owner = caller;
      ATOMIC_SET(header->initialized, 1);
      async_instance_unlock(csound);
    }
    else ATOMIC_SET(header->initialized, 1);
  }
  return OK;
}

static void opcode_dataspace_clear_initialized(CSOUND *csound,
                                                OPDS *dataspace) {
  if(dataspace != NULL) {
    OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
    async_instance_lock(csound);
    header->init_only_owner = NULL;
    ATOMIC_SET(header->initialized, 0);
    async_instance_unlock(csound);
  }
}

static int32_t opcode_dataspace_was_initialized(OPDS *dataspace) {
  return dataspace != NULL &&
    ATOMIC_GET(opcode_dataspace_header(dataspace)->initialized) != 0;
}

static int32_t opcode_dataspace_init_only_noop(CSOUND *csound,
                                                OPDS *dataspace,
                                                uint32_t udo_flag,
                                                const INSDS *caller) {
  OPCODE_DATASPACE_HEADER *header;
  uint64_t *noteToken;
  int32_t sameNote;
  if(!udo_flag || caller == NULL ||
     !user_opcode_recycled_init_only((UOPCODE *) dataspace)) return 0;
  header = opcode_dataspace_header(dataspace);
  /* The note marker survives reinit but is reset before a frame is reused. */
  async_instance_lock(csound);
  noteToken = (uint64_t *) csoundQueryInstanceVariable(
    csound, caller, OPCODE_INIT_ONLY_NOTE_KEY);
  sameNote = ATOMIC_GET(header->initialized) &&
    !ATOMIC_GET(header->native_ended) && noteToken != NULL &&
    header->init_only_owner == caller &&
    header->init_only_instance_id == caller->instance_id &&
    header->init_only_init_pass == *noteToken;
  async_instance_unlock(csound);
  return sameNote;
}

static int32_t opcode_setp_type_has_fsig(const CS_TYPE *type,
                                          const cs_float *arg) {
  CS_VARIABLE variable = {0};
  if(type == NULL || type == &CS_VAR_TYPE_F) return 0;
  variable.varType = type;
  if(type == &CS_VAR_TYPE_ARRAY)
    variable.subType = ((const ARRAYDAT *) arg)->arrayType;
  return csound_variable_contains_type(&variable, &CS_VAR_TYPE_F);
}

static int32_t opcode_setp_fsig_frame_valid(const PVSDAT *src,
                                             uint32_t frameKsmps) {
  size_t samples, sampleSize, bins;
  if(src == NULL || src->N < 2 || (src->N & 1)) return 0;
  if(src->sliding && (frameKsmps == 0 || src->NB != src->N / 2 + 1))
    return 0;
  samples = src->sliding ? (size_t) frameKsmps : 1;
  sampleSize = src->sliding ? sizeof(cs_float) : sizeof(cs_float32);
  bins = (size_t) src->N + 2;
  if(bins > SIZE_MAX / sampleSize / samples) return 0;
  return src->frame.auxp != NULL &&
    src->frame.size >= bins * sampleSize * samples;
}

static int32_t opcode_setp_copy_fsig(CSOUND *csound, PVSDAT *dest,
                                     const PVSDAT *src, uint32_t frameKsmps,
                                     AUXCH **auxchp) {
  size_t bytes;
  void *frame;
  if(!opcode_setp_fsig_frame_valid(src, frameKsmps)) return NOTOK;
  bytes = src->frame.size;
  frame = csound->Calloc(csound, bytes);
  if(frame == NULL) return NOTOK;
  memcpy(frame, src->frame.auxp, bytes);
  memcpy(dest, src, sizeof(PVSDAT) - sizeof(AUXCH));
  dest->frame.auxp = frame;
  dest->frame.size = bytes;
  dest->frame.endp = frame != NULL ? (char *) frame + bytes : NULL;
  dest->frame.nxtchp = NULL;
  *auxchp = &dest->frame;
  return OK;
}

static CS_VAR_MEM *opcode_setp_storage_new(CSOUND *csound, cs_float *arg,
                                            INSDS *ctx, uint32_t frameKsmps,
                                            AUXCH **auxchp) {
  const CS_TYPE *type = csoundGetTypeForArg(arg);
  CS_VARIABLE *var;
  CS_VAR_MEM *storage;
  cs_float *value;
  ARRAY_VAR_INIT arrayInit;
  const void *typeArg = NULL;
  size_t size;
  if(type == NULL || type->createVariable == NULL) return NULL;
  if(opcode_setp_type_has_fsig(type, arg)) return NULL;
  if(type == &CS_VAR_TYPE_ARRAY) {
    ARRAYDAT *array = (ARRAYDAT *) arg;
    arrayInit.dimensions = array->dimensions;
    arrayInit.type = array->arrayType;
    typeArg = &arrayInit;
  }
  var = csoundCreateVariableForType(csound, type, typeArg, ctx);
  if(var == NULL) return NULL;
  size = (size_t) CS_VAR_TYPE_OFFSET + (size_t) var->memBlockSize;
  size = (size + sizeof(cs_float) - 1) & ~(sizeof(cs_float) - 1);
  storage = (CS_VAR_MEM *) csound->Calloc(csound, size);
  if(storage == NULL) {
    csound->Free(csound, var);
    return NULL;
  }
  storage->varType = var->varType;
  value = (cs_float *) ((char *) storage + CS_VAR_TYPE_OFFSET);
  if(var->initializeVariableMemory != NULL)
    var->initializeVariableMemory(csound, var, value);
  if(type == &CS_VAR_TYPE_F) {
    if(opcode_setp_copy_fsig(csound, (PVSDAT *) value,
                             (const PVSDAT *) arg, frameKsmps,
                             auxchp) != OK) {
      opcode_setp_storage_free(csound, storage, *auxchp);
      csound->Free(csound, var);
      return NULL;
    }
  }
  else if(type->copyValue != NULL) type->copyValue(csound, type, value, arg, ctx);
  else memcpy(value, arg, (size_t) var->memBlockSize);
  csound->Free(csound, var);
  return storage;
}

static void opcode_setp_storage_free(CSOUND *csound, CS_VAR_MEM *storage,
                                      AUXCH *auxchp) {
  cs_float *value;
  while(auxchp != NULL) {
    AUXCH *next = auxchp->nxtchp;
    if(auxchp->auxp != NULL) csound->Free(csound, auxchp->auxp);
    memset(auxchp, 0, sizeof(*auxchp));
    auxchp = next;
  }
  if(storage == NULL) return;
  value = (cs_float *) ((char *) storage + CS_VAR_TYPE_OFFSET);
  if(storage->varType != NULL && storage->varType->freeVariableMemory != NULL)
    storage->varType->freeVariableMemory(csound, value);
  csound->Free(csound, storage);
}

static OPCODE_SETP_SLOT *opcode_setp_slot_new(CSOUND *csound,
                                              cs_float *arg, INSDS *ctx,
                                              uint32_t frameKsmps) {
  OPCODE_SETP_SLOT *slot;
  slot = (OPCODE_SETP_SLOT *) csound->Calloc(csound, sizeof(*slot));
  if(slot == NULL) return NULL;
  slot->storage = opcode_setp_storage_new(csound, arg, ctx, frameKsmps,
                                           &slot->auxchp);
  if(slot->storage == NULL) {
    csound->Free(csound, slot);
    return NULL;
  }
  slot->value = (cs_float *) ((char *) slot->storage + CS_VAR_TYPE_OFFSET);
  return slot;
}

static void opcode_setp_slot_free(CSOUND *csound, OPCODE_SETP_SLOT *slot) {
  if(slot == NULL) return;
  opcode_setp_storage_free(csound, slot->storage, slot->auxchp);
  csound->Free(csound, slot);
}

static void opcode_setp_slot_retire(CSOUND *csound, OPCODE_SETP_SLOT *slot) {
  if(slot == NULL) return;
  slot->retire.kind = OPCODE_RETIRE_SETP_SLOT;
  slot->retire.ptr = slot;
  opcode_retired_push(csound, &slot->retire);
}

static void opcode_dataspace_hold_setp_slot(OPCODE_DATASPACE_HEADER *header,
                                             OPCODE_SETP_SLOT *slot) {
  OPCODE_SETP_SLOT *head;
  if(slot == NULL) return;
  do {
    head = (OPCODE_SETP_SLOT *) OPCODE_ATOMIC_LOAD_PTR(header->setp_stale);
    slot->next = head;
  } while(!OPCODE_ATOMIC_CAS_PTR(header->setp_stale, slot, head));
}

static OPCODE_SETP_SLOT *opcode_dataspace_take_stale_slots(OPDS *dataspace) {
  if(dataspace == NULL) return NULL;
  return (OPCODE_SETP_SLOT *) OPCODE_ATOMIC_XCHG_PTR(
    opcode_dataspace_header(dataspace)->setp_stale, NULL);
}

static void opcode_dataspace_hold_stale_slots(OPDS *dataspace,
                                               OPCODE_SETP_SLOT *slots) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  OPCODE_SETP_SLOT *slot, *next;
  for(slot = slots; slot != NULL; slot = next) {
    next = slot->next;
    opcode_dataspace_hold_setp_slot(header, slot);
  }
}

static void opcode_setp_slots_retire(CSOUND *csound, OPCODE_SETP_SLOT *slots) {
  OPCODE_SETP_SLOT *slot, *next;
  for(slot = slots; slot != NULL; slot = next) {
    next = slot->next;
    opcode_setp_slot_retire(csound, slot);
  }
}

static void opcode_dataspace_retire_stale_slots(CSOUND *csound,
                                                 OPDS *dataspace) {
  opcode_setp_slots_retire(csound,
                           opcode_dataspace_take_stale_slots(dataspace));
}

static int32_t opcode_dataspace_rebind_was_alone(OPDS *dataspace,
                                                  long epoch,
                                                  long active) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  return ATOMIC_GET(header->active_callbacks) == active &&
         ATOMIC_GET(header->callback_epoch) == epoch;
}

/* Leave stale slots on the dataspace until user code returns or jumps. */
static void opcode_dataspace_finish_rebind(CSOUND *csound, OPDS *dataspace,
                                            OPCODE_SETP_SLOT *stale,
                                            long epoch, long active,
                                            int32_t success) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  if(success && opcode_dataspace_rebind_was_alone(dataspace, epoch, active)) {
    ATOMIC_SET(header->needs_rebind, 0);
    if(!opcode_dataspace_rebind_was_alone(dataspace, epoch, active))
      ATOMIC_SET(header->needs_rebind, 1);
    opcode_setp_slots_retire(csound, stale);
  }
  else {
    opcode_dataspace_hold_stale_slots(dataspace, stale);
    ATOMIC_SET(header->needs_rebind, 1);
  }
}

static void opcode_dataspace_free_setp_nodes(CSOUND *csound,
                                               OPCODE_SETP_ENTRY *entry) {
  while(entry != NULL) {
    OPCODE_SETP_ENTRY *next = entry->next;
    csound->Free(csound, entry);
    entry = next;
  }
}

static void opcode_dataspace_retire_setp_list(CSOUND *csound,
                                               OPCODE_SETP_ENTRY *entry) {
  while(entry != NULL) {
    OPCODE_SETP_ENTRY *next = entry->next;
    entry->retire.next = NULL;
    entry->retire.kind = OPCODE_RETIRE_SETP;
    entry->retire.runDeinit = 0;
    entry->retire.freeAfter = 1;
    entry->retire.ptr = entry;
    opcode_retired_push(csound, &entry->retire);
    entry = next;
  }
}

static OPCODE_SETP_ENTRY *opcode_dataspace_detach_setp(OPDS *dataspace) {
  OPCODE_DATASPACE_HEADER *header;
  OPCODE_SETP_ENTRY *entries;
  if(dataspace == NULL) return NULL;
  header = opcode_dataspace_header(dataspace);
  do {
    entries = (OPCODE_SETP_ENTRY *) OPCODE_ATOMIC_LOAD_PTR(header->setp);
  } while(!OPCODE_ATOMIC_CAS_PTR(header->setp, NULL, entries));
  return entries;
}

static void opcode_dataspace_hold_setp(CSOUND *csound, OPDS *dataspace) {
  OPCODE_SETP_ENTRY *entry, *next;
  OPCODE_DATASPACE_HEADER *header;
  if(dataspace == NULL) return;
  header = opcode_dataspace_header(dataspace);
  entry = opcode_dataspace_detach_setp(dataspace);
  for(; entry != NULL; entry = next) {
    next = entry->next;
    opcode_dataspace_hold_setp_slot(header, entry->slot);
    entry->next = NULL;
    opcode_dataspace_retire_setp_list(csound, entry);
  }
}

static void opcode_dataspace_free_setp(CSOUND *csound, OPDS *dataspace) {
  OPCODE_SETP_ENTRY *entry, *next;
  if(dataspace == NULL) return;
  entry = opcode_dataspace_detach_setp(dataspace);
  for(; entry != NULL; entry = next) {
    next = entry->next;
    opcode_setp_slot_retire(csound, entry->slot);
    entry->next = NULL;
    opcode_dataspace_retire_setp_list(csound, entry);
  }
  opcode_dataspace_retire_stale_slots(csound, dataspace);
}

static OPCODE_SETP_ENTRY *opcode_dataspace_find_setp(OPDS *dataspace,
                                                       uint32_t ndx) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  OPCODE_SETP_ENTRY *entry;
  for(entry = (OPCODE_SETP_ENTRY *) OPCODE_ATOMIC_LOAD_PTR(header->setp);
      entry != NULL; entry = entry->next)
    if(entry->ndx == ndx) return entry;
  return NULL;
}

static OPCODE_SETP_ENTRY *opcode_dataspace_clone_setp(CSOUND *csound,
                                                       OPCODE_SETP_ENTRY *old,
                                                       uint32_t ndx,
                                                       OPCODE_SETP_ENTRY *entry) {
  OPCODE_SETP_ENTRY *copy, *head = NULL, **tail = &head, *next;
  while(old != NULL) {
    if(old->ndx != ndx) {
      copy = (OPCODE_SETP_ENTRY *) csound->Calloc(csound, sizeof(*copy));
      if(copy == NULL) {
        opcode_dataspace_free_setp_nodes(csound, head);
        return NULL;
      }
      copy->ndx = old->ndx;
      copy->slot = old->slot;
      *tail = copy;
      tail = &copy->next;
    }
    old = old->next;
  }
  next = (OPCODE_SETP_ENTRY *) csound->Calloc(csound, sizeof(*next));
  if(next == NULL) {
    opcode_dataspace_free_setp_nodes(csound, head);
    return NULL;
  }
  next->ndx = ndx;
  next->slot = entry->slot;
  *tail = next;
  return head;
}

static int32_t opcode_dataspace_record_setp(CSOUND *csound, OPDS *dataspace,
                                              uint32_t ndx, cs_float *arg,
                                              INSDS *ctx,
                                              OPCODE_SETP_SLOT **replacedSlot) {
  OPCODE_DATASPACE_HEADER *header;
  OPCODE_SETP_ENTRY *entry, *old, *copy, *replaced;
  OPCODE_SETP_SLOT *slot, *oldSlot;
  if(dataspace == NULL || arg == NULL) return NOTOK;
  if(replacedSlot != NULL) *replacedSlot = NULL;
  header = opcode_dataspace_header(dataspace);
  entry = (OPCODE_SETP_ENTRY *) csound->Calloc(csound, sizeof(*entry));
  if(entry == NULL) return NOTOK;
  slot = opcode_setp_slot_new(csound, arg, ctx, header->creator_ksmps);
  if(slot == NULL) {
    csound->Free(csound, entry);
    return NOTOK;
  }
  entry->ndx = ndx;
  entry->slot = slot;
  for(int32_t attempts = 0; attempts < OPCODE_HOLDER_RETRIES; attempts++) {
    old = (OPCODE_SETP_ENTRY *) OPCODE_ATOMIC_LOAD_PTR(header->setp);
    copy = opcode_dataspace_clone_setp(csound, old, ndx, entry);
    if(copy == NULL) break;
    if(OPCODE_ATOMIC_CAS_PTR(header->setp, copy, old)) {
      oldSlot = NULL;
      for(replaced = old; replaced != NULL; replaced = replaced->next)
        if(replaced->ndx == ndx) {
          oldSlot = replaced->slot;
          break;
        }
      if(replacedSlot != NULL) *replacedSlot = oldSlot;
      opcode_dataspace_retire_setp_list(csound, old);
      csound->Free(csound, entry);
      return OK;
    }
    opcode_dataspace_free_setp_nodes(csound, copy);
  }
  opcode_setp_slot_free(csound, slot);
  csound->Free(csound, entry);
  return NOTOK;
}

static cs_float *opcode_dataspace_setp_arg(OPDS *dataspace, uint32_t ndx) {
  OPCODE_SETP_ENTRY *entry;
  if(dataspace == NULL) return NULL;
  entry = opcode_dataspace_find_setp(dataspace, ndx);
  return entry != NULL && entry->slot != NULL ? entry->slot->value : NULL;
}

static void opcode_dataspace_restore_setp(OPDS *dataspace,
                                           cs_float **inargp) {
  const TEXT *t;
  uint32_t slots;
  OPCODE_SETP_ENTRY *entry;
  if(dataspace == NULL || inargp == NULL) return;
  t = &(dataspace->optext->t);
  slots = input_slots(LOAD_LINK(t->oentry->intypes), t->inArgCount);
  for(entry = (OPCODE_SETP_ENTRY *)
        OPCODE_ATOMIC_LOAD_PTR(opcode_dataspace_header(dataspace)->setp);
      entry != NULL; entry = entry->next)
    if(entry->slot != NULL && entry->ndx < slots)
      inargp[entry->ndx] = entry->slot->value;
}



/**
 * allocate and initialise opcode dataspace (with hidden refcount prefix)
 */
static OPDS *opcode_dataspace_new(CSOUND *csound, OENTRY *entry, OPDS *h) {
    size_t dsblksiz = entry->dsblksiz > sizeof(OPDS) ?
      (size_t) entry->dsblksiz : sizeof(OPDS);
    size_t total;
    char *allocation;
    OPDS *dataspace;
    OPCODE_DATASPACE_HEADER *header;
    if(dsblksiz > (size_t) -1 - OPCODE_DATASPACE_PREFIX -
       (OPCODE_DATASPACE_ALIGNMENT - 1)) return NULL;
    total = OPCODE_DATASPACE_PREFIX + dsblksiz +
      (OPCODE_DATASPACE_ALIGNMENT - 1);
    allocation = (char *) csound->Calloc(csound, total);
    if(allocation == NULL) return NULL;
    dataspace = (OPDS *) (((uintptr_t) allocation + OPCODE_DATASPACE_PREFIX +
                           OPCODE_DATASPACE_ALIGNMENT - 1) &
                          ~(uintptr_t) (OPCODE_DATASPACE_ALIGNMENT - 1));
    header = opcode_dataspace_header(dataspace);
    header->allocation = allocation;
    header->allocationSize = total;
    header->setp = NULL;
    header->setp_stale = NULL;
    header->auxchp = NULL;
    header->fdchp = NULL;
    memset(&header->retire, 0, sizeof(header->retire));
    header->retired = 0;
    header->isUdo = entry->useropinfo != NULL;
    opcode_dataspace_set_creator_context(csound, dataspace, h->insdshead);
    header->size = dsblksiz;
    header->outargp = NULL;
    header->inargp = NULL;
    header->pending_deinit = 0;
    header->deinit_done = 0;
    header->active_callbacks = 0;
    header->callback_epoch = 0;
    header->needs_rebind = 0;
    *opcode_dataspace_refslot(dataspace) = 1;
    header->initialized = 0;
    dataspace->insdshead = h->insdshead;
    dataspace->optext = csound->Calloc(csound, sizeof(OPTXT));
    if(dataspace->optext != NULL) {
      dataspace->optext->t.oentry = entry;
      dataspace->optext->t.opcod = entry->opname;
      dataspace->optext->t.inlist =
        csound->Calloc(csound, sizeof(ARGLST));
    }
    dataspace->init = entry->init;
    dataspace->perf = entry_perf(entry);
    dataspace->deinit = entry->deinit;
    return dataspace;
}

/**
 * element i of an Opcode[] array: the array stride is the aligned
 * member size of the Opcode type, which can exceed sizeof(OPCODEOBJ)
 */
static inline OPCODEOBJ *opcode_array_obj(ARRAYDAT *array, int32_t i) {
  return (OPCODEOBJ *) ((char *) array->data +
                        (size_t) i * array->arrayMemberSize);
}

static void opcode_dataspace_free_now(CSOUND *csound, OPDS *dataspace) {
  OPCODE_DATASPACE_HEADER *header;
  if(dataspace == NULL) return;
  header = opcode_dataspace_header(dataspace);
  auxchfree_chain(csound, &header->auxchp);
  fdchclose_chain(csound, &header->fdchp);
  opcode_dataspace_release_binding_owner(dataspace);
  opcode_dataspace_free_setp(csound, dataspace);
  if(dataspace->optext != NULL) {
    csound->Free(csound, dataspace->optext->t.inlist);
    csound->Free(csound, dataspace->optext);
  }
  csound->Free(csound, opcode_dataspace_base(dataspace));
}

static int32_t opcode_dataspace_try_incref(OPDS *dataspace) {
  uint32_t old;
  uint32_t *ref;
  if(dataspace == NULL) return 0;
  ref = opcode_dataspace_refslot(dataspace);
  for(;;) {
    old = (uint32_t) ATOMIC_GET(*ref);
    if(old == 0 || old == 0xffffffffu) return 0;
    if(OPCODE_ATOMIC_CAS_U32(*ref, old + 1, old)) return (int32_t) (old + 1);
  }
  return 0;
}

/* Reserve the sole owner reference while create resets its dataspace. */
static int32_t opcode_dataspace_claim_unique(OPDS *dataspace) {
  uint32_t *ref = opcode_dataspace_refslot(dataspace);
  uint32_t expected = 1;
  return OPCODE_ATOMIC_CAS_U32(*ref, 0xffffffffu, expected);
}

static void opcode_dataspace_unclaim_unique(OPDS *dataspace) {
  ATOMIC_SET(*opcode_dataspace_refslot(dataspace), 1);
}

static int32_t opcode_dataspace_decref_cas(OPDS *dataspace) {
  uint32_t old;
  uint32_t *ref;
  if(dataspace == NULL) return 0;
  ref = opcode_dataspace_refslot(dataspace);
  for(;;) {
    old = (uint32_t) ATOMIC_GET(*ref);
    if(old == 0) return 0;
    if(old == 0xffffffffu) return -1;
    if(OPCODE_ATOMIC_CAS_U32(*ref, old - 1, old)) return (int32_t) (old - 1);
  }
}

static void opcode_dataspace_setref_unlocked(OPDS *dataspace, uint32_t count) {
  if(dataspace != NULL) ATOMIC_SET(*opcode_dataspace_refslot(dataspace), count);
}

static void opcode_dataspace_retire(CSOUND *csound, OPDS *dataspace,
                                     int32_t runDeinit, int32_t freeAfter) {
  OPCODE_DATASPACE_HEADER *header;
  uint32_t old, request, updated;
  if(dataspace == NULL) return;
  header = opcode_dataspace_header(dataspace);
  request = OPCODE_DATASPACE_RETIRING |
    (runDeinit ? OPCODE_DATASPACE_RUN_DEINIT : 0) |
    (freeAfter ? OPCODE_DATASPACE_FREE_AFTER : 0);
  for(;;) {
    old = (uint32_t) ATOMIC_GET(header->retired);
    if(old == OPCODE_DATASPACE_FREED) return;
    if(old != 0) {
      updated = old | (request &
        ((old & OPCODE_DATASPACE_DEINIT_STARTED) ?
          ~OPCODE_DATASPACE_RUN_DEINIT : ~0u)) |
        (freeAfter && !(old & OPCODE_DATASPACE_FREE_AFTER) ?
           OPCODE_DATASPACE_FREE_WAIT : 0);
      if(updated == old ||
         OPCODE_ATOMIC_CAS_U32(header->retired, updated, old)) return;
      continue;
    }
    if(OPCODE_ATOMIC_CAS_U32(header->retired, request, old)) break;
  }
  header->retire.next = NULL;
  header->retire.kind = OPCODE_RETIRE_DATASPACE;
  header->retire.ptr = dataspace;
  opcode_retired_push(csound, &header->retire);
}

void opcode_dataspace_free(CSOUND *csound, OPDS *dataspace) {
  opcode_dataspace_retire(csound, dataspace, 0, 1);
}

void opcode_dataspace_release_spare(CSOUND *csound, OPCODEOBJ *obj) {
  OPDS *spare;
  if(obj == NULL) return;
  opcode_acquire_readers_enter();
  spare = (OPDS *) OPCODE_ATOMIC_XCHG_PTR(obj->spare, NULL);
  if(spare != NULL && ((UOPCODE *) spare)->ip == NULL)
    opcode_dataspace_free(csound, spare);
  opcode_acquire_readers_leave();
}


int32_t opcode_dataspace_refcount(OPDS *dataspace) {
  if(dataspace == NULL) return 0;
  return (int32_t) ATOMIC_GET(*opcode_dataspace_refslot(dataspace));
}

int32_t opcode_dataspace_incref(OPDS *dataspace) {
  return opcode_dataspace_try_incref(dataspace);
}

int32_t opcode_dataspace_decref(OPDS *dataspace) {
  return opcode_dataspace_decref_cas(dataspace);
}

void opcode_dataspace_setref(OPDS *dataspace, uint32_t count) {
  opcode_dataspace_setref_unlocked(dataspace, count);
}

static void opcode_dataspace_release_last(CSOUND *csound, OPCODEOBJ *owner,
                                           OPDS *dataspace,
                                           int32_t runDeinit) {
  OPDS *spare;
  int32_t keepSpare = 0, retiredForSpare = 0;
  runDeinit |= ATOMIC_GET(opcode_dataspace_header(dataspace)->pending_deinit) != 0;
  if(owner != NULL && opcode_dataspace_is_udo(dataspace)) {
    opcode_acquire_readers_enter();
    for(int32_t attempts = 0; attempts < OPCODE_HOLDER_RETRIES; attempts++) {
      if((OPDS *) OPCODE_ATOMIC_LOAD_PTR(owner->dataspace) != NULL) break;
      spare = (OPDS *) OPCODE_ATOMIC_LOAD_PTR(owner->spare);
      if(spare == dataspace) {
        opcode_dataspace_retire(csound, dataspace, runDeinit, 0);
        retiredForSpare = 1;
        keepSpare = 1;
        break;
      }
      if(spare != NULL && ((UOPCODE *) spare)->ip != NULL) break;
      if(!retiredForSpare) {
        opcode_dataspace_retire(csound, dataspace, runDeinit, 0);
        retiredForSpare = 1;
      }
      if(OPCODE_ATOMIC_CAS_PTR(owner->spare, dataspace, spare)) {
        keepSpare = 1;
        if(spare != NULL) opcode_dataspace_retire(csound, spare, 1, 1);
        break;
      }
    }
    opcode_acquire_readers_leave();
  }
  if(!retiredForSpare || !keepSpare)
    opcode_dataspace_retire(csound, dataspace, runDeinit, !keepSpare);
}

static int32_t opcode_dataspace_drop_owner(CSOUND *csound, OPCODEOBJ *owner,
                                            OPDS *dataspace,
                                            int32_t runDeinit) {
  OPCODE_DATASPACE_HEADER *header;
  uint32_t *ref;
  uint32_t old;
  int32_t rc;
  if(dataspace == NULL) return 0;
  header = opcode_dataspace_header(dataspace);
  ref = opcode_dataspace_refslot(dataspace);
  if(!header->isUdo) {
    for(;;) {
      old = (uint32_t) ATOMIC_GET(*ref);
      if(old == 0) return 0;
      if(old == 0xffffffffu) return -1;
      /* Queue end while this ref still pins dataspace. A late reader must
         recheck the unpublished object before it can use that ref. */
      if(old == 2 &&
         OPCODE_ATOMIC_LOAD_PTR(header->native_owner_list) != NULL &&
         !ATOMIC_GET(header->native_hold_released))
        opcode_native_end(csound, dataspace, 1);
      if(OPCODE_ATOMIC_CAS_U32(*ref, old - 1, old)) {
        rc = (int32_t) (old - 1);
        break;
      }
    }
  }
  else rc = opcode_dataspace_decref_cas(dataspace);
  if(rc == 0)
    opcode_dataspace_release_last(csound, owner, dataspace, runDeinit);
  return rc;
}

static void opcode_native_end(CSOUND *csound, OPDS *dataspace,
                              int32_t creatorTurnoff) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  uint32_t expected = 0;
  ATOMIC_SET(header->native_ended, 1);
  if(OPCODE_ATOMIC_CAS_U32(header->native_deinit_queued, 1, expected)) {
    header->native_deinit_retire.kind = OPCODE_RETIRE_NATIVE_DEINIT;
    header->native_deinit_retire.ptr = dataspace;
    opcode_retired_push(csound, &header->native_deinit_retire);
  }
  if(!creatorTurnoff) return;
  ATOMIC_SET(header->native_turnoff, 1);
  expected = 0;
  if(OPCODE_ATOMIC_CAS_U32(header->native_owner_queued, 1, expected)) {
    header->native_owner_retire.kind = OPCODE_RETIRE_NATIVE_OWNER;
    header->native_owner_retire.ptr = dataspace;
    opcode_retired_push(csound, &header->native_owner_retire);
  }
}

static int32_t opcode_native_register_creator(CSOUND *csound,
                                               OPDS *dataspace,
                                               INSDS *creator) {
  OPCODE_NATIVE_OWNER_LIST *list;
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  if(creator == NULL || creator->csound != csound) return NOTOK;
  /* The caller's init pass keeps creator alive. Create the named storage
     before the async lock, since allocation can jump on failure. Turnoff
     waits for init to finish before it queries this list. */
  list = (OPCODE_NATIVE_OWNER_LIST *) csoundQueryInstanceVariable(
    csound, creator, OPCODE_NATIVE_OWNER_KEY);
  if(list == NULL) {
    if(csoundCreateInstanceVariable(csound, creator, OPCODE_NATIVE_OWNER_KEY,
                                   sizeof(*list)) != CSOUND_SUCCESS)
      return NOTOK;
    list = (OPCODE_NATIVE_OWNER_LIST *) csoundQueryInstanceVariable(
      csound, creator, OPCODE_NATIVE_OWNER_KEY);
    if(list == NULL) return NOTOK;
  }
  if(!opcode_dataspace_try_incref(dataspace)) return NOTOK;
  async_instance_lock(csound);
  if(list->instance_id != creator->instance_id) {
    if(list->head != NULL ||
       (ATOMIC_GET(list->state) & OPCODE_NATIVE_ACTIVE) != 0) {
      async_instance_unlock(csound);
      opcode_dataspace_drop_owner(csound, NULL, dataspace, 0);
      return NOTOK;
    }
    ATOMIC_SET(list->state, 0);
    list->instance_id = creator->instance_id;
  }
  if(ATOMIC_GET(list->state) & OPCODE_NATIVE_ENDING) {
    async_instance_unlock(csound);
    opcode_dataspace_drop_owner(csound, NULL, dataspace, 0);
    return NOTOK;
  }
  ATOMIC_INCR(creator->async_ref_count);
  header->native_creator_next = list->head;
  OPCODE_ATOMIC_STORE_PTR(header->native_owner_list, list);
  list->head = dataspace;
  async_instance_unlock(csound);
  return OK;
}

static void opcode_native_unlink_creator_locked(OPDS *dataspace) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  OPCODE_NATIVE_OWNER_LIST *list = (OPCODE_NATIVE_OWNER_LIST *)
    OPCODE_ATOMIC_LOAD_PTR(header->native_owner_list);
  OPDS **link;
  if(list == NULL) return;
  for(link = &list->head; *link != NULL;
      link = &opcode_dataspace_header(*link)->native_creator_next) {
    if(*link != dataspace) continue;
    *link = header->native_creator_next;
    header->native_creator_next = NULL;
    break;
  }
  OPCODE_ATOMIC_STORE_PTR(header->native_owner_list, NULL);
}

static void opcode_native_unregister_failed(CSOUND *csound,
                                             OPDS *dataspace) {
  OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
  OPCODE_NATIVE_OWNER_LIST *list = (OPCODE_NATIVE_OWNER_LIST *)
    OPCODE_ATOMIC_LOAD_PTR(header->native_owner_list);
  INSDS *creator = dataspace->insdshead;
  OPDS **link;
  int32_t removed = 0;
  if(list == NULL) return;
  async_instance_lock(csound);
  for(link = &list->head; *link != NULL;
      link = &opcode_dataspace_header(*link)->native_creator_next) {
    if(*link != dataspace) continue;
    *link = header->native_creator_next;
    header->native_creator_next = NULL;
    OPCODE_ATOMIC_STORE_PTR(header->native_owner_list, NULL);
    ATOMIC_DECR(creator->async_ref_count);
    removed = 1;
    break;
  }
  async_instance_unlock(csound);
  if(removed) opcode_dataspace_drop_owner(csound, NULL, dataspace, 0);
}

static int32_t opcode_native_list_mark_ending(OPCODE_NATIVE_OWNER_LIST *list) {
  uint32_t old, updated;
  do {
    old = (uint32_t) ATOMIC_GET(list->state);
    updated = old | OPCODE_NATIVE_ENDING;
  } while(!OPCODE_ATOMIC_CAS_U32(list->state, updated, old));
  return (old & OPCODE_NATIVE_ACTIVE) != 0;
}

int32_t opcode_native_creator_begin_turnoff(CSOUND *csound, INSDS *creator) {
  OPCODE_NATIVE_OWNER_LIST *list =
    (OPCODE_NATIVE_OWNER_LIST *) csoundQueryInstanceVariable(
      csound, creator, OPCODE_NATIVE_OWNER_KEY);
  if(list == NULL || list->instance_id != creator->instance_id) return 0;
  return opcode_native_list_mark_ending(list);
}

int32_t opcode_native_creator_active(CSOUND *csound, INSDS *creator) {
  OPCODE_NATIVE_OWNER_LIST *list =
    (OPCODE_NATIVE_OWNER_LIST *) csoundQueryInstanceVariable(
      csound, creator, OPCODE_NATIVE_OWNER_KEY);
  if(list == NULL || list->instance_id != creator->instance_id) return 0;
  return (ATOMIC_GET(list->state) & OPCODE_NATIVE_ACTIVE) != 0;
}

void opcode_native_creator_cancel_turnoff(CSOUND *csound, INSDS *creator) {
  OPCODE_NATIVE_OWNER_LIST *list =
    (OPCODE_NATIVE_OWNER_LIST *) csoundQueryInstanceVariable(
      csound, creator, OPCODE_NATIVE_OWNER_KEY);
  uint32_t old, updated;
  if(list == NULL || list->instance_id != creator->instance_id) return;
  do {
    old = (uint32_t) ATOMIC_GET(list->state);
    updated = old & ~OPCODE_NATIVE_ENDING;
  } while(!OPCODE_ATOMIC_CAS_U32(list->state, updated, old));
}

void opcode_native_creator_end(CSOUND *csound, INSDS *creator) {
  OPCODE_NATIVE_OWNER_LIST *list;
  OPDS *dataspace, *next;
  async_instance_lock(csound);
  list = (OPCODE_NATIVE_OWNER_LIST *) csoundQueryInstanceVariable(
    csound, creator, OPCODE_NATIVE_OWNER_KEY);
  if(list == NULL) {
    async_instance_unlock(csound);
    return;
  }
  opcode_native_list_mark_ending(list);
  dataspace = list->head;
  list->head = NULL;
  while(dataspace != NULL) {
    OPCODE_DATASPACE_HEADER *header = opcode_dataspace_header(dataspace);
    next = header->native_creator_next;
    header->native_creator_next = NULL;
    opcode_native_end(csound, dataspace, 1);
    dataspace = next;
  }
  async_instance_unlock(csound);
}

static void opcode_dataspace_release_temp(CSOUND *csound, OPCODEOBJ *owner,
                                          OPDS *dataspace, int32_t runDeinit) {
  if(dataspace != NULL)
    opcode_dataspace_drop_owner(csound, owner, dataspace, runDeinit);
}

void opcode_dataspace_release_acquired(CSOUND *csound, OPCODEOBJ *owner,
                                       OPDS *dataspace, int32_t runDeinit) {
  opcode_dataspace_release_temp(csound, owner, dataspace, runDeinit);
}

OPCODE_COPY_STATUS opcode_dataspace_acquire_copy(CSOUND *csound,
                                                  OPCODEOBJ *src, INSDS *ctx,
                                                  OPDS **dataspace,
                                                  size_t *size,
                                                  cs_float ***outargp,
                                                  cs_float ***inargp,
                                                  uint32_t *udo_flag) {
  OPDS *ds, *current;
  int32_t attempts = 0;
  size_t copySize;
  cs_float **copyOutargp, **copyInargp;
  uint32_t copyUdoFlag;
  OPCODE_COPY_STATUS status = OPCODE_COPY_EMPTY;
  OPCODE_CALLBACK_SCOPE *scope;
  if(src == NULL) return OPCODE_COPY_EMPTY;
  /* A successful copy must return the reference it acquired. */
  if(dataspace == NULL) return OPCODE_COPY_BUSY;
  *dataspace = NULL;
  if(size != NULL) *size = 0;
  if(outargp != NULL) *outargp = NULL;
  if(inargp != NULL) *inargp = NULL;
  if(udo_flag != NULL) *udo_flag = 0;
  if(opcode_callback_depth >= OPCODE_CALLBACK_SCOPE_MAX)
    return OPCODE_COPY_BUSY;
  scope = &opcode_callback_stack[opcode_callback_depth++];
  memset(scope, 0, sizeof(*scope));
  scope->csound = csound;
  scope->dataspace = NULL;
  scope->runScope = 0;
  scope->readPin = 0;
  scope->readerGuard = 1;
  scope->readDeinit = 1;
  opcode_acquire_readers_enter();
  while(attempts++ < OPCODE_HOLDER_RETRIES) {
    status = OPCODE_COPY_EMPTY;
    ds = (OPDS *) OPCODE_ATOMIC_LOAD_PTR(src->dataspace);
    if(ds == NULL) break;
    if(opcode_acquire_hook != NULL) opcode_acquire_hook(csound, src, ds);
    if(!opcode_dataspace_try_incref(ds)) {
      if((OPDS *) OPCODE_ATOMIC_LOAD_PTR(src->dataspace) == ds) {
        status = OPCODE_COPY_BUSY;
        break;
      }
      continue;
    }
    scope->dataspace = ds;
    scope->readPin = 1;
    scope->readDeinit = 1;
    OPCODE_SNAPSHOT snap;
    opcode_snapshot_from_dataspace(&snap, ds);
    copySize = snap.size;
    copyOutargp = snap.outargp;
    copyInargp = snap.inargp;
    copyUdoFlag = snap.udo_flag;
    if((OPDS *) OPCODE_ATOMIC_LOAD_PTR(src->dataspace) != ds) {
      scope->readPin = 0;
      opcode_dataspace_release_temp(csound, NULL, ds, 1);
      continue;
    }
    if(opcode_dataspace_ended(ds, copyUdoFlag))
      status = OPCODE_COPY_ENDED;
    else {
      scope->readDeinit = 0;
      status = context_check(csound, ds, ctx) != OK
        ? OPCODE_COPY_CONTEXT : OPCODE_COPY_OK;
    }
    current = (OPDS *) OPCODE_ATOMIC_LOAD_PTR(src->dataspace);
    if(current == ds) {
      if(status != OPCODE_COPY_OK) {
        scope->readPin = 0;
        opcode_dataspace_release_temp(csound, NULL, ds, 0);
        break;
      }
      if(dataspace != NULL) *dataspace = ds;
      if(size != NULL) *size = copySize;
      if(outargp != NULL) *outargp = copyOutargp;
      if(inargp != NULL) *inargp = copyInargp;
      if(udo_flag != NULL) *udo_flag = copyUdoFlag;
      scope->readPin = 0;  /* The caller now owns this pin. */
      break;
    }
    scope->readPin = 0;
    opcode_dataspace_release_temp(csound, NULL, ds, 1);
  }
  if(attempts > OPCODE_HOLDER_RETRIES) status = OPCODE_COPY_BUSY;
  opcode_acquire_readers_leave();
  opcode_callback_depth--;
  return status;
}

static int32_t opcode_dataspace_detach(OPCODEOBJ *obj,
                                       OPDS *dataspace,
                                       int32_t runDeinit) {
  if(!OPCODE_ATOMIC_CAS_PTR(obj->dataspace, NULL, dataspace)) return 0;
  if(runDeinit)
    ATOMIC_SET(opcode_dataspace_header(dataspace)->pending_deinit, 1);
  if(OPCODE_ATOMIC_LOAD_PTR(obj->dataspace) == NULL) {
    OPCODE_ATOMIC_STORE_PTR(obj->outargp, NULL);
    OPCODE_ATOMIC_STORE_PTR(obj->inargp, NULL);
  }
  return 1;
}

int32_t opcode_dataspace_release(CSOUND *csound, OPCODEOBJ *obj,
                                  int32_t runDeinit) {
  OPDS *dataspace;
  if(obj == NULL) return 0;
  opcode_acquire_readers_enter();
  dataspace = (OPDS *) OPCODE_ATOMIC_XCHG_PTR(obj->dataspace, NULL);
  if(dataspace == NULL) {
    opcode_acquire_readers_leave();
    return 0;
  }
  if(runDeinit)
    ATOMIC_SET(opcode_dataspace_header(dataspace)->pending_deinit, 1);
  if(OPCODE_ATOMIC_LOAD_PTR(obj->dataspace) == NULL) {
    OPCODE_ATOMIC_STORE_PTR(obj->outargp, NULL);
    OPCODE_ATOMIC_STORE_PTR(obj->inargp, NULL);
  }
  int32_t rc = opcode_dataspace_drop_owner(csound, obj, dataspace,
                                            runDeinit);
  opcode_acquire_readers_leave();
  return rc;
}

OPCODE_COPY_STATUS opcode_dataspace_assign_copy(CSOUND *csound,
                                                 OPCODEOBJ *obj,
                                                 OPDS *dataspace, size_t size,
                                                 cs_float **outargp,
                                                 cs_float **inargp,
                                                 uint32_t udo_flag) {
  OPDS *old;
  int32_t attempts = 0;
  if(ATOMIC_GET(obj->readonly)) {
    return OPCODE_COPY_READONLY;
  }
  if(dataspace != NULL && opcode_copy_publish_hook != NULL)
    opcode_copy_publish_hook(csound, obj);
  opcode_acquire_readers_enter();
  while(attempts++ < OPCODE_HOLDER_RETRIES) {
    old = (OPDS *) OPCODE_ATOMIC_LOAD_PTR(obj->dataspace);
    if(old == dataspace && old != NULL) {
      opcode_acquire_readers_leave();
      opcode_dataspace_release_temp(csound, NULL, dataspace, 0);
      return OPCODE_COPY_OK;
    }
    if(OPCODE_ATOMIC_CAS_PTR(obj->dataspace, dataspace, old)) break;
  }
  if(attempts > OPCODE_HOLDER_RETRIES) {
    opcode_acquire_readers_leave();
    if(dataspace != NULL)
      opcode_dataspace_release_temp(csound, NULL, dataspace, 0);
    return OPCODE_COPY_BUSY;
  }
  if(old != NULL)
    ATOMIC_SET(opcode_dataspace_header(old)->pending_deinit, 1);
  ATOMIC_SET_SIZE(obj->size, dataspace != NULL ? size : 0);
  OPCODE_ATOMIC_STORE_PTR(obj->outargp, outargp);
  OPCODE_ATOMIC_STORE_PTR(obj->inargp, inargp);
  ATOMIC_SET(obj->udo_flag, dataspace != NULL ? udo_flag : 0);
  ATOMIC_SET(obj->readonly, 0);
  if(old != NULL)
    opcode_dataspace_drop_owner(csound, obj, old, 1);
  opcode_acquire_readers_leave();
  return dataspace != NULL ? OPCODE_COPY_OK : OPCODE_COPY_EMPTY;
}

/**
 * take back a UDO dataspace kept by delete: reuse it for the same
 * definition, or free it once its instance has been deactivated
 */
static OPDS *opcode_take_spare(CSOUND *csound, OPCODEOBJ *obj, OENTRY *entry) {
  UOPCODE *udo;
  OPDS *spare, *result = NULL;
  opcode_acquire_readers_enter();
  for(;;) {
    spare = (OPDS *) OPCODE_ATOMIC_LOAD_PTR(obj->spare);
    if(spare == NULL) goto done;
    /* Reclaim must finish the old deinit before this dataspace is reused. */
    if(ATOMIC_GET(opcode_dataspace_header(spare)->retired) != 0) goto done;
    if(OPCODE_ATOMIC_CAS_PTR(obj->spare, NULL, spare)) break;
  }
  /* An earlier holder reader may still have the raw address. It must not
     observe the same address after we reset and publish this spare. */
  if(ATOMIC_GET(opcode_acquire_readers) != 1) {
    opcode_dataspace_retire(csound, spare, 1, 1);
    goto done;
  }
  udo = (UOPCODE *) spare;
  if(udo->h.optext != NULL && udo->h.optext->t.oentry == entry) {
    opcode_dataspace_set_binding(spare, NULL, NULL);
    udo->h.optext->t.outlist = NULL;
    result = spare;
  }
  else opcode_dataspace_retire(csound, spare, 1, 1);
done:
  opcode_acquire_readers_leave();
  return result;
}


/* An overload selector can be an integer index or a type signature string. */
static int32_t overload_arg_is_string(const void *arg) {
  return arg != NULL && csoundGetTypeForArg(arg) == &CS_VAR_TYPE_S;
}

/* The integer form accepts the same scalar types as an optional i-rate ('o')
   arg, including reserved numeric values such as 0dbfs and sr. */
static int32_t overload_arg_is_index(const void *arg) {
  const CS_TYPE *type = arg != NULL ? csoundGetTypeForArg(arg) : NULL;
  return type == &CS_VAR_TYPE_I || type == &CS_VAR_TYPE_C ||
         type == &CS_VAR_TYPE_P || type == &CS_VAR_TYPE_R;
}

/* Normalise one side of a type signature: trim whitespace, drop the commas
   used by UDO-style type lists and remove one pair of enclosing parentheses.
   "void", "0" and "()" all denote an empty type list. */
static char *normalize_overload_type_list(CSOUND *csound, const char *start,
                                         size_t len) {
  size_t i, n = 0;
  char *result;
  while (len > 0 && isspace((unsigned char) *start)) {
    start++;
    len--;
  }
  while (len > 0 && isspace((unsigned char) start[len - 1]))
    len--;
  if (len >= 2 && start[0] == '(' && start[len - 1] == ')') {
    start++;
    len -= 2;
  }
  result = csound->Malloc(csound, len + 1);
  for (i = 0; i < len; i++) {
    char c = start[i];
    if (!isspace((unsigned char) c) && c != ',')
      result[n++] = c;
  }
  result[n] = '\0';
  if (strcmp(result, "void") == 0 || strcmp(result, "0") == 0)
    result[0] = '\0';
  return result;
}

/* Split "<in-types>-><out-types>" at the single arrow. Unlike ':', the arrow
   cannot occur inside a ":TypeName;" struct type name. */
static int32_t split_overload_signature(CSOUND *csound, const char *signature,
                                       char **intypes, char **outypes) {
  const char *arrow = strstr(signature, "->");
  if (arrow == NULL || strstr(arrow + 2, "->") != NULL)
    return NOTOK;
  *intypes = normalize_overload_type_list(csound, signature,
                                         (size_t) (arrow - signature));
  *outypes = normalize_overload_type_list(csound, arrow + 2,
                                          strlen(arrow + 2));
  return OK;
}

/* List every overload of an OpcodeDef, one "<in>-><out>" line each. Used for
   both the signature no-match error and the index out-of-range error. */
static void print_overload_list(CSOUND *csound, OPCODEREF *ref) {
  int32_t i;
  csound->Message(csound, Str("available overloads:\n"));
  for (i = 0; i < ref->entries->count; i++) {
    OENTRY *candidate = ref->entries->entries[i];
    const char *in = LOAD_LINK(candidate->intypes);
    const char *out = LOAD_LINK(candidate->outypes);
    csound->Message(csound, Str("  %s->%s\n"),
      in != NULL && in[0] != '\0' ? in : "()",
      out != NULL && out[0] != '\0' ? out : "()");
  }
}

/* Find the OpcodeDef overload whose in- and out-types match a type signature
   such as "a[]kk->a" or "akk->()". Reports an init error if there is no
   match. */
static OENTRY *find_overload_by_signature(CSOUND *csound, OPCODEREF *ref,
                                         const char *signature) {
  char *intypes = NULL, *outypes = NULL;
  OENTRY *entry;
  if (ref->entries == NULL || ref->entries->count <= 0 ||
      ref->entries->entries[0] == NULL)
    return csound->InitError(csound, Str("invalid opcode reference\n")), NULL;
  if (split_overload_signature(csound, signature, &intypes, &outypes) != OK) {
    csound->InitError(csound,
      Str("invalid opcode overload type signature '%s' (expected "
          "\"<in-types>-><out-types>\")\n"), signature);
    return NULL;
  }
  /* Delegate overload selection to the normal opcode resolver. */
  entry = resolve_opcode(csound, ref->entries, outypes, intypes);
  if (entry == NULL) {
    char *name = get_opcode_short_name(csound, ref->entries->entries[0]->opname);
    const char *inDisplay = intypes[0] != '\0' ? intypes : "()";
    const char *outDisplay = outypes[0] != '\0' ? outypes : "()";
    csound->InitError(csound,
      Str("no overload of '%s' matches type signature '%s->%s'\n"),
      name, inDisplay, outDisplay);
    print_overload_list(csound, ref);
    if (name != ref->entries->entries[0]->opname)
      csound->Free(csound, name);
  }
  csound->Free(csound, intypes);
  csound->Free(csound, outypes);
  return entry;
}

/* Find the OpcodeDef overload by integer index. A negative index clamps to
   zero for backwards compatibility; a positive out-of-range index is an init
   error. The overload list is verbose, so it is only printed with -odebug. */
static OENTRY *find_overload_by_index(CSOUND *csound, OPCODEREF *ref,
                                      int32_t ovl) {
  char *name;
  if (ref->entries == NULL || ref->entries->count <= 0 ||
      ref->entries->entries[0] == NULL)
    return csound->InitError(csound, Str("invalid opcode reference\n")), NULL;
  if (ovl < 0)
    ovl = 0;
  if (ovl >= ref->entries->count) {
    name = get_opcode_short_name(csound, ref->entries->entries[0]->opname);
    csound->InitError(csound,
      Str("overload index %d out of range for '%s' (valid range 0-%d)\n"),
      ovl, name, ref->entries->count - 1);
    if (name != ref->entries->entries[0]->opname)
      csound->Free(csound, name);
    else
      name = NULL;
    if (csound->oparms != NULL && csound->oparms->odebug)
      print_overload_list(csound, ref);
    return NULL;
  }
  return ref->entries->entries[ovl];
}

/**
 *  create single OpcodeObj from OpcodeDef
 *
 *  opc:Opcode create ref:OpcodeDef[,overload:i|S]
 */
static int32_t opcode_create_one(CSOUND *csound, OPCODEOBJ *obj,
                                 OENTRY *entry, OPDS *call) {
  OPDS *dataspace;
  for(;;) {
    opcode_acquire_readers_enter();
    dataspace = (OPDS *) OPCODE_ATOMIC_LOAD_PTR(obj->dataspace);
    if(dataspace != NULL) {
      if(opcode_reuse_hook != NULL)
        opcode_reuse_hook(csound, obj, dataspace);
      if(!opcode_dataspace_detach(obj, dataspace, 0)) {
        opcode_acquire_readers_leave();
        continue;
      }
      /* Once detached, a new reader cannot find this dataspace. A reader
         that loaded it earlier must leave before we reset it. */
      int32_t sameEntry =
        opcode_dataspace_header(dataspace)->size >= entry->dsblksiz &&
        dataspace->optext != NULL &&
        dataspace->optext->t.oentry == entry;
      /* Native dataspace keeps its creator registration and end state.
         Reusing it here would publish an ended object without a new pin. */
      int32_t reuse = sameEntry && opcode_dataspace_is_udo(dataspace) &&
        ATOMIC_GET(opcode_acquire_readers) == 1 &&
        opcode_dataspace_claim_unique(dataspace);
      opcode_acquire_readers_leave();
      if(reuse) {
        OPDS *empty = NULL;
        opcode_dataspace_clear_initialized(csound, dataspace);
        opcode_dataspace_hold_setp(csound, dataspace);
        opcode_dataspace_set_binding(dataspace, NULL, NULL);
        dataspace->optext->t.outlist = NULL;
        opcode_dataspace_set_creator_context(csound, dataspace,
                                              call->insdshead);
        opcode_dataspace_unclaim_unique(dataspace);
        if(OPCODE_ATOMIC_CAS_PTR(obj->dataspace, dataspace, empty)) {
          ATOMIC_SET(obj->udo_flag, entry->useropinfo == NULL ? 0 : 1);
          ATOMIC_SET_SIZE(obj->size, entry->dsblksiz);
          return OK;
        }
        opcode_dataspace_drop_owner(csound, NULL, dataspace, 1);
        continue;
      }
      int32_t requestDeinit = !sameEntry ||
        opcode_dataspace_was_initialized(dataspace);
      if(requestDeinit)
        ATOMIC_SET(opcode_dataspace_header(dataspace)->pending_deinit, 1);
      opcode_dataspace_drop_owner(csound, NULL, dataspace, requestDeinit);
    }
    else opcode_acquire_readers_leave();
    dataspace = opcode_take_spare(csound, obj, entry);
    if(dataspace == NULL)
      dataspace = opcode_dataspace_new(csound, entry, call);
    if(dataspace == NULL)
      return csound->InitError(csound,
                               Str("could not allocate opcode object\n"));
    opcode_dataspace_set_creator_context(csound, dataspace, call->insdshead);
    opcode_dataspace_setref_unlocked(dataspace, 1);
    opcode_dataspace_clear_initialized(csound, dataspace);
    opcode_dataspace_hold_setp(csound, dataspace);
    if(entry->useropinfo == NULL &&
       opcode_native_register_creator(csound, dataspace,
                                      call->insdshead) != OK) {
      opcode_dataspace_release_temp(csound, NULL, dataspace, 0);
      return csound->InitError(csound,
                               Str("could not retain opcode object creator\n"));
    }
    if(opcode_create_publish_hook != NULL)
      opcode_create_publish_hook(csound, obj);
    OPDS *empty = NULL;
    if(!OPCODE_ATOMIC_CAS_PTR(obj->dataspace, dataspace, empty)) {
      if(entry->useropinfo == NULL)
        opcode_native_unregister_failed(csound, dataspace);
      opcode_dataspace_release_temp(csound, NULL, dataspace, 0);
      continue;
    }
    OPCODE_ATOMIC_STORE_PTR(obj->outargp, NULL);
    OPCODE_ATOMIC_STORE_PTR(obj->inargp, NULL);
    ATOMIC_SET(obj->udo_flag, entry->useropinfo == NULL ? 0 : 1);
    ATOMIC_SET_SIZE(obj->size, entry->dsblksiz);
    return OK;
  }
}

int32_t create_opcode_simple(CSOUND *csound, AOP *p) {
  OPCODEREF *ref = (OPCODEREF *) p->a;
  if(ref->entries != NULL && ref->entries->count > 0) {
    OPCODEOBJ *obj = (OPCODEOBJ *) p->r;
    OENTRY *entry;
    if (overload_arg_is_string(p->b)) {
      entry = find_overload_by_signature(csound, ref,
                                         ((STRINGDAT *) p->b)->data);
      if (entry == NULL)
        return NOTOK;
    }
    else if (overload_arg_is_index(p->b)) {
      entry = find_overload_by_index(csound, ref,
                                     (int32_t) (*p->b >= 0 ? *p->b : 0));
      if (entry == NULL)
        return NOTOK;
    }
    else return csound->InitError(csound,
               Str("overload must be an integer index or a type string\n"));
    return opcode_create_one(csound, obj, entry, &(p->h));
  }
  return csound->InitError(csound, Str("invalid opcode reference\n"));
}

/**
 *  create OpcodeObj array from OpcodeDef
 *
 *  opc:Opcode[] create ref:OpcodeDef, n:i,[,overload:i|S]
 */
int32_t create_opcode_array(CSOUND *csound, OPARRAY *p) {
  OPCODEREF *ref = p->ref;
  if(ref->entries != NULL && ref->entries->count > 0) {
    int n, i;
    OPCODEOBJ *obj;
    OENTRY *entry;
    if (overload_arg_is_string(p->ovl)) {
      entry = find_overload_by_signature(csound, ref,
                                         ((STRINGDAT *) p->ovl)->data);
      if (entry == NULL)
        return NOTOK;
    }
    else if (overload_arg_is_index(p->ovl)) {
      entry = find_overload_by_index(csound, ref,
                                     (int32_t) (*p->ovl >= 0 ? *p->ovl : 0));
      if (entry == NULL)
        return NOTOK;
    }
    else return csound->InitError(csound,
               Str("overload must be an integer index or a type string\n"));
    n  = *p->n;
    if (UNLIKELY(tabinit(csound, p->r, n, p->h.insdshead) != OK))
      return csound_array_init_resize_error(csound);
    for(i = 0; i < n; i++) {
      obj = opcode_array_obj(p->r, i);
      if(opcode_create_one(csound, obj, entry, &(p->h)) != OK)
        return NOTOK;
    }
    return OK;
  }
  return csound->InitError(csound, Str("invalid opcode reference\n"));
}

/**
 *  Delete opcode obj dataspace (refcounted)
 *
 *  delete obj:Opcode
 */
int32_t opcode_delete(CSOUND *csound, AOP *p) {
  opcode_dataspace_release(csound, (OPCODEOBJ *) p->r, 1);
  return OK;
}

/**
 * print info on opcode (name, types)
 *
 * opcodeinfo opc:Opcode
 */
int32_t opcode_object_info(CSOUND *csound, OPINFO *p) {
  OPCODEOBJ *obj = (OPCODEOBJ *) p->ref;
  OPCODE_SNAPSHOT snap;
  if(opcode_dataspace_acquire_read(csound, obj, &snap, 0, 0) == OK) {
    OENTRY *ep = snap.dataspace->optext->t.oentry;
    csound->Message(csound, Str("%s %s\tout-types: %s\tin-types: %s \n"),
                    ep->opname, snap.udo_flag ? "(UDO)" : "",
                    LOAD_LINK(ep->outypes), LOAD_LINK(ep->intypes));
    opcode_dataspace_release_read(csound, snap.dataspace);
  }
  return OK;
}


/* Opcodes declared with "*" outputs keep one argument slot even when a call
   has no outputs, so the object and its inputs then start at args[1]. */
static cs_float **oprun_args(OPRUN *p) {
  return p->OUTOCOUNT == 0 ? p->args + 1 : p->args;
}

static int32_t opcode_object_invoke_init(CSOUND *csound, OPRUN *call,
                                         OPDS *dataspace) {
  /* Dataspace retains the creator's context. Init belongs to its caller. */
  return opcode_dataspace_invoke(csound, call->h.insdshead, dataspace,
                                 dataspace->init, OPCODE_INIT);
}

/**
 * this opcode connects all args to opcode obj and
 * optionally runs init function
 *
 * outargs  init  opc:Opcode, inargs
 */
int32_t opcode_object_init(CSOUND *csound, OPRUN *p) {
  cs_float **pargs = oprun_args(p);
  OPCODEOBJ *obj = (OPCODEOBJ *) pargs[p->OUTOCOUNT];
  OPCODE_SNAPSHOT snap;
  int32_t result, acquireStatus;
  acquireStatus = opcode_dataspace_acquire_init(csound, obj, &snap);
  if(acquireStatus != OK)
    return opcode_dataspace_acquire_error(
      csound, &p->h, acquireStatus, 1,
      Str("opcode object not initialised\n"));
  if(opcode_dataspace_ended(snap.dataspace, snap.udo_flag)) {
    result = csound->InitError(csound,
                               Str("opcode object UDO instance has ended\n"));
    goto done;
  }
  if(context_check(csound, snap.dataspace, p->h.insdshead) != OK) {
    result = csound->InitError(csound, Str("incompatible context, "
                              "cannot initialise opcode obj for %s\n"),
                              snap.dataspace->optext->t.oentry->opname);
    goto done;
  }
  set_line_num_and_loc(snap.dataspace, p);
  if(setup_args(csound, obj, &(p->h), pargs, NULL, p->OUTOCOUNT,
                p->INOCOUNT - 1, &snap) == OK) {
    OPCODE_SETP_SLOT *stale;
    long rebindEpoch;
    ATOMIC_SET(opcode_dataspace_header(snap.dataspace)->deinit_done, 0);
    ATOMIC_SET(opcode_dataspace_header(snap.dataspace)->needs_rebind, 1);
    rebindEpoch = ATOMIC_GET(opcode_dataspace_header(snap.dataspace)->callback_epoch);
    if(p->h.perf == NULL)
      opcode_dataspace_hold_setp(csound, snap.dataspace);
    opcode_dataspace_restore_setp(snap.dataspace, snap.inargp);
    if(snap.dataspace->init != NULL) {
      result = opcode_object_invoke_init(csound, p, snap.dataspace);
      stale = opcode_dataspace_take_stale_slots(snap.dataspace);
      opcode_dataspace_finish_rebind(csound, snap.dataspace, stale,
                                     rebindEpoch, 1, result == OK);
      if(result == OK &&
         opcode_dataspace_mark_initialized(csound, snap.dataspace,
                                           p->h.insdshead) != OK)
        result = csound->InitError(csound,
                     Str("could not retain opcode object binding\n"));
      goto done;
    }
    if(opcode_dataspace_mark_initialized(csound, snap.dataspace,
                                        p->h.insdshead) != OK) {
      result = csound->InitError(csound,
                     Str("could not retain opcode object binding\n"));
      goto done;
    }
    stale = opcode_dataspace_take_stale_slots(snap.dataspace);
    opcode_dataspace_finish_rebind(csound, snap.dataspace, stale,
                                   rebindEpoch, 1, 1);
    result = OK;
    goto done;
  }
  result = csound->InitError(csound, Str("mismatching arguments\n"
                           "for opcode obj %s\t"
                           "outypes: %s\tintypes: %s\n"),
                           snap.dataspace->optext->t.oentry->opname,
                           LOAD_LINK(snap.dataspace->optext->t.oentry->outypes),
                           LOAD_LINK(snap.dataspace->optext->t.oentry->intypes));
done:
  opcode_dataspace_release_init(csound, &snap);
  return result;
}

/**
 * this opcode runs a perf pass on an OpcodeObj
 *
 * outargs perf opc:Opcode, inargs
 */
int32_t opcode_object_perf(CSOUND *csound, OPRUN *p) {
  cs_float **pargs = oprun_args(p);
  OPCODEOBJ *obj = (OPCODEOBJ *) pargs[p->OUTOCOUNT];
  OPCODE_SNAPSHOT snap;
  OPCODE_SETP_SLOT *stale = NULL;
  long rebindEpoch = 0;
  int32_t rebindStarted = 0, rebound = 0;
  int32_t initOnlyNoop;
  int32_t result, acquireStatus;
  acquireStatus = opcode_dataspace_acquire_run(csound, obj, &snap);
  if(acquireStatus != OK)
    return opcode_dataspace_acquire_error(
      csound, &p->h, acquireStatus, 0,
      Str("opcode object not initialised\n"));
  initOnlyNoop = opcode_dataspace_init_only_noop(
    csound, snap.dataspace, snap.udo_flag, p->h.insdshead);
  if(opcode_dataspace_ended(snap.dataspace, snap.udo_flag) && !initOnlyNoop) {
    result = csound->PerfError(csound, &(p->h),
                               Str("opcode object UDO instance has ended\n"));
    goto done;
  }
  if(context_check(csound, snap.dataspace, p->h.insdshead) != OK) {
    result = csound->PerfError(csound, &(p->h), Str("incompatible context, "
                               "cannot perform opcode obj for %s\n"),
                               snap.dataspace->optext->t.oentry->opname);
    goto done;
  }
  if(initOnlyNoop) {
    result = OK;
    goto done;
  }
  set_line_num_and_loc(snap.dataspace, p);
  if(check_consistency(&snap, p->h.insdshead, pargs,
                       p->OUTOCOUNT, p->INOCOUNT - 1) != OK) {
    OPCODE_ARGPLAN plan;
    if(setup_args_plan(csound, obj, &(p->h), pargs, NULL, p->OUTOCOUNT,
                       p->INOCOUNT - 1, &snap, &plan) != OK) {
      result = csound->PerfError(csound, &(p->h), Str("mismatching arguments\n"
                           "for opcode obj %s\t"
                           "outypes: %s\tintypes: %s\n"),
                           snap.dataspace->optext->t.oentry->opname,
                           LOAD_LINK(snap.dataspace->optext->t.oentry->outypes),
                           LOAD_LINK(snap.dataspace->optext->t.oentry->intypes));
      goto done;
    }
    ATOMIC_SET(opcode_dataspace_header(snap.dataspace)->needs_rebind, 1);
    rebindEpoch = ATOMIC_GET(opcode_dataspace_header(snap.dataspace)->callback_epoch);
    rebindStarted = 1;
    if(snap.udo_flag)
      user_opcode_rebind_constants((UOPCODE *) snap.dataspace,
                                   pargs + p->OUTOCOUNT + 1, p->INOCOUNT - 1);
    setup_args_commit(csound, obj, &(p->h), p->OUTOCOUNT,
                      p->INOCOUNT - 1, &snap, &plan);
    // setp overrides must be in the slots before the UDO body is rewired
    opcode_dataspace_restore_setp(snap.dataspace, snap.inargp);
    if(snap.udo_flag &&
       user_opcode_rebind_args(csound, (UOPCODE *) snap.dataspace) != OK) {
      result = csound->PerfError(csound, &(p->h),
                                 Str("could not rebind arguments "
                                     "for opcode obj %s\n"),
                                  snap.dataspace->optext->t.oentry->opname);
      goto done;
    }
    rebound = 1;
  }
  result = snap.dataspace->perf != NULL
    ? opcode_dataspace_invoke(csound, snap.dataspace->insdshead,
                              snap.dataspace, snap.dataspace->perf,
                              OPCODE_PERF) : OK;
done:
  if(rebindStarted) {
    stale = opcode_dataspace_take_stale_slots(snap.dataspace);
    opcode_dataspace_finish_rebind(csound, snap.dataspace, stale,
                                   rebindEpoch, 1, rebound);
  }
  opcode_dataspace_release_run(csound, &snap);
  return result;
}

/* How many opcode objects op runs, if it is a run or perf call of them. */
int32_t opcode_run_count(OPDS *op)
{
  if (op->perf == (SUBR) opcode_run_perf ||
      op->perf == (SUBR) opcode_object_perf)
    return 1;
  if (op->perf == (SUBR) opcode_array_perf) {
    OPRUN *p = (OPRUN *) op;
    const ARRAYDAT *objects = (const ARRAYDAT *) oprun_args(p)[p->OUTOCOUNT];
    return objects->dimensions > 0 ? objects->sizes[0] : 0;
  }
  if (op->perf == (SUBR) create_run_perf) {
    const ARRAYDAT *objects = &((const OPRUNCREATE *) op)->objects;
    return objects->dimensions > 0 && objects->sizes != NULL
             ? objects->sizes[0] : 0;
  }
  return 0;
}

/* Pin the dataspace of the i-th opcode object until the caller finishes. */
OPDS *opcode_run_dataspace_acquire(CSOUND *csound, OPDS *op, int32_t i)
{
  OPRUN *p = (OPRUN *) op;
  cs_float **pargs = oprun_args(p);
  OPCODEOBJ *obj;
  OPCODE_SNAPSHOT snap;
  if(op->perf == (SUBR) opcode_array_perf) {
    ARRAYDAT *objects = (ARRAYDAT *) pargs[p->OUTOCOUNT];
    if(objects == NULL || objects->dimensions <= 0 ||
       objects->sizes == NULL || objects->data == NULL ||
       i < 0 || i >= objects->sizes[0]) return NULL;
    obj = opcode_array_obj(objects, i);
  }
  else if(op->perf == (SUBR) create_run_perf) {
    ARRAYDAT *objects = &((OPRUNCREATE *) op)->objects;
    if(objects->dimensions <= 0 ||
       objects->sizes == NULL || objects->data == NULL ||
       i < 0 || i >= objects->sizes[0]) return NULL;
    obj = opcode_array_obj(objects, i);
  }
  else
    obj = (OPCODEOBJ *) pargs[p->OUTOCOUNT];
  if(opcode_dataspace_acquire_read(csound, obj, &snap, 0, 0) != OK) return NULL;
  return snap.dataspace;
}

void opcode_run_dataspace_release(CSOUND *csound, OPDS *dataspace) {
  opcode_dataspace_release_read(csound, dataspace);
}

/**
 * perf-time function for run opcode,
 * no checks required
 */
int32_t opcode_run_perf(CSOUND *csound, OPRUN *p) {
  cs_float **pargs = oprun_args(p);
  OPCODEOBJ *obj = (OPCODEOBJ *) pargs[p->OUTOCOUNT];
  OPCODE_SNAPSHOT snap;
  OPCODE_SETP_SLOT *stale = NULL;
  long rebindEpoch = 0;
  int32_t rebindStarted = 0, rebound = 0;
  int32_t initOnlyNoop;
  int32_t result, acquireStatus;
  acquireStatus = opcode_dataspace_acquire_run(csound, obj, &snap);
  if(acquireStatus != OK)
    return opcode_dataspace_acquire_error(
      csound, &p->h, acquireStatus, 0,
      Str("opcode object not initialised\n"));
  if(UNLIKELY(snap.dataspace->optext == NULL ||
              snap.dataspace->optext->t.outlist == NULL)) {
    result = csound->PerfError(csound, &(p->h),
                               Str("opcode object not initialised\n"));
    goto done;
  }
  initOnlyNoop = opcode_dataspace_init_only_noop(
    csound, snap.dataspace, snap.udo_flag, p->h.insdshead);
  if(opcode_dataspace_ended(snap.dataspace, snap.udo_flag) && !initOnlyNoop) {
    result = csound->PerfError(csound, &(p->h),
                               Str("opcode object UDO instance has ended\n"));
    goto done;
  }
  if(context_check(csound, snap.dataspace, p->h.insdshead) != OK) {
    result = csound->PerfError(csound, &(p->h), Str("incompatible context, "
                               "cannot perform opcode obj for %s\n"),
                               snap.dataspace->optext->t.oentry->opname);
    goto done;
  }
  if(initOnlyNoop) {
    result = OK;
    goto done;
  }
  set_line_num_and_loc(snap.dataspace, p);
  if(check_consistency(&snap, p->h.insdshead, pargs,
                       p->OUTOCOUNT, p->INOCOUNT - 1) != OK) {
    OPCODE_ARGPLAN plan;
    if(setup_args_plan(csound, obj, &(p->h), pargs, NULL, p->OUTOCOUNT,
                       p->INOCOUNT - 1, &snap, &plan) != OK) {
      result = csound->PerfError(csound, &(p->h), Str("mismatching arguments\n"
                           "for opcode obj %s\t"
                           "outypes: %s\tintypes: %s\n"),
                           snap.dataspace->optext->t.oentry->opname,
                           LOAD_LINK(snap.dataspace->optext->t.oentry->outypes),
                           LOAD_LINK(snap.dataspace->optext->t.oentry->intypes));
      goto done;
    }
    ATOMIC_SET(opcode_dataspace_header(snap.dataspace)->needs_rebind, 1);
    rebindEpoch = ATOMIC_GET(opcode_dataspace_header(snap.dataspace)->callback_epoch);
    rebindStarted = 1;
    if(snap.udo_flag)
      user_opcode_rebind_constants((UOPCODE *) snap.dataspace,
                                   pargs + p->OUTOCOUNT + 1, p->INOCOUNT - 1);
    setup_args_commit(csound, obj, &(p->h), p->OUTOCOUNT,
                      p->INOCOUNT - 1, &snap, &plan);
    opcode_dataspace_restore_setp(snap.dataspace, snap.inargp);
    if(snap.udo_flag &&
       user_opcode_rebind_args(csound, (UOPCODE *) snap.dataspace) != OK) {
      result = csound->PerfError(csound, &(p->h),
                                  Str("could not rebind arguments "
                                      "for opcode obj %s\n"),
                                   snap.dataspace->optext->t.oentry->opname);
      goto done;
    }
    rebound = 1;
  }
  result = snap.dataspace->perf != NULL
    ? opcode_dataspace_invoke(csound, snap.dataspace->insdshead,
                              snap.dataspace, snap.dataspace->perf,
                              OPCODE_PERF) : OK;
done:
  if(rebindStarted) {
    stale = opcode_dataspace_take_stale_slots(snap.dataspace);
    opcode_dataspace_finish_rebind(csound, snap.dataspace, stale,
                                   rebindEpoch, 1, rebound);
  }
  opcode_dataspace_release_run(csound, &snap);
  return result;
}

/**
 *  Delete opcode obj array dataspace
 *
 *  delete obj:Opcode[]
 */
int32_t opcode_delete_array(CSOUND *csound, AOP *p) {
  ARRAYDAT  *array = (ARRAYDAT *) p->r;
  int32_t   n = array->sizes[0], i;
  cs_float *r = p->r;
  for(i = 0; i < n; i++) {
    p->r = (cs_float *) opcode_array_obj(array, i);
    opcode_delete(csound, p);
  }
  p->r = r;
  return OK;
}

// check whether argument n of the opcode is declared as an array
static int32_t isTypeArray_dataspace(OPDS *dataspace, int32_t n,
                                     int32_t isInput) {
  TEXT *t = &(dataspace->optext->t);
  OENTRY *ep = t->oentry;
  const char *types = isInput ? LOAD_LINK(ep->intypes) : LOAD_LINK(ep->outypes);
  int32_t i = 0;
  while (*types) {
    int32_t array = 0;
    if (*types == '[') {
      // internal form: "[k]", "[[k]", "[:Name;]"
      array = 1;
      while (*types == '[') types++;
      if (*types == ':')
        while (*types && *types != ';') types++;
      if (*types) types++;
      if (*types == ']') types++;
    } else {
      // external form: "k", "k[]", ":Name;", ":Name;[][]"
      if (*types == ':')
        while (*types && *types != ';') types++;
      if (*types) types++;
      while (types[0] == '[' && types[1] == ']') {
        array = 1;
        types += 2;
      }
    }
    if (i == n) return array;
    i++;
  }
  return 0;
}

/* Whether run gives each object one element of array argument a, rather
   than passing the whole array to the opcode. */
static int32_t oprun_splits_arg(OPRUN *p, cs_float **pargs, OPDS *dataspace,
                                int32_t a) {
  int32_t no = (int32_t) p->OUTOCOUNT;
  if (a == no || csoundGetTypeForArg(pargs[a]) != &CS_VAR_TYPE_ARRAY)
    return 0;
  return a < no ? !isTypeArray_dataspace(dataspace, a, 0)
                : !isTypeArray_dataspace(dataspace, a - no - 1, 1);
}

/* Point the slot table at storage for every split array argument. Slots
   share one block so that re-initialisation reuses it; nesting AUXCH
   blocks inside p->mem would unlink them when AuxAlloc clears it. */
static void oprun_alloc_slots(CSOUND *csound, OPRUN *p, cs_float **pargs,
                              const int32_t *split, int32_t n, int32_t argn) {
  CS_VAR_MEM **slot;
  size_t total = 0;
  char *base;
  int32_t a, i;

  /* the last row holds the arguments that oprun_note_args compares */
  csound->AuxAlloc(csound, sizeof(CS_VAR_MEM *) * (n + 1) * argn, &p->mem);
  slot = (CS_VAR_MEM **) p->mem.auxp;
  for (a = 0; a < argn; a++)
    if (split[a])
      total += n * (size_t) CS_FLOAT_ALIGN(CS_VAR_TYPE_OFFSET +
                       ((ARRAYDAT *) pargs[a])->arrayMemberSize);
  if (total == 0)
    return;
  csound->AuxAlloc(csound, total, &p->slots);
  base = (char *) p->slots.auxp;
  for (a = 0; a < argn; a++) {
    size_t size;
    if (!split[a])
      continue;
    size = (size_t) CS_FLOAT_ALIGN(CS_VAR_TYPE_OFFSET +
                                   ((ARRAYDAT *) pargs[a])->arrayMemberSize);
    for (i = 0; i < n; i++) {
      slot[i + a * n] = (CS_VAR_MEM *) base;
      base += size;
    }
  }
}

/**
 *  Init function for run on Opcode array
 *  sets up dataspace and optionally runs init function
 *
 */
int32_t opcode_array_init(CSOUND *csound, OPRUN *p) {
  cs_float **pargs = oprun_args(p);
  int32_t i, j, n = 0, m;
  cs_float *args[VARGMAX] = {0};
  const CS_TYPE *types[VARGMAX] = {0};
  int32_t split[VARGMAX] = {0};
  ARRAYDAT  *array, *objects;
  OPCODEOBJ *obj;
  CS_VAR_MEM *argmem = NULL;
  CS_VAR_MEM **slot;
  OPCODE_SNAPSHOT first, other;
  OPCODEOBJ *firstObj;
  int32_t prepassError = OK;
  int32_t ndx, argn, acquireStatus;
  objects = (ARRAYDAT *) pargs[p->OUTOCOUNT];
  n = objects->sizes[0];
  argn = p->INOCOUNT + p->OUTOCOUNT;
  if (n == 0)
    return OK;
  firstObj = opcode_array_obj(objects, 0);
  acquireStatus = opcode_dataspace_acquire_init(csound, firstObj, &first);
  if(acquireStatus != OK)
    return opcode_dataspace_acquire_error(
      csound, &p->h, acquireStatus, 1,
      Str("opcode object not initialised\n"));
  if(opcode_dataspace_ended(first.dataspace, first.udo_flag)) {
    prepassError = csound->InitError(csound,
                                    Str("opcode object UDO instance has ended\n"));
    opcode_dataspace_release_init(csound, &first);
    goto array_prepass_done;
  }
  for(j = 0; j < argn; j++)
    split[j] = oprun_splits_arg(p, pargs, first.dataspace, j);
  /* The array may hold this same native object again. Check each holder
     after releasing the last one's exclusive scope. */
  opcode_dataspace_release_init(csound, &first);
  // slots are laid out from objects[0], so every object must split the
  // same array arguments
  for(i = 1; i < n; i++) {
    obj = opcode_array_obj(objects, i);
    acquireStatus = opcode_dataspace_acquire_init(csound, obj, &other);
    if(acquireStatus != OK) {
      prepassError = opcode_dataspace_acquire_error(
        csound, &p->h, acquireStatus, 1,
        Str("opcode object not initialised\n"));
      goto array_prepass_done;
    }
    if(opcode_dataspace_ended(other.dataspace, other.udo_flag)) {
      prepassError = csound->InitError(csound,
                                      Str("opcode object UDO instance has ended\n"));
    }
    else for(j = 0; j < argn; j++)
      if(oprun_splits_arg(p, pargs, other.dataspace, j) != split[j]) {
        prepassError = csound->InitError(csound,
                   Str("opcode object %d has a different signature from "
                       "object 0\n"), i);
        break;
      }
    opcode_dataspace_release_init(csound, &other);
    if(prepassError != OK) goto array_prepass_done;
  }
  // check that array args split across obj[] are 1-dim and large enough
  for(i = 0; i < argn; i++)
    if(split[i]) {
      array = (ARRAYDAT *) pargs[i];
      if(array->dimensions > 1) {
        prepassError = csound->InitError(csound,
                                        Str("only 1-dim arrays are allowed\n"));
        goto array_prepass_done;
      }
      if (array->dimensions == 0 || n > array->sizes[0]) {
        if (UNLIKELY(tabinit(csound, array, n, p->h.insdshead) != OK)) {
          prepassError = csound_array_init_resize_error(csound);
          goto array_prepass_done;
        }
      }
  }
  oprun_alloc_slots(csound, p, pargs, split, n, argn);
array_prepass_done:
  if(prepassError != OK) return prepassError;
  slot = (CS_VAR_MEM **) p->mem.auxp;
  for(i = 0; i < n; i++) {
    size_t size;
    OPCODE_SNAPSHOT snap;
    int32_t initError = OK;
    obj = opcode_array_obj(objects, i);
    acquireStatus = opcode_dataspace_acquire_init(csound, obj, &snap);
    if(acquireStatus != OK)
      return opcode_dataspace_acquire_error(
        csound, &p->h, acquireStatus, 1,
        Str("opcode object not initialised\n"));
    if(opcode_dataspace_ended(snap.dataspace, snap.udo_flag)) {
      initError = csound->InitError(csound,
                                   Str("opcode object UDO instance has ended\n"));
      goto array_init_done;
    }
    set_line_num_and_loc(snap.dataspace, p);
    if(context_check(csound, snap.dataspace, p->h.insdshead) != OK) {
      initError = csound->InitError(csound, Str("incompatible context, "
                                   "cannot initialise opcode obj for %s\n"),
                                   snap.dataspace->optext->t.oentry->opname);
      goto array_init_done;
    }
    for(j = 0; j < argn; j++)
      if(oprun_splits_arg(p, pargs, snap.dataspace, j) != split[j]) {
        initError = csound->InitError(csound,
                   Str("opcode object %d has a different signature from "
                       "object 0\n"), i);
        goto array_init_done;
      }
    for(j = 0; j < (int32_t) p->OUTOCOUNT; j++) {
      // if passed an array, check that the outype is not
      // an array first and deal with it 
      if((types[j] = csoundGetTypeForArg(pargs[j]))
          == &CS_VAR_TYPE_ARRAY &&
         !isTypeArray_dataspace(snap.dataspace,j, 0)) {
        /* Scalarize fixed-layout array elements into per-object arguments.
           Managed elements cannot be transferred safely as raw bytes. */
        array = (ARRAYDAT *)pargs[j];
        if (UNLIKELY(csound_array_has_managed_elements(array))) {
          initError = csound->InitError(
            csound,
            Str("Opcode[] run does not support managed array output elements\n"));
          goto array_init_done;
        }
        size = array->arrayMemberSize;
        ndx = i + j*n;
        argmem = slot[ndx];
        types[j] = array->arrayType;
        argmem->varType = types[j];
        args[j] = &argmem->value;
      } else // single var
         args[j] = pargs[j];
    }
    for(j = 0; j < (int32_t) p->INOCOUNT - 1; j++) {
      // skip the obj argument
      m = j + p->OUTOCOUNT + 1;
      // if passed an array, check that the intype is not
      // an array first and deal with it  
      if((types[m] = csoundGetTypeForArg(pargs[m]))
         == &CS_VAR_TYPE_ARRAY &&
         !isTypeArray_dataspace(snap.dataspace,j, 1)) {
        char *data;
        array = (ARRAYDAT *)pargs[m];
        if (UNLIKELY(csound_array_has_managed_elements(array))) {
          initError = csound->InitError(
            csound,
            Str("Opcode[] run does not support managed array input elements\n"));
          goto array_init_done;
        }
        ndx = i + n*m;
        size = array->arrayMemberSize;
        argmem = slot[ndx];
        data = (char *)array->data;
        types[m] = array->arrayType;
        argmem->varType = types[m];
        args[m] = &argmem->value;
        // copy array args data in - but not k or a vars
        if(types[m] != &CS_VAR_TYPE_K &&
           types[m] != &CS_VAR_TYPE_A)
          memcpy(&argmem->value, data+i*size, size);
      } else // single var
        args[m] = pargs[m];
     }
   
    // call setup_args with array flag checked, passing assigned args
    if(setup_args(csound, obj, &(p->h), args, types,
                   p->OUTOCOUNT, p->INOCOUNT - 1, &snap) == OK) {
      OPCODE_SETP_SLOT *stale;
      long rebindEpoch;
      ATOMIC_SET(opcode_dataspace_header(snap.dataspace)->deinit_done, 0);
      ATOMIC_SET(opcode_dataspace_header(snap.dataspace)->needs_rebind, 1);
      rebindEpoch = ATOMIC_GET(opcode_dataspace_header(snap.dataspace)->callback_epoch);
      opcode_dataspace_restore_setp(snap.dataspace, snap.inargp);
      if(snap.dataspace->init != NULL) {
        int32_t initResult = opcode_object_invoke_init(csound, p, snap.dataspace);
        stale = opcode_dataspace_take_stale_slots(snap.dataspace);
        opcode_dataspace_finish_rebind(csound, snap.dataspace, stale,
                                       rebindEpoch, 1, initResult == OK);
        if(initResult == OK &&
           opcode_dataspace_mark_initialized(csound, snap.dataspace,
                                             p->h.insdshead) != OK)
          initError = csound->InitError(csound,
                     Str("could not retain opcode object binding\n"));
        // copy array args data out
        for(j = 0; j < GetOutputArgCnt(&p->h); j++) {
           if(csoundGetTypeForArg(pargs[j]) == &CS_VAR_TYPE_ARRAY) {
            array = (ARRAYDAT *)  pargs[j]; // each inarg is an array
            size = array->arrayMemberSize;
            ndx = i + j*n;
            char *data = (char *) array->data; // copy loc pointer to args
            argmem = slot[ndx];
            // unallocated: the opcode takes this array whole
            if (argmem == NULL) continue;
            // copy array args data out - but not k or a vars
           if(array->arrayType != &CS_VAR_TYPE_K &&
             array->arrayType != &CS_VAR_TYPE_A) 
             memcpy(data+i*size, &argmem->value, size); 
             }
        }
      }
      else {
        stale = opcode_dataspace_take_stale_slots(snap.dataspace);
        opcode_dataspace_finish_rebind(csound, snap.dataspace, stale,
                                       rebindEpoch, 1, 1);
      }
    } else initError = csound->InitError(csound, Str("mismatching arguments\n"
                                    "for opcode obj %s\t"
                                    "outypes: %s\tintypes: %s\n"),
                                    snap.dataspace->optext->t.oentry->opname,
                                    LOAD_LINK(snap.dataspace->optext->t.oentry->outypes),
                                    LOAD_LINK(snap.dataspace->optext->t.oentry->intypes));
array_init_done:
    opcode_dataspace_release_init(csound, &snap);
    if(initError != OK) return initError;
  }
  return OK;
}

/* Copy one array element: most are a single number. */
static inline void oprun_copy(void *dest, const void *src, size_t size) {
  if(size == sizeof(cs_float)) *(cs_float *) dest = *(const cs_float *) src;
  else memcpy(dest, src, size);
}

static inline char *oprun_element(const ARRAYDAT *array, int32_t i) {
  return (char *) array->data + (size_t) i * array->arrayMemberSize;
}

/* Whether a split array argument still has an element i of its first type. */
static inline int32_t oprun_has_element(const ARRAYDAT *array,
                                        const CS_VAR_MEM *argmem, int32_t i) {
  return array->dimensions > 0 && array->sizes != NULL &&
    array->sizes[0] > i && array->data != NULL &&
    array->arrayMemberSize > 0 && argmem->varType == array->arrayType;
}

/* Change the serial if the arguments are not those of the last call. The
   caller's variables stay where they are, but a UDO that takes its inputs by
   reference has its body pointed at others when it is given others. That
   happens before the body runs, so never during a call. */
static void oprun_note_args(OPRUN *p, cs_float **pargs, cs_float **last,
                            int32_t argn) {
  if(memcmp(last, pargs, (size_t) argn * sizeof(*last)) == 0) return;
  memcpy(last, pargs, (size_t) argn * sizeof(*last));
  p->serial++;
}

/** Run each array element with this caller's current arguments. */
static int32_t opcode_array_run(CSOUND *csound, OPRUN *p,
                                OPCODE_CALLBACK_SCOPE *scope) {
  cs_float **pargs = oprun_args(p);
  int32_t no = (int32_t) p->OUTOCOUNT;
  int32_t ni = (int32_t) p->INOCOUNT - 1;
  int32_t argn = no + (int32_t) p->INOCOUNT;
  ARRAYDAT *objects = (ARRAYDAT *) pargs[no];
  CS_VAR_MEM **slot = (CS_VAR_MEM **) p->mem.auxp;
  int32_t n = objects->sizes[0];
  int32_t count = slot != NULL ?
    (int32_t) (p->mem.size / (argn * sizeof(*slot))) - 1 : 0;
  int32_t i, j;
  /* Whether each argument is split, for objects with this signature. Reading
     it again for each one costs more than running a small opcode. */
  const char *intypes = NULL, *outypes = NULL;
  char splits[VARGMAX];
  /* For the objects of one opcode: the split ones to copy, the i-rate ones,
     which are copied only at init, and whether those had elements for all. */
  const OENTRY *partsOf = NULL;
  uint16_t parts[VARGMAX], fixed[VARGMAX];
  int32_t nparts = 0, nfixed = 0, fixedFit = 0;

  /* Init made slots for count objects. A later create can change that count. */
  if(UNLIKELY(n > count))
    for(j = 0; j < argn; j++)
      if(j != no && csoundGetTypeForArg(pargs[j]) == &CS_VAR_TYPE_ARRAY)
        return csound->PerfError(csound, &(p->h),
                                 Str("opcode object array resized since init\n"));

  if(slot != NULL)
    oprun_note_args(p, pargs, (cs_float **) (slot + count*argn), argn);

  for(i = 0; i < n; i++) {
    OPCODEOBJ *obj = opcode_array_obj(objects, i);
    OPCODE_SNAPSHOT snap;
    OPCODE_SETP_SLOT *stale = NULL;
    /* Only the first argn are set: clearing all of them for each element
       costs more than running a small opcode. */
    cs_float *args[VARGMAX];
    const CS_TYPE *types[VARGMAX];
    long rebindEpoch = 0;
    int32_t rebindStarted = 0, rebound = 0;
    int32_t initOnlyNoop;
    int32_t result = OK;

    int32_t acquireStatus =
      opcode_dataspace_acquire_snapshot(csound, obj, &snap, 1, scope);
    if(acquireStatus != OK) {
      /* The error can turn off a note, which must not wait for this call. */
      opcode_native_list_leave(csound, scope);
      return opcode_dataspace_acquire_error(
        csound, &p->h, acquireStatus, 0,
        Str("opcode object not initialised\n"));
    }
    if(opcode_dataspace_is_bound(snap.dataspace, p, i)) {
      const OENTRY *entry = opcode_dataspace_header(snap.dataspace)->bound_entry;
      if(entry != partsOf) {
        partsOf = entry;
        nparts = nfixed = 0;
        fixedFit = 1;
        for(j = 0; j < argn; j++) {
          const ARRAYDAT *array = (const ARRAYDAT *) pargs[j];
          if(!oprun_splits_arg(p, pargs, snap.dataspace, j)) continue;
          if(array->arrayType != &CS_VAR_TYPE_I)
            parts[nparts++] = (uint16_t) j;
          else {
            fixed[nfixed++] = (uint16_t) j;
            if(!oprun_has_element(array, slot[n - 1 + j*count], n - 1))
              fixedFit = 0;
          }
        }
      }
      /* The object before this one, a UDO for instance, may have shortened
         an array since then */
      for(j = 0; j < nfixed; j++) {
        const int32_t *sizes = ((const ARRAYDAT *) pargs[fixed[j]])->sizes;
        if(UNLIKELY(sizes == NULL || sizes[0] < n)) fixedFit = 0;
      }
      for(j = 0; j < nparts; j++) {
        ARRAYDAT *array = (ARRAYDAT *) pargs[parts[j]];
        CS_VAR_MEM *argmem = slot[i + parts[j]*count];
        if(UNLIKELY(!oprun_has_element(array, argmem, i))) break;
        if(parts[j] > no)
          oprun_copy(&argmem->value, oprun_element(array, i),
                     (size_t) array->arrayMemberSize);
      }
      if(LIKELY(j == nparts && fixedFit)) {
        if(snap.dataspace->perf != NULL)
          result = opcode_dataspace_invoke(csound, snap.dataspace->insdshead,
                                           snap.dataspace,
                                           snap.dataspace->perf, OPCODE_PERF);
        opcode_array_run_release(csound, &snap);
        if(UNLIKELY(result != OK)) return result;
        for(j = 0; j < nparts && parts[j] < no; j++) {
          ARRAYDAT *array = (ARRAYDAT *) pargs[parts[j]];
          oprun_copy(oprun_element(array, i),
                     &slot[i + parts[j]*count]->value,
                     (size_t) array->arrayMemberSize);
        }
        continue;
      }
      /* the full check below reports what is wrong */
    }
    if(UNLIKELY(snap.outargp == NULL || snap.inargp == NULL ||
                snap.dataspace->optext == NULL ||
                snap.dataspace->optext->t.outlist == NULL)) {
      result = csound->PerfError(csound, &(p->h),
                                 Str("opcode object not initialised\n"));
      goto array_perf_done;
    }
    initOnlyNoop = opcode_dataspace_init_only_noop(
      csound, snap.dataspace, snap.udo_flag, p->h.insdshead);
    if(opcode_dataspace_ended(snap.dataspace, snap.udo_flag) && !initOnlyNoop) {
      result = csound->PerfError(csound, &(p->h),
                                 Str("opcode object UDO instance has ended\n"));
      goto array_perf_done;
    }
    if(context_check(csound, snap.dataspace, p->h.insdshead) != OK) {
      result = csound->PerfError(csound, &(p->h),
                                 Str("incompatible context, cannot perform "
                                     "opcode obj for %s\n"),
                                 snap.dataspace->optext->t.oentry->opname);
      goto array_perf_done;
    }

    const OENTRY *entry = snap.dataspace->optext->t.oentry;
    const char *in = LOAD_LINK(entry->intypes), *out = LOAD_LINK(entry->outypes);
    if(i == 0 || in != intypes || out != outypes) {
      intypes = in;
      outypes = out;
      for(j = 0; j < argn; j++)
        splits[j] = (char) oprun_splits_arg(p, pargs, snap.dataspace, j);
    }
    args[no] = pargs[no];
    types[no] = NULL;
    for(j = 0; j < argn; j++) {
      CS_VAR_MEM *argmem = i < count && j != no ? slot[i + j*count] : NULL;
      ARRAYDAT *array;

      if(j == no) continue;
      types[j] = csoundGetTypeForArg(pargs[j]);
      if(UNLIKELY((argmem != NULL) != splits[j])) {
        result = csound->PerfError(csound, &(p->h),
                     Str("opcode object array signature changed since init\n"));
        goto array_perf_done;
      }
      if(!splits[j]) {
        args[j] = pargs[j];
        continue;
      }
      array = (ARRAYDAT *) pargs[j];
      if(UNLIKELY(!oprun_has_element(array, argmem, i))) {
        result = csound->PerfError(csound, &(p->h),
                        Str("opcode object array argument resized since init\n"));
        goto array_perf_done;
      }
      types[j] = array->arrayType;
      args[j] = &argmem->value;
      if(j > no && types[j] != &CS_VAR_TYPE_I)
        oprun_copy(&argmem->value, oprun_element(array, i),
                   (size_t) array->arrayMemberSize);
    }

    if(initOnlyNoop) goto array_perf_done;
    set_line_num_and_loc(snap.dataspace, p);
    if(check_consistency(&snap, p->h.insdshead, args, no, ni) != OK) {
      OPCODE_ARGPLAN plan;
      /* setup_args_plan can look past the last argument, and must find NULL */
      memset(args + argn, 0, (size_t) (VARGMAX - argn) * sizeof(*args));
      memset(types + argn, 0, (size_t) (VARGMAX - argn) * sizeof(*types));
      if(setup_args_plan(csound, obj, &p->h, args, types, no, ni, &snap, &plan) != OK) {
        result = csound->PerfError(csound, &(p->h),
                          Str("mismatching arguments for opcode obj %s\n"),
                          snap.dataspace->optext->t.oentry->opname);
        goto array_perf_done;
      }
      ATOMIC_SET(opcode_dataspace_header(snap.dataspace)->needs_rebind, 1);
      rebindEpoch = ATOMIC_GET(
        opcode_dataspace_header(snap.dataspace)->callback_epoch);
      rebindStarted = 1;
      if(snap.udo_flag)
        user_opcode_rebind_constants((UOPCODE *) snap.dataspace,
                                     args + no + 1, ni);
      setup_args_commit(csound, obj, &p->h, no, ni, &snap, &plan);
      opcode_dataspace_restore_setp(snap.dataspace, snap.inargp);
      if(snap.udo_flag &&
         user_opcode_rebind_args(csound, (UOPCODE *) snap.dataspace) != OK) {
        result = csound->PerfError(csound, &(p->h),
                          Str("could not rebind arguments for opcode obj %s\n"),
                          snap.dataspace->optext->t.oentry->opname);
        goto array_perf_done;
      }
      rebound = 1;
    }
    if(slot != NULL) opcode_dataspace_set_bound(snap.dataspace, p, i);
    result = snap.dataspace->perf != NULL
      ? opcode_dataspace_invoke(csound, snap.dataspace->insdshead,
                                snap.dataspace, snap.dataspace->perf,
                                OPCODE_PERF) : OK;

array_perf_done:
    if(rebindStarted) {
      stale = opcode_dataspace_take_stale_slots(snap.dataspace);
      opcode_dataspace_finish_rebind(csound, snap.dataspace, stale,
                                     rebindEpoch, 1, rebound);
    }
    opcode_array_run_release(csound, &snap);
    if(result != OK) return result;

    for(j = 0; j < no; j++) {
      CS_VAR_MEM *argmem;
      ARRAYDAT *array;
      if(csoundGetTypeForArg(pargs[j]) != &CS_VAR_TYPE_ARRAY) continue;
      argmem = slot[i + j*count];
      if(argmem == NULL) continue;
      array = (ARRAYDAT *) pargs[j];
      if(array->arrayType == &CS_VAR_TYPE_I) continue;
      oprun_copy(oprun_element(array, i), &argmem->value,
                 (size_t) array->arrayMemberSize);
    }
  }
  return OK;
}

int32_t opcode_array_perf(CSOUND *csound, OPRUN *p) {
  int32_t result;
  OPCODE_CALLBACK_SCOPE *scope = opcode_array_run_begin(csound);
  if(UNLIKELY(scope == NULL))
    return csound->PerfError(csound, &(p->h),
                             Str("opcode object not initialised\n"));
  result = opcode_array_run(csound, p, scope);
  opcode_array_run_end();
  return result;
}

/* Element type of one run argument. Arrays are split across instances, so a
   k[] or a[] argument contributes "k" or "a" to the per-instance signature.
   Constants, p-fields and reserved symbols all behave as i-rate values, so
   they contribute "i" to keep inferred signatures readable ("kiii->k" rather
   than "kccc->k"). This matches the resolver, where an i input accepts c, p
   or r and a k or x input accepts i. Named types are written in the internal
   ":Name;" form used by OENTRY signatures; names already carrying that
   wrapper are left unchanged. */
static const char *opruncreate_arg_type_name(const void *arg,
                                             int32_t *wrapped) {
  const CS_TYPE *type;
  const char *name;
  if (arg == NULL)
    return NULL;
  type = csoundGetTypeForArg(arg);
  if (type == &CS_VAR_TYPE_ARRAY) {
    const ARRAYDAT *array = (const ARRAYDAT *) arg;
    type = array->arrayType;
  }
  if (type == &CS_VAR_TYPE_C || type == &CS_VAR_TYPE_P ||
      type == &CS_VAR_TYPE_R)
    name = CS_VAR_TYPE_I.varTypeName;
  else
    name = type != NULL ? type->varTypeName : NULL;
  if (name == NULL)
    return NULL;
  *wrapped = strlen(name) > 1 &&
             !(name[0] == ':' && name[strlen(name) - 1] == ';');
  return name;
}

/* Build the type-list text for one side of the inferred signature. */
static char *opruncreate_type_list(CSOUND *csound, cs_float **args,
                                   int32_t start, int32_t count) {
  size_t length = 1;
  char *result, *dest;
  int32_t i;
  for (i = 0; i < count; i++) {
    int32_t wrapped = 0;
    const char *name = opruncreate_arg_type_name(args[start + i], &wrapped);
    if (name == NULL)
      return NULL;
    length += strlen(name) + (wrapped ? 2 : 0);
  }
  result = csound->Malloc(csound, length);
  if (result == NULL)
    return NULL;
  dest = result;
  for (i = 0; i < count; i++) {
    int32_t wrapped = 0;
    const char *name = opruncreate_arg_type_name(args[start + i], &wrapped);
    size_t len = strlen(name);
    if (wrapped)
      *dest++ = ':';
    memcpy(dest, name, len);
    dest += len;
    if (wrapped)
      *dest++ = ';';
  }
  *dest = '\0';
  return result;
}

/* Array arguments are split across the instances, so each needs at least
   one element per instance; only the first n elements are consumed.
   Undeclared output arrays may be left at length zero and are allocated
   by the array-run init. */
static int32_t opruncreate_check_arrays(CSOUND *csound, cs_float **pargs,
                                        int32_t no, int32_t ni, int32_t n) {
  int32_t i;
  for (i = 0; i < no; i++) {
    if (csoundGetTypeForArg(pargs[i]) == &CS_VAR_TYPE_ARRAY) {
      const ARRAYDAT *array = (const ARRAYDAT *) pargs[i];
      int32_t length = array->dimensions > 0 && array->sizes != NULL
                         ? array->sizes[0] : 0;
      if (length > 0 && length < n)
        return csound->InitError(csound,
          Str("run output array argument %d has length %d, need at least %d\n"),
          i + 1, length, n);
    }
  }
  for (i = 0; i < ni - 2; i++) {
    cs_float *arg = pargs[no + 2 + i];
    if (csoundGetTypeForArg(arg) == &CS_VAR_TYPE_ARRAY) {
      const ARRAYDAT *array = (const ARRAYDAT *) arg;
      int32_t length = array->dimensions > 0 && array->sizes != NULL
                         ? array->sizes[0] : 0;
      if (length < n)
        return csound->InitError(csound,
          Str("run input array argument %d has length %d, need at least %d\n"),
          i + 1, length, n);
    }
  }
  return OK;
}

/* Lay out the scratch Opcode[] run call. The first two run inputs (the
   OpcodeDef and the instance count) become the internal objects array. */
static void opruncreate_fill(OPRUNCREATE *p) {
  cs_float **pargs = oprun_args((OPRUN *) p);
  int32_t no = (int32_t) p->OUTOCOUNT;
  int32_t ni = (int32_t) p->INOCOUNT;
  int32_t base = no == 0 ? 1 : 0;
  int32_t j;
  if (no == 0)
    p->run.args[0] = NULL;
  else
    for (j = 0; j < no; j++)
      p->run.args[j] = pargs[j];
  p->run.args[base + no] = (cs_float *) &p->objects;
  for (j = 0; j < ni - 2; j++)
    p->run.args[base + no + 1 + j] = pargs[no + 2 + j];
  p->run.h.optext->t.outArgCount = (uint32_t) no;
  p->run.h.optext->t.inArgCount = (uint32_t) (ni - 1);
}

/**
 *  Init function for run on an OpcodeDef
 *
 *  outargs run ref:OpcodeDef, n:i, inargs
 */
int32_t create_run_init(CSOUND *csound, OPRUNCREATE *p) {
  cs_float **pargs = oprun_args((OPRUN *) p);
  int32_t no = (int32_t) p->OUTOCOUNT;
  int32_t ni = (int32_t) p->INOCOUNT;
  OPCODEREF *ref;
  cs_float *countArg;
  char *intypes, *outypes, *signature;
  OENTRY *entry;
  int32_t i, n;
  size_t siglen;

  if (UNLIKELY(ni < 2))
    return csound->InitError(csound,
                             Str("run needs an OpcodeDef and a count\n"));
  ref = (OPCODEREF *) pargs[no];
  countArg = pargs[no + 1];
  if (UNLIKELY(ref == NULL || ref->entries == NULL ||
               ref->entries->count <= 0))
    return csound->InitError(csound, Str("invalid opcode reference\n"));
  if (UNLIKELY(countArg == NULL))
    return csound->InitError(csound, Str("invalid opcode count\n"));
  n = (int32_t) (*countArg >= 0 ? *countArg : 0);

  intypes = opruncreate_type_list(csound, pargs, no + 2, ni - 2);
  outypes = opruncreate_type_list(csound, pargs, 0, no);
  if (UNLIKELY(intypes == NULL || outypes == NULL)) {
    if (intypes != NULL) csound->Free(csound, intypes);
    if (outypes != NULL) csound->Free(csound, outypes);
    return csound->InitError(csound,
                             Str("run could not infer the opcode signature\n"));
  }
  siglen = strlen(intypes) + strlen(outypes) + 3;
  signature = csound->Malloc(csound, siglen);
  snprintf(signature, siglen, "%s->%s", intypes, outypes);
  entry = find_overload_by_signature(csound, ref, signature);
  csound->Free(csound, signature);
  csound->Free(csound, intypes);
  csound->Free(csound, outypes);
  if (entry == NULL)
    return NOTOK;
  if (opruncreate_check_arrays(csound, pargs, no, ni, n) != OK)
    return NOTOK;

  /* Reinitialisation replaces the instances rather than reusing stale ones. */
  csound_free_array_storage(csound, &p->objects);
  memset(&p->objects, 0, sizeof(ARRAYDAT));
  p->objects.arrayType = &CS_VAR_TYPE_OPCODEOBJ;
  if (UNLIKELY(tabinit(csound, &p->objects, n, p->h.insdshead) != OK))
    return csound_array_init_resize_error(csound);
  for (i = 0; i < n; i++) {
    OPCODEOBJ *obj = opcode_array_obj(&p->objects, i);
    if (UNLIKELY(opcode_create_one(csound, obj, entry, &p->h) != OK)) {
      csound_free_array_storage(csound, &p->objects);
      memset(&p->objects, 0, sizeof(ARRAYDAT));
      return NOTOK;
    }
  }

  /* Scratch inner run reuses the Opcode[] helpers. Its header is a copy of
     the outer op: insdshead/nxtp are never traversed through it, and its
     optext keeps the outer `run` OENTRY (only per-object oentry selects the
     overload). Only the arg counts are synthetic, refreshed in
     opruncreate_fill; mem/slots live in the aux chain like a regular run. */
  p->run.h = p->h;
  p->layout = *p->h.optext;
  p->layout.t.outArgCount = (uint32_t) no;
  p->layout.t.inArgCount = (uint32_t) (ni - 1);
  p->run.h.optext = &p->layout;
  opruncreate_fill(p);
  if (UNLIKELY(opcode_array_init(csound, &p->run) != OK)) {
    csound_free_array_storage(csound, &p->objects);
    memset(&p->objects, 0, sizeof(ARRAYDAT));
    return NOTOK;
  }
  return OK;
}

/**
 *  Perf function for run on an OpcodeDef
 */
int32_t create_run_perf(CSOUND *csound, OPRUNCREATE *p) {
  opruncreate_fill(p);
  return opcode_array_perf(csound, &p->run);
}

/**
 *  Release the instances created by run on an OpcodeDef
 */
int32_t create_run_deinit(CSOUND *csound, OPRUNCREATE *p) {
  csound_free_array_storage(csound, &p->objects);
  memset(&p->objects, 0, sizeof(ARRAYDAT));
  return OK;
}


int32_t copy_opcode_obj(CSOUND *csound, ASSIGN *p) {
  OPCODEOBJ *dst = (OPCODEOBJ *) p->r;
  OPCODEOBJ *src = (OPCODEOBJ *) p->a;
  OPCODE_COPY_STATUS status;
  if(dst == NULL || src == NULL) return OK;
  status = opcode_copy_value_checked(csound, dst, src, p->h.insdshead);
  if(status == OPCODE_COPY_ENDED) {
    if(opcode_execution_phase(csound) == OPCODE_INIT)
      return csound->InitError(csound,
                               Str("opcode object UDO instance has ended\n"));
    return csound->PerfError(csound, &(p->h),
                             Str("opcode object UDO instance has ended\n"));
  }
  if(status == OPCODE_COPY_CONTEXT) {
    if(opcode_execution_phase(csound) == OPCODE_INIT)
      return csound->InitError(csound, Str("could not copy opcode object: "
                                           "incompatible context\n"));
    return csound->PerfError(csound, &(p->h),
                             Str("could not copy opcode object: "
                                 "incompatible context\n"));
  }
  if(status == OPCODE_COPY_BUSY) {
    if(opcode_execution_phase(csound) == OPCODE_INIT)
      return csound->InitError(csound,
                               Str("opcode object changed during copy\n"));
    return csound->PerfError(csound, &(p->h),
                             Str("opcode object changed during copy\n"));
  }
  if(status == OPCODE_COPY_READONLY) {
    csound->Warning(csound, Str("opcode instance var is read-only:"
                                " copy value bypassed\n"));
  }
  return OK;
}

int32_t set_opcode_param(CSOUND *csound, AOP *p) {
  OPCODEOBJ *obj = (OPCODEOBJ *) p->r;
  cs_float index = *p->a;
  uint32_t ndx;
  cs_float *arg  = p->b;
  cs_float *previousArg = NULL;
  uint32_t slots;
  OPCODE_SNAPSHOT snap;
  OPCODE_SETP_SLOT *replacedSlot = NULL, *stale = NULL;
  long rebindEpoch = 0;
  int32_t published = 0;
  int32_t result, acquireStatus;
  // Defensive: object not initialised yet (e.g., wrong overload picked or missing 'create')
  if (UNLIKELY(obj == NULL || obj->dataspace == NULL)) {
    return csound->PerfError(csound, &(p->h), Str("opcode object not initialised (setp)\n"));
  }
  // a negative index selects the first input; a NaN is none, and no
  // opcode has VARGMAX inputs: refused before it is converted, as a
  // larger index might not convert
  if(index < 0) index = 0;
  if(UNLIKELY(index != index || index >= VARGMAX))
    return csound->PerfError(csound, &(p->h), Str("argument index out of range\n"));
  if(opcode_dataspace_is_running(
       (OPDS *) OPCODE_ATOMIC_LOAD_PTR(obj->dataspace)))
    return csound->PerfError(csound, &(p->h),
                             Str("cannot set an opcode object from its own run\n"));
  acquireStatus = opcode_dataspace_acquire_init(csound, obj, &snap);
  if(acquireStatus != OK)
    return opcode_dataspace_acquire_error(
      csound, &p->h, acquireStatus, 0,
      Str("opcode object not initialised (setp)\n"));
  if(opcode_dataspace_is_running(snap.dataspace)) {
    result = csound->PerfError(csound, &(p->h),
                               Str("cannot set an opcode object from its own run\n"));
    goto done;
  }
  if(opcode_dataspace_ended(snap.dataspace, snap.udo_flag)) {
    result = csound->PerfError(csound, &(p->h),
                               Str("opcode object UDO instance has ended\n"));
    goto done;
  }
  if(context_check(csound, snap.dataspace, p->h.insdshead) != OK) {
    result = csound->PerfError(csound, &(p->h),
                               Str("incompatible context for opcode %s \n"),
                               snap.dataspace->optext->t.oentry->opname);
    goto done;
  }
  ndx = (uint32_t) index;
  slots = input_slots(LOAD_LINK(snap.dataspace->optext->t.oentry->intypes),
                      snap.dataspace->optext->t.inArgCount);
  if(opcode_setp_type_has_fsig(csoundGetTypeForArg(arg), arg)) {
    result = csound->PerfError(csound, &(p->h),
      Str("setp cannot copy arrays or structs containing f-signals\n"));
    goto done;
  }
  if(csoundGetTypeForArg(arg) == &CS_VAR_TYPE_F &&
     !opcode_setp_fsig_frame_valid((const PVSDAT *) arg,
       opcode_dataspace_header(snap.dataspace)->creator_ksmps)) {
    result = csound->PerfError(csound, &(p->h),
      Str("setp cannot copy an uninitialised or invalid f-signal frame\n"));
    goto done;
  }
  if(snap.inargp != NULL && ndx < slots) previousArg = snap.inargp[ndx];
  if(check_and_set_arg(csound, &snap, ndx, arg) != 0) {
    result = csound->PerfError(csound, &(p->h), Str("could not set arg %u \n"), ndx);
    goto done;
  }
  if(opcode_dataspace_record_setp(csound, snap.dataspace, ndx, arg,
                                  p->h.insdshead, &replacedSlot) != OK) {
    if(previousArg != NULL && snap.inargp != NULL && ndx < slots)
      snap.inargp[ndx] = previousArg;
    opcode_dataspace_restore_setp(snap.dataspace, snap.inargp);
    result = csound->PerfError(csound, &(p->h), Str("could not set arg %u \n"), ndx);
    goto done;
  }
  published = 1;
  ATOMIC_SET(opcode_dataspace_header(snap.dataspace)->needs_rebind, 1);
  opcode_dataspace_hold_setp_slot(opcode_dataspace_header(snap.dataspace),
                                   replacedSlot);
  rebindEpoch = ATOMIC_GET(opcode_dataspace_header(snap.dataspace)->callback_epoch);
  opcode_dataspace_restore_setp(snap.dataspace, snap.inargp);
  if(snap.udo_flag &&
     user_opcode_rebind_args(csound, (UOPCODE *) snap.dataspace) != OK) {
    result = csound->PerfError(csound, &(p->h),
                               Str("could not rebind arguments "
                                   "for opcode obj %s\n"),
                               snap.dataspace->optext->t.oentry->opname);
    goto done;
  }
  result = OK;
done:
  if(published) {
    stale = opcode_dataspace_take_stale_slots(snap.dataspace);
    opcode_dataspace_finish_rebind(csound, snap.dataspace, stale,
                                   rebindEpoch, 1, result == OK);
  }
  opcode_dataspace_release_run(csound, &snap);
  return result;
}

static int32_t copy_opcode_output(CSOUND *csound, AOP *p,
                                  int32_t initializing) {
  OPCODEOBJ *obj = (OPCODEOBJ *) p->a;
  OPCODE_SNAPSHOT snap;
  OPDS *dataspace;
  cs_float index = *p->b;
  uint32_t ndx;
  cs_float **outargs;
  const CS_TYPE *destinationType;
  const CS_TYPE *sourceType;
  int32_t result, acquireStatus;

  acquireStatus = opcode_dataspace_acquire_read(csound, obj, &snap, 1, 1);
  if (UNLIKELY(acquireStatus != OK))
    return opcode_dataspace_acquire_error(
      csound, &p->h, acquireStatus, initializing,
      Str("object not initialised\n"));
  dataspace = snap.dataspace;
  outargs = snap.outargp;
  if (UNLIKELY(outargs == NULL)) {
    /* A perf-only Opcode object binds its argument pointers on the first
       performance call. Defer getp validation until that call has run. */
    OENTRY *entry = dataspace->optext != NULL
      ? dataspace->optext->t.oentry : NULL;
    if (initializing && entry != NULL && entry->init == NULL &&
        entry_perf(entry) != NULL) {
      result = OK;
      goto done;
    }
    result = initializing
      ? csound->InitError(csound, Str("object not initialised\n"))
      : csound->PerfError(csound, &p->h,
                          Str("object not initialised\n"));
    goto done;
  }
  if (UNLIKELY(opcode_dataspace_ended(dataspace, snap.udo_flag))) {
    result = initializing
      ? csound->InitError(csound,
                          Str("opcode object UDO instance has ended\n"))
      : csound->PerfError(csound, &p->h,
                          Str("opcode object UDO instance has ended\n"));
    goto done;
  }
  if(UNLIKELY(!opcode_dataspace_binding_matches(dataspace,
                                                 p->h.insdshead))) {
    result = initializing
      ? csound->InitError(csound,
                          Str("opcode object is bound to another note\n"))
      : csound->PerfError(csound, &p->h,
                          Str("opcode object is bound to another note\n"));
    goto done;
  }
  if (UNLIKELY(context_check(csound, dataspace, p->h.insdshead) != OK)) {
    result = initializing
      ? csound->InitError(csound, Str("incompatible context for opcode %s\n"),
                          dataspace->optext->t.oentry->opname)
      : csound->PerfError(csound, &p->h,
                          Str("incompatible context for opcode %s\n"),
                          dataspace->optext->t.oentry->opname);
    goto done;
  }
  // a negative index selects the first output, as the manual says; a NaN
  // is none, and a larger index is refused before it is converted
  if (index < 0) index = 0;
  if (UNLIKELY(index != index ||
               index >= dataspace->optext->t.outArgCount)) {
    result = initializing
      ? csound->InitError(csound, Str("argument index out of range\n"))
      : csound->PerfError(csound, &p->h, Str("argument index out of range\n"));
    goto done;
  }
  ndx = (uint32_t) index;

  destinationType = csoundGetTypeForArg(p->r);
  sourceType = csoundGetTypeForArg(outargs[ndx]);
  // a p-field holds an i, as an output written into one is
  if (sourceType == &CS_VAR_TYPE_P) sourceType = &CS_VAR_TYPE_I;
  if (destinationType == &CS_VAR_TYPE_P) destinationType = &CS_VAR_TYPE_I;
  if (UNLIKELY(sourceType == NULL || destinationType == NULL)) {
    result = initializing
      ? csound->InitError(csound, Str("could not resolve getp argument types\n"))
      : csound->PerfError(csound, &p->h,
                          Str("could not resolve getp argument types\n"));
    goto done;
  }
  if (UNLIKELY(sourceType != destinationType)) {
    result = initializing
      ? csound->InitError(csound, Str("mismatching argument types: need %s, got %s\n"),
                          sourceType->varTypeName,
                          destinationType->varTypeName)
      : csound->PerfError(csound, &p->h,
                          Str("mismatching argument types: need %s, got %s\n"),
                          sourceType->varTypeName,
                          destinationType->varTypeName);
    goto done;
  }

  if (destinationType == &CS_VAR_TYPE_ARRAY) {
    ARRAYDAT *destination = (ARRAYDAT *)p->r;
    ARRAYDAT *source = (ARRAYDAT *)outargs[ndx];
    if (UNLIKELY(csound_array_has_managed_elements(source))) {
      result = initializing
        ? csound->InitError(
            csound, Str("getp does not support managed array outputs\n"))
        : csound->PerfError(
            csound, &p->h,
            Str("getp does not support managed array outputs\n"));
      goto done;
    }
    result = csound_array_copy_independent(
      csound, destination, source, p->h.insdshead,
      initializing ? CSOUND_ARRAY_COPY_ALLOW_ALLOCATION
                   : CSOUND_ARRAY_COPY_NO_ALLOCATION);
    if (UNLIKELY(result != OK)) {
      result = initializing
        ? csound->InitError(csound,
                            Str("could not prepare getp array output\n"))
        : csound->PerfError(
            csound, &p->h,
            Str("getp array output changed capacity during performance\n"));
      goto done;
    }
    result = OK;
    goto done;
  }
  if (UNLIKELY(destinationType->userDefinedType ||
               destinationType->freeVariableMemory != NULL ||
               destinationType->copyValue == NULL)) {
    result = initializing
      ? csound->InitError(csound,
                          Str("getp does not support managed outputs\n"))
      : csound->PerfError(csound, &p->h,
                          Str("getp does not support managed outputs\n"));
    goto done;
  }
  destinationType->copyValue(csound, destinationType, p->r,
                             outargs[ndx], p->h.insdshead);
  result = OK;
done:
  opcode_dataspace_release_read(csound, snap.dataspace);
  return result;
}

int32_t get_opcode_output_init(CSOUND *csound, AOP *p) {
  return copy_opcode_output(csound, p, 1);
}

int32_t get_opcode_output(CSOUND *csound, AOP *p) {
  return copy_opcode_output(csound, p, 0);
}
