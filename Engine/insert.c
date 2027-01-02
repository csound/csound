/*
  insert.c:

  Copyright (C) 1991, 1997, 1999, 2002, 2005, 2013, 2024
  Barry Vercoe, Istvan Varga, John ffitch,
  Gabriel Maldonado, matt ingalls,
  Victor Lazzarini, Steven Yi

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

#include "csoundCore.h" /*  INSERT.C */
#include "engine_clock.h"
#include "rendered_note.h"
#include "csound_message_callbacks.h"
#include "oload.h"
#include "udo.h"
#include "aops.h"       /* for cond's */
#include "midiops.h"
#include "namedins.h"
#include "pstream.h"
#include "interlocks.h"
#include "csound_type_system.h"
#include "csound_standard_types.h"
#include "csound_orc_semantics.h"
#include "csound_orc_compile.h"
#include "opcode.h"
#ifdef USE_JIT
#include "jit.h"
#endif
#include <inttypes.h>
#include <stddef.h>

static void show_allocs(CSOUND *);
static void deact(CSOUND *, INSDS *);
typedef enum {
  TURNOFF_CLAIM,
  TURNOFF_FORCE_DEACTIVATE,
  TURNOFF_PENDING_RELEASE,
  TURNOFF_PENDING_ALREADY_RELEASING
} TURNOFF_MODE;
static int32_t xturnoff_internal(CSOUND *, INSDS *, TURNOFF_MODE);
static void xturnoff_now_internal(CSOUND *, INSDS *, int32_t);
static void free_unlinked_instance(CSOUND *, INSDS *);
static int32_t link_note_end_locked(CSOUND *, INSDS *);
static void unlink_note_end_locked(CSOUND *, INSDS *);
static int32_t instance_is_reclaimable_locked(const CSOUND *, const INSDS *);
static void expire_notes(CSOUND *, cs_double end, int32_t beats);
/* A held note that is being rendered. The init thread waits for that to end
   before it continues the note for another event. */
typedef struct {
  INSDS *volatile note;
  volatile uint64_t allocation_order;
} PAUSED_NOTE;
#define NOTE_IS_RENDERED INT32_MIN

static int32_t insert_note(CSOUND *csound, int32_t insno, EVTBLK *newevtp,
                           int32_t order, PAUSED_NOTE *paused);
static int32_t insert_midi(CSOUND *csound, int32_t insno, MCHNBLK *chn,
                           MEVENT *mep);
static int32_t insert(CSOUND *csound, int32_t insno, EVTBLK *newevtp);
static INSDS *instantiate(CSOUND *csound, INSTRTXT *tp, int32_t insno,
                          int32_t link);

/* An instrument normally needs only a few entries, one per opcode family.
   Keep this list private so its representation can change without another
   INSDS layout change. Payloads have the same alignment as csound->Calloc. */
typedef struct instance_variable {
    struct instance_variable *next;
    void *data;
    size_t capacity;
    int32_t active;
    char name[];
} INSTANCE_VARIABLE;

/**
 * Create zero-filled storage local to owner, normally h.insdshead at init.
 * Names are copied and must be nonempty. Use a fixed, family-specific name.
 * Returns CSOUND_SUCCESS, CSOUND_ERROR for an invalid owner/name/size or an
 * existing name, or CSOUND_MEMORY if allocation fails. The owner must belong
 * to this CSOUND. Size limits match CreateGlobalVariable.
 *
 * Entries survive ties and reinit and remain available through opcode deinit.
 * The engine discards them after deactivation when no callback holds the
 * instance, or before reuse after the last held callback finishes.
 * It retains their allocations for reuse until it frees the INSDS. Nested
 * UDOs and subinstruments have separate storage, with no parent lookup.
 *
 * Create may allocate. Query searches only this instance. Cache the result
 * for performance. Neither call locks. Callers must serialize access to the
 * same owner, including any access through cached pointers during reinit.
 * Opcodes must release resources held inside an entry in their deinit code.
 */
int32_t csoundCreateInstanceVariable(CSOUND *csound, INSDS *owner,
                                     const char *name, size_t nbytes)
{
    INSTANCE_VARIABLE *entry;
    size_t nameBytes;
    void *data;

    if (UNLIKELY(csound == NULL || owner == NULL || owner->csound != csound ||
                 name == NULL || name[0] == '\0' || nbytes == 0 ||
                 nbytes >= (size_t) 0x7F000000L))
      return CSOUND_ERROR;

    for (entry = owner->instance_variables; entry != NULL; entry = entry->next) {
      if (strcmp(entry->name, name) != 0)
        continue;
      if (entry->active)
        return CSOUND_ERROR;
      /* A new note can reuse this allocation, but never the previous value. */
      if (entry->capacity < nbytes) {
        data = csound->Calloc(csound, nbytes);
        if (UNLIKELY(data == NULL))
          return CSOUND_MEMORY;
        csound->Free(csound, entry->data);
        entry->data = data;
        entry->capacity = nbytes;
      }
      else
        memset(entry->data, 0, nbytes);
      entry->active = 1;
      return CSOUND_SUCCESS;
    }

    nameBytes = strlen(name) + 1;
    if (UNLIKELY(nameBytes > SIZE_MAX - sizeof(INSTANCE_VARIABLE)))
      return CSOUND_ERROR;
    entry = csound->Calloc(csound, sizeof(INSTANCE_VARIABLE) + nameBytes);
    if (UNLIKELY(entry == NULL))
      return CSOUND_MEMORY;
    entry->data = csound->Calloc(csound, nbytes);
    if (UNLIKELY(entry->data == NULL)) {
      csound->Free(csound, entry);
      return CSOUND_MEMORY;
    }
    memcpy(entry->name, name, nameBytes);
    entry->capacity = nbytes;
    entry->active = 1;
    entry->next = owner->instance_variables;
    owner->instance_variables = entry;
    return CSOUND_SUCCESS;
}

/**
 * Return an instance variable, or NULL for a missing name or invalid owner.
 * The pointer stays valid through the owner's deinit, including across
 * reinit and creation of other entries. Do not free it or use it after the
 * owner deactivates. UGEN storage lasts until its context or factory is
 * deleted, after all its UGENs have been deleted.
 */
void *csoundQueryInstanceVariable(CSOUND *csound, const INSDS *owner,
                                  const char *name)
{
    INSTANCE_VARIABLE *entry;

    if (UNLIKELY(csound == NULL || owner == NULL || owner->csound != csound ||
                 name == NULL || name[0] == '\0'))
      return NULL;
    for (entry = owner->instance_variables; entry != NULL; entry = entry->next)
      if (entry->active && strcmp(entry->name, name) == 0)
        return entry->data;
    return NULL;
}

/* A host and its reinit-capable descendants share this header. A tie may
   grow the payload without invalidating a child skipped by tigoto. */
typedef struct {
  EVTBLK event;
  size_t capacity;
  volatile long refs;
} REINIT_EVENT;

/* The source is valid for this pass only. The first body that needs
   reinit saves it on the host, even if the host has no reinit itself. */
struct init_event_scope {
  const EVTBLK *source;
  struct insds_private *host;
};

typedef struct instance_strings {
  struct instance_strings *next_retired;
  long retired_epoch;
  int32_t count;
  char text[];
} INSTANCE_STRINGS;

/* The allocation, reuse and live lists share the instance lock. Whoever links
   or unlinks an active note takes it as well: a note's opcode can turn off
   another while the init thread, or one of -j's, changes the links beside it.
   Following them needs no lock. A pooled note belongs to at most one of the
   live and reuse lists. Both use nxtinactive so a held-note search can step
   directly to the next voice without loading its private data. nxtact remains
   available to render callbacks after retirement. */
struct insds_private {
  struct jit_template *jit; /* first, for jit_of_instance */
  INSDS **prev_live;  /* link pointing here, including the definition's head */
  uint64_t allocation_order;
  uint64_t activation_order;
  long udo_perf_changes;  /* csound->udoPerfChanges when nxtp was linked */
  int32_t end_linked;    /* in the csound->frstoff chain */
  int32_t ready;         /* renders again once a turnoff leaves it on */
  volatile long over;    /* counts no more, but may still be in the chain */
  int32_t has_reinit;
  REINIT_EVENT *snapshot;
  INSTANCE_STRINGS *current_strings;
  INSTANCE_STRINGS *retired_strings;
  long strings_reclaim_epoch;
  char strings_reclaim_checked;
  INSDS *live_hash_next;
};

static INSTANCE_STRINGS *load_instance_strings(struct insds_private *data)
{
#ifdef MSVC
  return (INSTANCE_STRINGS *) InterlockedCompareExchangePointer(
    (PVOID volatile *) &data->current_strings, NULL, NULL);
#elif defined(HAVE_ATOMIC_BUILTIN) || defined(PARCS)
  return __atomic_load_n(&data->current_strings, __ATOMIC_SEQ_CST);
#else
  return data->current_strings;
#endif
}

static INSTANCE_STRINGS *exchange_instance_strings(struct insds_private *data,
                                                    INSTANCE_STRINGS *next)
{
#ifdef MSVC
  return (INSTANCE_STRINGS *) InterlockedExchangePointer(
    (PVOID volatile *) &data->current_strings, next);
#elif defined(HAVE_ATOMIC_BUILTIN) || defined(PARCS)
  return __atomic_exchange_n(&data->current_strings, next, __ATOMIC_SEQ_CST);
#else
  INSTANCE_STRINGS *old = data->current_strings;
  data->current_strings = next;
  return old;
#endif
}

/* INSDS::strarg keeps a mutable pointer for plugin compatibility. */
/* NOLINTNEXTLINE(readability-non-const-parameter) */
static void set_legacy_string_pointer(INSDS *ip, char *text)
{
#ifdef MSVC
  InterlockedExchangePointer((PVOID volatile *) &ip->strarg, text);
#elif defined(HAVE_ATOMIC_BUILTIN) || defined(PARCS)
  __atomic_store_n(&ip->strarg, text, __ATOMIC_SEQ_CST);
#else
  ip->strarg = text;
#endif
}

static char *load_legacy_string_pointer(const INSDS *ip)
{
#ifdef MSVC
  return (char *) InterlockedCompareExchangePointer(
    (PVOID volatile *) &ip->strarg, NULL, NULL);
#elif defined(HAVE_ATOMIC_BUILTIN) || defined(PARCS)
  return __atomic_load_n(&ip->strarg, __ATOMIC_SEQ_CST);
#else
  return ip->strarg;
#endif
}

static void free_string_list(CSOUND *csound, INSTANCE_STRINGS *strings)
{
  while (strings != NULL) {
    INSTANCE_STRINGS *next = strings->next_retired;
    csound->Free(csound, strings);
    strings = next;
  }
}

/* A control cycle also runs events before rendering and deinit after it.
   A displaced string can go once the next render pass starts. */
static INSTANCE_STRINGS *reclaim_retired_strings_locked(
    CSOUND *csound, INSDS *ip)
{
  struct insds_private *data = ip->private_data;
  long epoch = ATOMIC_GET(csound->performance_epoch);
  /* Init can keep a pointer across nested ties and render passes. Retry
     after it ends, or after the reclaimer leaves, even in the same epoch. */
  if (ATOMIC_GET(ip->init_running) != 0 ||
      ATOMIC_GET(csound->opcode_reclaim_busy) != 0)
    return NULL;
  /* Anything retired after a scan in this epoch must wait for a later
     render pass. Repeated ties need no further list traversal. */
  if (data->strings_reclaim_checked && data->strings_reclaim_epoch == epoch)
    return NULL;
  data->strings_reclaim_epoch = epoch;
  data->strings_reclaim_checked = 1;
  INSTANCE_STRINGS **next = &data->retired_strings;
  INSTANCE_STRINGS *reclaim = NULL;
  while (*next != NULL) {
    INSTANCE_STRINGS *strings = *next;
    long after_render = (long)((unsigned long)strings->retired_epoch + 1UL);
    if (strings->retired_epoch == epoch ||
        ((strings->retired_epoch & 1L) && after_render == epoch))
      next = &strings->next_retired;
    else {
      *next = strings->next_retired;
      strings->next_retired = reclaim;
      reclaim = strings;
    }
  }
  return reclaim;
}

/* A reader keeps one immutable snapshot for its whole opcode call. A tie
   publishes a new snapshot and keeps the old one until the render pass ends. */
int32_t set_instance_strings(CSOUND *csound, INSDS *ip, int32_t count,
                             const char *text, size_t bytes)
{
  struct insds_private *data = ip->private_data;
  INSTANCE_STRINGS *fresh = NULL;
  INSTANCE_STRINGS *old;
  INSTANCE_STRINGS *reclaim;
  if (UNLIKELY(data == NULL || count < 0 || count > UINT16_MAX + 1 ||
               (count == 0 && (text != NULL || bytes != 0)) ||
               (count > 0 && (text == NULL || bytes == 0))))
    return CSOUND_ERROR;
  if (count > 0) {
    if (UNLIKELY(bytes > SIZE_MAX - offsetof(INSTANCE_STRINGS, text)))
      return CSOUND_MEMORY;
    fresh = csound->Malloc(csound, offsetof(INSTANCE_STRINGS, text) + bytes);
    if (UNLIKELY(fresh == NULL))
      return CSOUND_MEMORY;
    fresh->next_retired = NULL;
    fresh->retired_epoch = 0;
    fresh->count = count;
    memcpy(fresh->text, text, bytes);
  }
  async_instance_lock(csound);
  if (fresh == NULL)
    set_legacy_string_pointer(ip, NULL);
  old = exchange_instance_strings(data, fresh);
  if (fresh != NULL)
    set_legacy_string_pointer(ip, fresh->text);
  if (old != NULL) {
    old->retired_epoch = ATOMIC_GET(csound->performance_epoch);
    old->next_retired = data->retired_strings;
    data->retired_strings = old;
  }
  reclaim = reclaim_retired_strings_locked(csound, ip);
  async_instance_unlock(csound);
  free_string_list(csound, reclaim);
  return CSOUND_SUCCESS;
}

char *instance_string_arg(const INSDS *ip, int32_t index)
{
  if (ip == NULL || index < 0)
    return NULL;
  struct insds_private *data = ip->private_data;
  INSTANCE_STRINGS *strings = data == NULL ? NULL : load_instance_strings(data);
  if (strings == NULL) {
    /* Keep the old path for a plugin that supplies its own INSDS strings. */
    char *text = load_legacy_string_pointer(ip);
    if (text == NULL)
      return NULL;
    while (index-- > 0)
      text += strlen(text) + 1;
    return text;
  }
  if (index >= strings->count)
    return NULL;
  char *text = strings->text;
  while (index-- > 0)
    text += strlen(text) + 1;
  return text;
}

static void clear_instance_strings(CSOUND *csound, INSDS *ip)
{
  struct insds_private *data = ip->private_data;
  if (data == NULL)
    return;
  set_legacy_string_pointer(ip, NULL);
  INSTANCE_STRINGS *strings = exchange_instance_strings(data, NULL);
  free_string_list(csound, strings);
  strings = data->retired_strings;
  data->retired_strings = NULL;
  data->strings_reclaim_checked = 0;
  free_string_list(csound, strings);
}

static int32_t copy_instance_strings(CSOUND *csound, INSDS *ip,
                                     const EVTBLK *evt)
{
  if (evt->strarg == NULL)
    return set_instance_strings(csound, ip, 0, NULL, 0);
  int32_t count = evtblk_string_count(evt);
  if (UNLIKELY(count == 0))
    return CSOUND_ERROR;
  for (int32_t i = 0; i < evt->pcnt; i++) {
    if (UNLIKELY(pfield_string_index(evt->p[i + 1]) >= count))
      return CSOUND_ERROR;
  }
  size_t bytes = evtblk_strarg_size(evt);
  return set_instance_strings(csound, ip, count, evt->strarg, bytes);
}

/* A queued child reinit can outlive its host's turnoff. Release the
   snapshot only after the last instance has finished using it. */
static void release_reinit_event(CSOUND *csound, struct insds_private *data)
{
  REINIT_EVENT *saved = data->snapshot;
  if (saved == NULL)
    return;
  data->snapshot = NULL;
  long refs = (PERF_ATOMIC_ADD(saved->refs, -1));
#ifdef MSVC
  refs--;  /* InterlockedExchangeAdd returns the old count. */
#endif
  if (refs != 0)
    return;
  if (saved->event.p != NULL)
    csound->Free(csound, saved->event.p);
  csound->Free(csound, saved);
}

/* pindex and passign need the original fields, including those past pmax.
   Keep the fields and strings in one allocation for the whole note. */
static int32_t save_reinit_event(CSOUND *csound,
                                 const struct init_event_scope *scope)
{
  struct insds_private *data = scope->host;
  const EVTBLK *src = scope->source;
  REINIT_EVENT *saved = data->snapshot;
  if (src == NULL || src->p == NULL) {
    if (saved != NULL && saved->event.p != NULL) {
      csound->Free(csound, saved->event.p);
      memset(&saved->event, 0, sizeof(EVTBLK));
      saved->capacity = 0;
    }
    return OK;
  }
  size_t strings = evtblk_strarg_size(src);
  if (UNLIKELY(src->pcnt < 0 ||
               (size_t)src->pcnt + 1 > (SIZE_MAX - strings) / sizeof(cs_float)))
    return CSOUND_MEMORY;
  size_t fields = ((size_t)src->pcnt + 1) * sizeof(cs_float);
  size_t bytes = fields + strings;
  if (saved == NULL) {
    saved = csound->Calloc(csound, sizeof(REINIT_EVENT));
    if (UNLIKELY(saved == NULL))
      return CSOUND_MEMORY;
    saved->refs = 1;
    data->snapshot = saved;
  }
  EVTBLK *dst = &saved->event;
  cs_float *payload = dst->p;
  if (bytes > saved->capacity) {
    payload = csound->ReAlloc(csound, payload, bytes);
    if (UNLIKELY(payload == NULL))
      return CSOUND_MEMORY;
    saved->capacity = bytes;
  }
  *dst = *src;
  dst->pinstance = NULL;
  dst->p = payload;
  memcpy(dst->p, src->p, fields);
  dst->strarg = strings == 0 ? NULL : (char *)dst->p + fields;
  if (strings != 0)
    memcpy(dst->strarg, src->strarg, strings);
  return OK;
}

/* Run after all callbacks have finished and before reusing the INSDS. Do not
   call during reinit, which can leave other opcodes using their entries. */
void reset_instance_variables(INSDS *owner)
{
    INSTANCE_VARIABLE *entry;
    for (entry = owner->instance_variables; entry != NULL; entry = entry->next)
      entry->active = 0;
}

void free_instance_variables(CSOUND *csound, INSDS *owner)
{
    INSTANCE_VARIABLE *entry = owner->instance_variables;
    if (owner->private_data != NULL)
      release_reinit_event(csound, owner->private_data);
    clear_instance_strings(csound, owner);
    owner->instance_variables = NULL;
    while (entry != NULL) {
      INSTANCE_VARIABLE *next = entry->next;
      csound->Free(csound, entry->data);
      csound->Free(csound, entry);
      entry = next;
    }
}

int32_t instance_has_async_refs(const INSDS *ip)
{
  return ip != NULL && ATOMIC_GET(ip->async_ref_count) != 0;
}

static int32_t instance_has_perf_refs(const CSOUND *csound, const INSDS *ip)
{
  long retired = ATOMIC_GET(ip->retired_epoch);
  long current = ATOMIC_GET(csound->performance_epoch);
  return (retired & 1L) && retired == current;
}

/* Whether a note that is still in the chain has been ended. */
int32_t note_is_over(const INSDS *ip)
{
  return ip->private_data != NULL && ATOMIC_GET(ip->private_data->over);
}

void instance_list_lock(CSOUND *csound)
{
  if (csound->realtime_locks_initialized || csound->parcs_instance_lock)
    csoundSpinLock(&csound->instance_spinlock);
}

void instance_list_unlock(CSOUND *csound)
{
  if (csound->realtime_locks_initialized || csound->parcs_instance_lock)
    csoundSpinUnLock(&csound->instance_spinlock);
}

static uint32_t live_instance_hash(const INSDS *ip, uint32_t cap)
{
  uintptr_t key = (uintptr_t) ip;
  key ^= key >> 16;
  key *= (uintptr_t) 0x9E3779B97F4A7C15ULL;
  key ^= key >> 13;
  return (uint32_t) key & (cap - 1);
}

static int32_t live_instance_needs_grow(const CSOUND *csound)
{
  return csound->live_instances_cap == 0 ||
         csound->live_instances_count + 1 > (csound->live_instances_cap * 3) / 4;
}

static void live_instance_publish_locked(CSOUND *csound, INSDS **table,
                                         uint32_t cap)
{
  INSDS **old = csound->live_instances;
  uint32_t old_cap = csound->live_instances_cap;
  for (uint32_t i = 0; i < old_cap; i++) {
    INSDS *ip = old[i];
    while (ip != NULL) {
      INSDS *next = ip->private_data->live_hash_next;
      uint32_t bucket = live_instance_hash(ip, cap);
      ip->private_data->live_hash_next = table[bucket];
      table[bucket] = ip;
      ip = next;
    }
  }
  if (old != NULL)
    csound->Free(csound, old);
  csound->live_instances = table;
  csound->live_instances_cap = cap;
}

void instance_registry_add(CSOUND *csound, INSDS *ip)
{
  if (UNLIKELY(ip == NULL || ip->private_data == NULL))
    return;
  instance_list_lock(csound);
  int32_t needs_grow = live_instance_needs_grow(csound);
  uint32_t cap = csound->live_instances_cap == 0 ? 64 :
                 csound->live_instances_cap * 2;
  instance_list_unlock(csound);

  INSDS **table = NULL;
  if (needs_grow)
    table = (INSDS **) csound->Calloc(csound, cap * sizeof(INSDS *));

  instance_list_lock(csound);
  if (table != NULL) {
    if (live_instance_needs_grow(csound) &&
        cap > csound->live_instances_cap) {
      live_instance_publish_locked(csound, table, cap);
      table = NULL;
    }
  }
  if (live_instance_needs_grow(csound)) {
    instance_list_unlock(csound);
    if (table != NULL)
      csound->Free(csound, table);
    return;
  }
  uint32_t bucket = live_instance_hash(ip, csound->live_instances_cap);
  ip->private_data->live_hash_next = csound->live_instances[bucket];
  csound->live_instances[bucket] = ip;
  csound->live_instances_count++;
  instance_list_unlock(csound);
  if (table != NULL)
    csound->Free(csound, table);
}

static void instance_registry_remove_locked(CSOUND *csound, INSDS *ip)
{
  if (UNLIKELY(ip == NULL || ip->private_data == NULL ||
               csound->live_instances == NULL))
    return;
  uint32_t bucket = live_instance_hash(ip, csound->live_instances_cap);
  INSDS **slot = &csound->live_instances[bucket];
  while (*slot != NULL) {
    if (*slot == ip) {
      *slot = ip->private_data->live_hash_next;
      ip->private_data->live_hash_next = NULL;
      csound->live_instances_count--;
      break;
    }
    slot = &(*slot)->private_data->live_hash_next;
  }
}

void instance_registry_remove(CSOUND *csound, INSDS *ip)
{
  instance_list_lock(csound);
  instance_registry_remove_locked(csound, ip);
  instance_list_unlock(csound);
}

void instance_registry_free(CSOUND *csound)
{
  instance_list_lock(csound);
  if (csound->pending_output_handles != NULL)
    csound->Free(csound, csound->pending_output_handles);
  csound->pending_output_handles = NULL;
  csound->pending_output_handles_cap = 0;
  csound->pending_output_dests = NULL;
  csound->pending_output_dests_cap = 0;
  if (csound->live_instances != NULL)
    csound->Free(csound, csound->live_instances);
  csound->live_instances = NULL;
  csound->live_instances_cap = 0;
  csound->live_instances_count = 0;
  instance_list_unlock(csound);
}

static int32_t instance_registered_locked(CSOUND *csound, const INSDS *ip)
{
  if (csound->live_instances == NULL)
    return 0;
  uint32_t bucket = live_instance_hash(ip, csound->live_instances_cap);
  INSDS *cur = csound->live_instances[bucket];
  while (cur != NULL && cur != ip)
    cur = cur->private_data->live_hash_next;
  return cur != NULL;
}

static int32_t instance_in_active_chain_locked(CSOUND *csound, const INSDS *ip)
{
  INSDS *cur = LOAD_LINK(csound->actanchor.nxtact);
  while (cur != NULL && cur != ip)
    cur = LOAD_LINK(cur->nxtact);
  return cur != NULL;
}

int32_t instance_handle_state(CSOUND *csound, const INSDS *ip,
                              int32_t *actflg, int32_t *relesing)
{
  if (actflg != NULL)
    *actflg = 0;
  if (relesing != NULL)
    *relesing = 0;
  if (ip == NULL)
    return 0;
  instance_list_lock(csound);
  int32_t live = instance_registered_locked(csound, ip) ||
                 instance_in_active_chain_locked(csound, ip);
  if (live) {
    if (actflg != NULL)
      *actflg = ATOMIC_GET8(ip->actflg);
    if (relesing != NULL)
      *relesing = ATOMIC_GET8(ip->relesing);
  }
  instance_list_unlock(csound);
  return live;
}

INSDS *instance_live_hold(CSOUND *csound, const INSDS *ip)
{
  if (ip == NULL)
    return NULL;
  instance_list_lock(csound);
  int32_t live = instance_registered_locked(csound, ip) ||
                 instance_in_active_chain_locked(csound, ip);
  if (live)
    ATOMIC_INCR(((INSDS *) ip)->async_ref_count);
  instance_list_unlock(csound);
  return live ? (INSDS *) ip : NULL;
}

void instance_live_release(CSOUND *csound, INSDS *ip)
{
  int32_t closeFiles = 0;
  if (ip == NULL)
    return;
  instance_list_lock(csound);
  int32_t refs = ATOMIC_DECR(ip->async_ref_count);
  if (refs == 0 && ip->fdchp != NULL && !ATOMIC_GET8(ip->actflg) &&
      note_is_over(ip) && !instance_has_async_refs(ip) &&
      (ip->private_data == NULL || ip->private_data->prev_live == NULL)) {
    closeFiles = 1;
    ATOMIC_SET(ip->async_ref_count, 1);
  }
  instance_list_unlock(csound);
  if (closeFiles) {
    fdchclose(csound, ip);
    ATOMIC_DECR(ip->async_ref_count);
  }
}

int32_t instance_set_pause_if_live(CSOUND *csound, INSDS *ip,
                                   int32_t paused)
{
  if (ip == NULL)
    return 0;
  instance_list_lock(csound);
  int32_t live = instance_registered_locked(csound, ip) ||
                 instance_in_active_chain_locked(csound, ip);
  if (live)
    ATOMIC_SET8(ip->actflg, paused ? 0 : 1);
  instance_list_unlock(csound);
  return live;
}

