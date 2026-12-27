/*
  native_udo.c: compile, own and run native UDO code.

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

#include "native_ir.h"

static int32_t native_mode(CSOUND *csound) {
  const int32_t *mode = csoundQueryGlobalVariable(csound, "__native_udo");
  return mode != NULL ? *mode : NATIVE_UDO_OFF;
}

static void free_native(CSOUND *csound, NATIVE_UDO *native) {
  for (int32_t i = 0; i < NATIVE_SHAPES; i++)
    csound->Free(csound, native->shapes[i].bindings);
  native_code_free(native->code, native->codeSize);
  csound->Free(csound, native);
}

void native_udo_compile(CSOUND *csound, INSTRTXT *instr) {
  static const char *names[] = {"sample loop", "one sample", "any block"};
  OPCODINFO *info = instr->opcode_info;
  int32_t mode = native_mode(csound);
  if (mode == NATIVE_UDO_OFF || info == NULL || instr->varPool == NULL)
    return;
  int32_t dump = csoundGetDebug(csound) & DEBUG_OPTIMIZER;
  int32_t oneSample = native_ir_sets_one_sample(instr);
  NATIVE_UDO *native = csound->Calloc(csound, sizeof(NATIVE_UDO));
  size_t starts[NATIVE_SHAPES] = {0}, total = 0;
  uint32_t *all = NULL;
  char reason[sizeof(((NIR *)NULL)->reason)] = "";

  /* The shapes share one piece of memory, which is mapped in whole pages. */
  for (int32_t shape = 0; shape < NATIVE_SHAPES; shape++) {
    size_t count = 0;
    uint32_t *code = NULL;
    NIR ir;
    if (shape == (oneSample ? NATIVE_ANY_BLOCK : NATIVE_SAMPLE_LOOP))
      continue;
    if (native_ir_build(csound, &ir, instr, shape))
      code = native_arm64_emit(csound, &ir, &count);
    if (code != NULL) {
      all = csound->ReAlloc(csound, all, (total + count) * sizeof(uint32_t));
      memcpy(all + total, code, count * sizeof(uint32_t));
      starts[shape] = total;
      total += count;
      native->shapes[shape].loop = shape == NATIVE_SAMPLE_LOOP;
      native->shapes[shape].calls = ir.calls;
      native->shapes[shape].bindings = ir.bindings;
      native->shapes[shape].bindingCount = ir.bindingCount;
      ir.bindings = NULL;
      native->shapes[shape].fn = (NATIVE_UDO_FN)code; /* until it is mapped */
      if (dump) {
        csound->Message(csound, "NATIVE-UDO %s compiled for %s: "
                        "%d instructions, %d opcode calls\n",
                        info->name, names[shape], (int)count, (int)ir.calls);
        native_ir_dump(csound, &ir);
      }
    } else {
      snprintf(reason, sizeof(reason), "%s", ir.reason);
      if (dump)
        csound->Message(csound, "NATIVE-UDO %s not compiled for %s: %s\n",
                        info->name, names[shape], reason);
    }
    csound->Free(csound, code);
    native_ir_free(csound, &ir);
  }
  if (total > 0) {
    if (mode != NATIVE_UDO_NO_MEMORY)
      native->code = native_code_alloc(all, total * sizeof(uint32_t),
                                       &native->codeSize);
    if (native->code == NULL)
      snprintf(reason, sizeof(reason), "executable memory is not available");
  }
  csound->Free(csound, all);
  if (native->code == NULL) {
    if (dump)
      csound->Message(csound, "NATIVE-UDO %s interpreted: %s\n", info->name,
                      reason);
    for (int32_t i = 0; i < NATIVE_SHAPES; i++)
      csound->Free(csound, native->shapes[i].bindings);
    csound->Free(csound, native);
    return;
  }
  for (int32_t i = 0; i < NATIVE_SHAPES; i++)
    if (native->shapes[i].fn != NULL)
      native->shapes[i].fn =
          (NATIVE_UDO_FN)((uint32_t *)native->code + starts[i]);
  native->instr = instr;
  native->poolSize = instr->varPool->poolSize;
  native->next = info->native;
  info->native = native;
}

/* Whether the opcodes' argument pointers are what the code was made for. A
   by-reference call can pass one variable under two names, and code that
   keeps values in registers must not then write to either. */
static int32_t bindings_hold(const NATIVE_CODE *code, const char *lclbas) {
  for (int32_t i = 0; i < code->bindingCount; i++) {
    const NATIVE_BINDING *binding = &code->bindings[i];
    const char *target = *(char *const *)(lclbas + binding->slot);
    if (target == NULL)
      return 0;
    if (binding->offset >= 0) {
      if (target != lclbas + binding->offset)
        return 0;
    } else if (binding->leader != i) {
      if (target != *(char *const *)(lclbas +
                                     code->bindings[binding->leader].slot))
        return 0;
    } else {
      for (int32_t j = 0; j < i; j++) {
        const NATIVE_BINDING *other = &code->bindings[j];
        if (other->offset < 0 && other->leader == j &&
            (binding->written || other->written) &&
            target == *(char *const *)(lclbas + other->slot))
          return 0;
      }
    }
  }
  return 1;
}

const NATIVE_CODE *native_udo_bind(const OPCODINFO *info, const INSDS *ip,
                                   int32_t loop) {
  const NATIVE_UDO *native = info->native;
  /* A note keeps its own template after the UDO is redefined. */
  while (native != NULL && native->instr != ip->instr)
    native = native->next;
  if (native == NULL || ip->nxtp == NULL ||
      native->poolSize != ip->instr->varPool->poolSize)
    return NULL;
  const NATIVE_CODE *code = &native->shapes[
      ip->ksmps == 1 ? NATIVE_ONE_SAMPLE : NATIVE_ANY_BLOCK];
  if (loop && ip->ksmps == 1 && native->shapes[NATIVE_SAMPLE_LOOP].fn != NULL)
    code = &native->shapes[NATIVE_SAMPLE_LOOP];
  return code->fn != NULL && bindings_hold(code, (const char *)ip->lclbas)
             ? code : NULL;
}

void native_udo_free_template(CSOUND *csound, const INSTRTXT *instr) {
  if (instr->opcode_info == NULL)
    return;
  NATIVE_UDO **link = &instr->opcode_info->native;
  while (*link != NULL) {
    NATIVE_UDO *native = *link;
    if (native->instr == instr) {
      *link = native->next;
      free_native(csound, native);
    } else {
      link = &native->next;
    }
  }
}

void native_udo_free_all(CSOUND *csound, OPCODINFO *info) {
  while (info->native != NULL) {
    NATIVE_UDO *next = info->native->next;
    free_native(csound, info->native);
    info->native = next;
  }
}

char *native_udo_c_source(CSOUND *csound, INSTRTXT *instr, int32_t shape) {
  NIR ir;
  char *source = NULL;
  if (instr->opcode_info == NULL)
    return NULL;
  if (native_ir_build(csound, &ir, instr, shape))
    source = native_c_emit(csound, &ir);
  native_ir_free(csound, &ir);
  return source;
}
