/*
  jit_arm64_voices.c: arm64 code that runs a sample loop for several voices.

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

/* Each vector register holds the same value of two voices, and a bool as all
   ones or zeros. For each sample the body runs once for each pair of voices.
   What lives longer than that has a register or a place on the stack for each
   pair. x16, x17 and v29 to v31 are scratch, and x18 belongs to the system. */
enum { FRAMES = 0, SAMPLE = 1, STOP = 2, FIRST_POINTER = 3, POINTERS = 13,
       SCRATCH_X = 16, SCRATCH_Y = 17, LINK_REGISTER = 30,
       SCRATCH_A = 29, SCRATCH_B = 30, SCRATCH_D = 31, STACK = 31 };

enum { VECTORS = 29, SAVED_VECTORS = 8, MAX_PAIRS = 4, MAX_STACK = 4080 };
static const uint8_t vector_order[VECTORS] = {
    0,  1,  2,  3,  4,  5,  6,  7,  16, 17, 18, 19, 20, 21, 22,
    23, 24, 25, 26, 27, 28, 8,  9,  10, 11, 12, 13, 14, 15};

/* Where a value that outlives a sample is. */
typedef struct {
  int32_t reg[MAX_PAIRS]; /* reg[0] is -1 if it is on the stack */
  int32_t stack;          /* the first pair's place, in bytes */
} PLACE;

typedef struct {
  CODE code;
  int32_t pairs;
  PLACE *places;      /* by value */
  int32_t *pointers;  /* by op: which of the audio pointers its first voice
                         uses, or -1 */
  int32_t pointerCount;
  int32_t pointerStack; /* where those without a register are */
  int32_t stackSize;
} VOICES;

static int32_t constant_label(const VOICES *v, int32_t value) {
  return v->code.ir->labelCount * v->pairs + value;
}
/* Where op i goes to warn about a divisor of pair p. The next label is the way
   back. */
static int32_t warning_label(const VOICES *v, int32_t i, int32_t p) {
  const JIR *ir = v->code.ir;
  return constant_label(v, ir->valueCount) + 2 * (ir->codeCount * p + i);
}

static int32_t take(uint8_t *used) {
  for (int32_t r = 0; r < VECTORS; r++)
    if (!used[vector_order[r]]) {
      used[vector_order[r]] = 1;
      return vector_order[r];
    }
  return -1;
}

/* Give at most limit registers to values that outlive a sample, best ones
   first, and one to every temporary. Returns 0 if that leaves too few. */
static int32_t try_allocate(VOICES *v, int32_t limit) {
  JIR *ir = v->code.ir;
  uint8_t used[32] = {0};
  for (int32_t i = 0; i < ir->valueCount; i++) {
    ir->values[i].reg = -1;
    v->places[i].reg[0] = -1;
  }
  int32_t functions = 0;
  for (int32_t i = 0; i < ir->codeCount; i++)
    functions += ir->code[i].op == JIR_FUNCTION;
  while (limit > 0) {
    int32_t best = -1, most = 0;
    for (int32_t i = 0; i < ir->valueCount; i++) {
      const JIR_VALUE *value = &ir->values[i];
      /* the next sample waits for what is written, so that comes first */
      int32_t weight = value->uses + 2 * value->defs;
      if (value->kind != JIR_TEMPORARY && value->first >= 0 &&
          v->places[i].reg[0] < 0 && weight > most &&
          !jit_ir_is_rare(value, functions) &&
          (value->kind == JIR_CONSTANT ? 1 : v->pairs) <= limit) {
        best = i;
        most = weight;
      }
    }
    if (best < 0)
      break;
    int32_t constant = ir->values[best].kind == JIR_CONSTANT;
    for (int32_t p = 0; p < v->pairs; p++)
      v->places[best].reg[p] =
          constant && p > 0 ? v->places[best].reg[0] : take(used);
    limit -= constant ? 1 : v->pairs;
  }
  for (int32_t at = 0; at < ir->codeCount; at++) {
    const JIR_INSTR *in = &ir->code[at];
    const int32_t operands[4] = {in->a, in->b, in->c, in->dst};
    for (int32_t j = 0; j < 4; j++) {
      const JIR_VALUE *value = operands[j] < 0 ? NULL : &ir->values[operands[j]];
      if (value != NULL && value->kind == JIR_TEMPORARY && value->last == at &&
          value->first != at)
        used[value->reg] = 0;
    }
    JIR_VALUE *result = in->dst < 0 ? NULL : &ir->values[in->dst];
    if (result == NULL || result->kind != JIR_TEMPORARY || result->first != at)
      continue;
    if ((result->reg = take(used)) < 0)
      return 0;
    if (result->last == at)
      used[result->reg] = 0;
  }
  return 1;
}

