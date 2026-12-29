/*
  jit_arm64_code.h: a buffer of arm64 code with labels, for the backends.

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

#ifndef JIT_ARM64_CODE_H
#define JIT_ARM64_CODE_H

#include "jit_backend.h"
#include "jit_arm64_encode.h"
#include <stddef.h>

/* Whether every function has a frame with the caller's x29 and x30. Windows
   needs that to undo the calls when an error jumps out of one: x29 then tells
   where the frame is, wherever the stack pointer has gone. */
#ifdef _WIN32
enum { FRAMED = 1 };
#else
enum { FRAMED = 0 };
#endif

typedef struct {
  size_t at;
  int32_t label;
} FIXUP;

typedef struct {
  CSOUND *csound;
  JIR *ir;
  uint32_t *code;
  size_t count, space;
  int32_t shift; /* what to subtract from FRAME to SPIN_STEP */
  size_t *labels;
  FIXUP *fixups;
  size_t fixupCount, fixupSpace;
  int32_t savedX, savedFp; /* what put_saves saved */
  size_t epilogue;
} CODE;

static inline void put(CODE *out, uint32_t instruction) {
  if (out->count == out->space) {
    out->space = out->space ? out->space * 2 : 256;
    out->code = out->csound->ReAlloc(out->csound, out->code,
                                     out->space * sizeof(uint32_t));
  }
  out->code[out->count++] = instruction;
}

/* Whether a conditional branch can span this many instructions. That is the
   shortest range of all that the backends use. */
static inline int32_t in_reach(CODE *out, int64_t distance) {
  if (distance < 1 << 18 && distance >= -(1 << 18))
    return 1;
  jit_ir_reject(out->ir, "the code is too long");
  return 0;
}