int32_t instance_set_param_if_live(CSOUND *csound, const INSDS *ip,
                                   int32_t n, cs_float val)
{
  if (ip == NULL)
    return 0;
  instance_list_lock(csound);
  int32_t live = instance_registered_locked(csound, ip) ||
                 instance_in_active_chain_locked(csound, ip);
  if (live) {
    INSTRTXT *tp = ip->instr;
    if (tp != NULL && n > -1 && n < tp->pmax + 1) {
      CS_VAR_MEM *pfield = ((CS_VAR_MEM *) &ip->p0) + n;
      pfield->value = val;
    }
  }
  instance_list_unlock(csound);
  return live;
}

static uint32_t pointer_hash(const void *p, uint32_t cap)
{
  uintptr_t key = (uintptr_t) p;
  key ^= key >> 16;
  key *= (uintptr_t) 0x9E3779B97F4A7C15ULL;
  key ^= key >> 13;
  return (uint32_t) key & (cap - 1);
}

static void pending_output_index_insert_locked(CSOUND *csound,
                                               INSTANCE_OUTPUT *out)
{
  uint32_t bucket = pointer_hash(out, csound->pending_output_handles_cap);
  out->handle_hash_next = csound->pending_output_handles[bucket];
  csound->pending_output_handles[bucket] = out;
  if (out->dest != NULL) {
    bucket = pointer_hash(out->dest, csound->pending_output_dests_cap);
    out->dest_hash_next = csound->pending_output_dests[bucket];
    csound->pending_output_dests[bucket] = out;
  }
}

static void pending_output_dest_remove_locked(CSOUND *csound,
                                              INSTANCE_OUTPUT *out)
{
  if (out->dest == NULL)
    return;
  uint32_t bucket = pointer_hash(out->dest, csound->pending_output_dests_cap);
  INSTANCE_OUTPUT **slot = &csound->pending_output_dests[bucket];
  while (*slot != NULL) {
    if (*slot == out) {
      *slot = out->dest_hash_next;
      out->dest_hash_next = NULL;
      break;
    }
    slot = &(*slot)->dest_hash_next;
  }
}

static void pending_output_index_remove_locked(CSOUND *csound,
                                               INSTANCE_OUTPUT *out)
{
  uint32_t bucket = pointer_hash(out, csound->pending_output_handles_cap);
  INSTANCE_OUTPUT **slot = &csound->pending_output_handles[bucket];
  while (*slot != NULL) {
    if (*slot == out) {
      *slot = out->handle_hash_next;
      out->handle_hash_next = NULL;
      break;
    }
    slot = &(*slot)->handle_hash_next;
  }
  pending_output_dest_remove_locked(csound, out);
}

static int32_t pending_output_needs_grow(const CSOUND *csound)
{
  return csound->pending_output_handles_cap == 0 ||
         csound->pending_outputs_count + 1 >
           (csound->pending_output_handles_cap * 3) / 4;
}

static void pending_output_publish_locked(CSOUND *csound,
                                          INSTANCE_OUTPUT **tables,
                                          uint32_t cap)
{
  INSTANCE_OUTPUT **handles = tables;
  INSTANCE_OUTPUT **dests = tables + cap;
  for (INSTANCE_OUTPUT *out = csound->pending_outputs; out != NULL;
       out = out->next) {
    out->handle_hash_next = NULL;
    out->dest_hash_next = NULL;
    uint32_t bucket = pointer_hash(out, cap);
    out->handle_hash_next = handles[bucket];
    handles[bucket] = out;
    if (out->dest != NULL) {
      bucket = pointer_hash(out->dest, cap);
      out->dest_hash_next = dests[bucket];
      dests[bucket] = out;
    }
  }
  if (csound->pending_output_handles != NULL)
    csound->Free(csound, csound->pending_output_handles);
  csound->pending_output_handles = handles;
  csound->pending_output_dests = dests;
  csound->pending_output_handles_cap = cap;
  csound->pending_output_dests_cap = cap;
}

static INSTANCE_OUTPUT *instance_output_find_locked(CSOUND *csound, void *handle)
{
  if (csound->pending_output_handles_cap == 0)
    return NULL;
  uint32_t bucket = pointer_hash(handle, csound->pending_output_handles_cap);
  INSTANCE_OUTPUT *out = csound->pending_output_handles[bucket];
  while (out != NULL && (void *) out != handle)
    out = out->handle_hash_next;
  return out;
}

void *instance_output_create(CSOUND *csound, INSDS *parent, INSTANCEREF *dest)
{
  INSTANCE_OUTPUT *out = (INSTANCE_OUTPUT *) csound->Calloc(csound, sizeof(*out));
  if (UNLIKELY(out == NULL))
    return NULL;
  out->parent = parent;
  out->dest = dest;
  ATOMIC_SET(out->pending, 1);
  ATOMIC_SET(out->cancelled, 0);

  instance_list_lock(csound);
  int32_t needs_grow = pending_output_needs_grow(csound);
  uint32_t cap = csound->pending_output_handles_cap == 0 ? 64 :
                 csound->pending_output_handles_cap * 2;
  instance_list_unlock(csound);

  INSTANCE_OUTPUT **tables = NULL;
  if (needs_grow)
    tables = (INSTANCE_OUTPUT **)
      csound->Calloc(csound, 2 * cap * sizeof(INSTANCE_OUTPUT *));

  instance_list_lock(csound);
  if (tables != NULL) {
    if (pending_output_needs_grow(csound) &&
        cap > csound->pending_output_handles_cap) {
      pending_output_publish_locked(csound, tables, cap);
      tables = NULL;
    }
  }
  if (pending_output_needs_grow(csound)) {
    instance_list_unlock(csound);
    if (tables != NULL)
      csound->Free(csound, tables);
    csound->Free(csound, out);
    return NULL;
  }
  out->next = csound->pending_outputs;
  csound->pending_outputs = out;
  csound->pending_outputs_count++;
  pending_output_index_insert_locked(csound, out);
  instance_list_unlock(csound);
  if (tables != NULL)
    csound->Free(csound, tables);
  return out;
}

void instance_output_retain(CSOUND *csound, void *handle)
{
  if (handle == NULL)
    return;
  instance_list_lock(csound);
  INSTANCE_OUTPUT *out = instance_output_find_locked(csound, handle);
  if (out != NULL)
    ATOMIC_ADD(out->pending, 1);
  instance_list_unlock(csound);
}

void instance_output_deliver(CSOUND *csound, void *handle, const INSDS *child)
{
  if (handle == NULL)
    return;
  instance_list_lock(csound);
  INSTANCE_OUTPUT *out = instance_output_find_locked(csound, handle);
  if (out == NULL) {
    memcpy(handle, &child, sizeof(INSDS *));
  }
  else if (ATOMIC_GET(out->cancelled) == 0 && out->dest != NULL) {
    memcpy(out->dest, &child, sizeof(INSDS *));
  }
  instance_list_unlock(csound);
}

void instance_output_release(CSOUND *csound, void *handle)
{
  if (handle == NULL)
    return;
  INSTANCE_OUTPUT *dead = NULL;
  instance_list_lock(csound);
  INSTANCE_OUTPUT *out = instance_output_find_locked(csound, handle);
  if (out != NULL) {
    ATOMIC_ADD(out->pending, -1);
    if (ATOMIC_GET(out->pending) <= 0) {
      INSTANCE_OUTPUT **slot = &csound->pending_outputs;
      while (*slot != NULL && *slot != out)
        slot = &(*slot)->next;
      if (*slot != NULL) {
        *slot = out->next;
        pending_output_index_remove_locked(csound, out);
        csound->pending_outputs_count--;
        dead = out;
      }
    }
  }
  instance_list_unlock(csound);
  if (dead != NULL) {
    dead->next = NULL;
    csound->Free(csound, dead);
  }
}

void instance_outputs_cancel(CSOUND *csound, const INSDS *parent)
{
  if (parent == NULL)
    return;
  instance_list_lock(csound);
  INSTANCE_OUTPUT *out = csound->pending_outputs;
  while (out != NULL) {
    if (out->parent == parent) {
      ATOMIC_SET(out->cancelled, 1);
      if (out->dest != NULL) {
        pending_output_dest_remove_locked(csound, out);
        out->dest = NULL;
      }
    }
    out = out->next;
  }
  instance_list_unlock(csound);
}

void instance_outputs_cancel_dest(CSOUND *csound, const INSDS *parent,
                                  const INSTANCEREF *dest)
{
  if (dest == NULL)
    return;
  instance_list_lock(csound);
  uint32_t cap = csound->pending_output_dests_cap;
  if (cap == 0) {
    instance_list_unlock(csound);
    return;
  }
  uint32_t bucket = pointer_hash(dest, cap);
  INSTANCE_OUTPUT *out = csound->pending_output_dests[bucket];
  while (out != NULL) {
    if (out->dest == dest) {
      if (out->parent == parent) {
        ATOMIC_SET(out->cancelled, 1);
        pending_output_dest_remove_locked(csound, out);
        out->dest = NULL;
      }
      break;
    }
    out = out->dest_hash_next;
  }
  instance_list_unlock(csound);
}

void instance_outputs_cancel_all(CSOUND *csound)
{
  INSTANCE_OUTPUT *dead = NULL;
  instance_list_lock(csound);
  dead = csound->pending_outputs;
  csound->pending_outputs = NULL;
  csound->pending_outputs_count = 0;
  instance_list_unlock(csound);
  while (dead != NULL) {
    INSTANCE_OUTPUT *next = dead->next;
    dead->next = NULL;
    csound->Free(csound, dead);
    dead = next;
  }
}

/* A merge on another thread can move the table of definitions, renumber the
   UDOs and free a definition that has no notes. It does so under the instance
   lock. What renders holds none of the merge's locks, so it takes this one to
   read the table and what an entry points to. In plain mode there is no such
   lock, and no merge while a block renders, but a host can send events between
   two blocks: the table itself is guarded all the same. */
void instr_table_lock(CSOUND *csound, INSTR_TABLE_HOLD *hold)
{
  hold->instances =
    csound->realtime_locks_initialized || csound->parcs_instance_lock;
  if (hold->instances)
    csoundSpinLock(&csound->instance_spinlock);
  else
    hold->state = live_tables_lock(csound);
}

void instr_table_unlock(CSOUND *csound, const INSTR_TABLE_HOLD *hold)
{
  if (hold->instances)
    csoundSpinUnLock(&csound->instance_spinlock);
  else
    live_tables_unlock(csound, hold->state);
}

int32_t instr_is_defined(CSOUND *csound, cs_double insno)
{
  const ENGINE_STATE *state = &csound->engineState;
  INSTR_TABLE_HOLD hold;
  int32_t defined;
  instr_table_lock(csound, &hold);
  defined = state->instrtxtp != NULL && insno >= 0.0 &&
    insno < (cs_double) state->maxinsno + 1.0 &&
    state->instrtxtp[(int32_t) insno] != NULL;
  instr_table_unlock(csound, &hold);
  return defined;
}

/* The definition in service; under the lock of the table. A MIDI channel with
   no instrument has the number -1. */
static INSTRTXT *instr_definition_locked(CSOUND *csound, int32_t insno)
{
  const ENGINE_STATE *state = &csound->engineState;
  return state->instrtxtp != NULL && insno >= 0 && insno <= state->maxinsno ?
    state->instrtxtp[insno] : NULL;
}

void instr_set_muted(CSOUND *csound, int32_t insno, int16 muted)
{
  INSTR_TABLE_HOLD hold;
  INSTRTXT *tp;
  instr_table_lock(csound, &hold);
  tp = instr_definition_locked(csound, insno);
  if (tp != NULL)
    tp->muted = muted;
  instr_table_unlock(csound, &hold);
}

/* An instrument's name, cut to fit; empty if it has none. Returns the length
   it has uncut. */
size_t instr_copy_name(CSOUND *csound, int32_t insno, char *name, size_t size)
{
  const INSTRTXT *tp;
  INSTR_TABLE_HOLD hold;
  int32_t length;
  instr_table_lock(csound, &hold);
  tp = instr_definition_locked(csound, insno);
  length = snprintf(name, size, "%s", tp != NULL && tp->insname != NULL ?
                                        tp->insname : "");
  instr_table_unlock(csound, &hold);
  return length > 0 ? (size_t) length : 0;
}

/* The definition that counts a note: the one in service, which takes over the
   count when it replaces the note's own. A merge can change a UDO's number,
   but never makes another definition count its instances. */
static INSTRTXT *counting_definition_locked(CSOUND *csound, const INSDS *ip)
{
  INSTRTXT *tp = ip->instr;
  if (tp->opcode_info == NULL &&
      csound->engineState.instrtxtp[ip->insno] != NULL)
    tp = csound->engineState.instrtxtp[ip->insno];
  return tp;
}

static int32_t instance_is_reclaimable_locked(const CSOUND *csound,
                                              const INSDS *ip)
{
  /* Observe inactive first: retirement publishes its epoch before actflg.
     Reading the render epoch first could miss a concurrent retirement. */
  return ip != NULL && !ATOMIC_GET8(ip->actflg) &&
         !instance_has_perf_refs(csound, ip) &&
         !instance_has_async_refs(ip) && !ATOMIC_GET(ip->init_running) &&
         !ATOMIC_GET(ip->turnoff_pending) &&
         (ip->private_data == NULL || ip->private_data->prev_live == NULL);
}

/* Deletion and redefinition also need to recognize paused live notes. */
int32_t instance_is_reclaimable(CSOUND *csound, const INSDS *ip)
{
  int32_t result;
  instance_list_lock(csound);
  result = instance_is_reclaimable_locked(csound, ip);
  instance_list_unlock(csound);
  return result;
}

int32_t instance_detach_for_free(CSOUND *csound, const INSDS *ip)
{
  int32_t ok;
  instance_list_lock(csound);
  ok = instance_is_reclaimable_locked(csound, ip);
  if (ok)
    instance_registry_remove_locked(csound, (INSDS *) ip);
  instance_list_unlock(csound);
  return ok;
}

int32_t instance_detach_definition_instances(CSOUND *csound,
                                             const INSTRTXT *tp)
{
  const INSDS *active;
  instance_list_lock(csound);
  for (active = tp->instance; active != NULL;
       active = active->nxtinstance) {
    if (!instance_is_reclaimable_locked(csound, active)) {
      instance_list_unlock(csound);
      return 0;
    }
  }
  for (active = tp->instance; active != NULL;
       active = active->nxtinstance)
    instance_registry_remove_locked(csound, (INSDS *) active);
  instance_list_unlock(csound);
  return 1;
}

/* Whether any instance needs its definition: this has to outlive them. */
int32_t definition_in_use(CSOUND *csound, const INSTRTXT *tp)
{
  if (ATOMIC_GET(((const COMPILED_INSTR *) tp)->created) > 0)
    return 1;
  for (const INSDS *ip = tp->instance; ip != NULL; ip = ip->nxtinstance) {
    if (!instance_is_reclaimable(csound, ip))
      return 1;
  }
  return 0;
}

static void append_instance_locked(INSTRTXT *tp, INSDS *ip)
{
  INSDS *last = tp->lst_instance;
  ip->prvinstance = last;
  if (last != NULL) {
    last->nxtinstance = ip;
    ip->private_data->allocation_order =
      last->private_data->allocation_order + 1;
  }
  else
    tp->instance = ip;
  tp->lst_instance = ip;
  ip->linked = 1;
}

/* Link once on activation of a pooled score, MIDI or subinstr instance.
   Ties, reinit and release keep their membership until deactivation. */
void link_live_instance(CSOUND *csound, INSDS *ip)
{
  struct insds_private *node = ip->private_data;
  INSDS **head = &((COMPILED_INSTR *)ip->instr)->live_instances;

  instance_list_lock(csound);
  ip->nxtinactive = *head;
  node->prev_live = head;
  if (*head != NULL)
    (*head)->private_data->prev_live = &ip->nxtinactive;
  *head = ip;
  instance_list_unlock(csound);
}

static void unlink_live_instance_locked(INSDS *ip)
{
  struct insds_private *node = ip->private_data;
  if (node->prev_live == NULL)
    return;
  *node->prev_live = ip->nxtinactive;
  if (ip->nxtinactive != NULL)
    ip->nxtinactive->private_data->prev_live = node->prev_live;
  ip->nxtinactive = NULL;
  node->prev_live = NULL;
}

/* A definition can have several instrument numbers. An insno other than 0 has
   to match as well as p1. With no tp, this looks up the one in service: a merge
   may move the table until the lock is held. Read p1 and offtim here because init
   can change either. The realtime turnoff poll supplies defer so it can
   retry on the next cycle if the list is busy or a match is in init. */
INSDS *find_held_instance(CSOUND *csound, const INSTRTXT *tp, int32_t insno,
                          cs_float p1, int32_t *defer)
{
  INSDS *ip, *match = NULL;
  if (defer != NULL) {
    *defer = 0;
    if ((csound->realtime_locks_initialized || csound->parcs_instance_lock) &&
        csoundSpinTryLock(&csound->instance_spinlock) != CSOUND_SUCCESS) {
      *defer = 1;
      return NULL;
    }
  }
  else
    instance_list_lock(csound);
  if (tp == NULL)
    tp = instr_definition_locked(csound, insno);
  for (ip = tp == NULL ? NULL : ((const COMPILED_INSTR *)tp)->live_instances;
       ip != NULL;
       ip = ip->nxtinactive) {
    if (ip->offtim < 0.0 && ip->p1.value == p1 && !note_is_over(ip) &&
        (insno == 0 || ip->insno == insno)) {
      /* A queued reinit temporarily clears actflg. */
      if (defer != NULL && ATOMIC_GET(ip->init_running) > 0) {
        *defer = 1;
        break;
      }
      /* Preserve the first match in allocation order across slot reuse. */
      if (ATOMIC_GET8(ip->actflg) &&
          (match == NULL || ip->private_data->allocation_order <
                            match->private_data->allocation_order))
        match = ip;
    }
  }
  instance_list_unlock(csound);
  return match;
}

void async_instance_lock(CSOUND *csound)
{
  if (csound->realtime_locks_initialized || csound->parcs_instance_lock)
    csoundSpinLock(&csound->async_ref_spinlock);
}

void async_instance_unlock(CSOUND *csound)
{
  if (csound->realtime_locks_initialized || csound->parcs_instance_lock)
    csoundSpinUnLock(&csound->async_ref_spinlock);
}

static void enqueue_init_turnoff_locked(CSOUND *csound, INSDS *ip)
{
  ip->init_turnoff_next = csound->init_turnoff_pending;
  csound->init_turnoff_pending = ip;
}

int32_t instance_init_begin(CSOUND *csound, INSDS *ip)
{
  int32_t depth;
  int32_t state;
  int32_t result = CSOUND_SUCCESS;

  async_instance_lock(csound);
  depth = ATOMIC_GET(ip->init_running);
  state = ATOMIC_GET(ip->turnoff_pending);
  /* FINALIZING belongs to the performance-thread handoff. Do not resurrect an
     instance after its terminal turnoff has been published. */
  if (state == INSTANCE_TURNOFF_FINALIZING ||
      state == INSTANCE_TURNOFF_RECLAIM ||
      (state == INSTANCE_TURNOFF_REQUESTED && depth == 0)) {
    result = CSOUND_ERROR;
  }
  else {
    ATOMIC_SET(ip->init_running, depth + 1);
    if (ip->private_data != NULL)
      ip->private_data->ready = 0;
  }
  async_instance_unlock(csound);
  return result;
}

/* For a reinit that the note asks for itself. With -j, another opcode may be
   putting it in release: that has the instance lock from its claim until it is
   through. A note that is still refused is being deactivated. */
int32_t instance_reinit_begin(CSOUND *csound, INSDS *ip)
{
  int32_t result;
  instance_list_lock(csound);
  result = instance_init_begin(csound, ip);
  instance_list_unlock(csound);
  return result;
}

INSTANCE_INIT_RESULT instance_init_finish(CSOUND *csound, INSDS *ip)
{
  int32_t depth;
  INSTANCE_INIT_RESULT result = INSTANCE_INIT_DEFERRED;
  INSTANCE_STRINGS *reclaim = NULL;

  async_instance_lock(csound);
  depth = ATOMIC_GET(ip->init_running);
  if (depth <= 0) {
    async_instance_unlock(csound);
    return result;
  }
  ATOMIC_SET(ip->init_running, --depth);
  if (depth == 0) {
    if (ATOMIC_GET(ip->turnoff_pending) == INSTANCE_TURNOFF_REQUESTED) {
      int32_t allowRelease = ATOMIC_GET8(ip->turnoff_allow_release);
      /* The last init callback has returned, so a native owner list can no
         longer be in its first allocation. Close the gate before deciding
         whether this immediate turnoff must wait for active calls. */
      int32_t nativeBusy = !allowRelease &&
        opcode_native_creator_begin_turnoff(csound, ip);
      if (allowRelease || !nativeBusy) {
        ATOMIC_SET(ip->init_done, 0);
        ATOMIC_SET(ip->turnoff_pending, INSTANCE_TURNOFF_FINALIZING);
        enqueue_init_turnoff_locked(csound, ip);
        result = INSTANCE_INIT_TURNOFF;
      }
    }
    else if (ATOMIC_GET(ip->turnoff_pending) == INSTANCE_TURNOFF_NONE)
      result = INSTANCE_INIT_COMPLETE;
    if (ip->private_data != NULL)
      reclaim = reclaim_retired_strings_locked(csound, ip);
  }
  async_instance_unlock(csound);
  free_string_list(csound, reclaim);
  return result;
}

/* Final scheduling can expire a short note. A concurrent turnoff request
   also owns init_done, so publish readiness under the same state lock. If a
   turnoff only starts the release, it does this when it is through. */
static void instance_publish_ready(CSOUND *csound, INSDS *ip)
{
  async_instance_lock(csound);
  if (ATOMIC_GET8(ip->actflg) && ATOMIC_GET(ip->init_running) == 0) {
    if (ATOMIC_GET(ip->turnoff_pending) == INSTANCE_TURNOFF_NONE) {
      ATOMIC_SET(ip->init_done, 1);
    }
    else
      ip->private_data->ready = 1;
  }
  async_instance_unlock(csound);
}

/* A queued reinit clears actflg, but the note goes on after it. A turnoff in
   the meantime is kept until then. actflg is set again before init_running
   drops, so the second look finds a note whose reinit ends between the two. */
static int32_t instance_is_on(INSDS *ip)
{
  return ATOMIC_GET8(ip->actflg) || ATOMIC_GET(ip->init_running) > 0 ||
    ATOMIC_GET8(ip->actflg);
}

static void request_turnoff_locked(CSOUND *csound, INSDS *ip)
{
  int32_t state;
  int32_t nativeBusy = 0;
  int32_t initializing;

  state = ATOMIC_GET(ip->turnoff_pending);
  initializing = ATOMIC_GET(ip->init_running) > 0;
  if (!initializing && state != INSTANCE_TURNOFF_FINALIZING &&
      state != INSTANCE_TURNOFF_RECLAIM)
    nativeBusy = opcode_native_creator_begin_turnoff(csound, ip);
  ATOMIC_SET8(ip->turnoff_allow_release, 0);
  ATOMIC_SET(ip->init_done, 0);
  if (state != INSTANCE_TURNOFF_FINALIZING &&
      state != INSTANCE_TURNOFF_RECLAIM) {
    if (initializing || nativeBusy) {
      ATOMIC_SET(ip->turnoff_pending, INSTANCE_TURNOFF_REQUESTED);
    }
    else {
      ATOMIC_SET(ip->turnoff_pending, INSTANCE_TURNOFF_FINALIZING);
      enqueue_init_turnoff_locked(csound, ip);
    }
  }
}

void instance_init_request_turnoff(CSOUND *csound, INSDS *ip)
{
  async_instance_lock(csound);
  request_turnoff_locked(csound, ip);
  async_instance_unlock(csound);
}

/* For a note that another thread may have ended meanwhile: ending it again would
   count it twice. A paused note is not on, but still in the chain. If another
   thread puts the note in its release, this waits until it has: that one holds
   the list lock for as long. */
static void request_turnoff_unless_ended(CSOUND *csound, INSDS *ip)
{
  instance_list_lock(csound);
  async_instance_lock(csound);
  if (instance_is_on(ip) || ip->prvact != NULL)
    request_turnoff_locked(csound, ip);
  async_instance_unlock(csound);
  instance_list_unlock(csound);
}

void instance_process_pending_turnoffs(CSOUND *csound)
{
  INSDS *pending;
  INSDS *reclaim = NULL;
  int32_t allocLocked = 0;
  int32_t anyFinalized = 0;

#if CSOUND_SPINLOCK_AVAILABLE
  if (csound->realtime_locks_initialized) {
    if (csoundSpinTryLock(&csound->alloc_spinlock) != CSOUND_SUCCESS)
      return;
    allocLocked = 1;
  }
#endif

  async_instance_lock(csound);
  pending = csound->init_turnoff_pending;
  csound->init_turnoff_pending = NULL;
  async_instance_unlock(csound);

  while (pending != NULL) {
    INSDS *ip = pending;
    INSDS *next = ip->init_turnoff_next;
    int32_t finalize = 0;
    int32_t release = 0;
    int32_t alreadyReleasing = 0;
    int32_t freeNow = 0;
    int32_t waitForReaders = 0;
    int32_t state;

    ip->init_turnoff_next = NULL;
    async_instance_lock(csound);
    state = ATOMIC_GET(ip->turnoff_pending);
    finalize = state == INSTANCE_TURNOFF_FINALIZING &&
               ATOMIC_GET(ip->init_running) == 0;
    if (finalize) {
      release = ATOMIC_GET8(ip->turnoff_allow_release) &&
        ATOMIC_GET8(ip->actflg) && (ip->relesing || ip->xtratim > 0);
      alreadyReleasing = release && ip->relesing;
      if (!release && opcode_native_creator_begin_turnoff(csound, ip)) {
        /* Wait for the native calls before deactivating. */
        ATOMIC_SET(ip->turnoff_pending, INSTANCE_TURNOFF_REQUESTED);
        finalize = 0;
      }
      ATOMIC_SET8(ip->turnoff_allow_release, 0);
    }
    async_instance_unlock(csound);

    if (finalize) {
      if (ATOMIC_GET8(ip->actflg) == 0)
        ATOMIC_SET8(ip->actflg, 1);
      if (release)
        xturnoff_internal(csound, ip, alreadyReleasing ?
                          TURNOFF_PENDING_ALREADY_RELEASING :
                          TURNOFF_PENDING_RELEASE);
      else
        xturnoff_now_internal(csound, ip, 1);
      anyFinalized = 1;
    }

    async_instance_lock(csound);
    state = ATOMIC_GET(ip->turnoff_pending);
    if (state == INSTANCE_TURNOFF_FINALIZING ||
        state == INSTANCE_TURNOFF_RECLAIM) {
      waitForReaders = ATOMIC_GET(ip->free_pending) && !ip->linked &&
                       (instance_has_async_refs(ip) || instance_has_perf_refs(csound, ip));
      if (waitForReaders) {
        ATOMIC_SET(ip->turnoff_pending, INSTANCE_TURNOFF_RECLAIM);
        enqueue_init_turnoff_locked(csound, ip);
      }
      else {
        freeNow = ATOMIC_GET(ip->free_pending) && !ip->linked;
        ATOMIC_SET(ip->free_pending, 0);
        ATOMIC_SET(ip->turnoff_pending, INSTANCE_TURNOFF_NONE);
        ATOMIC_SET8(ip->turnoff_allow_release, 0);
      }
    }
    async_instance_unlock(csound);

    if (freeNow) {
      ip->init_turnoff_next = reclaim;
      reclaim = ip;
    }
    pending = next;
  }

#ifdef PARCS
  if (csound->oparms->numThreads > 1 && (reclaim != NULL || anyFinalized)) {
    if (dag_publish_active_snapshot_locked(csound) != CSOUND_SUCCESS &&
        reclaim != NULL &&
        dag_load_active_snapshot(csound) != NULL) {
      async_instance_lock(csound);
      while (reclaim != NULL) {
        INSDS *ip = reclaim;
        reclaim = ip->init_turnoff_next;
        ip->init_turnoff_next = NULL;
        ATOMIC_SET(ip->free_pending, 1);
        ATOMIC_SET(ip->turnoff_pending, INSTANCE_TURNOFF_RECLAIM);
        enqueue_init_turnoff_locked(csound, ip);
      }
      async_instance_unlock(csound);
    }
  }
#endif

  if (allocLocked)
    csoundSpinUnLock(&csound->alloc_spinlock);

  /* Unlinked destruction may release files and aggregate values. Keep that
     work outside the short allocation-lock section used for active chains. */
  while (reclaim != NULL) {
    INSDS *ip = reclaim;
    reclaim = ip->init_turnoff_next;
    ip->init_turnoff_next = NULL;
    free_unlinked_instance(csound, ip);
  }
}

