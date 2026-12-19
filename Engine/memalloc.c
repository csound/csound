/*
    memalloc.c:

    Copyright (C) 1991 Barry Vercoe, John ffitch, Richard Dobson,
              (C) 2005 Istvan Varga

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

#include "csoundCore.h"                 /*              MEMALLOC.C      */

#ifdef CUSTOM_MALLOC
#ifndef MALLOC_BASE
#define MALLOC_BASE 0xC0000000  // STM32H7
#endif

static unsigned long cur = MALLOC_BASE;

void *my_malloc(unsigned long bytes) {
  unsigned long tmp = cur;
  cur += bytes;
  return (void *) tmp;
}

void *my_calloc(unsigned long items, unsigned long bytes) {
  unsigned long tmp = cur;
  cur += bytes*items;
  memset((void *) tmp, 0, bytes*items);
  return (void *) tmp;
}

void *my_realloc(void *old, unsigned long bytes) {
    unsigned long tmp = cur;
    cur += bytes;
    memcpy((void *) tmp, old, bytes*items);
    return (void *) tmp;
}

void my_free(void *old) {
  // nothing to do
  // TODO: implement freeing
  return;
}

#define CS_MALLOC mymalloc
#define CS_CALLOC mycalloc
#define CS_REALLOC myrealloc
#define CS_FREE myfree
#else
#define CS_MALLOC malloc
#define CS_CALLOC calloc
#define CS_REALLOC realloc
#define CS_FREE free
#endif

/* This code wraps malloc etc with maintaining a list of allocated memory
   so it can be freed on a reset.  It would not be necessary with a zoned
   allocator.
*/
#if defined(BETA) && !defined(MEMDEBUG)
#define MEMDEBUG  1
#endif

#define MEMALLOC_MAGIC  0x6D426C6B
/* The memory list must be controlled by mutex */
#define CSOUND_MEM_SPINLOCK csoundSpinLock(&csound->memlock);
#define CSOUND_MEM_SPINUNLOCK csoundSpinUnLock(&csound->memlock);

typedef struct memAllocBlock_s {
#ifdef MEMDEBUG
    int32_t                     magic;      /* 0x6D426C6B ("mBlk")          */
    void                    *ptr;       /* pointer to allocated area    */
#endif
    struct memAllocBlock_s  *prv;       /* previous structure in chain  */
    struct memAllocBlock_s  *nxt;       /* next structure in chain      */
    void                    *base;      /* address to pass to CS_FREE   */
    size_t                   size;      /* payload bytes, in header padding */
#ifdef CSOUND_WASI_REALTIME
    CSOUND_WASI_ALLOC_SCOPE *owner;
    struct memAllocBlock_s *owner_prv, *owner_nxt;
    void (*dispose)(CSOUND *, void *);
#endif
} memAllocBlock_t;
#ifdef ALIGN_MEMORY
 #define MALIGN (sizeof(cs_float)-1)
#else 
 #define MALIGN 0
#endif

/* Keep the data offset a multiple of 16 as the private header grows. */
#define HDR_SIZE    (((size_t) sizeof(memAllocBlock_t) + 15) & (~(size_t)15))
#define DATA_PTR(p) ((void*) ((unsigned char*) (p) + (int32_t) HDR_SIZE))
#define HDR_PTR(p)  ((memAllocBlock_t*) ((unsigned char*) (p) - (int32_t) HDR_SIZE))

/* Zero signals overflow. Even a zero-byte request needs its header. */
static size_t alloc_bytes(size_t size)
{
    if (UNLIKELY(size > SIZE_MAX - HDR_SIZE - MALIGN)) return 0;
    return (HDR_SIZE + size + MALIGN) & ~(size_t)MALIGN;
}

size_t csound_allocated_bytes(const void *ptr)
{
    return HDR_PTR(ptr)->size;
}

/* Aligned blocks keep the requested alignment at the allocation base. */
typedef struct {
    size_t align;
} alignedAllocInfo_t;

static size_t aligned_alloc_bytes(size_t size, size_t align)
{
    const size_t overhead = sizeof(alignedAllocInfo_t) + HDR_SIZE;

    if (UNLIKELY(align == 0 || (align & (align - 1)) != 0)) return 0;
    /* The header also needs alignment, even for a one-byte data request. */
    if (align < 16) align = 16;
    if (UNLIKELY(align - 1 > SIZE_MAX - overhead ||
                 size > SIZE_MAX - overhead - (align - 1))) return 0;
    return overhead + align - 1 + size;
}

