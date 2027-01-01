#ifndef CSOUND_RENDERED_NOTE_H
#define CSOUND_RENDERED_NOTE_H

#include "csoundCore.h"
#include "prototyp.h"
#if defined(MSVC)
#include <intrin.h>
#endif

/* A turnoff can change the end while a block is rendering. Take one
   snapshot per note. On targets without a native atomic double, the
   instance lock already serializes the writers. */
static inline cs_double note_end_time(CSOUND *csound, INSDS *ip)
{
  cs_double end;
#if defined(MSVC)
  IGN(csound);
#ifdef USE_FLOAT
  LONG bits = InterlockedCompareExchange((volatile LONG *)&ip->offtim, 0, 0);
#else
  LONG64 bits = InterlockedCompareExchange64((volatile LONG64 *)&ip->offtim, 0, 0);
#endif
  memcpy(&end, &bits, sizeof(end));
#elif defined(HAVE_ATOMIC_BUILTIN) && !defined(CSOUND_SPLIT_ENGINE_CLOCK)
  IGN(csound);
  __atomic_load(&ip->offtim, &end, __ATOMIC_RELAXED);
#else
  instance_list_lock(csound);
  end = ip->offtim;
  instance_list_unlock(csound);
#endif
  return end;
}

/* Under the instance lock for a published note. */
static inline void publish_note_end(INSDS *ip, cs_double end)
{
#if defined(MSVC)
#ifdef USE_FLOAT
  LONG bits;
  memcpy(&bits, &end, sizeof(bits));
  InterlockedExchange((volatile LONG *)&ip->offtim, bits);
#else
  LONG64 bits;
  memcpy(&bits, &end, sizeof(bits));
  InterlockedExchange64((volatile LONG64 *)&ip->offtim, bits);
#endif
#elif defined(HAVE_ATOMIC_BUILTIN) && !defined(CSOUND_SPLIT_ENGINE_CLOCK)
  __atomic_store(&ip->offtim, &end, __ATOMIC_RELAXED);
#else
  ip->offtim = end;
#endif
}

/* Under --realtime and with -j, each thread that performs shows the note that it
   renders. Another one that wants to init or end that note clears its init_done
   and then looks here, and the performing thread sets this and then reads
   init_done: one of them sees the other. Each thread has a cache line of its
   own. */
#define RENDERED_NOTE_STRIDE 16

/* The option takes 0 threads too, for one. */
static inline int32_t rendered_note_slots(CSOUND *csound)
{
  return csound->oparms->numThreads > 1 ? csound->oparms->numThreads : 1;
}

static inline void rendered_slot_set(INSDS *volatile *slot, INSDS *ip)
{
#if defined(MSVC)
  ATOMIC_SET_SIZE(*slot, ip);
#elif defined(HAVE_ATOMIC_BUILTIN)
  __atomic_store_n(slot, ip, __ATOMIC_SEQ_CST);
#else
  *slot = ip;
#endif
}

static inline INSDS *rendered_slot_get(INSDS *volatile *slot)
{
#if defined(MSVC)
  return (INSDS *) ATOMIC_GET_SIZE(*slot);
#elif defined(HAVE_ATOMIC_BUILTIN)
  return __atomic_load_n(slot, __ATOMIC_SEQ_CST);
#else
  return *slot;
#endif
}

static inline void rendered_note_set(CSOUND *csound, int32_t thread, INSDS *ip)
{
  rendered_slot_set(&csound->renderedNotes[thread * RENDERED_NOTE_STRIDE], ip);
}

static inline INSDS *rendered_note_get(CSOUND *csound, int32_t thread)
{
  return rendered_slot_get(&csound->renderedNotes[thread *
                                                  RENDERED_NOTE_STRIDE]);
}

/* The JIT can render several notes at once, where a single thread performs.
   They have slots after the others, and the thread's own has none of them. */
#ifdef USE_JIT
#define RENDERED_NOTE_GROUP 64
#else
#define RENDERED_NOTE_GROUP 0
#endif

static inline INSDS *volatile *rendered_group(CSOUND *csound)
{
  return csound->renderedNotes +
    rendered_note_slots(csound) * RENDERED_NOTE_STRIDE;
}

static inline int32_t note_in_rendered_group(CSOUND *csound, const INSDS *ip)
{
  for (int32_t i = 0; i < RENDERED_NOTE_GROUP; i++) {
    if (rendered_slot_get(rendered_group(csound) + i) == ip)
      return 1;
  }
  return 0;
}

static inline void rendered_notes_create(CSOUND *csound)
{
  csound->renderedNotes = (INSDS *volatile *)
    csound->Calloc(csound, (rendered_note_slots(csound) * RENDERED_NOTE_STRIDE +
                            RENDERED_NOTE_GROUP) * sizeof(INSDS *));
}

static inline void rendered_notes_destroy(CSOUND *csound)
{
  csound->Free(csound, (void *) csound->renderedNotes);
  csound->renderedNotes = NULL;
}

/* C++ under MSVC does not take an int32_t for a long. */
static inline int32_t note_init_done(INSDS *ip)
{
#if defined(MSVC)
  return _InterlockedExchangeAdd((volatile long *) &ip->init_done, 0);
#else
  return PERF_ATOMIC_GET(ip->init_done);
#endif
}

/* Whether a note is ready to be rendered. Call note_render_end() after it. */
static inline int32_t note_render_begin(CSOUND *csound, INSDS *ip,
                                        int32_t thread)
{
  if (note_init_done(ip) == 0)
    return 0;
  if (csound->renderedNotes == NULL)
    return 1;
  rendered_note_set(csound, thread, ip);
  if (note_init_done(ip) != 0)
    return 1;
  rendered_note_set(csound, thread, NULL);
  return 0;
}

static inline void note_render_end(CSOUND *csound, int32_t thread)
{
  if (csound->renderedNotes != NULL)
    rendered_note_set(csound, thread, NULL);
}

#ifdef USE_JIT
/* After rendering the group: clears the slots up to this many. */
static inline void note_group_render_end(CSOUND *csound, int32_t count)
{
  for (int32_t i = 0; csound->renderedNotes != NULL && i < count; i++)
    rendered_slot_set(rendered_group(csound) + i, NULL);
}

/* note_render_begin() for a note that joins the group, which has this many. */
static inline int32_t note_group_render_begin(CSOUND *csound, int32_t count,
                                              INSDS *ip)
{
  if (note_init_done(ip) == 0)
    return 0;
  if (csound->renderedNotes == NULL)
    return 1;
  rendered_slot_set(rendered_group(csound) + count, ip);
  if (note_init_done(ip) != 0)
    return 1;
  rendered_slot_set(rendered_group(csound) + count, NULL);
  return 0;
}
#endif

#endif
