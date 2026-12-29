/*
  jit_x64_voices.c: x86-64 code that runs a sample loop for several notes at
  once, two in each vector register.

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

#include "jit_x64_code.h"

/* Each vector register holds the same value of two voices, and a bool as all
   ones or zeros. For each sample the body runs once for each pair of voices.
   What lives longer than that has a register or a place on the stack for each
   pair. FRAME points to the first of the frames, and SAMPLE counts. */
enum { BASE = SCRATCH_Y, POINTERS = 11, MAX_STACK = 16000 };
/* There are half as many vector registers as on arm64. With 8 voices, so much
   goes through memory that they hardly ever took less time than two groups of 4. */
enum { MOST_VOICES = 4 };
/* The first ones outlast calls. */
static const uint8_t pointer_order[POINTERS] = {
    X64_RBP, 13, 14, 15, X64_RSI, X64_RDI, X64_RCX, X64_RDX, 8, 9, SCRATCH_Z};

/* The stack, up from what a called function uses: values, audio pointers that
   have no register, and from work on, for calls, these and what is in registers.
   The stack pointer stays where it is. */
enum { VALUES = 0, MASK = 16, OTHER = 32, LIVE = 48,
       WORK_SIZE = LIVE + FP_REGS * 16 + (POINTERS + 1) / 2 * 16 };

typedef struct {
  CODE code;
  int32_t pairs;
  JIT_PLACE *places; /* by value */
  int32_t *pointers; /* by op: which of the audio pointers its first voice
                        uses, or -1 */
  int32_t pointerCount;
  int32_t pointerStack; /* where those without a register are */
  int32_t work;
} VOICES;

/* The IR's labels for each pair come after those that all code has. */
static int32_t pair_label(const VOICES *v, int32_t label, int32_t p) {
  const JIR *ir = v->code.ir;
  return label_count(ir) + ir->labelCount * p + label;
}
/* Where op i goes to warn about a divisor of pair p. The next label is the way
   back. */
static int32_t warning_label(const VOICES *v, int32_t i, int32_t p) {
  return pair_label(v, 0, v->pairs) + 2 * (v->code.ir->codeCount * p + i);
}

static int32_t allocate(VOICES *v, int32_t registers) {
  JIR *ir = v->code.ir;
  int32_t size = jit_allocate_voices(ir, fp_order, registers, v->pairs,
                                     v->places, v->pointers, &v->pointerCount);
  if (size < 0)
    return 0;
  size += CALLEE_SPACE;
  v->pointerStack = size;
  if (v->pointerCount > POINTERS)
    size += (v->pointerCount - POINTERS) * 8;
  v->work = (size + 15) & ~15;
  v->code.room = v->work + WORK_SIZE;
  return v->code.room <= MAX_STACK
             ? 1 : jit_ir_reject(ir, "it needs too much stack");
}

static X64_MEM in_stack(int32_t offset) { return x64_at(STACK, offset); }

/* A place on the stack for a pair */
static X64_MEM pair_place(const JIT_PLACE *place, int32_t p) {
  return in_stack(CALLEE_SPACE + place->stack + p * 16);
}
static X64_MEM voice_place(const JIT_PLACE *place, int32_t voice) {
  return in_stack(CALLEE_SPACE + place->stack + voice * 8);
}

/* Load or store a voice's half of a register. */
static void put_load_half(CODE *out, int32_t reg, int32_t half, X64_MEM mem) {
  put(out, half ? x64_load_high(reg, mem) : x64_load_sd(reg, mem));
}
static void put_store_half(CODE *out, X64_MEM mem, int32_t half, int32_t reg) {
  put(out, half ? x64_store_high(mem, reg) : x64_store_sd(mem, reg));
}

/* The register with an operand of this pair. */
static int32_t operand(VOICES *v, int32_t index, int32_t p, int32_t scratch) {
  CODE *out = &v->code;
  if (index < 0)
    return 0;
  const JIR_VALUE *value = &out->ir->values[index];
  const JIT_PLACE *place = &v->places[index];
  if (value->kind == JIR_TEMPORARY)
    return value->reg;
  if (place->reg[0] >= 0)
    return place->reg[p];
  if (value->kind == JIR_CONSTANT)
    put_to(out, x64_load_pd(scratch, x64_at(X64_NONE, 0)),
           jit_constant_label(out->ir, index));
  else
    put(out, x64_load_pd(scratch, pair_place(place, p)));
  return scratch;
}