#ifdef USE_JIT
_Static_assert(offsetof(struct insds_private, jit) == 0,
               "jit_of_instance() reads it there");
#endif

/* Links the opcodes that have a performance pass. A UDO's can come with a
   redefinition, and instances made before that call the new body too. */
static void link_perf_chain(CSOUND *csound, INSDS *ip)
{
  const INSTRTXT *tp = ip->instr;
  const OPTXT *optxt = (const OPTXT *) tp;
  char *next;
  OPDS *last = (OPDS *) ip;

  ip->private_data->udo_perf_changes = ATOMIC_GET(csound->udoPerfChanges);
  ip->private_data->jit = NULL;
  if (ip->lclbas == NULL)       /* set with the first opcode: there is none */
    return;
  next = (char *) ip->lclbas + tp->varPool->poolSize +
    tp->varPool->varCount * CS_FLOAT_ALIGN(CS_VAR_TYPE_OFFSET);
  while ((optxt = optxt->nxtop) != NULL) {
    const OENTRY *ep = optxt->t.oentry;
    OPDS *opds = (OPDS *) next;
    SUBR perf;
    if (ep == NULL || ep->opname == NULL)
      continue;
    if (strcmp(ep->opname, "endin") == 0 || strcmp(ep->opname, "endop") == 0)
      break;
    next += ep->dsblksiz;
    if (strcmp(ep->opname, "$label") == 0)
      ((LBLBLK *) opds)->prvp = last;
    else if (strcmp(ep->opname, "pset") != 0 &&
             (perf = entry_perf(ep)) != NULL) {
      /* an init may have chosen another */
      if (opds->perf == NULL)
        opds->perf = perf;
      last = last->nxtp = opds;
    }
  }
  last->nxtp = NULL;
#ifdef USE_JIT
  jit_link(ip);
#endif
}

/* Whether no UDO's rate has changed since the instance was linked. */
int32_t perf_chain_is_current(CSOUND *csound, const INSDS *ip)
{
  return ip->private_data == NULL ||
    ip->private_data->udo_perf_changes == ATOMIC_GET(csound->udoPerfChanges);
}

/* For an instance that starts again and does not perform now. */
static void relink_perf_chain(CSOUND *csound, INSDS *ip)
{
  if (!perf_chain_is_current(csound, ip))
    link_perf_chain(csound, ip);
}

static INSDS *take_inactive_instance(CSOUND *csound, INSTRTXT *tp)
{
  INSDS *current;
  INSDS *previous = NULL;

  instance_list_lock(csound);
  current = tp->act_instance;
  while (current != NULL && !instance_is_reclaimable_locked(csound, current)) {
    previous = current;
    current = current->nxtinactive;
  }
  if (current == NULL) {
    instance_list_unlock(csound);
    return NULL;
  }
  if (previous == NULL)
    tp->act_instance = current->nxtinactive;
  else
    previous->nxtinactive = current->nxtinactive;
  current->nxtinactive = NULL;
  if (current->private_data != NULL)
    ATOMIC_SET(current->private_data->over, 0);
  instance_list_unlock(csound);
  /* A previous deactivation may have deferred this close until its final
     asynchronous reader released the instance. No reader remains here. */
  if (current->fdchp != NULL)
    fdchclose(csound, current);
  reset_instance_variables(current);
  relink_perf_chain(csound, current);
  /* Reuse an event only when no other instance holds it. */
  struct insds_private *data = current->private_data;
  if (data->snapshot != NULL &&
      (!data->has_reinit || PERF_ATOMIC_GET(data->snapshot->refs) != 1))
    release_reinit_event(csound, data);
  clear_instance_strings(csound, current);
  return current;
}

INSDS *allocate_or_take_instance(CSOUND *csound, INSTRTXT *tp,
                                 int32_t insno)
{
  INSDS *ip;

  ip = take_inactive_instance(csound, tp);
  if (ip != NULL)
    return ip;

  /* Building an instance may allocate and initialize a large opcode graph.
     Do that work before taking the instance-list lock, then publish the
     completed instance in one short critical section. It is returned directly,
     so it never enters the free list. */
  ip = instantiate(csound, tp, insno, 0);
  if (UNLIKELY(ip == NULL))
    return NULL;

  tp = ip->instr;
  instance_list_lock(csound);
  ip->insno = (int16_t) insno;
  append_instance_locked(tp, ip);
  instance_list_unlock(csound);
  return ip;
}

void recycle_inactive_instance(CSOUND *csound, INSDS *ip)
{
  INSTRTXT *tp = ip->instr;

  /* The caller owns an inactive instance detached from this reuse list. */
  instance_list_lock(csound);
  ip->nxtinactive = tp->act_instance;
  tp->act_instance = ip;
  instance_list_unlock(csound);
}

static void alloc_queue_lock(CSOUND *csound)
{
  csoundSpinLock(&csound->alloc_queue_spinlock);
}

static void alloc_queue_unlock(CSOUND *csound)
{
  csoundSpinUnLock(&csound->alloc_queue_spinlock);
}

/* These locks are reachable from the performance thread. A platform without
   a real spin primitive must reject asynchronous realtime mode rather than
   silently substitute a blocking mutex or Csound's no-op fallback. */
int32_t realtime_spin_lock_init(spin_lock_t *spinlock)
{
#if CSOUND_SPINLOCK_AVAILABLE
  return csoundSpinLockInit(spinlock);
#else
  IGN(spinlock);
  return CSOUND_ERROR;
#endif
}

void realtime_spin_lock_destroy(spin_lock_t *spinlock)
{
#if defined(__GNUC__) && defined(HAVE_PTHREAD_SPIN_LOCK)
  pthread_spin_destroy(spinlock);
#else
  IGN(spinlock);
#endif
}

int32_t alloc_queue_lock_init(CSOUND *csound)
{
  ATOMIC_SET(csound->alloc_queue_items, 0);
  csound->alloc_queue_active = 0;
  ATOMIC_SET(csound->alloc_queue_stopping, 0);
  ATOMIC_SET(csound->alloc_queue_midi, 0);
  csound->midi_event_pending = 0;
  csound->alloc_queue_wp = 0;
  csound->alloc_queue_queued = 0;
  csound->alloc_queue_work_insno = 0;
  csound->score_turnoff_waiting = 0;
  return realtime_spin_lock_init(&csound->alloc_queue_spinlock);
}

void alloc_queue_lock_destroy(CSOUND *csound)
{
  realtime_spin_lock_destroy(&csound->alloc_queue_spinlock);
}

/* The producer, ring slot, and worker each own their inline storage. */
static void copy_alloc_data(ALLOC_DATA *dst, const ALLOC_DATA *src)
{
  *dst = *src;
  if (src->type == ALLOC_DATA_SCORE_EVENT && src->blk.p == src->pfields)
    dst->blk.p = dst->pfields;
}

/* Reserve, fill, and publish a realtime allocation request. */
int32_t alloc_queue_enqueue(CSOUND *csound, const ALLOC_DATA *data)
{
  unsigned long wp;
  int32_t result = CSOUND_SUCCESS;

  if (UNLIKELY(csound->alloc_queue == NULL))
    return CSOUND_ERROR;

  alloc_queue_lock(csound);
  if (UNLIKELY(ATOMIC_GET(csound->alloc_queue_stopping) ||
               ATOMIC_GET(csound->alloc_queue_items) >= MAX_ALLOC_QUEUE)) {
    result = CSOUND_ERROR;
  }
  else {
    wp = csound->alloc_queue_wp;
    copy_alloc_data(&csound->alloc_queue[wp], data);
    csound->alloc_queue[wp].rewinds = ATOMIC_GET(csound->score_rewinds);
    csound->alloc_queue[wp].seq = ++csound->alloc_queue_queued;
    csound->alloc_queue_wp = wp + 1 < MAX_ALLOC_QUEUE ? wp + 1 : 0;
    ATOMIC_INCR(csound->alloc_queue_items);
    if (data->type == ALLOC_DATA_MIDI_EVENT)
      ATOMIC_INCR(csound->alloc_queue_midi);
  }
  alloc_queue_unlock(csound);
  return result;
}

/* The instr of the note a request inits, starting, tying or reinitializing
   it, or 0. For a note it starts or ties, *note is 1 and *p1 its p1 as
   queued (a MIDI note's is its instr); a reinit's has none here. */
static int32_t request_instr(const ALLOC_DATA *data, cs_float *p1,
                             int32_t *note)
{
  *note = 0;
  switch (data->type) {
  case ALLOC_DATA_MIDI_EVENT:
    *p1 = (cs_float) data->insno;
    *note = 1;
    return data->insno;
  case ALLOC_DATA_SCORE_EVENT:
    if (data->blk.p != NULL && data->blk.pcnt >= 1) {
      *p1 = data->blk.p[1];
      *note = 1;
    }
    return data->insno;
  case ALLOC_DATA_REINIT_PASS:     /* kept alive by its init_running */
    return data->ip != NULL ? (int32_t) data->ip->insno : 0;
  default:
    return 0;
  }
}

static int32_t alloc_queue_dequeue(CSOUND *csound, ALLOC_DATA *data,
                                   unsigned long *readPosition)
{
  int32_t result = 0;

  alloc_queue_lock(csound);
  if (ATOMIC_GET(csound->alloc_queue_items) > 0) {
    copy_alloc_data(data, &csound->alloc_queue[*readPosition]);
    *readPosition = *readPosition + 1 < MAX_ALLOC_QUEUE ?
      *readPosition + 1 : 0;
    ATOMIC_DECR(csound->alloc_queue_items);
    csound->alloc_queue_active++;
    /* out of the ring now, and its note maybe not inserted yet */
    csound->alloc_queue_work_insno =
      request_instr(data, &csound->alloc_queue_work_p1,
                    &csound->alloc_queue_work_note);
    csound->alloc_queue_work_seq = data->seq;
    result = 1;
  }
  alloc_queue_unlock(csound);
  return result;
}

int32_t alloc_queue_has_pending(CSOUND *csound)
{
  int32_t result;

  alloc_queue_lock(csound);
  result = ATOMIC_GET(csound->alloc_queue_items) > 0 || csound->alloc_queue_active > 0;
  alloc_queue_unlock(csound);
  return result;
}

/* Whether a request queued up to a turnoff's ticket inits a note of instr
   insno that it may turn off: one whose p1 is p1, as indef_off matches one,
   or with any_p1, any, since an init can change p1. The request the worker
   took counts, as one still queued. The first call takes the ticket, the
   last request queued, so that later ones do not count. At most the
   queue's capacity is read, oldest first, under its lock. */
int32_t alloc_queue_holds_note(CSOUND *csound, int32_t insno, cs_float p1,
                               int32_t any_p1, int32_t *waiting,
                               uint64_t *ticket)
{
  unsigned long i, n;
  cs_float note_p1 = FL(0.0);
  int32_t held, note;

  alloc_queue_lock(csound);
  if (!*waiting) {
    *ticket = csound->alloc_queue_queued;
    *waiting = 1;
  }
  held = csound->alloc_queue_work_insno == insno &&
    csound->alloc_queue_work_seq <= *ticket &&
    (any_p1 ||
     (csound->alloc_queue_work_note && csound->alloc_queue_work_p1 == p1));
  n = (unsigned long) ATOMIC_GET(csound->alloc_queue_items);
  i = (csound->alloc_queue_wp + MAX_ALLOC_QUEUE - n) % MAX_ALLOC_QUEUE;
  for (; !held && n > 0 && csound->alloc_queue[i].seq <= *ticket; n--) {
    held = request_instr(&csound->alloc_queue[i], &note_p1, &note) == insno &&
      (any_p1 || (note && note_p1 == p1));
    i = i + 1 < MAX_ALLOC_QUEUE ? i + 1 : 0;
  }
  alloc_queue_unlock(csound);
  return held;
}

/* Keep MIDI parsing on the performance thread, but do not let later note-off
   or controller messages overtake an accepted asynchronous note-on. */
int32_t alloc_queue_midi_ready(CSOUND *csound, int32_t wait_for_init)
{
  /* Capacity is advisory; enqueue checks it again under the queue lock. */
  return !ATOMIC_GET(csound->alloc_queue_stopping) &&
         (!wait_for_init || ATOMIC_GET(csound->alloc_queue_midi) == 0) &&
         ATOMIC_GET(csound->alloc_queue_items) < MAX_ALLOC_QUEUE;
}

/* Close admission before allowing the worker to exit. A producer already
   holding the queue lock finishes before the worker's final empty check. */
void alloc_queue_stop(CSOUND *csound)
{
  ATOMIC_SET(csound->alloc_queue_stopping, 1);
  ATOMIC_SET(csound->event_insert_loop, 0);
}

/* A request queued before the last rewind of the score: the note it would
   start or reinit, the rewind turns off. */
static int32_t queued_before_rewind(const CSOUND *csound,
                                    const ALLOC_DATA *data)
{
  return data->rewinds != ATOMIC_GET(csound->score_rewinds);
}

static void alloc_queue_complete(CSOUND *csound, int32_t type)
{
  alloc_queue_lock(csound);
  csound->alloc_queue_active--;
  csound->alloc_queue_work_insno = 0;
  if (type == ALLOC_DATA_MIDI_EVENT)
    ATOMIC_DECR(csound->alloc_queue_midi);
  alloc_queue_unlock(csound);
}

static void free_queued_evtblk(CSOUND *csound, ALLOC_DATA *data)
{
  if (data->blk.pinstance != NULL) {
    instance_output_release(csound, data->blk.pinstance);
    data->blk.pinstance = NULL;
  }
  if (data->blk.p != NULL && data->blk.p != data->pfields)
    csound->Free(csound, data->blk.p);
  data->blk.p = NULL;
  if (data->blk.strarg != NULL) {
    csound->Free(csound, data->blk.strarg);
    data->blk.strarg = NULL;
  }
}

static int32_t copy_evtblk_for_queue(CSOUND *csound, ALLOC_DATA *data,
                                     const EVTBLK *src)
{
  EVTBLK *dst = &data->blk;
  *dst = *src;
  dst->pinstance = NULL;
  dst->p = NULL;
  dst->strarg = NULL;

  if (src->p != NULL && src->pcnt >= 0) {
    size_t count = (size_t)src->pcnt + 1;
    if (UNLIKELY(count > SIZE_MAX / sizeof(cs_float)))
      return CSOUND_MEMORY;
    size_t bytes = count * sizeof(cs_float);
    dst->p = count <= RT_EVENT_INLINE_PFIELDS ? data->pfields :
      (cs_float *) csound->Malloc(csound, bytes);
    if (UNLIKELY(dst->p == NULL))
      return CSOUND_MEMORY;
    memcpy(dst->p, src->p, bytes);
  }

  if (src->strarg != NULL) {
    size_t bytes = evtblk_strarg_size(src);
    if (UNLIKELY(bytes == 0)) {
      free_queued_evtblk(csound, data);
      return CSOUND_ERROR;
    }
    dst->strarg = (char *) csound->Malloc(csound, bytes);
    if (UNLIKELY(dst->strarg == NULL)) {
      free_queued_evtblk(csound, data);
      return CSOUND_MEMORY;
    }
    memcpy(dst->strarg, src->strarg, bytes);
  }

  if (src->pinstance != NULL) {
    instance_output_retain(csound, src->pinstance);
    dst->pinstance = src->pinstance;
  }

  return CSOUND_SUCCESS;
}

/* Helper function to get type string from argument without unsafe casting */
static char* get_arg_type_from_arg(ARG *arg, CS_VARIABLE **var) {
    if (arg->type == ARG_CONSTANT) {
      *var = NULL;
      return "c";
    } else if (arg->type == ARG_STRING) {
      *var = NULL;
      return "S";
    } else if (arg->type == ARG_PFIELD) {
      *var = NULL;
      return "p";
    } else if (arg->type == ARG_LABEL) {
      *var = NULL;
      return "l";
    } else {
      *var = (CS_VARIABLE *) arg->argPtr;
      return (*var)->varType->varTypeName;
    }
}

static void call_message_callback(CSOUND *csound, CSOUND_MESSAGE_CALLBACK callback,
                                  int32_t attr, const char *format, ...)
{
  va_list args;
  va_start(args, format);
  callback(csound, attr, format, args);
  va_end(args);
}

static void print_messages(CSOUND *csound, int32_t attr, const char *str)
{
  CSOUND_MESSAGE_CALLBACK callback = csound->message_string_queue->saved_callback;
  /* The worker owns the queue until cleanup joins it. Preserve the host's
     output destination, and pass already formatted text as data. */
  if (callback != NULL)
    call_message_callback(csound, callback, attr, "%s", str);
}

/* message_string_queue_lock counts the producers now in the queue. Startup and
   shutdown, which replace the queue, need it to themselves and hold it as
   MESSAGE_QUEUE_CLOSED. This is a word and not a platform lock: on macOS
   csoundSpin* uses os_unfair_lock. Realtime startup requires atomic support. */
#define MESSAGE_QUEUE_CLOSED (-1)

/* These two keep the type they were released with, to preserve the CSOUND ABI.
   The atomic operations need volatile long. */
#define QUEUE_ITEMS(csound) \
  (*(volatile long *)&(csound)->message_string_queue_items)
#define QUEUE_WP(csound) \
  (*(volatile long *)&(csound)->message_string_queue_wp)

/* Never waits: another attempt is needed only when another producer has just
   entered or left. */
static int32_t message_string_enter(CSOUND *csound)
{
  long producers, entered;
  do {
    producers = ATOMIC_GET(csound->message_string_queue_lock);
    if (producers == MESSAGE_QUEUE_CLOSED)
      return 0;
    entered = producers + 1;
  } while (ATOMIC_CMP_XCH(&csound->message_string_queue_lock, entered,
                          producers));
  return 1;
}

static void message_string_leave(CSOUND *csound)
{
  ATOMIC_DECR(csound->message_string_queue_lock);
}

static void message_string_unlock(CSOUND *csound)
{
  ATOMIC_SET(csound->message_string_queue_lock, 0);
}

/* Only the startup and shutdown paths may wait. Sleeping lets a preempted
   producer finish its copy even on a single-core system. */
static void message_string_lock(CSOUND *csound)
{
  for (;;) {
    long none = 0, closed = MESSAGE_QUEUE_CLOSED;
    if (ATOMIC_CMP_XCH(&csound->message_string_queue_lock, closed, none) == 0)
      return;
    csoundSleep(1);
  }
}

/* Take a place in the queue, then a slot. The worker frees a slot before it
   gives up the place, so the slot taken is always free. */
static int32_t message_string_reserve(CSOUND *csound, long *slot)
{
  long items, wp, next;
  do {
    items = ATOMIC_GET(QUEUE_ITEMS(csound));
    if (items >= MAX_MESSAGE_QUEUE)
      return 0;
    next = items + 1;
  } while (ATOMIC_CMP_XCH(&QUEUE_ITEMS(csound), next, items));
  do {
    wp = ATOMIC_GET(QUEUE_WP(csound));
    next = (wp + 1) % MAX_MESSAGE_QUEUE;
  } while (ATOMIC_CMP_XCH(&QUEUE_WP(csound), next, wp));
  *slot = wp;
  return 1;
}

/* Producers may include the audio thread. They never wait for the worker or
   for each other, and drop a message only when the queue is full or gone. */
static void message_string_enqueue(CSOUND *csound, int32_t attr,
                                   const char *str) {
  message_string_queue_t *queue;
  int32_t queued = 0;
  long wp;
  /* Stop can free the queue while a caller holds the old callback, but not
     while this producer is counted. */
  if (message_string_enter(csound)) {
    queue = csound->message_string_queue;
    if (queue != NULL && message_string_reserve(csound, &wp)) {
      queue->messages[wp].attr = attr;
      strNcpy(queue->messages[wp].str, str, MAX_MESSAGE_STR);
      ATOMIC_SET(queue->published[wp], 1);
      queued = 1;
    }
    message_string_leave(csound);
  }
  if (!queued)
    ATOMIC_INCR(csound->message_string_queue_dropped);
}

/* Only the worker dequeues, and the queue is not replaced while it runs. A
   message still being copied holds back the ones after it, to keep the order. */
static int32_t message_string_dequeue(CSOUND *csound, unsigned long *rp,
                                      message_string_t *message)
{
  message_string_queue_t *queue = csound->message_string_queue;
  if (!ATOMIC_GET(queue->published[*rp]))
    return 0;
  *message = queue->messages[*rp];
  ATOMIC_SET(queue->published[*rp], 0);
  *rp = (*rp + 1) % MAX_MESSAGE_QUEUE;
  ATOMIC_DECR(QUEUE_ITEMS(csound));
  return 1;
}

static void no_op(CSOUND *csound, int32_t attr,
    /* Matches the message callback signature. va_list differs between platforms. */
    /* NOLINTNEXTLINE(readability-non-const-parameter) */
                  const char *format, va_list args) {
  IGN(csound);
  IGN(attr);
  IGN(format);
  IGN(args);
};

/* Install before starting the worker, and restore only after joining it. */
int32_t realtime_message_queue_start(CSOUND *csound)
{
#if !defined(MSVC) && !defined(HAVE_ATOMIC_BUILTIN)
  /* The serial ATOMIC_CMP_XCH fallback cannot guard concurrent producers.
     Reject here too, even without the engine startup check. */
  return CSOUND_ERROR;
#endif
  message_string_queue_t *queue;
  queue = (message_string_queue_t *)csound->Calloc(csound, sizeof(*queue));
  if (queue == NULL)
    return CSOUND_MEMORY;
  message_string_lock(csound);
  if (csound->message_string_queue != NULL) {
    message_string_unlock(csound);
    csound->Free(csound, queue);
    return CSOUND_ERROR;
  }
  csound->message_string_queue = queue;
  ATOMIC_SET(QUEUE_WP(csound), 0);
  ATOMIC_SET(QUEUE_ITEMS(csound), 0);
  ATOMIC_SET(csound->message_string_queue_dropped, 0);
  queue->saved_callback = csoundLoadMessageCallback(csound);
  queue->saved_string_callback = csoundLoadMessageStringCallback(csound);
  /* Match csoundMessageV: the variadic callback takes precedence. */
  queue->output = queue->saved_callback || !queue->saved_string_callback ?
                    print_messages : queue->saved_string_callback;
  message_string_unlock(csound);
  if (csound->oparms_.msglevel)
    csoundSetMessageStringCallback(csound, message_string_enqueue);
  else
    csoundSetMessageCallback(csound, no_op);
  return CSOUND_SUCCESS;
}

void realtime_message_queue_stop(CSOUND *csound)
{
#if !defined(MSVC) && !defined(HAVE_ATOMIC_BUILTIN)
  return; /* Startup cannot install a queue on this build. */
#endif
  message_string_queue_t *queue;
  message_string_lock(csound);
  queue = csound->message_string_queue;
  if (queue == NULL) {
    message_string_unlock(csound);
    return;
  }
  csound->message_string_queue = NULL;
  long left = ATOMIC_GET(QUEUE_ITEMS(csound));
  unsigned long rp = (unsigned long)
    (ATOMIC_GET(QUEUE_WP(csound)) + MAX_MESSAGE_QUEUE - left) %
    MAX_MESSAGE_QUEUE;
  message_string_unlock(csound);
  csoundStoreMessageCallback(csound, queue->saved_callback);
  csoundStoreMessageStringCallback(csound, queue->saved_string_callback);
  /* Print what was logged after the worker's last drain, and report drops, on
     the control thread after restoring host output. Producers must not wait
     for output; the callback may log again or stop the queue. */
  for (; left > 0; left--) {
    csound->MessageS(csound, queue->messages[rp].attr, "%s",
                     queue->messages[rp].str);
    rp = (rp + 1) % MAX_MESSAGE_QUEUE;
  }
  csound->Free(csound, queue);
  long dropped = ATOMIC_GET(csound->message_string_queue_dropped);
  if (dropped > 0 && (csound->oparms->msglevel & CS_WARNMSG))
    csound->MessageS(csound, CSOUNDMSG_WARNING,
                     Str("%ld realtime messages dropped\n"), dropped);
}

#if defined(_MSC_VER)
#define INIT_THREAD_LOCAL __declspec(thread)
#elif defined(BARE_METAL)
#define INIT_THREAD_LOCAL
#else
#define INIT_THREAD_LOCAL _Thread_local
#endif

/* Where a fatal jump lands on the realtime init thread. A jump to the
   performance thread's target used to run that thread's frames on this one.
   So each pass on this thread, an init_pass, a
   reinit_pass or init_instr0's for global code, sets a landing, as do a
   UDO's and a subinstrument's init (useropcdset, subinstrset_), which run
   their opcodes themselves. The innermost
   takes the jump: it puts back what it set, releases its level of the init
   mutex and ends in error, and what called it unwinds as from an init error.
   From then on, no pass on this thread runs another opcode: the performance
   is over. The thread that performs makes the jump at the start of its next
   control period, or as the score ends (init_thread_jump_make).
   The passes inside a compile's API call (API_CALL) set landings too, on
   any thread, and the call takes the jump as its error; a call that catches
   its jumps (api_call_catch) stands aside for them. */
static INIT_THREAD_LOCAL CSOUND *init_thread;        /* the instance whose
                                                         init thread this is */
static INIT_THREAD_LOCAL INIT_LANDING *init_landing; /* the innermost pass's */
static INIT_THREAD_LOCAL int32_t init_jumped;        /* this thread took a
                                                         jump: the first */
static INIT_THREAD_LOCAL CSOUND *init_item;          /* the instance whose
                                                         queued item runs */
static INIT_THREAD_LOCAL int32_t rewind_asked;       /* that item asked for a
                                                         rewind of the score */
static INIT_THREAD_LOCAL long rewind_asked_at;       /* score_rewinds then */
static INIT_THREAD_LOCAL long rewind_first_asked_at; /*   and at its first  */
static INIT_THREAD_LOCAL EVTNODE *held_events;       /* what the item       */
static INIT_THREAD_LOCAL EVTNODE *held_events_last;  /*   scheduled since it
                                                         asked                */