static int32_t is_audio_op(const JIR *ir, const JIR_INSTR *in) {
  return (in->op == JIR_LOAD_INPUT || in->op == JIR_STORE_OUTPUT) &&
         !jit_ir_hoisted(ir, in);
}

static int32_t allocate(VOICES *v) {
  JIR *ir = v->code.ir;
  int32_t limit = VECTORS, size = 0;
  while (!try_allocate(v, limit))
    if (--limit < 0) {
      if (!jit_ir_demote(ir))
        return jit_ir_reject(ir, "an expression needs too many registers");
      limit = VECTORS;
    }
  for (int32_t i = 0; i < ir->valueCount; i++)
    if (ir->values[i].kind == JIR_MEMORY && ir->values[i].first >= 0 &&
        v->places[i].reg[0] < 0) {
      v->places[i].stack = size;
      size += v->pairs * 16;
    }
  for (int32_t i = 0; i < ir->codeCount; i++) {
    v->pointers[i] = -1;
    if (is_audio_op(ir, &ir->code[i])) {
      v->pointers[i] = v->pointerCount;
      v->pointerCount += 2 * v->pairs;
    }
  }
  v->pointerStack = size;
  if (v->pointerCount > POINTERS)
    size += (v->pointerCount - POINTERS) * 8;
  v->stackSize = (size + 15) & ~15;
  return v->stackSize <= MAX_STACK
             ? 1 : jit_ir_reject(ir, "it needs too much stack");
}

/* The register with an operand of this pair. */
static int32_t operand(VOICES *v, int32_t index, int32_t p, int32_t scratch) {
  if (index < 0)
    return 0;
  const JIR_VALUE *value = &v->code.ir->values[index];
  const PLACE *place = &v->places[index];
  if (value->kind == JIR_TEMPORARY)
    return value->reg;
  if (place->reg[0] >= 0)
    return place->reg[p];
  if (value->kind == JIR_CONSTANT)
    put_to(&v->code, A64_LDR_Q_LITERAL(scratch, 0), constant_label(v, index));
  else
    put(&v->code, A64_LDR_Q(scratch, STACK, place->stack + p * 16));
  return scratch;
}

/* The register with an audio pointer. */
static int32_t pointer(VOICES *v, int32_t number) {
  if (number < POINTERS)
    return FIRST_POINTER + number;
  put(&v->code, A64_LDR_X(SCRATCH_X, STACK,
                          v->pointerStack + (number - POINTERS) * 8));
  return SCRATCH_X;
}

/* Load or store a voice's variable, given its lclbas in base. Stores come
   after the loop, when STOP is free. */
static void put_variable(VOICES *v, const JIR_VALUE *value, int32_t t,
                         int32_t base, int32_t store) {
  CODE *out = &v->code;
  int32_t off = value->offset, index = store ? STOP : SCRATCH_X;
  if (off > (value->isBool ? 4095 * 4 : 4095 * 8)) {
    put_number(out, index, (uint32_t)off);
    if (value->isBool)
      put(out, store ? A64_STR_W_X(t, base, index)
                     : A64_LDR_W_X(t, base, index));
    else
      put(out, store ? A64_STR_D_X(t, base, index)
                     : A64_LDR_D_X(t, base, index));
  } else if (value->isBool) {
    put(out, store ? A64_STR_W(t, base, off) : A64_LDR_W(t, base, off));
  } else {
    put(out, store ? A64_STR_D(t, base, off) : A64_LDR_D(t, base, off));
  }
}

static int32_t frame_offset(int32_t voice, size_t field) {
  return voice * (int32_t)sizeof(JIT_FRAME) + (int32_t)field;
}

/* Have the place that a variable of this voice is counted from in SCRATCH_Y,
   where that of base *now is. */