/* The register with an audio pointer. */
static int32_t pointer(VOICES *v, int32_t number) {
  if (number < POINTERS)
    return pointer_order[number];
  put(&v->code, x64_load(1, SCRATCH_X,
                         in_stack(v->pointerStack + (number - POINTERS) * 8)));
  return SCRATCH_X;
}

/* A field of a voice's frame */
static X64_MEM voice_field(int32_t voice, size_t offset) {
  return in_frame((size_t)voice * sizeof(JIT_FRAME) + offset);
}

/* A voice's variable. Has the place that it is counted from in BASE, where that
   of base *now is. */
static X64_MEM variable(VOICES *v, const JIR_VALUE *value, int32_t voice,
                        int32_t *now) {
  size_t offset = value->base == 0
                      ? offsetof(JIT_FRAME, lclbas)
                      : offsetof(JIT_FRAME, bases) + (size_t)value->base * 8;
  if (*now != value->base)
    put(&v->code, x64_load(1, BASE, voice_field(voice, offset)));
  *now = value->base;
  return x64_at(BASE, value->offset);
}

/* Put a voice's half of a value, which is in this memory, in its place. */
static void put_in_place(VOICES *v, int32_t index, int32_t voice,
                         X64_MEM from) {
  CODE *out = &v->code;
  const JIT_PLACE *place = &v->places[index];
  if (place->reg[0] >= 0) {
    put_load_half(out, place->reg[voice / 2], voice & 1, from);
  } else {
    put(out, x64_load(1, SCRATCH_X, from));
    put(out, x64_store(1, voice_place(place, voice), SCRATCH_X));
  }
}

/* Load what one voice needs. Even voices come first, since loading the low half
   of a register clears the other. */
static void put_gather(VOICES *v, int32_t voice) {
  CODE *out = &v->code;
  const JIR *ir = out->ir;
  int32_t base = -1;
  for (int32_t i = 0; i < ir->valueCount; i++) {
    const JIR_VALUE *value = &ir->values[i];
    if (value->kind != JIR_MEMORY || value->first < 0)
      continue;
    X64_MEM mem = variable(v, value, voice, &base);
    if (value->isBool) { /* 0, or anything else */
      put(out, x64_load(0, SCRATCH_X, mem));
      put(out, x64_test(0, SCRATCH_X, SCRATCH_X));
      put(out, x64_setcc(X64_NE, SCRATCH_X));
      put(out, x64_movzx_byte(SCRATCH_X, SCRATCH_X));
      put(out, x64_neg(SCRATCH_X));
      mem = in_stack(v->work + VALUES);
      put(out, x64_store(1, mem, SCRATCH_X));
    }
    put_in_place(v, i, voice, mem);
  }
  put(out, x64_load(1, BASE, voice_field(voice, offsetof(JIT_FRAME, ar))));
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const JIR_INSTR *in = &ir->code[i];
    int32_t hoisted = jit_ir_hoisted(ir, in);
    int32_t number = v->pointers[i] + voice;
    if (!hoisted && v->pointers[i] < 0)
      continue;
    X64_MEM argument = x64_at(BASE, in->arg * 8);
    if (!hoisted && number < POINTERS) {
      put(out, x64_load(1, pointer_order[number], argument));
      continue;
    }
    put(out, x64_load(1, SCRATCH_X, argument));
    if (hoisted)
      put_in_place(v, in->dst, voice, x64_at(SCRATCH_X, 0));
    else
      put(out, x64_store(1, in_stack(v->pointerStack +
                                     (number - POINTERS) * 8), SCRATCH_X));
  }
}

/* Store what one voice has written. */
static void put_scatter(VOICES *v, int32_t voice) {
  CODE *out = &v->code;
  const JIR *ir = out->ir;
  int32_t half = voice & 1, base = -1;
  for (int32_t i = 0; i < ir->valueCount; i++) {
    const JIR_VALUE *value = &ir->values[i];
    const JIT_PLACE *place = &v->places[i];
    X64_MEM from = voice_place(place, voice);
    if (value->kind != JIR_MEMORY || value->defs == 0)
      continue;
    X64_MEM to = variable(v, value, voice, &base);
    if (place->reg[0] >= 0 && !value->isBool) {
      put_store_half(out, to, half, place->reg[voice / 2]);
      continue;
    }
    if (place->reg[0] >= 0) {
      from = in_stack(v->work + VALUES);
      put_store_half(out, from, half, place->reg[voice / 2]);
    }
    put(out, x64_load(1, SCRATCH_X, from));
    if (value->isBool)
      put(out, x64_alu_number(X64_AND_R, 0, SCRATCH_X, NULL, 1));
    put(out, x64_store(!value->isBool, to, SCRATCH_X));
  }
}

