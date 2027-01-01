/*
 csound_standard_types.c:

 Copyright (C) 2012,2013 Steven Yi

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
#if defined(MSVC)
#include <intrin.h> /* for ATOMIC_SET_SIZE */
#endif
#include "csound_standard_types.h"
#include "arrays.h"
#include "arrays_internal.h"
#include "csound_orc_structs.h"
#include "pstream.h"
#include "swtdat.h"
#include "wavelets.h"
#include "find_opcode.h"
#include "opcode.h"
#include "udo.h"
#include <stdlib.h>

/* MEMORY COPYING FUNCTIONS */
static void myflt_copy_value(CSOUND* csound, const CS_TYPE* cstype, void* dest,
                      const void* src, INSDS *ctx) {
  if (UNLIKELY(src == NULL || dest == NULL)) return;
  memcpy(dest, src, sizeof(cs_float));
}

static void asig_copy_value(CSOUND* csound, const CS_TYPE* cstype, void* dest,
                     const void* src, INSDS *ctx) {
  if (UNLIKELY(src == NULL || dest == NULL)) return;
  int32_t ksmps = ctx ? ctx->ksmps : csound->ksmps;
  memcpy(dest, src, sizeof(cs_float) * ksmps);
}

static void complex_copy_value(CSOUND* csound, const CS_TYPE* cstype, void* dest,
                        const void* src, INSDS *ctx) {
  if (UNLIKELY(src == NULL || dest == NULL)) return;
  memcpy(dest, src, sizeof(COMPLEXDAT));
}

static void wsig_copy_value(CSOUND* csound, const CS_TYPE* cstype, void* dest,
                     const void* src, INSDS *ctx) {
  if (UNLIKELY(src == NULL || dest == NULL)) return;
  memcpy(dest, src, sizeof(SPECDAT));
  //TODO - check if this needs to copy SPECDAT's DOWNDAT member and AUXCH
}

static void fsig_copy_value(CSOUND* csound, const CS_TYPE* cstype, void* dest,
                     const void* src, INSDS *ctx) {
  IGN(cstype);
  IGN(ctx);
  if (UNLIKELY(src == NULL || dest == NULL)) return;
  PVSDAT *fsigout = (PVSDAT*) dest;
  const PVSDAT *fsigin = (const PVSDAT*) src;
  int32_t N = fsigin->N;
  memcpy(dest, src, sizeof(PVSDAT) - sizeof(AUXCH));
  if (fsigin->frame.auxp == NULL || N <= 0) {
    if (fsigout->frame.auxp != NULL && fsigout->frame.size > 0) {
      memset(fsigout->frame.auxp, 0, fsigout->frame.size);
    }
    return;
  }
  size_t bytes = (size_t)(N + 2) * sizeof(cs_float32);
  if(fsigout->frame.auxp == NULL ||
     fsigout->frame.size < bytes)
    ((CSOUND *)csound)->AuxAlloc(csound, bytes, &fsigout->frame);
  memcpy(fsigout->frame.auxp, fsigin->frame.auxp, bytes);
}

static void swt_copy_value(CSOUND* csound, const CS_TYPE* cstype, void* dest,
                           const void* src, INSDS *ctx) {
  if (UNLIKELY(src == NULL || dest == NULL)) return;
  IGN(cstype);
  IGN(ctx);
  swt_copy_frame(csound, (SWTDAT*) dest, (const SWTDAT*) src);
}

/* String buffer management utility */
static void string_free_internal(CSOUND* csound, STRINGDAT* str) {
    if (!str || !str->data) return;

    // refcount == -1 means this is an alias (doesn't own the data)
    if (str->refcount == -1) {
        str->data = NULL;  // Just clear the pointer, don't free
        str->size = 0;
        return;
    }

    // refcount == 0: we own the buffer and should free it
    csound->Free(csound, str->data);
    str->data = NULL;
    str->size = 0;
}

static void string_resize_internal(CSOUND* csound, STRINGDAT* str, size_t newSize) {
    if (!str) return;
    if (newSize == 0) newSize = 1;  // always room for '\0'
    // If this is an alias (refcount == -1), we need to allocate our own buffer
    if (str->refcount == -1) {
        char* oldData = str->data;
        str->data = csound->Calloc(csound, newSize);
        ATOMIC_SET_SIZE(str->size, newSize);
        str->refcount = 0;  // Now we own it
        if (oldData) {
            strncpy(str->data, oldData, newSize - 1);
            str->data[newSize - 1] = '\0';
        }
    } else {
        // Safe to resize - we own the buffer
        str->data = csound->ReAlloc(csound, str->data, newSize);
        ATOMIC_SET_SIZE(str->size, newSize);
        str->data[newSize - 1] = '\0';
    }
}

static void string_copy_value(CSOUND* csound, const CS_TYPE* cstype, void* dest,
                       const void* src, INSDS *p) {
    if (UNLIKELY(src == NULL || dest == NULL)) return;
    STRINGDAT* sDest = (STRINGDAT*)dest;
    const STRINGDAT* sSrc = (const STRINGDAT*)src;

    /* Check for buffer aliasing: if both STRINGDATs point to the same data buffer,
       they are either the same variable or share the same underlying memory.
       In either case, no copy is needed. */
    if (UNLIKELY(sDest->data == sSrc->data)) {
        return;
    }

    /* Guard against NULL data pointers */
    if (UNLIKELY(sSrc->data == NULL)) return;
    /* size is buffer capacity, not text length. Copying that capacity into
       structs and arrays propagates the largest past value to every copy. */
    size_t bytes = strlen(sSrc->data) + 1;
    if (UNLIKELY(sDest->data == NULL)) {
        sDest->data = csound->Calloc(csound, bytes);
        ATOMIC_SET_SIZE(sDest->size, bytes);
        sDest->refcount = 0;
    } else if (sDest->refcount == -1 || bytes > sDest->size) {
        /* Borrowed storage must detach even when the new text fits. Keep
           owned spare capacity so repeated assignments do not shrink/grow. */
        string_resize_internal(csound, sDest, bytes);
    }
    memcpy(sDest->data, sSrc->data, bytes);
}

/* The ownership implementation is private to the engine. A short-held lock
   makes sidecar discovery and retention one operation; allocation and element
   copying never run while that lock is held. Mutating the same ARRAYDAT still
   requires its usual channel or engine lock. */
typedef struct cs_array_storage {
    int32_t refs;
    /* Number of live shared slices that point into this storage. A view keeps
       the owner's buffer alive but never owns it. While views is non-zero the
       owner must not move or replace its buffer, and writes are shared. */
    int32_t views;
    int32_t dimensions;
    int32_t arrayMemberSize;
    const CS_TYPE *arrayType;
    int32_t *sizes;
    cs_float *data;
    size_t allocated;
} CS_ARRAY_STORAGE;

static CS_ARRAY_STORAGE cs_array_storage_write_owned;

/* Keep this capability test aligned with Top/threads.c. */
#if defined(MSVC) || defined(MACOSX) || \
    (defined(__GNUC__) && \
     (defined(HAVE_PTHREAD_SPIN_LOCK) || defined(HAVE_ATOMIC_BUILTIN)))
#define CS_ARRAY_STORAGE_USES_SPINLOCK 1
#else
#define CS_ARRAY_STORAGE_USES_SPINLOCK 0
#endif

static int32_t cs_array_storage_protocol_lock(CSOUND *csound)
{
#if CS_ARRAY_STORAGE_USES_SPINLOCK
    csoundSpinLock(&csound->array_storage_spinlock);
    return OK;
#else
    if (UNLIKELY(csound->array_storage_lock == NULL)) {
        return NOTOK;
    }
    csound->LockMutex(csound->array_storage_lock);
    return OK;
#endif
}

static void cs_array_storage_protocol_unlock(CSOUND *csound)
{
#if CS_ARRAY_STORAGE_USES_SPINLOCK
    csoundSpinUnLock(&csound->array_storage_spinlock);
#else
    csound->UnlockMutex(csound->array_storage_lock);
#endif
}

static int32_t cs_array_storage_is_write_owned(
    const CS_ARRAY_STORAGE *storage)
{
    return storage == &cs_array_storage_write_owned;
}

/* A view owns its own size metadata and points somewhere inside the owner's
   buffer. The owner and any ordinary CoW share keep both data and sizes equal
   to the sidecar's. */
static int32_t cs_array_storage_is_view(const ARRAYDAT *array,
                                        const CS_ARRAY_STORAGE *storage)
{
    return storage != NULL && !cs_array_storage_is_write_owned(storage) &&
      (array->data != storage->data || array->sizes != storage->sizes);
}

static int32_t cs_array_storage_is_owner(const ARRAYDAT *array,
                                         const CS_ARRAY_STORAGE *storage)
{
    return storage != NULL && !cs_array_storage_is_write_owned(storage) &&
      array->allocated > 0 &&
      array->data == storage->data && array->sizes == storage->sizes;
}

static void csound_array_free_elements(CSOUND *csound,
                                       const CS_TYPE *arrayType,
                                       cs_float *data, size_t allocated,
                                       int32_t memberSize)
{
    /* Managed allocation paths initialize or zero every capacity slot before
       increasing allocated. Empty arrays also own one initialized placeholder,
       so teardown follows capacity rather than the logical element count. */
    if (arrayType != NULL && arrayType->freeVariableMemory != NULL &&
        data != NULL && memberSize > 0) {
        size_t count = allocated / (size_t)memberSize;
        for (size_t i = 0; i < count; i++) {
            void *element = (char *)data + i * (size_t)memberSize;
            arrayType->freeVariableMemory(csound, element);
        }
    }
}