static void put_base(VOICES *v, const JIR_VALUE *value, int32_t voice,
                     int32_t *now) {
  size_t field = value->base == 0
                     ? offsetof(JIT_FRAME, lclbas)
                     : offsetof(JIT_FRAME, bases) + (size_t)value->base * 8;
  if (*now != value->base)
    put(&v->code, A64_LDR_X(SCRATCH_Y, FRAMES, frame_offset(voice, field)));
  *now = value->base;
}

/* Put a voice's half of a value, which is in v31 or x16, in its place. */
static void put_in_place(VOICES *v, int32_t index, int32_t voice) {
  CODE *out = &v->code;
  const PLACE *place = &v->places[index];
  int32_t isBool = out->ir->values[index].isBool, half = voice & 1;
  int32_t reg = place->reg[voice / 2], stack = place->stack + voice * 8;
  if (place->reg[0] < 0)
    put(out, isBool ? A64_STR_X(SCRATCH_X, STACK, stack)
                    : A64_STR_D(SCRATCH_D, STACK, stack));
  else if (isBool)
    put(out, A64_INS_D_X(reg, half, SCRATCH_X));
  else
    put(out, half ? A64_INS_D1(reg, SCRATCH_D) : A64_FMOV(reg, SCRATCH_D));
}

/* Load what one voice needs. */
static void put_gather(VOICES *v, int32_t voice) {
  CODE *out = &v->code;
  const JIR *ir = out->ir;
  int32_t base = -1;
  for (int32_t i = 0; i < ir->valueCount; i++) {
    const JIR_VALUE *value = &ir->values[i];
    if (value->kind != JIR_MEMORY || value->first < 0)
      continue;
    put_base(v, value, voice, &base);
    put_variable(v, value, value->isBool ? SCRATCH_X : SCRATCH_D, SCRATCH_Y, 0);
    if (value->isBool) {
      put(out, A64_CMP_W0(SCRATCH_X));
      put(out, A64_CSETM_X(SCRATCH_X, A64_NE));
    }
    put_in_place(v, i, voice);
  }
  put(out, A64_LDR_X(SCRATCH_Y, FRAMES,
                     frame_offset(voice, offsetof(JIT_FRAME, ar))));
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const JIR_INSTR *in = &ir->code[i];
    int32_t hoisted = jit_ir_hoisted(ir, in);
    int32_t number = v->pointers[i] + voice, to = SCRATCH_X;
    if (!hoisted && v->pointers[i] < 0)
      continue;
    if (in->arg > 4095) {
      jit_ir_reject(out->ir, "it has too many arguments");
      return;
    }
    if (!hoisted && number < POINTERS)
      to = FIRST_POINTER + number;
    put(out, A64_LDR_X(to, SCRATCH_Y, in->arg * 8));
    if (hoisted) {
      put(out, A64_LDR_D(SCRATCH_D, SCRATCH_X, 0));
      put_in_place(v, in->dst, voice);
    } else if (number >= POINTERS) {
      put(out, A64_STR_X(SCRATCH_X, STACK,
                         v->pointerStack + (number - POINTERS) * 8));
    }
  }
}

/* Store what one voice has written. */
static void put_scatter(VOICES *v, int32_t voice) {
  CODE *out = &v->code;
  const JIR *ir = out->ir;
  int32_t half = voice & 1, base = -1;
  for (int32_t i = 0; i < ir->valueCount; i++) {
    const JIR_VALUE *value = &ir->values[i];
    const PLACE *place = &v->places[i];
    int32_t from = value->isBool ? SCRATCH_X : SCRATCH_D;
    if (value->kind != JIR_MEMORY || value->defs == 0)
      continue;
    put_base(v, value, voice, &base);
    if (place->reg[0] < 0)
      put(out, value->isBool
                   ? A64_LDR_X(from, STACK, place->stack + voice * 8)
                   : A64_LDR_D(from, STACK, place->stack + voice * 8));
    else if (value->isBool)
      put(out, A64_UMOV_X_D(from, place->reg[voice / 2], half));
    else if (half)
      put(out, A64_DUP_D1(from, place->reg[voice / 2]));
    else
      from = place->reg[voice / 2];
    if (value->isBool)
      put(out, A64_AND_W1(from, from));
    put_variable(v, value, from, SCRATCH_Y, 1);
  }
}

/* The registers that must outlast a function that op i calls for pair p. Calls
   preserve only half of any vector register. */