static INIT_THREAD_LOCAL const CSOUND *note_init_of; /* the instance a note
                                                         of which the score
                                                         or MIDI started is
                                                         in its init pass,
                                                         or in a reinit       */

static INIT_THREAD_LOCAL API_CALL *api_call;          /* the innermost */
static INIT_THREAD_LOCAL CSOUND *exitjmp_owner;       /* a call on this
                                                         thread set this
                                                         instance's exitjmp,
                                                         and runs */

static INIT_THREAD_LOCAL OPCODE_EXECUTION *opcode_execution;

static OPCODE_EXECUTION *opcode_execution_of(CSOUND *csound)
{
  OPCODE_EXECUTION *current = opcode_execution;
  return current != NULL && current->csound == csound ? current : NULL;
}

void opcode_execution_enter(CSOUND *csound, OPCODE_EXECUTION *execution,
                            OPCODE_PHASE phase, INSDS *ip, OPDS *initOpcode)
{
  /* Finding a thread-local variable can cost a call: do it once for enter
     and leave, which run on the same thread. */
  OPCODE_EXECUTION **current = &opcode_execution;
  OPCODE_EXECUTION *outer = *current;
  execution->current = current;
  execution->csound = csound;
  execution->outer = outer;
  execution->phase = phase;
  execution->instrument = ip;
  execution->initOpcode = initOpcode;
  execution->event = outer != NULL && outer->csound == csound ?
    outer->event : NULL;
  execution->auxiliary = NULL;
  execution->files = NULL;
  execution->ownedBase = NULL;
  execution->ownedSize = 0;
  execution->ownedAuxiliary = NULL;
  execution->ownedFiles = NULL;
  execution->reinit = outer != NULL && outer->csound == csound ?
    outer->reinit : NULL;
  *current = execution;
}

void opcode_execution_leave(const OPCODE_EXECUTION *execution)
{
  *execution->current = execution->outer;
}

void opcode_execution_copy(CSOUND *csound, OPCODE_EXECUTION *execution,
                           INSDS *instrument, AUXCH **auxiliary)
{
  OPCODE_EXECUTION *outer = opcode_execution_of(csound);
  opcode_execution_enter(csound, execution, opcode_execution_phase(csound),
                         instrument, outer != NULL ? outer->initOpcode : NULL);
  execution->auxiliary = auxiliary;
}

int32_t opcode_execution_invoke(CSOUND *csound, OPDS *op, SUBR callback,
                                OPCODE_PHASE phase)
{
  OPCODE_EXECUTION execution;
  opcode_execution_enter(csound, &execution, phase, op->insdshead, op);
  int32_t result = callback(csound, op);
  opcode_execution_leave(&execution);
  return result;
}

int32_t opcode_execution_init_depth(CSOUND *csound, INSTRTXT *tp)
{
  int32_t depth = 0;
  for (OPCODE_EXECUTION *scope = opcode_execution_of(csound);
       scope != NULL && scope->csound == csound; scope = scope->outer) {
    if (scope->phase == OPCODE_INIT && scope->auxiliary == NULL &&
        scope->instrument != NULL && scope->instrument->instr == tp)
      depth++;
  }
  return depth;
}

/* Whether this thread renders the note: what runs here is part of it. */
static int32_t opcode_execution_renders(CSOUND *csound, const INSDS *ip)
{
  for (const OPCODE_EXECUTION *scope = opcode_execution; scope != NULL;
       scope = scope->outer) {
    if (scope->csound == csound && scope->instrument == ip &&
        scope->phase == OPCODE_PERF)
      return 1;
  }
  return 0;
}

OPCODE_PHASE opcode_execution_phase(CSOUND *csound)
{
  OPCODE_EXECUTION *execution = opcode_execution_of(csound);
  return execution != NULL ? execution->phase : OPCODE_IDLE;
}

INSDS *opcode_execution_instrument(CSOUND *csound)
{
  OPCODE_EXECUTION *execution = opcode_execution_of(csound);
  return execution != NULL && execution->instrument != NULL
           ? execution->instrument : csound->curip;
}

/* Parallel reinit passes can read different events at the same time. */
const EVTBLK *opcode_execution_event(CSOUND *csound)
{
  OPCODE_EXECUTION *execution = opcode_execution_of(csound);
  return execution != NULL && execution->event != NULL ?
    execution->event->source : NULL;
}

int32_t inherit_reinit_event(CSOUND *csound, INSDS *ip)
{
  struct insds_private *data = ip->private_data;
  if (!data->has_reinit)
    return OK;
  OPCODE_EXECUTION *execution = opcode_execution_of(csound);
  const struct init_event_scope *scope =
    execution != NULL ? execution->event : NULL;
  REINIT_EVENT *saved = NULL;
  if (scope != NULL && scope->host != NULL) {
    if (scope->host->snapshot == NULL &&
        UNLIKELY(save_reinit_event(csound, scope) != OK))
      return CSOUND_MEMORY;
    saved = scope->host->snapshot;
  }
  if (saved != data->snapshot) {
    if (saved != NULL)
      PERF_ATOMIC_ADD(saved->refs, 1);
    release_reinit_event(csound, data);
    data->snapshot = saved;
  }
  return OK;
}

void opcode_execution_sample_bounds(CSOUND *csound, const INSDS *ip,
                                    uint32_t *offset, uint32_t *end)
{
  OPCODE_EXECUTION *execution = opcode_execution_of(csound);
  if (execution != NULL && execution->reinit != NULL) {
    const ALLOC_DATA *request = execution->reinit->request;
    if (request != NULL && request->ip == ip) {
      /* The renderer still resets the live bounds after queuing reinit. */
      *offset = request->reinit_bounds.offset;
      *end = request->reinit_bounds.no_end;
      return;
    }
  }
  *offset = ip->ksmps_offset;
  *end = ip->ksmps_no_end;
}

OPDS **opcode_execution_init_cursor(CSOUND *csound)
{
  OPCODE_EXECUTION *execution = opcode_execution_of(csound);
  return execution != NULL ? &execution->initOpcode : &csound->ids;
}

AUXCH **opcode_execution_auxiliary(CSOUND *csound)
{
  OPCODE_EXECUTION *execution = opcode_execution_of(csound);
  if (execution != NULL && execution->auxiliary != NULL)
    return execution->auxiliary;
  return &opcode_execution_instrument(csound)->auxchp;
}

FDCH **opcode_execution_files(CSOUND *csound)
{
  OPCODE_EXECUTION *execution = opcode_execution_of(csound);
  if (execution != NULL && execution->files != NULL)
    return execution->files;
  return &opcode_execution_instrument(csound)->fdchp;
}

/* Return the innermost execution frame whose owned allocation contains ptr. */
static OPCODE_EXECUTION *opcode_execution_owning(CSOUND *csound,
                                                 const void *ptr) {
  OPCODE_EXECUTION *execution = opcode_execution_of(csound);
  uintptr_t address = (uintptr_t) ptr;
  for (; execution != NULL && execution->csound == csound;
       execution = execution->outer) {
    uintptr_t base = (uintptr_t) execution->ownedBase;
    if (base != 0 && address >= base &&
        address - base < (uintptr_t) execution->ownedSize)
      return execution;
  }
  return NULL;
}

AUXCH **opcode_execution_auxiliary_for(CSOUND *csound, AUXCH *auxchp)
{
  OPCODE_EXECUTION *owner = opcode_execution_owning(csound, auxchp);
  if (owner != NULL && owner->ownedAuxiliary != NULL)
    return owner->ownedAuxiliary;
  return opcode_execution_auxiliary(csound);
}

FDCH **opcode_execution_files_for(CSOUND *csound, FDCH *fdchp)
{
  OPCODE_EXECUTION *owner = opcode_execution_owning(csound, fdchp);
  if (owner != NULL && owner->ownedFiles != NULL)
    return owner->ownedFiles;
  return opcode_execution_files(csound);
}

/* All execution frames for this instance have been unwound on this thread. */
void opcode_execution_unwind(const CSOUND *csound)
{
  while (opcode_execution != NULL && opcode_execution->csound == csound)
    opcode_execution = opcode_execution->outer;
}

OPCODE_EXECUTION *opcode_execution_current(void)
{
  return opcode_execution;
}

#ifdef CSOUND_WASI_REALTIME
void opcode_execution_restore(OPCODE_EXECUTION *execution)
{
  opcode_execution = execution;
}
#endif

API_CALL *api_call_current(void)
{
  return api_call;
}

INIT_LANDING *init_landing_current(void)
{
  return init_landing;
}

/* Unwind the API calls (and the init landings they save) back to the state a
   caller had when it installed a jump guard on this thread. */
void api_call_unwind_to(const API_CALL *call)
{
  while (api_call != NULL && api_call != call)
    api_call_end(api_call);
}

/* The innermost API call on this thread, if it takes this instance's
   jumps. */
API_CALL *api_call_of(const CSOUND *csound)
{
  API_CALL *call = api_call;
  return call != NULL && call->csound == csound ? call : NULL;
}

void api_call_begin(CSOUND *csound, API_CALL *call)
{
  call->csound = csound;
  call->outer = api_call;
  call->initThread = init_thread;
  call->initLanding = init_landing;
  call->execution = opcode_execution;
  call->noteInitOf = note_init_of;
  call->initJumped = init_jumped;
  call->output = OUTPUT_INACTIVE;
  call->jumped = 0;
  call->catching = 0;
  call->forwardJumpDepth = -1;
  call->scoreReadLanding = NULL;
  init_thread = NULL;
  init_landing = NULL;
  init_jumped = 0;
  api_call = call;
}

void api_call_unwind(const API_CALL *call)
{
  opcode_execution = call->execution;
  note_init_of = call->noteInitOf;
}

void api_call_end(const API_CALL *call)
{
  api_call = call->outer;
  api_call_unwind(call);
  init_landing = call->initLanding;
  if (!call->catching) {      /* one that catches leaves these as they go */
    init_thread = call->initThread;
    init_jumped = call->initJumped;
  }
}

/* A call that catches the jumps made inside it, as the frame that held
   exitjmp for its length did. It stands aside for the passes and the
   compile around it, as that frame did: a pass inside it sets a landing
   where it would without it, and takes its own jump. It hides the landings
   of the passes around it, so that any other jump comes to it. */
void api_call_catch(CSOUND *csound, API_CALL *call)
{
  call->csound = csound;
  call->outer = api_call;
  call->initLanding = init_landing;
  call->execution = opcode_execution;
  call->noteInitOf = note_init_of;
  call->output = OUTPUT_INACTIVE;
  call->jumped = 0;
  call->catching = 1;
  call->forwardJumpDepth = -1;
  call->scoreReadLanding = NULL;
  init_landing = NULL;
  api_call = call;
}

/* The innermost call on this thread, of this instance, whose passes take
   their own jumps (a compile's), passing over the calls that catch. */
static API_CALL *pass_call_of(const CSOUND *csound)
{
  API_CALL *call;
  for (call = api_call; call != NULL && call->csound == csound;
       call = call->outer)
    if (!call->catching)
      return call;
  return NULL;
}

int32_t api_call_takes_passes(const CSOUND *csound)
{
  return pass_call_of(csound) != NULL;
}

/* Whether a call of this instance runs on this thread: one with a landing,
   one that set exitjmp (api_call_nested), or the realtime init thread's
   work. */
int32_t api_call_running(const CSOUND *csound)
{
  return api_call_of(csound) != NULL || init_thread == csound ||
    exitjmp_owner == csound;
}

CSOUND *exitjmp_owner_current(void)
{
  return exitjmp_owner;
}

/* A call that sets exitjmp and keeps it when it runs on its own: inside
   another call or a score read on this thread, of any instance, it catches its
   jumps in a call of its own instead, and exitjmp stays the outer frame's: so
   the frames on the thread stay in order (jump_leaves). On its own, it marks
   the thread as running a call while it does. */
jmp_buf *api_call_nested(CSOUND *csound, API_CALL *call)
{
  if (api_call != NULL || init_thread != NULL || exitjmp_owner != NULL ||
      score_read_runs()) {
    api_call_catch(csound, call);
    return &call->target;
  }
  call->csound = NULL;
  call->ownerBefore = exitjmp_owner;
  call->execution = opcode_execution;
  call->noteInitOf = note_init_of;
  exitjmp_owner = csound;
  return &csound->exitjmp;
}

void api_call_nested_end(const API_CALL *call)
{
  if (call->csound != NULL)
    api_call_end(call);
  else {
    exitjmp_owner = call->ownerBefore;
    opcode_execution = call->execution;
    note_init_of = call->noteInitOf;
  }
}

/* Sets a pass's landing, if this thread lands this instance's jumps. */
int32_t init_landing_push(CSOUND *csound, INIT_LANDING *landing)
{
  if (init_thread != csound && pass_call_of(csound) == NULL)
    return 0;
  landing->csound = csound;
  landing->outer = init_landing;
  landing->opcodeCallbackDepth = opcode_dataspace_callback_depth();
  landing->execution = opcode_execution;
  init_landing = landing;
  return 1;
}

void init_landing_pop(const INIT_LANDING *landing)
{
  init_landing = landing->outer;
}

/* The one that takes this instance's next jump on this thread, if any. */
const INIT_LANDING *init_landing_of(const CSOUND *csound)
{
  return init_landing != NULL && init_landing->csound == csound ?
    init_landing : NULL;
}

/* In the API call that runs the pass, or for good, on the init thread. */
int32_t init_jump_pending(const CSOUND *csound)
{
  const API_CALL *call = pass_call_of(csound);
  if (call != NULL)
    return call->jumped != 0;
  return init_jumped;
}

void init_pass_unwind(CSOUND *csound, int32_t n)
{
  INIT_LANDING *landing = init_landing;
  if (init_landing_of(csound) != NULL) {
    API_CALL *call = pass_call_of(csound);
    if (call != NULL) {
      if (call->jumped == 0)                    /* the first is the call's */
        call->jumped = n;
    }
    else if (!init_jumped) {                    /* the first is made */
      init_jumped = 1;
      ATOMIC_SET(csound->init_thread_jump, n);
    }
    opcode_dataspace_unwind_to(landing->opcodeCallbackDepth);
    opcode_execution = landing->execution;
    longjmp(landing->target, 1);
  }
}

/* SUCCESS - n is the retval that gives csoundLongJmp the same n. */
void init_thread_jump_make(CSOUND *csound)
{
  int32_t n;
  if (!csound->oparms->realtime)  /* only the realtime init thread sets it */
    return;
  n = ATOMIC_GET(csound->init_thread_jump);
  if (UNLIKELY(n != 0)) {
    ATOMIC_SET(csound->init_thread_jump, 0);
    csoundLongJmp(csound, CSOUND_EXITJMP_SUCCESS - n);
  }
}

int32_t init_item_asks_rewind(CSOUND *csound)
{
  if (init_item != csound)
    return 0;
  /* the performance reads no line while an item has asked: a line it sent
     is read once the performance has rewound */
  if (!rewind_asked) {
    ATOMIC_INCR(csound->rewind_asking);
    rewind_first_asked_at = ATOMIC_GET(csound->score_rewinds);
  }
  /* asked again: the events it scheduled since the first ask come before
     this rewind, which drops them (its lines wait in the line buffer) */
  rt_events_drop(csound, held_events);
  held_events = held_events_last = NULL;
  rewind_asked = 1;
  rewind_asked_at = ATOMIC_GET(csound->score_rewinds);
  return 1;
}

int32_t init_item_rewinding(const CSOUND *csound)
{
  long rewinds;
  if (init_item != csound || !rewind_asked)
    return 0;
  /* no rewind since the ask, or the one that serves it is under way */
  rewinds = ATOMIC_GET(csound->score_rewinds);
  return rewinds == rewind_asked_at ||
    rewinds != ATOMIC_GET(csound->score_rewinds_done);
}

int32_t init_item_runs(const CSOUND *csound)
{
  return init_item == csound;
}

/* What an item held, once a rewind since its ask served it: put in from
   that rewind's time origin, or, if a later rewind came too, dropped, as
   that one would have dropped it. */
static void release_served(CSOUND *csound, EVTNODE *events)
{
  if (ATOMIC_GET(csound->score_rewinds) == rewind_asked_at + 1)
    rt_events_insert_held(csound, events);
  else
    rt_events_drop(csound, events);
}

void init_item_release_served(CSOUND *csound)
{
  EVTNODE *events = held_events;
  if (init_item != csound || events == NULL || init_item_rewinding(csound))
    return;
  held_events = held_events_last = NULL;
  release_served(csound, events);
}

void init_item_holds_event(CSOUND *csound, EVTNODE *e)
{
  instance_output_release(csound, e->evt.pinstance);
  e->evt.pinstance = NULL;   /* the init is over when the rewind puts it in */
  e->nxt = NULL;
  if (held_events_last != NULL)
    held_events_last->nxt = e;
  else
    held_events = e;
  held_events_last = e;
}

const CSOUND *note_init_enter(const CSOUND *csound)
{
  const CSOUND *outer = note_init_of;
  note_init_of = csound;
  return outer;
}

void note_init_leave(const CSOUND *outer)
{
  note_init_of = outer;
}

int32_t note_init_runs(const CSOUND *csound)
{
  return note_init_of == csound;
}

void note_inits_reset(const CSOUND *csound)
{
  if (note_init_of == csound)
    note_init_of = NULL;
}

/* do init pass for this instr */
static int32_t init_pass(CSOUND *csound, INSDS *ip, const EVTBLK *event) {
  int32_t error = 0;
  const struct init_event_scope scope = {event, ip->private_data};
  OPCODE_EXECUTION execution;
  INIT_LANDING landing;
  if (csound->oparms->realtime)
    csoundLockMutex(csound->init_pass_threadlock);
  opcode_execution_enter(csound, &execution, OPCODE_INIT, ip, (OPDS *)ip);
  execution.event = &scope;
  int32_t landed = init_landing_push(csound, &landing);
  ip->init_pass++;
  if (landed && setjmp(landing.target))
    error = NOTOK;
  else if (scope.host != NULL &&
           (scope.host->has_reinit || scope.host->snapshot != NULL) &&
           UNLIKELY(save_reinit_event(csound, &scope) != OK))
    error = csound->InitError(csound, "%s\n", Str("cannot save reinit p-fields"));
  while (error == 0 && (execution.initOpcode = execution.initOpcode->nxti)) {
    if (landed && init_jump_pending(csound)) {
      error = NOTOK;
      break;
    }
    OPDS *op = execution.initOpcode;
    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME))
      csound->Message(csound, "init %s (%p):\n", op->optext->t.oentry->opname, op);
    error = op->init(csound, op);
  }
  if (landed) {
    if (error == 0 && init_jump_pending(csound))
      error = NOTOK;
    init_landing_pop(&landing);
  }
  opcode_execution_leave(&execution);

  if (error == 0)
    recycle_init_only_udo_instances(csound, ip);

  if (csound->oparms->realtime)
    csoundUnlockMutex(csound->init_pass_threadlock);

  return error;
}

int32_t rireturn(CSOUND *csound, void *p);

static int32_t run_reinit_pass(CSOUND *csound, INSDS *ip, OPDS *ids,
                               const ALLOC_DATA *request)
{
  int32_t error = 0;
  REINIT_EXECUTION reinit = {0, request};
  OPCODE_EXECUTION execution;
  INIT_LANDING landing;
  if (csound->oparms->realtime)
    csoundLockMutex(csound->init_pass_threadlock);
  const CSOUND *outer = note_init_enter(csound);
  REINIT_EVENT *saved =
    ip->private_data != NULL ? ip->private_data->snapshot : NULL;
  const struct init_event_scope scope = {
    saved != NULL && saved->event.p != NULL ? &saved->event : NULL,
    ip->private_data
  };
  ip->reinitflag = 1;
  opcode_execution_enter(csound, &execution, OPCODE_INIT, ip, ids);
  execution.event = &scope;
  execution.reinit = &reinit;
  int32_t landed = init_landing_push(csound, &landing);
  ip->init_pass++;
  if (landed && setjmp(landing.target))
    error = NOTOK;
  while (error == 0 && (execution.initOpcode = execution.initOpcode->nxti) &&
         execution.initOpcode->init != (SUBR)rireturn) {
    if (landed && init_jump_pending(csound)) {
      error = NOTOK;
      break;
    }
    OPDS *op = execution.initOpcode;
    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME))
      csound->Message(csound, "reinit %s:\n", op->optext->t.oentry->opname);
    int32_t result = op->init(csound, op);
    if (csound->oparms->realtime)
      error = result;
  }
  if (landed) {
    if (error == 0 && init_jump_pending(csound))
      error = NOTOK;
    init_landing_pop(&landing);
  }
  opcode_execution_leave(&execution);

  ip->reinitflag = 0;
  note_init_leave(outer);
  if (csound->oparms->realtime)
    csoundUnlockMutex(csound->init_pass_threadlock);
  return error != OK ? error : reinit.errors;
}

int32_t reinit_pass(CSOUND *csound, INSDS *ip, OPDS *ids)
{
  /* Restore the note's init state before propagating a fatal exit to the
     performance landing, whether or not PARCS owns the enclosing call. */
  API_CALL call;
  API_CALL *owner = pass_call_of(csound);
  if (owner == NULL) {
    api_call_begin(csound, &call);
    owner = &call;
  }
  int32_t error = run_reinit_pass(csound, ip, ids, NULL);
  int32_t jump = owner->jumped;
  if (owner == &call)
    api_call_end(&call);
  if (UNLIKELY(jump != 0))
    csoundLongJmp(csound, CSOUND_EXITJMP_SUCCESS - jump);
  return error;
}

static int32_t realtime_init_pass(CSOUND *csound, INSDS *ip, const EVTBLK *event)
{
  int32_t error;

  /* Init opcodes may acquire alloc_spinlock; the init mutex remains held. */
  csoundSpinUnLock(&csound->alloc_spinlock);
  error = init_pass(csound, ip, event);
  csoundSpinLock(&csound->alloc_spinlock);
  return error;
}

static int32_t realtime_reinit_pass(CSOUND *csound, const ALLOC_DATA *request)
{
  int32_t error;

  /* Reinit has the same lock requirements as the initial pass. */
  csoundSpinUnLock(&csound->alloc_spinlock);
  error = run_reinit_pass(csound, request->ip, request->ids, request);
  csoundSpinLock(&csound->alloc_spinlock);
  return error;
}

/* Whether a thread renders the note now. It compares only: the note may be over,
   and gone. */
static int32_t note_is_rendered(CSOUND *csound, const INSDS *ip)
{
  if (csound->renderedNotes == NULL ||
      !(ATOMIC_GET(csound->performance_epoch) & 1L))
    return 0;
  for (int32_t i = 0; i < rendered_note_slots(csound); i++) {
    if (rendered_note_get(csound, i) == ip)
      return 1;
  }
  return note_in_rendered_group(csound, ip);
}

/* Lets the performance finish the note. It may be waiting for a lock that this
   thread holds for the item, so this gives them up. The next block does not
   render the note. */
static void wait_for_note(CSOUND *csound, const INSDS *ip)
{
  long epoch = ATOMIC_GET(csound->performance_epoch);
  int32_t polls = 0;
  csoundSpinUnLock(&csound->alloc_spinlock);
  if (csound->init_pass_threadlock)
    csoundUnlockMutex(csound->init_pass_threadlock);
  /* mostly a matter of microseconds */
  while (note_is_rendered(csound, ip) &&
         ATOMIC_GET(csound->performance_epoch) == epoch)
    csoundSleep(++polls < 1000 ? 0 : 1);
  if (csound->init_pass_threadlock)
    csoundLockMutex(csound->init_pass_threadlock);
  csoundSpinLock(&csound->alloc_spinlock);
}

/* An event may not continue the note paused for it after all: the instrument was
   muted meanwhile, or the note is in release. The note goes on, if it is still
   there. */
static void resume_paused_note(CSOUND *csound, PAUSED_NOTE *paused)
{
  INSDS *ip;
  if (paused->note == NULL)
    return;
  instance_list_lock(csound);
  for (ip = csound->actanchor.nxtact; ip != NULL; ip = ip->nxtact) {
    if (ip == paused->note &&
        ip->private_data->allocation_order == paused->allocation_order)
      break;
  }
  instance_list_unlock(csound);
  paused->note = NULL;
  if (ip != NULL)
    instance_publish_ready(csound, ip);
}

/* Starts the note of a queued event. A fatal jump that is not made in an init
   pass, such as when memory runs out, lands here on the init thread. */
static void insert_queued_note(CSOUND *csound, ALLOC_DATA *data)
{
  INIT_LANDING landing;
  PAUSED_NOTE paused = { NULL, 0 };
  int32_t landed = init_landing_push(csound, &landing);

  csoundSpinLock(&csound->alloc_spinlock);
  if (!landed || setjmp(landing.target) == 0) {
    /* a note queued before a rewind of the score does not start */
    while (!queued_before_rewind(csound, data)) {
      int32_t result = data->type == ALLOC_DATA_MIDI_EVENT ?
        insert_midi(csound, data->insno, data->chn, &data->mep) :
        insert_note(csound, data->insno, &data->blk, 0, &paused);
      if (result != NOTE_IS_RENDERED)
        break;
      wait_for_note(csound, paused.note);
    }
  }
  resume_paused_note(csound, &paused);
  csoundSpinUnLock(&csound->alloc_spinlock);
  if (landed)
    init_landing_pop(&landing);
}

/*
 * creates a thread to process instance allocations
 */