static int32_t csound_array_element_layout_valid(
    const CS_TYPE *arrayType, const CS_VARIABLE *var, int32_t memberSize)
{
    if (var == NULL || var->memBlockSize <= 0 || memberSize <= 0) {
        return 0;
    }
    if (var->memBlockSize == memberSize) {
        return 1;
    }
    /* Local-ksmps UDOs keep the caller's wider audio-array stride while
       operating on one shorter block at a time. A wider callback would write
       past the element, so only the shorter direction is safe. */
    return arrayType == &CS_VAR_TYPE_A &&
      (size_t)var->memBlockSize % sizeof(cs_float) == 0 &&
      (size_t)memberSize % sizeof(cs_float) == 0 &&
      var->memBlockSize < memberSize;
}

static void csound_array_initialize_element_range_with_variable(
    CSOUND *csound, ARRAYDAT *array, size_t begin, size_t end,
    CS_VARIABLE *var)
{
    size_t stride = (size_t)array->arrayMemberSize;

    if (var->initializeVariableMemory == NULL) {
        return;
    }
    for (size_t i = begin; i < end; i++) {
        cs_float *element = (cs_float *)((char *)array->data + i * stride);
        var->initializeVariableMemory(csound, var, element);
        if ((size_t)var->memBlockSize < stride) {
            memset((char *)element + var->memBlockSize, 0,
                   stride - (size_t)var->memBlockSize);
        }
    }
}

/* Initialise fresh slots only. All checks that can return NOTOK happen before
   the first callback, so callers can free an unpublished buffer as raw data. */
int32_t csound_array_initialize_element_range(
    CSOUND *csound, ARRAYDAT *array, size_t dataBytes, size_t begin,
    size_t end, INSDS *ctx)
{
    CS_VARIABLE *var;
    size_t capacity;
    size_t stride;

    if (UNLIKELY(csound == NULL || array == NULL ||
                 array->arrayType == NULL || array->arrayMemberSize <= 0 ||
                 begin > end)) {
        return NOTOK;
    }
    stride = (size_t)array->arrayMemberSize;
    if (UNLIKELY(dataBytes % stride != 0)) {
        return NOTOK;
    }
    capacity = dataBytes / stride;
    if (UNLIKELY(end > capacity ||
                 (begin != end && array->data == NULL))) {
        return NOTOK;
    }
    if (begin == end) {
        return OK;
    }

    var = array_element_create_variable(csound, array->arrayType, ctx);
    if (UNLIKELY(var == NULL ||
                 !csound_array_element_layout_valid(
                    array->arrayType, var, array->arrayMemberSize) ||
                 (var->initializeVariableMemory == NULL &&
                  csound_array_has_managed_elements(array)))) {
        if (var != NULL) {
            csound->Free(csound, var);
        }
        return NOTOK;
    }
    csound_array_initialize_element_range_with_variable(
      csound, array, begin, end, var);
    csound->Free(csound, var);
    return OK;
}

int32_t csound_array_ensure_capacity_impl(CSOUND *csound, ARRAYDAT *array,
                                          size_t capacity, INSDS *ctx)
{
    CS_VARIABLE *var = NULL;
    cs_float *newData;
    size_t bytes;
    size_t oldAllocated;
    size_t oldCapacity = 0;
    int32_t memberSize;
    int32_t fresh;

    if (UNLIKELY(csound == NULL || array == NULL ||
                 array->arrayType == NULL || capacity == 0)) {
        return NOTOK;
    }
    fresh = array->data == NULL;
    oldAllocated = array->allocated;
    memberSize = array->arrayMemberSize;
    if (fresh) {
        if (UNLIKELY(oldAllocated != 0)) {
            return NOTOK;
        }
        var = array_element_create_variable(csound, array->arrayType, ctx);
        if (UNLIKELY(var == NULL || var->memBlockSize <= 0 ||
                     (var->initializeVariableMemory == NULL &&
                      csound_array_has_managed_elements(array)))) {
            if (var != NULL) {
                csound->Free(csound, var);
            }
            return NOTOK;
        }
        memberSize = var->memBlockSize;
    }
    else {
        /* allocated == 0 marks a legacy non-owning view. A view may reuse its
           logical extent, but it cannot grow or take ownership here. */
        if (oldAllocated == 0) {
            size_t logicalCapacity;

            if (memberSize <= 0 ||
                csound_array_member_count(array, &logicalCapacity) != OK ||
                capacity > logicalCapacity) {
                return NOTOK;
            }
            return OK;
        }
        if (memberSize <= 0 ||
            oldAllocated % (size_t)memberSize != 0) {
            return NOTOK;
        }
        oldCapacity = oldAllocated / (size_t)memberSize;
    }
    if (UNLIKELY(csound_array_allocation_size(memberSize, capacity,
                                              &bytes) != OK)) {
        if (var != NULL) {
            csound->Free(csound, var);
        }
        return NOTOK;
    }
    if (!fresh && bytes <= oldAllocated) {
        return OK;
    }
    if (!fresh && array->storage != NULL) {
        /* A growth request must not move storage that views point into. Let
           the write protocol detach a sole owner first; an owner with live
           views (or a view itself) cannot grow. */
        if (UNLIKELY(csound_array_prepare_write_impl(
                       csound, array, ctx, 1) != OK)) {
            return NOTOK;
        }
        if (UNLIKELY(csound_array_is_view(csound, array) ||
                     csound_array_has_views(csound, array))) {
            return NOTOK;
        }
    }

    if (!fresh) {
        var = array_element_create_variable(csound, array->arrayType, ctx);
        if (UNLIKELY(var == NULL ||
                     !csound_array_element_layout_valid(
                       array->arrayType, var, memberSize) ||
                     (var->initializeVariableMemory == NULL &&
                      csound_array_has_managed_elements(array)))) {
            if (var != NULL) {
                csound->Free(csound, var);
            }
            return NOTOK;
        }
    }
    if (fresh) {
        newData = (cs_float *)csound->Calloc(csound, bytes);
    }
    else {
        newData = (cs_float *)csound->ReAlloc(csound, array->data, bytes);
    }
    if (UNLIKELY(newData == NULL)) {
        csound->Free(csound, var);
        return NOTOK;
    }
    array->data = newData;
    array->arrayMemberSize = memberSize;
    if (!fresh) {
        memset((char *)newData + oldAllocated, 0, bytes - oldAllocated);
    }
    csound_array_initialize_element_range_with_variable(
      csound, array, oldCapacity, capacity, var);
    csound->Free(csound, var);
    ATOMIC_SET_SIZE(array->allocated, bytes);
    return OK;
}

static void cs_array_storage_destroy(CSOUND *csound,
                                     CS_ARRAY_STORAGE *storage)
{
    if (storage == NULL) {
        return;
    }
    csound_array_free_elements(csound, storage->arrayType, storage->data,
                               storage->allocated,
                               storage->arrayMemberSize);
    csound->Free(csound, storage->data);
    csound->Free(csound, storage->sizes);
    csound->Free(csound, storage);
}

static int32_t cs_array_storage_layout(
    const ARRAYDAT *array, const CS_ARRAY_STORAGE *storage,
    size_t *logicalCount, size_t *capacity, size_t *strideBytes)
{
    if (array == NULL || storage == NULL || logicalCount == NULL ||
        capacity == NULL || strideBytes == NULL ||
        storage->dimensions <= 0 ||
        storage->dimensions != array->dimensions ||
        storage->arrayType == NULL ||
        storage->arrayType->copyValue == NULL || storage->data == NULL ||
        storage->sizes != array->sizes || storage->data != array->data ||
        storage->arrayType != array->arrayType ||
        storage->arrayMemberSize != array->arrayMemberSize ||
        storage->arrayMemberSize <= 0 ||
        storage->allocated < (size_t)storage->arrayMemberSize ||
        storage->allocated % (size_t)storage->arrayMemberSize != 0 ||
        (array->allocated != 0 && array->allocated != storage->allocated) ||
        csound_array_member_count(array, logicalCount) != OK) {
        return NOTOK;
    }

    *capacity = storage->allocated / (size_t)storage->arrayMemberSize;
    *strideBytes = (size_t)storage->arrayMemberSize;
    return *logicalCount <= *capacity ? OK : NOTOK;
}

static int32_t cs_array_storage_clone(
    CSOUND *csound, const ARRAYDAT *array, const CS_ARRAY_STORAGE *storage,
    INSDS *ctx, size_t capacity, size_t strideBytes, ARRAYDAT *clone)
{
    memset(clone, 0, sizeof(*clone));
    clone->dimensions = storage->dimensions;
    clone->arrayMemberSize = storage->arrayMemberSize;
    clone->arrayType = storage->arrayType;
    clone->allocated = storage->allocated;
    clone->sizes = (int32_t *)csound->Malloc(
      csound, sizeof(int32_t) * (size_t)clone->dimensions);
    memcpy(clone->sizes, array->sizes,
           sizeof(int32_t) * (size_t)clone->dimensions);
    clone->data = (cs_float *)csound->Calloc(csound, clone->allocated);

    if (UNLIKELY(csound_array_initialize_element_range(
                   csound, clone, clone->allocated, 0, capacity, ctx) != OK)) {
        csound->Free(csound, clone->data);
        csound->Free(csound, clone->sizes);
        memset(clone, 0, sizeof(*clone));
        return NOTOK;
    }

    for (size_t i = 0; i < capacity; i++) {
        size_t offset = i * strideBytes;
        clone->arrayType->copyValue(csound, clone->arrayType,
                                    (char *)clone->data + offset,
                                    (char *)storage->data + offset, ctx);
    }
    return OK;
}

