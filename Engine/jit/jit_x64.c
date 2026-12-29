/*
  jit_x64.c: x86-64 code for the JIT IR, with the calling convention of Linux or
  of Windows.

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

/* Registers in the order they are handed out. */
enum { FP_REGS = 13, GENERAL_REGS = 8, GENERAL_REGS_WITH_CALLS = 6 };
static const uint8_t general_order[GENERAL_REGS] = {
    X64_RCX, X64_RDX, X64_RSI, X64_RDI, 8, 9, INSTANCE, OPCODE};

/* SCRATCH_C is only for code with JIR_FRACTION, and otherwise the last of
   fp_order. FIRST, SECOND and THIRD are the arguments of a function. */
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
  /* With FIXED_STACK, what the prologue does, last thing first */
  uint16_t unwind[UNWIND_UNITS];
  int32_t unwindStart;
  size_t prologue; /* its size */
} CODE;

/* 16 bytes that clear the sign of two doubles */
static int32_t sign_label(const JIR *ir) {
  return jit_rare_label(ir, ir->codeCount);
}
static int32_t label_count(const JIR *ir) { return sign_label(ir) + 1; }

static void put_bytes(CODE *out, const void *bytes, size_t size) {
  if (out->size + size > out->space) {
    out->space = out->space ? out->space * 2 : 1024;
    out->code = out->csound->ReAlloc(out->csound, out->code, out->space);
  }
  memcpy(out->code + out->size, bytes, size);
  out->size += size;
}

static void put(CODE *out, X64_INSTR in) {
  put_bytes(out, in.bytes, in.size);
  out->instructions++;
}

/* An instruction whose distance is filled in once the label is known. */
static void put_to(CODE *out, X64_INSTR in, int32_t label) {
  put(out, in);
  if (out->fixupCount == out->fixupSpace) {
    out->fixupSpace = out->fixupSpace ? out->fixupSpace * 2 : 64;
    out->fixups = out->csound->ReAlloc(out->csound, out->fixups,
                                       out->fixupSpace * sizeof(FIXUP));
  }
  out->fixups[out->fixupCount++] = (FIXUP){out->size, label};
}

static void set_distance(CODE *out, size_t end, size_t to) {
  int64_t distance = (int64_t)to - (int64_t)end;
  int32_t bytes = (int32_t)distance;
  if (distance != bytes)
    jit_ir_reject(out->ir, "the code is too long");
  memcpy(out->code + end - sizeof(bytes), &bytes, sizeof(bytes));
}

/* A branch back to a place that is already known. */
static void put_back(CODE *out, X64_INSTR branch, size_t to) {
  put(out, branch);
  set_distance(out, out->size, to);
}

/* A forward branch whose distance end_skip fills in. */
static size_t put_skip(CODE *out, X64_INSTR branch) {
  put(out, branch);
  return out->size;
}
static void end_skip(CODE *out, size_t from) {
  set_distance(out, from, out->size);
}

static X64_MEM in_frame(size_t offset) {
  return x64_at(FRAME, (int32_t)offset);
}

/* A field where base points */
static X64_MEM field(int32_t base, size_t offset) {
  return x64_at(base, (int32_t)offset);
}

static void put_number(CODE *out, int32_t reg, uint64_t number) {
  put(out, x64_mov_number(reg, number));
}

static void put_zero(CODE *out, int32_t fp) {
  put(out, x64_bits(X64_XOR, fp, fp));
}

static void put_move(CODE *out, int32_t d, int32_t s) {
  if (d != s)
    put(out, x64_bits(X64_MOVA, d, s));
}

/* Compare with a number that sign extends from 32 bits. */
static void put_compare_field(CODE *out, int32_t wide, X64_MEM mem,
                              int32_t number) {
  put(out, x64_alu_number(X64_CMP_R, wide, 0, &mem, number));
}

/* Load one of the frame's bases. */
static void put_base(CODE *out, int32_t reg, int32_t number) {
  put(out, x64_load(1, reg, in_frame(offsetof(JIT_FRAME, bases) +
                                     (size_t)number * 8)));
}

/* Load the pointer that is offset bytes from lclbas, or from another base. */
static void put_slot(CODE *out, int32_t reg, int32_t number, int32_t offset) {
  if (number > 0)
    put_base(out, reg, number);
  put(out, x64_load(1, reg, x64_at(number > 0 ? reg : LOCALS, offset)));
}

/* The address of a value's memory. */
static void put_address(CODE *out, int32_t reg, const JIR_VALUE *value) {
  if (value->base > 0) {
    put_base(out, reg, value->base);
    if (value->offset != 0)
      put(out, x64_alu_number(X64_ADD_R, 1, reg, NULL, value->offset));
  } else if (value->slot >= 0)
    put_slot(out, reg, 0, value->slot);
  else
    put(out, x64_lea(reg, x64_at(LOCALS, value->offset)));
}

/* Load or store a value's memory through register t. Uses SCRATCH_X for the
   address, or SCRATCH_Y to store SCRATCH_X. */
static void put_local(CODE *out, const JIR_VALUE *value, int32_t t,
                      int32_t store) {
  X64_MEM mem = x64_at(LOCALS, value->offset);
  int32_t address = !value->isBool ? SCRATCH_X
                    : !store ? t
                    : t == SCRATCH_X ? SCRATCH_Y : SCRATCH_X;
  if (value->base > 0) {
    put_base(out, address, value->base);
    mem = x64_at(address, value->offset);
  } else if (value->slot >= 0) {
    put_slot(out, address, 0, value->slot);
    mem = x64_at(address, 0);
  }
  if (value->isBool)
    put(out, store ? x64_store(0, mem, t) : x64_load(0, t, mem));
  else
    put(out, store ? x64_store_sd(mem, t) : x64_load_sd(t, mem));
}

static void put_load(CODE *out, int32_t index, int32_t t) {
  const JIR_VALUE *value = &out->ir->values[index];
  if (value->kind == JIR_CONSTANT)
    put_to(out, x64_load_sd(t, x64_at(X64_NONE, 0)),
           jit_constant_label(out->ir, index));
  else
    put_local(out, value, t, 0);
}

/* The register that holds an operand, which is the scratch one if the value
   has none of its own. */
static int32_t operand(CODE *out, int32_t index, int32_t fp, int32_t general) {
  if (index < 0)
    return 0;
  const JIR_VALUE *value = &out->ir->values[index];
  if (value->reg >= 0)
    return value->reg;
  int32_t t = value->isBool ? general : fp;
  put_load(out, index, t);
  return t;
}

