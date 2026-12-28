/*
  jit_arm64.c: arm64 code for the JIT IR.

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

#include "jit_arm64_code.h"
#include <stddef.h>

/* The frame is in x0 on entry. x15 to x17 and d29 to d31 are scratch, and x18
   belongs to the system. Code that calls opcodes keeps what it needs in
   registers that calls preserve: x19 to x28, and d8 to d15 for values. */
enum { FRAME = 19, LOCALS, ARGS, SAMPLE, STOP, ENGINE, INSTANCE, OPCODE, UDO,
       SPIN_STEP,
       FRAME_POINTER = 29, LINK_REGISTER = 30, STACK = 31,
       SCRATCH_X = 16, SCRATCH_Y = 17, SCRATCH_Z = 15,
       SCRATCH_A = 29, SCRATCH_B = 30, SCRATCH_D = 31 };
/* Code without calls uses the same names less this, so x0 to x4. */
enum { LEAF_SHIFT = 19 };
/* In audio loops x17 is the sample's offset and x15 the end, both in bytes. */
enum { INDEX = 17, LOOP_END = 15 };

/* Registers in the order they are handed out. */
enum { FP_REGS = 29, SAVED_FP_REGS = 8, GENERAL_REGS = 10 };
static const uint8_t fp_order[FP_REGS] = {
    0,  1,  2,  3,  4,  5,  6,  7,  16, 17, 18, 19, 20, 21, 22,
    23, 24, 25, 26, 27, 28, 8,  9,  10, 11, 12, 13, 14, 15};
static const uint8_t general_order[GENERAL_REGS] = {5, 6,  7,  8,  9,
                                                    10, 11, 12, 13, 14};

/* Labels after the IR's own: three exits, then one constant per value. */
static int32_t error_exit(const CODE *out) { return out->ir->labelCount; }
static int32_t resume_exit(const CODE *out) { return out->ir->labelCount + 1; }
/* The same as error_exit, once the error is in the frame. */
static int32_t failed_exit(const CODE *out) { return out->ir->labelCount + 2; }
static int32_t constant_label(const CODE *out, int32_t value) {
  return out->ir->labelCount + 3 + value;
}
/* Where op i goes in its rare case: to warn about its divisor, or to call the
   array opcode it stands for. The next label is the way back. */
static int32_t rare_label(const CODE *out, int32_t i) {
  return constant_label(out, out->ir->valueCount) + 2 * i;
}

/* Load the pointer that is offset bytes from lclbas. */
static void put_slot(CODE *out, int32_t reg, int32_t offset) {
  int32_t base = LOCALS - out->shift;
  if (offset <= 4095 * 8) {
    put(out, A64_LDR_X(reg, base, offset));
  } else {
    put_number(out, reg, (uint32_t)offset);
    put(out, A64_LDR_X_X(reg, base, reg));
  }
}

/* The address of a value's memory. */
static void put_address(CODE *out, int32_t reg, const JIR_VALUE *value) {
  int32_t base = LOCALS - out->shift;
  if (value->slot >= 0) {
    put_slot(out, reg, value->slot);
  } else if (value->offset < 4096) {
    put(out, A64_ADD_IMM(reg, base, value->offset));
  } else {
    put_number(out, reg, (uint32_t)value->offset);
    put(out, A64_ADD_X(reg, base, reg));
  }
}

/* Load or store a value's memory through register t. Loading a boolean uses
   no other register, as SCRATCH_X may hold the other operand. */
static void put_local(CODE *out, const JIR_VALUE *value, int32_t t,
                      int32_t store) {
  int32_t off = value->offset, base = LOCALS - out->shift;
  int32_t index = !value->isBool ? SCRATCH_X
                  : !store ? t
                  : t == SCRATCH_X ? SCRATCH_Y : SCRATCH_X;
  if (value->slot >= 0) {
    put_slot(out, index, value->slot);
    base = index;
    off = 0;
  }
  if (off <= (value->isBool ? 4095 * 4 : 4095 * 8)) {
    if (value->isBool)
      put(out, store ? A64_STR_W(t, base, off) : A64_LDR_W(t, base, off));
    else
      put(out, store ? A64_STR_D(t, base, off) : A64_LDR_D(t, base, off));
    return;
  }
  put_number(out, index, (uint32_t)off);
  if (value->isBool)
    put(out, store ? A64_STR_W_X(t, base, index) : A64_LDR_W_X(t, base, index));
  else
    put(out, store ? A64_STR_D_X(t, base, index) : A64_LDR_D_X(t, base, index));
}