/* Save the registers that must outlast a function that op i calls for pair p and
   that it can change, or restore them. Leaves SCRATCH_X, SCRATCH_Y and the
   flags. */
static void put_live(VOICES *v, int32_t i, int32_t p, int32_t restore) {
  CODE *out = &v->code;
  uint32_t fp = jit_live_vectors(out->ir, v->places, v->pairs, i, p) &
                ~(uint32_t)SAVED_FP;
  int32_t at = v->work + LIVE;
  for (int32_t r = 0; r < 16; r++)
    if (fp >> r & 1) {
      put(out, restore ? x64_load_pd(r, in_stack(at))
                       : x64_store_pd(in_stack(at), r));
      at += 16;
    }
  for (int32_t j = 0; j < v->pointerCount && j < POINTERS; j++) {
    int32_t kept = 0;
    for (int32_t k = 0; k < SAVED; k++)
      kept |= pointer_order[j] == saved[k];
    if (kept)
      continue;
    put(out, restore ? x64_load(1, pointer_order[j], in_stack(at))
                     : x64_store(1, in_stack(at), pointer_order[j]));
    at += 8;
  }
}

/* Clear ZF if a mask holds for any voice. SCRATCH_X = a bit for each. */
static void put_any(CODE *out, int32_t mask) {
  put(out, x64_signs(SCRATCH_X, mask));
  put(out, x64_test(0, SCRATCH_X, SCRATCH_X));
}

/* Op i for one voice after the other, of those where mask holds if it isn't
   -1. */
static void put_maths(VOICES *v, int32_t i, int32_t p, int32_t d, int32_t a,
                      int32_t mask) {
  CODE *out = &v->code;
  const JIR_INSTR *in = &out->ir->code[i];
  size_t nobody = 0;
  if (mask >= 0) {
    put_any(out, mask);
    nobody = put_skip(out, x64_jcc(X64_E, 0));
  }
  int32_t second = operand(v, in->c, p, SCRATCH_D);
  put_live(v, i, p, 0);
  put(out, x64_store_pd(in_stack(v->work + VALUES), a));
  if (in->c >= 0)
    put(out, x64_store_pd(in_stack(v->work + OTHER), second));
  if (mask >= 0)
    put(out, x64_store_pd(in_stack(v->work + MASK), mask));
  for (int32_t half = 0; half < 2; half++) {
    size_t not = 0;
    X64_MEM value = in_stack(v->work + VALUES + half * 8);
    if (mask >= 0) {
      put(out, x64_load(0, SCRATCH_X, in_stack(v->work + MASK + half * 8)));
      put(out, x64_test(0, SCRATCH_X, SCRATCH_X));
      not = put_skip(out, x64_jcc(X64_E, 0));
    }
    put(out, x64_load_sd(0, value));
    if (in->c >= 0)
      put(out, x64_load_sd(1, in_stack(v->work + OTHER + half * 8)));
    put_function(out, jit_function_address(in->arg));
    put(out, x64_store_sd(value, 0));
    if (mask >= 0)
      end_skip(out, not);
  }
  put_live(v, i, p, 1);
  /* one load of both would have to wait for the stores */
  for (int32_t half = 0; half < 2; half++)
    put_load_half(out, d, half, in_stack(v->work + VALUES + half * 8));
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
      out->labels[warning_label(v, i, p)] = out->size;
      /* both voices, or one */
      put(out, x64_alu_number(X64_CMP_R, 0, SCRATCH_X, NULL, 3));
      put(out, x64_setcc(X64_E, SCRATCH_X));
      put(out, x64_movzx_byte(SCRATCH_X, SCRATCH_X));
      put_live(v, i, p, 0);
      put(out, x64_lea(SECOND, x64_at(SCRATCH_X, 1)));
      put(out, x64_load(1, FIRST, in_frame(offsetof(JIT_FRAME, csound))));
      put_function(out, (uintptr_t)jit_warn_zero_divisor);
      put_live(v, i, p, 1);
      put_to(out, x64_jmp(0), warning_label(v, i, p) + 1);
    }
}

/* Where to work out something that starts as a copy of from and then reads the
   other operand: d, unless that is where the other one is. */
static int32_t start(CODE *out, int32_t d, int32_t from, int32_t other) {
  int32_t to = d == other && d != from ? SCRATCH_D : d;
  put_move(out, to, from);
  return to;
}