static memAllocBlock_t *alloc_aligned(size_t align, size_t bytes)
{
    const size_t overhead = sizeof(alignedAllocInfo_t) + HDR_SIZE;
    alignedAllocInfo_t *base;
    memAllocBlock_t *block;
    uintptr_t data;

    /* bytes comes from aligned_alloc_bytes, which also checks align. */
    if (UNLIKELY(bytes == 0)) return NULL;
    if (align < 16) align = 16;
    base = CS_CALLOC(bytes, 1);
    if (UNLIKELY(base == NULL)) return NULL;

    base->align = align;
    /* Align the data, not the allocation base. Keep the regular header
       immediately before it so Free, ReAlloc and ownership tracking agree. */
    data = ((uintptr_t)base + overhead + align - 1) & ~(uintptr_t)(align - 1);
    block = HDR_PTR((void *)data);
    block->base = base;
    return block;
}

#define MEMALLOC_DB (csound->memalloc_db)

#if defined(_MSC_VER)
#define MEMALLOC_THREAD_LOCAL __declspec(thread)
#elif defined(BARE_METAL)
#define MEMALLOC_THREAD_LOCAL
#else
#define MEMALLOC_THREAD_LOCAL _Thread_local
#endif

/* While positive, allocation failures return NULL so an opcode can report an
   error instead of taking the engine's fatal memory-error jump. */
static MEMALLOC_THREAD_LOCAL int32_t alloc_recoverable;

/* A replacement allocator may leave through a fatal jump, unwinding the try
   frame before it can restore the counter. Landings restore or clear it for
   that thread. */
int32_t csoundGetAllocRecoverable(void)
{
    return alloc_recoverable;
}

void csoundSetAllocRecoverable(int32_t value)
{
    alloc_recoverable = value;
}

void csoundResetAllocRecoverable(void)
{
    alloc_recoverable = 0;
}

#ifdef CSOUND_WASI_REALTIME
static _Thread_local CSOUND_WASI_ALLOC_SCOPE *alloc_scope;

CSOUND_WASI_ALLOC_SCOPE *csoundWasiSwapAllocScope(
    CSOUND_WASI_ALLOC_SCOPE *scope)
{
    CSOUND_WASI_ALLOC_SCOPE *previous = alloc_scope;
    alloc_scope = scope;
    return previous;
}

int32_t csoundWasiHasAllocScope(CSOUND *csound)
{
    return alloc_scope != NULL && alloc_scope->csound == csound;
}

/* Called with the allocation list locked. A node may leave the AST during
   rewriting, so ownership follows its allocation, not its tree links. */
static void unlink_owner(memAllocBlock_t *block)
{
    if (block->owner == NULL) return;
    if (block->owner_prv != NULL)
      block->owner_prv->owner_nxt = block->owner_nxt;
    else
      block->owner->allocations = block->owner_nxt;
    if (block->owner_nxt != NULL)
      block->owner_nxt->owner_prv = block->owner_prv;
    block->owner = NULL;
}

void *csoundWasiOwnAllocation(CSOUND *csound, void *ptr,
                            void (*dispose)(CSOUND *, void *))
{
    if (ptr != NULL && csoundWasiHasAllocScope(csound)) {
      memAllocBlock_t *block = HDR_PTR(ptr);
      CSOUND_MEM_SPINLOCK
      if (block->owner == NULL) {
        block->owner = alloc_scope;
        block->dispose = dispose;
        block->owner_prv = NULL;
        block->owner_nxt = alloc_scope->allocations;
        if (block->owner_nxt != NULL)
          block->owner_nxt->owner_prv = block;
        alloc_scope->allocations = block;
      }
      CSOUND_MEM_SPINUNLOCK
    }
    return ptr;
}

void csoundWasiReleaseAllocation(CSOUND *csound, void *ptr)
{
    if (ptr == NULL) return;
    CSOUND_MEM_SPINLOCK
    unlink_owner(HDR_PTR(ptr));
    CSOUND_MEM_SPINUNLOCK
}