static void put_load(CODE *out, int32_t index, int32_t t) {
  const JIR_VALUE *value = &out->ir->values[index];
  if (value->kind == JIR_CONSTANT)
    put_to(out, A64_LDR_D_LITERAL(t, 0), constant_label(out, index));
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

static void put_argument(CODE *out, int32_t reg, int32_t index) {
  int32_t base = ARGS - out->shift;
  if (index <= 4095) {
    put(out, A64_LDR_X(reg, base, index * 8));
  } else {
    put_number(out, SCRATCH_X, (uint32_t)index * 8);
    put(out, A64_LDR_X_X(reg, base, SCRATCH_X));
  }
}

/* The register that holds a caller's audio pointer. */
static int32_t audio(CODE *out, int32_t pointer, int32_t index) {
  if (pointer >= 0)
    return pointer;
  put_argument(out, SCRATCH_X, index);
  return SCRATCH_X;
}

/* How much a register saves. Going through memory costs most for a value that
   is written, since the next sample waits for it. */
static int32_t weight(const JIR_VALUE *value) {
  return value->uses + 2 * value->defs;
}

static int32_t take(const uint8_t *order, int32_t count, uint8_t *used) {
  for (int32_t r = 0; r < count; r++)
    if (!used[order[r]]) {
      used[order[r]] = 1;
      return order[r];
    }
  return -1;
}

/* Give registers to at most fpLimit and generalLimit values and pointers that
   outlive a sample, best ones first, and to every temporary from its first op
   to its last. Returns NULL, or the limit to lower for want of registers. */
static int32_t *try_allocate(JIR *ir, int32_t *pointers, int32_t *fpLimit,
                             int32_t *generalLimit) {
  uint8_t used[2][32] = {{0}};
  int32_t general = 0;
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const JIR_INSTR *in = &ir->code[i];
    pointers[i] = -1;
    if ((in->op == JIR_LOAD_INPUT || in->op == JIR_STORE_OUTPUT) &&
        in->rate == JIR_SAMPLE && general < *generalLimit) {
      pointers[i] = take(general_order, GENERAL_REGS, used[1]);
      general++;
    }
  }
  for (int32_t i = 0; i < ir->valueCount; i++)
    ir->values[i].reg = -1;
  for (int32_t isBool = 0; isBool < 2; isBool++) {
    int32_t left = isBool ? *generalLimit - general : *fpLimit;
    for (; left > 0; left--) {
      JIR_VALUE *best = NULL;
      for (int32_t i = 0; i < ir->valueCount; i++) {
        JIR_VALUE *value = &ir->values[i];
        if (value->kind != JIR_TEMPORARY && value->first >= 0 &&
            value->reg < 0 && !value->inMemory && value->isBool == isBool &&
            (best == NULL || weight(value) > weight(best)))
          best = value;
      }
      if (best == NULL)
        break;
      if (isBool)
        best->reg = take(general_order, GENERAL_REGS, used[1]);
      else if (ir->calls)
        best->reg = take(fp_order + FP_REGS - SAVED_FP_REGS, SAVED_FP_REGS,
                         used[0]);
      else
        best->reg = take(fp_order, FP_REGS, used[0]);
    }
  }
  int32_t begin = 0;
  for (int32_t at = 0; at < ir->codeCount; at++) {
    const JIR_INSTR *in = &ir->code[at];
    if (in->op == JIR_LOOP_BEGIN) {
      /* Audio pointers get what general registers are free for this loop. */
      begin = at;
      for (int32_t i = at + 1; ir->code[i].op != JIR_LOOP_END; i++) {
        if (ir->code[i].op != JIR_LOAD_AUDIO && ir->code[i].op != JIR_STORE_AUDIO)
          continue;
        int32_t j = at + 1;
        while (pointers[j] < 0 || ir->code[j].arg != ir->code[i].arg)
          if (++j >= i) break;
        pointers[i] = j < i ? pointers[j]
                            : take(general_order, GENERAL_REGS, used[1]);
      }
      continue;
    }
    if (in->op == JIR_LOOP_END) {
      for (int32_t i = begin + 1; i < at; i++) {
        const int32_t read[2] = {ir->code[i].a, ir->code[i].b};
        if (pointers[i] >= 0) used[1][pointers[i]] = 0;
        for (int32_t j = 0; j < 2; j++)
          if (read[j] >= 0 && ir->values[read[j]].kind == JIR_TEMPORARY &&
              ir->values[read[j]].last == at)
            used[0][ir->values[read[j]].reg] = 0;
      }
      continue;
    }
    const int32_t operands[4] = {in->a, in->b, in->c, in->dst};
    /* Inputs are read before the result is written, so a result can take the
       register of an input that ends here. */
    for (int32_t j = 0; j < 4; j++) {
      const JIR_VALUE *value = operands[j] < 0 ? NULL : &ir->values[operands[j]];
      if (value != NULL && value->kind == JIR_TEMPORARY && value->last == at &&
          value->first != at)
        used[value->isBool][value->reg] = 0;
    }
    JIR_VALUE *result = in->dst < 0 ? NULL : &ir->values[in->dst];
    if (result == NULL || result->kind != JIR_TEMPORARY || result->first != at)
      continue;
    result->reg = result->isBool ? take(general_order, GENERAL_REGS, used[1])
                                 : take(fp_order, FP_REGS, used[0]);
    if (result->reg < 0)
      return result->isBool ? generalLimit : fpLimit;
    if (result->last == at) /* nothing reads it */
      used[result->isBool][result->reg] = 0;
  }
  return NULL;
}

static int32_t allocate(JIR *ir, int32_t *pointers) {
  int32_t fpLimit = ir->calls ? SAVED_FP_REGS : FP_REGS;
  int32_t generalLimit = ir->calls ? 0 : GENERAL_REGS;
  int32_t *over;
  while ((over = try_allocate(ir, pointers, &fpLimit, &generalLimit)) != NULL)
    if (--*over < 0)
      return jit_ir_reject(ir, "an expression needs too many registers");
  return 1;
}

