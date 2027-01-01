/*
  udo.c: user-defined opcodes and subinstruments

  Copyright (C) 2003-2025 Steven Yi, Victor Lazzarini, Istvan Varga,
                          Matt Ingalls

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

#include "udo.h"
#ifdef USE_JIT
#include "jit.h"
#endif
#include "rendered_note.h"
#include "opcode.h"
#include "Opcodes/biquad.h"
#include "csound_data_structures.h"
#include "csound_type_system.h"
#include "csound_standard_types.h"
#include "csound_orc_structs.h"
#include "arrays_internal.h"
#include "namedins.h"
#include "cs_internal.h"

#if defined(MSVC)
#include <malloc.h>
#define alloca _alloca
#endif

// count args in string types arg
static int32_t count_args(const char *args) {
  int32_t count = 0;
  while(*args != '\0') {
    if(*args != ':') {
      if(*args == '[') args+=2;
      else {
      args++;
      count++;
      }
    }
    else {
      while(*args != ';') {
        if(*args == '[') args+=2;
        else args++;
      }
      count++;
      args++;
    }
  }
  return count;
}

static int32_t useropcd_init_only(CSOUND *csound, UOPCODE *p)
{
  IGN(csound);
  IGN(p);
  return OK;  // no-op
}

int32_t user_opcode_recycled_init_only(const UOPCODE *p)
{
  /* Recycling installs this no-op callback. Normal turnoff restores useropcd. */
  return p != NULL && p->ip == NULL &&
    p->h.perf == (SUBR)useropcd_init_only;
}

/* A copied audio array belongs to its receiving instrument. Keep its shape,
   but allocate each element for that instrument's ksmps. */
static int32_t udo_init_audio_array(CSOUND *csound, ARRAYDAT *destination,
                                    const ARRAYDAT *source, INSDS *ctx)
{
  ARRAYDAT prepared = {0};
  ARRAYDAT *target = destination;
  size_t count, sourceStride, targetStride, copySize;

  if (destination == source)
    return OK;
  if (UNLIKELY(ctx == NULL ||
               csound_array_member_count(source, &count) != OK ||
               (count > 0 && (source->data == NULL ||
                              source->arrayMemberSize <= 0))))
    return NOTOK;

  /* Reinitialization may change local ksmps. Build the new layout before
     replacing the old allocation. */
  if (destination->data != NULL &&
      (size_t)destination->arrayMemberSize != ctx->ksmps * sizeof(cs_float)) {
    prepared.arrayType = &CS_VAR_TYPE_A;
    target = &prepared;
  }
  if (UNLIKELY(tabinit_like_context(csound, target, source, ctx) != OK)) {
    csound_free_array_storage(csound, &prepared);
    return NOTOK;
  }

  sourceStride = source->arrayMemberSize;
  targetStride = target->arrayMemberSize;
  copySize = sourceStride < targetStride ? sourceStride : targetStride;
  for (size_t i = 0; i < count; i++) {
    char *out = (char *)target->data + i * targetStride;
    const char *in = (const char *)source->data + i * sourceStride;
    memmove(out, in, copySize);
    memset(out + copySize, 0, targetStride - copySize);
  }
  if (target == &prepared) {
    csound_free_array_storage(csound, destination);
    *destination = prepared;
  }
  return OK;
}

static int32_t udo_copy_value(CSOUND *csound, const CS_VARIABLE *variable,
                              void *destination, const void *source,
                              INSDS *ctx, int32_t independent,
                              int32_t allowAllocation)
{
  if (variable == NULL || variable->varType == NULL ||
      destination == NULL || source == NULL) {
    return NOTOK;
  }
  if (allowAllocation && variable->varType == &CS_VAR_TYPE_ARRAY &&
      variable->subType == &CS_VAR_TYPE_A) {
    return udo_init_audio_array(csound, destination, source, ctx);
  }
  if (independent && variable->varType == &CS_VAR_TYPE_ARRAY) {
    const ARRAYDAT *sourceArray = (const ARRAYDAT *)source;

    /* Structured values reserve storage at init. Audio arrays also need the
       checked path because the copy context determines their sample span.
       Other built-in arrays keep their existing resizable copy semantics. */
    if (sourceArray->arrayType != NULL &&
        (sourceArray->arrayType->userDefinedType ||
         sourceArray->arrayType == &CS_VAR_TYPE_A)) {
      return csound_array_copy_independent(
        csound, (ARRAYDAT *)destination, sourceArray, ctx,
        allowAllocation ? CSOUND_ARRAY_COPY_ALLOW_ALLOCATION
                        : CSOUND_ARRAY_COPY_NO_ALLOCATION);
    }
  }
  if (independent && variable->varType->userDefinedType) {
    return csound_copy_struct_value(
      csound, variable->varType, destination, source, ctx,
      allowAllocation ? CSOUND_STRUCT_COPY_INDEPENDENT_ALLOW_ALLOCATION
                      : CSOUND_STRUCT_COPY_INDEPENDENT_NO_ALLOCATION);
  }
  if (variable->varType->copyValue == NULL) {
    return NOTOK;
  }
  variable->varType->copyValue(csound, variable->varType,
                               destination, source, ctx);
  return OK;
}

/* The built-in k type copies one scalar. Use memmove for aliased arguments. */
#define UDO_COPY_PERF_VALUE(csound, variable, dst, src, ctx)                 \
  ((variable)->varType == &CS_VAR_TYPE_K && (dst) != NULL && (src) != NULL    \
   ? (memmove((dst), (src), sizeof(cs_float)), OK)                            \
   : udo_copy_value((csound), (variable), (dst), (src), (ctx), 1, 0))

static int32_t udo_audio_array_layout(CSOUND *csound,
                                      const ARRAYDAT *array,
                                      size_t *memberCount,
                                      size_t *strideSamples)
{
  size_t allocated;
  size_t requiredBytes;

  if (array == NULL || memberCount == NULL || strideSamples == NULL ||
      array->arrayType != &CS_VAR_TYPE_A || array->arrayMemberSize <= 0 ||
      (size_t)array->arrayMemberSize % sizeof(cs_float) != 0 ||
      csound_array_member_count(array, memberCount) != OK ||
      csound_array_allocation_size(array->arrayMemberSize, *memberCount,
                                   &requiredBytes) != OK ||
      (*memberCount > 0 && array->data == NULL)) {
    return NOTOK;
  }
  allocated = csound_array_allocated_bytes(csound, array);
  if (allocated > 0 &&
      (allocated % (size_t)array->arrayMemberSize != 0 ||
       allocated < requiredBytes)) {
    return NOTOK;
  }
  *strideSamples = (size_t)array->arrayMemberSize / sizeof(cs_float);
  return OK;
}

static int32_t udo_audio_array_pair_layout(CSOUND *csound,
                                           const ARRAYDAT *source,
                                           const ARRAYDAT *destination,
                                           size_t *memberCount,
                                           size_t *sourceStride,
                                           size_t *destinationStride)
{
  size_t destinationCount;

  if (udo_audio_array_layout(csound, source, memberCount,
                             sourceStride) != OK ||
      udo_audio_array_layout(csound, destination, &destinationCount,
                             destinationStride) != OK ||
      *memberCount != destinationCount) {
    return NOTOK;
  }
  return OK;
}

static int32_t udo_audio_array_range_valid(size_t strideSamples,
                                           int32_t offset,
                                           size_t sampleCount)
{
  return offset >= 0 && (size_t)offset <= strideSamples &&
    sampleCount <= strideSamples - (size_t)offset;
}

static void free_rate_converters(CSOUND *csound, SR_CONVERTER **converters)
{
  int32_t i;

  if (converters == NULL)
    return;
  for (i = 0; i < OPCODENUMOUTS_MAX; i++) {
    if (converters[i] != NULL)
      src_deinit(csound, converters[i]);
  }
  csound->Free(csound, converters);
}

struct udo_output_snapshot {
  CS_VARIABLE *variable;
  cs_float *source;
  int32_t output_index;
  int32_t active;
  int32_t refresh;
  cs_float given;
  AUXCH *auxchp;
  UDO_OUTPUT_SNAPSHOT *next;
};

static void udo_free_output_snapshots(CSOUND *csound, UOPCODE *opcode)
{
  UDO_OUTPUT_SNAPSHOT *snapshot = opcode->output_snapshots;
  while (snapshot != NULL) {
    UDO_OUTPUT_SNAPSHOT *next = snapshot->next;
    CS_VARIABLE *var = snapshot->variable;
    auxchfree_chain(csound, &snapshot->auxchp);
    if (var->varType->freeVariableMemory != NULL)
      var->varType->freeVariableMemory(csound, &var->memBlock->value);
    csound->Free(csound, var->memBlock);
    csound->Free(csound, var);
    csound->Free(csound, snapshot);
    snapshot = next;
  }
  opcode->output_snapshots = NULL;
  csound->Free(csound, opcode->output_work);
  opcode->output_work = NULL;
}

static int32_t udo_prepare_output_buffers(CSOUND *csound, UOPCODE *p)
{
  OPCODINFO *info = p->buf->opcode_info;
  CS_VARIABLE *output = info->out_arg_pool->head;
  udo_free_output_snapshots(csound, p);
  if (info->outchns == 0) return OK;
  p->output_work = csound->Calloc(csound, info->outchns * sizeof(cs_float *));
  for (int32_t i = 0; i < info->outchns; i++, output = output->next) {
    ARRAY_VAR_INIT array = { .dimensions = output->dimensions,
                             .type = output->subType };
    CS_VARIABLE *var = csoundCreateVariableForType(
      csound, output->varType,
      output->varType == &CS_VAR_TYPE_ARRAY ? &array : NULL, p->ip);
    if (UNLIKELY(var == NULL)) return NOTOK;
    UDO_OUTPUT_SNAPSHOT *snapshot = csound->Calloc(csound, sizeof(*snapshot));
    var->memBlock = csound->Calloc(csound,
                                   CS_VAR_TYPE_OFFSET + var->memBlockSize);
    var->memBlock->varType = var->varType;
    if (var->initializeVariableMemory != NULL)
      var->initializeVariableMemory(csound, var, &var->memBlock->value);
    snapshot->variable = var;
    snapshot->output_index = i;
    snapshot->next = p->output_snapshots;
    p->output_snapshots = snapshot;
    p->output_work[i] = &var->memBlock->value;
  }
  return OK;
}

/* Output arguments can change at perf time. Reserve storage at init, then
   update both the copy sources and overlap checks without allocating. */
static void udo_bind_output_sources(UOPCODE *p, XOUT *xout, int32_t passByRef)
{
  OPCODINFO *info = p->buf->opcode_info;
  p->copies = UDO_COPIES_UNKNOWN;
  for (UDO_OUTPUT_SNAPSHOT *snapshot = p->output_snapshots;
       snapshot != NULL; snapshot = snapshot->next) {
    int32_t i = snapshot->output_index;
    cs_float *source = xout->args[i];
    const CS_TYPE *type = snapshot->variable->varType;
    const ARG *arg = xout->h.optext->t.inArgs;
    snapshot->source = source;
    snapshot->active = 0;
    for (int32_t j = 0; j < info->outchns; j++) {
      if (source == p->ar[j] && xout->args[j] != p->ar[j]) {
        snapshot->active = 1;
        break;
      }
    }
    for (int32_t j = 0; j < i && arg != NULL; j++)
      arg = arg->next;
    /* By reference, a new-style UDO's body writes the caller's output
       variable whenever it writes its own. By copy, an i or b output is given
       at init, so mark the ones to give again during performance
       (udo_refresh_init_rate_outputs): those xout gives from the body's own
       variable. A global, a constant, a p-field or a struct member (which
       keeps its struct's storage) is copied at init only by reference too.
       What is bound now counts as given: only a later change is copied. */
    snapshot->refresh = !passByRef &&
      (type == &CS_VAR_TYPE_I || type == &CS_VAR_TYPE_b) &&
      arg != NULL && arg->type == ARG_LOCAL && arg->structPath == NULL;
    if (snapshot->refresh)
      memcpy(&snapshot->given, source, sizeof(cs_float));
    p->buf->iobufp_ptrs[i] = snapshot->active ?
      &snapshot->variable->memBlock->value :
      (passByRef && source == p->ar[i] ? NULL : source);
  }
}

/* Give a marked output again when the body's variable has changed since the
   caller was given it: after a reinit, or from a k it returns. Each copy is
   one the body makes by reference too, and a change the caller makes to its
   own variable stays until the body's value changes. given holds what the
   caller was given, set at the end of the UDO's init (give 0). Either type is
   one cs_float (myflt_copy_value). */
static void udo_refresh_init_rate_outputs(const UOPCODE *p, int32_t give)
{
  /* an old-style UDO always runs by copy: its xout gives at init only */
  if (!p->buf->opcode_info->newStyle)
    return;
  for (UDO_OUTPUT_SNAPSHOT *snapshot = p->output_snapshots;
       snapshot != NULL; snapshot = snapshot->next) {
    if (!snapshot->refresh ||
        memcmp(&snapshot->given, snapshot->source, sizeof(cs_float)) == 0)
      continue;
    memcpy(&snapshot->given, snapshot->source, sizeof(cs_float));
    if (give)
      memcpy(p->ar[snapshot->output_index], snapshot->source,
             sizeof(cs_float));
  }
}

static cs_float *pbr_output_target(const UOPCODE *p, int32_t index)
{
  return p->isolate_outputs ? p->output_work[index] : p->ar[index];
}

/* Save every overlapping source before writing any caller output. Returning
   (gB, gA) into (gA, gB) must read both old values before either write. The
   output-copy pass reads these snapshots instead of the shared sources.
   Storage comes from init and follows the same copy rules as other UDO buffers. */
static int32_t udo_snapshot_outputs(CSOUND *csound, UOPCODE *p,
                                     int32_t allowAllocation)
{
  UDO_OUTPUT_SNAPSHOT *snapshot;
  for (snapshot = p->output_snapshots; snapshot != NULL;
       snapshot = snapshot->next) {
    CS_VARIABLE *var = snapshot->variable;
    if (snapshot->source == NULL ||
        snapshot->source == &var->memBlock->value ||
        (!allowAllocation && !snapshot->active))
      continue;
    if (!allowAllocation && (var->varType == &CS_VAR_TYPE_I ||
                             var->varType == &CS_VAR_TYPE_b ||
                             var->subType == &CS_VAR_TYPE_I))
      continue;
    /* AUXCH nodes embedded in the snapshot must be freed with it. */
    OPCODE_EXECUTION execution;
    opcode_execution_copy(csound, &execution, p->ip, &snapshot->auxchp);
    int32_t result = udo_copy_value(csound, var, &var->memBlock->value,
                                    snapshot->source, p->ip,
                                    1, allowAllocation);
    opcode_execution_leave(&execution);
    if (UNLIKELY(result != OK))
      return NOTOK;
  }
  return OK;
}

void free_user_opcode_buffers(CSOUND *csound, UOPCODE *opcode)
{
  udo_free_output_snapshots(csound, opcode);
  free_rate_converters(csound, opcode->cvt_in);
  free_rate_converters(csound, opcode->cvt_out);
  opcode->cvt_in = NULL;
  opcode->cvt_out = NULL;
}

static int32_t udo_has_rate_converter(const UOPCODE *opcode)
{
  return opcode->cvt_in != NULL || opcode->cvt_out != NULL;
}

/* The entry says so, unless a redefinition took the performance pass away while
   a note that performs the call is held: that one keeps its chain. */
static int32_t udo_call_is_init_only(CSOUND *csound, const UOPCODE *opcode,
                                     const INSDS *parent)
{
  const OPDS *op = NULL;

  if (opcode == NULL || opcode->h.optext == NULL ||
      opcode->h.optext->t.oentry == NULL ||
      entry_perf(opcode->h.optext->t.oentry) != NULL)
    return 0;
  if (!perf_chain_is_current(csound, parent))
    for (op = parent->nxtp; op != NULL && op != &opcode->h; op = op->nxtp);
  return op == NULL;
}

static int32_t insds_owns_deactivation_head(const INSDS *instance)
{
  const OPDS *head;

  if (instance == NULL || instance->opcod_deact == NULL) {
    return 0;
  }
  head = (const OPDS *)instance->opcod_deact;
  return head->insdshead == instance;
}

static int32_t insds_has_deferred_lifecycle_work(const INSDS *instance)
{
  return instance == NULL || instance->xtratim != 0 ||
         instance->nxtd != NULL || instance->fdchp != NULL ||
         insds_owns_deactivation_head(instance) ||
         instance->subins_deact != NULL;
}

static int32_t udo_frame_can_be_recycled(CSOUND *csound,
                                         const UOPCODE *opcode,
                                         const INSDS *parent,
                                         const INSDS *child)
{
  /* The compiler removes the perf callback from each init-only UDO's concrete
     OENTRY, which is the call-site contract used when building performance
     chains. The caller's duration and the child frame's internal links do not
     say whether this call can perform. Rate converters are normally released
     when the parent follows its UDO deactivation chain, so keep that path when
     present. A retained UDO deactivation node may live in this frame's opcode
     storage, so its frame must also remain valid until the parent deactivates.
     An inherited chain head owned by the parent is only a link to the previous
     sibling call and can safely be restored before recycling this child.
     Opcode AUXCH allocations remain attached to the inactive INSDS for reuse;
     unlike deferred lifecycle work, they do not depend on local variable
     ownership and therefore do not block recycling. */
  return parent != NULL && child != NULL &&
         udo_call_is_init_only(csound, opcode, parent) &&
         !insds_has_deferred_lifecycle_work(child) &&
         !udo_has_rate_converter(opcode);
}

void recycle_init_only_udo_instances(CSOUND *csound, INSDS *parent)
{
  UOPCODE *opcode;
  INSDS *child;

  /* Recycle after the complete init chain has materialised outputs and linked
     resources. Walking from the top lets each child expose the previous entry
     before its frame is returned to the free list. */
  while (parent != NULL) {
#if CSOUND_SPINLOCK_AVAILABLE
    if (csound->realtime_locks_initialized)
      csoundSpinLock(&csound->alloc_spinlock);
#endif
    if (parent->opcod_deact == NULL) {
#if CSOUND_SPINLOCK_AVAILABLE
      if (csound->realtime_locks_initialized)
        csoundSpinUnLock(&csound->alloc_spinlock);
#endif
      break;
    }
    opcode = (UOPCODE *)parent->opcod_deact;
    child = opcode->ip;
    if (!udo_frame_can_be_recycled(csound, opcode, parent, child)) {
#if CSOUND_SPINLOCK_AVAILABLE
      if (csound->realtime_locks_initialized)
        csoundSpinUnLock(&csound->alloc_spinlock);
#endif
      break;
    }
    parent->opcod_deact = child->opcod_deact;
    child->opcod_deact = NULL;
    opcode->ip = NULL;
    opcode->buf = NULL;
    opcode->parent_ip = NULL;
    opcode->h.perf = (SUBR)useropcd_init_only;
#if CSOUND_SPINLOCK_AVAILABLE
    if (csound->realtime_locks_initialized)
      csoundSpinUnLock(&csound->alloc_spinlock);
#endif
    udo_free_output_snapshots(csound, opcode);
    recycle_udo_instance(csound, child);
  }
}

static inline void rewire_argpp(CSOUND *csound, OPDS *chain, int32_t index,
                                cs_float *argPtr, const char *structPath);
static cs_float *pbr_resolve_struct_target(CSOUND *csound, cs_float *argPtr,
                                        const char *structPath);

typedef struct pbr_plan_builder {
  PBR_ALIAS_ENTRY *aliases;
  int32_t alias_count;
  int32_t alias_capacity;
  PBR_REWIRE_ENTRY *init_entries;
  int32_t init_count;
  int32_t init_capacity;
  PBR_REWIRE_ENTRY *perf_entries;
  int32_t perf_count;
  int32_t perf_capacity;
  PBR_SEED_ENTRY   *seed_entries;
  int32_t seed_count;
  int32_t seed_capacity;
  unsigned char *input_written;
} PBR_PLAN_BUILDER;

static size_t pbr_name_key_length(const char *var_name) {
  size_t len = 0;

  if (var_name == NULL) {
    return 0;
  }

  while (var_name[len] != '\0' && var_name[len] != '.' &&
         var_name[len] != ':' && var_name[len] != '@' &&
         var_name[len] != '[') {
    len++;
  }

  return len;
}

static int32_t pbr_names_match(const char *lhs, const char *rhs) {
  size_t lhs_len;
  size_t rhs_len;

  if (lhs == NULL || rhs == NULL) {
    return 0;
  }

  lhs_len = pbr_name_key_length(lhs);
  rhs_len = pbr_name_key_length(rhs);

  return lhs_len == rhs_len && strncmp(lhs, rhs, lhs_len) == 0;
}

static const char *pbr_get_arg_name(const ARG *arg, const char *raw_name) {
  if (arg != NULL &&
      (arg->type == ARG_LOCAL || arg->type == ARG_GLOBAL) &&
      arg->argPtr != NULL) {
    const CS_VARIABLE *var = (const CS_VARIABLE *)arg->argPtr;
    if (var->varName != NULL) {
      return var->varName;
    }
  }

  return raw_name;
}

static const char *pbr_get_struct_path(const ARG *arg,
                                       const char *raw_name,
                                       size_t *path_len) {
  const char *struct_path = arg != NULL ? arg->structPath : NULL;
  size_t len = 0;

  if ((struct_path == NULL || *struct_path == '\0') && raw_name != NULL) {
    const char *dot = strchr(raw_name, '.');
    if (dot != NULL && dot[1] != '\0') {
      struct_path = dot + 1;
    }
  }

  if (struct_path == NULL || *struct_path == '\0') {
    if (path_len != NULL) {
      *path_len = 0;
    }
    return NULL;
  }

  while (struct_path[len] != '\0' && struct_path[len] != ':' &&
         struct_path[len] != '@' && struct_path[len] != '[') {
    len++;
  }

  if (path_len != NULL) {
    *path_len = len;
  }

  return len > 0 ? struct_path : NULL;
}