static REGISTERS live_registers(const VOICES *v, int32_t i, int32_t p) {
  const JIR *ir = v->code.ir;
  REGISTERS live = {1u << FRAMES | 1u << SAMPLE | 1u << STOP |
                    1u << LINK_REGISTER, 0};
  for (int32_t j = 0; j < v->pointerCount && j < POINTERS; j++)
    live.x |= 1u << (FIRST_POINTER + j);
  for (int32_t j = 0; j < ir->valueCount; j++) {
    const JIR_VALUE *value = &ir->values[j];
    if (value->kind == JIR_TEMPORARY) {
      if (value->reg >= 0 && jit_ir_outlasts(value, i))
        live.v |= 1u << value->reg;
    } else {
      /* the pairs before this one are done with the sample, and the ones after
         it have yet to begin */
      for (int32_t q = 0; v->places[j].reg[0] >= 0 && q < v->pairs; q++)
        if (q < p || !jit_ir_is_dead(ir, j, q == p ? i : -1))
          live.v |= 1u << v->places[j].reg[q];
    }
  }
  return live;
}

/* x16 = less than zero if a mask holds for any voice, or else zero */
static void put_any(CODE *out, int32_t mask) {
  put(out, A64_ADDP_D(SCRATCH_D, mask));
  put(out, A64_FMOV_X_D(SCRATCH_X, SCRATCH_D));
}

/* Op i for one voice after the other, of those where mask holds if it isn't
   -1. */
static void put_maths(VOICES *v, int32_t i, int32_t p, int32_t d, int32_t a,
                      int32_t mask) {
  enum { VALUES = 0, MASK = 16, SECOND = 32, ROOM = 48 };
  CODE *out = &v->code;
  const JIR_INSTR *in = &out->ir->code[i];
  const REGISTERS live = live_registers(v, i, p);
  size_t nobody = 0;
  if (mask >= 0) {
    put_any(out, mask);
    nobody = put_skip(out, A64_CBZ_X(SCRATCH_X, 0));
  }
  int32_t second = operand(v, in->c, p, SCRATCH_D);
  put_registers(out, live, 1, ROOM, 0);
  put(out, A64_STR_Q(a, STACK, VALUES));
  if (in->c >= 0)
    put(out, A64_STR_Q(second, STACK, SECOND));
  if (mask >= 0)
    put(out, A64_STR_Q(mask, STACK, MASK));
  for (int32_t half = 0; half < 2; half++) {
    size_t not = 0;
    if (mask >= 0) {
      put(out, A64_LDR_X(SCRATCH_X, STACK, MASK + half * 8));
      not = put_skip(out, A64_CBZ_X(SCRATCH_X, 0));
    }
    put(out, A64_LDR_D(0, STACK, VALUES + half * 8));
    if (in->c >= 0)
      put(out, A64_LDR_D(1, STACK, SECOND + half * 8));
    put_function(out, jit_function_address(in->arg));
    put(out, A64_STR_D(0, STACK, VALUES + half * 8));
    if (mask >= 0)
      end_skip(out, not);
  }
  put_registers(out, live, 1, ROOM, 1);
  put(out, A64_LDR_Q(d, STACK, VALUES));
  put(out, A64_ADD_IMM(STACK, STACK, ROOM + registers_size(live, 1)));
  if (mask >= 0)
    end_skip(out, nobody);
}

/* The rare case, out of the way after the rest of the code. */
static void put_warnings(VOICES *v) {
  CODE *out = &v->code;
  for (int32_t p = 0; p < v->pairs; p++)
    for (int32_t i = 0; i < out->ir->codeCount; i++) {
      if (out->ir->code[i].op != JIR_CHECK_DIVISOR)
        continue;
      out->labels[warning_label(v, i, p)] = out->count;
      put(out, A64_NEG_X(SCRATCH_X, SCRATCH_X));
      put_warning(out, live_registers(v, i, p), 1, FRAMES);
      put_to(out, A64_B(0), warning_label(v, i, p) + 1);
    }
}