static int32_t condition(JIR_OP op) { /* false when either side is NaN,
                                         except for != */
  switch (op) {
  case JIR_GT: return A64_GT;
  case JIR_GE: return A64_GE;
  case JIR_LT: return A64_MI;
  case JIR_LE: return A64_LS;
  case JIR_EQ: return A64_EQ;
  default:     return A64_NE;
  }
}

/* Fields reached with one load must fit its scaled 12-bit offset. */
_Static_assert(offsetof(INSDS, pds) < 32768 && offsetof(INSDS, spin) < 32768 &&
               offsetof(INSDS, spout) < 32768 &&
               offsetof(INSDS, kcounter) < 32768 &&
               offsetof(INSDS, actflg) < 4096 && offsetof(UOPCODE, ip) < 32768,
               "instance fields are out of reach");

enum { SAVED_X = 19, SAVED_X_COUNT = 10,
       STACK_CALLS = 16 + SAVED_X_COUNT * 8, STACK_FP = SAVED_FP_REGS * 8 };

static void put_saves(CODE *out, int32_t fp, int32_t restore) {
  int32_t base = out->ir->calls ? STACK_CALLS : 0;
  int32_t size = base + (fp ? STACK_FP : 0);
  if (size == 0)
    return;
  if (!restore)
    put(out, A64_SUB_IMM(STACK, STACK, size));
  if (out->ir->calls) {
    put(out, restore ? A64_LDP_X(FRAME_POINTER, LINK_REGISTER, STACK, 0)
                     : A64_STP_X(FRAME_POINTER, LINK_REGISTER, STACK, 0));
    if (!restore)
      put(out, A64_ADD_IMM(FRAME_POINTER, STACK, 0));
    for (int32_t r = 0; r < SAVED_X_COUNT; r += 2) {
      int32_t x = SAVED_X + r, off = 16 + r * 8;
      put(out, restore ? A64_LDP_X(x, x + 1, STACK, off)
                       : A64_STP_X(x, x + 1, STACK, off));
    }
  }
  for (int32_t r = 0; fp && r < SAVED_FP_REGS; r += 2)
    put(out, restore ? A64_LDP_D(8 + r, 9 + r, STACK, base + r * 8)
                     : A64_STP_D(8 + r, 9 + r, STACK, base + r * 8));
  if (restore)
    put(out, A64_ADD_IMM(STACK, STACK, size));
}

/* What the interpreter does around each opcode. */
static void put_call(CODE *out, int32_t offset) {
  if (offset < 4096) {
    put(out, A64_ADD_IMM(OPCODE, LOCALS, offset));
  } else {
    put_number(out, SCRATCH_X, (uint32_t)offset);
    put(out, A64_ADD_X(OPCODE, LOCALS, SCRATCH_X));
  }
  put(out, A64_STR_X(OPCODE, INSTANCE, offsetof(INSDS, pds)));
  put(out, A64_LDR_X(SCRATCH_X, OPCODE, offsetof(OPDS, perf)));
  put(out, A64_MOV_X(0, ENGINE));
  put(out, A64_MOV_X(1, OPCODE));
  put(out, A64_BLR(SCRATCH_X));
  put_to(out, A64_CBNZ_W(0, 0), error_exit(out));
  if (out->ir->instr->opcode_info != NULL) { /* a UDO's instance can go */
    put(out, A64_LDR_X(SCRATCH_X, UDO, offsetof(UOPCODE, ip)));
    put_to(out, A64_CBZ_X(SCRATCH_X, 0), resume_exit(out));
  }
  put(out, A64_LDR_X(SCRATCH_X, INSTANCE, offsetof(INSDS, pds)));
  put(out, A64_CMP_X(SCRATCH_X, OPCODE));
  put_to(out, A64_B_COND(A64_NE, 0), resume_exit(out));
  put(out, A64_LDRB_W(SCRATCH_X, INSTANCE, offsetof(INSDS, actflg)));
  put_to(out, A64_CBZ_W(SCRATCH_X, 0), resume_exit(out));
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
    switch (in->op) {
    case JIR_LOAD_AUDIO:
      put(out, two ? A64_LDR_Q_X(d, pointer, INDEX)
                   : A64_LDR_D_X(d, pointer, INDEX));
      break;
    case JIR_STORE_AUDIO:
      put(out, two ? A64_STR_Q_X(a, pointer, INDEX)
                   : A64_STR_D_X(a, pointer, INDEX));
      break;
    case JIR_ADD:
      put(out, two ? A64_FADD_2D(d, a, b) : A64_FADD(d, a, b));
      break;
    case JIR_SUB:
      put(out, two ? A64_FSUB_2D(d, a, b) : A64_FSUB(d, a, b));
      break;
    case JIR_ABS:
      put(out, two ? A64_FABS_2D(d, a) : A64_FABS(d, a));
      break;
    case JIR_SQRT:
      put(out, two ? A64_FSQRT_2D(d, a) : A64_FSQRT(d, a));
      break;
    default:
      put(out, two ? A64_FMUL_2D(d, a, b) : A64_FMUL(d, a, b));
    }
  }
}