/* A conditional branch back to a place that is already known. */
static inline void put_back(CODE *out, int32_t cond, size_t to) {
  int64_t distance = (int64_t)to - (int64_t)out->count;
  if (in_reach(out, distance))
    put(out, A64_B_COND(cond, distance));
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

/* A forward branch whose distance end_skip fills in. */
static inline size_t put_skip(CODE *out, uint32_t branch) {
  put(out, branch);
  return out->count - 1;
}
static inline void end_skip(CODE *out, size_t from) {
  if (in_reach(out, (int64_t)(out->count - from)))
    out->code[from] |= A64_IMM19(out->count - from);
}

/* An op from ABS to FRACTION on one double, or on two. */
static inline void put_unary(CODE *out, JIR_OP op, int32_t two, int32_t d,
                             int32_t a) {
  enum { MASK = 31, REST = 30 }; /* scratch in all code */
  switch (op) {
  case JIR_ABS: put(out, two ? A64_FABS_2D(d, a) : A64_FABS(d, a)); break;
  case JIR_SQRT: put(out, two ? A64_FSQRT_2D(d, a) : A64_FSQRT(d, a)); break;
  case JIR_FLOOR: put(out, two ? A64_FRINTM_2D(d, a) : A64_FRINTM(d, a)); break;
  case JIR_CEIL: put(out, two ? A64_FRINTP_2D(d, a) : A64_FRINTP(d, a)); break;
  case JIR_ROUND: put(out, two ? A64_FRINTI_2D(d, a) : A64_FRINTI(d, a)); break;
  case JIR_TRUNC: put(out, two ? A64_FRINTZ_2D(d, a) : A64_FRINTZ(d, a)); break;
  default: /* JIR_FRACTION, where a single double can leave its high half */
    put(out, A64_FRINTZ_2D(MASK, a));
    put(out, A64_FSUB_2D(REST, a, MASK));
    put(out, A64_FCMEQ_2D(MASK, MASK, a));
    put(out, A64_BIC_V(REST, REST, MASK)); /* infinity leaves 0, not NaN */
    put(out, A64_FRINTZ_2D(MASK, a)); /* arithmetic can lose denormals, so */
    put(out, A64_FCMEQ_ZERO_2D(MASK, MASK)); /* use a if there is no more */
    put(out, A64_BIT_V(REST, a, MASK));
    put(out, A64_ZERO_2D(MASK));
    put(out, A64_FNEG_2D(MASK, MASK)); /* the sign bits */
    put(out, A64_BIT_V(REST, a, MASK));
    put(out, A64_ORR_V(d, REST, REST));
  }
}

/* Registers by number, one bit each. */
typedef struct {
  uint32_t x, v;
} REGISTERS;

/* The stack that saving them takes. If wide, vectors are saved whole. */
static inline int32_t registers_size(REGISTERS set, int32_t wide) {
  int32_t size = 0;
  for (int32_t r = 0; r < 32; r++)
    size += (set.x >> r & 1) * 8 + (set.v >> r & 1) * (wide ? 16 : 8);
  return (size + 15) & ~15;
}

/* Save or restore a set of registers at an offset, in pairs as far as those reach.
   Returns the offset after them. */
static inline int32_t put_each(CODE *out, uint32_t set, int32_t vectors,
                               int32_t wide, int32_t at, int32_t restore) {
  enum { STACK_POINTER = 31 };
  const int32_t size = wide ? 16 : 8, reach = 63 * size;
  for (int32_t r = 0; r < 32; r++) {
    int32_t next = r + 1;
    if (!(set >> r & 1))
      continue;
    while (next < 32 && !(set >> next & 1)) next++;
    if (next < 32 && at <= reach) {
      if (wide)
        put(out, restore ? A64_LDP_Q(r, next, STACK_POINTER, at)
                         : A64_STP_Q(r, next, STACK_POINTER, at));
      else if (vectors)
        put(out, restore ? A64_LDP_D(r, next, STACK_POINTER, at)
                         : A64_STP_D(r, next, STACK_POINTER, at));
      else
        put(out, restore ? A64_LDP_X(r, next, STACK_POINTER, at)
                         : A64_STP_X(r, next, STACK_POINTER, at));
      at += 2 * size;
      r = next;
      continue;
    }
    if (wide)
      put(out, restore ? A64_LDR_Q(r, STACK_POINTER, at)
                       : A64_STR_Q(r, STACK_POINTER, at));
    else if (vectors)
      put(out, restore ? A64_LDR_D(r, STACK_POINTER, at)
                       : A64_STR_D(r, STACK_POINTER, at));
    else
      put(out, restore ? A64_LDR_X(r, STACK_POINTER, at)
                       : A64_STR_X(r, STACK_POINTER, at));
    at += size;
  }
  return at;
}

/* Save registers above room bytes of new stack, or restore them, which leaves
   the stack for the caller to free. */
static inline void put_registers(CODE *out, REGISTERS set, int32_t wide,
                                 int32_t room, int32_t restore) {
  enum { STACK_POINTER = 31 };
  int32_t size = room + registers_size(set, wide);
  if (!restore && size > 0)
    put(out, A64_SUB_IMM(STACK_POINTER, STACK_POINTER, size));
  /* vectors first, as these need alignment */
  int32_t at = put_each(out, set.v, 1, wide, room, restore);
  put_each(out, set.x, 0, 0, at, restore);
}

enum { SAVED_X_COUNT = 10, SAVED_FP_COUNT = 8 };

/* On entry, make a stack frame and save what calls preserve: x19 to x28 if x,
   along with x29 and x30, and d8 to d15 if fp. On the way out, restore that.
   put_unwind describes these instructions one by one. */
static inline void put_saves(CODE *out, int32_t x, int32_t fp,
                             int32_t restore) {
  enum { FIRST_X = 19, FIRST_FP = 8, FRAME_POINTER = 29, LINK_REGISTER = 30,
         STACK_POINTER = 31 };
  const int32_t link = x || FRAMED;
  const int32_t above = (link ? 16 : 0) + (x ? SAVED_X_COUNT * 8 : 0);
  const int32_t size = above + (fp ? SAVED_FP_COUNT * 8 : 0);
  if (size == 0)
    return;
  if (!restore) {
    out->savedX = x;
    out->savedFp = fp;
    put(out, A64_SUB_IMM(STACK_POINTER, STACK_POINTER, size));
    if (link)
      put(out, A64_STP_X(FRAME_POINTER, LINK_REGISTER, STACK_POINTER, 0));
    for (int32_t r = 0; x && r < SAVED_X_COUNT; r += 2)
      put(out, A64_STP_X(FIRST_X + r, FIRST_X + r + 1, STACK_POINTER,
                         16 + r * 8));
    for (int32_t r = 0; fp && r < SAVED_FP_COUNT; r += 2)
      put(out, A64_STP_D(FIRST_FP + r, FIRST_FP + r + 1, STACK_POINTER,
                         above + r * 8));
    if (link)
      put(out, A64_ADD_IMM(FRAME_POINTER, STACK_POINTER, 0));
    return;
  }
  out->epilogue = out->count;
  for (int32_t r = SAVED_FP_COUNT - 2; fp && r >= 0; r -= 2)
    put(out, A64_LDP_D(FIRST_FP + r, FIRST_FP + r + 1, STACK_POINTER,
                       above + r * 8));
  for (int32_t r = SAVED_X_COUNT - 2; x && r >= 0; r -= 2)
    put(out, A64_LDP_X(FIRST_X + r, FIRST_X + r + 1, STACK_POINTER,
                       16 + r * 8));
  if (link)
    put(out, A64_LDP_X(FRAME_POINTER, LINK_REGISTER, STACK_POINTER, 0));
  put(out, A64_ADD_IMM(STACK_POINTER, STACK_POINTER, size));
}

static inline void put_pointer(CODE *out, int32_t reg, uintptr_t pointer) {
  put(out, A64_MOVZ(reg, pointer & 0xFFFF, 0));
  for (int32_t shift = 16; shift < 64; shift += 16)
    if (pointer >> shift & 0xFFFF)
      put(out, A64_MOVK(reg, pointer >> shift & 0xFFFF, shift));
}

/* Call a C function. */
static inline void put_function(CODE *out, uintptr_t function) {
  enum { TARGET = 16 };
  put_pointer(out, TARGET, function);
  put(out, A64_BLR(TARGET));
}

/* Warn about a zero divisor in x16 voices. frame is the register with the
   JIT_FRAME. */
static inline void put_warning(CODE *out, REGISTERS live, int32_t wide,
                               int32_t frame) {
  int32_t size = registers_size(live, wide);
  put_registers(out, live, wide, 0, 0);
  if (frame != 0)
    put(out, A64_MOV_X(0, frame));
  put(out, A64_MOV_X(1, 16));
  put(out, A64_LDR_X(0, 0, offsetof(JIT_FRAME, csound)));
  put_function(out, (uintptr_t)jit_warn_zero_divisor);
  put_registers(out, live, wide, 0, 1);
  if (size > 0)
    put(out, A64_ADD_IMM(31, 31, size));
}

/* Add the function's .xdata record after its constants. It has a code for each
   instruction of put_saves, from the last of the prologue to its first. After
   the first code, they are those of the epilogue too, in its order. */
static inline void put_unwind(CODE *out, size_t end, JIT_BYTES *code) {
  enum { ALLOC_S = 0, SAVE_FPLR = 0x40, SAVE_REGP = 0xC8, SAVE_FREGP = 0xD8,
         SET_FP = 0xE1, NOP = 0xE3, END = 0xE4, WORDS = 6 };
  uint8_t codes[WORDS * 4];
  uint32_t words[WORDS];
  int32_t count = 0;
  const int32_t above = 16 + (out->savedX ? SAVED_X_COUNT * 8 : 0);
  const int32_t size = above + (out->savedFp ? SAVED_FP_COUNT * 8 : 0);
  JIT_FUNCTION_ENTRY *entry = out->csound->Malloc(out->csound, sizeof(*entry));
  *entry = (JIT_FUNCTION_ENTRY){0, (uint32_t)(end * 4),
                                (uint32_t)(out->count * 4)};
  codes[count++] = SET_FP;
  for (int32_t r = SAVED_FP_COUNT - 2; out->savedFp && r >= 0; r -= 2) {
    codes[count++] = (uint8_t)(SAVE_FREGP | r >> 2);
    codes[count++] = (uint8_t)((r & 3) << 6 | (above / 8 + r));
  }
  for (int32_t r = SAVED_X_COUNT - 2; out->savedX && r >= 0; r -= 2) {
    codes[count++] = (uint8_t)(SAVE_REGP | r >> 2);
    codes[count++] = (uint8_t)((r & 3) << 6 | (2 + r));
  }
  codes[count++] = SAVE_FPLR;
  codes[count++] = (uint8_t)(ALLOC_S | size / 16);
  codes[count++] = END;
  while (count % 4 != 0)
    codes[count++] = NOP;
  memcpy(words, codes, (size_t)count);
  /* the length, one epilogue, and how many words of codes there are */
  put(out, (uint32_t)end | 1u << 22 | (uint32_t)(count / 4) << 27);
  put(out, (uint32_t)out->epilogue | 1u << 22); /* from the second code on */
  for (int32_t i = 0; i < count / 4; i++)
    put(out, words[i]);
  if (out->count & 1)
    put(out, 0);
  code->functions = entry;
  code->functionCount = 1;
}

/* Fill in the distances and free all but the code, whose instructions end at
   end. Returns 0, without code, if there is a reason not to use it. */
static inline int32_t finish_code(CODE *out, size_t end, JIT_BYTES *code) {
  CSOUND *csound = out->csound;
  if (FRAMED && end >= 1 << 18) /* the longest that put_unwind can tell */
    jit_ir_reject(out->ir, "the code is too long");
  for (size_t i = 0; i < out->fixupCount; i++) {
    uint32_t *branch = &out->code[out->fixups[i].at];
    int64_t distance = (int64_t)out->labels[out->fixups[i].label] -
                       (int64_t)out->fixups[i].at;
    if (!in_reach(out, distance))
      break;
    *branch |= *branch == A64_B(0) ? A64_B(distance) : A64_IMM19(distance);
  }
  csound->Free(csound, out->labels);
  csound->Free(csound, out->fixups);
  if (out->ir->reason[0] != '\0') {
    csound->Free(csound, out->code);
    return 0;
  }
  *code = (JIT_BYTES){.instructions = (int32_t)out->count};
  if (FRAMED)
    put_unwind(out, end, code);
  code->bytes = (uint8_t *)out->code;
  code->size = out->count * sizeof(uint32_t);
  return 1;
}

#endif