void csoundWasiTransferAllocScope(CSOUND_WASI_ALLOC_SCOPE *source,
                                 CSOUND_WASI_ALLOC_SCOPE *destination)
{
    CSOUND *csound = source->csound;
    CSOUND_MEM_SPINLOCK
    while (source->allocations != NULL) {
      memAllocBlock_t *block = source->allocations;
      unlink_owner(block);
      block->owner = destination;
      block->owner_prv = NULL;
      block->owner_nxt = destination->allocations;
      if (block->owner_nxt != NULL) block->owner_nxt->owner_prv = block;
      destination->allocations = block;
    }
    CSOUND_MEM_SPINUNLOCK
}

void csoundWasiFinishAllocScope(CSOUND_WASI_ALLOC_SCOPE *scope,
                               int32_t discard)
{
    CSOUND *csound = scope->csound;
    while (scope->allocations != NULL) {
      memAllocBlock_t *block = scope->allocations;
      void (*dispose)(CSOUND *, void *) = block->dispose;
      CSOUND_MEM_SPINLOCK
      unlink_owner(block);
      CSOUND_MEM_SPINUNLOCK
      if (discard) {
        if (dispose != NULL) dispose(csound, DATA_PTR(block));
        else csoundFree(csound, DATA_PTR(block));
      }
    }
}
#endif

static void memdie(CSOUND *csound, size_t nbytes)
{
#ifdef CSOUND_WASI_REALTIME
    /* Allocation failure can interrupt a persistent engine update too. It
       must not look like an ordinary, recoverable source error. */
    CSOUND_WASI_COMPILE_JUMP *context = csoundWasiCompileJumpContext(csound);
    if (context != NULL) context->enabled = 0;
#endif
    csound->ErrorMsg(csound, Str("memory allocate failure for %zu \n"),
                             nbytes);
    csound->LongJmp(csound, CSOUND_MEMORY);
}

/* The lock protects tracking links. Heap operations and payload copies
   run outside it. As with malloc, the caller owns the block being resized
   or freed, and reset requires all users to have stopped. */
static void *track_block(CSOUND *csound, memAllocBlock_t *block, size_t size)
{
    block->size = size;
#ifdef CSOUND_WASI_REALTIME
    block->owner = NULL;
#endif
#ifdef MEMDEBUG
    block->magic = MEMALLOC_MAGIC;
    block->ptr = DATA_PTR(block);
#endif
    CSOUND_MEM_SPINLOCK
    block->prv = NULL;
    block->nxt = MEMALLOC_DB;
    if (block->nxt != NULL)
      block->nxt->prv = block;
    MEMALLOC_DB = block;
    CSOUND_MEM_SPINUNLOCK
    return DATA_PTR(block);
}

/* Caller holds memlock. */
static void unlink_block(CSOUND *csound, memAllocBlock_t *block)
{
    if (block->nxt != NULL)
      block->nxt->prv = block->prv;
    if (block->prv != NULL)
      block->prv->nxt = block->nxt;
    else
      MEMALLOC_DB = block->nxt;
}

void *csoundMalloc(CSOUND *csound, size_t size)
{
    void  *p;
    size_t bytes = alloc_bytes(size);

#ifdef MEMDEBUG
    if (UNLIKELY(size == (size_t) 0)) {
      csound->DebugMsg(csound,
              " *** internal error: csoundMalloc() called with zero nbytes\n");
      return NULL;
    }
#endif
    /* allocate memory */
    if (UNLIKELY(bytes == 0 || (p = CS_MALLOC(bytes)) == NULL)) {
        if (alloc_recoverable)
          return NULL;
        csound->ErrorMsg(csound, Str("Malloc failed: "));
        memdie(csound, size);     /* does a long jump */
        return NULL;
    }
    ((memAllocBlock_t*) p)->base = p;
    return track_block(csound, p, size);
}

void *csoundMalloc_debug(CSOUND *csound, size_t size, char *file, int32_t line)
{
    void *ans = csoundMalloc(csound,size);
    csound->DebugMsg(csound, "Alloc %p (%zu) %s:%d\n", ans, size, file, line);
    return ans;
}


void *csoundCallocTry(CSOUND *csound, size_t size)
{
    int32_t previous = alloc_recoverable;
    void *p;

    alloc_recoverable = previous + 1;
    p = csound->Calloc(csound, size);
    alloc_recoverable = previous;
    return p;
}

