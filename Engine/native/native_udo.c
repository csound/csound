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

void native_udo_compile(CSOUND *csound, INSTRTXT *instr) {
  OPCODINFO *info = instr->opcode_info;
  int32_t mode = native_mode(csound);
  if (mode == NATIVE_UDO_OFF || info == NULL || instr->varPool == NULL)
    return;
  int32_t dump = csoundGetDebug(csound) & DEBUG_OPTIMIZER;
  size_t count = 0, mapped = 0;
  uint32_t *code = NULL;
  void *memory = NULL;
  NIR ir;

  if (native_ir_build(csound, &ir, instr))
    code = native_arm64_emit(csound, &ir, &count);
  if (code != NULL) {
    if (mode != NATIVE_UDO_NO_MEMORY)
      memory = native_code_alloc(code, count * sizeof(uint32_t), &mapped);
    if (memory == NULL)
      native_ir_reject(&ir, "executable memory is not available");
  }
  if (memory != NULL) {
    NATIVE_UDO *native = csound->Calloc(csound, sizeof(NATIVE_UDO));
    native->next = info->native;
    native->instr = instr;
    native->poolSize = instr->varPool->poolSize;
    native->calls = ir.calls;
    native->code = memory;
    native->codeSize = mapped;
    native->codeLength = count * sizeof(uint32_t);
    native->fn = (NATIVE_UDO_FN)memory;
    info->native = native;
  }
  if (dump) {
    if (memory != NULL) {
      csound->Message(csound, "NATIVE-UDO %s compiled: %d instructions, "
                      "%d opcode calls\n",
                      info->name, (int)count, (int)ir.calls);
      native_ir_dump(csound, &ir);
    } else {
      csound->Message(csound, "NATIVE-UDO %s interpreted: %s\n", info->name,
                      ir.reason);
    }
  }
  csound->Free(csound, code);
  native_ir_free(csound, &ir);
}

static void free_native(CSOUND *csound, NATIVE_UDO *native) {
  native_code_free(native->code, native->codeSize);
  csound->Free(csound, native);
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

char *native_udo_c_source(CSOUND *csound, INSTRTXT *instr) {
  NIR ir;
  char *source = NULL;
  if (instr->opcode_info != NULL && native_ir_build(csound, &ir, instr)) {
    source = native_c_emit(csound, &ir);
    native_ir_free(csound, &ir);
  } else if (instr->opcode_info != NULL) {
    native_ir_free(csound, &ir);
  }
  return source;
}
