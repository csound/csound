/*
  jit_x64_code.h: what the x86-64 code for one voice and that for several
  share, which is how to put instructions, constants and the prologue in place.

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

#ifndef JIT_X64_CODE_H
#define JIT_X64_CODE_H

#include "jit_backend.h"
#include "jit_x64_encode.h"
#include <stddef.h>
#ifdef _MSC_VER
#include <intrin.h>
#endif

/* Calls preserve rbx, rbp and r12 to r15, and on Windows more below. The first
   four have a fixed use, and the last two only in code that calls opcodes.
   Whatever else such code needs, it reads from the frame. */
enum { FRAME = X64_RBX, LOCALS = X64_RBP, SAMPLE = 12, ARGS = 15,
       INSTANCE = 13, OPCODE = 14, STACK = X64_RSP,
       SCRATCH_X = X64_RAX, SCRATCH_Y = 10, SCRATCH_Z = 11 };
/* In audio loops, the sample's offset and the end, both in bytes. */
enum { INDEX = SCRATCH_Z, LOOP_END = SCRATCH_Y };

enum { FP_REGS = 13 };
/* SCRATCH_C is only for code with JIR_FRACTION, and otherwise the last of
   fp_order, which is the order to hand out registers in. FIRST, SECOND and THIRD
   are the arguments of a function. */
#ifdef _WIN32
/* Windows also preserves xmm6 to xmm15, all 128 bits, so they come last. A
   caller leaves room on the stack for a function to use. The stack pointer has
   to stay where the prologue leaves it, since that is what the unwind data
   describes. */
enum { SCRATCH_A = 3, SCRATCH_B = 4, SCRATCH_D = 5, SCRATCH_C = 15 };
enum { FIRST = X64_RCX, SECOND = X64_RDX, THIRD = 8 };
enum { FIXED_STACK = 1, CALLEE_SPACE = 32, SAVED_FP = 0xFFC0 };
static const uint8_t fp_order[FP_REGS] = {0, 1, 2, 6, 7, 8, 9,
                                          10, 11, 12, 13, 14, 15};
static const uint8_t saved[] = {X64_RBX, X64_RBP, X64_RSI, X64_RDI,
                                12, 13, 14, 15};
#else
enum { SCRATCH_A = 13, SCRATCH_B = 14, SCRATCH_D = 15, SCRATCH_C = 12 };
enum { FIRST = X64_RDI, SECOND = X64_RSI, THIRD = X64_RDX };
enum { FIXED_STACK = 0, CALLEE_SPACE = 0, SAVED_FP = 0 };
static const uint8_t fp_order[FP_REGS] = {0, 1, 2, 3, 4, 5, 6,
                                          7, 8, 9, 10, 11, 12};
static const uint8_t saved[] = {X64_RBX, X64_RBP, 12, 13, 14, 15};
#endif
enum { SAVED = sizeof(saved) };

/* Enough for the prologue: one unit for each general register, and two for the
   stack and for each xmm register */
enum { UNWIND_UNITS = SAVED + 2 + 2 * 10 };

typedef struct {
  size_t end; /* of the instruction, whose last four bytes are a distance */
  int32_t label;
} FIXUP;

typedef struct {
  CSOUND *csound;
  JIR *ir;
  uint8_t *code;
  size_t size, space;
  int32_t instructions;
  size_t *labels;
  FIXUP *fixups;
  size_t fixupCount, fixupSpace;
  uint32_t savedFp; /* registers that the prologue saves, one bit each */
  int32_t room; /* on the stack for the code to use, a multiple of 16 */
  /* With FIXED_STACK, what the prologue does, last thing first */
  uint16_t unwind[UNWIND_UNITS];
  int32_t unwindStart;
  size_t prologue; /* its size */
} CODE;

/* 16 bytes that clear the sign of two doubles */
static inline int32_t sign_label(const JIR *ir) {
  return jit_rare_label(ir, ir->codeCount);
}
static inline int32_t label_count(const JIR *ir) { return sign_label(ir) + 1; }

static inline void put_bytes(CODE *out, const void *bytes, size_t size) {
  while (out->size + size > out->space) {
    out->space = out->space ? out->space * 2 : 1024;
    out->code = out->csound->ReAlloc(out->csound, out->code, out->space);
  }
  memcpy(out->code + out->size, bytes, size);
  out->size += size;
}

static inline void put(CODE *out, X64_INSTR in) {
  put_bytes(out, in.bytes, in.size);
  out->instructions++;
}

/* An instruction whose distance is filled in once the label is known. */
static inline void put_to(CODE *out, X64_INSTR in, int32_t label) {
  put(out, in);
  if (out->fixupCount == out->fixupSpace) {
    out->fixupSpace = out->fixupSpace ? out->fixupSpace * 2 : 64;
    out->fixups = out->csound->ReAlloc(out->csound, out->fixups,
                                       out->fixupSpace * sizeof(FIXUP));
  }
  out->fixups[out->fixupCount++] = (FIXUP){out->size, label};
}