void *csoundCalloc(CSOUND *csound, size_t size)
{
    void  *p;
    size_t bytes = alloc_bytes(size);

#ifdef MEMDEBUG
    if (UNLIKELY(size == (size_t) 0)) {
      csound->DebugMsg(csound,
              " *** internal error: csound->Calloc() called with zero nbytes\n");
      return NULL;
    }
#endif
    /* allocate memory */
    if (UNLIKELY(bytes == 0 || (p = CS_CALLOC(bytes, (size_t) 1)) == NULL)) {
      if (alloc_recoverable)
        return NULL;
      csound->ErrorMsg(csound, Str("Calloc failed: "));
      memdie(csound, size);     /* does longjump */
      return NULL;
    }
    ((memAllocBlock_t*) p)->base = p;
    return track_block(csound, p, size);
}

void *csoundCalloc_debug(CSOUND *csound, size_t size, char *file, int32_t line)
{
    void *ans = csoundCalloc(csound,size);
    csound->DebugMsg(csound, "Alloc %p (%zu) %s:%d\n", ans, size, file, line);
    return ans;
}

void *csoundCallocAligned(CSOUND *csound, size_t size, size_t align) {
    void  *p;
    size_t bytes = aligned_alloc_bytes(size, align);

#ifdef MEMDEBUG
    /* Invalid requests must still fail before the zero-size shortcut. */
    if (UNLIKELY(size == (size_t) 0 && bytes != 0)) {
      csound->DebugMsg(csound,
              " *** internal error: csound->Calloc() called with zero nbytes\n");
      return NULL;
    }
#endif
    /* allocate memory */
    if (UNLIKELY((p = alloc_aligned(align, bytes)) == NULL)) {
      csound->ErrorMsg(csound, Str("CallocAligned failed: "));
      memdie(csound, size);     /* does longjump */
      return NULL;
    }
    return track_block(csound, p, size);
}



void csoundFree(CSOUND *csound, void *p)
{
    memAllocBlock_t *pp;

    if (UNLIKELY(p == NULL))
      return;
#ifdef MEMDEBUG
    /* In debug builds, avoid touching freed headers: search the live list first */
    memAllocBlock_t *cur;
    pp = NULL;
    CSOUND_MEM_SPINLOCK
    cur = (memAllocBlock_t*) MEMALLOC_DB;
    while (cur != NULL) {
      if (cur->ptr == p) { pp = cur; break; }
      cur = cur->nxt;
    }
    if (UNLIKELY(pp == NULL || pp->magic != MEMALLOC_MAGIC)) {
      CSOUND_MEM_SPINUNLOCK
      if (pp != NULL)
        csound->Warning(csound, Str("csound->Free() called with corrupted pointer (%p)\n"),
                        p);
      return;
    }
    pp->magic = 0;
#else
    pp = HDR_PTR(p);
    CSOUND_MEM_SPINLOCK
#endif
#ifdef CSOUND_WASI_REALTIME
    unlink_owner(pp);
#endif
    unlink_block(csound, pp);
    CSOUND_MEM_SPINUNLOCK
    CS_FREE(pp->base);
}

void csoundFree_debug(CSOUND *csound, void *ans, char *file, int32_t line)
{
    printf("Free %p %s:%d\n", ans, file, line);
    csoundFree(csound,ans);
}

void *csoundReallocTry(CSOUND *csound, void *oldp, size_t size)
{
    int32_t previous = alloc_recoverable;
    void *p;

    alloc_recoverable = previous + 1;
    p = csound->ReAlloc(csound, oldp, size);
    alloc_recoverable = previous;
    return p;
}