size_t csound_array_allocated_bytes(CSOUND *csound, const ARRAYDAT *array)
{
    const CS_ARRAY_STORAGE *storage;
    size_t allocated = 0;

    if (array == NULL) {
        return 0;
    }
    /* Owners retain their capacity in ARRAYDAT even after a sidecar is
       installed, so the common path does not need the protocol lock. */
    if (array->allocated > 0) {
        return array->allocated;
    }
    if (UNLIKELY(cs_array_storage_protocol_lock(csound) != OK)) {
        return 0;
    }
    storage = (const CS_ARRAY_STORAGE *)array->storage;
    if (storage != NULL && !cs_array_storage_is_write_owned(storage)) {
        if (cs_array_storage_is_view(array, storage)) {
            /* A view's capacity is its own logical length. The owner may have
               more room after it, but growing a slice implicitly would write
               into neighbours the caller did not ask for. */
            size_t count;
            if (csound_array_member_count(array, &count) == OK &&
                csound_array_allocation_size(array->arrayMemberSize, count,
                                             &allocated) != OK) {
                allocated = 0;
            }
        }
        else {
            allocated = storage->allocated;
        }
    }
    cs_array_storage_protocol_unlock(csound);
    return allocated;
}

int32_t csound_array_storage_matches(CSOUND *csound,
                                     const ARRAYDAT *array)
{
    const CS_ARRAY_STORAGE *storage;
    int32_t matches;

    if (array == NULL) {
        return 0;
    }
    if (UNLIKELY(cs_array_storage_protocol_lock(csound) != OK)) {
        return 0;
    }
    storage = (const CS_ARRAY_STORAGE *)array->storage;
    if (storage == NULL || cs_array_storage_is_write_owned(storage)) {
        cs_array_storage_protocol_unlock(csound);
        return 1;
    }
    matches = storage->data == array->data &&
      storage->sizes == array->sizes &&
      storage->dimensions == array->dimensions &&
      storage->arrayType == array->arrayType &&
      storage->arrayMemberSize == array->arrayMemberSize &&
      (array->allocated == 0 || storage->allocated == array->allocated);
    cs_array_storage_protocol_unlock(csound);
    return matches;
}

static int32_t csound_array_values_alias(CSOUND *csound,
                                         const ARRAYDAT *left,
                                         const ARRAYDAT *right)
{
    int32_t aliases;

    if (UNLIKELY(cs_array_storage_protocol_lock(csound) != OK)) {
        return 0;
    }
    aliases = left->data != NULL && left->data == right->data &&
      left->sizes == right->sizes &&
      left->dimensions == right->dimensions &&
      left->arrayType == right->arrayType &&
      left->arrayMemberSize == right->arrayMemberSize;
    cs_array_storage_protocol_unlock(csound);
    return aliases;
}

/* Two different descriptors backed by the same sidecar may overlap. A plain
   element-wise copy is not safe for shifted ranges, so reject it. */
static int32_t csound_array_storage_shared(CSOUND *csound,
                                           const ARRAYDAT *left,
                                           const ARRAYDAT *right)
{
    int32_t shared;

    if (left == NULL || right == NULL ||
        UNLIKELY(cs_array_storage_protocol_lock(csound) != OK)) {
        return 0;
    }
    shared = left->storage != NULL && left->storage == right->storage &&
      !cs_array_storage_is_write_owned(left->storage);
    cs_array_storage_protocol_unlock(csound);
    return shared;
}

static int32_t csound_array_share(CSOUND *csound, ARRAYDAT *destination,
                                  ARRAYDAT *source);

enum { CS_ARRAY_SHARE_INDEPENDENT = 1 };

static int32_t csound_array_copy_dimensions(CSOUND *csound,
                                            ARRAYDAT *destination,
                                            const ARRAYDAT *source,
                                            int32_t allowAllocation)
{
    if (source->dimensions == 0) {
        if (!allowAllocation && (destination->dimensions != 0 ||
                                 destination->sizes != NULL)) {
            return NOTOK;
        }
        csound->Free(csound, destination->sizes);
        destination->sizes = NULL;
    }
    else if (!allowAllocation) {
        if (destination->dimensions != source->dimensions ||
            destination->sizes == NULL) {
            return NOTOK;
        }
        memcpy(destination->sizes, source->sizes,
               sizeof(int32_t) * (size_t)source->dimensions);
    }
    else {
        destination->sizes = (int32_t *)csound->ReAlloc(
          csound, destination->sizes,
          sizeof(int32_t) * (size_t)source->dimensions);
        memcpy(destination->sizes, source->sizes,
               sizeof(int32_t) * (size_t)source->dimensions);
    }
    destination->dimensions = source->dimensions;
    return OK;
}

int32_t csound_opcode_array_sources_copyable(CSOUND *csound,
                                             const ARRAYDAT *source,
                                             INSDS *ctx) {
  size_t memberCount, allocated, stride, i;
  int32_t opcodeElements;
  if (source == NULL) return NOTOK;
  opcodeElements = source->arrayType == &CS_VAR_TYPE_OPCODEOBJ;
  if (!opcodeElements) {
    CS_VARIABLE element = {0};
    if (source->arrayType == NULL ||
        !source->arrayType->userDefinedType) return OK;
    element.varType = source->arrayType;
    if (!csound_variable_contains_type(&element, &CS_VAR_TYPE_OPCODEOBJ))
      return OK;
  }
  if(UNLIKELY(csound_array_member_count(source, &memberCount) != OK))
    return NOTOK;
  stride = (size_t) source->arrayMemberSize;
  allocated = csound_array_allocated_bytes(csound, source);
  if (memberCount > 0 &&
      (source->data == NULL || source->arrayMemberSize <= 0 ||
       (opcodeElements && stride < sizeof(OPCODEOBJ)) ||
       (!opcodeElements && stride < sizeof(CS_STRUCT_VAR)) ||
       memberCount > SIZE_MAX / stride ||
       (allocated > 0 && allocated < memberCount * stride))) return NOTOK;
  for(i = 0; i < memberCount; i++) {
    const char *element = (const char *) source->data + i * stride;
    if (!opcodeElements) {
      if (csound_struct_opcode_sources_copyable(
            csound, source->arrayType, (const CS_STRUCT_VAR *) element,
            ctx) != OK) return NOTOK;
    }
    else {
      OPDS *dataspace = NULL;
      OPCODE_COPY_STATUS status = opcode_dataspace_acquire_copy(
        csound, (OPCODEOBJ *) element, ctx, &dataspace,
        NULL, NULL, NULL, NULL);
      if(UNLIKELY(status != OPCODE_COPY_OK &&
                  status != OPCODE_COPY_EMPTY)) return NOTOK;
      if(status == OPCODE_COPY_OK)
        opcode_dataspace_release_acquired(csound, NULL, dataspace, 0);
    }
  }
  return OK;
}