static void put_audio_loop(CODE *out, int32_t begin, const int32_t *pointers) {
  const JIR *ir = out->ir;
  int32_t frame = FRAME - out->shift;
  for (int32_t i = begin + 1; ir->code[i].op != JIR_LOOP_END; i++) {
    int32_t first = pointers[i] >= 0;
    for (int32_t j = begin + 1; j < i; j++)
      if (pointers[j] == pointers[i]) first = 0;
    if (first)
      put_address(out, pointers[i], &ir->values[ir->code[i].arg]);
  }
  put(out, A64_LDR_X(INDEX, frame, offsetof(JIT_FRAME, firstByte)));
  put(out, A64_LDR_X(LOOP_END, frame, offsetof(JIT_FRAME, endByte)));
  /* pairs, while index <= end - 16 */
  put(out, A64_SUB_IMM(LOOP_END, LOOP_END, 16));
  put(out, A64_CMP_X(INDEX, LOOP_END));
  size_t none = put_skip(out, A64_B_COND(A64_GT, 0));
  size_t loop = out->count;
  put_loop_body(out, begin, pointers, 1);
  put(out, A64_ADD_IMM(INDEX, INDEX, 16));
  put(out, A64_CMP_X(INDEX, LOOP_END));
  put_back(out, A64_LE, loop);
  end_skip(out, none);
  /* at most one more */
  put(out, A64_ADD_IMM(LOOP_END, LOOP_END, 16));
  put(out, A64_CMP_X(INDEX, LOOP_END));
  size_t even = put_skip(out, A64_B_COND(A64_GE, 0));
  put_loop_body(out, begin, pointers, 0);
  end_skip(out, even);
}

/* Zero from the offset in SCRATCH_X up to the one in SCRATCH_Y. */
static void put_zeros(CODE *out, int32_t pointer) {
  put(out, A64_CMP_X(SCRATCH_X, SCRATCH_Y));
  put(out, A64_B_COND(A64_HS, 4));
  put(out, A64_STR_XZR_X(pointer, SCRATCH_X));
  put(out, A64_ADD_IMM(SCRATCH_X, SCRATCH_X, 8));
  put(out, A64_B(-4));
}

static void put_clear_edges(CODE *out, const JIR_VALUE *value) {
  int32_t frame = FRAME - out->shift, pointer = LOOP_END;
  put(out, A64_LDR_X(SCRATCH_X, frame, offsetof(JIT_FRAME, edges)));
  size_t whole = put_skip(out, A64_CBZ_X(SCRATCH_X, 0));
  put_address(out, pointer, value);
  put(out, A64_MOVZ(SCRATCH_X, 0, 0));
  put(out, A64_LDR_X(SCRATCH_Y, frame, offsetof(JIT_FRAME, firstByte)));
  put_zeros(out, pointer);
  put(out, A64_LDR_X(SCRATCH_X, frame, offsetof(JIT_FRAME, endByte)));
  put(out, A64_LDR_X(SCRATCH_Y, frame, offsetof(JIT_FRAME, blockBytes)));
  put_zeros(out, pointer);
  end_skip(out, whole);
}

static void put_first_sample(CODE *out, int32_t d, const JIR_VALUE *value) {
  int32_t frame = FRAME - out->shift, pointer = LOOP_END;
  put(out, A64_FZERO(d));
  put(out, A64_LDR_X(SCRATCH_X, frame, offsetof(JIT_FRAME, firstByte)));
  put(out, A64_LDR_X(SCRATCH_Y, frame, offsetof(JIT_FRAME, endByte)));
  put(out, A64_CMP_X(SCRATCH_X, SCRATCH_Y));
  size_t empty = put_skip(out, A64_B_COND(A64_HS, 0));
  put_address(out, pointer, value);
  put(out, A64_LDR_D_X(d, pointer, SCRATCH_X));
  end_skip(out, empty);
}

/* The registers that must outlast a function that op i calls. */
static REGISTERS live_registers(const CODE *out, int32_t i,
                                const int32_t *pointers) {
  const JIR *ir = out->ir;
  REGISTERS live = {0, 0};
  if (!ir->calls) { /* otherwise these are in registers that calls preserve */
    for (int32_t r = FRAME; r <= STOP; r++)
      live.x |= 1u << (r - out->shift);
    live.x |= 1u << LINK_REGISTER;
  }
  for (int32_t j = 0; ir->shape == JIT_SAMPLE_LOOP && j < ir->codeCount; j++)
    if (pointers[j] >= 0)
      live.x |= 1u << pointers[j];
  for (int32_t j = 0; j < ir->valueCount; j++) {
    const JIR_VALUE *value = &ir->values[j];
    if (value->reg < 0 || !jit_ir_outlasts(value, i))
      continue;
    if (value->isBool)
      live.x |= 1u << value->reg;
    else if (value->reg < 8 || value->reg > 15)
      live.v |= 1u << value->reg;
  }
  return live;
}

static void put_maths(CODE *out, int32_t number, int32_t d, int32_t a,
                      REGISTERS live) {
  int32_t size = registers_size(live, 0);
  put_registers(out, live, 0, 0, 0);
  put(out, A64_FMOV(0, a));
  put_function(out, (uintptr_t)jit_functions[number].call);
  put(out, A64_FMOV(SCRATCH_D, 0));
  put_registers(out, live, 0, 0, 1);
  if (size > 0)
    put(out, A64_ADD_IMM(STACK, STACK, size));
  put(out, A64_FMOV(d, SCRATCH_D));
}