static char *pbr_dup_struct_path(CSOUND *csound,
                                 const ARG *arg,
                                 const char *raw_name) {
  size_t path_len = 0;
  const char *struct_path = pbr_get_struct_path(arg, raw_name, &path_len);

  return struct_path != NULL ? cs_strndup(csound, struct_path, path_len) : NULL;
}

static int32_t pbr_arg_has_struct_path(const ARG *arg, const char *raw_name) {
  size_t path_len = 0;
  return pbr_get_struct_path(arg, raw_name, &path_len) != NULL && path_len > 0;
}

static int32_t pbr_struct_paths_match(const char *stored_path,
                                      const ARG *arg,
                                      const char *raw_name) {
  size_t path_len = 0;
  const char *struct_path = pbr_get_struct_path(arg, raw_name, &path_len);

  if (struct_path == NULL) {
    return stored_path == NULL || *stored_path == '\0';
  }

  if (stored_path == NULL) {
    return 0;
  }

  return strlen(stored_path) == path_len &&
    strncmp(stored_path, struct_path, path_len) == 0;
}

static int32_t pbr_alias_find(const PBR_ALIAS_ENTRY *aliases,
                              int32_t alias_count,
                              const char *name) {
  int32_t i;

  if (name == NULL) {
    return -1;
  }

  for (i = 0; i < alias_count; i++) {
    if (strcmp(aliases[i].name, name) == 0) {
      return i;
    }
  }

  return -1;
}

static int32_t pbr_alias_lookup_exact(const PBR_ALIAS_ENTRY *aliases,
                                      int32_t alias_count,
                                      const char *var_name) {
  int32_t i;

  if (var_name == NULL) {
    return -1;
  }

  for (i = 0; i < alias_count; i++) {
    if (strcmp(aliases[i].name, var_name) == 0) {
      return aliases[i].ar_index;
    }
  }

  return -1;
}

static int32_t pbr_alias_lookup_base(const PBR_ALIAS_ENTRY *aliases,
                                     int32_t alias_count,
                                     const char *var_name) {
  int32_t i;

  if (var_name == NULL) {
    return -1;
  }

  for (i = 0; i < alias_count; i++) {
    if (pbr_names_match(aliases[i].name, var_name)) {
      return aliases[i].ar_index;
    }
  }

  return -1;
}


static int32_t pbr_lookup_arg_alias(const PBR_PLAN_BUILDER *builder,
                                    const char *arg_name,
                                    const char *raw_name) {
  int32_t ar_index = pbr_alias_lookup_exact(builder->aliases,
                                            builder->alias_count,
                                            raw_name);
  if (ar_index >= 0) {
    return ar_index;
  }

  if (arg_name != raw_name) {
    ar_index = pbr_alias_lookup_exact(builder->aliases,
                                      builder->alias_count,
                                      arg_name);
    if (ar_index >= 0) {
      return ar_index;
    }
  }

  ar_index = pbr_alias_lookup_base(builder->aliases,
                                   builder->alias_count,
                                   raw_name);
  if (ar_index >= 0) {
    return ar_index;
  }

  return arg_name != raw_name ?
    pbr_alias_lookup_base(builder->aliases, builder->alias_count, arg_name) :
    -1;
}

static int32_t pbr_ensure_alias_capacity(CSOUND *csound,
                                         PBR_PLAN_BUILDER *builder,
                                         int32_t needed) {
  if (needed > builder->alias_capacity) {
    int32_t new_capacity = builder->alias_capacity > 0 ?
      builder->alias_capacity * 2 : 8;
    PBR_ALIAS_ENTRY *grown;

    while (new_capacity < needed) {
      new_capacity *= 2;
    }

    grown = builder->aliases == NULL ?
      (PBR_ALIAS_ENTRY *)csound->Malloc(csound,
                                        (size_t)new_capacity *
                                        sizeof(PBR_ALIAS_ENTRY)) :
      (PBR_ALIAS_ENTRY *)csound->ReAlloc(csound, builder->aliases,
                                         (size_t)new_capacity *
                                         sizeof(PBR_ALIAS_ENTRY));
    if (grown == NULL) {
      return NOTOK;
    }

    builder->aliases = grown;
    builder->alias_capacity = new_capacity;
  }

  return OK;
}

static int32_t pbr_add_alias(CSOUND *csound,
                             PBR_PLAN_BUILDER *builder,
                             const char *name,
                             int32_t ar_index) {
  int32_t slot;

  if (name == NULL) {
    return OK;
  }

  slot = pbr_alias_find(builder->aliases, builder->alias_count, name);
  if (slot >= 0) {
    builder->aliases[slot].ar_index = ar_index;
    return OK;
  }

  if (pbr_ensure_alias_capacity(csound, builder, builder->alias_count + 1) != OK) {
    return NOTOK;
  }

  builder->aliases[builder->alias_count].name =
    cs_strndup(csound, name, strlen(name));
  if (builder->aliases[builder->alias_count].name == NULL) {
    return NOTOK;
  }
  builder->aliases[builder->alias_count].ar_index = ar_index;
  builder->alias_count++;

  return OK;
}

static int32_t pbr_ensure_entry_capacity(CSOUND *csound,
                                         PBR_REWIRE_ENTRY **entries,
                                         int32_t *capacity,
                                         int32_t needed) {
  if (needed > *capacity) {
    int32_t new_capacity = *capacity > 0 ? *capacity * 2 : 16;
    PBR_REWIRE_ENTRY *grown;

    while (new_capacity < needed) {
      new_capacity *= 2;
    }

    grown = *entries == NULL ?
      (PBR_REWIRE_ENTRY *)csound->Malloc(csound,
                                         (size_t)new_capacity *
                                         sizeof(PBR_REWIRE_ENTRY)) :
      (PBR_REWIRE_ENTRY *)csound->ReAlloc(csound, *entries,
                                          (size_t)new_capacity *
                                          sizeof(PBR_REWIRE_ENTRY));
    if (grown == NULL) {
      return NOTOK;
    }

    *entries = grown;
    *capacity = new_capacity;
  }

  return OK;
}

static int32_t pbr_append_entry(CSOUND *csound,
                                PBR_REWIRE_ENTRY **entries,
                                int32_t *count,
                                int32_t *capacity,
                                size_t opcode_mem_offset,
                                int32_t arg_index,
                                int32_t ar_index,
                                const ARG *arg,
                                const char *raw_name) {
  PBR_REWIRE_ENTRY *entry;

  if (pbr_ensure_entry_capacity(csound, entries, capacity, *count + 1) != OK) {
    return NOTOK;
  }

  entry = &((*entries)[*count]);
  entry->opcode_mem_offset = opcode_mem_offset;
  entry->arg_index = arg_index;
  entry->ar_index = ar_index;
  entry->structPath = pbr_dup_struct_path(csound, arg, raw_name);
  (*count)++;

  return OK;
}

static int32_t pbr_append_seed(CSOUND *csound,
                               PBR_SEED_ENTRY **entries,
                               int32_t *count,
                               int32_t *capacity,
                               int32_t output_ar_index,
                               int32_t input_ar_index,
                               int32_t work_ar_index,
                               const ARG *input_arg,
                               const char *input_raw_name) {
  PBR_SEED_ENTRY *entry;

  if (*count >= *capacity) {
    int32_t new_capacity = *capacity > 0 ? *capacity * 2 : 8;
    PBR_SEED_ENTRY *grown;
    while (new_capacity <= *count) {
      new_capacity *= 2;
    }
    grown = *entries == NULL ?
      (PBR_SEED_ENTRY *)csound->Malloc(csound,
                                       (size_t)new_capacity *
                                       sizeof(PBR_SEED_ENTRY)) :
      (PBR_SEED_ENTRY *)csound->ReAlloc(csound, *entries,
                                        (size_t)new_capacity *
                                        sizeof(PBR_SEED_ENTRY));
    if (grown == NULL) {
      return NOTOK;
    }
    *entries = grown;
    *capacity = new_capacity;
  }

  entry = &((*entries)[*count]);
  entry->output_ar_index = output_ar_index;
  entry->input_ar_index = input_ar_index;
  entry->work_ar_index = work_ar_index;
  entry->input_struct_path = pbr_dup_struct_path(csound, input_arg,
                                                 input_raw_name);
  (*count)++;

  return OK;
}

static int32_t pbr_find_seed_work_output(const PBR_SEED_ENTRY *entries,
                                         int32_t entry_count,
                                         int32_t input_ar_index,
                                         const ARG *input_arg,
                                         const char *input_raw_name) {
  int32_t i;

  for (i = 0; i < entry_count; i++) {
    const PBR_SEED_ENTRY *entry = &entries[i];
    if (entry->input_ar_index == input_ar_index &&
        pbr_struct_paths_match(entry->input_struct_path,
                               input_arg, input_raw_name)) {
      return entry->work_ar_index;
    }
  }

  return -1;
}

static int32_t pbr_can_rewire_xout_source(const char *raw_name) {
  if (raw_name == NULL) {
    return 0;
  }

  return strchr(raw_name, '[') == NULL && strchr(raw_name, '@') == NULL;
}

static int32_t pbr_output_has_local_writer(CSOUND *csound, OPCODINFO *info,
                                           const ARG *arg, const char *name) {
  CS_VARIABLE *variable;
  OPTXT *text = (OPTXT *)info->ip;
  if (arg != NULL && arg->type != ARG_LOCAL) return 0;
  if (name == NULL || *name == '\0' || strchr(name, '@') != NULL) return 0;
  /* The first plan precedes ARG creation. Search only the local pool: global
     writes must keep targeting the global, even when it is also an output. */
  char *base = cs_strndup(csound, name, pbr_name_key_length(name));
  variable = cs_hash_table_get(csound, info->ip->varPool->table, base);
  csound->Free(csound, base);
  if (variable == NULL) return 0;
  while ((text = text->nxtop) != NULL) {
    ARGLST *outputs = text->t.outlist;
    if (outputs == NULL) continue;
    for (int32_t i = 0; i < outputs->count; i++) {
      if (pbr_names_match(outputs->arg[i], name)) return 1;
    }
  }
  /* System values such as sr are set outside the UDO's opcode chain. */
  return 0;
}

/* xout processing rewrites aliases to output slots.  Query the original xin
   declaration so duplicate pass-through detection is not affected by earlier
   xout entries mutating the alias table. */
static int32_t pbr_lookup_xin_alias(OPCODINFO *udoinfo,
                                    OPTXT *xin_optxt,
                                    const char *var_name) {
  int32_t exact_pass;

  if (udoinfo == NULL || xin_optxt == NULL || udoinfo->in_arg_pool == NULL ||
      xin_optxt->t.outlist == NULL || var_name == NULL) {
    return -1;
  }

  for (exact_pass = 1; exact_pass >= 0; exact_pass--) {
    CS_VARIABLE *param = udoinfo->in_arg_pool->head;
    ARG *xin_arg = xin_optxt->t.outArgs;
    ARGLST *xin_outlist = xin_optxt->t.outlist;
    int32_t i;

    for (i = 0; i < udoinfo->inchns && i < xin_outlist->count && param != NULL;
         i++, param = param->next,
         xin_arg = xin_arg != NULL ? xin_arg->next : NULL) {
      int32_t ar_index = udoinfo->outchns + i;
      const char *xin_varname = xin_outlist->arg[i];
      const char *resolved_name = pbr_get_arg_name(xin_arg, xin_varname);
      const char *names[3] = { xin_varname, resolved_name, param->varName };
      int32_t j;

      for (j = 0; j < 3; j++) {
        const char *candidate = names[j];
        if (candidate == NULL) {
          continue;
        }
        if (exact_pass ? strcmp(candidate, var_name) == 0 :
            pbr_names_match(candidate, var_name)) {
          return ar_index;
        }
      }
    }
  }

  return -1;
}

static void pbr_collect_io_aliases(CSOUND *csound,
                                   OPCODINFO *udoinfo,
                                   OPTXT *xin_optxt,
                                   OPTXT *xout_optxt,
                                   size_t xout_opcode_mem_offset,
                                   PBR_PLAN_BUILDER *builder) {
  IGN(xout_opcode_mem_offset);

  if (udoinfo == NULL) {
    return;
  }

  if (xin_optxt != NULL && udoinfo->in_arg_pool != NULL &&
      xin_optxt->t.outlist != NULL) {
    CS_VARIABLE *param = udoinfo->in_arg_pool->head;
    ARG *xin_arg = xin_optxt->t.outArgs;
    ARGLST *xin_outlist = xin_optxt->t.outlist;
    int32_t i;

    for (i = 0; i < udoinfo->inchns && i < xin_outlist->count && param != NULL;
         i++, param = param->next, xin_arg = xin_arg != NULL ? xin_arg->next : NULL) {
      int32_t ar_index = udoinfo->outchns + i;
      const char *xin_varname = xin_outlist->arg[i];
      const char *resolved_name = pbr_get_arg_name(xin_arg, xin_varname);

      pbr_add_alias(csound, builder, xin_varname, ar_index);
      if (resolved_name != xin_varname) {
        pbr_add_alias(csound, builder, resolved_name, ar_index);
      }
      if (param->varName != NULL && xin_varname != NULL &&
          strcmp(param->varName, xin_varname) != 0) {
        pbr_add_alias(csound, builder, param->varName, ar_index);
      }
    }
  }

  if (xout_optxt != NULL && xout_optxt->t.inlist != NULL) {
    ARG *xout_arg = xout_optxt->t.inArgs;
    ARGLST *xout_inlist = xout_optxt->t.inlist;
    int32_t i;

    for (i = 0; i < udoinfo->outchns && i < xout_inlist->count;
         i++, xout_arg = xout_arg != NULL ? xout_arg->next : NULL) {
      const char *raw_name = xout_inlist->arg[i];
      const char *resolved_name = pbr_get_arg_name(xout_arg, raw_name);
      int32_t source_ar_index = -1;

      /* Only redirect local writers. Other sources retain their own storage
         and are copied into the caller's output after the body runs. */
      if (!pbr_output_has_local_writer(csound, udoinfo, xout_arg, raw_name))
        continue;

      if (pbr_can_rewire_xout_source(raw_name)) {
        source_ar_index = pbr_lookup_xin_alias(udoinfo, xin_optxt,
                                               resolved_name);
        if (source_ar_index < 0 && resolved_name != raw_name) {
          source_ar_index = pbr_lookup_xin_alias(udoinfo, xin_optxt,
                                                 raw_name);
        }
      }

      if (source_ar_index >= (int32_t)udoinfo->outchns) {
        int32_t work_ar_index =
          pbr_find_seed_work_output(builder->seed_entries, builder->seed_count,
                                    source_ar_index, xout_arg, raw_name);
        /* Pass-through: xout reads from a xin-aliased variable.
           Redirect the alias to the output slot so internal opcodes write to
           the caller's output pointer (like a native opcode's output field),
           and record a seed entry so the output is initialised from the input
           value before the internal chain runs.  Duplicate pass-through xouts
           share the first output slot as their mutable work value. */
        if (work_ar_index < 0) {
          work_ar_index = i;
          if (pbr_arg_has_struct_path(xout_arg, raw_name)) {
            pbr_add_alias(csound, builder, raw_name, i);
            if (resolved_name != raw_name && strchr(resolved_name, '.') != NULL) {
              pbr_add_alias(csound, builder, resolved_name, i);
            }
          } else {
            pbr_add_alias(csound, builder, resolved_name, i);
            if (resolved_name != raw_name) {
              pbr_add_alias(csound, builder, raw_name, i);
            }
          }
        }
        pbr_append_seed(csound, &builder->seed_entries, &builder->seed_count,
                        &builder->seed_capacity, i, source_ar_index,
                        work_ar_index, xout_arg, raw_name);
        continue;
      }

      /* Repeated local outputs share the first writer. xout records that
         pointer for each position and the output copy fills the other slots. */
      /* A member must keep the storage owned by its local struct. Rewiring
         the whole struct's writer onto a scalar output loses that storage. */
      if (pbr_arg_has_struct_path(xout_arg, raw_name))
        continue;
      if (pbr_alias_lookup_exact(builder->aliases, builder->alias_count,
                                  raw_name) >= 0)
        continue;
      pbr_add_alias(csound, builder, raw_name, i);
      pbr_add_alias(csound, builder, resolved_name, i);
    }
  }
}

static void pbr_collect_rewire_entries(CSOUND *csound,
                                       OPCODINFO *udoinfo,
                                       PBR_PLAN_BUILDER *builder) {
  OPTXT *optxt = (OPTXT *)udoinfo->ip;
  size_t opcode_mem_offset = 0;

  while ((optxt = optxt->nxtop) != NULL) {
    TEXT *ttp = &optxt->t;
    OENTRY *ep = ttp->oentry;
    const char *opname;
    size_t current_offset = opcode_mem_offset;

    if (ep == NULL || ep->opname == NULL) {
      continue;
    }

    opname = ttp->opcod != NULL ? ttp->opcod : ep->opname;
    opcode_mem_offset += ep->dsblksiz;

    if (strcmp(ep->opname, "endin") == 0 || strcmp(ep->opname, "endop") == 0) {
      break;
    }

    if (strcmp(opname, "xin") == 0) {
      continue;
    }

    if (ttp->outlist != NULL) {
      ARG *arg = ttp->outArgs;
      int32_t i;

      for (i = 0; i < ttp->outlist->count;
           i++, arg = arg != NULL ? arg->next : NULL) {
        const char *arg_name = pbr_get_arg_name(arg, ttp->outlist->arg[i]);
        int32_t ar_index = pbr_lookup_arg_alias(builder, arg_name,
                                                ttp->outlist->arg[i]);
        if (ar_index < 0) {
          continue;
        }
        if (ar_index >= (int32_t) udoinfo->outchns) {
          builder->input_written[ar_index - udoinfo->outchns] = 1;
        }

        if (ep->init != NULL) {
          pbr_append_entry(csound, &builder->init_entries, &builder->init_count,
                           &builder->init_capacity, current_offset, i,
                           ar_index, arg, ttp->outlist->arg[i]);
        }
        if (entry_perf(ep) != NULL) {
          pbr_append_entry(csound, &builder->perf_entries, &builder->perf_count,
                           &builder->perf_capacity, current_offset, i,
                           ar_index, arg, ttp->outlist->arg[i]);
        }
      }
    }

    if (ttp->inlist != NULL) {
      ARG *arg = ttp->inArgs;
      /* Inputs follow the outputs the call gives, or the slots the opcode
         declares if those are more, as setup_opcode_argpp lays them out:
         "*" declares one slot however many outputs the call gives. */
      int32_t actual_outcount = count_args(LOAD_LINK(ep->outypes));
      int32_t i;

      if (ttp->outlist != NULL && ttp->outlist->count > actual_outcount) {
        actual_outcount = ttp->outlist->count;
      }

      for (i = 0; i < ttp->inlist->count;
           i++, arg = arg != NULL ? arg->next : NULL) {
        const char *arg_name = pbr_get_arg_name(arg, ttp->inlist->arg[i]);
        int32_t ar_index = pbr_lookup_arg_alias(builder, arg_name,
                                                ttp->inlist->arg[i]);
        if (ar_index < 0) {
          continue;
        }
        /* A UDO or an Opcode object given the argument can write it, and the
           body must see that write, as it does for a variable. */
        if (ar_index >= (int32_t) udoinfo->outchns &&
            (ep->useropinfo != NULL ||
             (LOAD_LINK(ep->intypes) != NULL &&
              strncmp(LOAD_LINK(ep->intypes), ":Opcode;", 8) == 0))) {
          builder->input_written[ar_index - udoinfo->outchns] = 1;
        }

        if (ep->init != NULL) {
          pbr_append_entry(csound, &builder->init_entries, &builder->init_count,
                           &builder->init_capacity, current_offset,
                           actual_outcount + i, ar_index,
                           arg, ttp->inlist->arg[i]);
        }
        if (entry_perf(ep) != NULL) {
          pbr_append_entry(csound, &builder->perf_entries, &builder->perf_count,
                           &builder->perf_capacity, current_offset,
                           actual_outcount + i, ar_index,
                           arg, ttp->inlist->arg[i]);
        }
      }
    }
  }
}

static void pbr_free_entries(CSOUND *csound,
                             PBR_REWIRE_ENTRY *entries,
                             int32_t entry_count) {
  int32_t i;

  if (entries == NULL) {
    return;
  }

  for (i = 0; i < entry_count; i++) {
    csound->Free(csound, entries[i].structPath);
  }

  csound->Free(csound, entries);
}

static void pbr_free_seed_entries(CSOUND *csound,
                                  PBR_SEED_ENTRY *entries,
                                  int32_t entry_count) {
  int32_t i;

  if (entries == NULL) {
    return;
  }

  for (i = 0; i < entry_count; i++) {
    csound->Free(csound, entries[i].input_struct_path);
  }

  csound->Free(csound, entries);
}

static void pbr_free_aliases(CSOUND *csound,
                             PBR_ALIAS_ENTRY *aliases,
                             int32_t alias_count) {
  int32_t i;

  if (aliases == NULL) {
    return;
  }

  for (i = 0; i < alias_count; i++) {
    csound->Free(csound, aliases[i].name);
  }

  csound->Free(csound, aliases);
}

