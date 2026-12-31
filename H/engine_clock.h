#ifndef CSOUND_ENGINE_CLOCK_H
#define CSOUND_ENGINE_CLOCK_H

#include "csoundCore.h"

/* The render owner advances the clocks. Start and rewind reset them while
   owning performance. A deferred init or host can observe an individual
   clock at any time, without synchronizing unrelated engine state. */
#if defined(CSOUND_SPLIT_ENGINE_CLOCK)
/* Without aligned lock-free 64-bit accesses, publish each clock using
   lock-free words. The single writer never retries. A reader retries only
   if it crossed a publication, so it cannot combine halves of two values. */
static inline void engine_clock_publish(ENGINE_CLOCK_WORDS *words,
                                        uint64_t value)
{
  uint32_t seq = __atomic_load_n(&words->sequence, __ATOMIC_RELAXED);
  __atomic_store_n(&words->sequence, seq + 1u, __ATOMIC_SEQ_CST);
  __atomic_store_n(&words->low, (uint32_t)value, __ATOMIC_SEQ_CST);
  __atomic_store_n(&words->high, (uint32_t)(value >> 32), __ATOMIC_SEQ_CST);
  __atomic_store_n(&words->sequence, seq + 2u, __ATOMIC_SEQ_CST);
}

static inline uint64_t engine_clock_observe(const ENGINE_CLOCK_WORDS *words)
{
  for (;;) {
    uint32_t seq = __atomic_load_n(&words->sequence, __ATOMIC_SEQ_CST);
    if (seq & 1u)
      continue;
    uint32_t low = __atomic_load_n(&words->low, __ATOMIC_SEQ_CST);
    uint32_t high = __atomic_load_n(&words->high, __ATOMIC_SEQ_CST);
    if (seq == __atomic_load_n(&words->sequence, __ATOMIC_SEQ_CST))
      return ((uint64_t)high << 32) | low;
  }
}

#define ENGINE_CLOCK_GET(cs, field) engine_clock_observe(&(cs)->field##_words)
#define ENGINE_CLOCK_SET(cs, field, value) do {                       \
    (cs)->field = (value);                                           \
    engine_clock_publish(&(cs)->field##_words, (uint64_t)(cs)->field); \
  } while (0)

#elif defined(MSVC)
#define ENGINE_CLOCK_GET(cs, field) \
  InterlockedCompareExchange64((volatile LONG64 *)&(cs)->field, 0, 0)
#define ENGINE_CLOCK_SET(cs, field, value) \
  ((void)InterlockedExchange64((volatile LONG64 *)&(cs)->field, (LONG64)(value)))

#elif defined(HAVE_ATOMIC_BUILTIN) && __GCC_ATOMIC_LLONG_LOCK_FREE == 2
#define ENGINE_CLOCK_GET(cs, field) __atomic_load_n(&(cs)->field, __ATOMIC_RELAXED)
#define ENGINE_CLOCK_SET(cs, field, value) \
  __atomic_store_n(&(cs)->field, (value), __ATOMIC_RELAXED)

#else
#define ENGINE_CLOCK_GET(cs, field) ((cs)->field)
#define ENGINE_CLOCK_SET(cs, field, value) ((cs)->field = (value))
#endif

static inline uint64_t engine_kcounter(const CSOUND *csound)
{
  return (uint64_t)ENGINE_CLOCK_GET(csound, kcounter);
}

static inline uint64_t engine_global_kcounter(const CSOUND *csound)
{
  return (uint64_t)ENGINE_CLOCK_GET(csound, global_kcounter);
}

static inline int64_t engine_time_samples(const CSOUND *csound)
{
  return (int64_t)ENGINE_CLOCK_GET(csound, icurTimeSamples);
}

static inline void engine_advance_clock(CSOUND *csound)
{
#ifdef CSOUND_SPLIT_ENGINE_CLOCK
  uint64_t cycle = csound->global_kcounter + 1u;
  int64_t samples = csound->icurTimeSamples + csound->ksmps;
#else
  uint64_t cycle = engine_global_kcounter(csound) + 1u;
  int64_t samples = engine_time_samples(csound) + csound->ksmps;
#endif
  ENGINE_CLOCK_SET(csound, global_kcounter, cycle);
  ENGINE_CLOCK_SET(csound, kcounter, cycle);
  ENGINE_CLOCK_SET(csound, icurTimeSamples, samples);
}

/* The beat, which the same owner advances. An init on another thread reads it
   to work out when a note begins or ends in beats. */
#if defined(HAVE_ATOMIC_BUILTIN) && __GCC_ATOMIC_LLONG_LOCK_FREE == 2
static inline cs_double engine_beat(const CSOUND *csound)
{
  cs_double beat;
  __atomic_load(&csound->curBeat, &beat, __ATOMIC_RELAXED);
  return beat;
}

static inline void engine_set_beat(CSOUND *csound, cs_double beat)
{
  __atomic_store(&csound->curBeat, &beat, __ATOMIC_RELAXED);
}
#else
static inline cs_double engine_beat(const CSOUND *csound)
{
  return csound->curBeat;
}

static inline void engine_set_beat(CSOUND *csound, cs_double beat)
{
  csound->curBeat = beat;
}
#endif

/* A list that one thread adds to and the performance walks with no lock: the
   line readers and the active notes. A node is linked once it is complete. */
#if defined(MSVC)
/* An interlocked load writes, and faults on read-only storage such as that of
   the built-in opcode entries. A volatile read is an acquire on x86 and x64. */
static __forceinline void *load_link(void *const volatile *link)
{
  void *node = *link;
#if defined(_M_ARM64)
  __dmb(_ARM64_BARRIER_ISHLD);
#endif
  return node;
}
#define LOAD_LINK(link) load_link((void *const volatile *) &(link))
#define PUBLISH(link, node) \
  _InterlockedExchangePointer((void *volatile *) &(link), (node))
#elif defined(HAVE_ATOMIC_BUILTIN)
#define LOAD_LINK(link) __atomic_load_n(&(link), __ATOMIC_ACQUIRE)
#define PUBLISH(link, node) __atomic_store_n(&(link), (node), __ATOMIC_RELEASE)
#else
#define LOAD_LINK(link) (link)
#define PUBLISH(link, node) ((link) = (node))
#endif

/* The engine's state bits. The realtime init thread reads them, and can set
   the one for a jump, while another thread cleans up. */
static inline int32_t engine_status(CSOUND *csound)
{
#if defined(MSVC)
  return _InterlockedOr8(&csound->engineStatus, 0);
#elif defined(HAVE_ATOMIC_BUILTIN)
  return __atomic_load_n(&csound->engineStatus, __ATOMIC_ACQUIRE);
#else
  return csound->engineStatus;
#endif
}

static inline void engine_status_set(CSOUND *csound, char bits)
{
#if defined(MSVC)
  _InterlockedOr8(&csound->engineStatus, bits);
#elif defined(HAVE_ATOMIC_BUILTIN)
  __atomic_fetch_or(&csound->engineStatus, bits, __ATOMIC_ACQ_REL);
#else
  csound->engineStatus |= bits;
#endif
}

static inline void engine_status_clear(CSOUND *csound, char bits)
{
#if defined(MSVC)
  _InterlockedAnd8(&csound->engineStatus, (char) ~bits);
#elif defined(HAVE_ATOMIC_BUILTIN)
  __atomic_fetch_and(&csound->engineStatus, (char) ~bits, __ATOMIC_ACQ_REL);
#else
  csound->engineStatus &= ~bits;
#endif
}

#endif