static void put_operation(VOICES *v, int32_t i, int32_t p) {
  CODE *out = &v->code;
  const JIR *ir = out->ir;
  const JIR_INSTR *in = &ir->code[i];
  int32_t a = operand(v, in->a, p, SCRATCH_A);
  int32_t b = operand(v, in->b, p, SCRATCH_B);
  int32_t d = SCRATCH_D, inStack = 0;
  if (in->dst >= 0) {
    const PLACE *place = &v->places[in->dst];
    if (ir->values[in->dst].kind == JIR_TEMPORARY)
      d = ir->values[in->dst].reg;
    else if (place->reg[0] >= 0)
      d = place->reg[p];
    else
      inStack = 1;
  }
  switch (in->op) {
  case JIR_MOVE:
    if (inStack) d = a; /* store the source itself */
    else if (d != a) put(out, A64_ORR_V(d, a, a));
    break;
  case JIR_ADD: put(out, A64_FADD_2D(d, a, b)); break;
  case JIR_SUB: put(out, A64_FSUB_2D(d, a, b)); break;
  case JIR_MUL: put(out, A64_FMUL_2D(d, a, b)); break;
  case JIR_DIV: put(out, A64_FDIV_2D(d, a, b)); break;
  case JIR_ABS:
  case JIR_SQRT:
  case JIR_FLOOR:
  case JIR_CEIL:
  case JIR_ROUND:
  case JIR_TRUNC:
  case JIR_FRACTION: put_unary(out, in->op, 1, d, a); break;
  case JIR_POWER_OF_TWO: put(out, A64_SHL_52_2D(d, a)); break;
  case JIR_FINITE_OR: /* a - a is NaN unless a is finite */
    put(out, A64_FSUB_2D(SCRATCH_D, a, a));
    put(out, A64_FCMEQ_2D(SCRATCH_D, SCRATCH_D, SCRATCH_D));
    put(out, A64_BSL_V(SCRATCH_D, a, b));
    if (d != SCRATCH_D) put(out, A64_ORR_V(d, SCRATCH_D, SCRATCH_D));
    break;
  case JIR_GT: put(out, A64_FCMGT_2D(d, a, b)); break;
  case JIR_GE: put(out, A64_FCMGE_2D(d, a, b)); break;
  case JIR_LT: put(out, A64_FCMGT_2D(d, b, a)); break;
  case JIR_LE: put(out, A64_FCMGE_2D(d, b, a)); break;
  case JIR_EQ: put(out, A64_FCMEQ_2D(d, a, b)); break;
  case JIR_NE:
    put(out, A64_FCMEQ_2D(d, a, b));
    put(out, A64_NOT_V(d, d));
    break;
  case JIR_AND: put(out, A64_AND_V(d, a, b)); break;
  case JIR_OR: put(out, A64_ORR_V(d, a, b)); break;
  case JIR_AND_NOT: put(out, A64_BIC_V(d, a, b)); break;
  case JIR_NOT: put(out, A64_NOT_V(d, a)); break;
  case JIR_SELECT:
    if (inStack)
      operand(v, in->dst, p, d); /* the other voices keep this */
    put(out, A64_BIT_V(d, a, b));
    break;
  case JIR_FUNCTION:
    put_maths(v, i, p, d, a, in->b < 0 ? -1 : b);
    break;
  case JIR_CHECK_DIVISOR:
    put(out, A64_FCMEQ_ZERO_2D(SCRATCH_D, a));
    if (in->b >= 0)
      put(out, A64_AND_V(SCRATCH_D, SCRATCH_D, b));
    put_any(out, SCRATCH_D);
    put_to(out, A64_CBNZ_X(SCRATCH_X, 0), warning_label(v, i, p));
    out->labels[warning_label(v, i, p) + 1] = out->count;
    break;
  case JIR_LOAD_INPUT:
    for (int32_t half = 0; half < 2; half++) {
      int32_t from = pointer(v, v->pointers[i] + 2 * p + half);
      int32_t to = half ? SCRATCH_B : d;
      put(out, in->rate == JIR_BLOCK ? A64_LDR_D(to, from, 0)
                                     : A64_LDR_D_LSL3(to, from, SAMPLE));
    }
    put(out, A64_INS_D1(d, SCRATCH_B));
    break;
  case JIR_STORE_OUTPUT:
    put(out, A64_STR_D_LSL3(a, pointer(v, v->pointers[i] + 2 * p), SAMPLE));
    put(out, A64_DUP_D1(SCRATCH_D, a));
    put(out, A64_STR_D_LSL3(SCRATCH_D, pointer(v, v->pointers[i] + 2 * p + 1),
                            SAMPLE));
    break;
  case JIR_LABEL:
    out->labels[ir->labelCount * p + in->arg] = out->count;
    break;
  case JIR_JUMP_IF_NONE:
    put_any(out, a);
    put_to(out, A64_CBZ_X(SCRATCH_X, 0), ir->labelCount * p + in->arg);
    break;
  default: jit_ir_reject(out->ir, "an op has no code for several voices");
  }
  if (inStack)
    put(out, A64_STR_Q(d, STACK, v->places[in->dst].stack + p * 16));
}