static void pbr_free_plan(CSOUND *csound, PBR_REWIRE_PLAN *plan) {
  if (plan == NULL) {
    return;
  }

  pbr_free_entries(csound, plan->init_entries, plan->init_count);
  pbr_free_entries(csound, plan->perf_entries, plan->perf_count);
  pbr_free_seed_entries(csound, plan->seed_entries, plan->seed_count);
  pbr_free_aliases(csound, plan->aliases, plan->alias_count);
  csound->Free(csound, plan->input_written);
  csound->Free(csound, plan);
}

static void pbr_free_var_pool(CSOUND *csound, CS_VAR_POOL *pool) {
  CS_VARIABLE *var;

  if (pool == NULL) {
    return;
  }

  for (var = pool->head; var != NULL; var = var->next) {
    csound->Free(csound, var->varName);
  }

  csoundFreeVarPool(csound, pool);
}

static char *pbr_get_opcode_mem_start(INSDS *lcurip) {
  INSTRTXT *tp;

  if (lcurip == NULL || lcurip->instr == NULL || lcurip->lclbas == NULL) {
    return NULL;
  }

  tp = lcurip->instr;
  return (char *)lcurip->lclbas + tp->varPool->poolSize +
    (tp->varPool->varCount * CS_FLOAT_ALIGN(CS_VAR_TYPE_OFFSET));
}

/* A string literal's text is the string pool's, shared by every use of the
   literal, and nothing in the caller stands behind it for a by-reference write
   to reach. The call's arguments say which input is one: a string variable is
   not a literal whatever its STRINGDAT holds, a plugin's borrowed text
   included. An Opcode object's TEXT lists its latest init or perf call's. */
static int32_t pbr_is_string_literal(const UOPCODE *p, const cs_float *arg) {
  const ARG *a;

  if (arg == NULL || csoundGetTypeForArg(arg) != &CS_VAR_TYPE_S) {
    return 0;
  }
  for (a = p->h.optext->t.inArgs; a != NULL; a = a->next) {
    if (a->type == ARG_STRING && a->argPtr == arg) {
      return 1;
    }
  }
  return 0;
}

/* A numeric constant or a reserved global (sr, 0dbfs...) is storage the whole
   orchestra reads; a body that writes the argument may not work on it in
   place. */
static int32_t pbr_is_shared_numeric(const cs_float *arg) {
  const CS_TYPE *type = csoundGetTypeForArg(arg);
  return type == &CS_VAR_TYPE_C || type == &CS_VAR_TYPE_R;
}

static int32_t pbr_is_written_constant(const UOPCODE *p, int32_t input_index,
                                       const cs_float *arg) {
  const unsigned char *written = p->buf->opcode_info->pbr_plan != NULL ?
    p->buf->opcode_info->pbr_plan->input_written : NULL;

  return arg != NULL && written != NULL && written[input_index] &&
    pbr_is_shared_numeric(arg);
}

/* An input the body works on through xin's own variable, not in place: one
   sharing caller storage with an output, which the body overwrites, a string
   literal, and a numeric constant the body writes, which it must not reach.
   pbr_snapshot_colliding_inputs() refreshes that variable before the body
   runs, as a classic UDO's xin does. */
static int32_t pbr_input_uses_xin_copy(const UOPCODE *p, int32_t input_index,
                                       const cs_float *input) {
  int32_t j;

  if (pbr_is_string_literal(p, input) ||
      pbr_is_written_constant(p, input_index, input)) {
    return 1;
  }
  for (j = 0; j < p->buf->opcode_info->outchns; j++) {
    if (p->ar[j] == input) {
      return 1;
    }
  }
  return 0;
}

static void pbr_apply_entries(CSOUND *csound,
                              UOPCODE *p,
                              OPDS *chain,
                              char *op_mem_start,
                              XIN *xin,
                              const PBR_REWIRE_ENTRY *entries,
                              int32_t entry_count) {
  int32_t max_ar_index;
  int32_t i;

  IGN(chain);

  if (p == NULL || p->buf == NULL || p->buf->opcode_info == NULL ||
      op_mem_start == NULL) {
    return;
  }

  max_ar_index = p->buf->opcode_info->outchns + p->buf->opcode_info->inchns;

  for (i = 0; i < entry_count; i++) {
    const PBR_REWIRE_ENTRY *entry = &entries[i];
    cs_float *target;

    if (entry->ar_index < 0 || entry->ar_index >= max_ar_index) {
      continue;
    }

    target = entry->ar_index < p->buf->opcode_info->outchns ?
      pbr_output_target(p, entry->ar_index) : p->ar[entry->ar_index];
    if (xin != NULL &&
        entry->ar_index >= p->buf->opcode_info->outchns &&
        pbr_input_uses_xin_copy(p, entry->ar_index -
                                p->buf->opcode_info->outchns, target)) {
      target = xin->args[entry->ar_index - p->buf->opcode_info->outchns];
    }

    rewire_argpp(csound,
                 (OPDS *)(op_mem_start + entry->opcode_mem_offset),
                 entry->arg_index,
                 target,
                 entry->structPath);
  }
}

static int32_t pbr_copy_value(CSOUND *csound, cs_float *dst, cs_float *src,
                              INSDS *ctx, int32_t allowAllocation) {
  const CS_TYPE *dst_type;
  const CS_TYPE *src_type;
  const CS_TYPE *type;

  if (dst == NULL || src == NULL || dst == src) {
    return OK;
  }

  dst_type = csoundGetTypeForArg(dst);
  src_type = csoundGetTypeForArg(src);
  type = dst_type != NULL && dst_type->copyValue != NULL
    ? dst_type : src_type;
  if (type == &CS_VAR_TYPE_ARRAY) {
    const ARRAYDAT *sourceArray = (const ARRAYDAT *)src;

    if (sourceArray->arrayType != NULL &&
        sourceArray->arrayType->userDefinedType) {
      return csound_array_copy_independent(
        csound, (ARRAYDAT *)dst, sourceArray, ctx,
        allowAllocation ? CSOUND_ARRAY_COPY_ALLOW_ALLOCATION
                        : CSOUND_ARRAY_COPY_NO_ALLOCATION);
    }
  }
  if (type != NULL && type->userDefinedType) {
    return csound_copy_struct_value(
      csound, type, dst, src, ctx,
      allowAllocation ? CSOUND_STRUCT_COPY_INDEPENDENT_ALLOW_ALLOCATION
                      : CSOUND_STRUCT_COPY_INDEPENDENT_NO_ALLOCATION);
  }
  if (type != NULL && type->copyValue != NULL) {
    type->copyValue(csound, type, dst, src, ctx);
  }
  else {
    *dst = *src;
  }
  return OK;
}

static XIN *pbr_find_xin(INSDS *lcurip) {
  OPDS *op;

  if (lcurip == NULL) {
    return NULL;
  }

  for (op = (OPDS *)lcurip->nxti; op != NULL; op = op->nxti) {
    const OENTRY *entry = op->optext != NULL ? text_entry(&op->optext->t) : NULL;
    const char *opname = entry != NULL ? entry->opname : NULL;
    if (opname != NULL && strcmp(opname, "xin") == 0) {
      return (XIN *)op;
    }
  }

  return NULL;
}

static XOUT *udo_find_xout(INSDS *instance)
{
  for (OPDS *op = instance->nxti; op != NULL; op = op->nxti) {
    if (strcmp(text_entry(&op->optext->t)->opname, "xout") == 0)
      return (XOUT *)op;
  }
  return NULL;
}

/* A source outside the local writer chain can share storage with a caller
   output. Keep body writes in work buffers until all outputs are ready. */
static int32_t pbr_needs_output_work(CSOUND *csound, UOPCODE *p)
{
  XOUT *xout = udo_find_xout(p->ip);
  if (xout != NULL) {
    TEXT *text = &xout->h.optext->t;
    ARG *arg = text->inArgs;
    for (int32_t i = 0; i < text->inlist->count;
         i++, arg = arg != NULL ? arg->next : NULL) {
      if (!pbr_output_has_local_writer(csound, p->buf->opcode_info,
                                        arg, text->inlist->arg[i]))
        return 1;
    }
  }
  return 0;
}

static void pbr_use_local_output_storage(CSOUND *csound, UOPCODE *p)
{
  XOUT *xout = udo_find_xout(p->ip);
  if (xout == NULL) return;
  ARG *arg = xout->h.optext->t.inArgs;
  for (int32_t i = 0; i < p->buf->opcode_info->outchns && arg != NULL;
       i++, arg = arg->next) {
    if (arg->type == ARG_LOCAL && arg->argPtr != NULL) {
      CS_VARIABLE *var = arg->argPtr;
      /* The body's own variable storage also owns any AUXCH nodes its
         opcodes create. Do not move those nodes into disposable snapshots. */
      p->output_work[i] = pbr_resolve_struct_target(
        csound, p->ip->lclbas + var->memBlockIndex, arg->structPath);
    }
  }
}

/* keepInitRate: this refresh is for an input the body already ran with, so
   an i-rate constant argument is left as init left it, the way a classic
   UDO's xin leaves an i-rate input at k-rate: what init wrote lasts. */
static XIN *pbr_snapshot_colliding_inputs(CSOUND *csound,
                                          UOPCODE *p,
                                          INSDS *lcurip,
                                          int32_t allowAllocation,
                                          int32_t keepInitRate,
                                          int32_t *copyResult) {
  OPCODINFO *udoinfo;
  XIN *xin;
  int32_t i;

  if (copyResult != NULL) {
    *copyResult = OK;
  }
  if (p == NULL || p->buf == NULL || p->buf->opcode_info == NULL ||
      lcurip == NULL) {
    return NULL;
  }

  udoinfo = p->buf->opcode_info;
  xin = NULL;

  for (i = 0; i < udoinfo->inchns; i++) {
    cs_float *input = p->ar[udoinfo->outchns + i];

    if (pbr_input_uses_xin_copy(p, i, input)) {
      if (xin == NULL) {
        xin = pbr_find_xin(lcurip);
        if (xin == NULL) {
          return NULL;
        }
      }
      if (keepInitRate && input != NULL && pbr_is_shared_numeric(input) &&
          csoundGetTypeForArg(xin->args[i]) == &CS_VAR_TYPE_I) {
        continue;
      }
      if (UNLIKELY(pbr_copy_value(csound, xin->args[i], input,
                                  lcurip, allowAllocation) != OK)) {
        if (copyResult != NULL) {
          *copyResult = NOTOK;
        }
        return xin;
      }
    }
  }

  return xin;
}

static int32_t pbr_is_readonly_source(const UOPCODE *p, cs_float *src) {
  const CS_TYPE *src_type = src != NULL ? csoundGetTypeForArg(src) : NULL;
  return src_type == &CS_VAR_TYPE_C || src_type == &CS_VAR_TYPE_P ||
    src_type == &CS_VAR_TYPE_R || pbr_is_string_literal(p, src);
}

static int32_t pbr_seed_pass_through_outputs(CSOUND *csound,
                                             UOPCODE *p,
                                             INSDS *ctx,
                                             int32_t allowAllocation) {
  OPCODINFO *udoinfo;
  PBR_REWIRE_PLAN *plan;
  int32_t max_ar_index;
  int32_t i;

  if (p == NULL || p->buf == NULL || p->buf->opcode_info == NULL) {
    return OK;
  }

  udoinfo = p->buf->opcode_info;
  plan = udoinfo->pbr_plan;
  if (plan == NULL || plan->seed_entries == NULL) {
    return OK;
  }

  max_ar_index = udoinfo->outchns + udoinfo->inchns;
  for (i = 0; i < plan->seed_count; i++) {
    const PBR_SEED_ENTRY *entry = &plan->seed_entries[i];
    cs_float *dst;
    cs_float *src;

    if (entry->output_ar_index < 0 || entry->output_ar_index >= max_ar_index ||
        entry->input_ar_index < 0 || entry->input_ar_index >= max_ar_index) {
      continue;
    }

    dst = pbr_output_target(p, entry->output_ar_index);
    src = pbr_resolve_struct_target(csound, p->ar[entry->input_ar_index],
                                    entry->input_struct_path);
    if (UNLIKELY(pbr_copy_value(csound, dst, src, ctx,
                                allowAllocation) != OK)) {
      return NOTOK;
    }
  }
  return OK;
}

static int32_t pbr_sync_pass_through_outputs(CSOUND *csound,
                                             UOPCODE *p,
                                             INSDS *ctx,
                                             int32_t allowAllocation) {
  OPCODINFO *udoinfo;
  PBR_REWIRE_PLAN *plan;
  int32_t max_ar_index;
  int32_t i;

  if (p == NULL || p->buf == NULL || p->buf->opcode_info == NULL) {
    return OK;
  }

  udoinfo = p->buf->opcode_info;
  CS_VARIABLE *output = udoinfo->out_arg_pool->head;
  if (!allowAllocation &&
      UNLIKELY(udo_snapshot_outputs(csound, p, 0) != OK))
    return NOTOK;
  for (i = 0; i < udoinfo->outchns; i++, output = output->next) {
    cs_float *src = p->buf->iobufp_ptrs[i];
    cs_float *dst = p->ar[i];
    if (src != NULL && src != dst &&
        (allowAllocation || (output->varType != &CS_VAR_TYPE_I &&
                             output->varType != &CS_VAR_TYPE_b &&
                             output->subType != &CS_VAR_TYPE_I))) {
      if (UNLIKELY(udo_copy_value(csound, output, dst, src, p->parent_ip,
                                   1, allowAllocation) != OK))
        return NOTOK;
    }
  }
  plan = udoinfo->pbr_plan;
  if (plan == NULL || plan->seed_entries == NULL) {
    return OK;
  }

  max_ar_index = udoinfo->outchns + udoinfo->inchns;
  for (i = 0; i < plan->seed_count; i++) {
    const PBR_SEED_ENTRY *entry = &plan->seed_entries[i];
    cs_float *dst;
    cs_float *src;

    /* Fan the final work value out to duplicate xout positions. */
    if (entry->output_ar_index < 0 || entry->output_ar_index >= max_ar_index ||
        entry->work_ar_index < 0 || entry->work_ar_index >= max_ar_index ||
        entry->output_ar_index == entry->work_ar_index) {
      continue;
    }

    dst = p->ar[entry->output_ar_index];
    src = pbr_output_target(p, entry->work_ar_index);
    if (UNLIKELY(pbr_copy_value(csound, dst, src, ctx,
                                allowAllocation) != OK)) {
      return NOTOK;
    }
  }
  return OK;
}

static int32_t pbr_writeback_pass_through_inputs(CSOUND *csound,
                                                 UOPCODE *p,
                                                 INSDS *ctx,
                                                 int32_t allowAllocation) {
  OPCODINFO *udoinfo;
  PBR_REWIRE_PLAN *plan;
  int32_t max_ar_index;
  int32_t i;

  if (p == NULL || p->buf == NULL || p->buf->opcode_info == NULL) {
    return OK;
  }

  udoinfo = p->buf->opcode_info;
  plan = udoinfo->pbr_plan;
  if (plan == NULL || plan->seed_entries == NULL) {
    return OK;
  }

  max_ar_index = udoinfo->outchns + udoinfo->inchns;
  for (i = 0; i < plan->seed_count; i++) {
    const PBR_SEED_ENTRY *entry = &plan->seed_entries[i];
    cs_float *dst;
    cs_float *src;
    cs_float *input_base;

    if (entry->output_ar_index < 0 || entry->output_ar_index >= max_ar_index ||
        entry->input_ar_index < 0 || entry->input_ar_index >= max_ar_index ||
        entry->work_ar_index < 0 || entry->work_ar_index >= max_ar_index) {
      continue;
    }

    input_base = p->ar[entry->input_ar_index];
    if (pbr_is_readonly_source(p, input_base)) {
      continue;
    }

    /* Skip writeback when the caller's input variable is also bound to one
       of the UDO's output slots.  In that case the output was already
       materialised by xout/sync and writing the work value back would
       overwrite it.  This covers the #2061 scenario where the input is
       aliased to a non-pass-through output position. */
    {
      int32_t j;
      int32_t skip = 0;
      for (j = 0; j < udoinfo->outchns; j++) {
        if (j == entry->work_ar_index) {
          /* The work output slot is where the pass-through value is
             redirected; that alias is intentional, not a collision. */
          continue;
        }
        if (p->ar[j] == input_base) {
          skip = 1;
          break;
        }
      }
      if (skip) {
        continue;
      }
    }

    dst = pbr_resolve_struct_target(csound, input_base,
                                    entry->input_struct_path);
    src = pbr_output_target(p, entry->work_ar_index);
    if (UNLIKELY(pbr_copy_value(csound, dst, src, ctx,
                                allowAllocation) != OK)) {
      return NOTOK;
    }
  }
  return OK;
}

void build_user_opcode_rewire_plan(CSOUND *csound, OPCODINFO *udoinfo) {
  PBR_PLAN_BUILDER builder = {0};
  PBR_REWIRE_PLAN *plan;
  OPTXT *optxt;
  OPTXT *xin_optxt = NULL;
  OPTXT *xout_optxt = NULL;
  size_t opcode_mem_offset = 0;
  size_t xout_opcode_mem_offset = 0;

  if (udoinfo == NULL) {
    return;
  }

  pbr_free_plan(csound, udoinfo->pbr_plan);
  udoinfo->pbr_plan = NULL;

  plan = (PBR_REWIRE_PLAN *)csound->Calloc(csound, sizeof(PBR_REWIRE_PLAN));
  if (plan == NULL) {
    return;
  }

  udoinfo->pbr_plan = plan;

  if (!udoinfo->newStyle || udoinfo->ip == NULL) {
    return;
  }

  optxt = (OPTXT *)udoinfo->ip;
  while ((optxt = optxt->nxtop) != NULL) {
    OENTRY *ep = optxt->t.oentry;
    size_t current_offset = opcode_mem_offset;

    if (ep != NULL) {
      opcode_mem_offset += ep->dsblksiz;
    }

    if (optxt->t.opcod == NULL) {
      continue;
    }

    if (strcmp(optxt->t.opcod, "xin") == 0) {
      xin_optxt = optxt;
    } else if (strcmp(optxt->t.opcod, "xout") == 0) {
      xout_optxt = optxt;
      xout_opcode_mem_offset = current_offset;
    }
  }

  pbr_collect_io_aliases(csound, udoinfo, xin_optxt, xout_optxt,
                         xout_opcode_mem_offset, &builder);
  builder.input_written =
    csound->Calloc(csound, (size_t) udoinfo->inchns + 1);
  pbr_collect_rewire_entries(csound, udoinfo, &builder);

  plan->init_count = builder.init_count;
  plan->perf_count = builder.perf_count;
  plan->seed_count = builder.seed_count;
  plan->init_entries = builder.init_entries;
  plan->perf_entries = builder.perf_entries;
  plan->seed_entries = builder.seed_entries;
  /* Retained so callers (currently the debugger) can resolve a UDO-local
     variable name to the caller storage its opcodes were rewired onto. */
  plan->alias_count = builder.alias_count;
  plan->aliases = builder.aliases;
  plan->input_written = builder.input_written;
}

void free_opcode_info_chain(CSOUND *csound) {
  OPCODINFO *current = csound->opcodeInfo;

  while (current != NULL) {
    OPCODINFO *next = current->prv;

    pbr_free_plan(csound, current->pbr_plan);
    pbr_free_var_pool(csound, current->in_arg_pool);
    pbr_free_var_pool(csound, current->out_arg_pool);
    csound->Free(csound, current->name);
    csound->Free(csound, current->intypes);
    csound->Free(csound, current->outtypes);
    csound->Free(csound, current);
    current = next;
  }

  csound->opcodeInfo = NULL;
  csound->engineState.opcodeInfo = NULL;
}

/* Helper to rewire an opcode argument pointer to pass-by-ref location */
static inline void rewire_argpp(CSOUND *csound, OPDS *chain, int32_t index,
                                cs_float *argPtr, const char *structPath) {
  OENTRY *ep = chain->optext->t.oentry;
  cs_float *target_ptr = pbr_resolve_struct_target(csound, argPtr, structPath);

  // The opcode structure consists of OPDS header followed by argument pointer fields.
  // We need to update the structure field at the given index.
  // Structure layout: OPDS | ptr0 | ptr1 | ptr2 | ...
  // So field at index i is at offset: sizeof(OPDS) + i * sizeof(void*)

  if (ep->useropinfo == NULL) {
    // Regular opcode - update the structure field directly
    void **fieldPtr = (void**)((char*)chain + sizeof(OPDS) + index * sizeof(void*));
    *fieldPtr = (void*)target_ptr;
  } else {
    // UDO - use the ar array
    UOPCODE *uop = (UOPCODE*)chain;
    OPCODINFO *useropinfo = (OPCODINFO*)ep->useropinfo;

    // Bounds check: compute max = outchns + inchns
    int32_t max = useropinfo->outchns + useropinfo->inchns;

    // Validate index is within bounds and non-negative
    if (index < 0 || index >= max) {
      csound->Message(csound, Str("Error: UDO argument index %d out of bounds "
                      "(max: %d, outchns: %d, inchns: %d)\n"),
                      index, max, useropinfo->outchns, useropinfo->inchns);
      return; // Bail out instead of writing to prevent overflow
    }

    uop->ar[index] = target_ptr;
    uop->copies = UDO_COPIES_UNKNOWN;
    uop->inlined = NULL;
  }
}