uintptr_t event_insert_thread(void *p) {
  CSOUND *csound = (CSOUND *) p;
  cs_float32 wakeup = (1000*csound->ksmps/csound->esr);
  unsigned long rp = 0, rpm = 0;
  message_string_queue_t *mess = csound->message_string_queue;

  if (csound->preserve_subnormals) CSOUND_PRESERVE_SUBNORMALS();
  init_thread = csound;
  for (;;) {
    ALLOC_DATA data;
    int32_t stopping;
    uint32_t processed = 0;

    while (processed < MAX_ALLOC_QUEUE &&
           alloc_queue_dequeue(csound, &data, &rp)) {
      /* Keep the common lock order: init mutex, then allocation lock. */
      if (csound->init_pass_threadlock)
        csoundLockMutex(csound->init_pass_threadlock);
      init_item = csound;
      /* no note's init runs here now: what a jump out of one left is gone */
      note_inits_reset(csound);
      switch (data.type) {
        case ALLOC_DATA_MERGE_STATE: {
          ENGINE_STATE *engine_state = data.engine_state;
          TYPE_TABLE *type_table = data.type_table;
          merge_state_realtime(csound, engine_state, type_table);
          break;
        }

        case ALLOC_DATA_REINIT_PASS: {
          INSDS *ip = data.ip;
          int32_t error = NOTOK;
          INSTANCE_INIT_RESULT initResult;
          csoundSpinLock(&csound->alloc_spinlock);
          /* A rewind of the score turns notes off, and passes over one in
             reinit, which is not active: one queued before the rewind, or
             running when it comes, ends here, as a failed reinit. */
          if (queued_before_rewind(csound, &data))
            ip->reinitflag = 0;   /* as the pass would */
          else {
            error = realtime_reinit_pass(csound, &data);
            if (queued_before_rewind(csound, &data))
              error = NOTOK;
          }
          if (error == 0)
            ATOMIC_SET8(ip->actflg, 1);
          initResult = instance_init_finish(csound, ip);
          if (error == 0) {
#ifdef PARCS
            if (csound->oparms->numThreads > 1 &&
                dag_publish_active_snapshot_locked(csound) != CSOUND_SUCCESS) {
              csound->ErrorMsg(csound,
                               Str("cannot publish active chain snapshot for instr %d: "
                                   "out of memory\n"), ip->insno);
              error = CSOUND_MEMORY;
            }
          }
          if (error == 0) {
#endif
            if (csound->oparms->numThreads > 1) {
              PERF_ATOMIC_ADD(csound->dag_changed, 1);
            }
            /* a note turned off meanwhile still sounds if it has a release */
            instance_publish_ready(csound, ip);
          }
          /* If the reinit failed the note is not on, so no other thread ends it,
             unless a turnoff was waiting for the reinit. */
          if (error == CSOUND_MEMORY || initResult == INSTANCE_INIT_TURNOFF) {
            if (error != 0)
              request_turnoff_unless_ended(csound, ip);
          }
          else if (error != 0)
            instance_init_request_turnoff(csound, ip);
          csoundSpinUnLock(&csound->alloc_spinlock);
          break;
        }

        case ALLOC_DATA_INIT_PASS: {
          INSDS *ip = data.ip;
          int32_t error;
          INSTANCE_INIT_RESULT initResult;
          const CSOUND *outer;
          ATOMIC_SET(ip->init_done, 0);
          if (UNLIKELY(instance_init_begin(csound, ip) != CSOUND_SUCCESS))
            break;
          csoundSpinLock(&csound->alloc_spinlock);
          outer = note_init_enter(csound);
          error = realtime_init_pass(csound, ip, NULL);
          note_init_leave(outer);
          initResult = instance_init_finish(csound, ip);
          if (initResult == INSTANCE_INIT_COMPLETE && error == 0) {
#ifdef PARCS
            if (csound->oparms->numThreads > 1 &&
                dag_publish_active_snapshot_locked(csound) != CSOUND_SUCCESS) {
              csound->ErrorMsg(csound,
                               Str("cannot publish active chain snapshot for instr %d: "
                                   "out of memory\n"), ip->insno);
              error = CSOUND_MEMORY;
            } else {
              if (csound->oparms->numThreads > 1) {
                PERF_ATOMIC_ADD(csound->dag_changed, 1);
              }
              ATOMIC_SET(ip->init_done, 1);
            }
#else
            if (csound->oparms->numThreads > 1) {
              PERF_ATOMIC_ADD(csound->dag_changed, 1);
            }
            ATOMIC_SET(ip->init_done, 1);
#endif
          }
          if (error != 0)
            request_turnoff_unless_ended(csound, ip);
          csoundSpinUnLock(&csound->alloc_spinlock);
          break;
        }

        case ALLOC_DATA_MIDI_EVENT:
          insert_queued_note(csound, &data);
          break;

        case ALLOC_DATA_SCORE_EVENT:
          insert_queued_note(csound, &data);
          free_queued_evtblk(csound, &data);
          break;
      }
      init_item = NULL;
      /* A rewind this item asked for: the performance makes it now, unless
         a rewind came since it last asked, which serves it, or between a
         note's item being queued and its first ask, which turned the note
         off. Under the allocation lock, which the performance holds while
         it rewinds. */
      if (rewind_asked) {
        EVTNODE *events = held_events;
        int32_t served, counted;
        rewind_asked = 0;
        held_events = held_events_last = NULL;
        csoundSpinLock(&csound->alloc_spinlock);
        served = ATOMIC_GET(csound->score_rewinds) != rewind_asked_at;
        /* a note a rewind turned off before its first ask asks for none */
        counted = !served && (data.type == ALLOC_DATA_MERGE_STATE ||
                              data.rewinds == rewind_first_asked_at);
        if (counted) {
          /* its events go in with the rewind */
          rt_events_keep_for_rewind(csound, events);
          events = NULL;
          ATOMIC_INCR(csound->score_rewind_request);
        }
        csoundSpinUnLock(&csound->alloc_spinlock);
        /* a rewind since the ask served it, and its events go in from that
           rewind; a note a rewind turned off before it asked takes them
           with it */
        if (served)
          release_served(csound, events);
        else
          rt_events_drop(csound, events);
        /* lines may be read again: once that rewind is made, if counted */
        ATOMIC_DECR(csound->rewind_asking);
      }
      if (csound->init_pass_threadlock)
        csoundUnlockMutex(csound->init_pass_threadlock);
      alloc_queue_complete(csound, data.type);
      processed++;
    }
    diskin2_async_drain_deferred(csound);
    if(processed == 0)
      csoundSleep((int32_t) ((int32_t) wakeup > 0 ? wakeup : 1));
    stopping = !ATOMIC_GET(csound->event_insert_loop) &&
               !alloc_queue_has_pending(csound);
    /* A callback may log again. Bound each drain, so that it cannot extend
       shutdown. After the last one, late logs wait in the queue until cleanup
       has joined us, rather than running the host output callback on a
       producer (possibly the audio thread). */
    if (mess != NULL) {
      message_string_t message;
      uint32_t count = 0;
      while (count++ < MAX_MESSAGE_QUEUE &&
             message_string_dequeue(csound, &rpm, &message))
        mess->output(csound, message.attr, message.str);
    }
    /* Stop requests reject new work at the engine boundary. Drain all
       published work so init depths and copied score data are not stranded. */
    if (stopping)
      break;
  }
  init_thread = NULL;

  return (uintptr_t) NULL;
}

/* Runs one compilation's global code: an instance of its instr 0. */
static int32_t init_instr0(CSOUND *csound, INSTRTXT *tp)
{
  INSDS     *ip;
  INIT_LANDING landing;
  OPCODE_EXECUTION execution;
  int32_t   landed, jumped = 0;

  ip = allocate_or_take_instance(csound, tp, 0);
  if (UNLIKELY(ip == NULL))
    return csound->InitError(csound, "%s\n",
                             Str("could not allocate instrument 0"));
  /* Host allocation APIs can run without an opcode frame. This global
     instrument remains alive through later orchestra compilations. */
  if (csound->curip == NULL)
    csound->curip = ip;
  opcode_execution_enter(csound, &execution, OPCODE_INIT, ip, (OPDS *)ip);
  PERF_ATOMIC_ADD(tp->active, 1);
  ip->actflg++;
  ip->esr = csound->esr;
  ip->pidsr = csound->pidsr;
  ip->sicvt = csound->sicvt;
  ip->onedsr = csound->onedsr;
  ip->ksmps = csound->ksmps;
  ip->ekr = csound->ekr;
  ip->kcounter = engine_kcounter(csound);
  ip->onedksmps = csound->onedksmps;
  ip->onedkr = csound->onedkr;
  ip->kicvt = csound->kicvt;
  csound->inerrcnt = 0;
  ip->init_pass++;
  landed = init_landing_push(csound, &landing);
  if (landed) {
    if (setjmp(landing.target)) {
      jumped = 1;
    }
  }

  while (!jumped && (execution.initOpcode = execution.initOpcode->nxti)) {
    if (landed && init_jump_pending(csound)) {
      jumped = 1;
      break;
    }
    (*execution.initOpcode->init)(csound, execution.initOpcode);
  }
  if (landed) {
    if (init_jump_pending(csound))
      jumped = 1;
    init_landing_pop(&landing);
  }
  opcode_execution_leave(&execution);
  return csound->inerrcnt + jumped;               /*   return errcnt      */
}

static INSTRTXT *current_instr0(CSOUND *csound)
{
  return (csound->engineState.instrtxtp != NULL)
           ? csound->engineState.instrtxtp[0] : NULL;
}

/* Runs the latest compilation's global code. */
int32_t init0(CSOUND *csound)
{
  INSTRTXT  *tp = current_instr0(csound);

  if (UNLIKELY(tp == NULL))
    return csound->InitError(csound, "%s\n",
                             Str("instrument 0 is not compiled"));
  return init_instr0(csound, tp);
}

/* Queue a global instrument replaced before initialization, so
   init0_pending can run it later. Reset frees the managed array and
   clears the private queue fields. */
void instr0_wait(CSOUND *csound, INSTRTXT *tp)
{
  csound->instr0_waiting = (INSTRTXT **)
    csound->ReAlloc(csound, csound->instr0_waiting,
                   (csound->instr0_waiting_count + 1) * sizeof(INSTRTXT *));
  csound->instr0_waiting[csound->instr0_waiting_count++] = tp;
}

/* Runs the global code of every compilation that has not run yet, oldest
   first: at the start, or for csoundEvalCode before it. A compilation
   before the start leaves its global code to the start and replaces
   instr 0, and the one it replaces waits (instr0_wait). Other threads may
   compile and evaluate meanwhile: this holds the registry mutex, as a merge
   does, so that each global code runs once and the queue stays in place. */
int32_t init0_pending(CSOUND *csound)
{
  INSTRTXT  *tp;
  TABLES_HOLD hold;
  int32_t   errors = 0;

  compile_tables_lock(csound, &hold);
  if (UNLIKELY(current_instr0(csound) == NULL)) {
    compile_tables_unlock(&hold);
    return csound->InitError(csound, "%s\n",
                             Str("instrument 0 is not compiled"));
  }
  /* Re-check the queue after each initialization. A nested compilestr can
     append more globals. Once it is empty, run the current instr 0 unless
     csoundEvalCode has already initialized it. */
  for (;;) {
    if (csound->instr0_waiting_count > 0) {
      /* Pop first: initialization can append to and reallocate the queue. */
      tp = csound->instr0_waiting[0];
      csound->instr0_waiting_count--;
      memmove(csound->instr0_waiting, csound->instr0_waiting + 1,
              csound->instr0_waiting_count * sizeof(INSTRTXT *));
      errors += init_instr0(csound, tp);
      continue;
    }
    tp = current_instr0(csound);
    if (tp->instance != NULL)
      break;
    errors += init_instr0(csound, tp);
    if (UNLIKELY(tp->instance == NULL))
      break;                      /* could not be allocated: an error said */
  }
  compile_tables_unlock(&hold);
  return errors;
}

static int32_t print_opcall(CSOUND *csound, TEXT *tp)
{
  int32_t n, nn;
  char *name;
  ARG *arg;

  if(!strcmp(tp->opcod, "endin") ||
     !strcmp(tp->opcod, "endop")) {
    csound->Message(csound, "%sn", tp->opcod);
    return 0;
  }

  if (tp->outlist && (n = tp->outlist->count) != 0) {
    nn = 0;
    arg = tp->outArgs;
    CS_VARIABLE *var = NULL;
    char *type = get_arg_type_from_arg(arg, &var);
    char  arrtype[64];

    while (n-- > 1) {
      if(*type == '[') {
        if (var != NULL && var->subType != NULL) {
          snprintf(arrtype, 64, "%s[]", var->subType->varTypeName);
        } else {
          snprintf(arrtype, 64, "unknown[]");
        }
        type = arrtype;
      }
      csound->Message(csound, "%s:%s,", tp->outlist->arg[nn++], type);
      arg = arg->next;
      type = get_arg_type_from_arg(arg, &var);
    }
    if(*type == '[') {
      if (var != NULL && var->subType != NULL) {
        snprintf(arrtype, 64, "%s[]", var->subType->varTypeName);
      } else {
        snprintf(arrtype, 64, "unknown[]");
      }
      type = arrtype;
    }
    csound->Message(csound, "%s:%s ", tp->outlist->arg[nn++], type);
  }
  name = strip_extension(csound, tp->opcod);
  csound->Message(csound, "%s ", name);
  if (tp->inlist  && (n = tp->inlist->count) != 0) {
    nn = 0;
    arg = tp->inArgs;
    CS_VARIABLE *var = NULL;
    char *type = get_arg_type_from_arg(arg, &var);
    char  arrtype[64];

    while (n-- > 1) {
      if(*type == '[') {
        if (var != NULL && var->subType != NULL) {
          snprintf(arrtype, 64, "%s[]", var->subType->varTypeName);
        } else {
          snprintf(arrtype, 64, "unknown[]");
        }
        type = arrtype;
      }
      csound->Message(csound, "%s:%s,", tp->inlist->arg[nn++], type);
      arg = arg->next;
      type = get_arg_type_from_arg(arg, &var);
    }
    if(*type == '[') {
      if (var != NULL && var->subType != NULL) {
        snprintf(arrtype, 64, "%s[]", var->subType->varTypeName);
      } else {
        snprintf(arrtype, 64, "unknown[]");
      }
      type = arrtype;
    }
    csound->Message(csound, "%s:%s", tp->inlist->arg[nn++], type);
  }
  csound->Message(csound,"\n");
  return 1;
}

/* with the instance lock */
static void set_xtratim(CSOUND *csound, INSDS *ip)
{
  if (UNLIKELY(ip->relesing))
    return;
  publish_note_end(ip, (engine_time_samples(csound) +
                        ip->ksmps * (cs_double) ip->xtratim)/csound->esr);
  ip->offbet = engine_beat(csound) + (csound->curBeat_inc * (cs_double) ip->xtratim);
  ATOMIC_SET8(ip->relesing, 1);
  if (ip->linked)
    PERF_ATOMIC_ADD(counting_definition_locked(csound, ip)->pending_release, 1);
}

static int32_t reserve_cpu_power(CSOUND *csound, const INSTRTXT *tp)
{
  cs_float load = tp->cpuload;
  if (!(load > FL(0.0)))
    return OK;

  async_instance_lock(csound);
  csound->cpu_power_busy += load;
  int32_t result = csound->cpu_power_busy > FL(100.0) ? NOTOK : OK;
  if (result != OK)
    csound->cpu_power_busy -= load;
  async_instance_unlock(csound);
  return result;
}

static void subtract_cpu_power(CSOUND *csound, cs_float load)
{
  if (load != FL(0.0)) {
    async_instance_lock(csound);
    csound->cpu_power_busy -= load;
    async_instance_unlock(csound);
  }
}

static void release_cpu_power(CSOUND *csound, const INSTRTXT *tp)
{
  cs_float load = tp->cpuload;
  if (load > FL(0.0))
    subtract_cpu_power(csound, load);
}

/* insert an instr copy into active list */
/*      then run an init pass            */
int32_t insert_event(CSOUND *csound, int32_t insno, EVTBLK *newevtp) {

  if(csound->oparms->realtime) {
    ALLOC_DATA data = { 0 };
    int32_t result;
    data.insno = insno;
    data.type = ALLOC_DATA_SCORE_EVENT;
    result = copy_evtblk_for_queue(csound, &data, newevtp);
    if (UNLIKELY(result != CSOUND_SUCCESS))
      return result;
    result = alloc_queue_enqueue(csound, &data);
    if (UNLIKELY(result != CSOUND_SUCCESS))
      free_queued_evtblk(csound, &data);
    return result;
  }
  else return insert(csound, insno, newevtp);
}

/* Add a new note or move an existing one, under the instance lock. Reuse starts
   a fresh note, while splice and ties preserve its age even when performance
   order changes. The performance follows nxtact with no lock. */
void link_active_after(CSOUND *csound, INSDS *ip, INSDS *previous)
{
  if (previous == ip || previous == ip->prvact)
    return;
  if (ip->prvact != NULL) {
    PUBLISH(ip->prvact->nxtact, ip->nxtact);
    if (ip->nxtact != NULL)
      ip->nxtact->prvact = ip->prvact;
  }
  else
    ip->private_data->activation_order = ++csound->activation_serial;

  ip->prvact = previous;
  PUBLISH(ip->nxtact, previous->nxtact);
  if (ip->nxtact != NULL)
    ip->nxtact->prvact = ip;
  PUBLISH(previous->nxtact, ip);
}

uint64_t instance_activation_order(const INSDS *ip)
{
  return ip->private_data->activation_order;
}

/* Sets when a note ends, once its init is done. The performance may have
   turned it off since, or put it in release with an end of its own. */
static void schedule_note_end(CSOUND *csound, INSDS *ip, int32_t tie)
{
  const OPARMS *O = csound->oparms;
  int32_t first;

  instance_list_lock(csound);
  if (ip->prvact == NULL || ip->relesing) {
    instance_list_unlock(csound);
    return;
  }
  if (ip->p3.value > FL(0.0) && ip->offtim > 0.0) { /* if still finite time, */
    cs_double p2 = (cs_double) ip->p2.value + csound->timeOffs;
    cs_double end = p2 + (cs_double) ip->p3.value;
    if (O->sampleAccurate && !tie && ip->xtratim == 0)
      /* ceil for sample-accurate ending */
      end = CEIL(end*csound->ekr) / csound->ekr;
    else /* normal : round */
      end = FLOOR(end * csound->ekr +0.5)/csound->ekr;
    if (O->Beatmode) {
      cs_double beats = ((p2*csound->esr - engine_time_samples(csound)) /
                         csound->ibeatTime) + engine_beat(csound);
      ip->offbet = beats + ((cs_double) ip->p3.value*csound->esr /
                            csound->ibeatTime);
    }
    if (O->realtime) // compensate for possible late starts
      end += (engine_time_samples(csound)/csound->esr - p2);
    publish_note_end(ip, end);
    first = link_note_end_locked(csound, ip);    /*   put in turnoff list */
    instance_list_unlock(csound);
    if (first)
      expire_due_notes(csound);
  }
  else {
    ip->offbet = -1.0;
    publish_note_end(ip, -1.0);              /*   else mark indef     */
    instance_list_unlock(csound);
  }
}

/* Begins an init of a held note. From then on a turnoff waits for its end. The
   lock keeps one from taking a note that is over for one in its init. */
static int32_t hold_instance(CSOUND *csound, INSDS *ip)
{
  int32_t held;
  instance_list_lock(csound);
  held = ATOMIC_GET8(ip->actflg) && ip->offtim < 0.0 &&
    instance_init_begin(csound, ip) == CSOUND_SUCCESS;
  instance_list_unlock(csound);
  return held;
}

/* The active chain can be reordered by splice, play and fractional p1.
   Mode 1 selects the oldest eligible activation, mode 2 the newest. */
static INSDS *select_by_age(INSDS *selected, INSDS *candidate, int32_t mode)
{
  if (selected == NULL)
    return candidate;
  uint64_t order = instance_activation_order(candidate);
  uint64_t current = instance_activation_order(selected);
  if (mode == 1 ? order < current : order > current)
    return candidate;
  return selected;
}

static void maxalloc_turnoff(CSOUND *csound, int32_t insno)
{
  int32_t mode = csound->engineState.instrtxtp[insno]->turnoff_mode;
  INSDS *ip, *selected = NULL;
  if (mode == 0)
    return;

  /* Only counted notes can free a maxalloc slot. */
  for (ip = LOAD_LINK(csound->actanchor.nxtact); ip != NULL;
       ip = LOAD_LINK(ip->nxtact)) {
    if (ip->insno == insno && ip->linked && instance_is_on(ip) &&
        !note_is_over(ip))
      selected = select_by_age(selected, ip, mode);
  }
  if (selected != NULL)
    xturnoff_now(csound, selected);
}

/* Order 0 sorts by instrument and p1, 1 appends, 2 prepends.
   For a held note that another thread renders right now, this stops it, sets
   paused and gives NOTE_IS_RENDERED. Call again once that is over.
*/
static int32_t insert_note(CSOUND *csound, int32_t insno, EVTBLK *newevtp,
                           int32_t order, PAUSED_NOTE *paused)
{
  INSTRTXT  *tp;
  INSDS     *ip;
  OPARMS    *O = csound->oparms;
  CS_VAR_MEM *pfields = NULL;        /* *** was uninitialised *** */
  int32_t   tie = 0, i;
  int32_t  n, error = 0;
  const CSOUND *outer;
  INSTANCE_INIT_RESULT initResult;
  cs_float  *flp, *fep;

  if (UNLIKELY(csound->advanceCnt))
    return 0;
  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME)) {
    char *name = csound->engineState.instrtxtp[insno]->insname;
    if (UNLIKELY(name))
      csound->Message(csound, Str("activating instr %s at %"PRIi64"\n"),
                      name, engine_time_samples(csound));
    else
      csound->Message(csound, Str("activating instr %d at %"PRIi64"\n"),
                      insno, engine_time_samples(csound));
  }
  csound->inerrcnt = 0;

  tp = csound->engineState.instrtxtp[insno];
  if (UNLIKELY(tp->muted == 0)) {
    char *name = csound->engineState.instrtxtp[insno]->insname;
    if (UNLIKELY(name))
      csound->Warning(csound, Str("Instrument %s muted\n"), name);
    else
      csound->Warning(csound, Str("Instrument %d muted\n"), insno);
    return 0;
  }
  if (reserve_cpu_power(csound, tp) != OK) {
    csoundWarning(csound, Str("cannot allocate last note because "
                              "it exceeds 100%% of cpu time\n"));
    return 0;
  }
  if (UNLIKELY(tp->maxalloc > 0 && PERF_ATOMIC_GET(tp->active) >= tp->maxalloc)) {
    maxalloc_turnoff(csound, insno);
    if (PERF_ATOMIC_GET(tp->active) >= tp->maxalloc) {
      release_cpu_power(csound, tp);
      csoundWarning(csound, Str("cannot allocate last note because it exceeds "
                                "instr maxalloc\n"));
      return(0);
    }
  }
  ip = find_held_instance(csound, tp, 0, newevtp->p[1], NULL);
  /* A held note that the performance turns off right now, or has since it was
     found, is over: this one starts anew, as it would a moment later. */
  if (ip != NULL && !hold_instance(csound, ip))
    ip = NULL;
  if (paused != NULL && paused->note != ip)
    resume_paused_note(csound, paused);
  if (ip != NULL) {
    int32_t renders = ATOMIC_GET(ip->init_done);
    ATOMIC_SET(ip->init_done, 0);
    /* a block that starts from here on skips the note */
    if (paused != NULL && renders && note_is_rendered(csound, ip)) {
      paused->note = ip;
      paused->allocation_order = ip->private_data->allocation_order;
      (void)instance_init_finish(csound, ip);
      release_cpu_power(csound, tp);
      return NOTE_IS_RENDERED;
    }
    if (paused != NULL)
      paused->note = NULL;              /* taken: its init says how it goes on */
    csound->tieflag++;
    ip->tieflag = 1;
    tie = 1;
  }

  if(!tie) {
    /* alloc new dspace if needed */
    ip = tp->isNew ? NULL : take_inactive_instance(csound, tp);
    if (ip == NULL) {
      csound->instance_count++;
      if (UNLIKELY(O->msglevel & CS_RNGEMSG)) {
        char *name = csound->engineState.instrtxtp[insno]->insname;
        if (UNLIKELY(name))
          csound->MessageS(csound, CSOUNDMSG_INFO,
                           Str("new alloc for instr %s:\n"), name);
        else
          csound->MessageS(csound, CSOUNDMSG_INFO,
                           Str("new alloc for instr %d:\n"), insno);
      }
      instance(csound, insno);
      tp->isNew=0;
      ip = take_inactive_instance(csound, tp);
    }
    if (UNLIKELY(ip == NULL)) {
      release_cpu_power(csound, tp);
      return csound->InitError(csound,
                               Str("could not allocate instrument %d\n"), insno);
    }
    if(csoundGetDebug(csound) & DEBUG_RUNTIME)
      csoundMessage(csound, "insert(): instance = %p\n", ip);
    ATOMIC_SET(ip->init_done, 0);
    ip->insno = (int16) insno;
    ip->esr = csound->esr;
    ip->pidsr = csound->pidsr;
    ip->sicvt = csound->sicvt;
    ip->onedsr = csound->onedsr;
    ip->ksmps = csound->ksmps;
    ip->ekr = csound->ekr;
    ip->kcounter = engine_kcounter(csound);
    ip->onedksmps = csound->onedksmps;
    ip->onedkr = csound->onedkr;
    ip->kicvt = csound->kicvt;
    ip->pds = NULL;
    if (UNLIKELY(instance_init_begin(csound, ip) != CSOUND_SUCCESS)) {
      release_cpu_power(csound, tp);
      return csound->InitError(csound,
                               Str("cannot initialize instrument %d while "
                                   "it is being turned off\n"), insno);
    }
    /* Add an active instrument */
    PERF_ATOMIC_ADD(tp->active, 1);
    PERF_ATOMIC_ADD(tp->instcnt, 1);
    if (csound->oparms->numThreads > 1) {
      PERF_ATOMIC_ADD(csound->dag_changed, 1);
    }
  }


  /* init: */
  pfields = (CS_VAR_MEM*)&ip->p0;
  if (tp->psetdata) {
    int32_t i;
    CS_VAR_MEM* pfields = (CS_VAR_MEM*) &ip->p0;
    cs_float *pdat = tp->psetdata + 2;
    int32 nn = tp->pmax - 2;             /*   put cur vals in pflds */

    for (i = 0; i < nn; i++) {
      CS_VAR_MEM* pfield = (pfields + i + 3);
      pfield->value = *(pdat + i);
    }
  }
  n = tp->pmax;
  if (UNLIKELY((tp->nocheckpcnt == 0) &&
               n != newevtp->pcnt &&
               !tp->psetdata)) {
    char *name = csound->engineState.instrtxtp[insno]->insname;
    if (UNLIKELY(name))
      csoundWarning(csound, Str("instr %s uses %d p-fields but is given %d\n"),
                    name, n, newevtp->pcnt);
    else
      csoundWarning(csound, Str("instr %d uses %d p-fields but is given %d\n"),
                    insno, n, newevtp->pcnt);
  }
  if (newevtp->p3orig >= FL(0.0))
    ip->offbet = csound->beatOffs
      + (cs_double) newevtp->p2orig + (cs_double) newevtp->p3orig;
  else
    ip->offbet = -1.0;
  flp = &ip->p1.value;
  fep = &newevtp->p[0];

  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME))
    csound->Message(csound, "psave beg at %p\n", (void*) flp);
  if (n > newevtp->pcnt) n = newevtp->pcnt; /* IV - Oct 20 2002 */
  /* A tied note has this p1, which a turnoff on another thread may read. */
  for (i = tie ? 2 : 1; i < n + 1; i++) {
    CS_VAR_MEM* pfield = pfields + i;
    pfield->varType = &CS_VAR_TYPE_P;
    pfield->value = fep[i];
  }
  if (n < tp->pmax && tp->psetdata==NULL) {
    for (i = 0; i < tp->pmax - n; i++) {
      CS_VAR_MEM* pfield = pfields + i + n + 1;
      pfield->varType = &CS_VAR_TYPE_P;
      pfield->value = 0;
    }
  }
  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME))
    csound->Message(csound, "   ending at %p\n", (void*) flp);

  if (O->Beatmode)
    ip->p2.value     = (cs_float) (engine_time_samples(csound)/csound->esr - csound->timeOffs);
  /* a tied note is in the active chain already */
  instance_list_lock(csound);
  publish_note_end(ip, (cs_double) ip->p3.value); /* duplicate p3 for now */
  ip->m_chnbp      = (MCHNBLK*) NULL;
  ip->xtratim      = 0;
  ATOMIC_SET8(ip->relesing, 0);
  instance_list_unlock(csound);
  ip->m_sust       = 0;
  ip->nxtolap      = NULL;
  ip->opcod_iobufs = NULL;

  /* new code for sample-accurate timing, not for tied notes */
  /* VL 18 Dec 24 - needs to be set before init pass to propagate to UDOS */
  if (O->sampleAccurate && !tie) {
    int64_t start_time_samps, start_time_kcycles;
    cs_double duration_samps;
    start_time_samps = (int64_t) (ip->p2.value * csound->esr);
    duration_samps =  ip->p3.value * csound->esr;
    start_time_kcycles = start_time_samps/csound->ksmps;
    ip->ksmps_offset = (uint32_t) (start_time_samps - start_time_kcycles*csound->ksmps);
    /* with no p3 or xtratim values, can't set the sample accur duration */
    if (ip->p3.value > 0 && ip->xtratim == 0 ){
      int32_t tmp = ((int)duration_samps+ip->ksmps_offset)%csound->ksmps;
      if (tmp != 0)ip->no_end = csound->ksmps - tmp; else ip->no_end = 0;
    }
    else ip->no_end = 0;
    ip->ksmps_no_end = 0;
  }
  else {
    /* ksmps_offset = */
    ip->ksmps_offset = 0;
    ip->ksmps_no_end = 0;
    ip->no_end = 0;
  }

  if (!tie) {
    /* Last: the performance follows these links with no lock, and an opcode
       such as turnoff2 reads the fields set above. */
    ip->tieflag = 0;
    ip->actflg++;                   /*    and mark the instr active */
    if(ip->instance_id == 0)
      ip->instance_id = csound->instance_count;
    instance_list_lock(csound);
    INSDS *previous = &csound->actanchor;
    if (order == 1) {
      while (previous->nxtact != NULL)
        previous = previous->nxtact;
    }
    else if (order != 2) {
      INSDS *next;
      while ((next = previous->nxtact) != NULL) {
        if (next->insno > insno ||
            (next->insno == insno && next->p1.value > newevtp->p[1]))
          break;
        previous = next;
      }
    }
    link_active_after(csound, ip, previous);
    instance_list_unlock(csound);
#ifdef PARCS
    if (csound->oparms->numThreads > 1)
      (void)dag_publish_active_snapshot_locked(csound);
#endif
  }

  if (!tie)
    link_live_instance(csound, ip);
  outer = note_init_enter(csound);
  error = copy_instance_strings(csound, ip, newevtp);
  if (LIKELY(error == CSOUND_SUCCESS))
    error = csound->oparms->realtime ? realtime_init_pass(csound, ip, newevtp) :
      init_pass(csound, ip, newevtp);
  else {
    csound->ErrorMsg(csound, Str("cannot copy string p-fields for instr %d\n"), insno);
    csound->inerrcnt++;
  }
  note_init_leave(outer);
  initResult = instance_init_finish(csound, ip);
  ATOMIC_SET(ip->init_done, 0);
  if (initResult == INSTANCE_INIT_TURNOFF) {
    /* a held note, which sounded before, still sounds in its release */
    if (tie && error == 0 && csound->inerrcnt == 0 && ip->p3.value != FL(0.0))
      instance_publish_ready(csound, ip);
    return error != 0 ? error : csound->inerrcnt;
  }
  if (UNLIKELY(csound->inerrcnt || ip->p3.value == FL(0.0))) {
    if (csound->oparms->realtime)
      request_turnoff_unless_ended(csound, ip);
    else
      xturnoff_now(csound, ip);
    return csound->inerrcnt;
  }