static void put_saved_vectors(CODE *out, int32_t restore) {
  if (!restore)
    put(out, A64_SUB_IMM(STACK, STACK, SAVED_VECTORS * 8));
  for (int32_t r = 0; r < SAVED_VECTORS; r += 2)
    put(out, restore ? A64_LDP_D(8 + r, 9 + r, STACK, r * 8)
                     : A64_STP_D(8 + r, 9 + r, STACK, r * 8));
  if (restore)
    put(out, A64_ADD_IMM(STACK, STACK, SAVED_VECTORS * 8));
}

static void put_code(VOICES *v) {
  CODE *out = &v->code;
  const JIR *ir = out->ir;
  int32_t saves = 0;
  for (int32_t i = 0; i < ir->valueCount; i++) {
    saves |= ir->values[i].reg >= 8 && ir->values[i].reg <= 15;
    for (int32_t p = 0; v->places[i].reg[0] >= 0 && p < v->pairs; p++)
      saves |= v->places[i].reg[p] >= 8 && v->places[i].reg[p] <= 15;
  }
  if (saves)
    put_saved_vectors(out, 0);
  if (v->stackSize > 0)
    put(out, A64_SUB_IMM(STACK, STACK, v->stackSize));
  put(out, A64_LDR_X(SAMPLE, FRAMES, offsetof(JIT_FRAME, sample)));
  put(out, A64_LDR_X(STOP, FRAMES, offsetof(JIT_FRAME, end)));
  for (int32_t voice = 0; voice < 2 * v->pairs; voice++)
    put_gather(v, voice);
  for (int32_t i = 0; i < ir->valueCount; i++)
    if (ir->values[i].kind == JIR_CONSTANT && v->places[i].reg[0] >= 0)
      put_to(out, A64_LDR_Q_LITERAL(v->places[i].reg[0], 0),
             constant_label(v, i));

  size_t loop = out->count;
  for (int32_t p = 0; p < v->pairs; p++)
    for (int32_t i = 0; i < ir->codeCount; i++)
      if (!jit_ir_hoisted(ir, &ir->code[i]))
        put_operation(v, i, p);
  put(out, A64_ADD_IMM(SAMPLE, SAMPLE, 1));
  put(out, A64_CMP_X(SAMPLE, STOP));
  put_back(out, A64_LO, loop);

  for (int32_t voice = 0; voice < 2 * v->pairs; voice++)
    put_scatter(v, voice);
  if (v->stackSize > 0)
    put(out, A64_ADD_IMM(STACK, STACK, v->stackSize));
  if (saves)
    put_saved_vectors(out, 1);
  put(out, A64_RET);
  put_warnings(v);

  if (out->count & 1)
    put(out, 0);
  for (int32_t i = 0; i < ir->valueCount; i++) {
    if (ir->values[i].kind != JIR_CONSTANT || ir->values[i].first < 0)
      continue;
    uint32_t words[2];
    memcpy(words, &ir->values[i].number, sizeof(words));
    out->labels[constant_label(v, i)] = out->count;
    for (int32_t j = 0; j < 4; j++)
      put(out, words[j & 1]);
  }
}

int32_t jit_emit_voices(CSOUND *csound, JIR *ir, int32_t voices,
                        JIT_BYTES *code) {
  VOICES v = {.code = {.csound = csound, .ir = ir}, .pairs = voices / 2};
  size_t values = (size_t)ir->valueCount + 1;
  if (sizeof(cs_float) != 8) {
    jit_ir_reject(ir, "this build uses single precision");
    return 0;
  }
  v.places = csound->Calloc(csound, values * sizeof(PLACE));
  v.pointers =
      csound->Calloc(csound, ((size_t)ir->codeCount + 1) * sizeof(int32_t));
  v.code.labels = csound->Calloc(
      csound, (size_t)warning_label(&v, 0, v.pairs) * sizeof(size_t));
  if (allocate(&v))
    put_code(&v);
  csound->Free(csound, v.places);
  csound->Free(csound, v.pointers);
  return finish_code(&v.code, code);
}