static cs_float *pbr_resolve_struct_target(CSOUND *csound, cs_float *argPtr,
                                        const char *structPath) {
  cs_float *target_ptr = argPtr;

  IGN(csound);

  if (structPath != NULL && *structPath != '\0') {
    char pathBuf[256];
    size_t pathLen = strlen(structPath);
    if (pathLen >= sizeof(pathBuf)) {
      pathLen = sizeof(pathBuf) - 1;
    }
    memcpy(pathBuf, structPath, pathLen);
    pathBuf[pathLen] = '\0';

    const char *p = pathBuf;
    char memberName[64];

    while (*p != '\0' && target_ptr != NULL) {
      size_t nameLen = 0;
      while (*p != '\0' && *p != '.' && nameLen < sizeof(memberName) - 1) {
        memberName[nameLen++] = *p++;
      }
      memberName[nameLen] = '\0';

      if (nameLen == 0) {
        break;
      }

      const CS_TYPE *type = csoundGetTypeForArg(target_ptr);
      CS_STRUCT_VAR *structVar = (CS_STRUCT_VAR*)target_ptr;

      if (type == NULL || structVar == NULL || structVar->members == NULL) {
        break;
      }

      CONS_CELL *members = type->members;
      int member_index = 0;
      int found = 0;
      while (members != NULL) {
        CS_VARIABLE *member = (CS_VARIABLE*)members->value;
        if (!strcmp(member->varName, memberName)) {
          target_ptr = &(structVar->members[member_index]->value);
          found = 1;
          break;
        }
        member_index++;
        members = members->next;
      }

      if (!found) {
        break;
      }

      if (*p == '.') {
        p++;
      }
    }
  }

  return target_ptr;
}

/* Wire UDO internals to caller storage for pass-by-reference.
 *
 * Internal opcodes that reference xin/xout-aliased variables are rewired to
 * point directly at the caller's argument storage, like native opcode output
 * pointers.  For xin->xout pass-through variables, the alias is directed to
 * the caller's output slot and the output is seeded with the input value so
 * that internal operations start from the correct initial value.
 */
static int32_t handle_pass_by_ref(CSOUND* csound, UOPCODE* p,
                                  INSDS* lcurip) {
  /* The plan holds offsets into one body's opcodes, so take the one of the
     definition the instance was made from. The call was compiled against
     another if the UDO has been redefined since. */
  PBR_REWIRE_PLAN *plan = p->buf->opcode_info->pbr_plan;
  char *op_mem_start = pbr_get_opcode_mem_start(lcurip);
  XIN *xin;
  int32_t copyResult;

  if (plan == NULL || op_mem_start == NULL) {
    return OK;
  }

  xin = pbr_snapshot_colliding_inputs(csound, p, lcurip, 1, 0,
                                      &copyResult);
  if (UNLIKELY(copyResult != OK)) {
    return NOTOK;
  }

  /* Rewire internal opcodes to point at caller storage.  For pass-through
     variables (xin->xout same name), the alias now points at the output slot
     so internal writes go to the caller's output variable. */
  pbr_apply_entries(csound, p, lcurip->nxti, op_mem_start, xin,
                    plan->init_entries, plan->init_count);
  pbr_apply_entries(csound, p, lcurip->nxtp, op_mem_start, xin,
                    plan->perf_entries, plan->perf_count);

  /* Seed pass-through outputs before the internal chain runs.  Constants and
     other immutable inputs stay protected because writes happen to the output
     scratch slot first; mutable inputs are written back after the chain. */
  return pbr_seed_pass_through_outputs(csound, p, lcurip, 1);
}

enum {
  UDO_IOBUF_INITIALIZED = 1,
  UDO_IOBUF_PASS_BY_REF = 2
};

static int32_t udo_is_rate_setting(const char *name) {
  return strcmp(name, "setksmps") == 0 ||
    strcmp(name, "oversample") == 0 || strcmp(name, "undersample") == 0;
}

/* Only compiler-generated scalar arithmetic may run while computing the
   rate. An ordinary opcode can cache sr/kr or allocate rate-sized storage. */
static int32_t udo_is_rate_arithmetic(const char *name) {
  return strcmp(name, "##add.ii") == 0 || strcmp(name, "##sub.ii") == 0 ||
    strcmp(name, "##mul.ii") == 0 || strcmp(name, "##div.ii") == 0 ||
    strcmp(name, "##mod.ii") == 0 || strcmp(name, "##pow.i") == 0;
}

/* Validate rate placement before running the init chain. xin only supplies
   scalar i-rate values here. Its normal init, including converter setup and
   structured copies, waits until the final rate and call mode are known. */
static int32_t udo_prepare_rate(CSOUND *csound, UOPCODE *p, OPDS **rate_op) {
  OPDS *op;
  OPTXT *text;
  XIN *xin;
  OPCODINFO *info = p->buf->opcode_info;
  CS_VARIABLE *input;
  int32_t i;

  *rate_op = NULL;
  for (op = p->ip->nxti; op != NULL; op = op->nxti) {
    const char *name = op->optext->t.oentry->opname;
    if (udo_is_rate_setting(name)) {
      CSOUND_INIT_OP(csound) = op;
      if (*rate_op != NULL)
        return csound->InitError(csound,
                                  Str("UDO %s may have only one rate setting\n"),
                                  info->name);
      *rate_op = op;
    }
  }
  if (*rate_op == NULL)
    return OK;

  /* Check source order, including k-rate branches and labels, which do not
     appear in the init chain. A label could re-enter setup from the body. */
  text = (OPTXT *)p->ip->instr;
  while ((text = text->nxtop) != (*rate_op)->optext) {
    const char *name = text->t.oentry->opname;
    if (strcmp(name, "xin") != 0 && !udo_is_rate_arithmetic(name))
      return csound->InitError(
        csound, Str("%s must precede opcode initialization in UDO %s "
        "(found after %s)\n"), (*rate_op)->optext->t.oentry->opname,
        info->name, name);
  }

  xin = pbr_find_xin(p->ip);
  if (xin != NULL) {
    input = info->in_arg_pool->head;
    for (i = 0; i < info->inchns; i++, input = input->next) {
      if (input->varType == &CS_VAR_TYPE_I)
        *xin->args[i] = *p->ar[info->outchns + i];
    }
  }

  for (op = p->ip->nxti; op != (*rate_op)->nxti; op = op->nxti) {
    int32_t err;
    CSOUND_INIT_OP(csound) = op;
    if (strcmp(op->optext->t.oentry->opname, "xin") == 0)
      continue;
    err = op->init(csound, op);
    if (err != OK)
      return err;
  }

  /* Reinitialization may change the ratio or converter mode. Do not retain
     converters prepared for an earlier invocation of this instance. */
  free_user_opcode_buffers(csound, p);
  return OK;
}

/* Share the call-mode rule with the debugger. Rate-setting UDOs use copies
   even for no-op settings, keeping argument storage stable across reinit. */
static int32_t udo_call_is_pass_by_ref(const UOPCODE *p,
                                       const OPCODINFO *udoinfo) {
  OPDS *op;

  if (udoinfo == NULL || !udoinfo->newStyle || p->ip == NULL ||
      p->parent_ip == NULL || p->parent_ip->ksmps != p->ip->ksmps ||
      p->parent_ip->esr != p->ip->esr)
    return 0;

  for (op = (OPDS *)p->ip->nxti; op != NULL; op = op->nxti) {
    const char *name = op->optext->t.oentry->opname;
    if (udo_is_rate_setting(name))
      return 0;
  }
  return 1;
}

cs_float *user_opcode_ref_arg_storage(const UOPCODE *p, const char *varName) {
  OPCODINFO *udoinfo;
  PBR_REWIRE_PLAN *plan;
  cs_float *target;
  int32_t ar_index;
  int32_t outchns;

  if (p == NULL || p->buf == NULL || varName == NULL) {
    return NULL;
  }

  udoinfo = p->buf->opcode_info;
  if (!udo_call_is_pass_by_ref(p, udoinfo)) {
    return NULL;
  }

  plan = udoinfo->pbr_plan;
  if (plan == NULL || plan->aliases == NULL) {
    return NULL;
  }

  /* Exact match only: base-name matching would map a plain variable onto a
     slot that was aliased for one of its struct members. */
  ar_index = pbr_alias_lookup_exact(plan->aliases, plan->alias_count, varName);
  outchns = udoinfo->outchns;
  if (ar_index < 0 || ar_index >= outchns + udoinfo->inchns) {
    return NULL;
  }

  target = ar_index < outchns ? pbr_output_target(p, ar_index) :
    p->ar[ar_index];
  if (target == NULL) {
    return NULL;
  }

  /* An input sharing caller storage with an output, or a string literal, is
     read through the xin snapshot refreshed each k-cycle; p->ar[] holds the
     output the body wrote over it, or the literal the body never writes.
     Mirrors pbr_apply_entries().  The xin lookup walks the init chain, so only
     do it once one of these is confirmed. */
  if (ar_index >= outchns &&
      pbr_input_uses_xin_copy(p, ar_index - outchns, target)) {
    XIN *xin = pbr_find_xin(p->ip);

    return xin != NULL ? xin->args[ar_index - outchns] : target;
  }

  return target;
}

/* xin's variable is sized at init. Rebinding an Opcode object can bring a text
   that does not fit it: a literal, whose copy this path adds and which must
   not allocate here, and under --realtime a string variable read through the
   copy because it collides with an output (outside --realtime that variable
   still grows, as it always has). */
static int32_t pbr_rebound_strings_fit(CSOUND *csound, const UOPCODE *p) {
  const OPCODINFO *info = p->buf->opcode_info;
  XIN *xin = NULL;
  int32_t i;

  for (i = 0; i < info->inchns; i++) {
    const cs_float *arg = p->ar[info->outchns + i];

    if (pbr_is_string_literal(p, arg) ||
        (csound->oparms->realtime && arg != NULL &&
         csoundGetTypeForArg(arg) == &CS_VAR_TYPE_S &&
         pbr_input_uses_xin_copy(p, i, arg))) {
      const STRINGDAT *input = (const STRINGDAT *)arg;

      if (xin == NULL && (xin = pbr_find_xin(p->ip)) == NULL) {
        return 1;
      }
      if (input->data != NULL &&
          strlen(input->data) + 1 > ((const STRINGDAT *)xin->args[i])->size) {
        return 0;
      }
    }
  }
  return 1;
}

void user_opcode_rebind_constants(UOPCODE *p, cs_float **inargs,
                                  int32_t count) {
  OPCODINFO *info = p->buf != NULL ? p->buf->opcode_info : NULL;
  XIN *xin = NULL;
  int32_t i;

  for (i = 0; info != NULL && i < count && i < info->inchns; i++) {
    if (inargs[i] == p->ar[info->outchns + i] ||
        !pbr_is_written_constant(p, i, inargs[i])) {
      continue;
    }
    if (xin == NULL && (!udo_call_is_pass_by_ref(p, info) ||
                        (xin = pbr_find_xin(p->ip)) == NULL)) {
      return;
    }
    if (csoundGetTypeForArg(xin->args[i]) == &CS_VAR_TYPE_I) {
      *xin->args[i] = *inargs[i];
    }
  }
}

int32_t user_opcode_rebind_args(CSOUND *csound, UOPCODE *p) {
  OPCODINFO *udoinfo;
  PBR_REWIRE_PLAN *plan;
  char *op_mem_start;
  XIN *xin;
  OPDS *op;
  int32_t copyResult;

  if (p == NULL || p->ip == NULL || p->buf == NULL) {
    return OK;
  }

  p->copies = UDO_COPIES_UNKNOWN;
  p->inlined = NULL;
  udoinfo = p->buf->opcode_info;
  if (!udo_call_is_pass_by_ref(p, udoinfo)) {
    XOUT *xout = udo_find_xout(p->ip);
    if (xout != NULL) udo_bind_output_sources(p, xout, 0);
    return OK;
  }

  plan = udoinfo->pbr_plan;
  op_mem_start = pbr_get_opcode_mem_start(p->ip);
  if (plan == NULL || op_mem_start == NULL) {
    return OK;
  }

  /* This runs at perf time, so like useropcd_pass_by_ref it does not
     allocate: an input that no longer fits its snapshot is an error. Outside
     --realtime a colliding string variable's copy still grows, as on develop. */
  if (UNLIKELY(!pbr_rebound_strings_fit(csound, p))) {
    return NOTOK;
  }
  xin = pbr_snapshot_colliding_inputs(csound, p, p->ip, 0, 1, &copyResult);
  if (UNLIKELY(copyResult != OK)) {
    return NOTOK;
  }
  pbr_apply_entries(csound, p, p->ip->nxti, op_mem_start, xin,
                    plan->init_entries, plan->init_count);
  pbr_apply_entries(csound, p, p->ip->nxtp, op_mem_start, xin,
                    plan->perf_entries, plan->perf_count);
  XOUT *xout = udo_find_xout(p->ip);
  if (xout != NULL) udo_bind_output_sources(p, xout, 1);
#ifdef USE_JIT
  p->jit = jit_bind(p->ip, 0);
#endif

  /* Nested pass-by-ref UDOs wired their own bodies to these locations
     at init, so they need the same update.  Every UDO call has an init
     function (useropcdset), so the init chain lists all of them. */
  for (op = (OPDS *)p->ip->nxti; op != NULL; op = op->nxti) {
    if (text_entry(&op->optext->t)->useropinfo != NULL &&
        user_opcode_rebind_args(csound, (UOPCODE *)op) != OK) {
      return NOTOK;
    }
  }
  return OK;
}

/*
  UDOs now use the local ksmps/local sr stored in lcurip, and
  all the other dependent parameters are calculated in relation to
  this.

  lcurip->ksmps is set to the caller ksmps (CS_KSMPS), unless a new
  local ksmps is used, in which case it is set to that value.
  Local ksmps can only be set by setksmps.
  If local ksmps differs from CS_KSMPS, we set useropcd1() to
  deal with the perf-time code. Otherwise useropcd2() is used.

  For recursive calls when the local ksmps is set to differ from
  the calling instrument ksmps, the top-level call
  will use useropcd1(), whereas all the other recursive calls
  will use useropdc2(), since their local ksmps will be the same
  as the caller.

  Also in case of a local ksmps that differs from the caller,
  the local kcounter value, obtained from the caller is
  scaled to denote the correct kcount in terms of local
  kcycles.

  Similarly, a local SR is now implemented. This is set by
  the oversample/undersample opcode. It is not allowed with
  local ksmps setting (setksmps). Audio/k-rate array arguments
  are supported. It uses useropcd2().

*/

/* Settles whether calls of a UDO have a performance pass, and says whether they
   got one. An instance that calls it has to be linked again before it is
   reused. */
int32_t set_udo_perf(CSOUND *csound, OENTRY *entry, SUBR perf) {
  SUBR old = entry_perf(entry);
  if (old == perf) return 0;
#if defined(MSVC)
  PUBLISH(entry->perf, (void *)perf);
#elif defined(HAVE_ATOMIC_BUILTIN)
  __atomic_store_n(&entry->perf, perf, __ATOMIC_RELAXED);
#else
  entry->perf = perf;
#endif
  ATOMIC_INCR(csound->udoPerfChanges);
  return old == NULL;
}

/* Registrations are in parse order. Only the bodies in this merge supersede
   the definitions in service, even if their parses finished much earlier. A
   new caller binds to the entry registered last, so one that is newer than its
   body takes that body's rate too, also if it has not been merged: its own parse
   does not rely on it. Callers compiled against an older entry call the new body
   too, so that one gets a performance pass if the body has any. */
int32_t csound_publish_latest_udos(CSOUND *csound, const INSTRTXT *body) {
  int32_t raised = 0;
  for (; body != NULL; body = body->nxtinstxt) {
    OPCODINFO *head = body->opcode_info;
    int32_t newer = 1;
    if (head == NULL) continue;
    for (OPCODINFO *cur = csound->opcodeInfo; cur != NULL; cur = cur->prv) {
      if (cur == head) newer = 0;
      if (strcmp(head->name, cur->name) != 0 ||
          strcmp(head->outtypes, cur->outtypes) != 0 ||
          inargs_match(head->intypes, cur->intypes) != 0)
        continue;
      PUBLISH(cur->latest, head);
      if (newer || entry_perf(head->oentry) != NULL)
        raised |= set_udo_perf(csound, cur->oentry, entry_perf(head->oentry));
    }
  }
  return raised;
}

typedef struct {
  cs_double offbet;
  cs_double offtim;
  char releasing;
  int32_t scheduled;
} NESTED_NOTE_TIMING;

/* What performs can turn the note off, or read when it ends, meanwhile: the
   timing is read and written under the instance lock. */
static NESTED_NOTE_TIMING inherit_note_timing(CSOUND *csound, INSDS *child,
                                              const INSDS *parent)
{
  NESTED_NOTE_TIMING timing;
  /* the init thread runs a reinit, or with -j alone the thread that performs
     the note, and another may turn it off */
  timing.scheduled = parent->reinitflag &&
    (csound->realtime_locks_initialized ? init_item_runs(csound) :
                                          csound->parcs_instance_lock);
  instance_list_lock(csound);
  timing.offbet = child->offbet = parent->offbet;
  timing.offtim = child->offtim = parent->offtim;
  timing.releasing = child->relesing = parent->relesing;
  child->xtratim = parent->xtratim;
  instance_list_unlock(csound);
  return timing;
}

static void publish_note_timing(CSOUND *csound, INSDS *parent,
                                const INSDS *child,
                                const NESTED_NOTE_TIMING *inherited,
                                int32_t release, int32_t keep_longer)
{
  instance_list_lock(csound);
  /* A parent may have entered release since the child inherited its timing. */
  if (!inherited->scheduled || child->offbet != inherited->offbet)
    parent->offbet = child->offbet;
  if (!inherited->scheduled || child->offtim != inherited->offtim)
    publish_note_end(parent, child->offtim);
  if (!inherited->scheduled || child->relesing != inherited->releasing)
    ATOMIC_SET8(parent->relesing, child->relesing);
  parent->p3 = child->p3;
  if (!keep_longer || parent->xtratim < release)
    parent->xtratim = release;
  instance_list_unlock(csound);
}