/* d = whether a compares with b like this */
static void put_test(CODE *out, int32_t d, int32_t a, int32_t b,
                     X64_COMPARE how) {
  int32_t to = start(out, d, a, b);
  put(out, x64_compare_pd(to, b, how));
  put_move(out, d, to);
}

static void put_logic(CODE *out, X64_BITS op, int32_t d, int32_t a,
                      int32_t b) {
  int32_t to = start(out, d, a, b);
  put(out, x64_bits(op, to, b));
  put_move(out, d, to);
}

static void put_operation(VOICES *v, int32_t i, int32_t p) {
  CODE *out = &v->code;
  const JIR *ir = out->ir;
  const JIR_INSTR *in = &ir->code[i];
  int32_t a = operand(v, in->a, p, SCRATCH_A);
  int32_t b = operand(v, in->b, p, SCRATCH_B);
  int32_t d = SCRATCH_D, inStack = 0;
  if (in->dst >= 0) {
    const JIT_PLACE *place = &v->places[in->dst];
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
    else put_move(out, d, a);
    break;
  case JIR_ADD:
  case JIR_SUB:
  case JIR_MUL:
  case JIR_DIV: put_binary(out, in->op, 1, d, a, b); break;
  case JIR_ABS:
  case JIR_SQRT:
  case JIR_FLOOR:
  case JIR_CEIL:
  case JIR_ROUND:
  case JIR_TRUNC:
  case JIR_FRACTION: put_unary(out, in->op, 1, d, a); break;
  case JIR_POWER_OF_TWO:
    put_move(out, d, a);
    put(out, x64_shift_left_52(d));
    break;
  case JIR_FINITE_OR: /* a - a is NaN unless a is finite */
    put_move(out, SCRATCH_D, a);
    put(out, x64_pd(X64_SUB, SCRATCH_D, SCRATCH_D));
    put(out, x64_equal_pd(SCRATCH_D, SCRATCH_D));
    /* b, with the bits changed that differ in a where that is finite */
    put_move(out, SCRATCH_A, a);
    put(out, x64_bits(X64_XOR, SCRATCH_A, b));
    put(out, x64_bits(X64_AND, SCRATCH_A, SCRATCH_D));
    put(out, x64_bits(X64_XOR, SCRATCH_A, b));
    put_move(out, d, SCRATCH_A);
    break;
  case JIR_GT: put_test(out, d, b, a, X64_LESS); break;
  case JIR_GE: put_test(out, d, b, a, X64_LESS_EQUAL); break;
  case JIR_LT: put_test(out, d, a, b, X64_LESS); break;
  case JIR_LE: put_test(out, d, a, b, X64_LESS_EQUAL); break;
  case JIR_EQ: put_test(out, d, a, b, X64_EQUAL); break;
  case JIR_NE: put_test(out, d, a, b, X64_UNEQUAL); break;
  case JIR_AND: put_logic(out, X64_AND, d, a, b); break;
  case JIR_OR: put_logic(out, X64_OR, d, a, b); break;
  case JIR_AND_NOT: put_logic(out, X64_ANDN, d, b, a); break;
  case JIR_NOT:
    put_zero(out, SCRATCH_D);
    put(out, x64_equal_pd(SCRATCH_D, SCRATCH_D));
    put(out, x64_bits(X64_XOR, SCRATCH_D, a));
    put_move(out, d, SCRATCH_D);
    break;
  case JIR_SELECT: /* the other voices keep what they have */
    put_move(out, SCRATCH_D, a);
    if (inStack) {
      const X64_MEM now = pair_place(&v->places[in->dst], p);
      put(out, x64_bits_mem(X64_XOR, SCRATCH_D, now));
      put(out, x64_bits(X64_AND, SCRATCH_D, b));
      put(out, x64_bits_mem(X64_XOR, SCRATCH_D, now));
    } else {
      put(out, x64_bits(X64_XOR, SCRATCH_D, d));
      put(out, x64_bits(X64_AND, SCRATCH_D, b));
      put(out, x64_bits(X64_XOR, d, SCRATCH_D));
    }
    break;
  case JIR_FUNCTION:
    put_maths(v, i, p, d, a, in->b < 0 ? -1 : b);
    break;
  case JIR_CHECK_DIVISOR:
    put_zero(out, SCRATCH_D);
    put(out, x64_equal_pd(SCRATCH_D, a));
    if (in->b >= 0)
      put(out, x64_bits(X64_AND, SCRATCH_D, b));
    put_any(out, SCRATCH_D);
    put_to(out, x64_jcc(X64_NE, 0), warning_label(v, i, p));
    out->labels[warning_label(v, i, p) + 1] = out->size;
    break;
  case JIR_LOAD_INPUT:
    for (int32_t half = 0; half < 2; half++) {
      int32_t from = pointer(v, v->pointers[i] + 2 * p + half);
      put_load_half(out, d, half, in->rate == JIR_BLOCK
                                      ? x64_at(from, 0)
                                      : x64_indexed(from, SAMPLE, 3, 0));
    }
    break;
  case JIR_STORE_OUTPUT:
    for (int32_t half = 0; half < 2; half++)
      put_store_half(out,
                     x64_indexed(pointer(v, v->pointers[i] + 2 * p + half),
                                 SAMPLE, 3, 0), half, a);
    break;
  case JIR_LABEL: out->labels[pair_label(v, in->arg, p)] = out->size; break;
  case JIR_JUMP_IF_NONE:
    put_any(out, a);
    put_to(out, x64_jcc(X64_E, 0), pair_label(v, in->arg, p));
    break;
  default: jit_ir_reject(out->ir, "an op has no code for several voices");
  }
  if (inStack)
    put(out, x64_store_pd(pair_place(&v->places[in->dst], p), d));
}