static int32_t csound_array_copy(CSOUND *csound, ARRAYDAT *destination,
                                  const ARRAYDAT *source, INSDS *ctx,
                                  int32_t shareStructured,
                                  int32_t allowAllocation)
{
    CS_VARIABLE *var = NULL;
    size_t memberCount;
    size_t capacity = 0;
    size_t requiredBytes = 0;
    size_t sourceAllocated;
    int32_t needsAllocation;

    if (UNLIKELY(destination == NULL || source == NULL)) {
        return NOTOK;
    }
    if (destination == source) {
        return OK;
    }
    if (UNLIKELY(!csound_array_element_types_compatible(
                   destination->arrayType, source->arrayType))) {
        return NOTOK;
    }
    if (UNLIKELY(csound_array_member_count(source, &memberCount) != OK ||
                 (memberCount > 0 && source->data == NULL))) {
        return NOTOK;
    }
    if (UNLIKELY(csound_opcode_array_sources_copyable(csound, source, ctx) != OK)) {
        return NOTOK;
    }
    if (destination->arrayType == NULL) {
        destination->arrayType = source->arrayType;
    }

    /* A performance-owned or legacy UDT source is copied independently. */
    if (shareStructured && source->arrayType != NULL &&
        source->arrayType->userDefinedType) {
        int32_t shareResult = csound_array_share(
          csound, destination, (ARRAYDAT *)source);
        if (shareResult == OK) {
            return OK;
        }
        if (shareResult != CS_ARRAY_SHARE_INDEPENDENT) {
            return NOTOK;
        }
        shareStructured = 0;
    }

    if (source->data != NULL) {
        capacity = memberCount > 0 ? memberCount : 1;
        if (UNLIKELY(csound_array_allocation_size(
                       source->arrayMemberSize, capacity,
                       &requiredBytes) != OK)) {
            return NOTOK;
        }
        sourceAllocated = csound_array_allocated_bytes(csound, source);
        /* A zero value is the established legacy non-owning-view marker. */
        if (UNLIKELY(sourceAllocated > 0 &&
                     sourceAllocated < requiredBytes)) {
            return NOTOK;
        }
    }

    /* Independently copying two views of the same logical value is a no-op.
       In particular, do not detach one side of a shared nested array merely
       to copy it back onto the other side. */
    if (csound_array_values_alias(csound, destination, source)) {
        return OK;
    }
    /* Replacing an array that has live views would either move its buffer or
       change its size metadata. Both break the write-through contract. */
    if (csound_array_has_views(csound, destination)) {
        return NOTOK;
    }
    /* Whole-array assignment to a view variable rebinds it: the variable
       becomes a shared view of the source rather than taking an independent
       copy, so later element writes reach the new source. Sources that cannot
       be viewed (structured, multidimensional, or unallocated) fall back to
       the ordinary independent copy. */
    if (shareStructured && allowAllocation &&
        csound_array_is_view(csound, destination)) {
        if (source->arrayType != NULL && !source->arrayType->userDefinedType &&
            source->dimensions == 1 && source->sizes != NULL &&
            source->data != NULL && memberCount <= (size_t)INT32_MAX) {
            /* Already bound to this source: avoid churning the sidecar. */
            if (destination->dimensions == 1 &&
                destination->data == source->data &&
                destination->arrayMemberSize == source->arrayMemberSize &&
                destination->sizes != NULL &&
                destination->sizes[0] == (int32_t)memberCount &&
                destination->storage == source->storage) {
                return OK;
            }
            if (csound_array_view_create(csound, destination,
                                         (ARRAYDAT *)source, 0,
                                         (int32_t)memberCount, ctx) == OK) {
                return OK;
            }
        }
        csound_free_array_storage(csound, destination);
    }
    else if (allowAllocation && csound_array_is_view(csound, destination)) {
        csound_free_array_storage(csound, destination);
    }
    /* Two different descriptors backed by the same sidecar may overlap. */
    if (csound_array_storage_shared(csound, destination, source)) {
        return NOTOK;
    }
    if (source->data != NULL && memberCount > 0 &&
        source->arrayType == &CS_VAR_TYPE_A) {
        size_t copyBytes;
        size_t contextKsmps = ctx != NULL
          ? (size_t)ctx->ksmps : (size_t)csound->ksmps;

        if (UNLIKELY(csound_array_allocation_size(
                       (int32_t)sizeof(cs_float), contextKsmps,
                       &copyBytes) != OK ||
                     copyBytes > (size_t)source->arrayMemberSize)) {
            return NOTOK;
        }
    }

    {
      int32_t result = allowAllocation
        ? csound_array_prepare_write(csound, destination, ctx)
        : csound_array_try_prepare_write(csound, destination, ctx);
      if (result != OK) {
          return NOTOK;
      }
    }
    if (!allowAllocation && memberCount == 0) {
        if (UNLIKELY(csound_array_copy_dimensions(
                       csound, destination, source, 0) != OK)) {
            return NOTOK;
        }
        destination->arrayMemberSize = source->arrayMemberSize;
        destination->arrayType = source->arrayType;
        return OK;
    }
    if (destination->data == source->data && destination->data != NULL &&
        destination->allocated > 0) {
        /* The destination already owns the allocation exposed by a legacy
           source view. The value is identical and must not be reallocated. */
        if (destination->sizes != source->sizes) {
            if (UNLIKELY(csound_array_copy_dimensions(
                           csound, destination, source,
                           allowAllocation) != OK)) {
                return NOTOK;
            }
        }
        else {
            destination->dimensions = source->dimensions;
        }
        return OK;
    }

    needsAllocation = source->data != NULL &&
      (destination->data == NULL || destination->allocated == 0 ||
       destination->arrayMemberSize != source->arrayMemberSize ||
       requiredBytes > destination->allocated);

    if (UNLIKELY(needsAllocation && !allowAllocation)) {
        return NOTOK;
    }
    if (needsAllocation) {
        var = array_element_create_variable(csound,
                                            destination->arrayType, ctx);
        if (UNLIKELY(var == NULL ||
                     !csound_array_element_layout_valid(
                       destination->arrayType, var,
                       source->arrayMemberSize) ||
                     (var->initializeVariableMemory == NULL &&
                      csound_array_has_managed_elements(destination)))) {
            if (var != NULL) {
                csound->Free(csound, var);
            }
            return NOTOK;
        }
        csound_free_array_storage(csound, destination);
        destination->arrayMemberSize = source->arrayMemberSize;
        if (UNLIKELY(csound_array_copy_dimensions(
                       csound, destination, source, 1) != OK)) {
            csound->Free(csound, var);
            return NOTOK;
        }
        destination->data = (cs_float *)csound->Calloc(csound, requiredBytes);
        if (UNLIKELY(destination->data == NULL)) {
            csound->Free(csound, var);
            csound_free_array_storage(csound, destination);
            return NOTOK;
        }
        csound_array_initialize_element_range_with_variable(
          csound, destination, 0, capacity, var);
        ATOMIC_SET_SIZE(destination->allocated, requiredBytes);
        csound->Free(csound, var);
    }
    else {
        if (source->data == NULL) {
            if (UNLIKELY(!allowAllocation && destination->data != NULL)) {
                return NOTOK;
            }
            csound_free_array_storage(csound, destination);
            destination->arrayMemberSize = source->arrayMemberSize;
        }
        if (UNLIKELY(csound_array_copy_dimensions(
                       csound, destination, source,
                       allowAllocation) != OK)) {
            return NOTOK;
        }
    }

    for (size_t i = 0; i < memberCount; i++) {
        size_t offset = i * (size_t)source->arrayMemberSize;
        void *destinationElement = (char *)destination->data + offset;
        const void *sourceElement = (const char *)source->data + offset;

        if (!shareStructured &&
            destination->arrayType->userDefinedType) {
            if (csound_copy_struct_value(
                  csound, destination->arrayType, destinationElement,
                  sourceElement, ctx,
                  allowAllocation
                    ? CSOUND_STRUCT_COPY_INDEPENDENT_ALLOW_ALLOCATION
                    : CSOUND_STRUCT_COPY_INDEPENDENT_NO_ALLOCATION) != OK) {
                return NOTOK;
            }
        }
        else if (destination->arrayType->copyValue != NULL) {
            destination->arrayType->copyValue(
              csound, destination->arrayType, destinationElement,
              sourceElement, ctx);
        }
        else {
            memcpy(destinationElement, sourceElement,
                   (size_t)source->arrayMemberSize);
        }
    }
    return OK;
}

int32_t csound_array_copy_independent(CSOUND *csound,
                                      ARRAYDAT *destination,
                                      const ARRAYDAT *source, INSDS *ctx,
                                      CSOUND_ARRAY_COPY_MODE mode)
{
    return csound_array_copy(csound, destination, source, ctx, 0,
                             mode == CSOUND_ARRAY_COPY_ALLOW_ALLOCATION);
}

int32_t csound_array_copy_shared(CSOUND *csound, ARRAYDAT *destination,
                                 const ARRAYDAT *source, INSDS *ctx)
{
    return csound_array_copy(csound, destination, source, ctx, 1, 1);
}

/* Structured arrays share backing storage and detach on write. Other arrays
   retain their established deep-copy semantics. */
static void array_copy_value(CSOUND *csound, const CS_TYPE *cstype, void *dest,
                             const void *src, INSDS *ctx)
{
    if (UNLIKELY(src == NULL || dest == NULL)) return;
    IGN(cstype);
    if (UNLIKELY(csound_array_copy_shared(csound, (ARRAYDAT *)dest,
                                          (const ARRAYDAT *)src, ctx) != OK)) {
        if (csound_array_has_views(csound, (const ARRAYDAT *)dest)) {
            csound->ErrorMsg(csound, "%s\n",
              Str("array copy failed: destination has live shared slices"));
        }
        else {
            csound->ErrorMsg(csound, "%s\n", Str("array copy failed"));
        }
    }
}

static void opcodedef_copy_value(CSOUND* csound, const CS_TYPE* cstype, void* dest,
                      const void* src, INSDS *ctx) {
  if (UNLIKELY(src == NULL || dest == NULL)) return;
  OPCODEREF *p = (OPCODEREF *) dest;
  if(!p->readonly) {
   memcpy(dest, src, sizeof(OPCODEREF));
   p->readonly = 0; // clear readonly flag (which is not copied)
  }
  else {
    char *opname = (p->entries != NULL && p->entries->count > 0 &&
                    p->entries->entries[0] != NULL)
      ? p->entries->entries[0]->opname
      : NULL;
    char *name = opname != NULL ? get_opcode_short_name(csound, opname) : NULL;
    csound->Warning(csound, Str("%s (:OpcodeDef) is read-only: "
                                "cannot be redefined, ignoring assignment\n"),
                    name != NULL ? name : "(uninitialized)");
    if (name != NULL && name != opname) {
      csound->Free(csound, name);
    }
  }
}

OPCODE_COPY_STATUS opcode_copy_value_checked(CSOUND *csound, OPCODEOBJ *p,
                                             OPCODEOBJ *psrc, INSDS *ctx) {
  OPDS *dataspace = NULL;
  cs_float **outargp = NULL, **inargp = NULL;
  size_t size = 0;
  uint32_t udo_flag = 0;
  OPCODE_COPY_STATUS status;
  if (UNLIKELY(psrc == NULL || p == NULL)) return OPCODE_COPY_OK;
  status = opcode_dataspace_acquire_copy(csound, psrc, ctx, &dataspace,
                                         &size, &outargp, &inargp, &udo_flag);
  if(status == OPCODE_COPY_ENDED || status == OPCODE_COPY_CONTEXT ||
     status == OPCODE_COPY_BUSY)
    return status;
  status = opcode_dataspace_assign_copy(csound, p, dataspace, size,
                                         outargp, inargp, udo_flag);
  if(status == OPCODE_COPY_READONLY && dataspace != NULL)
    opcode_dataspace_release_acquired(csound, NULL, dataspace, 0);
  return status;
}

static void opcode_copy_value(CSOUND* csound, const CS_TYPE* cstype, void* dest,
                              const void* src, INSDS *ctx) {
  if(UNLIKELY(src == NULL || dest == NULL)) return;
  OPCODE_COPY_STATUS status = opcode_copy_value_checked(csound,
    (OPCODEOBJ *) dest, (OPCODEOBJ *) src, ctx);
  if(status == OPCODE_COPY_ENDED)
    csound->Warning(csound, Str("opcode object UDO instance has ended: "
                       "copy value bypassed\n"));
  else if(status == OPCODE_COPY_CONTEXT)
    csound->Warning(csound, Str("mismatching context: copy value bypassed\n"));
  else if(status == OPCODE_COPY_READONLY)
    csound->Warning(csound, Str("opcode instance var is read-only:"
                       " copy value bypassed\n"));
  else if(status == OPCODE_COPY_BUSY)
    csound->Warning(csound, Str("opcode object changed during copy:"
                       " copy value bypassed\n"));
}