int32_t useropcdset(CSOUND *csound, UOPCODE *p)
{
  OPDS         *rate_op = NULL;
  INSDS        *parent_ip = opcode_execution_instrument(csound), *lcurip;
  OPCODE_EXECUTION execution;
  INSTRTXT     *tp;
  uint32_t instno;
  uint32_t i;
  INSTANCE_INIT_RESULT initResult;
  OPCODINFO    *inm;
  OPCOD_IOBUFS *buf = p->buf;
  p->jit = NULL;
  p->inlined = NULL;
  /* Entered after a jump, by a caller that goes on (an Opcode[] loop): no
     opcode runs, and nothing is taken or allocated. */
  if (init_jump_pending(csound))
    return NOTOK;
  /* look up the 'fake' instr number, and opcode name */
  inm = (OPCODINFO*) p->h.optext->t.oentry->useropinfo;
  if (p->ip != NULL) {
    /* A reinit runs the instance the call already has, which keeps the
       definition it was made from: its p-fields and variables have the sizes
       that one gives. */
    inm = buf->opcode_info;
  } else if (inm != NULL) {
    /* Find the latest OPCODINFO for this UDO signature, in case it was
       redefined after this instrument was compiled. A definition that
       another thread is compiling does not count until it is merged. */
    inm = LOAD_LINK(inm->latest);
  }
  instno = inm->instno;
  tp = csound->engineState.instrtxtp[instno];
  if (tp == NULL || inm->ip == NULL)
    return csound->InitError(csound, Str("Cannot find instr %d (UDO %s)\n"),
                             instno, inm->name);

   if(tp->glbvarcnt > 0 &&
      CS_KSMPS != csound->ksmps)
    return csoundInitError(csound, Str("inherited local ksmps not permitted with global audio vars\n"));

  if(tp->glbvarcnt > 0 &&
     CS_ESR != csound->esr)
    return csoundInitError(csound, Str("inherited local sr not permitted with global audio vars\n"));


  if (csound->oparms->recursion_depth > 0 &&
      opcode_execution_init_depth(csound, tp) >= csound->oparms->recursion_depth) {
    return csound->InitError(csound,
                             Str("error: UDO %s max recursion depth %d reached\n"),
                             inm->name, csound->oparms->recursion_depth);
  }

  if (!p->ip) {
    /* search for already allocated, but not active instance */
    /* if none was found, allocate a new instance */
    tp = csound->engineState.instrtxtp[instno];
    if (tp == NULL) {
      return csound->InitError(csound, Str("Cannot find instr %d (UDO %s)\n"),
                               instno, inm->name);
    }
    lcurip = allocate_or_take_instance(csound, tp, instno);
    if (UNLIKELY(lcurip == NULL)) {
      return csound->InitError(csound,
                               Str("Could not allocate UDO %s instance\n"),
                               inm->name);
    }
    if (lcurip->opcod_iobufs==NULL) {
      recycle_inactive_instance(csound, lcurip);
      return csound->InitError(csound, Str("Broken redefinition of UDO %d (UDO %s)\n"),
                               instno, inm->name);
    }
    lcurip->actflg++;                     /*    and mark the instr active */
    PERF_ATOMIC_ADD(tp->active, 1);
    PERF_ATOMIC_ADD(tp->instcnt, 1);
    /* link into deact chain */
#if CSOUND_SPINLOCK_AVAILABLE
    if (csound->realtime_locks_initialized)
      csoundSpinLock(&csound->alloc_spinlock);
#endif
    lcurip->opcod_deact = parent_ip->opcod_deact;
    lcurip->subins_deact = NULL;
    /* The link below publishes this call to whoever walks the chain, the
       parallel dispatcher among them, and takes ip as its bound instance. */
    p->ip = lcurip;
    parent_ip->opcod_deact = (void*) p;
    if (csound->oparms->numThreads > 1) {
      PERF_ATOMIC_ADD(csound->dag_changed, 1);
    }
#if CSOUND_SPINLOCK_AVAILABLE
    if (csound->realtime_locks_initialized)
      csoundSpinUnLock(&csound->alloc_spinlock);
#endif
    /* IV - Nov 10 2002: set up pointers to I/O buffers */
    buf = p->buf = (OPCOD_IOBUFS*) lcurip->opcod_iobufs;
    buf->opcode_info = inm;
    /* initialise perf time address lists */
    memset(buf->iobufp_ptrs, 0,
           sizeof(cs_float*) * (size_t)(inm->inchns + inm->outchns));
    /* store parameters of input and output channels, and parent ip */
    buf->uopcode_struct = (void*) p;
    buf->parent_ip = p->parent_ip = parent_ip;
    buf->init_parent_ip = NULL;
  } else {
    /* copy parameters from the caller instrument into our subinstrument */
    lcurip = p->ip;
  }

  lcurip->esr = CS_ESR;
  lcurip->pidsr = CS_PIDSR;
  lcurip->sicvt = CS_SICVT;
  lcurip->onedsr = CS_ONEDSR;
  lcurip->ksmps = CS_KSMPS;
  lcurip->kcounter = CS_KCNT;
  lcurip->ekr = CS_EKR;
  lcurip->onedkr = CS_ONEDKR;
  lcurip->onedksmps = CS_ONEDKSMPS;
  lcurip->kicvt = CS_KICVT;


  /* VL 13-12-13 */
  /* this sets ksmps and kr local variables */
  /* create local ksmps variable and init with ksmps */
  if (lcurip->lclbas != NULL) {
    CS_VARIABLE *var =
      csoundFindVariableWithName(csound, lcurip->instr->varPool, "ksmps");
    *((cs_float *)(var->memBlockIndex + lcurip->lclbas)) = lcurip->ksmps;
    /* same for kr */
    var =
      csoundFindVariableWithName(csound, lcurip->instr->varPool, "kr");
    *((cs_float *)(var->memBlockIndex + lcurip->lclbas)) = lcurip->ekr;
    /* VL 15-08-24 same for sr */
    var =
      csoundFindVariableWithName(csound, lcurip->instr->varPool, "sr");
    *((cs_float *)(var->memBlockIndex + lcurip->lclbas)) = lcurip->esr;
  }

  lcurip->m_chnbp = parent_ip->m_chnbp;       /* MIDI parameters */
  lcurip->m_pitch = parent_ip->m_pitch;
  lcurip->m_veloc = parent_ip->m_veloc;
  NESTED_NOTE_TIMING inherited = inherit_note_timing(csound, lcurip, parent_ip);
  lcurip->m_sust = 0;
  lcurip->nxtolap = NULL;
  opcode_execution_sample_bounds(csound, parent_ip, &lcurip->ksmps_offset,
                                 &lcurip->ksmps_no_end);
  lcurip->tieflag = parent_ip->tieflag;
  lcurip->reinitflag = parent_ip->reinitflag;
  /* copy all p-fields, including p1 (will this work ?) */
  if (tp->pmax > 3) {         /* requested number of p-fields */
    /* Inherit p-fields from callers without changing the immediate parent
       used below for note state and performance-rate selection. */
    INSDS *pfield_ip = parent_ip;
    uint32 n = tp->pmax, pcnt = 0;
    while (pcnt < n) {
      /* A held caller can be older than the latest definition of its number. */
      if ((i = pfield_ip->instr->pmax) > pcnt) {
        if (i > n) i = n;
        /* copy next block of p-fields */
        memcpy(&(lcurip->p1) + pcnt, &(pfield_ip->p1) + pcnt,
               (size_t) ((i - pcnt) * sizeof(CS_VAR_MEM)));
        pcnt = i;
      }
      /* top level instr reached */
      if (pfield_ip->opcod_iobufs == NULL) break;
      pfield_ip = ((OPCOD_IOBUFS*) pfield_ip->opcod_iobufs)->parent_ip;
    }
  } else {
    memcpy(&(lcurip->p1), &(parent_ip->p1), 3 * sizeof(CS_VAR_MEM));
  }

  /* Set the local rate before choosing argument storage or initializing
     converters and body opcodes. */
  if (UNLIKELY(inherit_reinit_event(csound, lcurip) != OK))
    return csoundInitError(csound, "%s\n", Str("cannot save reinit p-fields"));
  if (UNLIKELY(instance_init_begin(csound, lcurip) != CSOUND_SUCCESS)) {
    return csound->InitError(csound,
                             Str("UDO %s instance is being turned off\n"),
                             inm->name);
  }
  ATOMIC_SET(p->ip->init_done, 0);
  opcode_execution_enter(csound, &execution, OPCODE_INIT, lcurip, lcurip->nxti);
  buf->iflag = 0;
  lcurip->init_pass++;
  int err = OK;
  /* A jump from the UDO's init, on a thread where an init pass would take
     it, lands here, and the UDO's init ends as after an init error. */
  INIT_LANDING landing;
  int32_t landed = init_landing_push(csound, &landing);
  if (landed) {
    if (setjmp(landing.target)) {
      err = NOTOK;
      goto finish_init;
    }
  }
  err = udo_prepare_rate(csound, p, &rate_op);
  if (UNLIKELY(err != OK))
    goto finish_init;

  if (udo_call_is_pass_by_ref(p, inm))
    buf->iflag |= UDO_IOBUF_PASS_BY_REF;

  if (UNLIKELY(udo_prepare_output_buffers(csound, p) != OK)) {
    err = csound->InitError(csound, Str("could not prepare UDO output\n"));
    goto finish_init;
  }
  p->isolate_outputs = (buf->iflag & UDO_IOBUF_PASS_BY_REF) && pbr_needs_output_work(csound, p);
  if (p->isolate_outputs) pbr_use_local_output_storage(csound, p);

  if (buf->iflag & UDO_IOBUF_PASS_BY_REF) {
    memset(buf->iobufp_ptrs, 0, inm->outchns * sizeof(cs_float *));
    if (UNLIKELY(handle_pass_by_ref(csound, p, lcurip) != OK)) {
      err = csound->InitError(
        csound, Str("could not prepare pass-by-reference UDO buffers\n"));
      goto finish_init;
    }
  }

  /* Initialize xin at the final rate, then the body. The rate expression
     has already run once and must not be evaluated again at the new rate. */
  execution.initOpcode = lcurip->nxti;
  ATOMIC_SET(p->ip->init_done, 0);
  buf->iflag &= ~UDO_IOBUF_INITIALIZED;
  err = 0;
  int32_t rate_prepared = rate_op != NULL;
  /* Only the synchronous UDO body init can borrow from its caller. */
  buf->init_parent_ip = parent_ip;
  while (execution.initOpcode != NULL && err == 0) {
    if (init_jump_pending(csound)) {
      err = NOTOK;
      break;
    }
    if (!rate_prepared || strcmp(execution.initOpcode->optext->t.oentry->opname, "xin") == 0)
      err = (*execution.initOpcode->init)(csound, execution.initOpcode);
    if (execution.initOpcode == rate_op)
      rate_prepared = 0;
    execution.initOpcode = execution.initOpcode->nxti;
  }
 finish_init:
  buf->init_parent_ip = NULL;
  if (landed)
    init_landing_pop(&landing);

  execution.initOpcode = &p->h;
  initResult = instance_init_finish(csound, lcurip);
  ATOMIC_SET(p->ip->init_done, 0);
  if (initResult == INSTANCE_INIT_TURNOFF) {
    opcode_execution_leave(&execution);
    return err != 0 ? err : NOTOK;
  }
  if (err) {
    goto restore_state;
  }
  if (buf->iflag & UDO_IOBUF_PASS_BY_REF) {
    int32_t copyResult;

    if (UNLIKELY(pbr_sync_pass_through_outputs(
                   csound, p, lcurip, 1) != OK ||
                 pbr_writeback_pass_through_inputs(
                   csound, p, lcurip, 1) != OK)) {
      err = csound->InitError(
        csound, Str("could not copy pass-by-reference UDO value\n"));
      goto restore_state;
    }
    /* Init may grow an output that aliases an input. Refresh the saved input
       after writeback so its nested buffers can be reused without allocation
       when the UDO reaches the performance pass. */
    pbr_snapshot_colliding_inputs(csound, p, lcurip, 1, 1, &copyResult);
    if (UNLIKELY(copyResult != OK)) {
      err = csound->InitError(
        csound, Str("could not prepare pass-by-reference UDO input\n"));
      goto restore_state;
    }
  }
  /* After init chain completes, materialise UDO outputs only for pass-by-copy.
     In pass-by-ref mode, internal outputs are already rewired to caller storage
     and direct pass-through outputs have already been written back. */
  if (!(buf->iflag & UDO_IOBUF_PASS_BY_REF)) {
    OPCOD_IOBUFS *buf_local = p->buf;
    OPCODINFO *inm_local = buf_local->opcode_info;
    CS_VARIABLE* cur = inm_local->out_arg_pool ? inm_local->out_arg_pool->head : NULL;
    cs_float** internal_ptrs = buf_local->iobufp_ptrs;  // recorded by xoutset (pass-by-copy)
    cs_float** external_ptrs = p->ar;                   // caller-side pointers
    UOPCODE *udo_local = (UOPCODE*) buf_local->uopcode_struct;
    cs_float** udo_out_ptrs = udo_local ? udo_local->ar : NULL; // UDO's own outputs

    // Locate xout opcode instance in sub-instrument (to access its args reliably)
    XOUT* xout_node = NULL;
    for (OPDS* op = (OPDS*) lcurip->nxti; op != NULL; op = op->nxti) {
      const char* oname = op->optext ? op->optext->t.oentry->opname : NULL;
      if (oname && oname[0]=='x' && strcmp(oname, "xout") == 0) {
        xout_node = (XOUT*) op; // keep last
      }
    }

    for (int32_t output_index = 0;
         output_index < inm_local->outchns && cur; output_index++) {
      void* src = NULL;
      void* dst = (void*)external_ptrs[output_index];
      src = (void*)internal_ptrs[output_index];
      if (src == NULL && xout_node)
        src = (void*)xout_node->args[output_index]; // prefer xout arg (local var)
      if (src == NULL && udo_out_ptrs)
        src = (void*)udo_out_ptrs[output_index]; // fallback: UDO's declared OUT var memory

      // If array out still unresolved or aliased to dst, try to locate
      // a concrete local array to copy from
      if ((src == NULL || src == dst) && dst && cur->varType == &CS_VAR_TYPE_ARRAY
          && lcurip && lcurip->instr && lcurip->instr->varPool && lcurip->lclbas) {
        const CS_TYPE* wantedSubType = cur ? cur->subType : NULL;
        CS_VARIABLE* v = lcurip->instr->varPool->head;
        while (v) {
          if (v->varType == &CS_VAR_TYPE_ARRAY && (wantedSubType == NULL
                                                   || v->subType == wantedSubType)) {
            ARRAYDAT* cand = (ARRAYDAT*)(lcurip->lclbas + v->memBlockIndex);
            /* A structured-array view can carry capacity in its sidecar while
               ARRAYDAT.allocated remains zero for legacy ownership checks. */
            if (cand && cand->data &&
                csound_array_allocated_bytes(csound, cand) > 0 &&
                cand->dimensions >= 0 && cand->arrayType) {
              if ((void*)cand != dst) {
                src = (void*)cand;
                break;
              }
            }
          }
          v = v->next;
        }
      }

      if (src && dst) {
        if (src != dst) {
          // no copying of a & k types at i-time !!!
          if (((cur->varType != &CS_VAR_TYPE_A &&
                cur->varType != &CS_VAR_TYPE_K) ||
               udo_arg_is_K(inm_local->outtypes, output_index)) &&
              UNLIKELY(udo_copy_value(csound, cur, dst, src,
                                      buf_local->parent_ip,
                                      lcurip->nxtp != NULL, 1) != OK)) {
            err = csound->InitError(
              csound, Str("could not prepare UDO output\n"));
            break;
          }
         }
      }


      cur = cur->next;
    }
    /* what the caller was given, as the init after xout may change it */
    udo_refresh_init_rate_outputs(p, 0);
  }

  if (UNLIKELY(err != OK)) {
    ATOMIC_SET(p->ip->init_done, 0);
    goto restore_state;
  }
  if (initResult == INSTANCE_INIT_COMPLETE && csound->oparms->numThreads > 1) {
    PERF_ATOMIC_ADD(csound->dag_changed, 1);
  }
  /* Under --realtime this is not the audio thread, which may use the answer
     as soon as init_done is set. */
  p->copies = UDO_COPIES_UNKNOWN;
  p->inlined = NULL;
  /* Init may have skipped some of the calls in the body. */
  for (OPDS *op = (OPDS *)lcurip->nxti; op != NULL; op = op->nxti)
    if (text_entry(&op->optext->t)->useropinfo != NULL)
      ((UOPCODE *)op)->inlined = NULL;
  ATOMIC_SET(p->ip->init_done,
             initResult == INSTANCE_INIT_COMPLETE);

  /* Child UDOs can only be classified after this complete init chain because
     a later statement may still change lcurip->p3. */
  if (initResult == INSTANCE_INIT_COMPLETE) {
    recycle_init_only_udo_instances(csound, lcurip);
  }

 restore_state:
  opcode_execution_leave(&execution);
  if (UNLIKELY(err != OK)) {
    return err;
  }

  /* ksmps and esr may have changed, check against insdshead
     select perf routine and scale xtratim accordingly.
     4 cases:
     (0) passByRef: select useropcd_passByRef
     (1) local ksmps; local sr == parent sr: select useropcd1
     (2) local ksmps; local sr < parent sr: select useropcd2
     (3) local sr >= parent sr: select useropcd2
  */

  int32_t release = lcurip->xtratim;
  int32_t keep_longer = 0;
  if (buf->iflag & UDO_IOBUF_PASS_BY_REF) {
    p->h.perf = (SUBR)useropcd_pass_by_ref;
  } else if (lcurip->ksmps != parent_ip->ksmps &&
             lcurip->esr == parent_ip->esr) {
    cs_float scale = (cs_float)lcurip->ksmps / parent_ip->ksmps;
    release = lcurip->xtratim * scale;
    p->h.perf = (SUBR)useropcd_local_ksmps;
  } else {
    if (lcurip->esr >= parent_ip->esr) {
      cs_float scale = (cs_float)parent_ip->esr / lcurip->esr;
      release = lcurip->xtratim * scale;
    }
    keep_longer = 1;
    p->h.perf = (SUBR)useropcd_pass_by_copy;
  }
  publish_note_timing(csound, parent_ip, lcurip, &inherited, release,
                      keep_longer);
#ifdef USE_JIT
  p->jit = jit_bind(lcurip, p->h.perf == (SUBR)useropcd_local_ksmps);
#endif
  // debug msg
   if (UNLIKELY(csound->oparms->odebug))
    csound->Message(csound, "EXTRATIM=> cur(%p): %d, parent(%p): %d\n",
                    lcurip, lcurip->xtratim, parent_ip, parent_ip->xtratim);
  return OK;
}

int32_t useropcd(CSOUND *csound, UOPCODE *p)
{
  if (UNLIKELY(p->h.nxtp)) {
    return csoundPerfError(csound, &(p->h), Str("%s: not initialised\n"),
                           p->h.optext->t.opcod);
  }
  return OK;
}

/** This function sets up the input
    buffers for a UDO in pass-by-copy.
    If oversampling is set *after* xin, then
    this is called again to set up the oversampling
    buffers.
*/

static int32_t set_inbufs(CSOUND *csound,
                   OPDS *h,
                   OPCOD_IOBUFS *buf) {
  OPCODINFO   *inm;
  cs_float **bufs, **tmp;
  int32_t i;
  CS_VARIABLE* current;
  UOPCODE  *udo;
  cs_float parent_sr = buf->parent_ip->esr;
  cs_float esr = h->insdshead->esr;
  cs_float ratio = esr/parent_sr;
  cs_float **args = buf->inargs;

  buf->iflag |= UDO_IOBUF_INITIALIZED;
  inm = buf->opcode_info;
  udo = (UOPCODE*) buf->uopcode_struct;
  bufs = udo->ar + inm->outchns;
  tmp = buf->iobufp_ptrs;
  current = inm->in_arg_pool->head;

  if (buf->iflag & UDO_IOBUF_PASS_BY_REF) {
    return OK;
  }

  for (i = 0; i < inm->inchns; i++) {
    void* in = (void*)bufs[i];
    void* out = (void*)args[i];
    tmp[i + inm->outchns] = out;
    if ((csoundGetTypeForArg(out) != &CS_VAR_TYPE_K &&
         csoundGetTypeForArg(out) != &CS_VAR_TYPE_A) ||
        // special case: K-type inputs
          udo_arg_is_K(inm->intypes, i)) {
      if (UNLIKELY(udo_copy_value(csound, current, out, in,
                                  h->insdshead,
                                  h->insdshead->nxtp != NULL, 1) != OK)) {
        return csound->InitError(
          csound, Str("could not prepare UDO input\n"));
      }
    }
    // set up src units one per input arg - non k/a sigs/arrays are bypassed
    if(esr != parent_sr) {
        if (udo->cvt_in == NULL)
          udo->cvt_in = (SR_CONVERTER **) csound->Calloc(
            csound, OPCODENUMOUTS_MAX * sizeof(SR_CONVERTER *));
        /* a reinit that runs xin again replaces the converter */
        if (udo->cvt_in[i] != NULL)
          src_deinit(csound, udo->cvt_in[i]);
        if((udo->cvt_in[i] = src_init(csound, h->insdshead->in_cvt,
                                        ratio, current, in, h->insdshead,
                                        buf->parent_ip->ksmps,
                                        h->insdshead->ksmps)) == NULL)
          return csound->InitError(csound, Str("could not initialise sample rate "
                                   "converter\n"));
      }
    current = current->next;
  }

  return OK;
}



int32_t xinset(CSOUND *csound, XIN *p)
{
  OPCOD_IOBUFS *buf = (OPCOD_IOBUFS*) p->h.insdshead->opcod_iobufs;
  buf->inargs =  p->args;
  return set_inbufs(csound, &(p->h),
                    buf);
}

int32_t xoutset(CSOUND *csound, XOUT *p)
{
  OPCOD_IOBUFS  *buf;
  OPCODINFO   *inm;
  cs_float       **bufs, **tmp;
  CS_VARIABLE* current;
  UOPCODE  *udo;
  int32_t i;
  cs_float parent_sr;

  (void) csound;

  buf = (OPCOD_IOBUFS*) p->h.insdshead->opcod_iobufs;
  parent_sr = buf->parent_ip->esr;
  inm = buf->opcode_info;
  udo = (UOPCODE*) buf->uopcode_struct;
  bufs = udo->ar;
  tmp = buf->iobufp_ptrs;
  current = inm->out_arg_pool->head;

  udo_bind_output_sources(udo, p, buf->iflag & UDO_IOBUF_PASS_BY_REF);
  if (UNLIKELY(udo_snapshot_outputs(csound, udo, 1) != OK))
    return csound->InitError(csound, Str("could not prepare UDO output\n"));
  if (buf->iflag & UDO_IOBUF_PASS_BY_REF) return OK;

  for (i = 0; i < inm->outchns; i++) {
    void* in = (void*) tmp[i];
    void* out = (void*) bufs[i];
    const CS_TYPE* outType = csoundGetTypeForArg(out);
    if (outType != &CS_VAR_TYPE_K && outType != &CS_VAR_TYPE_A) {
      if (UNLIKELY(udo_copy_value(csound, current, out, in,
                                  buf->parent_ip,
                                  p->h.insdshead->nxtp != NULL, 1) != OK)) {
        return csound->InitError(
          csound, Str("could not prepare UDO output\n"));
      }
    }
    if(CS_ESR != parent_sr) {
        if (udo->cvt_out == NULL)
          udo->cvt_out = (SR_CONVERTER **) csound->Calloc(
            csound, OPCODENUMOUTS_MAX * sizeof(SR_CONVERTER *));
        /* a reinit that runs xout again replaces the converter */
        if (udo->cvt_out[i] != NULL)
          src_deinit(csound, udo->cvt_out[i]);
        // set up src units one per input arg - non k/a sigs/arrays are bypassed
        if((udo->cvt_out[i] = src_init(csound, p->h.insdshead->out_cvt,
                                         parent_sr/CS_ESR, current, in,
                                         p->h.insdshead, CS_KSMPS,
                                         buf->parent_ip->ksmps)) == 0)
          return csound->InitError(csound, Str("could not initialise sample rate "
                                   "converter\n"));
      }
    current = current->next;
  }
  return OK;
}


/* The instances a walk of skipped cycles has come through, from the one
   it is in back to the one that skipped. */
typedef struct udo_walk {
  const INSDS *ip;
  const struct udo_walk *up;
} UDO_WALK;
static void udo_skip_calls(CSOUND *csound, const INSDS *ip, int32_t cycles,
                           const UDO_WALK *up);
static void udo_pass_cycles(CSOUND *csound, INSDS *ip, int32_t cycles,
                            const UDO_WALK *up);

#ifdef USE_JIT
/* Compiled code of this call that can run now, or NULL. */
static const JIT_CODE *find_jit_code(CSOUND *csound, const UOPCODE *p,
                                     int32_t loop)
{
  const JIT_CODE *jit = p->jit;
  if (jit == NULL || jit->loop != loop || csound->csdebug_data != NULL ||
      !ATOMIC_GET8(p->ip->actflg))
    return NULL;
  /* a loop writes the caller's outputs itself, without snapshots */
  for (const UDO_OUTPUT_SNAPSHOT *snapshot = p->output_snapshots;
       loop && snapshot != NULL; snapshot = snapshot->next)
    if (snapshot->active)
      return NULL;
  return jit;
}