#ifdef BETA
  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME))
    csound->Message(csound, "In insert:  %d %lf %lf\n",
                    __LINE__, ip->p3.value, ip->offtim); /* *********** */
#endif
  schedule_note_end(csound, ip, tie);

  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME)) {
    char *name = csound->engineState.instrtxtp[insno]->insname;
    if (UNLIKELY(name))
      csound->Message(csound, Str("instr %s now active:\n"), name);
    else
      csound->Message(csound, Str("instr %d now active:\n"), insno);
    show_allocs(csound);
  }
  if (initResult == INSTANCE_INIT_COMPLETE && error == 0) {
#ifdef PARCS
    if (csound->oparms->numThreads > 1 &&
        dag_publish_active_snapshot_locked(csound) != CSOUND_SUCCESS) {
      csound->ErrorMsg(csound,
                       Str("cannot publish active chain snapshot for instr %d: "
                           "out of memory\n"), insno);
      if (csound->oparms->realtime)
        request_turnoff_unless_ended(csound, ip);
      else
        xturnoff_now(csound, ip);
      return CSOUND_MEMORY;
    }
#endif
    instance_publish_ready(csound, ip);
  }
  instance_output_deliver(csound, newevtp->pinstance, ip);
  return 0;
}


int32_t insert_new(CSOUND *csound, int32_t insno, EVTBLK *newevtp,
                   int32_t order) {
  return insert_note(csound, insno, newevtp, order, NULL);
}

int32_t insert(CSOUND *csound, int32_t insno,
                     EVTBLK *newevtp) {
  return insert_new(csound, insno, newevtp, 0);
}


/* insert a MIDI instr copy into active list */
/*  then run an init pass                    */
int32_t insert_midi_event(CSOUND *csound, int32_t insno, MCHNBLK *chn,
                          MEVENT *mep) {

  if(csound->oparms->realtime) {
    ALLOC_DATA data = { 0 };
    data.insno = insno;
    data.chn = chn;
    data.mep = *mep;
    data.type = ALLOC_DATA_MIDI_EVENT;
    return alloc_queue_enqueue(csound, &data);
  }
  else return insert_midi(csound, insno, chn, mep);

}

int32_t insert_midi(CSOUND *csound, int32_t insno, MCHNBLK *chn, MEVENT *mep)
{
  INSTRTXT  *tp;
  INSDS     *ip, **ipp, *prvp, *nxtp;
  OPARMS    *O = csound->oparms;
  CS_VAR_MEM *pfields;
  int32_t pmax = 0, error = 0;
  INSTANCE_INIT_RESULT initResult;
  const CSOUND *outer;

  if (UNLIKELY(csound->advanceCnt))
    return 0;
  if (UNLIKELY(insno < 0 || csound->engineState.instrtxtp[insno]->muted == 0))
    return 0;     /* muted */

  tp = csound->engineState.instrtxtp[insno];
  if (reserve_cpu_power(csound, tp) != OK) {
    csoundWarning(csound, Str("cannot allocate last note because "
                              "it exceeds 100%% of cpu time\n"));
    return 0;
  }
  if (UNLIKELY(tp->maxalloc > 0 && PERF_ATOMIC_GET(tp->active) >= tp->maxalloc)) {
    maxalloc_turnoff(csound, insno);
    if (PERF_ATOMIC_GET(tp->active) >= tp->maxalloc) {
      release_cpu_power(csound, tp);
      csoundWarning(csound, Str("cannot allocate last note because it exceeds "
                                "instr maxalloc\n"));
      return(0);

    }
  }
  PERF_ATOMIC_ADD(tp->active, 1);
  PERF_ATOMIC_ADD(tp->instcnt, 1);
  if (csound->oparms->numThreads > 1) {
    PERF_ATOMIC_ADD(csound->dag_changed, 1);
  }
  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME)) {
    char *name = csound->engineState.instrtxtp[insno]->insname;
    if (UNLIKELY(name))
      csound->Message(csound, Str("MIDI activating instr %s\n"), name);
    else
      csound->Message(csound, Str("MIDI activating instr %d\n"), insno);
  }
  csound->inerrcnt = 0;
  ipp = &chn->kinsptr[mep->dat1];       /* key insptr ptr           */
  /* alloc new dspace if needed */
  ip = tp->isNew ? NULL : take_inactive_instance(csound, tp);
  if (ip == NULL) {
    if (UNLIKELY(O->msglevel & CS_RNGEMSG)) {
      char *name = csound->engineState.instrtxtp[insno]->insname;
      if (UNLIKELY(name))
        csound->Message(csound, Str("new MIDI alloc for instr %s:\n"), name);
      else
        csound->Message(csound, Str("new MIDI alloc for instr %d:\n"), insno);
    }
    instance(csound, insno);
    tp->isNew = 0;
    ip = take_inactive_instance(csound, tp);
  }
  if (UNLIKELY(ip == NULL)) {
    PERF_ATOMIC_ADD(tp->active, -1);
    PERF_ATOMIC_ADD(tp->instcnt, -1);
    release_cpu_power(csound, tp);
    return csound->InitError(csound,
                             Str("could not allocate instrument %d\n"), insno);
  }
  ATOMIC_SET(ip->init_done, 0);
  ip->insno = (int16) insno;
  /* A MIDI note-off can arrive as soon as the instance is published below. */
  if (UNLIKELY(instance_init_begin(csound, ip) != CSOUND_SUCCESS)) {
    PERF_ATOMIC_ADD(tp->active, -1);
    PERF_ATOMIC_ADD(tp->instcnt, -1);
    release_cpu_power(csound, tp);
    return csound->InitError(csound,
                             Str("cannot initialize instrument %d while "
                                 "it is being turned off\n"), insno);
  }

  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME))
    csound->Message(csound, "Now %d active instr %d\n", PERF_ATOMIC_GET(tp->active), insno);
  ip->m_chnbp      = chn;               /* rec address of chnl ctrl blk */
  ip->m_pitch      = (unsigned char) mep->dat1;    /* rec MIDI data   */
  ip->m_veloc      = (unsigned char) mep->dat2;
  ip->xtratim      = 0;
  ip->m_sust       = 0;
  ip->relesing     = 0;
  ip->offbet       = -1.0;
  ip->offtim       = -1.0;              /* set indef duration */
  ip->opcod_iobufs = NULL;              /* IV - Sep 8 2002:            */
  ip->p1.value     = (cs_float) insno;     /* set these required p-fields */
  ip->p2.value     = (cs_float) (engine_time_samples(csound)/csound->esr - csound->timeOffs);
  ip->p3.value     = FL(-1.0);
  ip->esr          = csound->esr;
  ip->pidsr        = csound->pidsr;
  ip->sicvt        = csound->sicvt;
  ip->onedsr       = csound->onedsr;
  ip->ksmps        = csound->ksmps;
  ip->ekr          = csound->ekr;
  ip->kcounter     = engine_kcounter(csound);
  ip->onedksmps    = csound->onedksmps;
  ip->onedkr       = csound->onedkr;
  ip->kicvt        = csound->kicvt;
  ip->pds          = NULL;
  pfields          = (CS_VAR_MEM*)&ip->p0;

  if (tp->psetdata != NULL) {
    int32_t i;
    cs_float *pdat = tp->psetdata + 2;
    int32 nn = tp->pmax - 2;             /*   put cur vals in pflds */

    for (i = 0; i < nn; i++) {
      CS_VAR_MEM* pfield = (pfields + i + 3);
      pfield->value = *(pdat + i);
    }
    pmax = tp->pmax;
  }


  /* MIDI channel message note on routing overrides pset: */
  if (O->midiKey) {
    int32_t pfield_index = O->midiKey;
    CS_VAR_MEM* pfield = (pfields + pfield_index);
    cs_float value = (cs_float) ip->m_pitch;
    pfield->value = value;

    if (UNLIKELY(O->msglevel & CS_WARNMSG)) {
      csound->Message(csound, "  midiKey:         pfield: %3d  value: %3d\n",
                      pfield_index, (int32_t) pfield->value);
    }
    if (pmax < pfield_index) pmax = pfield_index;
  }
  else if (O->midiKeyCps) {
    int32_t pfield_index = O->midiKeyCps;
    CS_VAR_MEM* pfield = (pfields + pfield_index);
    cs_float value = (cs_float) ip->m_pitch;
    value = value / FL(12.0) + FL(3.0);
    value = value * OCTRES;
    value = (cs_float) CPSOCTL((int32) value);
    pfield->value = value;

    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME)) {
      csound->Message(csound, "  midiKeyCps:      pfield: %3d  value: %3d\n",
                      pfield_index, (int32_t) pfield->value);
    }
    if (pmax < pfield_index) pmax = pfield_index;
  }
  else if (O->midiKeyOct) {
    int32_t pfield_index = O->midiKeyOct;
    CS_VAR_MEM* pfield = (pfields + pfield_index);
    cs_float value = (cs_float) ip->m_pitch;
    value = value / FL(12.0) + FL(3.0);
    pfield->value = value;
    if (UNLIKELY(O->msglevel & CS_WARNMSG)) {
      csound->Message(csound, "  midiKeyOct:      pfield: %3d  value: %3d\n",
                      pfield_index, (int32_t) pfield->value);
    }
    if (pmax < pfield_index) pmax = pfield_index;
  }
  else if (O->midiKeyPch) {
    int32_t pfield_index = O->midiKeyPch;
    CS_VAR_MEM* pfield = (pfields + pfield_index);
    cs_float value = (cs_float) ip->m_pitch;
    cs_double octave = 0;
    cs_double fraction = 0.0;
    value = value / FL(12.0) + FL(3.0);
    fraction = cs_modf(value, &octave);
    fraction *= 0.12;
    value = octave + fraction;
    pfield->value = value;
    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME)) {
      csound->Message(csound, "  midiKeyPch:      pfield: %3d  value: %3d\n",
                      pfield_index, (int32_t) pfield->value);
    }
    if (pmax < pfield_index) pmax = pfield_index;
  }
  if (O->midiVelocity) {
    int32_t pfield_index = O->midiVelocity;
    CS_VAR_MEM* pfield = (pfields + pfield_index);
    cs_float value = (cs_float) ip->m_veloc;
    pfield->value = value;
    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME)) {
      csound->Message(csound, "  midiVelocity:    pfield: %3d  value: %3d\n",
                      pfield_index, (int32_t) pfield->value);
    }
    if (pmax < pfield_index) pmax = pfield_index;
  }
  else if (O->midiVelocityAmp) {
    int32_t pfield_index = O->midiVelocityAmp;
    CS_VAR_MEM* pfield = (pfields + pfield_index);
    cs_float value = (cs_float) ip->m_veloc;
    value = value * value / FL(16239.0);
    value = value * csound->e0dbfs;
    pfield->value = value;
    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME)) {
      csound->Message(csound, "  midiVelocityAmp: pfield: %3d  value: %.3f\n",
                      pfield_index, pfield->value);
    }
    if (pmax < pfield_index) pmax = pfield_index;
  }

  /* Last, as in insert_new(). Of overlapping notes, the one that was turned
     on first will be turned off first as well. */
  ip->nxtolap = NULL;
  ip->actflg++;                         /* and mark the instr active */
  if (UNLIKELY(LOAD_LINK(*ipp) != NULL) && (O->msglevel & 0x400))
    csoundWarning(csound,
                  Str("MIDI note overlaps with key %d on same channel\n"),
                  (int32_t) mep->dat1);

  instance_list_lock(csound);
  if (UNLIKELY((prvp = *ipp) != NULL)) {          /*   if key currently activ */
    while (prvp->nxtolap != NULL)       /*   append to overlap list */
      prvp = prvp->nxtolap;
    PUBLISH(prvp->nxtolap, ip);
  }
  else
    PUBLISH(*ipp, ip);

  prvp = &csound->actanchor;            /* now splice into activ lst */
  while ((nxtp = prvp->nxtact) != NULL && nxtp->insno <= insno)
    prvp = nxtp;
  link_active_after(csound, ip, prvp);
  instance_list_unlock(csound);
#ifdef PARCS
  if (csound->oparms->numThreads > 1)
    (void)dag_publish_active_snapshot_locked(csound);
#endif

  EVTBLK evt = {0};
  if (pmax > 0) {
    evt.pcnt = pmax;
    evt.p = (cs_float *)csound->Calloc(csound, sizeof(cs_float) * (pmax + 1));
    for (int32_t i = 1; i <= pmax; i++)
      evt.p[i] = pfields[i].value;
  }

  link_live_instance(csound, ip);
  outer = note_init_enter(csound);
  const EVTBLK *event = evt.p != NULL ? &evt : NULL;
  error = csound->oparms->realtime ? realtime_init_pass(csound, ip, event) :
    init_pass(csound, ip, event);
  note_init_leave(outer);
  if(evt.p) csound->Free(csound, evt.p);
  initResult = instance_init_finish(csound, ip);
  ATOMIC_SET(ip->init_done, 0);
  if (initResult == INSTANCE_INIT_TURNOFF) {
    return error != 0 ? error : csound->inerrcnt;
  }

  if (UNLIKELY(csound->inerrcnt)) {
    if (csound->oparms->realtime)
      request_turnoff_unless_ended(csound, ip);
    else
      xturnoff_now(csound, ip);
    return csound->inerrcnt;
  }
  ip->tieflag = ip->reinitflag = 0;
  csound->tieflag = csound->reinitflag = 0;
  if (initResult == INSTANCE_INIT_COMPLETE && error == 0) {
#ifdef PARCS
    if (csound->oparms->numThreads > 1 &&
        dag_publish_active_snapshot_locked(csound) != CSOUND_SUCCESS) {
      csound->ErrorMsg(csound,
                       Str("cannot publish active chain snapshot for instr %d: "
                           "out of memory\n"), insno);
      if (csound->oparms->realtime)
        request_turnoff_unless_ended(csound, ip);
      else
        xturnoff_now(csound, ip);
      return CSOUND_MEMORY;
    }
#endif
    instance_publish_ready(csound, ip);
  }

  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME)) {
    char *name = csound->engineState.instrtxtp[insno]->insname;
    if (UNLIKELY(name))
      csound->Message(csound, Str("instr %s now active:\n"), name);
    else
      csound->Message(csound, Str("instr %d now active:\n"), insno);
    show_allocs(csound);
  }
  return 0;
}

static void show_allocs(CSOUND *csound)      /* debugging aid */
{
  INSTRTXT *txtp;
  INSDS   *p;

  csound->Message(csound, "insno\tinstanc\tnxtinst\tprvinst\tnxtact\t"
                  "prvact\tnxtoff\tactflg\tofftim\n");
  for (txtp = &(csound->engineState.instxtanchor);
       txtp != NULL;
       txtp = txtp->nxtinstxt)

    if ((p = txtp->instance) != NULL) {
      /*
       * On Alpha, we print pointers as pointers.  heh 981101
       * and now on all platforms (JPff)
       */
      do {
        csound->Message(csound, "%d\t%p\t%p\t%p\t%p\t%p\t%p\t%d\t%3.1f\n",
                        (int32_t) p->insno, (void*) p,
                        (void*) p->nxtinstance, (void*) p->prvinstance,
                        (void*) p->nxtact, (void*) p->prvact,
                        (void*) p->nxtoff, p->actflg, p->offtim);
      } while ((p = p->nxtinstance) != NULL);
    }
}

/* The chain of notes by the time they end. The init thread schedules a note
   while an opcode turns off another, or the same one, so the chain changes
   under the instance lock. A note is in it once at most, and leaves it when it
   is deactivated: it may be reused at once. */
static void unlink_note_end_locked(CSOUND *csound, INSDS *ip)
{
  INSDS **link = &csound->frstoff;

  /* an instance of the ugen API has no private data and does not end */
  if (ip->private_data == NULL || !ip->private_data->end_linked)
    return;
  while (*link != NULL && *link != ip)
    link = &(*link)->nxtoff;
  if (*link != NULL)
    *link = ip->nxtoff;
  ip->nxtoff = NULL;
  ip->private_data->end_linked = 0;
}

/* True if no other note ends before this one. */
static int32_t link_note_end_locked(CSOUND *csound, INSDS *ip)
{
  INSDS **link = &csound->frstoff;

  if (UNLIKELY(ip->private_data == NULL))
    return 0;
  unlink_note_end_locked(csound, ip);
  while (*link != NULL && (*link)->offtim <= ip->offtim)
    link = &(*link)->nxtoff;
  ip->nxtoff = *link;
  *link = ip;
  ip->private_data->end_linked = 1;
  return link == &csound->frstoff;
}

INSDS *take_first_note_end(CSOUND *csound)
{
  INSDS *ip;

  instance_list_lock(csound);
  ip = csound->frstoff;
  if (ip != NULL)
    unlink_note_end_locked(csound, ip);
  instance_list_unlock(csound);
  return ip;
}

/* When the first note to end does so, if there is one. */
int32_t first_note_end(CSOUND *csound, cs_double *time, cs_double *beat)
{
  int32_t found;

  instance_list_lock(csound);
  found = csound->frstoff != NULL;
  if (found) {
    *time = csound->frstoff->offtim;
    *beat = csound->frstoff->offbet;
  }
  instance_list_unlock(csound);
  return found;
}

/* IV - Feb 24 2006: check if this note already needs to be turned off */
/* the following comparisons must match those in sense_events() */
void expire_due_notes(CSOUND *csound)
{
  if (csound->oparms_.Beatmode)
    expire_notes(csound, engine_beat(csound) + (0.505 * csound->curBeat_inc), 1);
  else
    expire_notes(csound, (engine_time_samples(csound) +
                          (0.505 * csound->ksmps))/csound->esr, 0);
}

void deinit_pass(CSOUND *csound, INSDS *ip) {
  OPDS *dds = (OPDS *) ip;
  const char* op;
  while ((dds = dds->nxtd) != NULL) {
    int32_t error;

    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME)) {
      op = text_entry(&dds->optext->t)->opname;
      csound->Message(csound, "deinit %s:\n", op);
    }
    error = opcode_execution_invoke(csound, dds, dds->deinit,
                                    opcode_execution_phase(csound));
    if(error) {
      op = text_entry(&dds->optext->t)->opname;
      csound->ErrorMsg(csound, Str("%s deinit error\n"), op);
    }
  }
}

typedef enum {
  TURNOFF_NONE,
  TURNOFF_ALREADY_RELEASING,
  TURNOFF_RELEASE,
  TURNOFF_DEACTIVATE
} TURNOFF_DECISION;

static TURNOFF_DECISION instance_turnoff_claim(CSOUND *csound, INSDS *ip,
                                               int32_t allowRelease)
{
  TURNOFF_DECISION decision = TURNOFF_NONE;
  int32_t state;

  async_instance_lock(csound);
  state = ATOMIC_GET(ip->turnoff_pending);
  if ((state == INSTANCE_TURNOFF_REQUESTED ||
       state == INSTANCE_TURNOFF_FINALIZING) &&
      !allowRelease && ATOMIC_GET8(ip->turnoff_allow_release)) {
    /* A later immediate turnoff overrides a queued normal release. */
    ATOMIC_SET8(ip->turnoff_allow_release, 0);
    if (ATOMIC_GET(ip->init_running) == 0)
      opcode_native_creator_begin_turnoff(csound, ip);
    if (state == INSTANCE_TURNOFF_REQUESTED &&
        ATOMIC_GET(ip->init_running) == 0) {
      if (!opcode_native_creator_active(csound, ip)) {
        ATOMIC_SET(ip->turnoff_pending, INSTANCE_TURNOFF_FINALIZING);
        enqueue_init_turnoff_locked(csound, ip);
      }
    }
  }
  else if (state == INSTANCE_TURNOFF_NONE) {
    if (!instance_is_on(ip))
      decision = TURNOFF_NONE;          /* another thread has just ended it */
    else if (ATOMIC_GET(ip->init_running) > 0) {
      ATOMIC_SET8(ip->turnoff_allow_release, allowRelease);
      ATOMIC_SET(ip->turnoff_pending, INSTANCE_TURNOFF_REQUESTED);
    }
    else if (allowRelease && ATOMIC_GET8(ip->relesing))
      decision = TURNOFF_ALREADY_RELEASING;
    else if (allowRelease && ip->xtratim > 0)
      decision = TURNOFF_RELEASE;
    else if (opcode_native_creator_begin_turnoff(csound, ip)) {
      ATOMIC_SET8(ip->turnoff_allow_release, 0);
      ATOMIC_SET(ip->turnoff_pending, INSTANCE_TURNOFF_REQUESTED);
    }
    else
      decision = TURNOFF_DEACTIVATE;
  }
  if (decision != TURNOFF_NONE) {
    /* FINALIZING quarantines the instance until this thread has completed
       every active-chain and free-list update. */
    ATOMIC_SET(ip->turnoff_pending, INSTANCE_TURNOFF_FINALIZING);
    ATOMIC_SET8(ip->turnoff_allow_release, 0);
  }
  async_instance_unlock(csound);
  return decision;
}

static void instance_turnoff_complete(CSOUND *csound, INSDS *ip,
                                      int32_t deactivated)
{
  async_instance_lock(csound);
  if (ATOMIC_GET(ip->turnoff_pending) == INSTANCE_TURNOFF_FINALIZING) {
    if (ATOMIC_GET(ip->free_pending) && !ip->linked) {
      ATOMIC_SET(ip->turnoff_pending, deactivated ?
                 INSTANCE_TURNOFF_RECLAIM : INSTANCE_TURNOFF_FINALIZING);
      enqueue_init_turnoff_locked(csound, ip);
    }
    else
      ATOMIC_SET(ip->turnoff_pending, INSTANCE_TURNOFF_NONE);
    if(ATOMIC_GET(ip->turnoff_pending) == INSTANCE_TURNOFF_NONE)
      ATOMIC_SET8(ip->turnoff_allow_release, 0);
    if(!deactivated &&
       ATOMIC_GET(ip->turnoff_pending) == INSTANCE_TURNOFF_NONE) {
      opcode_native_creator_cancel_turnoff(csound, ip);
      if (ip->private_data != NULL && ip->private_data->ready) {
        ip->private_data->ready = 0;
        ATOMIC_SET(ip->init_done, 1);
      }
    }
  }
  async_instance_unlock(csound);
}

void instance_native_callbacks_finished(CSOUND *csound, INSDS *ip)
{
  async_instance_lock(csound);
  if(ATOMIC_GET(ip->turnoff_pending) == INSTANCE_TURNOFF_REQUESTED &&
     ATOMIC_GET(ip->init_running) == 0 &&
     (ATOMIC_GET8(ip->turnoff_allow_release) ||
      !opcode_native_creator_active(csound, ip))) {
    ATOMIC_SET(ip->init_done, 0);
    ATOMIC_SET(ip->turnoff_pending, INSTANCE_TURNOFF_FINALIZING);
    enqueue_init_turnoff_locked(csound, ip);
  }
  async_instance_unlock(csound);
}

#define DEACT_LOCAL_STACK_SIZE 64

typedef enum {
  DEACT_ENTER,
  DEACT_AFTER_UDO,
  DEACT_AFTER_SUBINSTR
} DEACT_STAGE;

typedef struct {
  INSDS *ip;
  DEACT_STAGE stage;
  int32_t completeTurnoff;
} DEACT_FRAME;