static int32_t is_array_op(const JIR_INSTR *in) {
  return in->op >= JIR_ARRAY_GET && in->op <= JIR_ARRAY_LENGTH;
}

/* Leave for the opcode if the last comparison came out like this. */
static void put_unusual(CODE *out, int32_t cond, int32_t i) {
  put_to(out, A64_B_COND(cond, 0), rare_label(out, i));
}

/* Compare an index with the size in SCRATCH_X, and leave it in reg. The value
   is in register fp, unless the index is a constant. */
static void put_index(CODE *out, int32_t i, int32_t reg, int32_t fixed,
                      int32_t fp) {
  if (fixed >= 0) {
    put(out, A64_MOVZ(reg, fixed, 0));
    put(out, A64_CMP_W(reg, SCRATCH_X));
    put_unusual(out, A64_GE, i);
  } else {
    put(out, A64_FCVTZS_W_D(reg, fp));
    put(out, A64_CMP_W(reg, SCRATCH_X));
    put(out, A64_CCMP_W0(reg, 8, A64_LT)); /* 8 is what less than sets */
    put_unusual(out, A64_LT, i);
  }
}

/* Copy as many bytes as SCRATCH_Y says, a multiple of 8. */
static void put_copy(CODE *out, int32_t to, int32_t from) {
  size_t loop = out->count;
  put(out, A64_SUBS_IMM(SCRATCH_Y, SCRATCH_Y, 16));
  size_t end = put_skip(out, A64_B_COND(A64_LT, 0));
  put(out, A64_LDR_Q_X(SCRATCH_A, from, SCRATCH_Y));
  put(out, A64_STR_Q_X(SCRATCH_A, to, SCRATCH_Y));
  put(out, A64_B((int64_t)loop - (int64_t)out->count));
  end_skip(out, end);
  put(out, A64_ADD_IMM(SCRATCH_Y, SCRATCH_Y, 8));
  size_t even = put_skip(out, A64_CBNZ_X(SCRATCH_Y, 0));
  put(out, A64_LDR_D(SCRATCH_A, from, 0));
  put(out, A64_STR_D(SCRATCH_A, to, 0));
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
  int32_t a = operand(out, in->a, SCRATCH_A, SCRATCH_X);
  int32_t b = operand(out, in->b, SCRATCH_B, SCRATCH_X);
  int32_t c = operand(out, in->c, SCRATCH_D, SCRATCH_X);
  int32_t d = result != NULL && result->reg >= 0 ? result->reg : SCRATCH_A;
  put_slot(out, array, slot);
  put(out, A64_LDR_W(SCRATCH_X, array, offsetof(ARRAYDAT, dimensions)));
  if (in->op == JIR_ARRAY_LENGTH) {
    put(out, A64_CMP_W_IMM(SCRATCH_X, in->fixed[0]));
    put_unusual(out, A64_LT, i);
    put(out, A64_LDR_X(SCRATCH_X, array, offsetof(ARRAYDAT, sizes)));
    put(out, A64_LDR_W(SCRATCH_X, SCRATCH_X, 4 * (in->fixed[0] - 1)));
    put(out, A64_SCVTF_D_W(d, SCRATCH_X));
  } else {
    put(out, A64_CMP_W_IMM(SCRATCH_X, in->dimensions));
    put_unusual(out, A64_NE, i);
    put(out, A64_LDR_X(SCRATCH_X, array, offsetof(ARRAYDAT, arrayType)));
    put_pointer(out, SCRATCH_Y, (uintptr_t)in->type);
    put(out, A64_CMP_X(SCRATCH_X, SCRATCH_Y));
    put_unusual(out, A64_NE, i);
    put(out, A64_LDR_W(SCRATCH_X, array, offsetof(ARRAYDAT, arrayMemberSize)));
    if (blocks) {
      put(out, A64_LDR_X(SCRATCH_Y, FRAME - out->shift,
                         offsetof(JIT_FRAME, blockBytes)));
      put(out, A64_CMP_X(SCRATCH_X, SCRATCH_Y));
    } else {
      put(out, A64_CMP_W_IMM(SCRATCH_X, sizeof(cs_float)));
    }
    put_unusual(out, A64_NE, i);
    if (!jit_ir_array_reads(in->op)) {
      put(out, A64_LDR_X(SCRATCH_X, array, offsetof(ARRAYDAT, storage)));
      put_to(out, A64_CBNZ_X(SCRATCH_X, 0), rare_label(out, i));
    }
    put(out, A64_LDR_X(SCRATCH_X, array, offsetof(ARRAYDAT, sizes)));
    put(out, A64_LDR_W(SCRATCH_X, SCRATCH_X, 0));
    put_index(out, i, SCRATCH_Y, in->fixed[0], b);
    if (in->dimensions == 2) {
      put(out, A64_LDR_X(SCRATCH_X, array, offsetof(ARRAYDAT, sizes)));
      put(out, A64_LDR_W(SCRATCH_X, SCRATCH_X, 4));
      put(out, A64_MUL_X(SCRATCH_Y, SCRATCH_Y, SCRATCH_X));
      put_index(out, i, array, in->fixed[1], c);
      put(out, A64_ADD_X(SCRATCH_Y, SCRATCH_Y, array));
      put_slot(out, array, slot);
    }
    put(out, A64_LDR_X(SCRATCH_X, array, offsetof(ARRAYDAT, allocated)));
    if (blocks) { /* its end, in bytes, must be within that */
      const int32_t frame = FRAME - out->shift;
      put(out, A64_ADD_IMM(SCRATCH_Y, SCRATCH_Y, 1));
      put(out, A64_LDR_X(array, frame, offsetof(JIT_FRAME, blockBytes)));
      put(out, A64_MUL_X(SCRATCH_Y, SCRATCH_Y, array));
      put(out, A64_CMP_X(SCRATCH_X, SCRATCH_Y));
      put_unusual(out, A64_LO, i);
      put_slot(out, array, slot);
      put(out, A64_LDR_X(SCRATCH_X, array, offsetof(ARRAYDAT, data)));
      put_to(out, A64_CBZ_X(SCRATCH_X, 0), rare_label(out, i));
      put(out, A64_ADD_X(SCRATCH_X, SCRATCH_X, SCRATCH_Y));
      put(out, A64_LDR_X(SCRATCH_Y, frame, offsetof(JIT_FRAME, blockBytes)));
      put(out, A64_SUB_X(SCRATCH_X, SCRATCH_X, SCRATCH_Y));
      if (in->op == JIR_ARRAY_GET_BLOCK) {
        put_slot(out, array, in->arg + (int32_t)offsetof(ARRAY_GET, out));
        put_copy(out, array, SCRATCH_X);
      } else {
        put_slot(out, array, in->arg + (int32_t)offsetof(ARRAY_SET, value));
        put_copy(out, SCRATCH_X, array);
      }
    } else {
      put(out, A64_CMP_X_LSR(SCRATCH_Y, SCRATCH_X, 3));
      put_unusual(out, A64_HS, i);
      put(out, A64_LDR_X(SCRATCH_X, array, offsetof(ARRAYDAT, data)));
      put_to(out, A64_CBZ_X(SCRATCH_X, 0), rare_label(out, i));
      put(out, in->op == JIR_ARRAY_GET
                   ? A64_LDR_D_LSL3(d, SCRATCH_X, SCRATCH_Y)
                   : A64_STR_D_LSL3(a, SCRATCH_X, SCRATCH_Y));
    }
  }
  if (result != NULL && result->reg < 0)
    put_local(out, result, d, 1);
  out->labels[rare_label(out, i) + 1] = out->count;
}