/* Run samples from *sample to end - 1. If the status is not JIT_DONE,
   *sample is the one that is still unfinished. */
static int32_t run_jit_loop(CSOUND *csound, UOPCODE *p,
                            const JIT_CODE *jit, int32_t *sample,
                            int32_t end, int32_t *error)
{
  INSDS *ip = p->ip;
  if (end <= *sample)
    end = *sample + 1; /* the interpreter always runs one local block */
  JIT_FRAME frame;
  jit_frame_init(&frame, csound, p, ip);
  frame.ar = p->ar;
  frame.sample = (uint64_t)*sample;
  frame.end = (uint64_t)end;
  frame.spinStep = (uint64_t)csound->inchnls * sizeof(cs_float);
  jit = jit_inlined(jit, &frame);
  const int32_t executes = jit->calls || jit->arrays;
  OPCODE_EXECUTION execution;
  if (executes) {
    opcode_execution_enter(csound, &execution, OPCODE_PERF, ip, NULL);
    frame.execution = &execution;
  }
  int32_t status = jit->fn(&frame);
  uint64_t runs = (status == JIT_DONE ? frame.end : frame.sample + 1) -
                  (uint64_t)*sample;
  if (!jit->calls) /* otherwise it counts them itself */
    ip->kcounter += runs;
  status = jit_end_inlined(jit, &frame, runs, status);
  if (executes)
    opcode_execution_leave(&execution);
  *sample = (int32_t)frame.sample;
  *error = frame.error;
  return status;
}

/* jit_run for this call, if it has code. */
static int32_t run_jit_cycle(CSOUND *csound, UOPCODE *p, OPDS **next)
{
  const JIT_CODE *jit = find_jit_code(csound, p, 0);
  return jit != NULL ? jit_run(csound, jit, p, p->ip, next) : OK;
}
#endif

/* After the last local block: zero the samples of the outputs that are not
   active, and hand over the outputs that are not audio. */
static int32_t udo_finish_local_ksmps(CSOUND *csound, UOPCODE *p,
                                      int32_t offset, int32_t early,
                                      int32_t g_ksmps)
{
  OPCODINFO   *inm = p->buf->opcode_info;
  CS_VARIABLE* current;
  cs_float** internal_ptrs = p->buf->iobufp_ptrs;
  cs_float** external_ptrs = p->ar;
  int32_t i;

  /* copy outputs */
  current = inm->out_arg_pool->head;
  for (i = 0; i < inm->outchns; i++) {
    // this hardcoded type check for non-perf time vars needs to change
    // to use generic code...
    if (current->varType != &CS_VAR_TYPE_I &&
        current->varType != &CS_VAR_TYPE_b &&
        current->subType != &CS_VAR_TYPE_I) {
      void* in = (void*)internal_ptrs[i];
      void* out = (void*)external_ptrs[i];

      if (current->varType == &CS_VAR_TYPE_A) {
        /* clear the beginning portion of outputs for sample accurate end */
        if (offset) {
          memset(out, '\0', sizeof(cs_float) * offset);
        }

        /* clear the end portion of outputs for sample accurate end */
        if (early) {
          memset((cs_float*)out + g_ksmps, '\0', sizeof(cs_float) * early);
        }
      } else if (current->varType == &CS_VAR_TYPE_ARRAY &&
                 current->subType == &CS_VAR_TYPE_A) {
        if (offset || early) {
          ARRAYDAT* outDat = (ARRAYDAT*)out;
          size_t count;
          size_t strideSamples;
          if (UNLIKELY(udo_audio_array_layout(
                         csound, outDat, &count, &strideSamples) != OK ||
                       g_ksmps < 0 || early < 0 || offset < 0 ||
                       !udo_audio_array_range_valid(
                         strideSamples, 0, (size_t)g_ksmps +
                                           (size_t)early))) {
            return csound->PerfError(
              csound, &p->h, "%s\n",
              Str("UDO audio-array output layout changed during performance"));
          }

          if (offset) {
            for (size_t j = 0; j < count; j++) {
              size_t memberOffset = j * strideSamples;
              cs_float* outMem = outDat->data + memberOffset;
              memset(outMem, '\0', sizeof(cs_float) * offset);
            }
          }

          if (early) {
            for (size_t j = 0; j < count; j++) {
              size_t memberOffset = j * strideSamples;
              cs_float* outMem = outDat->data + memberOffset;
              memset(outMem + g_ksmps, '\0', sizeof(cs_float) * early);
            }
          }
        }
      } else {
        if (UNLIKELY(UDO_COPY_PERF_VALUE(csound, current, out, in,
                                         p->h.insdshead) != OK)) {
          return csound->PerfError(
            csound, &p->h,
            Str("UDO output changed capacity during performance\n"));
        }
      }
    }
    current = current->next;
  }
  udo_refresh_init_rate_outputs(p, 1);
  return OK;
}

// local ksmps and global sr, pass-by-copy
int32_t useropcd_local_ksmps(CSOUND *csound, UOPCODE *p)
{
  int32_t    g_ksmps, ofs, early, offset, i;
  OPDS *opstart;
  OPCODINFO   *inm;
  CS_VARIABLE* current;
  INSDS    *this_instr = p->ip;
  cs_float** internal_ptrs = p->buf->iobufp_ptrs;
  cs_float** external_ptrs = p->ar;
  int32_t done;
  int32_t inchnls = csound->inchnls;
  int32_t insmps = csound->inchnls * this_instr->ksmps;

  done = ATOMIC_GET(p->ip->init_done);
  if (UNLIKELY(!done)) /* init not done, exit */
    return OK;

  p->ip->relesing = ATOMIC_GET8(p->parent_ip->relesing);   /* IV - Nov 16 2002 */
  early = p->h.insdshead->ksmps_no_end;
  offset = p->h.insdshead->ksmps_offset;
  p->ip->spin = p->parent_ip->spin;
  p->ip->spout = p->parent_ip->spout;
  inm = p->buf->opcode_info;

  /* global ksmps is the caller instr ksmps minus sample-accurate end */
  g_ksmps = CS_KSMPS - early;

  /* sample-accurate offset and unified local-ksmps execution loop */
  {
    int32_t lksmps = this_instr->ksmps;
    ofs = offset;
    int32_t start = (ofs / lksmps) * lksmps;
    size_t asigSize = (size_t)lksmps * sizeof(cs_float);
    this_instr->spin += inchnls * start;
    this_instr->spout += start;
    if (start > 0)
      udo_pass_cycles(csound, this_instr, start / lksmps, NULL);
    this_instr->ksmps_offset = (lksmps == 1) ? 0 : (ofs - start);
    this_instr->ksmps_no_end = 0;
    ofs = start;
#ifdef USE_JIT
    const JIT_CODE *jit = find_jit_code(csound, p, 1);
#endif
    do {
#ifdef USE_JIT
      if (jit != NULL) {
        int32_t error;
        int32_t status = run_jit_loop(csound, p, jit, &ofs, g_ksmps,
                                      &error);
        if (status == JIT_DONE)
          break;
        if (error > 0 && p->ip != NULL)
          return error;
        /* The interpreter finishes the sample, and the block with it: an
           opcode that jumped is likely to jump at the next sample too. */
        jit = NULL;
        opstart = status == JIT_RESUME && p->ip != NULL &&
                  this_instr->pds != NULL ?
          this_instr->pds->nxtp : NULL;
        goto run_chain;
      }
#endif
      this_instr->kcounter++; /* kcounter needs to be incremented BEFORE perf */
      /* copy inputs */
      current = inm->in_arg_pool->head;
      for (i = 0; i < inm->inchns; i++) {
        // this hardcoded type check for non-perf time vars needs to change
        // to use generic code...
        // skip a-vars for now, handle uniquely within performance loop
        if (current->varType != &CS_VAR_TYPE_I &&
            current->varType != &CS_VAR_TYPE_b &&
            current->varType != &CS_VAR_TYPE_A &&
            current->subType != &CS_VAR_TYPE_I &&
            current->subType != &CS_VAR_TYPE_A) {
          // This one checks if an array has a subtype of 'i'
          void* in = (void*)external_ptrs[i + inm->outchns];
          void* out = (void*)internal_ptrs[i + inm->outchns];
          if (UNLIKELY(UDO_COPY_PERF_VALUE(csound, current, out, in,
                                           p->h.insdshead) != OK)) {
            return csound->PerfError(
              csound, &p->h,
              Str("UDO input changed capacity during performance\n"));
          }
        } else if (current->varType == &CS_VAR_TYPE_A) {
          cs_float* in = (void*)external_ptrs[i + inm->outchns];
          cs_float* out = (void*)internal_ptrs[i + inm->outchns];
          if (lksmps == 1)
            *out = *(in + ofs);
          else
            memcpy(out, in + ofs, asigSize);
        } else if (current->varType == &CS_VAR_TYPE_ARRAY &&
                   current->subType == &CS_VAR_TYPE_A) {
          ARRAYDAT* src = (ARRAYDAT*)external_ptrs[i + inm->outchns];
          ARRAYDAT* target = (ARRAYDAT*)internal_ptrs[i + inm->outchns];
          size_t count;
          size_t sourceStride, targetStride;
          size_t localSamples = (size_t)lksmps;
          if (UNLIKELY(udo_audio_array_pair_layout(
                         csound, src, target, &count, &sourceStride,
                         &targetStride) != OK ||
                       !udo_audio_array_range_valid(
                         sourceStride, ofs, localSamples) ||
                       !udo_audio_array_range_valid(
                         targetStride, 0, localSamples))) {
            return csound->PerfError(
              csound, &p->h, "%s\n",
              Str("UDO audio-array input layout changed during performance"));
          }

          for (size_t j = 0; j < count; j++) {
            cs_float* in = src->data + j * sourceStride;
            cs_float* out = target->data + j * targetStride;
            if (lksmps == 1)
              *out = *(in + ofs);
            else
              memcpy(out, in + ofs, asigSize);
          }
        }
        current = current->next;
      }

      if (lksmps > 1) {
        this_instr->ksmps_offset = (ofs == start) ? (offset % lksmps) : 0;
        this_instr->ksmps_no_end = (ofs + lksmps >= g_ksmps) ? (early % lksmps) : 0;
      }

      /* run each opcode */
      opstart = this_instr->nxtp;
#ifdef USE_JIT
    run_chain:
#endif
      if (opstart != NULL) {
        OPCODE_EXECUTION execution;
        int32_t error = OK;
        opcode_execution_enter(csound, &execution, OPCODE_PERF, this_instr, NULL);
#ifdef USE_JIT
        error = run_jit_cycle(csound, p, &opstart);
        if (opstart != NULL)
#endif
        do {
          if (UNLIKELY(!ATOMIC_GET8(this_instr->actflg))) break;
          this_instr->pds = opstart;
          error = (*opstart->perf)(csound, opstart);
          opstart = this_instr->pds;
        } while (error == 0 && p->ip != NULL
                 && (opstart = opstart->nxtp));
        opcode_execution_leave(&execution);
        if (UNLIKELY(error > 0 && p->ip != NULL))
          return error;
      }

      if (UNLIKELY(p->ip == NULL || !ATOMIC_GET8(this_instr->actflg)))
        goto endop;
      if (UNLIKELY(udo_snapshot_outputs(csound, p, 0) != OK))
        return csound->PerfError(csound, &p->h,
                                 Str("UDO output changed capacity during performance\n"));

      /* copy a-sig outputs, accounting for offset */
      current = inm->out_arg_pool->head;
      for (i = 0; i < inm->outchns; i++) {
        if (current->varType == &CS_VAR_TYPE_A) {
          cs_float* in = (void*)internal_ptrs[i];
          cs_float* out = (void*)external_ptrs[i];
          if (lksmps == 1)
            *(out + ofs) = *in;
          else
            memcpy(out + ofs, in, asigSize);
        } else if (current->varType == &CS_VAR_TYPE_ARRAY &&
                   current->subType == &CS_VAR_TYPE_A) {
          ARRAYDAT* src = (ARRAYDAT*)internal_ptrs[i];
          ARRAYDAT* target = (ARRAYDAT*)external_ptrs[i];
          size_t count;
          size_t sourceStride, targetStride;
          size_t localSamples = (size_t)lksmps;
          if (UNLIKELY(udo_audio_array_pair_layout(
                         csound, src, target, &count, &sourceStride,
                         &targetStride) != OK ||
                       !udo_audio_array_range_valid(
                         sourceStride, 0, localSamples) ||
                       !udo_audio_array_range_valid(
                         targetStride, ofs, localSamples))) {
            return csound->PerfError(
              csound, &p->h, "%s\n",
              Str("UDO audio-array output layout changed during performance"));
          }
          for (size_t j = 0; j < count; j++) {
            cs_float* in = src->data + j * sourceStride;
            cs_float* out = target->data + j * targetStride;
            if (lksmps == 1)
              *(out + ofs) = *in;
            else
              memcpy(out + ofs, in, asigSize);
          }
        }
        current = current->next;
      }

      this_instr->spout += lksmps;
      this_instr->spin  += insmps;
    } while ((ofs += lksmps) < g_ksmps);
  }


  int32_t error = udo_finish_local_ksmps(csound, p, offset, early, g_ksmps);
  if (UNLIKELY(error != OK))
    return error;
 endop:
  /* check if instrument was deactivated (e.g. by perferror) */
  if (!p->ip)                                         /* loop to last opds */
    while (CS_PDS && CS_PDS->nxtp) CS_PDS = CS_PDS->nxtp;

  return OK;
}

#ifdef USE_JIT
/* The code this call can run with others that have it too, or NULL. */
static const JIT_CODE *find_jit_voices(CSOUND *csound, UOPCODE *p)
{
  const INSDS *caller = p->h.insdshead;
  if (p->h.perf != (SUBR)useropcd_local_ksmps || p->ip == NULL ||
      caller->ksmps_offset != 0 || caller->ksmps_no_end != 0 ||
      !ATOMIC_GET(p->ip->init_done))
    return NULL;
  const JIT_CODE *jit = find_jit_code(csound, p, 1);
  if (jit != NULL && jit->voices[0] == NULL) {
    JIT_FRAME frame;
    jit_frame_init(&frame, csound, p, p->ip);
    jit = jit_inlined(jit, &frame);
  }
  return jit != NULL && jit->voices[0] != NULL ? jit : NULL;
}

void useropcd_run_voices(CSOUND *csound, UOPCODE **calls, int32_t count,
                         int32_t *errors, OPCODE_EXECUTION *execution)
{
  JIT_FRAME frames[JIT_MOST_LANES];
  const JIT_CODE *jit = NULL;
  int32_t joined[JIT_MAX_VOICES], left = 0;
  for (int32_t i = 0; i < count; i++) {
    const JIT_CODE *found = find_jit_voices(csound, calls[i]);
    if (jit == NULL)
      jit = found;
    if (found != NULL && found == jit)
      joined[left++] = i;
  }
  /* The ones that are left without company run as usual. */
  int32_t groups = left & ~1, next = 0;
  JIT_COUNTS *counts =
    count > 0 ? jit_of_instance(calls[0]->h.insdshead)->counts : NULL;
  if (counts != NULL)
    counts->calls[0] += (uint64_t)(count - groups);
  for (int32_t i = 0; i < count; i++) {
    if (next < groups && joined[next] == i) {
      next++;
      continue;
    }
    execution->instrument = calls[i]->h.insdshead;
    errors[i] = calls[i]->h.perf(csound, calls[i]);
  }
  for (int32_t from = 0, size; from < groups; from += size) {
    int32_t which = JIT_VOICE_SIZES - 1;
    while (2 << which > groups - from || jit->voices[which] == NULL)
      which--;
    size = 2 << which;
    int32_t fit = 1;
    for (int32_t i = 0; i < size; i++) {
      UOPCODE *p = calls[joined[from + i]];
      jit_frame_init(&frames[i], csound, p, p->ip);
      frames[i].ar = p->ar;
      frames[i].end = CS_KSMPS;
      /* A merge can have retired this code since find_jit_voices looked. */
      if (jit->baseCount > 0 && jit_inlined(p->jit, &frames[i]) != jit)
        fit = 0;
    }
    if (counts != NULL)
      counts->calls[fit ? which + 1 : 0] += (uint64_t)size;
    for (int32_t i = 0; !fit && i < size; i++) {
      UOPCODE *p = calls[joined[from + i]];
      execution->instrument = p->h.insdshead;
      errors[joined[from + i]] = p->h.perf(csound, p);
    }
    if (!fit)
      continue;
    for (int32_t i = 0; i < size; i++) {
      UOPCODE *p = calls[joined[from + i]];
      INSDS *ip = p->ip;
      ip->relesing = ATOMIC_GET8(p->parent_ip->relesing);
      ip->spin = p->parent_ip->spin;
      ip->spout = p->parent_ip->spout;
      ip->ksmps_offset = 0;
      ip->ksmps_no_end = 0;
      ip->kcounter += CS_KSMPS;
    }
    jit->voices[which](frames);
    for (int32_t i = 0; i < size; i++) {
      UOPCODE *p = calls[joined[from + i]];
      jit_end_inlined(jit, &frames[i], CS_KSMPS, JIT_DONE);
      execution->instrument = p->h.insdshead;
      errors[joined[from + i]] =
        udo_finish_local_ksmps(csound, p, 0, 0, (int32_t)CS_KSMPS);
    }
  }
}
#endif