/* The register that holds a caller's audio pointer. */
static int32_t audio(CODE *out, int32_t pointer, int32_t index) {
  if (pointer >= 0)
    return pointer;
  put(out, x64_load(1, SCRATCH_X, x64_at(ARGS, index * 8)));
  return SCRATCH_X;
}

/* d = a op b, for one double or two */
static void put_binary(CODE *out, JIR_OP op, int32_t two, int32_t d, int32_t a,
                       int32_t b) {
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

static int32_t has_sse41(void) {
#ifdef _MSC_VER
  int info[4];
  __cpuid(info, 1);
  return info[2] >> 19 & 1;
#else
  return __builtin_cpu_supports("sse4.1");
#endif
}

static void put_round(CODE *out, int32_t two, int32_t d, int32_t a,
                      X64_ROUND how) {
  if (!has_sse41())
    jit_ir_reject(out->ir, "rounding needs a processor with SSE4.1");
  if (!two && d != a) /* it leaves the high half, so would wait for d */
    put_move(out, d, a);
  put(out, two ? x64_round_pd(d, a, how) : x64_round_sd(d, d, how));
}

/* An op from ABS to FRACTION, for one double or two */
static void put_unary(CODE *out, JIR_OP op, int32_t two, int32_t d,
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

/* Set the flags to compare a with b. Returns the condition under which it
   holds, or X64_E or X64_NE, where P stands for NaN, which is never equal. */
static int32_t put_compare(CODE *out, JIR_OP op, int32_t a, int32_t b) {
  int32_t swap = op == JIR_LT || op == JIR_LE;
  put(out, swap ? x64_ucomisd(b, a) : x64_ucomisd(a, b));
  switch (op) {
  case JIR_GT:
  case JIR_LT: return X64_A;
  case JIR_GE:
  case JIR_LE: return X64_AE;
  case JIR_EQ: return X64_E;
  default:     return X64_NE;
  }
}

/* Branch if a condition from put_compare holds, or does not. */
static void put_branch(CODE *out, int32_t cond, int32_t holds, int32_t label) {
  if (!holds)
    cond ^= 1;
  if (cond == X64_NE) {
    put_to(out, x64_jcc(X64_P, 0), label);
  } else if (cond == X64_E) {
    size_t skip = put_skip(out, x64_jcc(X64_P, 0));
    put_to(out, x64_jcc(X64_E, 0), label);
    end_skip(out, skip);
    return;
  }
  put_to(out, x64_jcc(cond, 0), label);
}

/* Room for all registers that put_registers can have to save */
static int32_t live_space(void) {
  int32_t count = FP_REGS + GENERAL_REGS;
  for (int32_t i = 0; i < FP_REGS; i++)
    count -= SAVED_FP >> fp_order[i] & 1;
  for (int32_t i = 0; i < GENERAL_REGS; i++)
    for (int32_t j = 0; j < SAVED; j++)
      count -= general_order[i] == saved[j];
  return (count * 8 + 15) & ~15;
}

/* Note for the unwind data what the prologue has just done. */
static void add_unwind(CODE *out, int32_t op, int32_t info, int32_t extra) {
  if (!FIXED_STACK)
    return;
  if (extra >= 0)
    out->unwind[--out->unwindStart] = (uint16_t)extra;
  out->unwind[--out->unwindStart] =
      (uint16_t)(out->size | (size_t)(op | info << 4) << 8);
  out->prologue = out->size;
}

static void put_saves(CODE *out, int32_t restore) {
  enum { PUSH, ALLOC_LARGE, ALLOC_SMALL, SAVE_XMM = 8 }; /* unwind codes */
  const int32_t fp = FIXED_STACK ? CALLEE_SPACE + live_space() : 0;
  int32_t stack = fp;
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
    put(out, x64_alu_number(X64_SUB_R, 1, STACK, NULL, stack));
    if (stack <= 128)
      add_unwind(out, ALLOC_SMALL, stack / 8 - 1, -1);
    else
      add_unwind(out, ALLOC_LARGE, 0, stack / 8);
  }
  int32_t at = fp;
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

/* The same as put_call for an opcode of an inlined body. */
static void put_inner_call(CODE *out, const JIR_INSTR *in) {
  const JIT_BASE *body = &out->ir->bases[in->base];
  put_base(out, SCRATCH_X, in->base);
  put(out, x64_lea(OPCODE, x64_at(SCRATCH_X, in->arg)));
  put(out, x64_load(1, SCRATCH_X, field(OPCODE, offsetof(OPDS, insdshead))));
  put(out, x64_store(1, field(SCRATCH_X, offsetof(INSDS, pds)), OPCODE));
  put(out, x64_load(1, FIRST, in_frame(offsetof(JIT_FRAME, csound))));
  put(out, x64_mov(1, SECOND, OPCODE));
  put(out, x64_call_mem(field(OPCODE, offsetof(OPDS, perf))));
  put(out, x64_test(0, X64_RAX, X64_RAX));
  put_to(out, x64_jcc(X64_NE, 0), jit_error_exit(out->ir));
  put_slot(out, SCRATCH_X, body->from,
           body->offset + (int32_t)offsetof(UOPCODE, ip));
  put(out, x64_test(1, SCRATCH_X, SCRATCH_X));
  put_to(out, x64_jcc(X64_E, 0), jit_resume_exit(out->ir));
  put(out, x64_alu_mem(X64_CMP_R, 1, OPCODE,
                       field(SCRATCH_X, offsetof(INSDS, pds))));
  put_to(out, x64_jcc(X64_NE, 0), jit_resume_exit(out->ir));
  put(out, x64_load_byte(SCRATCH_X, field(SCRATCH_X, offsetof(INSDS, actflg))));
  put(out, x64_test(0, SCRATCH_X, SCRATCH_X));
  put_to(out, x64_jcc(X64_E, 0), jit_resume_exit(out->ir));
}

/* What the interpreter does around each opcode. */
static void put_call(CODE *out, int32_t offset) {
  put(out, x64_lea(OPCODE, x64_at(LOCALS, offset)));
  put(out, x64_store(1, field(INSTANCE, offsetof(INSDS, pds)), OPCODE));
  put(out, x64_load(1, FIRST, in_frame(offsetof(JIT_FRAME, csound))));
  put(out, x64_mov(1, SECOND, OPCODE));
  put(out, x64_call_mem(field(OPCODE, offsetof(OPDS, perf))));
  put(out, x64_test(0, X64_RAX, X64_RAX));
  put_to(out, x64_jcc(X64_NE, 0), jit_error_exit(out->ir));
  if (out->ir->instr->opcode_info != NULL) { /* a UDO's instance can go */
    put(out, x64_load(1, SCRATCH_X, in_frame(offsetof(JIT_FRAME, udo))));
    put_compare_field(out, 1, field(SCRATCH_X, offsetof(UOPCODE, ip)), 0);
    put_to(out, x64_jcc(X64_E, 0), jit_resume_exit(out->ir));
  }
  put(out, x64_alu_mem(X64_CMP_R, 1, OPCODE,
                       field(INSTANCE, offsetof(INSDS, pds))));
  put_to(out, x64_jcc(X64_NE, 0), jit_resume_exit(out->ir));
  put(out, x64_load_byte(SCRATCH_X, field(INSTANCE, offsetof(INSDS, actflg))));
  put(out, x64_test(0, SCRATCH_X, SCRATCH_X));
  put_to(out, x64_jcc(X64_E, 0), jit_resume_exit(out->ir));
}

/* The samples of an audio loop, two at a time or one. */
static void put_loop_body(CODE *out, int32_t begin, const int32_t *pointers,
                          int32_t two) {
  const JIR *ir = out->ir;
  for (int32_t i = begin + 1; ir->code[i].op != JIR_LOOP_END; i++) {
    const JIR_INSTR *in = &ir->code[i];
    int32_t d = in->dst >= 0 ? ir->values[in->dst].reg : 0;
    int32_t a = in->a >= 0 ? ir->values[in->a].reg : 0;
    int32_t b = in->b >= 0 ? ir->values[in->b].reg : 0;
    int32_t pointer = pointers[i];
    if (in->arg >= 0 && pointer < 0) {
      pointer = SCRATCH_X;
      put_address(out, pointer, &ir->values[in->arg]);
    }
    X64_MEM mem = x64_indexed(pointer, INDEX, 0, 0);
    switch (in->op) {
    case JIR_LOAD_AUDIO:
      put(out, two ? x64_load_pd(d, mem) : x64_load_sd(d, mem));
      break;
    case JIR_STORE_AUDIO:
      put(out, two ? x64_store_pd(mem, a) : x64_store_sd(mem, a));
      break;
    case JIR_ADD:
    case JIR_SUB:
    case JIR_MUL:
      put_binary(out, in->op, two, d, a, b);
      break;
    default:
      put_unary(out, in->op, two, d, a);
    }
  }
}

static void put_audio_loop(CODE *out, int32_t begin, const int32_t *pointers) {
  const JIR *ir = out->ir;
  for (int32_t i = begin + 1; ir->code[i].op != JIR_LOOP_END; i++) {
    int32_t first = pointers[i] >= 0;
    for (int32_t j = begin + 1; j < i; j++)
      if (pointers[j] == pointers[i]) first = 0;
    if (first)
      put_address(out, pointers[i], &ir->values[ir->code[i].arg]);
  }
  put(out, x64_load(1, INDEX, in_frame(offsetof(JIT_FRAME, firstByte))));
  put(out, x64_load(1, LOOP_END, in_frame(offsetof(JIT_FRAME, endByte))));
  /* pairs, while index <= end - 16 */
  put(out, x64_alu_number(X64_SUB_R, 1, LOOP_END, NULL, 16));
  put(out, x64_alu(X64_CMP_R, 1, INDEX, LOOP_END));
  size_t none = put_skip(out, x64_jcc(X64_G, 0));
  size_t loop = out->size;
  put_loop_body(out, begin, pointers, 1);
  put(out, x64_alu_number(X64_ADD_R, 1, INDEX, NULL, 16));
  put(out, x64_alu(X64_CMP_R, 1, INDEX, LOOP_END));
  put_back(out, x64_jcc(X64_LE, 0), loop);
  end_skip(out, none);
  /* at most one more */
  put(out, x64_alu_number(X64_ADD_R, 1, LOOP_END, NULL, 16));
  put(out, x64_alu(X64_CMP_R, 1, INDEX, LOOP_END));
  size_t even = put_skip(out, x64_jcc(X64_GE, 0));
  put_loop_body(out, begin, pointers, 0);
  end_skip(out, even);
}

/* Zero from the offset in SCRATCH_X up to the one in SCRATCH_Z. */
static void put_zeros(CODE *out, int32_t pointer) {
  size_t loop = out->size;
  put(out, x64_alu(X64_CMP_R, 1, SCRATCH_X, SCRATCH_Z));
  size_t end = put_skip(out, x64_jcc(X64_AE, 0));
  put(out, x64_store_number(1, x64_indexed(pointer, SCRATCH_X, 0, 0), 0));
  put(out, x64_alu_number(X64_ADD_R, 1, SCRATCH_X, NULL, 8));
  put_back(out, x64_jmp(0), loop);
  end_skip(out, end);
}

static void put_clear_edges(CODE *out, const JIR_VALUE *value) {
  const int32_t pointer = SCRATCH_Y;
  put_compare_field(out, 1, in_frame(offsetof(JIT_FRAME, edges)), 0);
  size_t whole = put_skip(out, x64_jcc(X64_E, 0));
  put_address(out, pointer, value);
  put_number(out, SCRATCH_X, 0);
  put(out, x64_load(1, SCRATCH_Z, in_frame(offsetof(JIT_FRAME, firstByte))));
  put_zeros(out, pointer);
  put(out, x64_load(1, SCRATCH_X, in_frame(offsetof(JIT_FRAME, endByte))));
  put(out, x64_load(1, SCRATCH_Z, in_frame(offsetof(JIT_FRAME, blockBytes))));
  put_zeros(out, pointer);
  end_skip(out, whole);
}

/* Copy from one variable to another, from the offset in SCRATCH_X up to the one
   at limit in the frame. */
static void put_edge(CODE *out, const JIR_VALUE *to, const JIR_VALUE *from,
                     size_t limit) {
  size_t loop = out->size;
  put(out, x64_alu_mem(X64_CMP_R, 1, SCRATCH_X, in_frame(limit)));
  size_t end = put_skip(out, x64_jcc(X64_AE, 0));
  put_address(out, SCRATCH_Y, from);
  put(out, x64_load_sd(SCRATCH_A, x64_indexed(SCRATCH_Y, SCRATCH_X, 0, 0)));
  put_address(out, SCRATCH_Y, to);
  put(out, x64_store_sd(x64_indexed(SCRATCH_Y, SCRATCH_X, 0, 0), SCRATCH_A));
  put(out, x64_alu_number(X64_ADD_R, 1, SCRATCH_X, NULL, 8));
  put_back(out, x64_jmp(0), loop);
  end_skip(out, end);
}

static void put_copy_edges(CODE *out, const JIR_VALUE *to,
                           const JIR_VALUE *from) {
  put_compare_field(out, 1, in_frame(offsetof(JIT_FRAME, edges)), 0);
  size_t whole = put_skip(out, x64_jcc(X64_E, 0));
  put_number(out, SCRATCH_X, 0);
  put_edge(out, to, from, offsetof(JIT_FRAME, firstByte));
  put(out, x64_load(1, SCRATCH_X, in_frame(offsetof(JIT_FRAME, endByte))));
  put_edge(out, to, from, offsetof(JIT_FRAME, blockBytes));
  end_skip(out, whole);
}

static void put_first_sample(CODE *out, int32_t d, const JIR_VALUE *value) {
  const int32_t pointer = SCRATCH_Y;
  put_zero(out, d);
  put(out, x64_load(1, SCRATCH_X, in_frame(offsetof(JIT_FRAME, firstByte))));
  put(out, x64_alu_mem(X64_CMP_R, 1, SCRATCH_X,
                       in_frame(offsetof(JIT_FRAME, endByte))));
  size_t empty = put_skip(out, x64_jcc(X64_AE, 0));
  put_address(out, pointer, value);
  put(out, x64_load_sd(d, x64_indexed(pointer, SCRATCH_X, 0, 0)));
  end_skip(out, empty);
}

/* Registers by number, one bit each. */
typedef struct {
  uint32_t general, fp;
} REGISTERS;

/* The registers that must outlast a function that op i calls, except those
   that calls preserve. */
static REGISTERS live_registers(const CODE *out, int32_t i,
                                const int32_t *pointers) {
  const JIR *ir = out->ir;
  REGISTERS live = {0, 0};
  for (int32_t j = 0; ir->shape == JIT_SAMPLE_LOOP && j < ir->codeCount; j++)
    if (pointers[j] >= 0)
      live.general |= 1u << pointers[j];
  for (int32_t j = 0; j < ir->valueCount; j++) {
    const JIR_VALUE *value = &ir->values[j];
    if (value->reg < 0 || !jit_ir_outlasts(value, i) ||
        jit_ir_is_dead(ir, j, i))
      continue;
    if (value->isBool)
      live.general |= 1u << value->reg;
    else
      live.fp |= 1u << value->reg;
  }
  for (int32_t j = 0; j < SAVED; j++)
    live.general &= ~(1u << saved[j]);
  live.fp &= ~(uint32_t)SAVED_FP;
  return live;
}

/* Save registers on the stack, which stays a multiple of 16, or restore them.
   With FIXED_STACK, there is room for them above CALLEE_SPACE. Leaves rax, and
   xmm0 unless it is one of them. */
static void put_registers(CODE *out, REGISTERS set, int32_t restore) {
  int32_t size = 0, at = CALLEE_SPACE;
  for (int32_t r = 0; r < 16; r++)
    size += (int32_t)((set.general >> r & 1) + (set.fp >> r & 1)) * 8;
  size = (size + 15) & ~15;
  if (size == 0)
    return;
  if (!restore && !FIXED_STACK)
    put(out, x64_alu_number(X64_SUB_R, 1, STACK, NULL, size));
  for (int32_t r = 0; r < 16; r++)
    if (set.fp >> r & 1) {
      put(out, restore ? x64_load_sd(r, x64_at(STACK, at))
                       : x64_store_sd(x64_at(STACK, at), r));
      at += 8;
    }
  for (int32_t r = 0; r < 16; r++)
    if (set.general >> r & 1) {
      put(out, restore ? x64_load(1, r, x64_at(STACK, at))
                       : x64_store(1, x64_at(STACK, at), r));
      at += 8;
    }
  if (restore && !FIXED_STACK)
    put(out, x64_alu_number(X64_ADD_R, 1, STACK, NULL, size));
}

/* Call a C function. */
static void put_function(CODE *out, uintptr_t function) {
  put_number(out, SCRATCH_X, function);
  put(out, x64_call(SCRATCH_X));
}

/* d = a function of a, and of c if two */
static void put_maths(CODE *out, int32_t number, int32_t d, int32_t a,
                      int32_t two, int32_t c, REGISTERS live) {
  put_registers(out, live, 0);
  if (two) /* c can be in xmm0 */
    put_move(out, SCRATCH_D, c);
  put_move(out, 0, a);
  if (two)
    put_move(out, 1, SCRATCH_D);
  put_function(out, jit_function_address(number));
  put_move(out, SCRATCH_D, 0);
  put_registers(out, live, 1);
  put_move(out, d, SCRATCH_D);
}

/* Leave for the opcode if the last comparison came out like this. */
static void put_unusual(CODE *out, int32_t cond, int32_t i) {
  put_to(out, x64_jcc(cond, 0), jit_rare_label(out->ir, i));
}

/* Leave for the opcode if both a and b are zero. */
static void put_power_check(CODE *out, int32_t i) {
  const JIR_INSTR *in = &out->ir->code[i];
  int32_t b = operand(out, in->b, SCRATCH_B, SCRATCH_X);
  int32_t a = operand(out, in->a, SCRATCH_A, SCRATCH_X);
  put_zero(out, SCRATCH_D);
  put(out, x64_ucomisd(a, SCRATCH_D));
  size_t fine = put_skip(out, x64_jcc(X64_NE, 0));
  size_t none = put_skip(out, x64_jcc(X64_P, 0));
  put(out, x64_ucomisd(b, SCRATCH_D));
  put_branch(out, X64_E, 1, jit_rare_label(out->ir, i));
  end_skip(out, fine);
  end_skip(out, none);
  out->labels[jit_rare_label(out->ir, i) + 1] = out->size;
}

/* Compare an index with the size in SCRATCH_X, and leave it in reg. The value
   is in register fp, unless the index is a constant. */
static void put_index(CODE *out, int32_t i, int32_t reg, int32_t fixed,
                      int32_t fp) {
  if (fixed >= 0)
    put_number(out, reg, (uint64_t)fixed);
  else
    put(out, x64_cvttsd2si(reg, fp));
  put(out, x64_alu(X64_CMP_R, 0, reg, SCRATCH_X));
  put_unusual(out, X64_GE, i);
  if (fixed < 0) {
    put(out, x64_test(0, reg, reg));
    put_unusual(out, X64_L, i);
  }
}

/* Copy as many bytes as SCRATCH_Y says, a multiple of 8. */
static void put_copy(CODE *out, int32_t to, int32_t from) {
  size_t loop = out->size;
  put(out, x64_alu_number(X64_SUB_R, 1, SCRATCH_Y, NULL, 16));
  size_t end = put_skip(out, x64_jcc(X64_L, 0));
  put(out, x64_load_pd(SCRATCH_A, x64_indexed(from, SCRATCH_Y, 0, 0)));
  put(out, x64_store_pd(x64_indexed(to, SCRATCH_Y, 0, 0), SCRATCH_A));
  put_back(out, x64_jmp(0), loop);
  end_skip(out, end);
  put(out, x64_alu_number(X64_ADD_R, 1, SCRATCH_Y, NULL, 8));
  size_t even = put_skip(out, x64_jcc(X64_NE, 0));
  put(out, x64_load_sd(SCRATCH_A, x64_at(from, 0)));
  put(out, x64_store_sd(x64_at(to, 0), SCRATCH_A));
  end_skip(out, even);
}

/* An array op. Whatever could make the opcode do more than copy one element of
   an array that has it, and that nothing shares, is left to the opcode. */
static void put_array(CODE *out, int32_t i) {
  const JIR_INSTR *in = &out->ir->code[i];
  const JIR_VALUE *result = in->dst >= 0 ? &out->ir->values[in->dst] : NULL;
  const int32_t array = SCRATCH_Z, slot = in->arg + jit_ir_array_slot(in->op);
  const int32_t blocks =
      in->op == JIR_ARRAY_GET_BLOCK || in->op == JIR_ARRAY_SET_BLOCK;
  const X64_MEM block_bytes = in_frame(offsetof(JIT_FRAME, blockBytes));
  int32_t a = operand(out, in->a, SCRATCH_A, SCRATCH_X);
  int32_t b = operand(out, in->b, SCRATCH_B, SCRATCH_X);
  int32_t c = operand(out, in->c, SCRATCH_D, SCRATCH_X);
  int32_t d = result != NULL && result->reg >= 0 ? result->reg : SCRATCH_A;
  put_slot(out, array, in->base, slot);
  if (in->op == JIR_ARRAY_LENGTH) {
    put_compare_field(out, 0, field(array, offsetof(ARRAYDAT, dimensions)),
                      in->fixed[0]);
    put_unusual(out, X64_L, i);
    put(out, x64_load(1, SCRATCH_X, field(array, offsetof(ARRAYDAT, sizes))));
    put(out, x64_load(0, SCRATCH_X, x64_at(SCRATCH_X, 4 * (in->fixed[0] - 1))));
    put_zero(out, d); /* the conversion leaves the high half as it is */
    put(out, x64_cvtsi2sd(d, SCRATCH_X));
  } else {
    put_compare_field(out, 0, field(array, offsetof(ARRAYDAT, dimensions)),
                      in->dimensions);
    put_unusual(out, X64_NE, i);
    put_number(out, SCRATCH_X, (uintptr_t)in->type);
    put(out, x64_alu_mem(X64_CMP_R, 1, SCRATCH_X,
                         field(array, offsetof(ARRAYDAT, arrayType))));
    put_unusual(out, X64_NE, i);
    if (blocks) {
      put(out, x64_load(0, SCRATCH_X,
                        field(array, offsetof(ARRAYDAT, arrayMemberSize))));
      put(out, x64_alu_mem(X64_CMP_R, 1, SCRATCH_X, block_bytes));
    } else {
      put_compare_field(out, 0,
                        field(array, offsetof(ARRAYDAT, arrayMemberSize)),
                        sizeof(cs_float));
    }
    put_unusual(out, X64_NE, i);
    if (!jit_ir_array_reads(in->op)) {
      put_compare_field(out, 1, field(array, offsetof(ARRAYDAT, storage)), 0);
      put_unusual(out, X64_NE, i);
    }
    put(out, x64_load(1, SCRATCH_X, field(array, offsetof(ARRAYDAT, sizes))));
    put(out, x64_load(0, SCRATCH_X, x64_at(SCRATCH_X, 0)));
    put_index(out, i, SCRATCH_Y, in->fixed[0], b);
    if (in->dimensions == 2) {
      put(out, x64_load(1, SCRATCH_X, field(array, offsetof(ARRAYDAT, sizes))));
      put(out, x64_load(0, SCRATCH_X, x64_at(SCRATCH_X, 4)));
      put(out, x64_imul(SCRATCH_Y, SCRATCH_X));
      put_index(out, i, array, in->fixed[1], c);
      put(out, x64_alu(X64_ADD_R, 1, SCRATCH_Y, array));
      put_slot(out, array, in->base, slot);
    }
    put(out, x64_load(1, SCRATCH_X,
                      field(array, offsetof(ARRAYDAT, allocated))));
    if (blocks) { /* its end, in bytes, must be within that */
      put(out, x64_alu_number(X64_ADD_R, 1, SCRATCH_Y, NULL, 1));
      put(out, x64_load(1, array, block_bytes));
      put(out, x64_imul(SCRATCH_Y, array));
      put(out, x64_alu(X64_CMP_R, 1, SCRATCH_X, SCRATCH_Y));
      put_unusual(out, X64_B, i);
      put_slot(out, array, in->base, slot);
      put(out, x64_load(1, SCRATCH_X, field(array, offsetof(ARRAYDAT, data))));
      put(out, x64_test(1, SCRATCH_X, SCRATCH_X));
      put_unusual(out, X64_E, i);
      put(out, x64_alu(X64_ADD_R, 1, SCRATCH_X, SCRATCH_Y));
      put(out, x64_load(1, SCRATCH_Y, block_bytes));
      put(out, x64_alu(X64_SUB_R, 1, SCRATCH_X, SCRATCH_Y));
      if (in->op == JIR_ARRAY_GET_BLOCK) {
        put_slot(out, array, in->base, in->arg + (int32_t)offsetof(ARRAY_GET, out));
        put_copy(out, array, SCRATCH_X);
      } else {
        put_slot(out, array, in->base, in->arg + (int32_t)offsetof(ARRAY_SET, value));
        put_copy(out, SCRATCH_X, array);
      }
    } else {
      put(out, x64_shr(SCRATCH_X, 3));
      put(out, x64_alu(X64_CMP_R, 1, SCRATCH_Y, SCRATCH_X));
      put_unusual(out, X64_AE, i);
      put(out, x64_load(1, SCRATCH_X, field(array, offsetof(ARRAYDAT, data))));
      put(out, x64_test(1, SCRATCH_X, SCRATCH_X));
      put_unusual(out, X64_E, i);
      X64_MEM element = x64_indexed(SCRATCH_X, SCRATCH_Y, 3, 0);
      put(out, in->op == JIR_ARRAY_GET ? x64_load_sd(d, element)
                                       : x64_store_sd(element, a));
    }
  }
  if (result != NULL && result->reg < 0)
    put_local(out, result, d, 1);
  out->labels[jit_rare_label(out->ir, i) + 1] = out->size;
}

/* One sample of an audio variable. A negative index, or one that is not a
   number, ends the note, and one outside the active samples gives a warning. */
static void put_sample(CODE *out, int32_t i) {
  const JIR_INSTR *in = &out->ir->code[i];
  const JIR_VALUE *result = in->dst >= 0 ? &out->ir->values[in->dst] : NULL;
  int32_t a = operand(out, in->a, SCRATCH_A, SCRATCH_X);
  int32_t b = operand(out, in->b, SCRATCH_B, SCRATCH_X);
  int32_t d = result != NULL && result->reg >= 0 ? result->reg : SCRATCH_A;
  put_zero(out, SCRATCH_D);
  put(out, x64_ucomisd(b, SCRATCH_D));
  put_unusual(out, X64_B, i); /* also for NaN */
  put(out, x64_cvttsd2si(SCRATCH_Y, b));
  put(out, x64_load(1, SCRATCH_X, in_frame(offsetof(JIT_FRAME, endByte))));
  put(out, x64_shr(SCRATCH_X, 3));
  put(out, x64_alu(X64_CMP_R, 1, SCRATCH_Y, SCRATCH_X));
  put_unusual(out, X64_AE, i);
  put(out, x64_load(1, SCRATCH_X, in_frame(offsetof(JIT_FRAME, firstByte))));
  put(out, x64_shr(SCRATCH_X, 3));
  put(out, x64_alu(X64_CMP_R, 1, SCRATCH_Y, SCRATCH_X));
  put_unusual(out, X64_B, i);
  put_address(out, SCRATCH_X, &out->ir->values[in->fixed[0]]);
  X64_MEM sample = x64_indexed(SCRATCH_X, SCRATCH_Y, 3, 0);
  put(out, in->op == JIR_SAMPLE_GET ? x64_load_sd(d, sample)
                                    : x64_store_sd(sample, a));
  if (result != NULL && result->reg < 0)
    put_local(out, result, d, 1);
  out->labels[jit_rare_label(out->ir, i) + 1] = out->size;
}

/* Call the opcode of array op i, which finds its operands in memory and
   leaves its result there. */
static void put_opcode(CODE *out, int32_t i, REGISTERS live) {
  const JIR_INSTR *in = &out->ir->code[i];
  const int32_t operands[3] = {in->a, in->b, in->c};
  for (int32_t j = 0; j < 3; j++) {
    const JIR_VALUE *value =
        operands[j] < 0 ? NULL : &out->ir->values[operands[j]];
    if (value != NULL && value->kind != JIR_CONSTANT && value->reg >= 0 &&
        value->defs > 0)
      put_local(out, value, value->reg, 1);
  }
  put_registers(out, live, 0);
  if (in->base > 0) {
    put(out, x64_mov(1, FIRST, FRAME));
    put_number(out, SECOND, (uint64_t)in->base);
    put_number(out, THIRD, (uint64_t)in->arg);
    put_function(out, (uintptr_t)jit_fall_back);
    put_registers(out, live, 1);
    put(out, x64_test(0, X64_RAX, X64_RAX));
    put_to(out, x64_jcc(X64_NE, 0), jit_failed_exit(out->ir));
    if (in->dst >= 0 && out->ir->values[in->dst].reg >= 0)
      put_load(out, in->dst, out->ir->values[in->dst].reg);
    return;
  }
  put(out, x64_lea(SECOND, x64_at(LOCALS, in->arg)));
  put(out, x64_load(1, SCRATCH_X, in_frame(offsetof(JIT_FRAME, ip))));
  put(out, x64_store(1, field(SCRATCH_X, offsetof(INSDS, pds)), SECOND));
  put(out, x64_load(1, FIRST, in_frame(offsetof(JIT_FRAME, csound))));
  put(out, x64_call_mem(field(SECOND, offsetof(OPDS, perf))));
  put_registers(out, live, 1);
  put(out, x64_store(0, in_frame(offsetof(JIT_FRAME, error)), X64_RAX));
  put(out, x64_test(0, X64_RAX, X64_RAX));
  put_to(out, x64_jcc(X64_NE, 0), jit_failed_exit(out->ir));
  if (in->dst >= 0 && out->ir->values[in->dst].reg >= 0)
    put_load(out, in->dst, out->ir->values[in->dst].reg);
}

/* The rare cases, out of the way after the rest of the code. */
static void put_rare_cases(CODE *out, const int32_t *pointers) {
  for (int32_t i = 0; i < out->ir->codeCount; i++) {
    const JIR_INSTR *in = &out->ir->code[i];
    if (in->op != JIR_CHECK_DIVISOR && !jit_ir_can_fail(in))
      continue;
    REGISTERS live = live_registers(out, i, pointers);
    out->labels[jit_rare_label(out->ir, i)] = out->size;
    if (jit_ir_can_fail(in)) {
      put_opcode(out, i, live);
    } else {
      put_registers(out, live, 0);
      put(out, x64_load(1, FIRST, in_frame(offsetof(JIT_FRAME, csound))));
      put_number(out, SECOND, 1);
      put_function(out, (uintptr_t)jit_warn_zero_divisor);
      put_registers(out, live, 1);
    }
    put_to(out, x64_jmp(0), jit_rare_label(out->ir, i) + 1);
  }
}

static void put_operation(CODE *out, int32_t i, const int32_t *pointers) {
  const JIR *ir = out->ir;
  const JIR_INSTR *in = &ir->code[i];
  const JIR_VALUE *result = in->dst >= 0 ? &ir->values[in->dst] : NULL;
  /* no op here has both b and c */
  int32_t b = operand(out, in->c >= 0 ? in->c : in->b, SCRATCH_B, SCRATCH_Y);
  int32_t a = operand(out, in->a, SCRATCH_A, SCRATCH_X);
  int32_t d = result == NULL ? 0 : result->reg >= 0 ? result->reg
              : result->isBool ? SCRATCH_X : SCRATCH_A;
  switch (in->op) {
  case JIR_MOVE:
    if (result->reg < 0) d = a; /* store the source itself */
    else put_move(out, d, a);
    break;
  case JIR_ADD:
  case JIR_SUB:
  case JIR_MUL:
  case JIR_DIV: put_binary(out, in->op, 0, d, a, b); break;
  case JIR_ABS:
  case JIR_SQRT:
  case JIR_FLOOR:
  case JIR_CEIL:
  case JIR_ROUND:
  case JIR_TRUNC:
  case JIR_FRACTION: put_unary(out, in->op, 0, d, a); break;
  case JIR_POWER_OF_TWO:
    put_move(out, d, a);
    put(out, x64_shift_left_52(d));
    break;
  case JIR_FINITE_OR: { /* a - a is NaN unless a is finite */
    put_move(out, SCRATCH_D, a);
    put(out, x64_sd(X64_SUB, SCRATCH_D, SCRATCH_D));
    put(out, x64_ucomisd(SCRATCH_D, SCRATCH_D));
    put_move(out, SCRATCH_D, a);
    size_t finite = put_skip(out, x64_jcc(X64_NP, 0));
    put_move(out, SCRATCH_D, b);
    end_skip(out, finite);
    put_move(out, d, SCRATCH_D);
    break;
  }
  case JIR_AND:
  case JIR_OR:
    put(out, x64_test(0, a, a));
    put(out, x64_setcc(X64_NE, SCRATCH_Z));
    put(out, x64_test(0, b, b));
    put(out, x64_setcc(X64_NE, SCRATCH_X));
    put(out, x64_alu(in->op == JIR_AND ? X64_AND_R : X64_OR_R, 0, SCRATCH_X,
                     SCRATCH_Z));
    put(out, x64_movzx_byte(d, SCRATCH_X));
    break;
  case JIR_NOT:
    put(out, x64_test(0, a, a));
    put(out, x64_setcc(X64_E, SCRATCH_X));
    put(out, x64_movzx_byte(d, SCRATCH_X));
    break;
  case JIR_FUNCTION:
    put_maths(out, in->arg, d, a, in->c >= 0, b,
              live_registers(out, i, pointers));
    break;
  case JIR_CHECK_DIVISOR:
    put_zero(out, SCRATCH_D);
    put(out, x64_ucomisd(a, SCRATCH_D));
    put_branch(out, X64_E, 1, jit_rare_label(ir, i));
    out->labels[jit_rare_label(ir, i) + 1] = out->size;
    break;
  case JIR_LOAD_INPUT: {
    int32_t from = audio(out, pointers[i], in->arg);
    put(out, x64_load_sd(d, in->rate == JIR_BLOCK
                                ? x64_at(from, 0)
                                : x64_indexed(from, SAMPLE, 3, 0)));
    break;
  }
  case JIR_STORE_OUTPUT:
    put(out, x64_store_sd(x64_indexed(audio(out, pointers[i], in->arg), SAMPLE,
                                      3, 0), a));
    break;
  case JIR_CALL:
    if (in->base > 0) put_inner_call(out, in);
    else put_call(out, in->arg);
    break;
  case JIR_ENTER:
  case JIR_LEAVE:
    put(out, x64_mov(1, FIRST, FRAME));
    put_number(out, SECOND, (uint64_t)in->arg);
    put_function(out, in->op == JIR_ENTER ? (uintptr_t)jit_enter
                                          : (uintptr_t)jit_leave);
    if (in->op == JIR_LEAVE) {
      put(out, x64_test(0, X64_RAX, X64_RAX));
      put_to(out, x64_jcc(X64_NE, 0), jit_resume_exit(ir));
    }
    break;
  case JIR_SPLAT:
    put_move(out, d, a);
    put(out, x64_bits(X64_UNPCKL, d, d));
    break;
  case JIR_CLEAR_EDGES:
    put_clear_edges(out, &ir->values[in->arg]);
    break;
  case JIR_COPY_EDGES:
    put_copy_edges(out, &ir->values[in->arg], &ir->values[in->fixed[0]]);
    break;
  case JIR_FIRST_SAMPLE:
    put_first_sample(out, d, &ir->values[in->arg]);
    break;
  case JIR_MAY_JUMP: break;
  case JIR_LABEL: out->labels[in->arg] = out->size; break;
  case JIR_JUMP: put_to(out, x64_jmp(0), in->arg); break;
  case JIR_JUMP_IF:
  case JIR_JUMP_IF_NOT:
    put(out, x64_test(0, a, a));
    put_to(out, x64_jcc(in->op == JIR_JUMP_IF ? X64_NE : X64_E, 0), in->arg);
    break;
  default: { /* comparison */
    int32_t cond = put_compare(out, in->op, a, b);
    put(out, x64_setcc(cond, SCRATCH_X));
    if (cond == X64_E || cond == X64_NE) {
      put(out, x64_setcc(cond == X64_E ? X64_NP : X64_P, SCRATCH_Z));
      put(out, x64_alu(cond == X64_E ? X64_AND_R : X64_OR_R, 0, SCRATCH_X,
                       SCRATCH_Z));
    }
    put(out, x64_movzx_byte(d, SCRATCH_X));
  }
  }
  if (result != NULL && result->reg < 0)
    put_local(out, result, d, 1);
}

/* Compare and branch on the flags, when only the branch reads the result. */
static int32_t put_compare_and_branch(CODE *out, int32_t i) {
  const JIR *ir = out->ir;
  const JIR_INSTR *in = &ir->code[i], *next = in + 1;
  if (in->op < JIR_GT || in->op > JIR_NE || i + 1 == ir->codeCount ||
      ir->values[in->dst].kind != JIR_TEMPORARY ||
      ir->values[in->dst].uses != 1 || next->a != in->dst ||
      (next->op != JIR_JUMP_IF && next->op != JIR_JUMP_IF_NOT))
    return 0;
  int32_t b = operand(out, in->b, SCRATCH_B, SCRATCH_Y);
  int32_t a = operand(out, in->a, SCRATCH_A, SCRATCH_X);
  int32_t cond = put_compare(out, in->op, a, b);
  put_branch(out, cond, next->op == JIR_JUMP_IF, next->arg);
  return 1;
}

/* Fill up with int3 to a multiple of 16. */
static void put_padding(CODE *out) {
  static const uint8_t stop = 0xCC;
  while (out->size % 16 != 0)
    put_bytes(out, &stop, 1);
}

static void put_constants(CODE *out) {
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
    put_bytes(out, &ir->values[i].number, sizeof(cs_float));
  }
  put_padding(out); /* for the next function */
}

/* Returns where the instructions end. */
static size_t put_code(CODE *out, const int32_t *pointers) {
  const JIR *ir = out->ir;
  int32_t repeats = ir->shape == JIT_SAMPLE_LOOP;
  int32_t exits = ir->calls || ir->arrays;
  put_saves(out, 0);
  put(out, x64_mov(1, FRAME, FIRST));
  put(out, x64_load(1, LOCALS, in_frame(offsetof(JIT_FRAME, lclbas))));
  if (ir->calls)
    put(out, x64_load(1, INSTANCE, in_frame(offsetof(JIT_FRAME, ip))));
  if (repeats) {
    put(out, x64_load(1, ARGS, in_frame(offsetof(JIT_FRAME, ar))));
    put(out, x64_load(1, SAMPLE, in_frame(offsetof(JIT_FRAME, sample))));
  }
  for (int32_t i = 0; i < ir->valueCount; i++)
    if (ir->values[i].kind != JIR_TEMPORARY && ir->values[i].reg >= 0)
      put_load(out, i, ir->values[i].reg);
  for (int32_t i = 0; i < ir->codeCount; i++) {
    if (pointers[i] >= 0 && ir->code[i].op < JIR_CALL)
      put(out, x64_load(1, pointers[i], x64_at(ARGS, ir->code[i].arg * 8)));
    if (jit_ir_hoisted(ir, &ir->code[i]))
      put_operation(out, i, pointers);
  }

  size_t loop = out->size;
  if (repeats && ir->calls) {
    X64_MEM kcounter = field(INSTANCE, offsetof(INSDS, kcounter));
    put(out, x64_alu_number(X64_ADD_R, 1, 0, &kcounter, 1));
  }
  for (int32_t i = 0; i < ir->codeCount; i++) {
    if (jit_ir_hoisted(ir, &ir->code[i]))
      continue;
    if (ir->code[i].op == JIR_LOOP_BEGIN) {
      put_audio_loop(out, i, pointers);
      while (ir->code[i].op != JIR_LOOP_END) i++;
    } else if (ir->code[i].op == JIR_CHECK_POWER) {
      put_power_check(out, i);
    } else if (ir->code[i].op == JIR_SAMPLE_GET ||
               ir->code[i].op == JIR_SAMPLE_SET) {
      put_sample(out, i);
    } else if (jit_ir_can_fail(&ir->code[i])) {
      put_array(out, i);
    } else if (put_compare_and_branch(out, i)) {
      i++;
    } else {
      put_operation(out, i, pointers);
    }
  }
  if (repeats && ir->calls) {
    X64_MEM spout = field(INSTANCE, offsetof(INSDS, spout));
    X64_MEM spin = field(INSTANCE, offsetof(INSDS, spin));
    put(out, x64_alu_number(X64_ADD_R, 1, 0, &spout, sizeof(cs_float)));
    put(out, x64_load(1, SCRATCH_X, spin));
    put(out, x64_alu_mem(X64_ADD_R, 1, SCRATCH_X,
                         in_frame(offsetof(JIT_FRAME, spinStep))));
    put(out, x64_store(1, spin, SCRATCH_X));
  }
  if (repeats) {
    put(out, x64_alu_number(X64_ADD_R, 1, SAMPLE, NULL, 1));
    put(out, x64_alu_mem(X64_CMP_R, 1, SAMPLE,
                         in_frame(offsetof(JIT_FRAME, end))));
    put_back(out, x64_jcc(X64_B, 0), loop);
  }

  if (exits) { /* they meet with the status in SCRATCH_Z */
    put_number(out, SCRATCH_Z, JIT_DONE);
    size_t done = put_skip(out, x64_jmp(0));
    out->labels[jit_error_exit(ir)] = out->size;
    put(out, x64_store(0, in_frame(offsetof(JIT_FRAME, error)), X64_RAX));
    out->labels[jit_failed_exit(ir)] = out->size;
    put_number(out, SCRATCH_Z, JIT_ERROR);
    size_t failed = put_skip(out, x64_jmp(0));
    out->labels[jit_resume_exit(ir)] = out->size;
    put_number(out, SCRATCH_Z, JIT_RESUME);
    end_skip(out, failed);
    put(out, x64_store(1, in_frame(offsetof(JIT_FRAME, sample)), SAMPLE));
    end_skip(out, done);
  }
  for (int32_t i = 0; i < ir->valueCount; i++) {
    const JIR_VALUE *value = &ir->values[i];
    if (value->kind == JIR_MEMORY && value->defs > 0 && value->reg >= 0)
      put_local(out, value, value->reg, 1);
  }
  if (exits)
    put(out, x64_mov(0, X64_RAX, SCRATCH_Z));
  else
    put_number(out, X64_RAX, JIT_DONE);
  put_saves(out, 1);
  put(out, x64_ret());
  put_rare_cases(out, pointers);
  size_t end = out->size;
  put_constants(out);
  return end;
}

/* Add the function's UNWIND_INFO after its constants. The rare cases after the
   return use the stack like the rest, so one entry is enough. */
static void put_unwind(CODE *out, size_t end, JIT_BYTES *code) {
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

int32_t jit_emit(CSOUND *csound, JIR *ir, JIT_BYTES *code) {
  int32_t fractions = 0;
  for (int32_t i = 0; i < ir->codeCount; i++)
    fractions |= ir->code[i].op == JIR_FRACTION;
  const JIT_REGISTERS registers = {
      fp_order, fractions ? FP_REGS - 1 : FP_REGS, 0, general_order,
      ir->calls ? GENERAL_REGS_WITH_CALLS : GENERAL_REGS};
  if (sizeof(cs_float) != 8)
    return jit_ir_reject(ir, "this build uses single precision");
  CODE out = {.csound = csound, .ir = ir};
  int32_t *pointers =
      csound->Calloc(csound, ((size_t)ir->codeCount + 1) * sizeof(int32_t));
  out.labels =
      csound->Calloc(csound, (size_t)label_count(ir) * sizeof(size_t));
  *code = (JIT_BYTES){0};
  if (jit_allocate(ir, &registers, pointers)) {
    out.savedFp = fractions ? 1u << SCRATCH_C : 0;
    for (int32_t i = 0; i < ir->valueCount; i++)
      if (!ir->values[i].isBool && ir->values[i].reg >= 0)
        out.savedFp |= 1u << ir->values[i].reg;
    out.savedFp &= SAVED_FP;
    size_t end = put_code(&out, pointers);
    for (size_t i = 0; i < out.fixupCount; i++)
      set_distance(&out, out.fixups[i].end,
                   out.labels[out.fixups[i].label]);
    if (FIXED_STACK)
      put_unwind(&out, end, code);
  }
  csound->Free(csound, pointers);
  csound->Free(csound, out.labels);
  csound->Free(csound, out.fixups);
  if (ir->reason[0] != '\0') {
    csound->Free(csound, out.code);
    csound->Free(csound, code->functions);
    return 0;
  }
  code->bytes = out.code;
  code->size = out.size;
  code->instructions = out.instructions;
  return 1;
}

int32_t jit_emit_voices(CSOUND *csound, JIR *ir, int32_t voices,
                        JIT_BYTES *code) {
  (void)csound;
  (void)voices;
  (void)code;
  return jit_ir_reject(ir, "the x86-64 code is for one voice");
}