/* Call the opcode of array op i, which finds its operands in memory and
   leaves its result there. */
static void put_array_opcode(CODE *out, int32_t i, REGISTERS live) {
  const JIR_INSTR *in = &out->ir->code[i];
  const int32_t operands[3] = {in->a, in->b, in->c};
  const int32_t frame = FRAME - out->shift, size = registers_size(live, 0);
  for (int32_t j = 0; j < 3; j++) {
    const JIR_VALUE *value =
        operands[j] < 0 ? NULL : &out->ir->values[operands[j]];
    if (value != NULL && value->kind != JIR_CONSTANT && value->reg >= 0 &&
        value->defs > 0)
      put_local(out, value, value->reg, 1);
  }
  put_registers(out, live, 0, 0, 0);
  if (in->arg < 4096) {
    put(out, A64_ADD_IMM(SCRATCH_Y, LOCALS - out->shift, in->arg));
  } else {
    put_number(out, SCRATCH_Y, (uint32_t)in->arg);
    put(out, A64_ADD_X(SCRATCH_Y, LOCALS - out->shift, SCRATCH_Y));
  }
  put(out, A64_LDR_X(SCRATCH_X, frame, offsetof(JIT_FRAME, ip)));
  put(out, A64_STR_X(SCRATCH_Y, SCRATCH_X, offsetof(INSDS, pds)));
  put(out, A64_LDR_X(0, frame, offsetof(JIT_FRAME, csound)));
  put(out, A64_MOV_X(1, SCRATCH_Y));
  put(out, A64_LDR_X(SCRATCH_X, SCRATCH_Y, offsetof(OPDS, perf)));
  put(out, A64_BLR(SCRATCH_X));
  put(out, A64_MOV_X(SCRATCH_X, 0));
  put_registers(out, live, 0, 0, 1);
  if (size > 0)
    put(out, A64_ADD_IMM(STACK, STACK, size));
  put(out, A64_STR_W(SCRATCH_X, frame, offsetof(JIT_FRAME, error)));
  put_to(out, A64_CBNZ_W(SCRATCH_X, 0), failed_exit(out));
  if (in->dst >= 0 && out->ir->values[in->dst].reg >= 0)
    put_load(out, in->dst, out->ir->values[in->dst].reg);
}

/* The rare cases, out of the way after the rest of the code. */
static void put_rare_cases(CODE *out, const int32_t *pointers) {
  for (int32_t i = 0; i < out->ir->codeCount; i++) {
    const JIR_INSTR *in = &out->ir->code[i];
    if (in->op != JIR_CHECK_DIVISOR && !is_array_op(in))
      continue;
    REGISTERS live = live_registers(out, i, pointers);
    out->labels[rare_label(out, i)] = out->count;
    if (is_array_op(in)) {
      put_array_opcode(out, i, live);
    } else {
      put(out, A64_MOVZ(SCRATCH_X, 1, 0));
      put_warning(out, live, 0, FRAME - out->shift);
    }
    put_to(out, A64_B(0), rare_label(out, i) + 1);
  }
}