static DEACT_FRAME *deact_grow_stack(CSOUND *csound, DEACT_FRAME *stack,
                                     DEACT_FRAME *localStack,
                                     size_t frameCount, size_t *capacity)
{
  DEACT_FRAME *grown;
  size_t newCapacity;

  if (UNLIKELY(*capacity > SIZE_MAX / 2 ||
               *capacity * 2 > SIZE_MAX / sizeof(DEACT_FRAME))) {
    csound->Die(csound, "%s\n", Str("deact: traversal depth overflow"));
    return stack;
  }

  newCapacity = *capacity * 2;
  if (stack == localStack) {
    grown = (DEACT_FRAME *) csound->Malloc(
      csound, newCapacity * sizeof(DEACT_FRAME));
    if (LIKELY(grown != NULL))
      memcpy(grown, localStack, frameCount * sizeof(DEACT_FRAME));
  }
  else {
    grown = (DEACT_FRAME *) csound->ReAlloc(
      csound, stack, newCapacity * sizeof(DEACT_FRAME));
  }

  if (UNLIKELY(grown == NULL)) {
    csound->Die(csound, "%s\n", Str("deact: could not grow traversal stack"));
    return stack;
  }
  *capacity = newCapacity;
  return grown;
}

/* A note that ends counts for its instrument no more, once. */
static void uncount_note(CSOUND *csound, INSDS *ip)
{
  cs_float load = FL(0.0);
  instance_list_lock(csound);
  if (!note_is_over(ip)) {
    /* An instance created by a handle (including a failed play) never
       reserved a score slot or CPU load. It still needs the over flag. */
    if (ip->linked) {
      INSTRTXT *counting = counting_definition_locked(csound, ip);
      PERF_ATOMIC_ADD(counting->active, -1);
      if (ip->xtratim > 0 && ip->relesing)
        PERF_ATOMIC_ADD(counting->pending_release, -1);
      load = counting->cpuload;
    }
    if (ip->private_data != NULL)
      ATOMIC_SET(ip->private_data->over, 1);
  }
  instance_list_unlock(csound);
  subtract_cpu_power(csound, load);
}

/* Whether another thread renders a note that this one is about to deactivate,
   and still uses what that would close or free. No block that starts from here
   on renders it. The note is then over, but the performance deactivates it
   between two blocks. Call it with the turnoff claimed, and leave that so if it
   gives 1. */
static int32_t put_off_deactivation(CSOUND *csound, INSDS *ip)
{
  ATOMIC_SET(ip->init_done, 0);
  if (!note_is_rendered(csound, ip) || opcode_execution_renders(csound, ip))
    return 0;
  uncount_note(csound, ip);
  async_instance_lock(csound);
  enqueue_init_turnoff_locked(csound, ip);
  async_instance_unlock(csound);
  return 1;
}

/* unlink single instr from activ chain */
/*      and mark it inactive            */
static void deact_internal(CSOUND *csound, INSDS *ip)
{
  DEACT_FRAME localStack[DEACT_LOCAL_STACK_SIZE];
  DEACT_FRAME *stack = localStack;
  size_t capacity = DEACT_LOCAL_STACK_SIZE;
  size_t frameCount = 1;

  localStack[0].ip = ip;
  localStack[0].stage = DEACT_ENTER;
  localStack[0].completeTurnoff = 0;

  /* Store the recursive continuations explicitly while preserving their
     original cleanup order. Ordinary chains remain in localStack. */
  while (frameCount > 0) {
    DEACT_FRAME *frame = &stack[frameCount - 1];
    INSDS *current = frame->ip;

    switch (frame->stage) {
    case DEACT_ENTER: {
      UOPCODE *udo;

      opcode_native_creator_end(csound, current);
      deinit_pass(csound, current);
      instance_outputs_cancel(csound, current);
      uncount_note(csound, current);

      frame->stage = DEACT_AFTER_UDO;
      if (current->opcod_deact == NULL)
        continue;

      udo = (UOPCODE *) current->opcod_deact;
      /* A reinit of the UDO still queued or running on the realtime init
         thread uses these buffers. Its caller's next init, or the reset,
         frees them then. */
      if (udo->ip == NULL || ATOMIC_GET(udo->ip->init_running) == 0)
        free_user_opcode_buffers(csound, udo);

      if (udo->ip == NULL || !instance_is_on(udo->ip) ||
          instance_turnoff_claim(csound, udo->ip, 0) !=
            TURNOFF_DEACTIVATE)
        continue;
      if (UNLIKELY(frameCount == capacity))
        stack = deact_grow_stack(csound, stack, localStack, frameCount,
                                 &capacity);
      stack[frameCount].ip = udo->ip;
      stack[frameCount].stage = DEACT_ENTER;
      stack[frameCount].completeTurnoff = 1;
      frameCount++;
      break;
    }
    case DEACT_AFTER_UDO: {
      SUBINST *subinstr;

      if (current->opcod_deact != NULL) {
        UOPCODE *udo = (UOPCODE *) current->opcod_deact;
        udo->h.perf = (SUBR) useropcd;
        PUBLISH(current->opcod_deact, NULL);
        PUBLISH(udo->ip, NULL);
      }

      frame->stage = DEACT_AFTER_SUBINSTR;
      if (current->subins_deact == NULL)
        continue;

      subinstr = (SUBINST *) current->subins_deact;
      if (subinstr->ip == NULL || !instance_is_on(subinstr->ip) ||
          instance_turnoff_claim(csound, subinstr->ip, 0) !=
            TURNOFF_DEACTIVATE)
        continue;
      if (UNLIKELY(frameCount == capacity))
        stack = deact_grow_stack(csound, stack, localStack, frameCount,
                                 &capacity);
      stack[frameCount].ip = subinstr->ip;
      stack[frameCount].stage = DEACT_ENTER;
      stack[frameCount].completeTurnoff = 1;
      frameCount++;
      break;
    }

    case DEACT_AFTER_SUBINSTR: {
      int32_t closeFiles = 0;
      INSDS *nxtp;

      /* Native object deinit may still use this note's entries. Its owner
         pin keeps the entries active until an inactive instance is reused. */
      if (!instance_has_async_refs(current))
        reset_instance_variables(current);

      if (current->subins_deact != NULL) {
        SUBINST *subinstr = (SUBINST *) current->subins_deact;
        subinstr->ip = NULL;
        current->subins_deact = NULL;
      }

      if (UNLIKELY(csoundGetDebug(csound) & DEBUG_RUNTIME)) {
        char *name = current->instr->insname;
        if (UNLIKELY(name))
          csound->Message(csound, Str("removed instance of instr %s\n"),
                          name);
        else
          csound->Message(csound, Str("removed instance of instr %d\n"),
                          current->insno);
      }

      if (ATOMIC_GET8(current->actflg) != 0) {
        instance_list_lock(csound);
        if (current->prvact) {
          nxtp = current->nxtact;
          PUBLISH(current->prvact->nxtact, nxtp);
          if (nxtp != NULL)
            nxtp->prvact = current->prvact;
        }
        current->prvact = NULL;
        if (current->private_data != NULL)
          ATOMIC_SET(current->private_data->over, 0);
        unlink_note_end_locked(csound, current);
        instance_list_unlock(csound);
        /* A render callback may have retained this successor before turnoff.
           Keep it until the node can be reused in a later render interval. */
        ATOMIC_SET(current->retired_epoch,
                   ATOMIC_GET(csound->performance_epoch));
        async_instance_lock(csound);
        ATOMIC_SET(current->init_done, 0);
        ATOMIC_SET8(current->actflg, 0);
        closeFiles = current->fdchp != NULL &&
          !instance_has_async_refs(current);
        async_instance_unlock(csound);
        /* Finish synchronous file cleanup before publishing this instance to
           the free list. The realtime init thread may reuse it at once. */
        if (closeFiles)
          fdchclose(csound, current);
        if (current->linked) {
          INSTRTXT *tp = current->instr;
          instance_list_lock(csound);
          unlink_live_instance_locked(current);
          if (tp->opcode_info != NULL ||
              csound->engineState.instrtxtp[current->insno] == tp) {
            current->nxtinactive = tp->act_instance;
            tp->act_instance = current;
          }
          instance_list_unlock(csound);
        }
      }

      /* An already inactive, unlinked instance is not published above. */
      if (!current->linked && current->fdchp != NULL &&
          !instance_has_async_refs(current))
        fdchclose(csound, current);
      if (csound->oparms->numThreads > 1) {
        PERF_ATOMIC_ADD(csound->dag_changed, 1);
      }
      if (frame->completeTurnoff)
        instance_turnoff_complete(csound, current, 1);
      frameCount--;
      break;
    }
    }
  }

  if (stack != localStack)
    csound->Free(csound, stack);
}

static void deact(CSOUND *csound, INSDS *ip)
{
  if (ATOMIC_GET8(ip->actflg) == 0)
    return;
  if (instance_turnoff_claim(csound, ip, 0) != TURNOFF_DEACTIVATE)
    return;
  deact_internal(csound, ip);
  instance_turnoff_complete(csound, ip, 1);
}

/* Turn off a particular insalloc, also remove from list of active */
/* MIDI notes. Allows for releasing if ip->xtratim > 0. */
/* Gives 1 if the end of the note is put off, and its claim with it. */
static int32_t xturnoff_internal(CSOUND *csound, INSDS *ip, TURNOFF_MODE mode)
{
  MCHNBLK *chn;
  TURNOFF_DECISION decision;
  int32_t completeClaim = mode != TURNOFF_FORCE_DEACTIVATE;
  int32_t first = 0;

  if (mode == TURNOFF_CLAIM && !instance_is_on(ip))
    return 0;
  /* The init thread may be linking a new note into either chain. The claim is
     made under the lock too, for a reinit (instance_reinit_begin). */
  instance_list_lock(csound);
  if (mode == TURNOFF_CLAIM)
    decision = instance_turnoff_claim(csound, ip, 1);
  else if (mode == TURNOFF_PENDING_RELEASE)
    decision = TURNOFF_RELEASE;
  else if (mode == TURNOFF_PENDING_ALREADY_RELEASING)
    decision = TURNOFF_ALREADY_RELEASING;
  else
    decision = TURNOFF_DEACTIVATE;
  if (decision == TURNOFF_NONE) {
    instance_list_unlock(csound);
    return 0;
  }
  if (decision == TURNOFF_ALREADY_RELEASING) {
    /* Nothing to do, but its end may have come while this had the claim, and
       could not end it: it is tried again. */
    if (ip->prvact != NULL && ip->private_data != NULL &&
        !ip->private_data->end_linked)
      link_note_end_locked(csound, ip);
    if (completeClaim)
      instance_turnoff_complete(csound, ip, 0);
    instance_list_unlock(csound);
    return 0;
  }

  chn = ip->m_chnbp;
  if (chn != NULL) {                    /* if this was a MIDI note */
    INSDS *prvip;
    prvip = chn->kinsptr[ip->m_pitch];  /*    remov from activ lst */
    if (ip->m_sust && chn->ksuscnt)
      chn->ksuscnt--;
    ip->m_sust = 0;                     /* force turnoff even if sustaining */
    if (prvip != NULL) {
      if (prvip == ip)
        PUBLISH(chn->kinsptr[ip->m_pitch], ip->nxtolap);
      else {
        while (prvip != NULL && prvip->nxtolap != ip)
          prvip = prvip->nxtolap;
        if (prvip != NULL)
          PUBLISH(prvip->nxtolap, ip->nxtolap);
      }
    }
  }
  /* remove from schedoff chain first if finite duration */
  unlink_note_end_locked(csound, ip);
  /* if extra time needed: schedoff at new time */
  if (decision == TURNOFF_RELEASE) {
    set_xtratim(csound, ip);
    first = link_note_end_locked(csound, ip);
    /* This note can expire at once. Release ownership, before another thread
       finds it in the chain, so that its deactivation can claim it. */
    if (completeClaim)
      instance_turnoff_complete(csound, ip, 0);
  }
  instance_list_unlock(csound);
  if (decision == TURNOFF_RELEASE) {
    if (first)
      expire_due_notes(csound);
  }
  else {
    /* no extra time needed: deactivate immediately */
    if (put_off_deactivation(csound, ip))
      return 1;
    if (mode == TURNOFF_FORCE_DEACTIVATE) {
      /* An envelope can still be using the release duration until the
         renderer has let go. A deferred note was already uncounted. */
      instance_list_lock(csound);
      if (!note_is_over(ip) && ip->linked && ip->xtratim > 0 && ip->relesing)
        PERF_ATOMIC_ADD(counting_definition_locked(csound, ip)->pending_release, -1);
      ip->xtratim = 0;
      ATOMIC_SET8(ip->relesing, 0);
      instance_list_unlock(csound);
    }
    deact_internal(csound, ip);
    if (csound->oparms->numThreads > 1) {
      PERF_ATOMIC_ADD(csound->dag_changed, 1);
    }
    if (completeClaim)
      instance_turnoff_complete(csound, ip, 1);
  }
  return 0;
}

void xturnoff(CSOUND *csound, INSDS *ip)  /* turnoff a particular insalloc  */
{                                         /* called by inexclus on ctrl 111 */
  xturnoff_internal(csound, ip, TURNOFF_CLAIM);
}

/* Turn off instrument instance immediately, without releasing. */
/* Removes alloc from list of active MIDI notes. */
static void xturnoff_now_internal(CSOUND *csound, INSDS *ip, int32_t force)
{
  if (!force) {
    if (!instance_is_on(ip))
      return;
    /* A thread putting a note in release holds the claim under this lock. */
    instance_list_lock(csound);
    TURNOFF_DECISION decision = instance_turnoff_claim(csound, ip, 0);
    instance_list_unlock(csound);
    if (decision != TURNOFF_DEACTIVATE)
      return;
  }
  if (!xturnoff_internal(csound, ip, TURNOFF_FORCE_DEACTIVATE) && !force)
    instance_turnoff_complete(csound, ip, 1);
}

void xturnoff_now(CSOUND *csound, INSDS *ip)
{
  xturnoff_now_internal(csound, ip, 0);
}

/* Whether the modes of turnoff2 pick a note. Its init may still be setting
   its end on another thread. */
int32_t turnoff_selects(CSOUND *csound, INSDS *ip, int32_t insno, cs_float p1,
                        int32_t mode, int32_t allow_release)
{
  int32_t selects;
  if (ip->insno != insno || !instance_is_on(ip))
    return 0;
  instance_list_lock(csound);
  selects = !note_is_over(ip) && !((mode & 8) && ip->offtim >= 0.0) &&
    !((mode & 4) && ip->p1.value != p1) &&
    !(allow_release && ip->relesing);
  instance_list_unlock(csound);
  return selects;
}

/* Shared by turnoff2 and the synchronous and queued kill paths.
   Matches can be separated by any number of other instruments. */
void xturnoff_instance(CSOUND *csound, cs_float instr, int32_t insno, INSDS *ip,
                       int32_t mode, int32_t allow_release)
{
  INSDS *next, *selected = NULL;
  int32_t which = mode & 3;
  for (; ip != NULL; ip = next) {
    /* Either turnoff can unlink the current note. */
    next = LOAD_LINK(ip->nxtact);
    if (!turnoff_selects(csound, ip, insno, instr, mode, allow_release))
      continue;
    if (which != 0)
      selected = select_by_age(selected, ip, which);
    else if (allow_release)
      xturnoff(csound, ip);
    else
      xturnoff_now(csound, ip);
  }
  if (selected != NULL) {
    if (allow_release)
      xturnoff(csound, selected);
    else
      xturnoff_now(csound, selected);
  }
}

void free_instr_var_memory(CSOUND* csound, INSDS* ip) {
  INSTRTXT* instrDef = ip->instr;
  CS_VAR_POOL* pool = instrDef->varPool;
  CS_VARIABLE* current = pool->head;

  if (ip->lclbas == NULL) {
    // This seems to be the case when freeing instr 0...
    return;
  }

  while (current != NULL) {
    const CS_TYPE* varType = current->varType;
    if (varType->freeVariableMemory != NULL) {
      varType->freeVariableMemory(csound,
                                  ip->lclbas + current->memBlockIndex);
    }
    current = current->next;
  }
}

/* free all inactive instr spaces */
void free_inactive_instances(CSOUND *csound)
{
  INSTRTXT  *txtp;
  INSDS     *ip, *nxtip, *prvip, **prvnxtloc, *pending;
  INSDS     *reclaim = NULL, *reclaim_tail = NULL;
  int32_t       cnt = 0;

  /* Detach reclaimable instances while holding the instance-list lock, then
     release files and memory after that lock is released. A caller may still
     serialize the surrounding section transition with alloc_spinlock. */
#ifdef PARCS
  if (csound->oparms->numThreads > 1 &&
      dag_publish_active_snapshot_locked(csound) != CSOUND_SUCCESS &&
      dag_load_active_snapshot(csound) != NULL)
    return;
#endif
  instance_list_lock(csound);
  for (txtp = &(csound->engineState.instxtanchor);
       txtp != NULL;  txtp = txtp->nxtinstxt) {
    pending = NULL;
    if ((ip = txtp->instance) != NULL) {        /* if instance exists */

      prvip = NULL;
      prvnxtloc = &txtp->instance;
      do {
        if (instance_is_reclaimable_locked(csound, ip)) {
          cnt++;
          instance_registry_remove_locked(csound, ip);
          if ((nxtip = ip->nxtinstance) != NULL)
            nxtip->prvinstance = prvip;
          *prvnxtloc = nxtip;
          /* Preserve the original INSTRTXT traversal order. An owning
             instrument's AUXCH chain can contain descriptors embedded in a
             nested UDO instance, so reversing this list would free the
             descriptor storage before auxchfree() follows the chain. */
          ip->nxtinstance = NULL;
          if (reclaim_tail != NULL)
            reclaim_tail->nxtinstance = ip;
          else
            reclaim = ip;
          reclaim_tail = ip;
        }
        else {
          /* A pause or queued reinit can clear actflg on a live note. */
          if (!ATOMIC_GET8(ip->actflg) && ip->linked &&
              ip->private_data->prev_live == NULL) {
            ip->nxtinactive = pending;
            pending = ip;
          }
          prvip = ip;
          prvnxtloc = &ip->nxtinstance;
        }
      }
      while ((ip = *prvnxtloc) != NULL);
    }

    /* IV - Oct 31 2002 */
    if (!txtp->instance)
      txtp->lst_instance = NULL;              /* find last alloc */
    else {
      ip = txtp->instance;
      while (ip->nxtinstance) ip = ip->nxtinstance;
      txtp->lst_instance = ip;
    }

    txtp->act_instance = pending;
  }
  instance_list_unlock(csound);

  while (reclaim != NULL) {
    ip = reclaim;
    reclaim = reclaim->nxtinstance;
    if (ip->opcod_iobufs && ip->insno > csound->engineState.maxinsno)
      csound->Free(csound, ip->opcod_iobufs);
    if (ip->fdchp != NULL)
      fdchclose(csound, ip);
    if (ip->auxchp != NULL)
      auxchfree(csound, ip);
    free_instr_var_memory(csound, ip);
    free_instance_variables(csound, ip);
    instance_outputs_cancel(csound, ip);
    csound->Free(csound, (char *) ip);
  }
  /* check current items in deadpool to see if they need deleting */
  {
    int32_t i;
    for (i=0; i < csound->dead_instr_no; i++) {
      if (csound->dead_instr_pool[i] != NULL) {
        if (!definition_in_use(csound, csound->dead_instr_pool[i])) {
          if (free_instrtxt(csound, csound->dead_instr_pool[i]) == 0)
            csound->dead_instr_pool[i] = NULL;
        }
      }
    }
  }
  if (UNLIKELY(cnt)) {
    if(csound->oparms->msglevel ||csoundGetDebug(csound) & DEBUG_RUNTIME)
      csound->Message(csound, Str("inactive allocs returned to freespace\n"));
  }
}

/* Publish the context and its error together when callbacks run in parallel. */
static void opcode_error_message(CSOUND *csound, const char *header,
                                 const char *format, va_list args)
{
  char message[MAX_MESSAGE_STR];
  size_t prefix = strlen(header);
  va_list copy;
  memcpy(message, header, prefix);
  va_copy(copy, args);
  int32_t length = vsnprintf(message + prefix, sizeof(message) - prefix,
                             format, copy);
  va_end(copy);
  if (UNLIKELY(length >= 0 && (size_t)length >= sizeof(message) - prefix)) {
    size_t size = prefix + (size_t)length + 1;
    char *complete = csound->Malloc(csound, size);
    memcpy(complete, header, prefix);
    vsnprintf(complete + prefix, size - prefix, format, args);
    csound->MessageS(csound, CSOUNDMSG_ERROR, "%s", complete);
    csound->Free(csound, complete);
  }
  else {
    if (UNLIKELY(length < 0))
      message[prefix] = '\0';
    csound->MessageS(csound, CSOUNDMSG_ERROR, "%s", message);
  }
}

int32_t csoundInitError(CSOUND *csound, const char *s, ...)
{
  va_list args;
  INSDS   *ip;
  char    buf[512];

  OPCODE_EXECUTION *execution = opcode_execution_of(csound);
  OPDS *ids = CSOUND_INIT_OP(csound);
  OPCODE_PHASE phase = opcode_execution_phase(csound);

  if (UNLIKELY(ids == NULL || ids->optext == NULL)) {
    va_start(args, s);
    opcode_error_message(csound, Str("\nINIT ERROR: "), s, args);
    va_end(args);
    csound->LongJmp(csound, 1);
  }
  if (phase != OPCODE_INIT)
    csoundErrorMsg(csound, Str("InitError in wrong mode %d\n"), phase);
  /* IV - Oct 16 2002: check for subinstr and user opcode */
  ip = ids->insdshead;
  if (ip->opcod_iobufs) {
    OPCODINFO *op = ((OPCOD_IOBUFS*) ip->opcod_iobufs)->opcode_info;
    /* find top level instrument instance */
    do {
      ip = ((OPCOD_IOBUFS*) ip->opcod_iobufs)->parent_ip;
    } while (ip->opcod_iobufs);
    if (op)
      snprintf(buf, 512, Str("\nINIT ERROR in instr %d (opcode %s) line %d: "),
               ip->insno, op->name, ids->optext->t.linenum);
    else
      snprintf(buf, 512, Str("\nINIT ERROR in instr %d (subinstr %d) line %d: "),
               ip->insno, ids->insdshead->insno,
               ids->optext->t.linenum);
  }
  else
    snprintf(buf, 512, Str("\nINIT ERROR in instr %d (opcode %s) line %d: "),
             ip->insno, ids->optext->t.oentry->opname, ids->optext->t.linenum);
  va_start(args, s);
  opcode_error_message(csound, buf, s, args);
  va_end(args);
  do_baktrace(csound, ids->optext->t.locn);
  if (ids->optext->t.opcod != NULL)
    print_opcall(csound, &(ids->optext->t));
  return execution != NULL && execution->reinit != NULL
           ? ++execution->reinit->errors : ++csound->inerrcnt;
}

int32_t csoundPerfError(CSOUND *csound, OPDS *h, const char *s, ...)
{
  va_list args;
  char    buf[512];
  INSDS *ip = h != NULL ? h->insdshead : NULL;
  TEXT *t = h != NULL && h->optext != NULL ? &h->optext->t : NULL;
  OPCODE_PHASE phase = opcode_execution_phase(csound);
  if (phase != OPCODE_PERF)
    csoundErrorMsg(csound, Str("PerfError in wrong mode %d\n"), phase);
  if (ip == NULL || t == NULL) {
    va_start(args, s);
    opcode_error_message(csound, Str("PERF ERROR: "), s, args);
    va_end(args);
    PERF_ATOMIC_ADD(csound->perferrcnt, 1);
    return PERF_ATOMIC_GET(csound->perferrcnt);
  }
  if (ip->opcod_iobufs) {
    int32_t child = ip->insno;
    OPCODINFO *op = ((OPCOD_IOBUFS*) ip->opcod_iobufs)->opcode_info;

    /* find top level instrument instance */
    do {
      ip = ((OPCOD_IOBUFS*) ip->opcod_iobufs)->parent_ip;
    } while (ip->opcod_iobufs);
    if (op) {
      snprintf(buf, 512, Str("PERF ERROR in instr %d (opcode %s) line %d: "),
               ip->insno, op->name, t->linenum);
    }
    else
      snprintf(buf, 512, Str("PERF ERROR in instr %d (subinstr %d) line %d: "),
               ip->insno, child, t->linenum);
  }
  else{
    const OENTRY *entry = text_entry(t);
    const char *opname = t->opcod != NULL ? t->opcod : entry != NULL
                                                 ? entry->opname : "?";
    char *name = strip_extension(csound, opname);
    snprintf(buf, 512, Str("PERF ERROR in instr %d (opcode %s) line %d: "),
             ip->insno, name, t->linenum);
   csound->Free(csound, name);
  }
  va_start(args, s);
  opcode_error_message(csound, buf, s, args);
  va_end(args);
  if (t->opcod != NULL)
    print_opcall(csound, t);
  csoundErrorMsg(csound, "%s",  Str("...event aborted\n"));
  PERF_ATOMIC_ADD(csound->perferrcnt, 1);
#ifdef PARCS
  if (csound->multiThreadedThreadInfo != NULL) {
    /* Keep the active and turnoff lists out of worker callbacks. */
    request_turnoff_unless_ended(csound, ip);
    PERF_ATOMIC_SET(csound->parcs_perf_error, 1);
  } else
#endif
    xturnoff_now(csound, ip);
  return PERF_ATOMIC_GET(csound->perferrcnt);                /* contin from there */
}

/* unlink expired notes from activ chain */
/*      and mark them inactive           */
/*    close any files in each fdchain    */
static void expire_notes(CSOUND *csound, cs_double end, int32_t beats)
{
  int32_t expired = 0;

  for (;;) {
    INSDS *ip;
    int32_t ends = 0;

    instance_list_lock(csound);
    ip = csound->frstoff;
    if (ip == NULL || (beats ? ip->offbet : ip->offtim) > end) {
      instance_list_unlock(csound);
      break;
    }
    unlink_note_end_locked(csound, ip);
    /* IV - Nov 30 2002: */
    /*   allow extra time for finite length (p3 > 0) score notes */
    if (!ip->relesing && ip->xtratim) {
      set_xtratim(csound, ip);          /* enter release stage */
      link_note_end_locked(csound, ip);
    }
    /* If another thread has claimed the note, that one ends it, or puts it back
       in the chain. */
    else
      ends = instance_is_on(ip) &&
        instance_turnoff_claim(csound, ip, 0) == TURNOFF_DEACTIVATE;
    instance_list_unlock(csound);
    if (ends && !put_off_deactivation(csound, ip)) {
      /* IV - Sep 5 2002: also deactivates subinstrument instances */
      deact_internal(csound, ip);
      instance_turnoff_complete(csound, ip, 1);
    }
    expired = 1;
  }
  if (UNLIKELY(expired && (csoundGetDebug(csound) & DEBUG_RUNTIME))) {
    csound->Message(csound, beats ? "deactivated all notes to beat %7.3f\n" :
                                    "deactivated all notes to time %7.3f\n", end);
    csound->Message(csound, "frstoff = %p\n", (void*) csound->frstoff);
  }
}

static int32_t find_label_mem_offset(CSOUND* csound, INSTRTXT* ip, char* labelName) {
  IGN(csound);
  OPTXT* optxt = (OPTXT*) ip;
  int32_t offset = 0;

  while ((optxt = optxt->nxtop) != NULL) {
    TEXT* t = &optxt->t;
    if (strcmp(t->oentry->opname, "$label") == 0 &&
        strcmp(t->opcod, labelName) == 0) {
      break;
    }
    offset += t->oentry->dsblksiz;
  }

  return offset;
}