static inline void set_distance(CODE *out, size_t end, size_t to) {
  int64_t distance = (int64_t)to - (int64_t)end;
  int32_t bytes = (int32_t)distance;
  if (distance != bytes)
    jit_ir_reject(out->ir, "the code is too long");
  memcpy(out->code + end - sizeof(bytes), &bytes, sizeof(bytes));
}

/* A branch back to a place that is already known. */
static inline void put_back(CODE *out, X64_INSTR branch, size_t to) {
  put(out, branch);
  set_distance(out, out->size, to);
}

/* A forward branch whose distance end_skip fills in. */
static inline size_t put_skip(CODE *out, X64_INSTR branch) {
  put(out, branch);
  return out->size;
}
static inline void end_skip(CODE *out, size_t from) {
  set_distance(out, from, out->size);
}

static inline X64_MEM in_frame(size_t offset) {
  return x64_at(FRAME, (int32_t)offset);
}

/* A field where base points */
static inline X64_MEM field(int32_t base, size_t offset) {
  return x64_at(base, (int32_t)offset);
}

static inline void put_number(CODE *out, int32_t reg, uint64_t number) {
  put(out, x64_mov_number(reg, number));
}

static inline void put_zero(CODE *out, int32_t fp) {
  put(out, x64_bits(X64_XOR, fp, fp));
}

static inline void put_move(CODE *out, int32_t d, int32_t s) {
  if (d != s)
    put(out, x64_bits(X64_MOVA, d, s));
}

/* d = a op b, for one double or two */
static inline void put_binary(CODE *out, JIR_OP op, int32_t two, int32_t d,
                              int32_t a, int32_t b) {
  X64_MATHS maths = op == JIR_ADD ? X64_ADD : op == JIR_SUB ? X64_SUB
                    : op == JIR_MUL ? X64_MUL : X64_DIV;
  int32_t to = d;
  if (d == b && d != a) {
    if (op == JIR_ADD || op == JIR_MUL) { /* these can swap */
      b = a;
      a = d;
    } else {
      to = SCRATCH_D;
    }
  }
  put_move(out, to, a);
  put(out, two ? x64_pd(maths, to, b) : x64_sd(maths, to, b));
  put_move(out, d, to);
}

static inline int32_t has_sse41(void) {
#ifdef _MSC_VER
  int info[4];
  __cpuid(info, 1);
  return info[2] >> 19 & 1;
#else
  return __builtin_cpu_supports("sse4.1");
#endif
}

static inline void put_round(CODE *out, int32_t two, int32_t d, int32_t a,
                      X64_ROUND how) {
  if (!has_sse41())
    jit_ir_reject(out->ir, "rounding needs a processor with SSE4.1");
  if (!two && d != a) /* it leaves the high half, so would wait for d */
    put_move(out, d, a);
  put(out, two ? x64_round_pd(d, a, how) : x64_round_sd(d, d, how));
}

/* An op from ABS to FRACTION, for one double or two */
static inline void put_unary(CODE *out, JIR_OP op, int32_t two, int32_t d,
                      int32_t a) {
  switch (op) {
  case JIR_ABS:
    put_move(out, d, a);
    put_to(out, x64_bits_mem(X64_AND, d, x64_at(X64_NONE, 0)),
           sign_label(out->ir));
    break;
  case JIR_SQRT:
    put_move(out, d, a);
    put(out, two ? x64_pd(X64_SQRT, d, d) : x64_sd(X64_SQRT, d, d));
    break;
  case JIR_FLOOR: put_round(out, two, d, a, X64_DOWN); break;
  case JIR_CEIL: put_round(out, two, d, a, X64_UP); break;
  case JIR_ROUND: put_round(out, two, d, a, X64_CURRENT); break;
  case JIR_TRUNC: put_round(out, two, d, a, X64_TO_ZERO); break;
  default: { /* JIR_FRACTION, for two in any case */
    const int32_t t = SCRATCH_B, whole = SCRATCH_D, rest = SCRATCH_C;
    put_round(out, two, whole, a, X64_TO_ZERO);
    put_move(out, t, a);
    put(out, x64_pd(X64_SUB, t, whole));
    put_move(out, rest, whole);
    put(out, x64_equal_pd(rest, a));
    put(out, x64_bits(X64_ANDN, rest, t)); /* infinity leaves 0, not NaN */
    /* Add the sign of a, or all of a if there is no more to it, as arithmetic
       can lose denormals. */
    put_zero(out, t);
    put(out, x64_equal_pd(whole, t));
    put_to(out, x64_bits_mem(X64_ANDN, whole, x64_at(X64_NONE, 0)),
           sign_label(out->ir));
    put(out, x64_bits(X64_ANDN, whole, a));
    put(out, x64_bits(X64_OR, rest, whole));
    put_move(out, d, rest);
  }
  }
}

/* Note for the unwind data what the prologue has just done. */
static inline void add_unwind(CODE *out, int32_t op, int32_t info,
                              int32_t extra) {
  if (!FIXED_STACK)
    return;
  if (extra >= 0)
    out->unwind[--out->unwindStart] = (uint16_t)extra;
  out->unwind[--out->unwindStart] =
      (uint16_t)(out->size | (size_t)(op | info << 4) << 8);
  out->prologue = out->size;
}