static void put_operation(CODE *out, int32_t i, const int32_t *pointers) {
  const JIR *ir = out->ir;
  const JIR_INSTR *in = &ir->code[i];
  const JIR_VALUE *result = in->dst >= 0 ? &ir->values[in->dst] : NULL;
  /* b first: loading it can need x16 */
  int32_t b = operand(out, in->b, SCRATCH_B, SCRATCH_Y);
  int32_t a = operand(out, in->a, SCRATCH_A, SCRATCH_X);
  int32_t d = result == NULL ? 0 : result->reg >= 0 ? result->reg
              : result->isBool ? SCRATCH_X : SCRATCH_A;
  switch (in->op) {
  case JIR_MOVE:
    if (result->reg < 0) d = a; /* store the source itself */
    else if (d != a) put(out, A64_FMOV(d, a));
    break;
  case JIR_ADD: put(out, A64_FADD(d, a, b)); break;
  case JIR_SUB: put(out, A64_FSUB(d, a, b)); break;
  case JIR_MUL: put(out, A64_FMUL(d, a, b)); break;
  case JIR_DIV: put(out, A64_FDIV(d, a, b)); break;
  case JIR_ABS: put(out, A64_FABS(d, a)); break;
  case JIR_SQRT: put(out, A64_FSQRT(d, a)); break;
  case JIR_FINITE_OR: /* a - a is NaN unless a is finite */
    put(out, A64_FSUB(SCRATCH_D, a, a));
    put(out, A64_FCMP(SCRATCH_D, SCRATCH_D));
    put(out, A64_FCSEL(d, a, b, A64_VC));
    break;
  case JIR_AND:
  case JIR_OR:
    put(out, A64_CMP_W0(a));
    put(out, in->op == JIR_AND ? A64_CCMP_W0(b, 4, A64_NE)
                               : A64_CCMP_W0(b, 0, A64_EQ));
    put(out, A64_CSET_W(d, A64_NE));
    break;
  case JIR_NOT:
    put(out, A64_CMP_W0(a));
    put(out, A64_CSET_W(d, A64_EQ));
    break;
  case JIR_FUNCTION:
    put_maths(out, in->arg, d, a, live_registers(out, i, pointers));
    break;
  case JIR_CHECK_DIVISOR:
    put(out, A64_FCMP_ZERO(a));
    put_to(out, A64_B_COND(A64_EQ, 0), rare_label(out, i));
    out->labels[rare_label(out, i) + 1] = out->count;
    break;
  case JIR_LOAD_INPUT: {
    int32_t from = audio(out, pointers[i], in->arg);
    put(out, in->rate == JIR_BLOCK
                 ? A64_LDR_D(d, from, 0)
                 : A64_LDR_D_LSL3(d, from, SAMPLE - out->shift));
    break;
  }
  case JIR_STORE_OUTPUT:
    put(out, A64_STR_D_LSL3(a, audio(out, pointers[i], in->arg),
                            SAMPLE - out->shift));
    break;
  case JIR_CALL: put_call(out, in->arg); break;
  case JIR_SPLAT: put(out, A64_DUP_2D(d, a)); break;
  case JIR_CLEAR_EDGES:
    put_clear_edges(out, &ir->values[in->arg]);
    break;
  case JIR_FIRST_SAMPLE:
    put_first_sample(out, d, &ir->values[in->arg]);
    break;
  case JIR_MAY_JUMP: break;
  case JIR_LABEL: out->labels[in->arg] = out->count; break;
  case JIR_JUMP: put_to(out, A64_B(0), in->arg); break;
  case JIR_JUMP_IF: put_to(out, A64_CBNZ_W(a, 0), in->arg); break;
  case JIR_JUMP_IF_NOT: put_to(out, A64_CBZ_W(a, 0), in->arg); break;
  default: /* comparison */
    put(out, A64_FCMP(a, b));
    put(out, A64_CSET_W(d, condition(in->op)));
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
  int32_t cond = condition(in->op);
  put(out, A64_FCMP(a, b));
  put_to(out, A64_B_COND(next->op == JIR_JUMP_IF ? cond : cond ^ 1, 0),
         next->arg);
  return 1;
}

static void put_frame_load(CODE *out, int32_t reg, size_t offset) {
  put(out, A64_LDR_X(reg - out->shift, FRAME - out->shift, offset));
}

static void put_code(CODE *out, const int32_t *pointers) {
  const JIR *ir = out->ir;
  int32_t sample = SAMPLE - out->shift, fp = 0;
  int32_t repeats = ir->shape == JIT_SAMPLE_LOOP;
  int32_t exits = ir->calls || ir->arrays;
  for (int32_t i = 0; i < ir->valueCount; i++)
    if (!ir->values[i].isBool && ir->values[i].reg >= 8 &&
        ir->values[i].reg <= 15)
      fp = 1;
  put_saves(out, fp, 0);
  if (ir->calls) {
    put(out, A64_MOV_X(FRAME, 0));
    put_frame_load(out, ENGINE, offsetof(JIT_FRAME, csound));
    put_frame_load(out, INSTANCE, offsetof(JIT_FRAME, ip));
    put_frame_load(out, UDO, offsetof(JIT_FRAME, udo));
    if (repeats)
      put_frame_load(out, SPIN_STEP, offsetof(JIT_FRAME, spinStep));
  }
  put_frame_load(out, LOCALS, offsetof(JIT_FRAME, lclbas));
  if (repeats) {
    put_frame_load(out, ARGS, offsetof(JIT_FRAME, ar));
    put_frame_load(out, SAMPLE, offsetof(JIT_FRAME, sample));
    put_frame_load(out, STOP, offsetof(JIT_FRAME, end));
  }
  for (int32_t i = 0; i < ir->valueCount; i++)
    if (ir->values[i].kind != JIR_TEMPORARY && ir->values[i].reg >= 0)
      put_load(out, i, ir->values[i].reg);
  for (int32_t i = 0; i < ir->codeCount; i++) {
    if (pointers[i] >= 0 && ir->code[i].op < JIR_CALL)
      put_argument(out, pointers[i], ir->code[i].arg);
    if (jit_ir_hoisted(ir, &ir->code[i]))
      put_operation(out, i, pointers);
  }

  size_t loop = out->count;
  if (repeats && ir->calls) {
    put(out, A64_LDR_X(SCRATCH_X, INSTANCE, offsetof(INSDS, kcounter)));
    put(out, A64_ADD_IMM(SCRATCH_X, SCRATCH_X, 1));
    put(out, A64_STR_X(SCRATCH_X, INSTANCE, offsetof(INSDS, kcounter)));
  }
  for (int32_t i = 0; i < ir->codeCount; i++) {
    if (jit_ir_hoisted(ir, &ir->code[i]))
      continue;
    if (ir->code[i].op == JIR_LOOP_BEGIN) {
      put_audio_loop(out, i, pointers);
      while (ir->code[i].op != JIR_LOOP_END) i++;
    } else if (is_array_op(&ir->code[i])) {
      put_array(out, i);
    } else if (put_compare_and_branch(out, i)) {
      i++;
    } else {
      put_operation(out, i, pointers);
    }
  }
  if (repeats && ir->calls) {
    put(out, A64_LDR_X(SCRATCH_X, INSTANCE, offsetof(INSDS, spout)));
    put(out, A64_ADD_IMM(SCRATCH_X, SCRATCH_X, sizeof(cs_float)));
    put(out, A64_STR_X(SCRATCH_X, INSTANCE, offsetof(INSDS, spout)));
    put(out, A64_LDR_X(SCRATCH_X, INSTANCE, offsetof(INSDS, spin)));
    put(out, A64_ADD_X(SCRATCH_X, SCRATCH_X, SPIN_STEP));
    put(out, A64_STR_X(SCRATCH_X, INSTANCE, offsetof(INSDS, spin)));
  }
  if (repeats) {
    put(out, A64_ADD_IMM(sample, sample, 1));
    put(out, A64_CMP_X(sample, STOP - out->shift));
    put_back(out, A64_LO, loop);
  }

  if (exits) { /* they meet with the status in SCRATCH_Z */
    int32_t frame = FRAME - out->shift;
    put(out, A64_MOVZ(SCRATCH_Z, JIT_DONE, 0));
    put(out, A64_B(5));
    out->labels[error_exit(out)] = out->count;
    put(out, A64_STR_W(0, frame, offsetof(JIT_FRAME, error)));
    out->labels[failed_exit(out)] = out->count;
    put(out, A64_MOVZ(SCRATCH_Z, JIT_ERROR, 0));
    put(out, A64_B(2));
    out->labels[resume_exit(out)] = out->count;
    put(out, A64_MOVZ(SCRATCH_Z, JIT_RESUME, 0));
    put(out, A64_STR_X(sample, frame, offsetof(JIT_FRAME, sample)));
  }
  for (int32_t i = 0; i < ir->valueCount; i++) {
    const JIR_VALUE *value = &ir->values[i];
    if (value->kind == JIR_MEMORY && value->defs > 0 && value->reg >= 0)
      put_local(out, value, value->reg, 1);
  }
  put(out, exits ? A64_MOV_X(0, SCRATCH_Z) : A64_MOVZ(0, JIT_DONE, 0));
  put_saves(out, fp, 1);
  put(out, A64_RET);
  put_rare_cases(out, pointers);

  if (out->count & 1)
    put(out, 0);
  for (int32_t i = 0; i < ir->valueCount; i++) {
    if (ir->values[i].kind != JIR_CONSTANT || ir->values[i].first < 0)
      continue;
    uint32_t words[2];
    memcpy(words, &ir->values[i].number, sizeof(words));
    out->labels[constant_label(out, i)] = out->count;
    put(out, words[0]);
    put(out, words[1]);
  }
}

uint32_t *jit_arm64_emit(CSOUND *csound, JIR *ir, size_t *count) {
  if (sizeof(cs_float) != 8) {
    jit_ir_reject(ir, "this build uses single precision");
    return NULL;
  }
  CODE out = {.csound = csound, .ir = ir, .shift = ir->calls ? 0 : LEAF_SHIFT};
  int32_t *pointers =
      csound->Calloc(csound, ((size_t)ir->codeCount + 1) * sizeof(int32_t));
  out.labels = csound->Calloc(
      csound, (size_t)rare_label(&out, ir->codeCount) * sizeof(size_t));
  if (allocate(ir, pointers))
    put_code(&out, pointers);
  csound->Free(csound, pointers);
  return finish_code(&out, count);
}