static void instrdef_copy_value(CSOUND* csound, const CS_TYPE* cstype, void* dest,
                      const void* src, INSDS *ctx) {
  if (UNLIKELY(src == NULL || dest == NULL)) return;
  INSTREF *p = (INSTREF *) dest;
  if(!p->readonly) {
   INSTREF *source = (INSTREF *) src;
   /* A merge can be pointing a global one at its new definition. */
   INSTRTXT *instr = LOAD_LINK(source->instr);
   PUBLISH(p->instr, instr);
   ATOMIC_SET(p->number, ATOMIC_GET(source->number));
   p->readonly = 0; // clear readonly flag (which is not copied)
  }
  else {
    char name[256] = "(uninitialized)";
    if (LOAD_LINK(p->instr) != NULL)
      instr_ref_copy_name(csound, p, name, sizeof(name));
    csound->Warning(csound, Str("instr ref var %s is read-only: copy value bypassed\n"),
                    name);
  }
}

static void opcode_free_variable_memory(void *csnd, void *p) {
  CSOUND *csound = (CSOUND *)csnd;
  OPCODEOBJ *obj = (OPCODEOBJ *) p;
  if (obj == NULL) return;
  if (obj->dataspace != NULL)
    opcode_dataspace_release(csound, obj, 0);
  opcode_dataspace_release_spare(csound, obj);
  obj->dataspace = NULL;
  obj->outargp = obj->inargp = NULL;
  obj->size = 0;
  obj->udo_flag = 0;
}

static void instr_copy_value(CSOUND* csound, const CS_TYPE* cstype, void* dest,
                      const void* src, INSDS *ctx) {
  if (UNLIKELY(src == NULL || dest == NULL)) return;
  INSTANCEREF *p = (INSTANCEREF *) dest;
  if(!p->readonly) {
   memcpy(dest, src, sizeof(INSTANCEREF));
   p->readonly = 0; // clear readonly flag (which is not copied)
  }
  else csound->Warning(csound, Str("instance ref var is read-only: copy value bypassed\n"));
}


/* MEM SIZE UPDATING FUNCTIONS */
static void update_asig_memblock(CSOUND* csound, CS_VARIABLE* var) {
    int32_t ksmps = (var->ctx != NULL && var->ctx->ksmps > 0)
      ? (int32_t)var->ctx->ksmps
      : (int32_t)csound->ksmps;
    var->memBlockSize = CS_FLOAT_ALIGN(ksmps * sizeof (cs_float));
}

static void var_init_memory(CSOUND *csound, CS_VARIABLE* var, cs_float* memblock) {
    IGN(csound);
    memset(memblock, 0, var->memBlockSize);
}


static void array_init_memory(CSOUND *csound, CS_VARIABLE* var, cs_float* memblock) {
    ARRAYDAT* dat = (ARRAYDAT*)memblock;

    dat->arrayType = var->subType;

    // Always initialize all fields to prevent uninitialized memory issues
    dat->data = NULL;
    dat->allocated = 0;
    dat->arrayMemberSize = 0;
    dat->dimensions = 0;
    dat->sizes = NULL;
    dat->storage = NULL;

    // Initialize array dimensions if they were set during variable creation
    if (var->dimensions > 0) {
        dat->dimensions = var->dimensions;
        dat->sizes = csound->Calloc(csound, sizeof(int32_t) * var->dimensions);

        // For struct arrays declared with init (e.g., "relatives:Person[] init 2"),
        // we need to set default sizes. The actual sizing will happen during
        // the init opcode execution, but we need the metadata in place.
        for (int32_t i = 0; i < var->dimensions; i++) {
            dat->sizes[i] = 0; // Will be set by init opcode
        }
    }
}

static void var_init_memory_string(CSOUND *csound, CS_VARIABLE* var, cs_float* memblock) {
    STRINGDAT *str = (STRINGDAT *)memblock;
    str->data = (char *) csound->Calloc(csound, DEFAULT_STRING_SIZE);
    str->size = DEFAULT_STRING_SIZE;
    str->refcount = 0;  // Initialize refcount (0 = unmanaged)
}

static void var_init_memory_fsig(CSOUND *csound, CS_VARIABLE* var, cs_float* memblock) {
    PVSDAT *fsig = (PVSDAT *)memblock;
    IGN(csound);
    memset(fsig, 0, sizeof(PVSDAT));  /* VL: clear memory for now */
}

static void var_init_memory_swt(CSOUND *csound, CS_VARIABLE* var, cs_float* memblock) {
    SWTDAT *swt = (SWTDAT *)memblock;
    IGN(csound);
    memset(swt, 0, sizeof(SWTDAT));
}

/* CREATE VAR FUNCTIONS */

static CS_VARIABLE* create_asig(void* cs, const CS_TYPE *type,
                                const void *typeArg, INSDS *ctx) {
    int32_t ksmps;
    CSOUND* csound = (CSOUND*)cs;
    IGN(type);
    IGN(typeArg);

   if (ctx  != NULL) {
      ksmps = ctx->ksmps;
   } else {
    ksmps = csound->ksmps;
    }

    CS_VARIABLE* var = csound->Calloc(csound, sizeof (CS_VARIABLE));
    var->memBlockSize = CS_FLOAT_ALIGN(ksmps * sizeof (cs_float));
    var->updateMemBlockSize = &update_asig_memblock;
    var->initializeVariableMemory = &var_init_memory;
    var->ctx = ctx;
    return var;
}

static CS_VARIABLE* create_myflt(void* cs, const CS_TYPE *type,
                                 const void *typeArg, INSDS *ctx) {
    CSOUND* csound = (CSOUND*)cs;
    IGN(type);
    IGN(typeArg);
    CS_VARIABLE* var = csound->Calloc(csound, sizeof (CS_VARIABLE));
    var->memBlockSize = CS_FLOAT_ALIGN(sizeof (cs_float));
    var->initializeVariableMemory = &var_init_memory;
    var->ctx = ctx;
    return var;
}

static CS_VARIABLE* create_complex(void* cs, const CS_TYPE *type,
                                   const void *typeArg, INSDS *ctx) {
    CSOUND* csound = (CSOUND*)cs;
    IGN(type);
    IGN(typeArg);
    CS_VARIABLE* var = csound->Calloc(csound, sizeof (CS_VARIABLE));
    var->memBlockSize = CS_FLOAT_ALIGN(sizeof(COMPLEXDAT));
    var->initializeVariableMemory = &var_init_memory;
    var->ctx = ctx;
    return var;
}

static CS_VARIABLE* create_bool(void* cs, const CS_TYPE *type,
                                const void *typeArg, INSDS *ctx) {
    CSOUND* csound = (CSOUND*)cs;
    IGN(type);
    IGN(typeArg);
    CS_VARIABLE* var = csound->Calloc(csound, sizeof (CS_VARIABLE));
    var->memBlockSize = CS_FLOAT_ALIGN(sizeof(int32_t));
    var->initializeVariableMemory = &var_init_memory;
    var->ctx = ctx;
    return var;
}

static CS_VARIABLE* create_wsig(void* cs, const CS_TYPE *type,
                                const void *typeArg, INSDS *ctx) {
    CSOUND* csound = (CSOUND*)cs;
    IGN(type);
    IGN(typeArg);
    CS_VARIABLE* var = csound->Calloc(csound, sizeof (CS_VARIABLE));
    var->memBlockSize = CS_FLOAT_ALIGN(sizeof(SPECDAT));
    var->initializeVariableMemory = &var_init_memory;
    var->ctx = ctx;
    return var;
}

static CS_VARIABLE* create_fsig(void* cs, const CS_TYPE *type,
                                const void *typeArg, INSDS *ctx) {
    CSOUND* csound = (CSOUND*)cs;
    IGN(type);
    IGN(typeArg);
    CS_VARIABLE* var = csound->Calloc(csound, sizeof (CS_VARIABLE));
    var->memBlockSize = CS_FLOAT_ALIGN(sizeof(PVSDAT));
    var->initializeVariableMemory = &var_init_memory_fsig;
    var->ctx = ctx;
    return var;
}

static CS_VARIABLE* create_swt(void* cs, const CS_TYPE *type,
                               const void *typeArg, INSDS *ctx) {
    CSOUND* csound = (CSOUND*)cs;
    IGN(type);
    IGN(typeArg);
    CS_VARIABLE* var = csound->Calloc(csound, sizeof (CS_VARIABLE));
    var->memBlockSize = CS_FLOAT_ALIGN(sizeof(SWTDAT));
    var->initializeVariableMemory = &var_init_memory_swt;
    var->ctx = ctx;
    return var;
}

static CS_VARIABLE* create_string(void* cs, const CS_TYPE *type,
                                  const void *typeArg, INSDS *ctx) {
    CSOUND* csound = (CSOUND*)cs;
    IGN(type);
    IGN(typeArg);
    CS_VARIABLE* var = csound->Calloc(csound, sizeof (CS_VARIABLE));
    var->memBlockSize = CS_FLOAT_ALIGN(sizeof(STRINGDAT));
    var->initializeVariableMemory = &var_init_memory_string;
    var->ctx = ctx;
    return var;
}

static CS_VARIABLE* create_array(void* csnd, const CS_TYPE *type,
                                 const void *typeArg, INSDS *ctx) {
    CSOUND* csound = (CSOUND*)csnd;
    CS_VARIABLE* var = csound->Calloc(csound, sizeof (CS_VARIABLE));
    IGN(type);

    // typeArg, when present, contains array-specific initialization data
    if(typeArg) {
      const ARRAY_VAR_INIT* state = (const ARRAY_VAR_INIT*) typeArg;
      const CS_TYPE* elementType = state->type;
      var->subType = elementType;
      var->dimensions = state->dimensions;
    }

    var->memBlockSize = CS_FLOAT_ALIGN(sizeof(ARRAYDAT));
    var->initializeVariableMemory = &array_init_memory;
    var->ctx = ctx;
    return var;
}


static CS_VARIABLE* create_opcodedef(void* csnd, const CS_TYPE *type,
                                     const void *typeArg, INSDS *ctx) {
   CSOUND* csound = (CSOUND*)csnd;
   IGN(type);
   IGN(typeArg);
   CS_VARIABLE* var = csound->Calloc(csound, sizeof (CS_VARIABLE));
   var->memBlockSize = CS_FLOAT_ALIGN(sizeof(OPCODEREF));
   var->initializeVariableMemory = &var_init_memory;
   var->ctx = ctx;
   return var;
}