/* Returns where the instructions end. */
static size_t put_code(VOICES *v) {
  CODE *out = &v->code;
  const JIR *ir = out->ir;
  put_saves(out, 0);
  put(out, x64_mov(1, FRAME, FIRST));
  put(out, x64_load(1, SAMPLE, in_frame(offsetof(JIT_FRAME, sample))));
  for (int32_t voice = 0; voice < 2 * v->pairs; voice++)
    put_gather(v, voice);
  for (int32_t i = 0; i < ir->valueCount; i++)
    if (ir->values[i].kind == JIR_CONSTANT && v->places[i].reg[0] >= 0)
      put_to(out, x64_load_pd(v->places[i].reg[0], x64_at(X64_NONE, 0)),
             jit_constant_label(ir, i));

  size_t loop = out->size;
  for (int32_t p = 0; p < v->pairs; p++)
    for (int32_t i = 0; i < ir->codeCount; i++)
      if (!jit_ir_hoisted(ir, &ir->code[i]))
        put_operation(v, i, p);
  put(out, x64_alu_number(X64_ADD_R, 1, SAMPLE, NULL, 1));
  put(out, x64_alu_mem(X64_CMP_R, 1, SAMPLE,
                       in_frame(offsetof(JIT_FRAME, end))));
  put_back(out, x64_jcc(X64_B, 0), loop);

  for (int32_t voice = 0; voice < 2 * v->pairs; voice++)
    put_scatter(v, voice);
  put_saves(out, 1);
  put(out, x64_ret());
  put_warnings(v);
  size_t end = out->size;
  put_constants(out, 2);
  return end;
}

int32_t jit_emit_voices(CSOUND *csound, JIR *ir, int32_t voices,
                        JIT_BYTES *code) {
  VOICES v = {.code = {.csound = csound, .ir = ir}, .pairs = voices / 2};
  CODE *out = &v.code;
  int32_t fractions = 0;
  size_t end = 0;
  if (sizeof(cs_float) != 8)
    return jit_ir_reject(ir, "this build uses single precision");
  if (voices > MOST_VOICES)
    return jit_ir_reject(ir, "there are too few registers for more voices");
  for (int32_t i = 0; i < ir->codeCount; i++)
    fractions |= ir->code[i].op == JIR_FRACTION;
  v.places = csound->Calloc(
      csound, ((size_t)ir->valueCount + 1) * sizeof(JIT_PLACE));
  v.pointers =
      csound->Calloc(csound, ((size_t)ir->codeCount + 1) * sizeof(int32_t));
  out->labels = csound->Calloc(
      csound, ((size_t)warning_label(&v, 0, v.pairs) + 1) * sizeof(size_t));
  if (allocate(&v, fractions ? FP_REGS - 1 : FP_REGS)) {
    out->savedFp = fractions ? 1u << SCRATCH_C : 0;
    for (int32_t i = 0; i < ir->valueCount; i++) {
      if (ir->values[i].reg >= 0)
        out->savedFp |= 1u << ir->values[i].reg;
      for (int32_t p = 0; v.places[i].reg[0] >= 0 && p < v.pairs; p++)
        out->savedFp |= 1u << v.places[i].reg[p];
    }
    out->savedFp &= SAVED_FP;
    end = put_code(&v);
  }
  csound->Free(csound, v.places);
  csound->Free(csound, v.pointers);
  return finish_code(out, end, code);
}