void *csoundRealloc(CSOUND *csound, void *oldp, size_t size)
{
    memAllocBlock_t *pp;
    void            *p;
    size_t bytes;

    if (UNLIKELY(oldp == NULL))
      return csoundMalloc(csound, size);
    if (UNLIKELY(size == (size_t) 0)) {
      csoundFree(csound, oldp);
      return NULL;
    }
    /* Reject overflow before locking or changing the live block's header. */
    bytes = alloc_bytes(size);
    if (UNLIKELY(bytes == 0)) {
      if (alloc_recoverable)
        return NULL;
      csound->ErrorMsg(csound, Str("Realloc failed: "));
      memdie(csound, size);
      return NULL;
    }
    pp = HDR_PTR(oldp);
#ifdef MEMDEBUG
    if (UNLIKELY(pp->magic != MEMALLOC_MAGIC || pp->ptr != oldp)) {
      csound->DebugMsg(csound, " *** internal error: csoundRealloc() called with invalid "
                      "pointer (%p)\n", oldp);
      exit(-1);
    }
#endif
    CSOUND_MEM_SPINLOCK
    if (pp->base == pp
#ifdef CSOUND_WASI_REALTIME
        && pp->owner == NULL
#endif
       ) {
      /* realloc may invalidate the header. Do not retain links to either
         neighbour across the unlocked interval. Restore tracking on failure
         before reporting the error, which may longjmp. */
      unlink_block(csound, pp);
      CSOUND_MEM_SPINUNLOCK
      p = CS_REALLOC(pp, bytes);
      if (LIKELY(p != NULL)) {
        ((memAllocBlock_t *)p)->base = p;
        return track_block(csound, p, size);
      }
      track_block(csound, pp, pp->size);
    }
    else {
      /* A moved aligned block must retain its alignment. A parser-owned
         block must keep its position in the scope's disposal order. */
      CSOUND_MEM_SPINUNLOCK
      memAllocBlock_t *replacement;
#ifdef CSOUND_WASI_REALTIME
      if (pp->base == pp) {
        replacement = CS_MALLOC(bytes);
        if (replacement != NULL) replacement->base = replacement;
      }
      else
#endif
      {
        size_t align = ((alignedAllocInfo_t *)pp->base)->align;
        replacement = alloc_aligned(align, aligned_alloc_bytes(size, align));
      }
      if (replacement != NULL) {
        void *base = replacement->base;
        memcpy(DATA_PTR(replacement), oldp, size < pp->size ? size : pp->size);
        /* Neighbours can change while allocating. Read and replace all
           links together, only after allocation and copying succeeded. */
        CSOUND_MEM_SPINLOCK
        *replacement = *pp;
        replacement->base = base;
        replacement->size = size;
#ifdef MEMDEBUG
        replacement->ptr = DATA_PTR(replacement);
#endif
#ifdef CSOUND_WASI_REALTIME
        if (pp->owner != NULL) {
          if (pp->owner_prv != NULL) pp->owner_prv->owner_nxt = replacement;
          else pp->owner->allocations = replacement;
          if (pp->owner_nxt != NULL) pp->owner_nxt->owner_prv = replacement;
        }
#endif
        if (pp->nxt != NULL) pp->nxt->prv = replacement;
        if (pp->prv != NULL) pp->prv->nxt = replacement;
        else MEMALLOC_DB = replacement;
        CSOUND_MEM_SPINUNLOCK
        CS_FREE(pp->base);
        return DATA_PTR(replacement);
      }
    }
    if (alloc_recoverable)
      return NULL;
    csound->ErrorMsg(csound, Str("Realloc failed: "));
    memdie(csound, size);
    return NULL;
}

void *csoundRealloc_debug(CSOUND *csound, void *oldp, size_t size, char *file, int32_t line)
{
    void *p = csoundRealloc(csound, oldp, size);
    csound->DebugMsg(csound, "Realloc %p->%p (%zu) %s:%d\n", oldp, p, size, file, line);
    return p;
}

/* For tests: what Csound holds until a reset, counted and looked up without
   knowing the block header above. */
size_t csound_tracked_block_count(CSOUND *csound)
{
    size_t count = 0;
    memAllocBlock_t *pp;

    CSOUND_MEM_SPINLOCK
    for (pp = (memAllocBlock_t*) MEMALLOC_DB; pp != NULL; pp = pp->nxt)
      count++;
    CSOUND_MEM_SPINUNLOCK
    return count;
}

int32_t csound_is_tracked_block(CSOUND *csound, const void *p)
{
    int32_t found = 0;
    memAllocBlock_t *pp;

    CSOUND_MEM_SPINLOCK
    for (pp = (memAllocBlock_t*) MEMALLOC_DB; pp != NULL && !found;
         pp = pp->nxt)
      found = DATA_PTR(pp) == p;
    CSOUND_MEM_SPINUNLOCK
    return found;
}

void memreset(CSOUND *csound)
{
    memAllocBlock_t *pp, *nxtp;

    pp = (memAllocBlock_t*) MEMALLOC_DB;
    MEMALLOC_DB = NULL;
    while (pp != NULL) {
      nxtp = pp->nxt;
#ifdef MEMDEBUG
      pp->magic = 0;
#endif
      CS_FREE(pp->base);
      pp = nxtp;
    }
}
