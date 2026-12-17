#ifndef CSOUND_ARRAYS_INTERNAL_H
#define CSOUND_ARRAYS_INTERNAL_H

#include "csoundCore.h"
#include "arrays.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  CSOUND_ARRAY_COPY_NO_ALLOCATION,
  CSOUND_ARRAY_COPY_ALLOW_ALLOCATION
} CSOUND_ARRAY_COPY_MODE;

int32_t csound_array_copy_independent(CSOUND *csound, ARRAYDAT *destination,
                                      const ARRAYDAT *source, INSDS *ctx,
                                      CSOUND_ARRAY_COPY_MODE mode);
int32_t csound_array_copy_shared(CSOUND *csound, ARRAYDAT *destination,
                                 const ARRAYDAT *source, INSDS *ctx);
int32_t csound_array_prepare_write_impl(CSOUND *csound, ARRAYDAT *array,
                                        INSDS *ctx, int32_t allowAllocation);
int32_t csound_array_prepare_opcode_write_impl(
    CSOUND *csound, ARRAYDAT *array, OPDS *opds, int32_t initializing,
    const char *errorMessage);
int32_t csound_array_ensure_capacity_impl(CSOUND *csound, ARRAYDAT *array,
                                          size_t capacity, INSDS *ctx);
int32_t csound_array_initialize_element_range(
    CSOUND *csound, ARRAYDAT *array, size_t dataBytes, size_t begin,
    size_t end, INSDS *ctx);
void csound_free_array_storage(CSOUND *csound, ARRAYDAT *array);
/* *destination = *source, with allocated stored atomically:
   csoundGetChannelDatasize() reads an array channel's allocated unlocked. */
void csound_array_assign(ARRAYDAT *destination, const ARRAYDAT *source);
size_t csound_array_allocated_bytes(CSOUND *csound, const ARRAYDAT *array);
int32_t csound_array_storage_matches(CSOUND *csound,
                                     const ARRAYDAT *array);

/* Shared, contiguous, one-dimensional views. A view keeps source storage
   alive and writes through it. Its capacity is its own logical length;
   growing or replacing the source while views exist is refused. */
int32_t csound_array_is_view(CSOUND *csound, const ARRAYDAT *array);
int32_t csound_array_has_views(CSOUND *csound, const ARRAYDAT *array);
/* Under the storage protocol lock, return the sidecar pointer used to key
   dependency analysis. NULL means the array has no shared backing. */
void *csound_array_storage_key(CSOUND *csound, const ARRAYDAT *array);
int32_t csound_array_view_create(CSOUND *csound, ARRAYDAT *view,
                                 ARRAYDAT *source, int32_t start,
                                 int32_t length, INSDS *ctx);
int32_t csound_array_view_update(CSOUND *csound, ARRAYDAT *view,
                                 ARRAYDAT *source, int32_t start,
                                 int32_t length);

#ifdef __cplusplus
}
#endif

#endif