// Pass-by-copy, with sample rate conversion when the local sr differs.
int32_t useropcd_pass_by_copy(CSOUND *csound, UOPCODE *p)
{
  /* Opcode ownership is stable; p->ip can still become NULL on turnoff. */
  INSDS *this_instr = p->ip;
  cs_float   **tmp;
  OPCODINFO   *inm;
  CS_VARIABLE* current;
  int32_t i, done;
  int32_t resample = p->ip->esr != p->parent_ip->esr;
  int32_t undersample = p->ip->esr < p->parent_ip->esr;
  /* undersample reduces sr and ksmps together: one local block per call. */
  int32_t os = undersample ? 1 : (int32_t) (p->ip->esr/p->parent_ip->esr);
  inm = (OPCODINFO*) p->h.optext->t.oentry->useropinfo;
  done = ATOMIC_GET(p->ip->init_done);

  if (UNLIKELY(!done)) /* init not done, exit */
    return OK;

  /* VL 18.12.24: ksmps_no_end is copied here as it
     applies only to last kcycle, and ksmps_offset as it applies only
     to the caller's block it was set for */
  p->ip->ksmps_offset = p->h.insdshead->ksmps_offset;
  p->ip->ksmps_no_end = p->h.insdshead->ksmps_no_end;
  if (undersample) {
    uint32_t parent_size = CS_KSMPS, local_size = p->ip->ksmps;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t end = parent_size - p->h.insdshead->ksmps_no_end;
    /* Round boundaries up to the next local sample. */
    p->ip->ksmps_offset =
      (uint32_t) (((uint64_t) offset * local_size + parent_size - 1) / parent_size);
    p->ip->ksmps_no_end = local_size -
      (uint32_t) (((uint64_t) end * local_size + parent_size - 1) / parent_size);
  }
  /* The note's local samples in this call: oversample runs os cycles of
     ksmps over os times the caller's samples. */
  uint32_t lksmps = p->ip->ksmps;
  uint32_t first = p->ip->ksmps_offset * os;
  uint32_t last = (lksmps - p->ip->ksmps_no_end) * os;
  p->ip->spin = p->parent_ip->spin;
  p->ip->spout = p->parent_ip->spout;

  p->ip->relesing = ATOMIC_GET8(p->parent_ip->relesing);
  tmp = p->buf->iobufp_ptrs;
  inm = p->buf->opcode_info;

  cs_float** internal_ptrs = tmp;
  cs_float** external_ptrs = p->ar;
  int32_t ocnt = 0;
  int32_t error = OK;

  /*  run each opcode, oversampling if necessary  */
  for(ocnt = 0; ocnt < os; ocnt++){
    error = OK;
    int cvt;
    OPDS *opstart;
    /* Each local cycle takes the part of the note that falls in it, and
       one with none of it does not run, as under setksmps. */
    uint32_t from = (uint32_t) ocnt * lksmps, to = from + lksmps;
    int32_t active = first < to && last > from;
    p->ip->ksmps_offset = active && first > from ? first - from : 0;
    p->ip->ksmps_no_end = active && last < to ? to - last : 0;
    /* copy inputs */
    current = inm->in_arg_pool->head;
    for (i = cvt = 0; i < inm->inchns; i++, cvt++) {
      // this hardcoded type check for non-perf time vars needs to
      // change to use generic code...
      if (current->varType != &CS_VAR_TYPE_I &&
          current->varType != &CS_VAR_TYPE_b &&
          current->subType != &CS_VAR_TYPE_I) {
        if(!resample) {
          if (current->varType == &CS_VAR_TYPE_A && CS_KSMPS == 1) {
            *internal_ptrs[i + inm->outchns] = *external_ptrs[i + inm->outchns];
          } else {
            void* in = (void*)external_ptrs[i + inm->outchns];
            void* out = (void*)internal_ptrs[i + inm->outchns];
            if (UNLIKELY(UDO_COPY_PERF_VALUE(csound, current, out, in,
                                             p->h.insdshead) != OK)) {
              return csound->PerfError(
                csound, &p->h,
                Str("UDO input changed capacity during performance\n"));
            }
          }
        } else { // under/oversampling
          void* in = (void*) external_ptrs[i + inm->outchns];
          void* out = (void*) internal_ptrs[i + inm->outchns];
          if (UNLIKELY(src_convert(csound, p->cvt_in[cvt], in, out) != OK))
            return csound->PerfError(csound, &p->h,
                                     Str("could not convert UDO input sample rate\n"));
        }
      }
      current = current->next;
    }

    if ((opstart = (OPDS *) (p->ip->nxtp)) != NULL) {
      p->ip->kcounter++;  /* kcount should be incremented BEFORE perf */
      /* A cycle with none of the note keeps time, and runs nothing: what
         its body calls keeps time with it. */
      if (!active)
        udo_skip_calls(csound, p->ip, 1, NULL);
      else {
        OPCODE_EXECUTION execution;
        opcode_execution_enter(csound, &execution, OPCODE_PERF, this_instr, NULL);
#ifdef USE_JIT
        error = run_jit_cycle(csound, p, &opstart);
        if (opstart != NULL)
#endif
        do {
          if (UNLIKELY(!ATOMIC_GET8(this_instr->actflg))) break;
          this_instr->pds = opstart;
          error = (*opstart->perf)(csound, opstart);
          opstart = this_instr->pds;
        } while (error == 0 && p->ip != NULL
                 && (opstart = opstart->nxtp));
        opcode_execution_leave(&execution);
        if (UNLIKELY(error > 0 && p->ip != NULL))
          goto endop;
      }
    }

    if (UNLIKELY(p->ip == NULL || !ATOMIC_GET8(this_instr->actflg)))
      goto endop;
    if (UNLIKELY(udo_snapshot_outputs(csound, p, 0) != OK))
      return csound->PerfError(csound, &p->h,
                               Str("UDO output changed capacity during performance\n"));

    /* copy outputs */
    current = inm->out_arg_pool->head;
    for (i = cvt = 0; i < inm->outchns; i++, cvt++) {
      // this hardcoded type check for non-perf time vars needs to change to
      // use generic code...
      if (current->varType != &CS_VAR_TYPE_I &&
          current->varType != &CS_VAR_TYPE_b &&
          current->subType != &CS_VAR_TYPE_I) {
        if(!resample) {
          if (current->varType == &CS_VAR_TYPE_A && CS_KSMPS == 1) {
            *external_ptrs[i] = *internal_ptrs[i];
          } else {
            void* in = (void*)internal_ptrs[i];
            void* out = (void*)external_ptrs[i];
            if (UNLIKELY(UDO_COPY_PERF_VALUE(csound, current, out, in,
                                             p->h.insdshead) != OK)) {
              return csound->PerfError(
                csound, &p->h,
                Str("UDO output changed capacity during performance\n"));
            }
          }
        }
        /* What is not converted leaves with the last local cycle, as from a
           local ksmps: an output that is also an input must not change under
           the cycles still to run. */
        else if (p->cvt_out[cvt]->ncvt || ocnt == os - 1) {
          /* A cycle the body did not run gives the converter silence, not
             what the body's audio outputs held from before. */
          void* in = !active && p->cvt_out[cvt]->silence != NULL ?
            NULL : (void*)internal_ptrs[i];
          void* out = (void*)external_ptrs[i];
          if (UNLIKELY(src_convert(csound, p->cvt_out[cvt], in, out) != OK))
            return csound->PerfError(csound, &p->h,
                                     Str("could not convert UDO output sample rate\n"));
          /* Conversion may retain filter history outside this note, and its
             latency carries the note past its end. Clear inactive samples in
             the caller's units after the cycle that converts them. */
          if (ocnt == os - 1 &&
              (p->h.insdshead->ksmps_offset || p->h.insdshead->ksmps_no_end)) {
            cs_float *audio = out;
            int32_t count = current->varType == &CS_VAR_TYPE_A ? 1 : 0;
            int32_t stride = CS_KSMPS;
            uint32_t offset = p->h.insdshead->ksmps_offset;
            uint32_t early = p->h.insdshead->ksmps_no_end;
            if (current->varType == &CS_VAR_TYPE_ARRAY &&
                current->subType == &CS_VAR_TYPE_A) {
              ARRAYDAT *array = out;
              audio = array->data;
              stride = array->arrayMemberSize / sizeof(cs_float);
              count = p->cvt_out[cvt]->ncvt;
            }
            for (int32_t n = 0; n < count; n++, audio += stride) {
              memset(audio, 0, offset * sizeof(cs_float));
              memset(audio + CS_KSMPS - early, 0, early * sizeof(cs_float));
            }
          }
        }
      }
      current = current->next;
    }
  }
  udo_refresh_init_rate_outputs(p, 1);

 endop:
  /* check if instrument was deactivated (e.g. by perferror) */
  if (!p->ip)  {                   /* loop to last opds */
    while (CS_PDS && CS_PDS->nxtp) {
      CS_PDS = CS_PDS->nxtp;
    }
  }
  if(p->ip) { // check in case instrument has called turnoff
  p->ip->ksmps_offset = 0; /* reset sample-accuracy offset */
  p->ip->ksmps_no_end = 0;  /* reset end of loop samples */
  }
  return error > 0 ? error : OK;
}

/* Work out what this call copies in each block. An answer that says there is
   nothing to do must match the tests that pbr_snapshot_colliding_inputs() and
   pbr_sync_pass_through_outputs() make during performance. */
static void pbr_find_copies(UOPCODE *p)
{
  const OPCODINFO *info = p->buf->opcode_info;
  const PBR_REWIRE_PLAN *plan = info->pbr_plan;
  int32_t copies = UDO_COPIES_KNOWN;

  for (int32_t i = 0; i < info->inchns; i++) {
    if (pbr_input_uses_xin_copy(p, i, p->ar[info->outchns + i])) {
      copies |= UDO_COPIES_INPUTS;
      break;
    }
  }
  if (plan != NULL && plan->seed_entries != NULL)
    copies |= UDO_COPIES_OUTPUTS;
  for (int32_t i = 0; i < info->outchns; i++) {
    if (p->buf->iobufp_ptrs[i] != NULL && p->buf->iobufp_ptrs[i] != p->ar[i])
      copies |= UDO_COPIES_OUTPUTS;
  }
  for (const UDO_OUTPUT_SNAPSHOT *snapshot = p->output_snapshots;
       snapshot != NULL; snapshot = snapshot->next) {
    if (snapshot->active)
      copies |= UDO_COPIES_OUTPUTS;
  }
  p->copies = copies;
}

int32_t user_opcode_can_inline(UOPCODE *p, int32_t byReference,
                               int32_t copiesInputs)
{
  const INSDS *caller = p->h.insdshead;
  if (p->parent_ip != caller || p->ip->ksmps != caller->ksmps ||
      p->ip->esr != caller->esr)
    return 0;
  if (byReference) {
    if (p->h.perf != (SUBR)useropcd_pass_by_ref)
      return 0;
    if (p->copies == UDO_COPIES_UNKNOWN)
      pbr_find_copies(p);
    return p->copies ==
      (UDO_COPIES_KNOWN | (copiesInputs ? UDO_COPIES_INPUTS : 0));
  }
  if (p->h.perf != (SUBR)useropcd_pass_by_copy)
    return 0;
  for (const UDO_OUTPUT_SNAPSHOT *snapshot = p->output_snapshots;
       snapshot != NULL; snapshot = snapshot->next)
    if (snapshot->active)
      return 0;
  return 1;
}

/** Runs perf-time chain*/
int32_t useropcd_pass_by_ref(CSOUND *csound, UOPCODE *p)
{
  /* This caller slot holds the current opcode, including across nested calls. */
  INSDS *caller_ip = p->h.insdshead;
  OPDS    *saved_pds = caller_ip->pds;
  int32_t copyResult = OK;
  int32_t seedResult = OK;
  int32_t done;
  int32_t error = OK;
  done = ATOMIC_GET(p->ip->init_done);
  if (UNLIKELY(!done)) /* init not done, exit */
    return OK;
  p->ip->spin = p->parent_ip->spin;
  p->ip->spout = p->parent_ip->spout;
  /* The body runs on the caller's block: take its sample-accurate bounds. */
  p->ip->ksmps_offset = caller_ip->ksmps_offset;
  p->ip->ksmps_no_end = caller_ip->ksmps_no_end;
  if (UNLIKELY(p->copies == UDO_COPIES_UNKNOWN))
    pbr_find_copies(p);
  if (p->copies & UDO_COPIES_INPUTS)
    pbr_snapshot_colliding_inputs(csound, p, p->ip, 0, 1, &copyResult);
  if (p->copies & UDO_COPIES_OUTPUTS)
    seedResult = pbr_seed_pass_through_outputs(csound, p, p->ip, 0);
  if (UNLIKELY(copyResult != OK || seedResult != OK)) {
    return csound->PerfError(
      csound, &p->h,
      Str("pass-by-reference UDO value changed capacity during performance\n"));
  }
  p->ip->kcounter++;  /* kcount should be incremented BEFORE perf */
  if (UNLIKELY(!(caller_ip->pds = (OPDS*) (p->ip->nxtp))))
    goto writeback; /* no perf code */

  /* IV - Nov 16 2002: update release flag */
  p->ip->relesing = ATOMIC_GET8(p->parent_ip->relesing);

  /*  run each opcode  */
  OPCODE_EXECUTION execution;
  opcode_execution_enter(csound, &execution, OPCODE_PERF, p->ip, NULL);
  caller_ip->pds->insdshead->pds = NULL;
#ifdef USE_JIT
  OPDS *next = caller_ip->pds;
  INSDS *body = p->ip;
  error = run_jit_cycle(csound, p, &next);
  body->pds = NULL;
  if (next != NULL)
    caller_ip->pds = next;
  if (next != NULL)
#endif
  do {
    OPDS *opstart;
    OPDS *jump;
    if (UNLIKELY(!ATOMIC_GET8(p->ip->actflg))) break;
    opstart = caller_ip->pds;
    opstart->insdshead->pds = opstart;
    if (opstart->perf) {
      error = (*opstart->perf)(csound, opstart);
    }
    if (UNLIKELY(p->ip == NULL || !ATOMIC_GET8(p->ip->actflg)))
      break;
    /* A callback can change the caller slot as well as the child's jump slot. */
    jump = caller_ip->pds->insdshead->pds;
    if (jump != NULL && jump->insdshead) {
      caller_ip->pds = jump;
      jump->insdshead->pds = NULL;
    }
  } while (error == 0 && p->ip != NULL
           && (caller_ip->pds = caller_ip->pds->nxtp));
  opcode_execution_leave(&execution);
  if (UNLIKELY(error > 0))
    goto endop;

 writeback:
  if (UNLIKELY(p->ip == NULL || !ATOMIC_GET8(p->ip->actflg)))
    goto endop;
  /* asked again: a body that runs an init pass of itself binds again */
  if (UNLIKELY(p->copies == UDO_COPIES_UNKNOWN))
    pbr_find_copies(p);
  if ((p->copies & UDO_COPIES_OUTPUTS) &&
      UNLIKELY(pbr_sync_pass_through_outputs(
                 csound, p, p->ip, 0) != OK ||
               pbr_writeback_pass_through_inputs(
                 csound, p, p->ip, 0) != OK)) {
    caller_ip->pds = saved_pds;
    return csound->PerfError(
      csound, &p->h,
      Str("pass-by-reference UDO value changed capacity during performance\n"));
  }

 endop:
  /* restore globals */
  caller_ip->pds = saved_pds;
  /* check if instrument was deactivated (e.g. by perferror) */
  if (!p->ip)  {                   /* loop to last opds */
    while (caller_ip->pds && caller_ip->pds->nxtp) {
      caller_ip->pds = caller_ip->pds->nxtp;
    }
  }
  return error > 0 ? error : OK;
}

#ifdef USE_JIT
int32_t user_opcode_finish(CSOUND *csound, UOPCODE *p, INSDS *ip,
                           int32_t error)
{
  OPDS *op = ip->pds;
  INSDS *caller = p->h.insdshead;
  const OPCODINFO *info = p->buf->opcode_info;
  const int32_t byReference = p->h.perf == (SUBR)useropcd_pass_by_ref;

  while (error == OK && p->ip != NULL && op != NULL &&
         (op = op->nxtp) != NULL && ATOMIC_GET8(ip->actflg)) {
    ip->pds = op;
    error = op->perf(csound, op);
    if (ip->pds != NULL)
      op = ip->pds;
  }
  if (error > 0 || p->ip == NULL || !ATOMIC_GET8(ip->actflg))
    goto endop;
  if (byReference) {
    if (p->copies == UDO_COPIES_UNKNOWN)
      pbr_find_copies(p);
    if ((p->copies & UDO_COPIES_OUTPUTS) &&
        UNLIKELY(pbr_sync_pass_through_outputs(csound, p, ip, 0) != OK ||
                 pbr_writeback_pass_through_inputs(csound, p, ip, 0) != OK))
      return csound->PerfError(
        csound, &p->h,
        Str("pass-by-reference UDO value changed capacity during performance\n"));
  } else {
    const CS_VARIABLE *current = info->out_arg_pool->head;
    if (UNLIKELY(udo_snapshot_outputs(csound, p, 0) != OK))
      return csound->PerfError(csound, &p->h,
                               Str("UDO output changed capacity during performance\n"));
    for (int32_t i = 0; i < info->outchns; i++, current = current->next) {
      if (current->varType == &CS_VAR_TYPE_I ||
          current->varType == &CS_VAR_TYPE_b ||
          current->subType == &CS_VAR_TYPE_I)
        continue;
      if (UNLIKELY(UDO_COPY_PERF_VALUE(csound, current, (void *)p->ar[i],
                                       (void *)p->buf->iobufp_ptrs[i],
                                       caller) != OK))
        return csound->PerfError(
          csound, &p->h,
          Str("UDO output changed capacity during performance\n"));
    }
    udo_refresh_init_rate_outputs(p, 1);
  }

 endop:
  if (p->ip == NULL) { /* the instrument is over: loop to last opds */
    while (caller->pds != NULL && caller->pds->nxtp != NULL)
      caller->pds = caller->pds->nxtp;
  } else if (byReference) {
    ip->pds = NULL;
  } else {
    ip->ksmps_offset = 0;
    ip->ksmps_no_end = 0;
  }
  return error > 0 ? error : OK;
}
#endif

/*
  This opcode sets the local ksmps for an instrument
  it can be used on any instrument with the implementation
  of a mechanism to perform at local ksmps (in kperf etc)
*/
int32_t setksmpsset(CSOUND *csound, SETKSMPS *p)
{

  if(p->h.insdshead->instr->glbvarcnt > 0 &&
     *p->i_ksmps > 0 /* no-op */ &&
     csound->ksmps != *p->i_ksmps /* no-op */)
    return csoundInitError(csound, Str("local ksmps not permitted with global audio vars\n"));

  uint32_t  l_ksmps, n;
  OPCOD_IOBUFS *udo = (OPCOD_IOBUFS *) p->h.insdshead->opcod_iobufs;
  cs_float parent_sr = udo ? udo->parent_ip->esr : csound->esr;
  cs_float parent_ksmps = udo ? udo->parent_ip->ksmps : csound->ksmps;

  if(CS_ESR != parent_sr)
    return csoundInitError(csound,
                           Str("can't set ksmps value if local sr != parent sr\n"));
  if(CS_KSMPS != parent_ksmps) return OK; // no op if this has already changed

  l_ksmps = (uint32_t) *(p->i_ksmps);
  if (!l_ksmps) return OK;       /* zero: do not change */
  if (UNLIKELY(l_ksmps < 1 || l_ksmps > CS_KSMPS ||
               ((CS_KSMPS / l_ksmps) * l_ksmps != CS_KSMPS))) {
    return csoundInitError(csound,
                           Str("setksmps: invalid ksmps value: %d, original: %d\n"),
                           l_ksmps, CS_KSMPS);
  }

  n = CS_KSMPS / l_ksmps;
  p->h.insdshead->xtratim *= n;
  CS_KSMPS = l_ksmps;
  CS_ONEDKSMPS = FL(1.0) / (cs_float) CS_KSMPS;
  CS_EKR = CS_ESR / (cs_float) CS_KSMPS;
  CS_ONEDKR = FL(1.0) / CS_EKR;
  CS_KICVT = (cs_float) FMAXLEN / CS_EKR;
  CS_KCNT *= n;

  /* VL 13-12-13 */
  /* this sets ksmps and kr local variables */
  /* lookup local ksmps variable and init with ksmps */
  INSTRTXT *ip = p->h.insdshead->instr;
  CS_VARIABLE *var =
    csoundFindVariableWithName(csound, ip->varPool, "ksmps");
  cs_float *varmem = p->h.insdshead->lclbas + var->memBlockIndex;
  *varmem = CS_KSMPS;

  /* same for kr */
  var =
    csoundFindVariableWithName(csound, ip->varPool, "kr");
  varmem = p->h.insdshead->lclbas + var->memBlockIndex;
  *varmem = CS_EKR;

  return OK;
}

/* oversample opcode
   oversample ifactor
   ifactor - oversampling factor (positive integer)

   if oversampling is used, xin/xout need
   to initialise the converters.
   oversampling is not allowed with local ksmps.
   Audio/control array arguments are supported.
*/
int32_t oversampleset(CSOUND *csound, OVSMPLE *p) {
  if(p->h.insdshead->instr->glbvarcnt > 0 &&
     *p->os > 1 /* no op */)
    return csoundInitError(csound, Str("local sr not permitted with global audio vars\n"));

  int32_t os;
  cs_float l_sr;
  OPCOD_IOBUFS *udo = (OPCOD_IOBUFS *) p->h.insdshead->opcod_iobufs;
  cs_float parent_sr, parent_ksmps;

  if(udo == NULL)
    return csound->InitError(csound, Str("oversampling only allowed in UDOs\n"));

  parent_sr = udo->parent_ip->esr;
  parent_ksmps = udo->parent_ip->ksmps;

  if(CS_KSMPS != parent_ksmps)
    return csoundInitError(csound,
                           Str("can't oversample if local ksmps != parent ksmps\n"));

  os = CS_FLOAT2LRND(*p->os);
  if(os < 1)
    return csound->InitError(csound, Str("illegal oversampling ratio: %d\n"), os);
  if(os == 1 || CS_ESR != parent_sr) return OK; /* no op if changed already */
  l_sr = CS_ESR*os;
  CS_ESR = l_sr;
  CS_PIDSR = PI/l_sr;
  CS_ONEDSR = 1./l_sr;
  CS_SICVT = (cs_float) FMAXLEN / CS_ESR;
  CS_EKR = CS_ESR/CS_KSMPS;
  CS_ONEDKR = 1./CS_EKR;
  CS_KICVT = (cs_float) FMAXLEN / CS_EKR;
  /* ksmps does not change,
     however, because we are oversampling, we will need
     to run the code os times in a loop to consume
     os*ksmps input samples and produce os*ksmps output
     samples. This means that the kcounter will run faster by a
     factor of os, and xtratim also needs to be scaled by
     that factor.
  */
  p->h.insdshead->xtratim *= os;
  CS_KCNT *= os;
  /* oversampling mode (s) */
  p->h.insdshead->in_cvt = *p->in_cvt >= 0 ? CS_FLOAT2LRND(*p->in_cvt) : 0;
  if(*p->out_cvt >= 0)
    p->h.insdshead->out_cvt = CS_FLOAT2LRND(*p->out_cvt);
  else p->h.insdshead->out_cvt = p->h.insdshead->in_cvt;
  /* set local sr variable */
  INSTRTXT *ip = p->h.insdshead->instr;
  CS_VARIABLE *var =
    csoundFindVariableWithName(csound, ip->varPool, "sr");
  cs_float *varmem = p->h.insdshead->lclbas + var->memBlockIndex;
  *varmem = CS_ESR;
  var = csoundFindVariableWithName(csound, ip->varPool, "kr");
  varmem = p->h.insdshead->lclbas + var->memBlockIndex;
  *varmem = CS_EKR;

  if (udo->iflag & UDO_IOBUF_INITIALIZED) // if xin has already been called, reset bufs
    return set_inbufs(csound, &(p->h), udo);
  else return OK;
}