static CS_VARIABLE* create_opcode(void* csnd, const CS_TYPE *type,
                                  const void *typeArg, INSDS *ctx) {
   CSOUND* csound = (CSOUND*)csnd;
   IGN(type);
   IGN(typeArg);
   CS_VARIABLE* var = csound->Calloc(csound, sizeof (CS_VARIABLE));
   var->memBlockSize = CS_FLOAT_ALIGN(sizeof(OPCODEOBJ));
   var->initializeVariableMemory = &var_init_memory;
   var->ctx = ctx;
   return var;
}

static void var_init_instrdef(CSOUND *csound, CS_VARIABLE *var, cs_float *memory) {
   var_init_memory(csound, var, memory);
   ((INSTREF *)memory)->number = -1;
}

static CS_VARIABLE* create_instrdef(void* csnd, const CS_TYPE *type,
                                    const void *typeArg, INSDS *ctx) {
   CSOUND* csound = (CSOUND*)csnd;
   IGN(type);
   IGN(typeArg);
   CS_VARIABLE* var = csound->Calloc(csound, sizeof (CS_VARIABLE));
   var->memBlockSize = CS_FLOAT_ALIGN(sizeof(INSTREF));
   var->initializeVariableMemory = &var_init_instrdef;
   var->ctx = ctx;
   return var;
}

static CS_VARIABLE* create_instr(void* csnd, const CS_TYPE *type,
                                 const void *typeArg, INSDS *ctx) {
   CSOUND* csound = (CSOUND*)csnd;
   IGN(type);
   IGN(typeArg);
   CS_VARIABLE* var = csound->Calloc(csound, sizeof (CS_VARIABLE));
   var->memBlockSize = CS_FLOAT_ALIGN(sizeof(INSTANCEREF));
   var->initializeVariableMemory = &var_init_memory;
   var->ctx = ctx;
   return var;
}


/* FREE VAR MEM FUNCTIONS */
static void string_free_var_mem(void* csnd, void* p) {
    CSOUND* csound = (CSOUND*)csnd;
    STRINGDAT* dat = (STRINGDAT*)p;
    string_free_internal(csound, dat);
}

static void array_clear_view(ARRAYDAT* dat) {
    /* Keep arrayType: it is the variable's declared element type and is needed
       if the same ARRAYDAT is initialized again. */
    dat->dimensions = 0;
    dat->sizes = NULL;
    dat->arrayMemberSize = 0;
    dat->data = NULL;
    ATOMIC_SET_SIZE(dat->allocated, 0);
    dat->storage = NULL;
}

void csound_array_assign(ARRAYDAT *destination, const ARRAYDAT *source) {
    destination->dimensions = source->dimensions;
    destination->sizes = source->sizes;
    destination->arrayMemberSize = source->arrayMemberSize;
    destination->arrayType = source->arrayType;
    destination->data = source->data;
    ATOMIC_SET_SIZE(destination->allocated, source->allocated);
    destination->storage = source->storage;
}

void csound_free_array_storage(CSOUND* csound, ARRAYDAT* dat) {
    ARRAYDAT released = {0};
    CS_ARRAY_STORAGE *storage;
    int32_t destroyStorage = 0;
    int32_t ownsData;

    if (dat == NULL) {
        return;
    }
    if (UNLIKELY(cs_array_storage_protocol_lock(csound) != OK)) {
        return;
    }
    storage = (CS_ARRAY_STORAGE *)dat->storage;
    if (storage != NULL && !cs_array_storage_is_write_owned(storage)) {
        int32_t *viewSizes = NULL;

        if (UNLIKELY(storage->refs <= 0)) {
            cs_array_storage_protocol_unlock(csound);
            csound->ErrorMsg(csound, "%s\n",
                             Str("invalid shared array reference count"));
            return;
        }
        if (cs_array_storage_is_view(dat, storage)) {
            if (UNLIKELY(storage->views <= 0)) {
                cs_array_storage_protocol_unlock(csound);
                csound->ErrorMsg(csound, "%s\n",
                                 Str("invalid shared array view count"));
                return;
            }
            if (dat->sizes != NULL && dat->sizes != storage->sizes) {
                viewSizes = dat->sizes;
            }
            storage->views--;
        }
        destroyStorage = --storage->refs == 0;
        array_clear_view(dat);
        cs_array_storage_protocol_unlock(csound);
        csound->Free(csound, viewSizes);
        if (destroyStorage) {
            cs_array_storage_destroy(csound, storage);
        }
        return;
    }

    released = *dat;
    released.storage = NULL;
    array_clear_view(dat);
    cs_array_storage_protocol_unlock(csound);

    /* Aliases have data but allocated == 0. An empty array still owns its
       one-element placeholder, so allocated remains greater than zero. */
    ownsData = released.allocated > 0 && released.data != NULL;
    if (ownsData) {
        csound_array_free_elements(csound, released.arrayType, released.data,
                                   released.allocated,
                                   released.arrayMemberSize);
        csound->Free(csound, released.data);
    }

    /* An uninitialised array shell owns its sizes metadata. Aliases own
       neither sizes nor data, and must only be detached. */
    if (released.sizes != NULL && (ownsData || released.data == NULL)) {
        csound->Free(csound, released.sizes);
    }
}

static int32_t csound_array_share(CSOUND *csound, ARRAYDAT *dest,
                                  ARRAYDAT *src)
{
    CS_ARRAY_STORAGE *candidate = NULL;
    CS_ARRAY_STORAGE *storage;
    size_t logicalCount, capacity, strideBytes;
    int32_t alreadyShared = 0;
    int32_t result = NOTOK;

    if (dest == NULL || src == NULL || dest == src) {
        return dest == src ? OK : NOTOK;
    }
retry:
    if (UNLIKELY(cs_array_storage_protocol_lock(csound) != OK)) {
        csound->Free(csound, candidate);
        return NOTOK;
    }
    storage = (CS_ARRAY_STORAGE *)src->storage;
    if (UNLIKELY(src->arrayType == NULL ||
                 !src->arrayType->userDefinedType)) {
        goto unlock;
    }
    if (cs_array_storage_is_write_owned(storage) || src->data == NULL) {
        result = CS_ARRAY_SHARE_INDEPENDENT;
        goto unlock;
    }
    /* A view is not a whole-array share. An owner with live views is pinned
       to write-through semantics and cannot gain a CoW share alongside them. */
    if (cs_array_storage_is_view(src, storage) ||
        (cs_array_storage_is_owner(src, storage) && storage->views > 0)) {
        result = CS_ARRAY_SHARE_INDEPENDENT;
        goto unlock;
    }
    if (dest->data != NULL && dest->data == src->data &&
        dest->storage != NULL && dest->storage == storage) {
        alreadyShared = 1;
        result = OK;
        goto unlock;
    }

    if (storage == NULL) {
        /* A raw alias (allocated == 0) has no owner that can participate in
           reference counting. Copy it independently instead. */
        if (UNLIKELY(src->allocated == 0 || src->arrayMemberSize <= 0 ||
                     src->allocated % (size_t)src->arrayMemberSize != 0)) {
            result = CS_ARRAY_SHARE_INDEPENDENT;
            goto unlock;
        }
        if (candidate == NULL) {
            cs_array_storage_protocol_unlock(csound);
            candidate = (CS_ARRAY_STORAGE *)csound->Calloc(
              csound, sizeof(CS_ARRAY_STORAGE));
            if (UNLIKELY(candidate == NULL)) {
                return NOTOK;
            }
            goto retry;
        }
        candidate->refs = 1;
        candidate->views = 0;
        candidate->dimensions = src->dimensions;
        candidate->arrayMemberSize = src->arrayMemberSize;
        candidate->arrayType = src->arrayType;
        candidate->sizes = src->sizes;
        candidate->data = src->data;
        candidate->allocated = src->allocated;
        if (UNLIKELY(cs_array_storage_layout(
                       src, candidate, &logicalCount,
                       &capacity, &strideBytes) != OK)) {
            goto unlock;
        }
        src->storage = candidate;
        storage = candidate;
        candidate = NULL;
    }
    if (UNLIKELY(cs_array_storage_layout(
                   src, storage, &logicalCount,
                   &capacity, &strideBytes) != OK)) {
        goto unlock;
    }

    /* Validate and retain the source before releasing the destination. This
       matters for legacy aliases that may point at destination-owned data. */
    if (UNLIKELY(dest->data == src->data && dest->storage != storage &&
                 (dest->storage != NULL || dest->allocated > 0))) {
        goto unlock;
    }
    if (UNLIKELY(storage->refs <= 0 || storage->refs == INT32_MAX)) {
        goto unlock;
    }
    storage->refs++;
    result = OK;

unlock:
    cs_array_storage_protocol_unlock(csound);
    csound->Free(csound, candidate);
    if (result != OK) {
        return result;
    }
    if (alreadyShared) {
        return OK;
    }
    csound_free_array_storage(csound, dest);

    dest->dimensions = storage->dimensions;
    dest->sizes = storage->sizes;
    dest->arrayMemberSize = storage->arrayMemberSize;
    dest->arrayType = storage->arrayType;
    dest->data = storage->data;
    ATOMIC_SET_SIZE(dest->allocated, 0);
    dest->storage = storage;
    return OK;
}

/* Install an ownership sidecar on a non-structured array so that views can
   retain its buffer. Returns the existing sidecar for a view or an owner that
   already has one. */