static inline void put_saves(CODE *out, int32_t restore) {
  enum { PUSH, ALLOC_LARGE, ALLOC_SMALL, SAVE_XMM = 8 }; /* unwind codes */
  int32_t stack = out->room, at = out->room;
  for (int32_t r = 0; r < 16; r++)
    stack += (int32_t)(out->savedFp >> r & 1) * 16;
  /* with the return address and an even number of others, a multiple of 16 */
  stack += 8;
  if (!restore) {
    out->unwindStart = UNWIND_UNITS;
    for (int32_t i = 0; i < SAVED; i++) {
      put(out, x64_push(saved[i]));
      add_unwind(out, PUSH, saved[i], -1);
    }
    /* Windows maps the stack page by page, as they are touched in turn */
    for (int32_t page = 4096; FIXED_STACK && page <= stack; page += 4096)
      put(out, x64_load(0, SCRATCH_X, x64_at(STACK, -page)));
    put(out, x64_alu_number(X64_SUB_R, 1, STACK, NULL, stack));
    if (stack <= 128)
      add_unwind(out, ALLOC_SMALL, stack / 8 - 1, -1);
    else
      add_unwind(out, ALLOC_LARGE, 0, stack / 8);
  }
  for (int32_t r = 0; r < 16; r++)
    if (out->savedFp >> r & 1) {
      put(out, restore ? x64_load_pd(r, x64_at(STACK, at))
                       : x64_store_pd(x64_at(STACK, at), r));
      if (!restore)
        add_unwind(out, SAVE_XMM, r, at / 16);
      at += 16;
    }
  if (restore) {
    put(out, x64_alu_number(X64_ADD_R, 1, STACK, NULL, stack));
    for (int32_t i = 0; i < SAVED; i++)
      put(out, x64_pop(saved[SAVED - 1 - i]));
  }
}

/* Call a C function. */
static inline void put_function(CODE *out, uintptr_t function) {
  put_number(out, SCRATCH_X, function);
  put(out, x64_call(SCRATCH_X));
}

/* Fill up with int3 to a multiple of 16. */
static inline void put_padding(CODE *out) {
  static const uint8_t stop = 0xCC;
  while (out->size % 16 != 0)
    put_bytes(out, &stop, 1);
}

/* With this many copies of each number */
static inline void put_constants(CODE *out, int32_t copies) {
  static const uint64_t unsigned_bits[2] = {INT64_MAX, INT64_MAX};
  const JIR *ir = out->ir;
  put_padding(out);
  out->labels[sign_label(ir)] = out->size;
  for (int32_t i = 0; i < ir->codeCount; i++)
    if (ir->code[i].op == JIR_ABS || ir->code[i].op == JIR_FRACTION) {
      put_bytes(out, unsigned_bits, sizeof(unsigned_bits));
      break;
    }
  for (int32_t i = 0; i < ir->valueCount; i++) {
    if (ir->values[i].kind != JIR_CONSTANT || ir->values[i].first < 0)
      continue;
    out->labels[jit_constant_label(ir, i)] = out->size;
    for (int32_t j = 0; j < copies; j++)
      put_bytes(out, &ir->values[i].number, sizeof(cs_float));
  }
  put_padding(out); /* for the next function */
}

/* Add the function's UNWIND_INFO after its constants. The rare cases after the
   return use the stack like the rest, so one entry is enough. */
static inline void put_unwind(CODE *out, size_t end, JIT_BYTES *code) {
  const int32_t count = UNWIND_UNITS - out->unwindStart;
  const uint8_t header[4] = {1, (uint8_t)out->prologue, (uint8_t)count, 0};
  JIT_FUNCTION_ENTRY *entry = out->csound->Malloc(out->csound, sizeof(*entry));
  *entry = (JIT_FUNCTION_ENTRY){0, (uint32_t)end, (uint32_t)out->size};
  put_bytes(out, header, sizeof(header));
  put_bytes(out, out->unwind + out->unwindStart,
            (size_t)count * sizeof(out->unwind[0]));
  put_padding(out); /* the number of units it is read with is even */
  code->functions = entry;
  code->functionCount = 1;
}

/* Fill in the distances, and hand over the code, or free it if there was a
   problem. Its instructions end at end. */
static inline int32_t finish_code(CODE *out, size_t end, JIT_BYTES *code) {
  *code = (JIT_BYTES){0};
  if (out->ir->reason[0] == '\0') {
    for (size_t i = 0; i < out->fixupCount; i++)
      set_distance(out, out->fixups[i].end,
                   out->labels[out->fixups[i].label]);
    if (FIXED_STACK)
      put_unwind(out, end, code);
  }
  out->csound->Free(out->csound, out->labels);
  out->csound->Free(out->csound, out->fixups);
  if (out->ir->reason[0] != '\0') {
    out->csound->Free(out->csound, out->code);
    out->csound->Free(out->csound, code->functions);
    return 0;
  }
  code->bytes = out->code;
  code->size = out->size;
  code->instructions = out->instructions;
  return 1;
}

#endif