/* undersample opcode
   undersample ifactor
   ifactor - undersampling factor (positive integer)

   if undersampling is used, xin/xout need
   to initialise the converters.
   Audio/control array arguments are supported.
   It modifies ksmps according to the resampling factor.
*/
int32_t undersampleset(CSOUND *csound, OVSMPLE *p) {
  if(p->h.insdshead->instr->glbvarcnt > 0  &&
     *p->os > 1 /* no op */)
    return csoundInitError(csound, Str("local sr not permitted with global audio vars\n"));

  int32_t os, lksmps;
  cs_float l_sr, onedos;
  OPCOD_IOBUFS *udo = (OPCOD_IOBUFS *) p->h.insdshead->opcod_iobufs;
  cs_float parent_sr, parent_ksmps;

  if(udo == NULL)
    return csound->InitError(csound, Str("undersampling only allowed in UDOs\n"));

  parent_sr = udo->parent_ip->esr;
  parent_ksmps = udo->parent_ip->ksmps;

  if(CS_KSMPS != parent_ksmps)
    return csoundInitError(csound,
                           Str("can't undersample if local ksmps != parent ksmps\n"));

  os = CS_FLOAT2LRND(*p->os);
  if(os < 1)
    return csound->InitError(csound,
                             Str("illegal undersampling ratio: %d\n"), os);
  onedos = FL(1.0)/os;

  if(os == 1 || CS_ESR != parent_sr) return OK; /* no op if already changed */

  /* round to an integer number of ksmps */
  lksmps = CS_FLOAT2LRND(CS_KSMPS*onedos);
  /* and check */
  if(lksmps < 1)
    return csound->InitError(csound,
                             Str("illegal undersampling ratio: %d\n"), os);

  /* set corrected ratio  */
  onedos = (cs_float) lksmps/CS_KSMPS;

  /* and now local ksmps */
  CS_KSMPS = lksmps;
  CS_ONEDKSMPS = FL(1.0)/lksmps;
  l_sr = CS_ESR*onedos;
  CS_ESR = l_sr;
  CS_PIDSR = PI/l_sr;
  CS_ONEDSR = 1./l_sr;
  CS_SICVT = (cs_float) FMAXLEN / CS_ESR;
  CS_EKR = CS_ESR/CS_KSMPS;
  CS_ONEDKR = 1./CS_EKR;
  CS_KICVT = (cs_float) FMAXLEN / CS_EKR;

  /* sr and ksmps change by the same ratio, so control-cycle counts and
     release time already use the right units. */
  /* undersampling mode (s) */
  p->h.insdshead->in_cvt = *p->in_cvt >= 0 ? CS_FLOAT2LRND(*p->in_cvt) : 0;
  if(*p->out_cvt >= 0)
    p->h.insdshead->out_cvt = CS_FLOAT2LRND(*p->out_cvt);
  else p->h.insdshead->out_cvt = p->h.insdshead->in_cvt;
  /* set local sr variable */
  INSTRTXT *ip = p->h.insdshead->instr;
  CS_VARIABLE *var =
    csoundFindVariableWithName(csound, ip->varPool, "sr");
  cs_float *varmem = p->h.insdshead->lclbas + var->memBlockIndex;
  *varmem = CS_ESR;
  var = csoundFindVariableWithName(csound, ip->varPool, "kr");
  varmem = p->h.insdshead->lclbas + var->memBlockIndex;
  *varmem = CS_EKR;
  var = csoundFindVariableWithName(csound, ip->varPool, "ksmps");
  varmem = p->h.insdshead->lclbas + var->memBlockIndex;
  *varmem = CS_KSMPS;

  if (udo->iflag & UDO_IOBUF_INITIALIZED) // if xin has already been called, reset bufs
    return set_inbufs(csound, &(p->h), udo);
  else return OK;
}


/*
 * subinstr opcode
 */
static int32_t subinstrset_(CSOUND *csound, SUBINST *p, int32_t instno, int32_t initop)
{
  INSDS   *saved_curip = opcode_execution_instrument(csound);
  OPCODE_EXECUTION execution;
  CS_VAR_MEM   *pfield;
  int32_t     n, init_op, inarg_ofs, new_instance;
  INSTANCE_INIT_RESULT initResult;
  int32_t jumped, landed;
  INIT_LANDING landing;
  INSDS  *pip = p->h.insdshead;

  /* Entered after a jump, by a caller that goes on: no opcode runs, and
     nothing is taken or allocated. */
  if (init_jump_pending(csound))
    return NOTOK;
  init_op = (p->h.perf == NULL ? 1 : 0);
  inarg_ofs = (init_op ? 0 : SUBINSTNUMOUTS);
  if (UNLIKELY(instno < 0)) return NOTOK;
  /* IV - Oct 9 2002: need this check */
  if (UNLIKELY(!init_op && p->OUTOCOUNT > csound->nchnls)) {
    return csoundInitError(csound, "%s\n",Str("subinstr: number of output "
                                       "args greater than nchnls"));
  }
  /* IV - Oct 9 2002: copied this code from useropcdset() to fix some bugs */
  new_instance = !(pip->reinitflag | pip->tieflag) || p->ip == NULL;
  if (new_instance) {
    /* get instance */
    INSTRTXT *tp = csound->engineState.instrtxtp[instno];
    p->ip = allocate_or_take_instance(csound, tp, instno);
    if (UNLIKELY(p->ip == NULL))
      return csound->InitError(csound,
                               Str("Could not allocate subinstrument %d\n"),
                               instno);
    p->ip->insno = (int16) instno;
    p->ip->actflg++;                  /*    and mark the instr active */
    PERF_ATOMIC_ADD(csound->engineState.instrtxtp[instno]->active, 1);
    PERF_ATOMIC_ADD(csound->engineState.instrtxtp[instno]->instcnt, 1);
    p->ip->p1.value = (cs_float) instno;
    /* VL 21-10-16: iobufs are not used here and
       are causing trouble elsewhere. Commenting
       it out */
    /* p->ip->opcod_iobufs = (void*) &p->buf; */
    /* link into deact chain */
    p->ip->subins_deact = saved_curip->subins_deact;
    p->ip->opcod_deact = NULL;
    saved_curip->subins_deact = (void*) p;
    p->parent_ip = p->buf.parent_ip = saved_curip;
  }

  p->ip->esr = CS_ESR;
  p->ip->pidsr = CS_PIDSR;
  p->ip->sicvt = CS_SICVT;
  p->ip->onedsr = CS_ONEDSR;
  p->ip->ksmps = CS_KSMPS;
  p->ip->kcounter = CS_KCNT;
  p->ip->ekr = CS_EKR;
  p->ip->onedkr = CS_ONEDKR;
  p->ip->onedksmps = CS_ONEDKSMPS;
  p->ip->kicvt = CS_KICVT;


  if(!initop && p->ip->instr->glbvarcnt > 0 &&
     p->ip->ksmps != csound->ksmps)
    return csoundInitError(csound, Str("inherited local ksmps not permitted with global audio vars\n"));

  if(!initop && p->ip->instr->glbvarcnt > 0 &&
     p->ip->esr != csound->esr)
    return csoundInitError(csound, Str("inherited local sr not permitted with global audio vars\n"));

  /* copy parameters from this instrument into our subinstrument */
  NESTED_NOTE_TIMING inherited = inherit_note_timing(csound, p->ip, saved_curip);
  p->ip->m_sust   = 0;
  p->ip->nxtolap  = NULL;
  p->ip->p2       = saved_curip->p2;
  p->ip->p3       = saved_curip->p3;

  /* IV - Oct 31 2002 */
  p->ip->m_chnbp  = saved_curip->m_chnbp;
  p->ip->m_pitch  = saved_curip->m_pitch;
  p->ip->m_veloc  = saved_curip->m_veloc;

  opcode_execution_sample_bounds(csound, saved_curip, &p->ip->ksmps_offset,
                                 &p->ip->ksmps_no_end);
  p->ip->tieflag = saved_curip->tieflag;
  p->ip->reinitflag = saved_curip->reinitflag;

  /* copy remainder of pfields */
  pfield = (CS_VAR_MEM*)&p->ip->p3;
  /* by default all inputs are i-rate mapped to p-fields */
  if (UNLIKELY(p->INOCOUNT >
               (unsigned int)(csound->engineState.instrtxtp[instno]->pmax + 1)))
    return csoundInitError(csound, "%s\n", Str("subinstr: too many p-fields"));
  {
    int32_t str_cnt = 0;
    size_t bytes = 0;
    for (n = 1; (uint32_t) n < p->INOCOUNT; n++) {
      if (IS_STR_ARG(p->ar[inarg_ofs + n])) {
        const char *text = ((STRINGDAT *)p->ar[inarg_ofs + n])->data;
        size_t length = strlen(text) + 1;
        if (UNLIKELY(length > SIZE_MAX - bytes))
          return CSOUND_MEMORY;
        bytes += length;
        (pfield + n)->value = csound_encode_sstrcod(str_cnt++);
      } else {
        (pfield + n)->value = *p->ar[inarg_ofs + n];
      }
    }
    char *strings = NULL;
    if (str_cnt > 0) {
      strings = csound->Malloc(csound, bytes);
      if (UNLIKELY(strings == NULL))
        return CSOUND_MEMORY;
      char *next = strings;
      for (n = 1; (uint32_t) n < p->INOCOUNT; n++) {
        if (IS_STR_ARG(p->ar[inarg_ofs + n])) {
          const char *text = ((STRINGDAT *)p->ar[inarg_ofs + n])->data;
          size_t length = strlen(text) + 1;
          memcpy(next, text, length);
          next += length;
        }
      }
    }
    int32_t result = set_instance_strings(csound, p->ip, str_cnt, strings, bytes);
    if (strings != NULL)
      csound->Free(csound, strings);
    if (UNLIKELY(result != OK))
      return csoundInitError(csound, "%s\n", Str("subinstr: cannot store string p-fields"));
  }

  // allocate memory for a temporary store of spout buffers
  if (!init_op && !(pip->reinitflag | pip->tieflag))
    csound->AuxAlloc(csound, (int32) csound->nspout * sizeof(cs_float), &p->saved_spout);

  /* do init pass for this instr */
  if (UNLIKELY(inherit_reinit_event(csound, p->ip) != OK))
    return csoundInitError(csound, "%s\n", Str("cannot save reinit p-fields"));
  if (UNLIKELY(instance_init_begin(csound, p->ip) != CSOUND_SUCCESS)) {
    return csound->InitError(csound,
                             Str("subinstrument %d is being turned off\n"),
                             instno);
  }
  ATOMIC_SET(p->ip->init_done, 0);
  if (new_instance)
    link_live_instance(csound, p->ip);
  opcode_execution_enter(csound, &execution, OPCODE_INIT, p->ip, (OPDS *)p->ip);
  p->ip->init_pass++;
  /* A jump from its instrument's init, on a thread where an init pass would
     take it, lands here, and the subinstrument's init ends. */
  landed = init_landing_push(csound, &landing);
  if (landed) {
    if (setjmp(landing.target))
      goto finish_init;
  }
  while ((execution.initOpcode = execution.initOpcode->nxti) != NULL &&
         !init_jump_pending(csound)) {
    (*execution.initOpcode->init)(csound, execution.initOpcode);
  }
 finish_init:
  if (landed)
    init_landing_pop(&landing);
  opcode_execution_leave(&execution);
  initResult = instance_init_finish(csound, p->ip);
  /* stopped by a jump, as after an init error: not ready */
  jumped = init_jump_pending(csound);
  ATOMIC_SET(p->ip->init_done,
             initResult == INSTANCE_INIT_COMPLETE && !jumped);
  if (initResult == INSTANCE_INIT_TURNOFF || jumped) {
    return NOTOK;
  }
  publish_note_timing(csound, saved_curip, p->ip, &inherited,
                      p->ip->xtratim, 0);

  return OK;
}

int32_t subinstrset_S(CSOUND *csound, SUBINST *p){
  int32_t instno, init_op, inarg_ofs;
  /* check if we are using subinstrinit or subinstr */
  init_op = (p->h.perf == NULL ? 1 : 0);
  inarg_ofs = (init_op ? 0 : SUBINSTNUMOUTS);
  instno = csoundStringArg2Insno(csound, ((STRINGDAT *)p->ar[inarg_ofs])->data, 1);
  if (UNLIKELY(instno==NOT_AN_INSTRUMENT)) instno = -1;
  return subinstrset_(csound,p,instno,init_op);
}


int32_t subinstrset(CSOUND *csound, SUBINST *p){
  int32_t instno, init_op, inarg_ofs;
  /* check if we are using subinstrinit or subinstr */
  init_op = (p->h.perf == NULL ? 1 : 0);
  inarg_ofs = (init_op ? 0 : SUBINSTNUMOUTS);
  instno = (int32_t) *(p->ar[inarg_ofs]);
  return subinstrset_(csound,p,instno,init_op);
}

#ifdef USE_JIT
/* jit_instr_run for a subinstrument. While its opcodes run, the caller's
   pds stays at the subinstr call. Leaves it at the opcode that the
   interpreter goes on from, or NULL. */
static int32_t run_jit_subinstr(CSOUND *csound, SUBINST *p, OPDS *call,
                                int32_t cycles, int32_t *error)
{
  INSDS *ip = p->ip;
  if (ip == NULL)
    return 0;
  OPDS *first = CS_PDS, *last = (OPDS *) ip;
  CS_PDS = call;
  int32_t more = jit_instr_run(csound, ip, cycles, &last, error);
  CS_PDS = last == (OPDS *) ip ? first : last != NULL ? last->nxtp : NULL;
  if (last != (OPDS *) ip)
    ip->pds = NULL;
  return more;
}
#endif

int32_t subinstr(CSOUND *csound, SUBINST *p)
{
  OPDS    *saved_pds = CS_PDS;
  cs_float   *pbuf;
  uint32_t frame, chan;
  uint32_t nsmps = CS_KSMPS;
  INSDS *ip = p->ip;
  int32_t error = OK;
  OPCODE_EXECUTION execution;
  if (UNLIKELY(ip == NULL)) {                /* IV - Oct 26 2002 */
    return csoundPerfError(csound, &(p->h), "%s\n",
                           Str("subinstr: not initialised"));
  }

  if (UNLIKELY(!ATOMIC_GET(ip->init_done) || !ATOMIC_GET8(ip->actflg)))
    goto clear_outputs;

  opcode_execution_enter(csound, &execution, OPCODE_PERF, ip, NULL);
  /* Output channels retain the global stride used by out(). */
  ip->spin = p->parent_ip->spin;
  ip->spout = (cs_float*) p->saved_spout.auxp;
  memset(ip->spout, 0, csound->nspout*sizeof(cs_float));

  ip->ksmps_offset = p->h.insdshead->ksmps_offset;
  ip->ksmps_no_end = p->h.insdshead->ksmps_no_end;

  /* update release flag */
  ip->relesing = ATOMIC_GET8(p->parent_ip->relesing);   /* IV - Nov 16 2002 */
  /* Run one parent block, splitting it only for a smaller child block. */
  if (nsmps == ip->ksmps) {
    ip->kcounter++;
    CS_PDS = (OPDS *) (ip->nxtp);
#ifdef USE_JIT
    run_jit_subinstr(csound, p, saved_pds, 1, &error);
#endif
    if (CS_PDS != NULL) {
      CS_PDS->insdshead->pds = NULL;
      do {
        if (UNLIKELY(p->ip == NULL || !ATOMIC_GET8(ip->actflg)))
          goto leave_and_clear;
        error = (*CS_PDS->perf)(csound, CS_PDS);
        if (CS_PDS->insdshead->pds != NULL) {
          CS_PDS = CS_PDS->insdshead->pds;
          CS_PDS->insdshead->pds = NULL;
        }
      } while (error == 0 && (CS_PDS = CS_PDS->nxtp));
    }
    if (UNLIKELY(error > 0))
      goto leave_and_clear;
  }
  else {
    int32_t i, n = nsmps * csound->nchnls, start = 0;
    int32_t lksmps = ip->ksmps;
    int32_t incr = csound->nchnls*lksmps;
    int32_t insmps = csound->inchnls * lksmps;
    int32_t offset =  ip->ksmps_offset;
    int32_t early = ip->ksmps_no_end;

    /* we have to deal with sample-accurate code
       whole CS_KSMPS blocks are offset here, the
       remainder is left to each opcode to deal with.
    */
    while (offset >= lksmps) {
      offset -= lksmps;
      start += incr;
      ip->spin += csound->inchnls*lksmps;
      ip->spout += lksmps;
    }
    ip->ksmps_offset = offset;
    n -= early * csound->nchnls;

    for (i=start; i < n; i+=incr, ip->spin+=insmps, ip->spout+=lksmps) {
      ip->ksmps_no_end = i + incr >= n ? early % lksmps : 0;
      ip->kcounter++;
      CS_PDS = (OPDS *) (ip->nxtp);
#ifdef USE_JIT
      i += incr * run_jit_subinstr(csound, p, saved_pds, (n - i) / incr,
                                   &error);
#endif
      if (CS_PDS != NULL) {
        CS_PDS->insdshead->pds = NULL;
        do {
          if (UNLIKELY(p->ip == NULL || !ATOMIC_GET8(ip->actflg)))
            goto leave_and_clear;
          error = (*CS_PDS->perf)(csound, CS_PDS);
          if (CS_PDS->insdshead->pds != NULL) {
            CS_PDS = CS_PDS->insdshead->pds;
            CS_PDS->insdshead->pds = NULL;
          }
        } while (error == 0 && (CS_PDS = CS_PDS->nxtp));
      }
      if (UNLIKELY(error > 0))
        goto leave_and_clear;
      ip->ksmps_offset = 0;
    }
  }
  if (UNLIKELY(p->ip == NULL || !ATOMIC_GET8(ip->actflg)))
    goto leave_and_clear;
  opcode_execution_leave(&execution);
  ip->spout = (cs_float*) p->saved_spout.auxp;
  /* copy outputs */
  for (chan = 0; chan < p->OUTOCOUNT; chan++) {
    for (pbuf = ip->spout + chan*csound->ksmps, frame = 0;
         frame < nsmps; frame++) {
      p->ar[chan][frame] = pbuf[frame];
    }
  }
  goto endin;
 leave_and_clear:
  opcode_execution_leave(&execution);
 clear_outputs:
  for (chan = 0; chan < p->OUTOCOUNT; chan++)
    memset(p->ar[chan], 0, nsmps * sizeof(cs_float));
 endin:
  ip->spout = (cs_float*) p->saved_spout.auxp;
  CS_PDS = saved_pds;
  /* check if instrument was deactivated (e.g. by perferror) */
  if (!p->ip) {                                  /* loop to last opds */
    while (CS_PDS->nxtp) {
      CS_PDS = CS_PDS->nxtp;
    }
  }
  return OK;
}

/* Whether ip is one of the instances the walk has come through. */
static int32_t udo_on_walk(const UDO_WALK *walk, const INSDS *ip)
{
  for (; walk != NULL; walk = walk->up)
    if (walk->ip == ip)
      return 1;
  return 0;
}

/* Whether ip, or the instance it was set up from, or that one's, is on
   the walk: a UDO instance's buffers lead to the instance it was set up
   from, up to an instrument's. */
static int32_t udo_set_up_on_walk(const UDO_WALK *walk, const INSDS *ip)
{
  for (; ip != NULL; ip = ip->opcod_iobufs != NULL ?
         ((const OPCOD_IOBUFS *) ip->opcod_iobufs)->parent_ip : NULL)
    if (udo_on_walk(walk, ip))
      return 1;
  return 0;
}

/* The instance a UDO call or a subinstr call runs, the instance it was
   set up from, and how many of its cycles a call runs, as its perf path
   counts them; NULL when op is neither, or its callee has not been set
   up. */
static INSDS *udo_callee(const OPDS *op, const INSDS **from,
                         int32_t *cycles)
{
  INSDS *child;
  if (op->perf == (SUBR) subinstr) {
    *from = ((const SUBINST *) op)->parent_ip;
    child = ((const SUBINST *) op)->ip;
  }
  else if (op->perf == (SUBR) useropcd_pass_by_copy ||
           op->perf == (SUBR) useropcd_pass_by_ref ||
           op->perf == (SUBR) useropcd_local_ksmps) {
    *from = ((const UOPCODE *) op)->parent_ip;
    child = ((const UOPCODE *) op)->ip;
  }
  else
    return NULL;
  /* a callee whose init has not finished does not count a call, nor a
     subinstrument that has turned itself off */
  if (child == NULL || *from == NULL || !ATOMIC_GET(child->init_done) ||
      (op->perf == (SUBR) subinstr && !ATOMIC_GET8(child->actflg)))
    return NULL;
  /* a local ksmps and a subinstrument run each of their blocks in the
     block of the op that calls them, oversample its factor, undersample
     and the rest once */
  if (op->perf == (SUBR) useropcd_local_ksmps || op->perf == (SUBR) subinstr)
    *cycles = (int32_t) ((op->insdshead->ksmps + child->ksmps - 1) /
                         child->ksmps);
  else if (op->perf == (SUBR) useropcd_pass_by_copy &&
           child->esr > (*from)->esr)
    *cycles = (int32_t) (child->esr / (*from)->esr);
  else
    *cycles = 1;
  return child;
}

/* ip passes the given number of cycles: advance its clock, and the clocks
   of the UDOs and subinstruments its body calls, directly or as opcode
   objects, by the cycles each would have run, without running anything.
   up holds the instances the walk came through, NULL at its start. */
static void udo_pass_cycles(CSOUND *csound, INSDS *ip, int32_t cycles,
                            const UDO_WALK *up)
{
  ip->kcounter += (uint64_t) cycles;
  udo_skip_calls(csound, ip, cycles, up);
}

/* A call op makes, or with object an opcode object op runs, passes the
   given cycles. A call's instance is its own, set up from the body it is
   in. An object passes only if it was set up under the walk and is not on
   it already: one set up elsewhere, such as one running the UDO that
   skipped, keeps the clock of where it was set up, and one on the walk,
   which its own body could run, passes once. */
static void udo_skip_call(CSOUND *csound, const OPDS *op, int32_t object,
                          int32_t cycles,
                          const UDO_WALK *walk)
{
  const INSDS *from;
  int32_t each;
  INSDS *child = op != NULL ? udo_callee(op, &from, &each) : NULL;
  if (child != NULL &&
      (!object ||
       (udo_set_up_on_walk(walk, from) && !udo_on_walk(walk, child))))
    udo_pass_cycles(csound, child, cycles * each, walk);
}

/* The callees' part of udo_pass_cycles: each op of ip's body, and the
   objects it runs. */
static void udo_skip_calls(CSOUND *csound, const INSDS *ip, int32_t cycles,
                           const UDO_WALK *up)
{
  const UDO_WALK walk = { ip, up };
  for (OPDS *op = ip->nxtp; op != NULL; op = op->nxtp) {
    int32_t i, n = opcode_run_count(op);
    udo_skip_call(csound, op, 0, cycles, &walk);
    for (i = 0; i < n; i++) {
      OPDS *dataspace = opcode_run_dataspace_acquire(csound, op, i);
      udo_skip_call(csound, dataspace, 1, cycles, &walk);
      opcode_run_dataspace_release(csound, dataspace);
    }
  }
}
