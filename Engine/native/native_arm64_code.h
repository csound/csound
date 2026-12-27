/*
  native_arm64_code.h: a buffer of arm64 code with labels, for the backends.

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

#ifndef NATIVE_ARM64_CODE_H
#define NATIVE_ARM64_CODE_H

#include "native_ir.h"
#include "native_arm64_encode.h"

typedef struct {
  size_t at;
  int32_t label;
} FIXUP;

typedef struct {
  CSOUND *csound;
  NIR *ir;
  uint32_t *code;
  size_t count, space;
  int32_t shift; /* what to subtract from FRAME to SPIN_STEP */
  size_t *labels;
  FIXUP *fixups;
  size_t fixupCount, fixupSpace;
} CODE;

static inline void put(CODE *out, uint32_t instruction) {
  if (out->count == out->space) {
    out->space = out->space ? out->space * 2 : 256;
    out->code = out->csound->ReAlloc(out->csound, out->code,
                                     out->space * sizeof(uint32_t));
  }
  out->code[out->count++] = instruction;
}

/* An instruction whose distance is filled in once the label is known. */
static inline void put_to(CODE *out, uint32_t instruction, int32_t label) {
  if (out->fixupCount == out->fixupSpace) {
    out->fixupSpace = out->fixupSpace ? out->fixupSpace * 2 : 64;
    out->fixups = out->csound->ReAlloc(out->csound, out->fixups,
                                       out->fixupSpace * sizeof(FIXUP));
  }
  out->fixups[out->fixupCount++] = (FIXUP){out->count, label};
  put(out, instruction);
}

static inline void put_number(CODE *out, int32_t reg, uint32_t number) {
  put(out, A64_MOVZ(reg, number & 0xFFFF, 0));
  if (number >> 16)
    put(out, A64_MOVK(reg, number >> 16, 16));
}

/* Fill in the distances. Returns the code, or NULL if there is a reason not to
   use it, and frees the rest. */
static inline uint32_t *finish_code(CODE *out, size_t *count) {
  CSOUND *csound = out->csound;
  for (size_t i = 0; i < out->fixupCount; i++) {
    uint32_t *branch = &out->code[out->fixups[i].at];
    int64_t distance = (int64_t)out->labels[out->fixups[i].label] -
                       (int64_t)out->fixups[i].at;
    if (distance >= 1 << 18 || distance < -(1 << 18)) { /* the shortest range */
      native_ir_reject(out->ir, "the code is too long");
      break;
    }
    *branch |= *branch == A64_B(0) ? A64_B(distance) : A64_IMM19(distance);
  }
  csound->Free(csound, out->labels);
  csound->Free(csound, out->fixups);
  if (out->ir->reason[0] != '\0') {
    csound->Free(csound, out->code);
    return NULL;
  }
  *count = out->count;
  return out->code;
}

#endif