static int32_t cs_array_storage_promote(CSOUND *csound, ARRAYDAT *array,
                                        CS_ARRAY_STORAGE **result)
{
    CS_ARRAY_STORAGE *candidate = NULL;
    CS_ARRAY_STORAGE *storage;
    size_t logicalCount, capacity, strideBytes;

    if (array == NULL || result == NULL || array->arrayType == NULL ||
        array->arrayType->userDefinedType || array->dimensions != 1 ||
        array->sizes == NULL || array->data == NULL ||
        array->arrayMemberSize <= 0 || array->sizes[0] < 0) {
        return NOTOK;
    }
retry:
    if (UNLIKELY(cs_array_storage_protocol_lock(csound) != OK)) {
        csound->Free(csound, candidate);
        return NOTOK;
    }
    storage = (CS_ARRAY_STORAGE *)array->storage;
    if (storage != NULL) {
        if (cs_array_storage_is_write_owned(storage) ||
            storage->refs <= 0 ||
            (!cs_array_storage_is_view(array, storage) &&
             !cs_array_storage_is_owner(array, storage))) {
            goto unlock;
        }
        *result = storage;
        cs_array_storage_protocol_unlock(csound);
        csound->Free(csound, candidate);
        return OK;
    }
    if (array->allocated == 0) {
        goto unlock;
    }
    if (candidate == NULL) {
        cs_array_storage_protocol_unlock(csound);
        candidate = (CS_ARRAY_STORAGE *)csound->Calloc(
          csound, sizeof(CS_ARRAY_STORAGE));
        if (UNLIKELY(candidate == NULL)) {
            return NOTOK;
        }
        goto retry;
    }
    candidate->refs = 1;
    candidate->views = 0;
    candidate->dimensions = array->dimensions;
    candidate->arrayMemberSize = array->arrayMemberSize;
    candidate->arrayType = array->arrayType;
    candidate->sizes = array->sizes;
    candidate->data = array->data;
    candidate->allocated = array->allocated;
    if (UNLIKELY(cs_array_storage_layout(array, candidate, &logicalCount,
                                         &capacity, &strideBytes) != OK)) {
        goto unlock;
    }
    array->storage = candidate;
    *result = candidate;
    cs_array_storage_protocol_unlock(csound);
    return OK;

unlock:
    cs_array_storage_protocol_unlock(csound);
    csound->Free(csound, candidate);
    return NOTOK;
}

static int32_t cs_array_view_range_valid(CSOUND *csound, ARRAYDAT *source,
                                         int32_t start, int32_t length,
                                         size_t *offsetBytes)
{
    size_t capacity, stride, requiredBytes;

    if (source == NULL || source->data == NULL || source->sizes == NULL ||
        source->dimensions != 1 || source->sizes[0] < 0 ||
        source->arrayMemberSize <= 0 || start < 0 || length < 0) {
        return NOTOK;
    }
    stride = (size_t)source->arrayMemberSize;
    if ((size_t)start > (size_t)source->sizes[0] ||
        (size_t)length > (size_t)source->sizes[0] - (size_t)start ||
        (size_t)start > SIZE_MAX / stride ||
        (size_t)length > SIZE_MAX / stride) {
        return NOTOK;
    }
    *offsetBytes = (size_t)start * stride;
    requiredBytes = (size_t)length * stride;
    if (*offsetBytes > SIZE_MAX - requiredBytes) {
        return NOTOK;
    }
    capacity = csound_array_allocated_bytes(csound, source);
    if (capacity == 0 || *offsetBytes + requiredBytes > capacity) {
        return NOTOK;
    }
    return OK;
}

int32_t csound_array_is_view(CSOUND *csound, const ARRAYDAT *array)
{
    const CS_ARRAY_STORAGE *storage;
    int32_t isView;

    if (array == NULL ||
        UNLIKELY(cs_array_storage_protocol_lock(csound) != OK)) {
        return 0;
    }
    storage = (const CS_ARRAY_STORAGE *)array->storage;
    isView = cs_array_storage_is_view(array, storage);
    cs_array_storage_protocol_unlock(csound);
    return isView;
}

int32_t csound_array_has_views(CSOUND *csound, const ARRAYDAT *array)
{
    const CS_ARRAY_STORAGE *storage;
    int32_t hasViews;

    if (array == NULL ||
        UNLIKELY(cs_array_storage_protocol_lock(csound) != OK)) {
        return 0;
    }
    storage = (const CS_ARRAY_STORAGE *)array->storage;
    hasViews = cs_array_storage_is_owner(array, storage) &&
      storage->views > 0;
    cs_array_storage_protocol_unlock(csound);
    return hasViews;
}

void *csound_array_storage_key(CSOUND *csound, const ARRAYDAT *array)
{
    const CS_ARRAY_STORAGE *storage;
    void *key = NULL;

    if (array == NULL ||
        UNLIKELY(cs_array_storage_protocol_lock(csound) != OK)) {
        return NULL;
    }
    storage = (const CS_ARRAY_STORAGE *)array->storage;
    if (storage != NULL && !cs_array_storage_is_write_owned(storage)) {
        key = (void *)storage;
    }
    cs_array_storage_protocol_unlock(csound);
    return key;
}

int32_t csound_array_view_create(CSOUND *csound, ARRAYDAT *view,
                                 ARRAYDAT *source, int32_t start,
                                 int32_t length, INSDS *ctx)
{
    CS_ARRAY_STORAGE *storage = NULL;
    int32_t *viewSizes;
    size_t offsetBytes;
    cs_float *viewData;
    int32_t memberSize;
    const CS_TYPE *arrayType;

    IGN(ctx);
    if (csound == NULL || view == NULL || source == NULL || view == source ||
        source->arrayType == NULL ||
        source->arrayType->userDefinedType ||
        csound_array_has_views(csound, view) ||
        cs_array_view_range_valid(csound, source, start, length,
                                   &offsetBytes) != OK) {
        return NOTOK;
    }
    if (UNLIKELY(cs_array_storage_promote(csound, source, &storage) != OK)) {
        return NOTOK;
    }
    viewSizes = (int32_t *)csound->Malloc(csound, sizeof(int32_t));
    if (UNLIKELY(viewSizes == NULL)) {
        return NOTOK;
    }
    viewSizes[0] = length;

    /* Release the old destination outside the lock; it may itself need the
       lock. The variable is briefly empty, which is safe. */
    csound_free_array_storage(csound, view);

    if (UNLIKELY(cs_array_storage_protocol_lock(csound) != OK)) {
        csound->Free(csound, viewSizes);
        return NOTOK;
    }
    /* Allocate outside the lock; revalidate the source before retaining it. */
    if (UNLIKELY(source->storage != storage || storage->refs <= 0 ||
                 storage->refs == INT32_MAX ||
                 storage->views == INT32_MAX)) {
        cs_array_storage_protocol_unlock(csound);
        csound->Free(csound, viewSizes);
        return NOTOK;
    }
    viewData = (cs_float *)((char *)source->data + offsetBytes);
    memberSize = source->arrayMemberSize;
    arrayType = source->arrayType;
    storage->refs++;
    storage->views++;
    /* Publish the completed descriptor under the same storage protocol lock
       that dependency analysis takes, so the storage key and shape are never
       observed half-written. */
    view->dimensions = 1;
    view->sizes = viewSizes;
    view->arrayMemberSize = memberSize;
    view->arrayType = arrayType;
    view->data = viewData;
    ATOMIC_SET_SIZE(view->allocated, 0);
    view->storage = storage;
    cs_array_storage_protocol_unlock(csound);
    return OK;
}

int32_t csound_array_view_update(CSOUND *csound, ARRAYDAT *view,
                                 ARRAYDAT *source, int32_t start,
                                 int32_t length)
{
    CS_ARRAY_STORAGE *storage;
    size_t offsetBytes;

    if (csound == NULL || view == NULL || source == NULL || view == source ||
        source->arrayType == NULL ||
        source->arrayType->userDefinedType ||
        cs_array_view_range_valid(csound, source, start, length,
                                   &offsetBytes) != OK) {
        return NOTOK;
    }
    if (UNLIKELY(cs_array_storage_protocol_lock(csound) != OK)) {
        return NOTOK;
    }
    storage = (CS_ARRAY_STORAGE *)view->storage;
    if (UNLIKELY(storage == NULL || cs_array_storage_is_write_owned(storage) ||
                 !cs_array_storage_is_view(view, storage) ||
                 view->sizes == NULL || view->sizes == storage->sizes ||
                 storage->refs <= 0 || storage->views <= 0 ||
                 source->storage != storage)) {
        cs_array_storage_protocol_unlock(csound);
        return NOTOK;
    }
    view->data = (cs_float *)((char *)source->data + offsetBytes);
    view->sizes[0] = length;
    view->arrayMemberSize = source->arrayMemberSize;
    view->arrayType = source->arrayType;
    cs_array_storage_protocol_unlock(csound);
    return OK;
}