/* create instance of an instr template */
/* allocates and sets up all pntrs      */
/**
 * Set up argument pointers (argpp) for a single opcode.
 * This can be called during initial instantiation or to reinitialize
 * argument pointers for reused instrument instances.
 */
static void setup_opcode_argpp(
  CSOUND *csound, OPDS *opds, TEXT *ttp,
  const OENTRY *ep, INSDS *ip, INSTRTXT *tp,
  cs_float *lclbas, CS_VAR_MEM *lcloffbas,
  char *opMemStart
) {
    cs_float **argpp;
    ARG *arg;
    int n;
    int argStringCount;

    if (ep->useropinfo == NULL)
      argpp = (cs_float **) ((char *) opds + sizeof(OPDS));
    else          /* user defined opcodes are a special case */
    {
      argpp = &(((UOPCODE *) ((char *) opds))->ar[0]);
      ((UOPCODE *) ((char *) opds))->copies = UDO_COPIES_UNKNOWN;
    }

    /* Set up output arguments */
    arg = ttp->outArgs;
    for (n = 0; arg != NULL; n++) {
      cs_float *fltp;
      CS_VARIABLE* var = (CS_VARIABLE*)arg->argPtr;
      if (arg->type == ARG_GLOBAL || arg->type == ARG_LOCAL) {
        if (arg->type == ARG_LOCAL) {
          if (UNLIKELY(var == NULL)) {
            csound->Die(csound,
                        Str("setup_opcode_argpp:"
                            " NULL local variable pointer for out-arg of %s\n"),
                        ep->opname ? ep->opname : "(null)");
          } else {
            fltp = lclbas + var->memBlockIndex;
          }
        } else fltp = &(var->memBlock->value);

        if (arg->structPath != NULL) {
          char* path = csoundStrdup(csound, arg->structPath);
          char *next, *th;

          next = cs_strtok_r(path, ".", &th);
          while (next != NULL) {
            const CS_TYPE* type = csoundGetTypeForArg(fltp);
            CS_STRUCT_VAR* structVar = (CS_STRUCT_VAR*)fltp;
            CONS_CELL* members = type->members;
            int32_t i = 0;
            int32_t found = 0;
            while(members != NULL) {
              CS_VARIABLE* member = (CS_VARIABLE*)members->value;
              if (!strcmp(member->varName, next)) {
                fltp = &(structVar->members[i]->value);
                found = 1;
                break;
              }
              i++;
              members = members->next;
            }
            if (!found) {
              csound->Die(csound,
                Str("setup_opcode_argpp: struct member '%s' not found in structPath '%s' for %s\n"),
                next, arg->structPath, ep->opname ? ep->opname : "(null)");
              csound->Free(csound, path);
            }
            next = cs_strtok_r(NULL, ".", &th);
          }
          csound->Free(csound, path);
        }
      }
      else if (arg->type == ARG_PFIELD) {
        CS_VAR_MEM* pfield = lcloffbas + arg->index;
        fltp = &(pfield->value);
      }
      else {
        csound->Die(csound,
          Str("setup_opcode_argpp: Unhandled argument type (%d) for out-arg of %s\n"),
          arg->type,
          ep->opname ? ep->opname : "(null)");
      }
      argpp[n] = fltp;
      arg = arg->next;
    }

    for (argStringCount = args_required(LOAD_LINK(ep->outypes)); n < argStringCount; n++) {
      argpp[n] = NULL;
    }

    /* Set up input arguments */
    arg = ttp->inArgs;
    ip->lclbas = lclbas;
    int providedIn = 0;
    for (; arg != NULL; n++, arg = arg->next, providedIn++) {
      if (arg->type == ARG_CONSTANT) {
        CS_VAR_MEM *varMem = (CS_VAR_MEM*)arg->argPtr;
        argpp[n] = &varMem->value;
      }
      else if (arg->type == ARG_STRING) {
        argpp[n] = (cs_float*)(arg->argPtr);
      }
      else if (arg->type == ARG_PFIELD) {
        CS_VAR_MEM* pfield = lcloffbas + arg->index;
        argpp[n] = &(pfield->value);
      }
      else if (arg->type == ARG_LOCAL || arg->type == ARG_GLOBAL){
        CS_VARIABLE* var = (CS_VARIABLE*)(arg->argPtr);
        argpp[n] = arg->type == ARG_LOCAL ?
          lclbas + var->memBlockIndex :
          &(var->memBlock->value);

        if (arg->structPath != NULL) {
          char* path = csoundStrdup(csound, arg->structPath);
          char *next, *th;
          cs_float* fltp = argpp[n];
          next = cs_strtok_r(path, ".", &th);
          while (next != NULL) {
            const CS_TYPE* type = csoundGetTypeForArg(fltp);
            CS_STRUCT_VAR* structVar = (CS_STRUCT_VAR*)fltp;
            if (type == NULL || structVar == NULL || structVar->members == NULL)
              break;
            CONS_CELL* members = type->members;
            int32_t i = 0;
            while(members != NULL) {
              CS_VARIABLE* member = (CS_VARIABLE*)members->value;
              if (!strcmp(member->varName, next)) {
                fltp = &(structVar->members[i]->value);
                break;
              }
              i++;
              members = members->next;
            }
            next = cs_strtok_r(NULL, ".", &th);
          }
          argpp[n] = fltp;
          csound->Free(csound, path);
        }
      }
      else if (arg->type == ARG_LABEL) {
        argpp[n] = (cs_float*)(opMemStart +
                            find_label_mem_offset(csound, tp, (char*)arg->argPtr));
      }
      else {
        argpp[n] = (cs_float*)(opMemStart +
                    ((TEXT*)arg->argPtr)->inArgCount * sizeof(cs_float *));
      }
    }
}


/**
 * Reinitialize all argument pointers for opcodes in an instrument instance.
 * This should be called when reusing a UDO instance to ensure argpp pointers
 * are fresh and not stale from previous usage.
 */
static void csoundReinitInstrumentArgpp(CSOUND *csound, INSDS *ip)
{
    INSTRTXT *tp = ip->instr;
    OPTXT *optxt = (OPTXT*)tp;
    OPDS *opds;
    char *nxtopds;
    cs_float *lclbas = ip->lclbas;
    CS_VAR_MEM *lcloffbas = (CS_VAR_MEM*)&ip->p0;

    /* Calculate opcode memory start */
    char *opMemStart = (char*) lclbas + tp->varPool->poolSize +
        (tp->varPool->varCount * CS_FLOAT_ALIGN(CS_VAR_TYPE_OFFSET));

    nxtopds = opMemStart;

    /* Iterate through all opcodes and reinit their argpp */
    while ((optxt = optxt->nxtop) != NULL) {
        TEXT *ttp = &optxt->t;
        OENTRY *ep = ttp->oentry;

        if (UNLIKELY(ep == NULL || ep->opname == NULL)) {
            continue;
        }

        opds = (OPDS*) nxtopds;
        nxtopds += ep->dsblksiz;

        if (UNLIKELY(strcmp(ep->opname, "endin") == 0 || strcmp(ep->opname, "endop") == 0))
            break;

        if (UNLIKELY(strcmp(ep->opname, "pset") == 0 || strcmp(ep->opname, "$label") == 0))
            continue;

        /* Reinit argpp for this opcode */
        setup_opcode_argpp(csound, opds, ttp, ep, ip, tp, lclbas, lcloffbas, opMemStart);
    }
}

static CS_VAR_MEM *instance_local_memory(const CS_VARIABLE *var, cs_float *lclbas)
{
  char *value = (char *)(lclbas + var->memBlockIndex);
  return (CS_VAR_MEM *)(value - CS_VAR_TYPE_OFFSET);
}

static void initialize_instance_reserved_variables(CSOUND *csound, INSDS *ip,
                                                    cs_float *lclbas,
                                                    int32_t instrumentNumber)
{
  static const char *const numericNames[] = { "ksmps", "kr", "sr" };
  cs_float numericValues[] = { csound->ksmps, csound->ekr, csound->esr };
  CS_VAR_POOL *pool;
  CS_VARIABLE *var;
  size_t index;

  if (UNLIKELY(ip == NULL || ip->instr == NULL || lclbas == NULL)) {
    return;
  }
  pool = ip->instr->varPool;
  if (UNLIKELY(pool == NULL)) {
    return;
  }

  for (index = 0; index < sizeof(numericNames) / sizeof(numericNames[0]);
       index++) {
    var = csoundFindVariableWithName(csound, pool, numericNames[index]);
    if (var != NULL) {
      instance_local_memory(var, lclbas)->value = numericValues[index];
    }
  }

  var = csoundFindVariableWithName(csound, pool, "this_instr");
  if (var != NULL) {
    /* A UDO runs with its caller's number, but this is its own template's. */
    INSTREF source = { ip->instr, 0, ip->instr->opcode_info != NULL ?
                         INSTREF_UDO(ip->instr->opcode_info) : instrumentNumber };
    INSTREF *destination =
      (INSTREF *)&instance_local_memory(var, lclbas)->value;

    var->varType->copyValue(csound, var->varType, destination, &source, NULL);
    destination->readonly = 1;
  }

  var = csoundFindVariableWithName(csound, pool, "this");
  if (var != NULL) {
    INSTANCEREF source = { ip, 0 };
    INSTANCEREF *destination =
      (INSTANCEREF *)&instance_local_memory(var, lclbas)->value;

    var->varType->copyValue(csound, var->varType, destination, &source, NULL);
    destination->readonly = 1;
  }
}

void recycle_udo_instance(CSOUND *csound, INSDS *ip)
{
  /* Reset local values and their cached argument pointers before deact()
     publishes the frame on the reusable-instance list. Callers must first
     exclude deinit callbacks and resources that still depend on local data. */
  free_instr_var_memory(csound, ip);
  if (ip->lclbas != NULL) {
    csoundInitializeVarPool(csound, ip->lclbas, ip->instr->varPool);
    initialize_instance_reserved_variables(csound, ip, ip->lclbas, ip->insno);
    csoundReinitInstrumentArgpp(csound, ip);
  }
  deact(csound, ip);
}

static INSDS *instantiate(CSOUND *csound, INSTRTXT *tp, int32_t insno,
                          int32_t link)
{
  INSDS     *ip;
  OPTXT     *optxt;
  OPDS      *opds, *prvids, *prvpdd;
  const OENTRY  *ep;
  int32_t       i, n, pextent, pextra, pextrab;
  char      *nxtopds, *opdslim;
  cs_float     *lclbas;
  CS_VAR_MEM *lcloffbas; // start of pfields
  char*     opMemStart;

  OPARMS    *O = csound->oparms;
  int32_t   odebug = csoundGetDebug(csound) & DEBUG_RUNTIME;
  CS_VARIABLE* current;

  n = 3;
  if (O->midiKey>n) n = O->midiKey;
  if (O->midiKeyCps>n) n = O->midiKeyCps;
  if (O->midiKeyOct>n) n = O->midiKeyOct;
  if (O->midiKeyPch>n) n = O->midiKeyPch;
  if (O->midiVelocity>n) n = O->midiVelocity;
  if (O->midiVelocityAmp>n) n = O->midiVelocityAmp;
  pextra = n-3;
  pextrab = ((i = tp->pmax - 3L) > 0 ? (int32_t) (i * sizeof(CS_VAR_MEM)) : 0);
  /* alloc new space,  */
  pextent = sizeof(INSDS) + pextrab + pextra*sizeof(CS_VAR_MEM);

  // Check for null or corrupted varPool to prevent segfault
  size_t varPoolSize = 0;
  size_t varPoolCount = 0;
  if (tp->varPool != NULL && (uintptr_t)tp->varPool >= 0x1000) {
    varPoolSize = tp->varPool->poolSize;
    varPoolCount = tp->varPool->varCount;
  } else {
    // Treat this as a fatal initialization error
    csound->InitError(csound,
                      Str("Fatal initialization error in instantiate: tp->varPool is null or corrupted (tp=%p). "
                      "This indicates a serious problem with instrument initialization.\n"),
                      (void*)tp);
    return NULL;  // Abort the instantiation path
  }

  /* Keep the private links after the opcode storage in the same allocation.
     A single-precision pool may end on a four-byte boundary. */
  size_t private_offset = (size_t)pextent + varPoolSize +
    varPoolCount * CS_FLOAT_ALIGN(CS_VAR_TYPE_OFFSET) + tp->opdstot;
  private_offset = (private_offset + sizeof(uint64_t) - 1) &
                   ~(sizeof(uint64_t) - 1);
  ip = (INSDS *)csound->Calloc(csound, private_offset +
                               sizeof(struct insds_private));
  if (UNLIKELY(ip == NULL))
    return NULL;
  ip->csound = csound;
  ip->m_chnbp = (MCHNBLK*) NULL;
  ip->instr = tp;
  if (link)
    ip->insno = insno;

  if (insno > csound->engineState.maxinsno) {
    OPCODINFO* info = tp->opcode_info;
    size_t pcnt = sizeof(OPCOD_IOBUFS) +
      sizeof(cs_float*) * (info->inchns + info->outchns);
    ip->opcod_iobufs = (void*) csound->Calloc(csound, pcnt);
  }

  /* gbloffbas = csound->globalVarPool; */
  lcloffbas = (CS_VAR_MEM*)&ip->p0;
  ip->private_data = (struct insds_private *) ((char *)ip + private_offset);
  instance_registry_add(csound, ip);
  lclbas = (cs_float*) ((char*) ip + pextent);   /* split local space */
  csoundInitializeVarPool((void *)csound, lclbas, tp->varPool);

  opMemStart = nxtopds = (char*) lclbas + tp->varPool->poolSize +
    (tp->varPool->varCount * CS_FLOAT_ALIGN(CS_VAR_TYPE_OFFSET));
  opdslim = nxtopds + tp->opdstot;
  if (UNLIKELY(odebug))
    csound->Message(csound,
                    Str("instr %d allocated at %p\n\tlclbas %p, opds %p\n"),
                    insno, ip, lclbas, nxtopds);
  optxt = (OPTXT*) tp;
  prvids = prvpdd = (OPDS*) ip;
  //    prvids->insdshead = ip;

  /* initialize vars for CS_TYPE */
  for (current = tp->varPool->head; current != NULL; current = current->next) {
    char* ptr = (char*)(lclbas + current->memBlockIndex);
    const CS_TYPE** typePtr = (const CS_TYPE**)(ptr - CS_VAR_TYPE_OFFSET);
    *typePtr = current->varType;
  }

  while ((optxt = optxt->nxtop) != NULL) {    /* for each op in instr */
    TEXT *ttp = &optxt->t;
    ep = ttp->oentry;
    /* Robustness: skip unresolved nodes (no opcode entry) */
    if (UNLIKELY(ep == NULL || ep->opname == NULL)) {
      if (UNLIKELY(odebug))
        csound->Message(csound, Str("instantiate: skipping node with NULL oentry (line=%d)\n"), ttp->linenum);
      continue;
    }
    opds = (OPDS*) nxtopds;                   /*   take reqd opds */
    nxtopds += ep->dsblksiz;
    if (UNLIKELY(strcmp(ep->opname, "endin") == 0         /*  (until ENDIN)  */
                 || strcmp(ep->opname, "endop") == 0))    /*  (or ENDOP)     */
      break;

    if (UNLIKELY(strcmp(ep->opname, "pset") == 0)) {
      ip->p1.value = (cs_float) insno;
      continue;
    }
    if (UNLIKELY(strcmp(ep->opname, "declare") == 0))
      continue;                               /* it has no space of its own */

    if (UNLIKELY(odebug))
      csound->Message(csound, Str("op (%s) allocated at %p for instr %d nxt %p\n"),
                      ep->opname, opds, insno, nxtopds);
    /* Initialize OPDS linkage and function pointers to safe defaults */
    opds->nxti = NULL;
    opds->nxtp = NULL;
    opds->nxtd = NULL;
    opds->init = NULL;
    opds->perf = NULL;
    opds->deinit = NULL;

    opds->optext = optxt;                     /* set common headata */
    opds->insdshead = ip;
    if (strcmp(ep->opname, "$label") == 0) {     /* LABEL:       */
      LBLBLK  *lblbp = (LBLBLK *) opds;
      lblbp->prvi = prvids;                   /*    save i/p links */
      lblbp->prvd = prvpdd;
      continue;                               /*    for later refs */
    }

    if (ep->init != NULL) {  /* init */
      prvids = prvids->nxti = opds; /* link into ichain */
      opds->init = ep->init; /*   & set exec adr */
      if (UNLIKELY(odebug))
        csound->Message(csound, "%s init = %p\n",
                        ep->opname,(void*) opds->init);
    }
    /* link_perf_chain() links its pass, below */
    if (entry_perf(ep) != NULL && strcmp(ep->opname, "reinit") == 0)
      ip->private_data->has_reinit = 1;
    if(ep->deinit != NULL) {  /* deinit */
      prvpdd = prvpdd->nxtd = opds; /* link into dchain */
      opds->deinit = ep->deinit;  /*   deinit   */
      if (UNLIKELY(odebug))
        csound->Message(csound, "%s deinit = %p\n",
                        ep->opname,(void*) opds->deinit);
    }

    /* Set up argument pointers for this opcode */
    setup_opcode_argpp(csound, opds, ttp, ep, ip, tp, lclbas, lcloffbas, opMemStart);

  }
  /* display instantiated instrument */
  if(csoundGetDebug(csound) & DEBUG_RUNTIME ||
     csoundGetDebug(csound) & DEBUG_INSTR) {
    csoundMessage(csound, "instantiated instr %d\n", ip->insno);
    optxt = (OPTXT*) tp;
    while ((optxt = optxt->nxtop) != NULL) {
      if(strcmp(optxt->t.opcod, "endin") &&
         strcmp(optxt->t.opcod, "endop")) {
         csound->Message(csound, " ");
         print_opcall(csound, &(optxt->t));
      }
    }

    csoundMessage(csound, "endin (instr %d)\n", ip->insno);
  }

  /* Unlinked instances reach this point before ip->insno is assigned. */
  initialize_instance_reserved_variables(csound, ip, lclbas, insno);
  link_perf_chain(csound, ip);

  if (UNLIKELY(nxtopds > opdslim))
    csoundDie(csound, Str("inconsistent opds total\n"));
#ifdef USE_JIT
  /* This can discard code of the instrument, which another thread could be
     checking for an instance of its own. */
  instance_list_lock(csound);
  jit_instr_check(ip);
  instance_list_unlock(csound);
#endif

  if (link) {
    /* Publish only after the instance and its opcode graph are complete. */
    instance_list_lock(csound);
    append_instance_locked(tp, ip);
    ip->nxtinactive = tp->act_instance;
    tp->act_instance = ip;
    instance_list_unlock(csound);
    if (csoundGetDebug(csound) & DEBUG_RUNTIME)
      csoundMessage(csound, "instance(): tp->act_instance = %p\n",
                    tp->act_instance);
  }

  return ip;
}

INSDS *instance(CSOUND *csound, int32_t insno) {
  return instantiate(csound, csound->engineState.instrtxtp[insno], insno, 1);
}

/**
 * check for mismatching context
 */
int32_t instr_context_check(CSOUND *csound, INSDS *ip, INSDS *insdshead) {
  // different SR always fails check
  if(ip->esr != insdshead->esr) return NOTOK;
  // otherwise there is no context incompatibility
  return OK;
}

/** create instance
    - allocates a new instance
    - does not add instance to activ chain or instr act_instance

    Returns the instance pointer, uninitialised
    NB: should only be called at i-time
*/
INSDS *create_instance(CSOUND *csound, int32_t insno)
{
  INSDS     *ip;

  // create instance but don't link into act_instance chain
  ip = instantiate(csound, csound->engineState.instrtxtp[insno], insno, 0);
  if(ip != NULL) {
    ATOMIC_INCR(((COMPILED_INSTR *) ip->instr)->created);
    ip->init_done = 0;
    ip->insno = (int16_t) insno;
    ip->esr = csound->esr;
    ip->pidsr = csound->pidsr;
    ip->sicvt = csound->sicvt;
    ip->onedsr = csound->onedsr;
    ip->ksmps = csound->ksmps;
    ip->ekr = csound->ekr;
    ip->kcounter = engine_kcounter(csound);
    ip->onedksmps = csound->onedksmps;
    ip->onedkr = csound->onedkr;
    ip->kicvt = csound->kicvt;
    ip->pds = NULL;
    ip->tieflag = 0;
    ip->actflg = 0;
    ip->offbet = -1.0;
    ip->offtim = -1.0;
    ip->m_chnbp = (MCHNBLK*) NULL;
    ip->xtratim = 0;
    ip->relesing = 0;
    ip->m_sust = 0;
    ip->nxtolap = NULL;
    ip->opcod_iobufs = NULL;
    ip->ksmps_offset = 0;
    ip->ksmps_no_end = 0;
    ip->no_end = 0;
    ip->linked = 0;
    ip->nxtoff = ip->nxtact = ip->prvact = NULL; /* NOT in act chain */


    csound->instance_count++;
    ip->instance_id = csound->instance_count;
    const OPARMS* O = csound->GetOParms(csound);
    if (UNLIKELY(O->msglevel & CS_RNGEMSG)) {
      char *name = ip->instr->insname;
      if (UNLIKELY(name))
        csound->ErrorMsg(csound,
                         Str("new free alloc for instr %s:\n"), name);
      else
        csound->ErrorMsg(csound,
                         Str("new free alloc for instr %d:\n"), ip->insno);
    }
  }
  return ip;
}

/** Free instance memory
    - Instances linked to the instr act_instance chain
    are not freed, since these instances are freed by
    free_inactive_instances()
    - Unlinked instances are freed.
    All active instances are turned off.
*/
static void free_unlinked_instance(CSOUND *csound, INSDS *ip)
{
  /* Check eligibility and detach the registry entry under one lock so no new
     async_ref_count hold can be acquired before this instance is freed. */
  if (UNLIKELY(!instance_detach_for_free(csound, ip))) {
    free_instance(csound, ip);
    return;
  }

  // deactivate any opcodes
  // NB: memory for these is freed elsewhere (free_inactive_instances)
  // as opcodes exist in the instr act_instance chain
  if (ip->opcod_deact) {
    UOPCODE *p = (UOPCODE*) ip->opcod_deact;
    free_user_opcode_buffers(csound, p);

    deact(csound, p->ip);     /* deactivate */
    p->h.perf = (SUBR) useropcd;
    ip->opcod_deact = NULL;
    p->ip = NULL;
  }
  // same for any subinstrs - these behave like UDOS
  if (ip->subins_deact) {
    deact(csound, ((SUBINST*) ip->subins_deact)->ip);
    ((SUBINST*) ip->subins_deact)->ip = NULL;
    ip->subins_deact = NULL;
  }
  // now we deal with memory created for this ip
  if (ip->fdchp != NULL)
    fdchclose(csound, ip);
  if (ip->auxchp != NULL)
    auxchfree(csound, ip);
  free_instr_var_memory(csound, ip);
  const OPARMS* O = csound->GetOParms(csound);
  if (UNLIKELY(O->msglevel & CS_RNGEMSG)) {
    char *name = ip->instr->insname;
    if (UNLIKELY(name))
      csound->ErrorMsg(csound, Str("instance %llu (instr %s) deleted\n"),
                       (unsigned long long) ip->instance_id, name);
    else
      csound->ErrorMsg(csound, Str("instance %llu (instr %d) deleted\n"),
                       (unsigned long long) ip->instance_id, ip->insno);
  }
  free_instance_variables(csound, ip);
  ATOMIC_DECR(((COMPILED_INSTR *) ip->instr)->created);
  instance_outputs_cancel(csound, ip);
  csound->Free(csound, ip);
}

void free_instance(CSOUND *csound, INSDS *ip) {
  // don't touch any instances that are in the act_instance chain
  if(ip->linked) {
    /* Every active-chain node has a non-null predecessor; the head points to
       actanchor. Free-list nodes clear prvact, so do not reactivate those. */
    if (ATOMIC_GET8(ip->actflg) == 0 && ip->prvact != NULL)
      ATOMIC_SET8(ip->actflg, 1);
    xturnoff_now(csound, ip);
    return;
  }

  /* Unlinked deletion always uses the non-blocking handoff. This covers both
     queued initialization and a live asynchronous reader without sleeping on
     the performance thread or while an engine lock is held. */
  async_instance_lock(csound);
  ATOMIC_SET(ip->free_pending, 1);
  async_instance_unlock(csound);
  instance_init_request_turnoff(csound, ip);
}

/** Initialise an instance
    - copy data from evt pfields
    - run init pass
    returns CSOUND_SUCCESS or an error code
*/
int32_t init_instance(CSOUND *csound, INSDS *ip,
                      EVTBLK *newevtp){
  INSTRTXT *tp = ip->instr;
  CS_VAR_MEM *pfields = NULL;
  int32_t   i, n, error = CSOUND_SUCCESS;
  INSTANCE_INIT_RESULT initResult;
  cs_float  *fep;
  pfields = (CS_VAR_MEM*) &ip->p0;
  /* init: */
  if (tp->psetdata) {
    cs_float *pdat = tp->psetdata + 2;
    int32 nn = tp->pmax - 2; /*   put cur vals in pflds */
    for (i = 0; i < nn; i++) {
      CS_VAR_MEM* pfield = (pfields + i + 3);
      pfield->value = *(pdat + i);
    }
  }

  fep = &newevtp->p[0];
  n = newevtp->pcnt;
  /* the instance holds its instrument's p-fields, up to pmax, as
     insert_new copies them */
  if (n > tp->pmax) n = tp->pmax;
  for (i = 1; i < n + 1; i++) {
    CS_VAR_MEM* pfield = pfields + i;
    pfield->varType = &CS_VAR_TYPE_P;
    pfield->value = fep[i];
  }
  if (n < tp->pmax && tp->psetdata==NULL) {
    for (i = 0; i < tp->pmax - n; i++) {
      CS_VAR_MEM* pfield = pfields + i + n + 1;
      pfield->varType = &CS_VAR_TYPE_P;
      pfield->value = 0;
    }
  }

  csound->inerrcnt = 0;
  if (UNLIKELY(instance_init_begin(csound, ip) != CSOUND_SUCCESS)) {
    return csound->InitError(csound,
                             Str("cannot initialize instrument %d while "
                                 "it is being turned off\n"), ip->insno);
  }
  if (!ATOMIC_GET8(ip->actflg))
    relink_perf_chain(csound, ip);
  error = copy_instance_strings(csound, ip, newevtp);
  if (LIKELY(error == CSOUND_SUCCESS))
    error = init_pass(csound, ip, newevtp);
  initResult = instance_init_finish(csound, ip);
  if (initResult == INSTANCE_INIT_COMPLETE && error == 0) {
    ATOMIC_SET(ip->init_done, 1);
    ip->actflg = 1;  // set as active
  }
  else {
    ATOMIC_SET(ip->init_done, 0);
  }
  if (initResult == INSTANCE_INIT_COMPLETE && error != 0)
    ip->actflg = 0;  // set as inactive
  return error;
}