int32_t csound_array_prepare_write_impl(CSOUND *csound, ARRAYDAT *array,
                                        INSDS *ctx, int32_t allowAllocation)
{
    CS_ARRAY_STORAGE *storage;
    ARRAYDAT clone = {0};
    size_t logicalCount, capacity, strideBytes;
    int32_t destroyStorage = 0;

    if (array == NULL) {
        return NOTOK;
    }
    /* Non-structured arrays never detach on write. The common performance
       path has no sidecar and needs no protocol lock. */
    if (array->arrayType != NULL && !array->arrayType->userDefinedType &&
        array->allocated > 0 && array->data != NULL &&
        array->storage == NULL) {
        return OK;
    }
    if (UNLIKELY(cs_array_storage_protocol_lock(csound) != OK)) {
        return NOTOK;
    }
    storage = (CS_ARRAY_STORAGE *)array->storage;
    if (storage == NULL) {
        /* Once a performance writer is admitted, later copies must not install
           a sidecar over storage that is about to change. */
        if (!allowAllocation && array->data != NULL &&
            array->arrayType != NULL &&
            array->arrayType->userDefinedType) {
            array->storage = &cs_array_storage_write_owned;
        }
        cs_array_storage_protocol_unlock(csound);
        return OK;
    }
    if (cs_array_storage_is_write_owned(storage)) {
        cs_array_storage_protocol_unlock(csound);
        return OK;
    }
    /* Views and owners with live views are explicitly shared and write
       through. They never detach or clone. */
    if (cs_array_storage_is_view(array, storage) ||
        (cs_array_storage_is_owner(array, storage) && storage->views > 0)) {
        cs_array_storage_protocol_unlock(csound);
        return OK;
    }
    if (UNLIKELY(cs_array_storage_layout(
                   array, storage, &logicalCount,
                   &capacity, &strideBytes) != OK || storage->refs <= 0)) {
        cs_array_storage_protocol_unlock(csound);
        return NOTOK;
    }
    if (storage->refs == 1) {
        storage->refs = 0;
        array->dimensions = storage->dimensions;
        array->arrayMemberSize = storage->arrayMemberSize;
        array->arrayType = storage->arrayType;
        array->sizes = storage->sizes;
        array->data = storage->data;
        ATOMIC_SET_SIZE(array->allocated, storage->allocated);
        /* Only structured arrays need the write-owned sentinel to keep later
           CoW shares from installing a sidecar over changing performance
           storage. A primitive array can simply return to inline ownership,
           so a later init can promote it again for a new view. */
        array->storage = (!allowAllocation && array->arrayType != NULL &&
                          array->arrayType->userDefinedType)
          ? &cs_array_storage_write_owned : NULL;
        cs_array_storage_protocol_unlock(csound);
        csound->Free(csound, storage);
        return OK;
    }
    if (!allowAllocation) {
        cs_array_storage_protocol_unlock(csound);
        return NOTOK;
    }
    /* This ARRAYDAT's reference keeps storage alive while the clone is made.
       Other writers must detach before changing the shared data. */
    cs_array_storage_protocol_unlock(csound);
    if (UNLIKELY(cs_array_storage_clone(csound, array, storage, ctx,
                                        capacity, strideBytes,
                                        &clone) != OK)) {
        return NOTOK;
    }
    if (UNLIKELY(cs_array_storage_protocol_lock(csound) != OK)) {
        csound_array_free_elements(csound, clone.arrayType, clone.data,
                                   clone.allocated,
                                   clone.arrayMemberSize);
        csound->Free(csound, clone.data);
        csound->Free(csound, clone.sizes);
        return NOTOK;
    }
    if (UNLIKELY(array->storage != storage || storage->refs <= 0)) {
        cs_array_storage_protocol_unlock(csound);
        csound_array_free_elements(csound, clone.arrayType, clone.data,
                                   clone.allocated,
                                   clone.arrayMemberSize);
        csound->Free(csound, clone.data);
        csound->Free(csound, clone.sizes);
        return NOTOK;
    }
    destroyStorage = --storage->refs == 0;
    csound_array_assign(array, &clone);
    cs_array_storage_protocol_unlock(csound);
    if (destroyStorage) {
        cs_array_storage_destroy(csound, storage);
    }
    return OK;
}

int32_t csound_array_prepare_opcode_write_impl(
    CSOUND *csound, ARRAYDAT *array, OPDS *opds, int32_t initializing,
    const char *errorMessage)
{
    INSDS *ctx;

    if (UNLIKELY(csound == NULL || errorMessage == NULL ||
                 (!initializing && opds == NULL))) {
        return NOTOK;
    }
    ctx = opds != NULL ? opds->insdshead : NULL;
    if (csound_array_prepare_write_impl(
          csound, array, ctx, initializing != 0) == OK) {
        return OK;
    }
    return initializing
      ? csound->InitError(csound, "%s\n", Str(errorMessage))
      : csound->PerfError(csound, opds, "%s\n", Str(errorMessage));
}

static void array_free_var_mem(void* csnd, void* p) {
    csound_free_array_storage((CSOUND*)csnd, (ARRAYDAT*)p);
}

/* STANDARD TYPE DEFINITIONS */
const CS_TYPE CS_VAR_TYPE_A = {
  "a", "audio rate vector", CS_ARG_TYPE_BOTH, create_asig, asig_copy_value,
    NULL, NULL, 0
};

const CS_TYPE CS_VAR_TYPE_K = {
  "k", "control rate var", CS_ARG_TYPE_BOTH, create_myflt, myflt_copy_value, NULL, NULL, 0
};

const CS_TYPE CS_VAR_TYPE_I = {
  "i", "init time var", CS_ARG_TYPE_BOTH, create_myflt, myflt_copy_value, NULL, NULL, 0
};

const CS_TYPE CS_VAR_TYPE_S = {
  "S", "String var", CS_ARG_TYPE_BOTH, create_string, string_copy_value, string_free_var_mem, NULL, 0
};

const CS_TYPE CS_VAR_TYPE_P = {
  "p", "p-field", CS_ARG_TYPE_BOTH, create_myflt, myflt_copy_value, NULL, NULL, 0
};

const CS_TYPE CS_VAR_TYPE_R = {
  "r", "reserved symbol", CS_ARG_TYPE_BOTH, create_myflt, myflt_copy_value, NULL, NULL, 0
};

const CS_TYPE CS_VAR_TYPE_C = {
  "c", "constant", CS_ARG_TYPE_IN, create_myflt, myflt_copy_value, NULL, NULL, 0
};

const CS_TYPE CS_VAR_TYPE_W = {
  "w", "spectral", CS_ARG_TYPE_BOTH, create_wsig, wsig_copy_value, NULL, NULL, 0
};

const CS_TYPE CS_VAR_TYPE_F = {
  "f", "f-sig", CS_ARG_TYPE_BOTH, create_fsig, fsig_copy_value, NULL, NULL, 0
};

const CS_TYPE CS_VAR_TYPE_SWT = {
  "swt", "stationary wavelet frame", CS_ARG_TYPE_BOTH,
  create_swt, swt_copy_value, swt_free_var_mem, NULL, 0
};

const CS_TYPE CS_VAR_TYPE_B = {
  "B", "boolean", CS_ARG_TYPE_BOTH, create_bool, myflt_copy_value, NULL, NULL, 0
};

const CS_TYPE CS_VAR_TYPE_b = {
  "b", "boolean", CS_ARG_TYPE_BOTH, create_bool, myflt_copy_value, NULL, NULL, 0
};

const CS_TYPE CS_VAR_TYPE_ARRAY = {
  "[", "array", CS_ARG_TYPE_BOTH, create_array, array_copy_value,
  array_free_var_mem, NULL, 0
};


const CS_TYPE CS_VAR_TYPE_OPCODEREF = {
  "OpcodeDef", "opcode definition reference", CS_ARG_TYPE_BOTH,
  create_opcodedef, opcodedef_copy_value, NULL, NULL, 0
};

const CS_TYPE CS_VAR_TYPE_OPCODEOBJ = {
  "Opcode", "opcode instance reference", CS_ARG_TYPE_BOTH,
  create_opcode, opcode_copy_value, opcode_free_variable_memory, NULL, 0
};

const CS_TYPE CS_VAR_TYPE_INSTR = {
  "InstrDef", "instrument definition reference", CS_ARG_TYPE_BOTH,
  create_instrdef, instrdef_copy_value, NULL, NULL, 0
};

const CS_TYPE CS_VAR_TYPE_INSTR_INSTANCE = {
  "Instr", "instrument instance reference", CS_ARG_TYPE_BOTH,
  create_instr, instr_copy_value, NULL, NULL, 0
};

const CS_TYPE CS_VAR_TYPE_COMPLEX = {
  "Complex", "complex", CS_ARG_TYPE_BOTH, create_complex, complex_copy_value,
    NULL, NULL, 0
};

void add_standard_types(CSOUND* csound, TYPE_POOL* pool) {
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_A);
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_K);
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_I);
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_COMPLEX);
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_S);
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_P);
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_R);
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_C);
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_W);
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_F);
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_SWT);
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_B);
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_b);
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_OPCODEREF);
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_OPCODEOBJ);
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_ARRAY);
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_INSTR);
    csoundAddVariableType(csound, pool, &CS_VAR_TYPE_INSTR_INSTANCE);

    // CS_OBJ_TYPE & OPS
    add_csobj(csound, pool);
}


/* Type maps for poly, optional, and var arg types
 * format is in pairs of specified type and types it can resolve into,
 * termintated by a NULL */
const char* POLY_IN_TYPES[] = {
    "x", "kacpri",              /* ***Deprecated*** */
    "T", "Sicpr",
    "U", "Sikcpr",
    "i", "cpri",
    "k", "cprki",
    "K", "cprki",               /* k-rate with initialization */
    "B", "Bb", NULL};
const char* OPTIONAL_IN_TYPES[] = {
    "o", "icpr",
    "p", "icpr",
    "q", "icpr",
    "v", "icpr",
    "j", "icpr",
    "h", "icpr",
    "O", "kicpr",
    "J", "kicpr",
    "V", "kicpr",
    "P", "kicpr", NULL
};
const char* VAR_ARG_IN_TYPES[] = {
    "m", "icrpb",
    "M", "icrpkabB",
    "N", "icrpkaSbB",
    "n", "icrpb",   /* this one requires odd number of args... */
    "W", "S",
    "y", "a",
    "z", "kicrpbB",
    "Z", "kaicrpbB",  NULL  /* this one needs to be ka alternatating... */
};

const char* POLY_OUT_TYPES[] = {
    "s", "ka",                  /* ***Deprecated*** */
    "i", "pi",
    "K", "cprki",               /* k-rate with initialization */
    NULL
};

const char* VAR_ARG_OUT_TYPES[] = {
    "m", "a",
    "z", "k",
    "I", "Sip", /* had comment of (not implemented yet) in entry.c */
    "X", "akip",
    "N", "akipS",
    "v", "b",
    "V", "B",
    "F", "f", NULL
};
