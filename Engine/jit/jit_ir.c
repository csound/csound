/*
  jit_ir.c: build the JIT IR from a resolved UDO or instrument template.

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

#ifdef USE_JIT /* not in the Intel half of a universal macOS build */

#include "jit_ir.h"
#include "csound_standard_types.h"
#include "entry.h"
#include "interlocks.h"
#include "ugens6.h"
#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#elif defined(_M_ARM64)
#include <intrin.h>
#endif
#include <math.h>
#include <stdarg.h>
#include <stddef.h>

#define MAX_VALUES 16384

enum { KERNEL_BINARY, KERNEL_COMPARE, KERNEL_LOGIC, KERNEL_NOT, KERNEL_MATH,
       KERNEL_MATH2, KERNEL_POWER, KERNEL_UPDATE, KERNEL_MOVE, KERNEL_DOWNSAMP,
       KERNEL_INTERP, KERNEL_BRANCH };

/* log2 opcodes multiply a logarithm, which can differ from log2(). */
static cs_float log_base_2(cs_float x) { return LOG2(x); }

/* The opcode for audio looks for this first. A denormal can compare equal to
   zero where pow() would see it. */
static cs_float audio_power(cs_float x, cs_float y) {
  return y == FL(0.0) ? FL(1.0) : POWER(x, y);
}

/* With -ffast-math, a compiler that knows a number is -0 can use 0. So these go
   by the bits, and hide them from it. */
static cs_float minus_zero(void) {
  const volatile uint64_t hidden = (uint64_t)1 << 63;
  const uint64_t bits = hidden;
  cs_float value;
  memcpy(&value, &bits, sizeof(value));
  return value;
}

static int32_t is_minus_zero(cs_float value) {
  uint64_t bits;
  memcpy(&bits, &value, sizeof(bits));
  return bits == (uint64_t)1 << 63;
}

/* MOD, but dividing by zero gives that zero, which can be -0, or a denormal where
   those compare equal to 0. A compiler that sees b == 0 can use 0 for b. */
static cs_float mod_by_zero(cs_float a, cs_float b) {
  const volatile cs_float hidden = b;
  return b == FL(0.0) ? hidden : MOD(a, b);
}

enum { FN_SIN, FN_COS, FN_TAN, FN_ASIN, FN_ACOS, FN_ATAN, FN_SINH, FN_COSH,
       FN_TANH, FN_EXP, FN_LOG, FN_LOG10, FN_LOG2, FN_MOD, FN_MOD_BY_ZERO,
       FN_ATAN2, FN_POW, FN_AUDIO_POW };
const JIT_FUNCTION jit_functions[] = {
    [FN_SIN] = {"sin", SIN},
    [FN_COS] = {"cos", COS},
    [FN_TAN] = {"tan", TAN},
    [FN_ASIN] = {"asin", ASIN},
    [FN_ACOS] = {"acos", ACOS},
    [FN_ATAN] = {"atan", ATAN},
    [FN_SINH] = {"sinh", SINH},
    [FN_COSH] = {"cosh", COSH},
    [FN_TANH] = {"tanh", TANH},
    [FN_EXP] = {"exp", EXP},
    [FN_LOG] = {"log", LOG},
    [FN_LOG10] = {"log10", LOG10},
    [FN_LOG2] = {"log2", log_base_2},
    [FN_MOD] = {"mod", NULL, MOD},
    [FN_MOD_BY_ZERO] = {"mod_by_zero", NULL, mod_by_zero},
    [FN_ATAN2] = {"atan2", NULL, ATAN2},
    [FN_POW] = {"pow", NULL, POWER},
    [FN_AUDIO_POW] = {"audio_pow", NULL, audio_power},
};

/* Match resolved callbacks, not names, so an overload or a plugin opcode
   with a familiar name is never mistaken for one of these. */
static const struct {
  SUBR perf;
  int32_t kernel;
  JIR_OP op;
  JIR_RATE rate;
  int32_t function;
} kernels[] = {
    {(SUBR)addkk, KERNEL_BINARY, JIR_ADD, JIR_BLOCK},
    {(SUBR)subkk, KERNEL_BINARY, JIR_SUB, JIR_BLOCK},
    {(SUBR)mulkk, KERNEL_BINARY, JIR_MUL, JIR_BLOCK},
    {(SUBR)divkk, KERNEL_BINARY, JIR_DIV, JIR_BLOCK},
    {(SUBR)addak, KERNEL_BINARY, JIR_ADD, JIR_SAMPLE},
    {(SUBR)subak, KERNEL_BINARY, JIR_SUB, JIR_SAMPLE},
    {(SUBR)mulak, KERNEL_BINARY, JIR_MUL, JIR_SAMPLE},
    {(SUBR)divak, KERNEL_BINARY, JIR_DIV, JIR_SAMPLE},
    {(SUBR)addka, KERNEL_BINARY, JIR_ADD, JIR_SAMPLE},
    {(SUBR)subka, KERNEL_BINARY, JIR_SUB, JIR_SAMPLE},
    {(SUBR)mulka, KERNEL_BINARY, JIR_MUL, JIR_SAMPLE},
    {(SUBR)divka, KERNEL_BINARY, JIR_DIV, JIR_SAMPLE},
    {(SUBR)addaa, KERNEL_BINARY, JIR_ADD, JIR_SAMPLE},
    {(SUBR)subaa, KERNEL_BINARY, JIR_SUB, JIR_SAMPLE},
    {(SUBR)mulaa, KERNEL_BINARY, JIR_MUL, JIR_SAMPLE},
    {(SUBR)divaa, KERNEL_BINARY, JIR_DIV, JIR_SAMPLE},
    {(SUBR)addin, KERNEL_UPDATE, JIR_ADD, JIR_BLOCK},
    {(SUBR)subin, KERNEL_UPDATE, JIR_SUB, JIR_BLOCK},
    {(SUBR)mulin, KERNEL_UPDATE, JIR_MUL, JIR_BLOCK},
    {(SUBR)divin, KERNEL_UPDATE, JIR_DIV, JIR_BLOCK},
    {(SUBR)addinak, KERNEL_UPDATE, JIR_ADD, JIR_SAMPLE},
    {(SUBR)subinak, KERNEL_UPDATE, JIR_SUB, JIR_SAMPLE},
    {(SUBR)mulinak, KERNEL_UPDATE, JIR_MUL, JIR_SAMPLE},
    {(SUBR)divinak, KERNEL_UPDATE, JIR_DIV, JIR_SAMPLE},
    {(SUBR)addina, KERNEL_UPDATE, JIR_ADD, JIR_SAMPLE},
    {(SUBR)subina, KERNEL_UPDATE, JIR_SUB, JIR_SAMPLE},
    {(SUBR)mulina, KERNEL_UPDATE, JIR_MUL, JIR_SAMPLE},
    {(SUBR)divina, KERNEL_UPDATE, JIR_DIV, JIR_SAMPLE},
    {(SUBR)abs1, KERNEL_MATH, JIR_ABS, JIR_BLOCK},
    {(SUBR)absa, KERNEL_MATH, JIR_ABS, JIR_SAMPLE},
    {(SUBR)sqrt1, KERNEL_MATH, JIR_SQRT, JIR_BLOCK},
    {(SUBR)sqrta, KERNEL_MATH, JIR_SQRT, JIR_SAMPLE},
    {(SUBR)sin1, KERNEL_MATH, JIR_FUNCTION, JIR_BLOCK, FN_SIN},
    {(SUBR)sina, KERNEL_MATH, JIR_FUNCTION, JIR_SAMPLE, FN_SIN},
    {(SUBR)cos1, KERNEL_MATH, JIR_FUNCTION, JIR_BLOCK, FN_COS},
    {(SUBR)cosa, KERNEL_MATH, JIR_FUNCTION, JIR_SAMPLE, FN_COS},
    {(SUBR)tan1, KERNEL_MATH, JIR_FUNCTION, JIR_BLOCK, FN_TAN},
    {(SUBR)tana, KERNEL_MATH, JIR_FUNCTION, JIR_SAMPLE, FN_TAN},
    {(SUBR)asin1, KERNEL_MATH, JIR_FUNCTION, JIR_BLOCK, FN_ASIN},
    {(SUBR)asina, KERNEL_MATH, JIR_FUNCTION, JIR_SAMPLE, FN_ASIN},
    {(SUBR)acos1, KERNEL_MATH, JIR_FUNCTION, JIR_BLOCK, FN_ACOS},
    {(SUBR)acosa, KERNEL_MATH, JIR_FUNCTION, JIR_SAMPLE, FN_ACOS},
    {(SUBR)atan1, KERNEL_MATH, JIR_FUNCTION, JIR_BLOCK, FN_ATAN},
    {(SUBR)atana, KERNEL_MATH, JIR_FUNCTION, JIR_SAMPLE, FN_ATAN},
    {(SUBR)sinh1, KERNEL_MATH, JIR_FUNCTION, JIR_BLOCK, FN_SINH},
    {(SUBR)sinha, KERNEL_MATH, JIR_FUNCTION, JIR_SAMPLE, FN_SINH},
    {(SUBR)cosh1, KERNEL_MATH, JIR_FUNCTION, JIR_BLOCK, FN_COSH},
    {(SUBR)cosha, KERNEL_MATH, JIR_FUNCTION, JIR_SAMPLE, FN_COSH},
    {(SUBR)tanh1, KERNEL_MATH, JIR_FUNCTION, JIR_BLOCK, FN_TANH},
    {(SUBR)tanha, KERNEL_MATH, JIR_FUNCTION, JIR_SAMPLE, FN_TANH},
    {(SUBR)exp01, KERNEL_MATH, JIR_FUNCTION, JIR_BLOCK, FN_EXP},
    {(SUBR)expa, KERNEL_MATH, JIR_FUNCTION, JIR_SAMPLE, FN_EXP},
    {(SUBR)log01, KERNEL_MATH, JIR_FUNCTION, JIR_BLOCK, FN_LOG},
    {(SUBR)loga, KERNEL_MATH, JIR_FUNCTION, JIR_SAMPLE, FN_LOG},
    {(SUBR)log101, KERNEL_MATH, JIR_FUNCTION, JIR_BLOCK, FN_LOG10},
    {(SUBR)log10a, KERNEL_MATH, JIR_FUNCTION, JIR_SAMPLE, FN_LOG10},
    {(SUBR)log21, KERNEL_MATH, JIR_FUNCTION, JIR_BLOCK, FN_LOG2},
    {(SUBR)log2a, KERNEL_MATH, JIR_FUNCTION, JIR_SAMPLE, FN_LOG2},
    {(SUBR)int1_floor, KERNEL_MATH, JIR_FLOOR, JIR_BLOCK},
    {(SUBR)int1a_floor, KERNEL_MATH, JIR_FLOOR, JIR_SAMPLE},
    {(SUBR)int1_ceil, KERNEL_MATH, JIR_CEIL, JIR_BLOCK},
    {(SUBR)int1a_ceil, KERNEL_MATH, JIR_CEIL, JIR_SAMPLE},
#ifdef USE_LRINT /* without it, round can take halves away from zero */
    {(SUBR)int1_round, KERNEL_MATH, JIR_ROUND, JIR_BLOCK},
    {(SUBR)int1a_round, KERNEL_MATH, JIR_ROUND, JIR_SAMPLE},
#endif
    {(SUBR)int1, KERNEL_MATH, JIR_TRUNC, JIR_BLOCK},
    {(SUBR)int1a, KERNEL_MATH, JIR_TRUNC, JIR_SAMPLE},
    {(SUBR)frac1, KERNEL_MATH, JIR_FRACTION, JIR_BLOCK},
    {(SUBR)frac1a, KERNEL_MATH, JIR_FRACTION, JIR_SAMPLE},
    {(SUBR)modkk, KERNEL_MATH2, JIR_FUNCTION, JIR_BLOCK, FN_MOD},
    {(SUBR)modak, KERNEL_MATH2, JIR_FUNCTION, JIR_SAMPLE, FN_MOD},
    {(SUBR)modka, KERNEL_MATH2, JIR_FUNCTION, JIR_SAMPLE, FN_MOD},
    {(SUBR)modaa, KERNEL_MATH2, JIR_FUNCTION, JIR_SAMPLE, FN_MOD},
    {(SUBR)atan21, KERNEL_MATH2, JIR_FUNCTION, JIR_BLOCK, FN_ATAN2},
    {(SUBR)atan2aa, KERNEL_MATH2, JIR_FUNCTION, JIR_SAMPLE, FN_ATAN2},
    {(SUBR)ipow, KERNEL_POWER, JIR_FUNCTION, JIR_BLOCK, FN_POW},
    {(SUBR)apow, KERNEL_POWER, JIR_FUNCTION, JIR_SAMPLE, FN_AUDIO_POW},
    {(SUBR)gt, KERNEL_COMPARE, JIR_GT, JIR_BLOCK},
    {(SUBR)ge, KERNEL_COMPARE, JIR_GE, JIR_BLOCK},
    {(SUBR)lt, KERNEL_COMPARE, JIR_LT, JIR_BLOCK},
    {(SUBR)le, KERNEL_COMPARE, JIR_LE, JIR_BLOCK},
    {(SUBR)eq, KERNEL_COMPARE, JIR_EQ, JIR_BLOCK},
    {(SUBR)ne, KERNEL_COMPARE, JIR_NE, JIR_BLOCK},
    {(SUBR)and, KERNEL_LOGIC, JIR_AND, JIR_BLOCK},
    {(SUBR)or, KERNEL_LOGIC, JIR_OR, JIR_BLOCK},
    {(SUBR)b_not, KERNEL_NOT, JIR_NOT, JIR_BLOCK},
    {(SUBR)assign, KERNEL_MOVE, JIR_MOVE, JIR_BLOCK},
    {(SUBR)minit, KERNEL_MOVE, JIR_MOVE, JIR_BLOCK},
    {(SUBR)laassign, KERNEL_MOVE, JIR_MOVE, JIR_SAMPLE},
    {(SUBR)gaassign, KERNEL_MOVE, JIR_MOVE, JIR_SAMPLE},
    {(SUBR)upsamp, KERNEL_MOVE, JIR_MOVE, JIR_SAMPLE},
    {(SUBR)downsamp, KERNEL_DOWNSAMP, JIR_MOVE, JIR_BLOCK},
    {(SUBR)interp, KERNEL_INTERP, JIR_ADD, JIR_SAMPLE},
    {(SUBR)kgoto, KERNEL_BRANCH, JIR_JUMP, JIR_BLOCK},
    {(SUBR)kcgoto, KERNEL_BRANCH, JIR_JUMP_IF, JIR_BLOCK},
    {(SUBR)kngoto, KERNEL_BRANCH, JIR_JUMP_IF_NOT, JIR_BLOCK},
};

int32_t jit_ir_reject(JIR *ir, const char *format, ...) {
  va_list args;
  if (ir->reason[0] == '\0') { /* keep the first reason */
    va_start(args, format);
    vsnprintf(ir->reason, sizeof(ir->reason), format, args);
    va_end(args);
  }
  return 0;
}

static void *grow(CSOUND *csound, void *data, int32_t count, int32_t *space,
                  size_t size) {
  if (count < *space)
    return data;
  *space = *space ? *space * 2 : 32;
  return csound->ReAlloc(csound, data, (size_t)*space * size);
}

static int32_t add_value(CSOUND *csound, JIR *ir, JIR_KIND kind,
                         int32_t isBool, const char *name) {
  if (ir->valueCount == MAX_VALUES)
    jit_ir_reject(ir, "too many values");
  ir->values = grow(csound, ir->values, ir->valueCount, &ir->valueSpace,
                    sizeof(JIR_VALUE));
  JIR_VALUE *value = &ir->values[ir->valueCount];
  memset(value, 0, sizeof(*value));
  value->kind = kind;
  value->isBool = isBool;
  value->slot = -1;
  value->name = name;
  value->first = value->last = value->reg = -1;
  return ir->valueCount++;
}

static void emit(CSOUND *csound, JIR *ir, JIR_OP op, JIR_RATE rate,
                 int32_t dst, int32_t a, int32_t b, int32_t arg) {
  ir->code = grow(csound, ir->code, ir->codeCount, &ir->codeSpace,
                  sizeof(JIR_INSTR));
  ir->code[ir->codeCount++] =
      (JIR_INSTR){.op = op, .rate = rate, .dst = dst, .a = a, .b = b,
                  .arg = arg, .base = ir->base, .c = -1};
}

static int32_t constant_value(CSOUND *csound, JIR *ir, cs_float number) {
  for (int32_t i = 0; i < ir->valueCount; i++)
    if (ir->values[i].kind == JIR_CONSTANT &&
        !memcmp(&ir->values[i].number, &number, sizeof(number)))
      return i;
  int32_t value = add_value(csound, ir, JIR_CONSTANT, 0, NULL);
  ir->values[value].number = number;
  return value;
}

/* The number of a new base. The first, 0, is lclbas. */
static int32_t add_base(CSOUND *csound, JIR *ir, JIT_BASE_KIND kind,
                        int32_t from, int32_t offset) {
  if (ir->baseCount == 0)
    ir->baseCount = 1;
  ir->bases = grow(csound, ir->bases, ir->baseCount, &ir->baseSpace,
                   sizeof(JIT_BASE));
  if (ir->baseCount > JIT_MAX_BASES) {
    jit_ir_reject(ir, "it inlines too much");
    return 0;
  }
  ir->bases[ir->baseCount] =
      (JIT_BASE){.kind = kind, .from = from, .offset = offset};
  return ir->baseCount++;
}

/* Put a value at this offset in the memory of the body it belongs to. */
static void place_value(CSOUND *csound, JIR *ir, int32_t value,
                        int32_t offset) {
  enum { REACH = 4096 * 4 }; /* of one load of any type, in all backends */
  int32_t base = ir->base, start = offset - offset % REACH;
  if (base != 0 && start > 0) {
    base = 1;
    while (base < ir->baseCount && (ir->bases[base].kind != JIT_BASE_OFFSET ||
                                    ir->bases[base].from != ir->base ||
                                    ir->bases[base].offset != start))
      base++;
    if (base == ir->baseCount)
      base = add_base(csound, ir, JIT_BASE_OFFSET, ir->base, start);
    offset -= start;
  }
  ir->values[value].base = base;
  ir->values[value].offset = offset;
}

/* A place at a fixed offset from lclbas. */
static int32_t memory_value(CSOUND *csound, JIR *ir, int32_t offset,
                            int32_t isBool, const char *name) {
  for (int32_t i = 0; i < ir->valueCount; i++)
    if (ir->values[i].kind == JIR_MEMORY && !ir->values[i].shared &&
        ir->values[i].offset == offset && ir->values[i].base == ir->base)
      return i;
  int32_t value = add_value(csound, ir, JIR_MEMORY, isBool, name);
  place_value(csound, ir, value, offset);
  return value;
}

/* The entry for this variable or p-field in the table, which has room for
   every argument. */
static JIR_NAME *find_name(JIR *ir, const void *key) {
  size_t at = (size_t)(((uint64_t)(uintptr_t)key * 0x9E3779B97F4A7C15u) >> 32);
  while (ir->names[at &= ir->nameMask].key != key) {
    if (ir->names[at].key == NULL) {
      ir->names[at].key = key;
      ir->names[at].value = -1;
      break;
    }
    at++;
  }
  return &ir->names[at];
}

/* How an opcode uses its arguments */
enum { READS = 0, WRITES = 1, REFERS = 2 };

static void count_names(JIR *ir, const ARG *arg, int32_t io, int32_t outside,
                        int32_t written, int32_t initial, int32_t counts) {
  for (; arg != NULL; arg = arg->next)
    if ((arg->type == ARG_LOCAL || arg->type == ARG_GLOBAL) &&
        arg->argPtr != NULL) {
      JIR_NAME *name = find_name(ir, arg->argPtr);
      name->count += counts;
      name->io |= io;
      name->outside |= outside;
      name->written |= written;
      name->initial |= initial;
    }
}

/* Whether the init pass can read the inputs of an opcode, or later through a
   pointer that it leaves. */
static int32_t reads_at_init(const JIR *ir, const TEXT *op) {
  const OENTRY *entry = op->oentry;
  const OPCODINFO *udo = entry->useropinfo;
  if (!strcmp(entry->opname, "xin"))
    return 0;
  if (!strcmp(entry->opname, "xout"))
    udo = ir->instr->opcode_info;
  else if (udo == NULL)
    return entry->init != NULL || entry_perf(entry) == NULL;
  else if (udo->newStyle)
    return 1; /* its body can have the variable itself */
  /* these take what is k at init too if its type is K */
  return udo == NULL || strchr(udo->intypes, 'K') != NULL ||
         strchr(udo->outtypes, 'K') != NULL;
}

/* Whether there can be inline code for this opcode that falls back on the
   opcode itself, which then finds the variables by its own pointers. */
static int32_t can_fall_back(CSOUND *csound, const TEXT *op) {
  const SUBR perf = entry_perf(op->oentry);
  return perf == (SUBR)array_get || perf == (SUBR)array_set ||
         perf == (SUBR)tablength || perf == (SUBR)ipow ||
         perf == (SUBR)apow || jit_sample_access(csound, op) != JIR_CALL;
}

static void mark_reached(JIR *ir, const ARG *arg) {
  for (; arg != NULL; arg = arg->next)
    if (arg->type == ARG_LOCAL && arg->argPtr != NULL)
      find_name(ir, arg->argPtr)->reached = 1;
}

/* Whether the code performs this opcode of ir->instr, which has this number. */
static int32_t op_performs(const JIR *ir, const TEXT *op, int32_t at) {
  return ir->performs != NULL ? ir->performs[at]
                              : entry_perf(op->oentry) != NULL;
}

/* Note how often the body names each variable, and which ones xin and xout
   name. */
static void collect_names(CSOUND *csound, JIR *ir, int32_t from, int32_t to) {
  size_t arguments = 0, size = 16;
  int32_t at = 0;
  for (const OPTXT *op = ir->instr->nxtop; op != NULL; op = op->nxtop) {
    for (const ARG *arg = op->t.inArgs; arg != NULL; arg = arg->next)
      arguments++;
    for (const ARG *arg = op->t.outArgs; arg != NULL; arg = arg->next)
      arguments++;
  }
  while (size < 2 * arguments)
    size *= 2;
  ir->names = csound->Calloc(csound, size * sizeof(JIR_NAME));
  ir->nameMask = size - 1;
  for (const OPTXT *op = ir->instr->nxtop; op != NULL; op = op->nxtop, at++) {
    const OPCODINFO *udo = op->t.oentry->useropinfo;
    int32_t outside = at < from || at >= to;
    int32_t xin = !strcmp(op->t.oentry->opname, "xin");
    int32_t io = xin || !strcmp(op->t.oentry->opname, "xout");
    count_names(ir, op->t.inArgs, io, outside,
                udo != NULL && udo->newStyle ? REFERS : READS,
                reads_at_init(ir, &op->t), 1);
    /* What only the init pass writes in an inlined body doesn't count, as the
       names are there to tell who reads a variable. */
    count_names(ir, op->t.outArgs, io, outside, xin ? READS : WRITES, 0,
                ir->depth == 0 || io || op_performs(ir, &op->t, at));
    if (ir->depth > 0 && op_performs(ir, &op->t, at) &&
        can_fall_back(csound, &op->t)) {
      mark_reached(ir, op->t.inArgs);
      mark_reached(ir, op->t.outArgs);
    }
  }
}

/* A binding for the pointer at slot. Its own leader is -1 here. */
static void add_binding(CSOUND *csound, JIR *ir, int32_t slot, int32_t base,
                        int32_t offset, int32_t leader) {
  ir->bindings = grow(csound, ir->bindings, ir->bindingCount,
                      &ir->bindingSpace, sizeof(JIT_BINDING));
  ir->bindings[ir->bindingCount] = (JIT_BINDING){
      .slot = slot, .offset = offset,
      .leader = leader < 0 ? ir->bindingCount : leader,
      .slotBase = ir->base, .base = base};
  ir->bindingCount++;
}

/* Record that the pointer at slot leads to this value. Each slot is bound
   once, since each argument is lowered once. */
static void bind_value(CSOUND *csound, JIR *ir, int32_t value, int32_t slot) {
  JIR_VALUE *v = &ir->values[value];
  if (v->shared && v->slot < 0) {
    v->slot = slot;
    v->leader = ir->bindingCount;
    if (ir->base != 0)
      v->base = add_base(csound, ir, JIT_BASE_POINTER, ir->base, slot);
  }
  add_binding(csound, ir, slot, v->shared ? 0 : v->base,
              v->shared ? -1 : v->offset, v->shared ? v->leader : -1);
}

/* How the pointers to a variable of an inlined body are bound, if its value is
   the caller's. */
enum { NOT_REPLACED, BY_REFERENCE, BY_LEADER, BY_COPY };

/* Whether other names or instances can reach the storage of a variable. */
static int32_t is_shared(JIR *ir, const ARG *arg) {
  if (arg->type != ARG_LOCAL)
    return 1;
  const JIR_NAME *name = find_name(ir, arg->argPtr);
  return name->replaced ? ir->values[name->value].shared
                        : ir->byReference && name->io;
}

/* The value an argument names, or -1 if it is not a scalar, audio or a finite
   constant. slot is where the opcode keeps its pointer, or -1 if the code will
   not use it. */
static int32_t argument_value(CSOUND *csound, JIR *ir, const ARG *arg,
                              int32_t isBool, int32_t slot) {
  if (arg == NULL || arg->structPath != NULL)
    return -1;
  if (arg->type == ARG_CONSTANT) {
    const CS_VAR_MEM *constant = arg->argPtr;
    return isBool || !isfinite(constant->value)
               ? -1 : constant_value(csound, ir, constant->value);
  }
  const CS_VARIABLE *var = arg->argPtr;
  const void *key = var;
  int32_t audio = 0;
  if (arg->type == ARG_PFIELD) {
    if (isBool)
      return -1;
    /* odd, so it is no variable's address */
    key = (const char *)ir->instr + 2 * (size_t)arg->index + 1;
    var = NULL;
  } else if ((arg->type == ARG_LOCAL || arg->type == ARG_GLOBAL) &&
             var != NULL) {
    const CS_TYPE *type = var->varType;
    if (isBool ? type != &CS_VAR_TYPE_B && type != &CS_VAR_TYPE_b
               : type != &CS_VAR_TYPE_A && type != &CS_VAR_TYPE_K &&
                 type != &CS_VAR_TYPE_I && type != &CS_VAR_TYPE_R)
      return -1;
    audio = type == &CS_VAR_TYPE_A && ir->shape == JIT_ANY_BLOCK;
  } else {
    return -1;
  }
  JIR_NAME *name = find_name(ir, key);
  /* Each body has its own names, but one global is one variable. */
  for (int32_t i = 0; ir->inlining != NULL && arg->type == ARG_GLOBAL &&
                      name->value < 0 && i < ir->valueCount; i++)
    if (ir->values[i].global == key) {
      name->value = i;
      ir->values[i].names += name->count;
    }
  int32_t value = name->value;
  if (value < 0) {
    int32_t shared = is_shared(ir, arg);
    name->value = value = add_value(csound, ir, audio ? JIR_AUDIO : JIR_MEMORY, isBool,
                      var != NULL ? var->varName : "(p-field)");
    ir->values[value].names = name->count;
    ir->values[value].output = name->outside || name->initial;
    ir->values[value].shared = shared;
    ir->values[value].global = arg->type == ARG_GLOBAL ? key : NULL;
    ir->values[value].local = ir->depth > 0 && !shared && !name->initial;
    if (!shared)
      place_value(csound, ir, value,
                  var->memBlockIndex * (int32_t)sizeof(cs_float));
  }
  if (slot < 0)
    return value;
  if (name->replaced == BY_COPY) /* the body has a variable all the same */
    add_binding(csound, ir, slot, ir->base,
                var->memBlockIndex * (int32_t)sizeof(cs_float), -1);
  else if (name->replaced == BY_LEADER)
    add_binding(csound, ir, slot, 0, -1, name->leader);
  else
    bind_value(csound, ir, value, slot);
  return value;
}

static int32_t reject_argument(JIR *ir, const char *op, const ARG *arg) {
  const char *name = "an argument";
  if (arg->argPtr != NULL && (arg->type == ARG_LOCAL || arg->type == ARG_GLOBAL))
    name = ((const CS_VARIABLE *)arg->argPtr)->varName;
  return jit_ir_reject(ir, "%s uses %s, which is not a local scalar number",
                       op, name);
}

static int32_t is_label(const TEXT *op) {
  return !strcmp(op->oentry->opname, "$label");
}

int32_t jit_ir_is_end(const TEXT *op) {
  return !strcmp(op->oentry->opname, "endin") ||
         !strcmp(op->oentry->opname, "endop");
}

/* Number of the label with this name, or -1. A repeated name binds to its
   first definition, as find_label_mem_offset does. */
static int32_t find_label(const INSTRTXT *instr, const char *name) {
  int32_t number = 0;
  for (const OPTXT *op = instr->nxtop; op != NULL; op = op->nxtop) {
    if (op->t.oentry == NULL || !is_label(&op->t))
      continue;
    if (!strcmp(op->t.opcod, name))
      return number;
    number++;
  }
  return -1;
}

/* Whether a loop of the pending audio ops has to store what they write to this
   variable. It doesn't for a compiler temporary, or one that only an inlined
   body reads, if nothing outside the loop names it and it need not be there
   when the code is left. */
static int32_t is_stored(const JIR *ir, int32_t value) {
  const JIR_VALUE *dst = &ir->values[value];
  int32_t names = 0, first = 0, keeps = 1;
  if ((dst->name[0] != '#' && !dst->local) || dst->shared || dst->output)
    return 1;
  for (int32_t j = 0; j < ir->pendingCount; j++) {
    const JIR_AUDIO_OP *op = &ir->pending[j];
    int32_t reads = (op->a == value) + (op->b == value);
    if (first == 0 && (reads || op->dst == value))
      first = reads ? -1 : 1;
    if (op->clear == JIR_TAKE_EDGES && op->a == value && keeps)
      return 1; /* its memory has the inactive samples */
    if (op->dst == value)
      keeps = op->clear == JIR_KEEP_EDGES;
    names += reads + (op->dst == value);
  }
  return first < 0 || names != dst->names;
}

/* What op i of the pending ones does to the inactive samples of its result,
   where some of them copy those. */
static void emit_edges(CSOUND *csound, JIR *ir, int32_t i) {
  const int32_t dst = ir->pending[i].dst;
  int32_t clear = ir->pending[i].clear, from = ir->pending[i].a;
  if (clear == JIR_KEEP_EDGES || !is_stored(ir, dst))
    return;
  /* what is not stored gets its inactive samples from an op in this loop */
  for (int32_t at = i; clear == JIR_TAKE_EDGES && !is_stored(ir, from);) {
    int32_t last = at - 1;
    while (last >= 0 && ir->pending[last].dst != from) last--;
    if (last < 0) {
      jit_ir_reject(ir, "an audio variable has no first value");
      return;
    }
    clear = ir->pending[last].clear;
    from = ir->pending[last].a;
    for (int32_t j = last + 1; clear == JIR_TAKE_EDGES && j < i; j++)
      if (ir->pending[j].dst == from) {
        jit_ir_reject(ir, "an audio variable changes after it was copied");
        return;
      }
    at = last;
  }
  if (clear == JIR_ZERO_EDGES) {
    emit(csound, ir, JIR_CLEAR_EDGES, JIR_BLOCK, -1, -1, -1, dst);
  } else if (from != dst) {
    emit(csound, ir, JIR_COPY_EDGES, JIR_BLOCK, -1, -1, -1, dst);
    ir->code[ir->codeCount - 1].fixed[0] = from;
  }
}

/* Emit the pending audio ops as one loop. They all work sample by sample on
   whole blocks, so running them together for each sample gives what running
   them one after another does. */
static void flush_audio(CSOUND *csound, JIR *ir) {
  int32_t count = ir->pendingCount, known = 0, copies = 0;
  struct { int32_t value, temporary; } now[JIR_MAX_FUSED * 3];
  if (count == 0)
    return;
  for (int32_t i = 0; i < count; i++) { /* scalars are the same throughout */
    const int32_t operands[2] = {ir->pending[i].a, ir->pending[i].b};
    for (int32_t j = 0; j < 2; j++) {
      int32_t k = 0;
      if (operands[j] < 0 || ir->values[operands[j]].kind == JIR_AUDIO)
        continue;
      while (k < known && now[k].value != operands[j]) k++;
      if (k < known)
        continue;
      now[known].value = operands[j];
      now[known].temporary = add_value(csound, ir, JIR_TEMPORARY, 0, NULL);
      emit(csound, ir, JIR_SPLAT, JIR_BLOCK, now[known].temporary, operands[j],
           -1, -1);
      known++;
    }
  }
  emit(csound, ir, JIR_LOOP_BEGIN, JIR_SAMPLE, -1, -1, -1, -1);
  for (int32_t i = 0; i < count; i++) {
    const JIR_AUDIO_OP *op = &ir->pending[i];
    int32_t operands[2] = {op->a, op->b}, k, result;
    for (int32_t j = 0; j < 2; j++) {
      if (operands[j] < 0)
        continue;
      for (k = 0; k < known && now[k].value != operands[j]; k++);
      if (k == known) {
        now[known].value = operands[j];
        now[known].temporary = add_value(csound, ir, JIR_TEMPORARY, 0, NULL);
        emit(csound, ir, JIR_LOAD_AUDIO, JIR_SAMPLE, now[known].temporary, -1,
             -1, operands[j]);
        known++;
      }
      operands[j] = now[k].temporary;
    }
    if (op->op == JIR_MOVE) {
      result = operands[0];
    } else {
      result = add_value(csound, ir, JIR_TEMPORARY, 0, NULL);
      emit(csound, ir, op->op, JIR_SAMPLE, result, operands[0], operands[1],
           -1);
    }
    for (k = 0; k < known && now[k].value != op->dst; k++);
    now[k].value = op->dst;
    now[k].temporary = result;
    known += k == known;

    /* Store the last value it gets here. */
    int32_t last = i;
    for (int32_t j = i + 1; j < count; j++)
      if (ir->pending[j].dst == op->dst) last = j;
    if (last == i && is_stored(ir, op->dst))
      emit(csound, ir, JIR_STORE_AUDIO, JIR_SAMPLE, -1, result, -1, op->dst);
    copies |= op->clear == JIR_TAKE_EDGES;
  }
  emit(csound, ir, JIR_LOOP_END, JIR_SAMPLE, -1, -1, -1, -1);
  int32_t end = ir->codeCount;
  for (int32_t i = 0; copies && i < count; i++)
    emit_edges(csound, ir, i);
  for (int32_t i = end - 1; !copies && ir->code[i].op != JIR_LOOP_BEGIN; i--) {
    int32_t clear = 0;
    if (ir->code[i].op != JIR_STORE_AUDIO)
      continue;
    for (int32_t j = 0; j < count; j++)
      clear |= ir->pending[j].dst == ir->code[i].arg && ir->pending[j].clear;
    if (clear)
      emit(csound, ir, JIR_CLEAR_EDGES, JIR_BLOCK, -1, -1, -1,
           ir->code[i].arg);
  }
  ir->pendingCount = 0;
}

static void add_audio(CSOUND *csound, JIR *ir, JIR_AUDIO_OP op) {
  /* Leave registers for the results: each different operand needs one. */
  enum { MAX_OPERANDS = 14 };
  int32_t seen[JIR_MAX_FUSED * 3], count = 0;
  for (int32_t i = 0; i <= ir->pendingCount; i++) {
    const JIR_AUDIO_OP *other = i < ir->pendingCount ? &ir->pending[i] : &op;
    const int32_t names[3] = {other->dst, other->a, other->b};
    for (int32_t j = 0; j < 3; j++) {
      int32_t k = 0;
      while (k < count && seen[k] != names[j]) k++;
      if (names[j] >= 0 && k == count) seen[count++] = names[j];
    }
  }
  if (ir->pendingCount == JIR_MAX_FUSED || count > MAX_OPERANDS)
    flush_audio(csound, ir);
  ir->pending[ir->pendingCount++] = op;
  ir->values[op.dst].written = 1;
}

/* A block-rate op can move ahead of pending audio ops, since it reads no
   audio, unless they read what it writes. */
static void before_scalar(CSOUND *csound, JIR *ir, int32_t dst) {
  for (int32_t i = 0; i < ir->pendingCount; i++)
    if (ir->pending[i].a == dst || ir->pending[i].b == dst) {
      flush_audio(csound, ir);
      return;
    }
}

/* One step of interp, in its order. */
static void lower_interp(CSOUND *csound, JIR *ir, int32_t dst, int32_t x,
                         int32_t stateOffset) {
  int32_t prev = memory_value(
      csound, ir, stateOffset + (int32_t)offsetof(INTERP, prev), 0,
      "(interp prev)");
  int32_t init = memory_value(
      csound, ir, stateOffset + (int32_t)offsetof(INTERP, init_k), 1,
      "(interp init_k)");
  int32_t from = add_value(csound, ir, JIR_TEMPORARY, 0, NULL);
  int32_t step = add_value(csound, ir, JIR_TEMPORARY, 0, NULL);
  int32_t started = ir->labelCount++;
  emit(csound, ir, JIR_JUMP_IF_NOT, JIR_BLOCK, -1, init, -1, started);
  emit(csound, ir, JIR_NOT, JIR_BLOCK, init, init, -1, -1); /* it was set */
  emit(csound, ir, JIR_MOVE, JIR_BLOCK, prev, x, -1, -1);
  emit(csound, ir, JIR_LABEL, JIR_BLOCK, -1, -1, -1, started);
  emit(csound, ir, JIR_FINITE_OR, JIR_SAMPLE, from, prev, x, -1);
  emit(csound, ir, JIR_SUB, JIR_SAMPLE, step, x, from, -1);
  emit(csound, ir, JIR_ADD, JIR_SAMPLE, dst, from, step, -1);
  emit(csound, ir, JIR_MOVE, JIR_BLOCK, prev, x, -1, -1);
}

/* dst = 2^y, without a call if y is a whole number that is not too large.
   pow() is exact for those. Adding and taking away the bias rounds y to a whole
   number, so that changes any other y. */
static void lower_power_of_two(CSOUND *csound, JIR *ir, int32_t dst, int32_t x,
                               int32_t y, int32_t function) {
  int32_t bias = constant_value(csound, ir, (cs_float)JIR_EXPONENT_BIAS);
  int32_t limit = constant_value(csound, ir, FL(512.0));
  int32_t size = add_value(csound, ir, JIR_TEMPORARY, 0, NULL);
  int32_t biased = add_value(csound, ir, JIR_TEMPORARY, 0, NULL);
  int32_t whole = add_value(csound, ir, JIR_TEMPORARY, 0, NULL);
  int32_t fits = add_value(csound, ir, JIR_TEMPORARY, 1, NULL);
  int32_t same = add_value(csound, ir, JIR_TEMPORARY, 1, NULL);
  int32_t other = ir->labelCount++, end = ir->labelCount++;
  emit(csound, ir, JIR_ABS, JIR_BLOCK, size, y, -1, -1);
  emit(csound, ir, JIR_ADD, JIR_BLOCK, biased, y, bias, -1);
  emit(csound, ir, JIR_SUB, JIR_BLOCK, whole, biased, bias, -1);
  emit(csound, ir, JIR_LE, JIR_BLOCK, fits, size, limit, -1);
  emit(csound, ir, JIR_JUMP_IF_NOT, JIR_BLOCK, -1, fits, -1, other);
  emit(csound, ir, JIR_EQ, JIR_BLOCK, same, whole, y, -1);
  emit(csound, ir, JIR_JUMP_IF_NOT, JIR_BLOCK, -1, same, -1, other);
  emit(csound, ir, JIR_POWER_OF_TWO, JIR_BLOCK, dst, biased, -1, -1);
  emit(csound, ir, JIR_JUMP, JIR_BLOCK, -1, -1, -1, end);
  emit(csound, ir, JIR_LABEL, JIR_BLOCK, -1, -1, -1, other);
  emit(csound, ir, JIR_FUNCTION, JIR_BLOCK, dst, x, -1, function);
  ir->code[ir->codeCount - 1].c = y;
  emit(csound, ir, JIR_LABEL, JIR_BLOCK, -1, -1, -1, end);
}

/* x / y as x * (1 / y), if that is exact. */
static int32_t exact_reciprocal(CSOUND *csound, JIR *ir, int32_t y) {
  int exponent;
  if (ir->values[y].kind != JIR_CONSTANT ||
      fabs(frexp((cs_double)ir->values[y].number, &exponent)) != 0.5 ||
      abs(exponent) > 100)
    return -1;
  return constant_value(csound, ir, FL(1.0) / ir->values[y].number);
}

/* An op that can fail can move ahead of pending audio ops if they only write
   the compiler's temporaries. Variables outlive the note: the next one that uses
   its instance can read them. */
static void before_failure(CSOUND *csound, JIR *ir) {
  for (int32_t i = 0; i < ir->pendingCount; i++) {
    const JIR_VALUE *dst = &ir->values[ir->pending[i].dst];
    if (dst->name[0] != '#' || dst->shared || dst->output) {
      flush_audio(csound, ir);
      return;
    }
  }
}

#if defined(_M_ARM64)
enum { FPCR = 0x5A20 }; /* S3_3_C4_C4_0, as MSVC's intrinsics number it */
#endif

/* Set whether arithmetic on this thread takes denormals for 0, in operands and
   results. Returns the setting before, to give to restore_denormals. */
static uint64_t ignore_denormals(void) {
#if defined(__aarch64__)
  uint64_t before;
  __asm__ volatile("mrs %0, fpcr" : "=r"(before));
  __asm__ volatile("msr fpcr, %0" : : "r"(before | (uint64_t)1 << 24));
  return before;
#elif defined(_M_ARM64)
  const uint64_t before = (uint64_t)_ReadStatusReg(FPCR);
  _WriteStatusReg(FPCR, (__int64)(before | (uint64_t)1 << 24));
  return before;
#elif defined(__wasm__) /* which has no such setting */
  return 0;
#else
  const uint32_t before = _mm_getcsr();
  _mm_setcsr(before | 0x8040);
  return before;
#endif
}

static void restore_denormals(uint64_t before) {
#if defined(__aarch64__)
  __asm__ volatile("msr fpcr, %0" : : "r"(before));
#elif defined(_M_ARM64)
  _WriteStatusReg(FPCR, (__int64)before);
#elif defined(__wasm__)
  (void)before;
#else
  _mm_setcsr((uint32_t)before);
#endif
}

/* What the interpreter's opcode gives for one sample. */
static cs_float try_opcode(CSOUND *csound, SUBR perf, cs_float a, cs_float b) {
  INSDS instance = {.ksmps = 1};
  cs_float out = FL(1.0);
  /* EVAL starts the same way */
  AOP op = {.h = {.insdshead = &instance}, .r = &out, .a = &a, .b = &b};
  perf(csound, &op);
  return out;
}

/* What floor, ceil and frac do with -0 and denormals depends on the compiler and
   the C library, and can differ between the opcodes for a- and k-rate. This
   tries the opcode, and returns 1 if the result needs one more op, by a constant,
   to match:
   - With -ffast-math, floor and ceil can give 0 in place of -0, as -0 + 0 does.
   - Where arithmetic takes denormals for 0, so does the modf of glibc since 2.42,
     but it keeps the sign, as multiplying by 1 does. Each thread has its own
     setting for that, and this one need not be the one that plays the notes. */
static int32_t needs_another(CSOUND *csound, JIR_OP op, SUBR perf,
                             JIR_OP *next, cs_float *by) {
  cs_float in = minus_zero();
  *next = JIR_ADD;
  *by = FL(0.0);
  switch (op) {
  case JIR_FLOOR:
    return !is_minus_zero(try_opcode(csound, perf, in, in));
  case JIR_CEIL:
    in = -FL(0.5);
    return !is_minus_zero(try_opcode(csound, perf, in, in));
  case JIR_FRACTION: {
    const cs_float zero = FL(0.0);
    in = FL(1e-310);
    const uint64_t before = ignore_denormals();
    const cs_float out = try_opcode(csound, perf, in, in);
    restore_denormals(before);
    *next = JIR_MUL;
    *by = FL(1.0);
    return memcmp(&out, &zero, sizeof(out)) == 0; /* == could be true for 1e-310 */
  }
  default:
    return 0;
  }
}

/* The function for an opcode. The remainder of dividing by zero is 0, but with
   -ffast-math it can be the zero that the opcode was given. */
static int32_t function_for(CSOUND *csound, SUBR perf, int32_t function) {
  if (function == FN_MOD &&
      is_minus_zero(try_opcode(csound, perf, FL(1.0), minus_zero())))
    return FN_MOD_BY_ZERO;
  return function;
}

/* Whether the thread that plays can take this constant for 0. It does that with
   denormals if it ignores them, which the thread that compiles can't know. */
static int32_t can_be_zero(cs_float number) {
  uint64_t bits;
  memcpy(&bits, &number, sizeof(bits));
  return (bits >> 52 & 0x7ff) == 0;
}

/* A power is just that if it is not divided by a third argument. */
static int32_t is_plain_power(const TEXT *op) {
  const ARG *norm;
  if (op->inArgCount == 2)
    return 1;
  if (op->inArgCount != 3)
    return 0;
  norm = op->inArgs->next->next;
  if (norm->type != ARG_CONSTANT)
    return 0;
  const cs_float number = ((const CS_VAR_MEM *)norm->argPtr)->value;
  const cs_float zero = FL(0.0);
  return number == FL(1.0) || /* 0 stands for 1, but not what is close to it */
         !memcmp(&number, &zero, sizeof(zero));
}

static int32_t is_never_zero(const JIR *ir, int32_t value) {
  return ir->values[value].kind == JIR_CONSTANT &&
         !can_be_zero(ir->values[value].number);
}

/* Count the op just emitted, which can fall back on its opcode. */
static void count_failing(JIR *ir) {
  ir->arrays++;
  ir->reaches |= ir->depth > 0;
}

/* Returns 0, having emitted nothing, if there is no inline code for this
   opcode or not for these arguments. */
static int32_t lower_inline(CSOUND *csound, JIR *ir, const TEXT *op,
                            int32_t stateOffset) {
  const ARG *a = op->inArgs, *b = a != NULL ? a->next : NULL;
  JIR_OP next;
  cs_float by;
  size_t i;
  for (i = 0; i < sizeof(kernels) / sizeof(kernels[0]); i++)
    if (kernels[i].perf == entry_perf(op->oentry))
      break;
  if (i == sizeof(kernels) / sizeof(kernels[0]))
    return 0;

  int32_t kernel = kernels[i].kernel, dst = -1, x = -1, y = -1;
  int32_t blocks = ir->shape == JIT_ANY_BLOCK;
  int32_t audio = blocks && kernels[i].rate == JIR_SAMPLE;
  const int32_t pointer = (int32_t)sizeof(cs_float *);
  int32_t outSlot = stateOffset + (int32_t)sizeof(OPDS), inSlot;
  JIR_OP code = kernels[i].op;
  if (kernel == KERNEL_BRANCH) {
    if (code != JIR_JUMP) {
      if ((x = argument_value(csound, ir, a, 1, outSlot)) < 0)
        return 0;
      a = b;
    }
    int32_t label = a != NULL && a->type == ARG_LABEL
                        ? find_label(ir->instr, a->argPtr) : -1;
    if (label < 0)
      return 0;
    flush_audio(csound, ir);
    emit(csound, ir, code, JIR_BLOCK, -1, x, -1, ir->firstLabel + label);
    return 1;
  }

  int32_t two = kernel == KERNEL_BINARY || kernel == KERNEL_COMPARE ||
                kernel == KERNEL_LOGIC || kernel == KERNEL_MATH2 ||
                kernel == KERNEL_POWER;
  int32_t boolIn = kernel == KERNEL_LOGIC || kernel == KERNEL_NOT;
  int32_t boolOut = boolIn || kernel == KERNEL_COMPARE;
  if (op->outArgCount != 1 ||
      /* downsamp takes an option that a block of one makes no use of */
      (kernel == KERNEL_POWER ? !is_plain_power(op)
       : op->inArgCount != (two ? 2 : 1) &&
       (blocks || (kernel != KERNEL_DOWNSAMP && kernel != KERNEL_INTERP))))
    return 0;
  /* With -ffast-math, the compiler of the interpreter can turn this ramp into
     other arithmetic. Only the opcode itself gives the same bits. */
  if (blocks && kernel == KERNEL_INTERP)
    return 0;
  /* These opcodes hold a lock, so that notes on several threads can add to one
     variable. Without it, one of the results could be lost. */
  if (kernel == KERNEL_UPDATE && is_shared(ir, op->outArgs))
    return 0;
  if (audio && code == JIR_FUNCTION)
    return 0;
  inSlot = outSlot +
           pointer * (kernels[i].perf == (SUBR)minit ? ASSIGNM_MAX : 1);
  if ((x = argument_value(csound, ir, a, boolIn, inSlot)) < 0 ||
      (two && (y = argument_value(csound, ir, b, boolIn, inSlot + pointer)) < 0))
    return 0;
  if (kernel == KERNEL_UPDATE) { /* dst = dst op a */
    y = x;
    x = -1;
  }
  /* The same goes for division, and for a /= k even of one sample. */
  if (code == JIR_DIV && (audio || kernels[i].perf == (SUBR)divinak)) {
    if ((y = exact_reciprocal(csound, ir, y)) < 0)
      return 0;
    code = JIR_MUL;
  }
  if ((dst = argument_value(csound, ir, op->outArgs, boolOut, outSlot)) < 0)
    return 0;
  if (kernel == KERNEL_UPDATE) {
    x = dst;
    ir->values[dst].names++; /* the body names it once for both */
  }

  int32_t first = blocks && kernel == KERNEL_DOWNSAMP;
  if ((ir->values[dst].kind == JIR_AUDIO) != audio ||
      (!audio && ((ir->values[x].kind == JIR_AUDIO) != first ||
                  (y >= 0 && ir->values[y].kind == JIR_AUDIO))))
    return 0;
  if (audio) {
    int32_t keeps = kernels[i].perf == (SUBR)gaassign ||
                    kernel == KERNEL_UPDATE ||
                    (kernel == KERNEL_BINARY &&
                     (op->oentry->flags & AOP_PRESERVE_INACTIVE));
    add_audio(csound, ir, (JIR_AUDIO_OP){code, dst, x, y, !keeps});
    if (needs_another(csound, code, kernels[i].perf, &next, &by)) {
      ir->values[dst].names += 2; /* as if the body did this */
      add_audio(csound, ir, (JIR_AUDIO_OP){
          next, dst, dst, constant_value(csound, ir, by), 1});
    }
  } else if (first) {
    flush_audio(csound, ir);
    emit(csound, ir, JIR_FIRST_SAMPLE, JIR_BLOCK, dst, -1, -1, x);
  } else if (kernel == KERNEL_INTERP) {
    lower_interp(csound, ir, dst, x, stateOffset);
  } else {
    before_scalar(csound, ir, dst);
    /* The interpreter warns when it divides by zero, but not for divka or /=. */
    if (code == JIR_DIV && kernels[i].perf != (SUBR)divka &&
        kernel != KERNEL_UPDATE &&
        !is_never_zero(ir, y))
      emit(csound, ir, JIR_CHECK_DIVISOR, kernels[i].rate, -1, y, -1, -1);
    if (kernel == KERNEL_POWER && !is_never_zero(ir, x) &&
        !is_never_zero(ir, y)) {
      before_failure(csound, ir);
      emit(csound, ir, JIR_CHECK_POWER, kernels[i].rate, -1, x, y,
           stateOffset);
      count_failing(ir);
    }
    if (kernel == KERNEL_POWER && ir->values[x].kind == JIR_CONSTANT &&
        ir->values[x].number == FL(2.0)) {
      lower_power_of_two(csound, ir, dst, x, y, kernels[i].function);
    } else if (code == JIR_FUNCTION) {
      emit(csound, ir, code, kernels[i].rate, dst, x, -1,
           function_for(csound, kernels[i].perf, kernels[i].function));
      ir->code[ir->codeCount - 1].c = y;
    } else {
      emit(csound, ir, code, kernels[i].rate, dst, x, y, -1);
    }
    if (needs_another(csound, code, kernels[i].perf, &next, &by))
      emit(csound, ir, next, kernels[i].rate, dst, dst,
           constant_value(csound, ir, by), -1);
  }
  return 1;
}

static int32_t is_audio(const ARG *arg) {
  return (arg->type == ARG_LOCAL || arg->type == ARG_GLOBAL) &&
         ((const CS_VARIABLE *)arg->argPtr)->varType == &CS_VAR_TYPE_A;
}

/* Like lower_inline, for reading and writing the elements of arrays of
   numbers or audio with one or two dimensions, and for lenarray. */
static int32_t lower_array(CSOUND *csound, JIR *ir, const TEXT *op,
                           int32_t stateOffset) {
  const SUBR perf = entry_perf(op->oentry);
  const int32_t get = perf == (SUBR)array_get, set = perf == (SUBR)array_set;
  const int32_t pointer = (int32_t)sizeof(cs_float *);
  const ARG *array = op->inArgs, *index, *value;
  JIR_INSTR in = {.rate = JIR_BLOCK, .dst = -1, .a = -1, .b = -1, .c = -1,
                  .arg = stateOffset, .base = ir->base, .fixed = {-1, -1}};
  if ((!get && !set && perf != (SUBR)tablength) ||
      array == NULL || array->structPath != NULL || array->argPtr == NULL ||
      (array->type != ARG_LOCAL && array->type != ARG_GLOBAL))
    return 0;
  const CS_VARIABLE *var = array->argPtr;
  if (var->varType != &CS_VAR_TYPE_ARRAY || op->outArgCount != (set ? 0 : 1))
    return 0;
  index = array->next;
  value = op->outArgs;
  if (set) {
    value = index;
    index = index != NULL ? index->next : NULL;
  }
  if (value == NULL || index == NULL)
    return 0;

  if (!get && !set) {
    if (index->type != ARG_CONSTANT || index->next != NULL)
      return 0;
    cs_float dimension = ((const CS_VAR_MEM *)index->argPtr)->value;
    if (!(dimension >= FL(1.0) && dimension < FL(100.0)))
      return 0;
    in.op = JIR_ARRAY_LENGTH;
    in.fixed[0] = (int32_t)dimension;
    if (is_audio(value) ||
        (in.dst = argument_value(csound, ir, value, 0, stateOffset +
                                 (int32_t)offsetof(TABQUERY1, ans))) < 0)
      return 0;
  } else {
    int32_t slot = stateOffset + (int32_t)(get ? offsetof(ARRAY_GET, indexes)
                                               : offsetof(ARRAY_SET, indexes));
    int32_t audio = var->subType == &CS_VAR_TYPE_A;
    in.op = get ? JIR_ARRAY_GET : JIR_ARRAY_SET;
    in.type = var->subType;
    if ((in.type != &CS_VAR_TYPE_K && in.type != &CS_VAR_TYPE_I && !audio) ||
        is_audio(value) != audio)
      return 0;
    for (; index != NULL; index = index->next, slot += pointer) {
      if (in.dimensions == 2 || is_audio(index))
        return 0;
      if (index->type == ARG_CONSTANT) {
        cs_float number = ((const CS_VAR_MEM *)index->argPtr)->value;
        if (!(number > -FL(1.0) && number < FL(4096.0)))
          return 0;
        in.fixed[in.dimensions++] = (int32_t)number;
        continue;
      }
      int32_t i = argument_value(csound, ir, index, 0, slot);
      if (i < 0)
        return 0;
      if (in.dimensions++ == 0) in.b = i;
      else in.c = i;
    }
    slot = stateOffset + (int32_t)(get ? offsetof(ARRAY_GET, out)
                                       : offsetof(ARRAY_SET, value));
    if (audio && ir->shape == JIT_ANY_BLOCK) {
      in.op = get ? JIR_ARRAY_GET_BLOCK : JIR_ARRAY_SET_BLOCK;
      in.rate = JIR_SAMPLE;
    } else {
      int32_t number = argument_value(csound, ir, value, 0, slot);
      if (number < 0)
        return 0;
      if (get) in.dst = number;
      else in.a = number;
    }
  }

  /* All that this checks is that there is an array. */
  add_binding(csound, ir, stateOffset + jit_ir_array_slot(in.op), 0, -1, -1);
  if (in.op == JIR_ARRAY_GET_BLOCK || in.op == JIR_ARRAY_SET_BLOCK)
    flush_audio(csound, ir);
  else
    before_failure(csound, ir);
  if (in.dst >= 0)
    before_scalar(csound, ir, in.dst);
  emit(csound, ir, in.op, in.rate, -1, -1, -1, -1);
  ir->code[ir->codeCount - 1] = in;
  count_failing(ir);
  return 1;
}

/* The same for one sample of an audio variable. With blocks of one sample that
   variable is a number here, so there these stay calls. */
static int32_t lower_sample(CSOUND *csound, JIR *ir, const TEXT *op,
                            int32_t stateOffset) {
  const JIR_OP code = jit_sample_access(csound, op);
  int32_t slot = stateOffset + (int32_t)sizeof(OPDS), known[3], count = 0;
  if (code == JIR_CALL || ir->shape != JIT_ANY_BLOCK)
    return 0;
  /* a result, an index and the audio, or a number in place of the result */
  for (int32_t out = 1; out >= 0; out--)
    for (const ARG *arg = out ? op->outArgs : op->inArgs; arg != NULL;
         arg = arg->next, slot += (int32_t)sizeof(cs_float *))
      if ((known[count++] = argument_value(csound, ir, arg, 0, slot)) < 0)
        return 0;
  const int32_t set = code == JIR_SAMPLE_SET;
  const int32_t old = op->oentry->opname[0] == 'v';
  const int32_t audio = known[old ? 2 : !set];
  const int32_t index = known[old ? 1 : 2], number = known[!old && set];
  if (ir->values[audio].kind != JIR_AUDIO ||
      ir->values[index].kind == JIR_AUDIO ||
      ir->values[number].kind == JIR_AUDIO)
    return 0;
  /* These go to memory in the order of the body, so it doesn't matter if two
     names stand for one variable. */
  flush_audio(csound, ir);
  emit(csound, ir, code, JIR_BLOCK, set ? -1 : number, set ? number : -1,
       index, stateOffset);
  ir->code[ir->codeCount - 1].fixed[0] = audio;
  count_failing(ir);
  return 1;
}

/* Keep in memory what an opcode can reach through its arguments. Returns 1 if
   there is audio among them. */
static int32_t expose(CSOUND *csound, JIR *ir, const ARG *arg) {
  int32_t audio = 0;
  for (; arg != NULL; arg = arg->next) {
    int32_t value = argument_value(csound, ir, arg, 0, -1);
    if (value < 0)
      value = argument_value(csound, ir, arg, 1, -1);
    if (value < 0)
      continue;
    ir->values[value].exposed = 1;
    if (arg->type == ARG_LOCAL &&
        ((const CS_VARIABLE *)arg->argPtr)->varType == &CS_VAR_TYPE_A)
      audio = 1;
  }
  return audio;
}

/* Any other opcode runs as it does in the interpreter. */
static int32_t lower_call(CSOUND *csound, JIR *ir, const TEXT *op,
                          int32_t stateOffset) {
  if (ir->depth > 0 && !ir->enters) {
    ir->inlining->caller = ir->instr; /* try again, knowing that */
    return jit_ir_reject(ir, "%s is called", op->oentry->opname);
  }
  /* the size of its block is not known until it is defined */
  if (op->oentry->flags & UNDEFINED)
    return jit_ir_reject(ir, "%s is not defined yet", op->oentry->opname);
  flush_audio(csound, ir);
  int32_t audio = expose(csound, ir, op->inArgs);
  audio |= expose(csound, ir, op->outArgs);
  emit(csound, ir, JIR_CALL, audio ? JIR_SAMPLE : JIR_BLOCK, -1, -1, -1,
       stateOffset);
  ir->calls++;
  jit_list_add(ir->called, sizeof(ir->called), op->oentry->opname);
  if (entry_perf(op->oentry) == (SUBR)reinit)
    ir->reinit = 1;
  for (const ARG *arg = op->inArgs; arg != NULL; arg = arg->next) {
    if (arg->type != ARG_LABEL)
      continue;
    int32_t label = find_label(ir->instr, arg->argPtr);
    if (label < 0)
      return jit_ir_reject(ir, "%s has no label", op->oentry->opname);
    emit(csound, ir, JIR_MAY_JUMP, JIR_BLOCK, -1, -1, -1,
         ir->firstLabel + label);
  }
  return 1;
}

/* An opcode that only runs at init can still keep a pointer to a variable, for
   another opcode or a host to use later. */
static void lower_init_only(CSOUND *csound, JIR *ir, const TEXT *op) {
  const char *name = op->oentry->opname;
  if (jit_is_builtin(csound, op->oentry) &&
      (!strcmp(name, "xin") || !strcmp(name, "xout") ||
       !strcmp(name, "setksmps") || !strcmp(name, "init") ||
       !strncmp(name, "init.", 5)))
    return;
  expose(csound, ir, op->inArgs);
  expose(csound, ir, op->outArgs);
}

/* Bind xin's locals to the caller's inputs. They are read before the body. */
static int32_t lower_inputs(CSOUND *csound, JIR *ir, const OPCODINFO *info,
                            const TEXT *xin) {
  const CS_VARIABLE *type = info->in_arg_pool->head;
  const ARG *arg = xin != NULL ? xin->outArgs : NULL;
  for (int32_t i = 0; i < info->inchns; i++) {
    if (type == NULL || arg == NULL)
      return jit_ir_reject(ir, "xin does not match the inputs");
    int32_t before = ir->valueCount;
    int32_t local = argument_value(csound, ir, arg, 0, -1);
    /* a global that only opcodes read has no pointer here to bind */
    if (local < 0 || ir->values[local].shared)
      return reject_argument(ir, "xin", arg);
    if (ir->valueCount == before || ir->values[local].kind != JIR_MEMORY)
      return jit_ir_reject(ir, "xin repeats a variable");
    if (type->varType == &CS_VAR_TYPE_A || type->varType == &CS_VAR_TYPE_K)
      emit(csound, ir, JIR_LOAD_INPUT,
           type->varType == &CS_VAR_TYPE_A ? JIR_SAMPLE : JIR_BLOCK, local, -1,
           -1, info->outchns + i);
    else if (type->varType != &CS_VAR_TYPE_I) /* copied to its local at init */
      return jit_ir_reject(ir, "input %d is not a scalar number",
                           (int)i + 1);
    type = type->next;
    arg = arg->next;
  }
  return arg == NULL ? 1
                     : jit_ir_reject(ir, "xin does not match the inputs");
}

/* The caller copies outputs from the variables that xout names. */
static void keep_outputs(CSOUND *csound, JIR *ir, const ARG *arg) {
  for (; arg != NULL; arg = arg->next) {
    int32_t value = argument_value(csound, ir, arg, 0, -1);
    if (value < 0)
      value = argument_value(csound, ir, arg, 1, -1);
    if (value >= 0)
      ir->values[value].output = 1;
  }
}

static int32_t lower_outputs(CSOUND *csound, JIR *ir, const OPCODINFO *info,
                             const TEXT *xout) {
  const CS_VARIABLE *type = info->out_arg_pool->head;
  const ARG *arg = xout != NULL ? xout->inArgs : NULL;
  for (int32_t i = 0; i < info->outchns; i++) {
    if (type == NULL || arg == NULL)
      return jit_ir_reject(ir, "xout does not match the outputs");
    if (type->varType != &CS_VAR_TYPE_A && type->varType != &CS_VAR_TYPE_K &&
        type->varType != &CS_VAR_TYPE_I)
      return jit_ir_reject(ir, "output %d is not a scalar number",
                           (int)i + 1);
    int32_t value = argument_value(csound, ir, arg, 0, -1);
    if (type->varType == &CS_VAR_TYPE_A) {
      if (value < 0 || ir->values[value].shared)
        return reject_argument(ir, "xout", arg);
      emit(csound, ir, JIR_STORE_OUTPUT, JIR_SAMPLE, -1, value, -1, i);
    } else if (value >= 0) { /* the caller's tail copies it from memory */
      ir->values[value].output = 1;
    }
    type = type->next;
    arg = arg->next;
  }
  return 1;
}

static int32_t sets_rate(const char *name) {
  return !strcmp(name, "setksmps") || !strcmp(name, "oversample") ||
         !strcmp(name, "undersample");
}

/* What inlining needs to know of a body. */
typedef struct {
  const TEXT *xin, *xout;
  int32_t xoutOffset; /* from lclbas, in bytes */
  int32_t labels;
  int32_t calls;      /* to UDOs, with those in their bodies */
  int32_t runs;       /* it has opcodes that perform */
  int32_t enters;     /* it calls some of them, or a body in it does */
  int32_t setsRate;
} BODY;

/* The opcode memory layout that instantiate() lays out after the locals. */
static int32_t first_opcode(const INSTRTXT *instr) {
  const CS_VAR_POOL *pool = instr->varPool;
  return pool->poolSize + pool->varCount * CS_FLOAT_ALIGN(CS_VAR_TYPE_OFFSET);
}

static int32_t is_kernel(const TEXT *op) {
  for (size_t i = 0; i < sizeof(kernels) / sizeof(kernels[0]); i++)
    if (kernels[i].perf == entry_perf(op->oentry))
      return 1;
  return 0;
}

/* Whether an opcode in the body of a UDO can end up as inline code. If not, it
   is certain to be called. */
static int32_t may_be_inline(CSOUND *csound, const JIR *ir, const TEXT *op) {
  return is_kernel(op) ||
         (jit_sample_access(csound, op) != JIR_CALL
              ? ir->shape == JIT_ANY_BLOCK : can_fall_back(csound, op));
}

/* Whether an opcode often has the interpreter finish the code that calls it. A
   body with one is best left out, as that is then only the body. */
static int32_t can_jump(const TEXT *op) {
  for (const ARG *arg = op->inArgs; arg != NULL; arg = arg->next)
    if (arg->type == ARG_LABEL)
      return 1;
  return entry_perf(op->oentry) == (SUBR)reinit;
}

static int32_t is_skipped(const JIR_INLINING *inlining, const TEXT *op) {
  for (int32_t i = 0; i < inlining->skippedCount; i++)
    if (inlining->skipped[i] == op)
      return 1;
  return 0;
}

/* The bodies that one is in while it is looked at, from the inside. */
typedef struct body_chain {
  const INSTRTXT *instr;
  const struct body_chain *outer;
} BODY_CHAIN;

/* Look over the body of a UDO. Returns 0 if it can't be inlined for sure, so
   that it is not worth trying. */
static int32_t examine_body(CSOUND *csound, const JIR *ir,
                            const INSTRTXT *instr, int32_t depth,
                            const BODY_CHAIN *outer, BODY *body) {
  const BODY_CHAIN chain = {instr, outer};
  int32_t offset = first_opcode(instr);
  memset(body, 0, sizeof(*body));
  if (depth >= (int32_t)(sizeof(ir->bodies) / sizeof(ir->bodies[0])))
    return 0;
  for (int32_t i = 0; i <= ir->depth; i++)
    if (ir->bodies[i] == instr)
      return 0; /* it calls itself */
  for (; outer != NULL; outer = outer->outer)
    if (outer->instr == instr)
      return 0;
  for (int32_t i = 0; i < ir->inlining->callerCount; i++)
    body->enters |= ir->inlining->callers[i] == instr;
  for (const OPTXT *node = instr->nxtop; node != NULL; node = node->nxtop) {
    const TEXT *op = &node->t;
    if (op->oentry == NULL || op->oentry->opname == NULL ||
        (op->oentry->flags & UNDEFINED))
      return 0;
    if (jit_ir_is_end(op))
      break;
    if (!strcmp(op->oentry->opname, "xin")) {
      if (body->xin != NULL)
        return 0;
      body->xin = op;
    } else if (!strcmp(op->oentry->opname, "xout")) {
      if (body->xout != NULL)
        return 0;
      body->xout = op;
      body->xoutOffset = offset;
    } else if (sets_rate(op->oentry->opname)) {
      body->setsRate = 1;
    } else if (is_label(op)) {
      body->labels++;
    } else if (op->oentry->useropinfo != NULL) {
      const OPCODINFO *info = op->oentry->useropinfo;
      BODY inner;
      if (info->ip == NULL)
        return 0;
      if (is_skipped(ir->inlining, op) ||
          !examine_body(csound, ir, info->ip, depth + 1, &chain, &inner)) {
        body->enters = 1;
      } else {
        body->calls += 1 + inner.calls;
        body->enters |= inner.enters;
      }
      if (body->calls > JIT_MAX_BASES)
        return 0;
      body->runs = 1;
    } else if (entry_perf(op->oentry) != NULL) {
      if (!may_be_inline(csound, ir, op)) {
        if (can_jump(op))
          return 0;
        body->enters = 1;
      }
      body->runs = 1;
    }
    offset += (int32_t)op->oentry->dsblksiz;
  }
  /* A rate can only be the caller's, which one sample is. */
  return body->runs && jit_of(instr) != NULL &&
         (!body->setsRate ||
          (ir->shape != JIT_ANY_BLOCK && jit_ir_sets_one_sample(instr)));
}

static int32_t lower_body(CSOUND *csound, JIR *ir, int32_t from, int32_t to);

/* dst = src for a whole variable, with its inactive samples */
static void lower_copy(CSOUND *csound, JIR *ir, int32_t dst, int32_t src) {
  if (ir->values[dst].kind == JIR_AUDIO) {
    add_audio(csound, ir,
              (JIR_AUDIO_OP){JIR_MOVE, dst, src, -1, JIR_TAKE_EDGES});
  } else {
    before_scalar(csound, ir, dst);
    emit(csound, ir, JIR_MOVE, JIR_BLOCK, dst, src, -1, -1);
  }
}

/* An argument of a call that is inlined */
typedef struct {
  const CS_TYPE *type; /* that the UDO declares */
  int32_t value;       /* in the caller, or -1 if the call doesn't use it */
  int32_t leader;      /* the binding of the call's pointer to a constant */
  int32_t atInit;      /* the init pass can copy this output too */
} PASSED;
enum { MAX_PASSED = 64 };

static int32_t names_argument(const ARG *arg, const void *variable) {
  for (; arg != NULL; arg = arg->next)
    if (arg->type == ARG_LOCAL && arg->argPtr == variable)
      return 1;
  return 0;
}

/* Whether a UDO by copy gives its caller this output at init too, whatever its
   body's variable has then. It does unless the caller's is k or a. What is
   behind a caller's own arguments isn't known here. */
static int32_t gives_at_init(const INSTRTXT *caller, const ARG *arg) {
  if (arg->type != ARG_LOCAL && arg->type != ARG_GLOBAL)
    return 1;
  const CS_TYPE *type = ((const CS_VARIABLE *)arg->argPtr)->varType;
  if (type != &CS_VAR_TYPE_K && type != &CS_VAR_TYPE_A)
    return 1;
  if (arg->type == ARG_LOCAL && caller->opcode_info != NULL &&
      caller->opcode_info->newStyle)
    for (const OPTXT *op = caller->nxtop; op != NULL; op = op->nxtop)
      if (op->t.oentry != NULL && op->t.oentry->opname != NULL &&
          ((!strcmp(op->t.oentry->opname, "xin") &&
            names_argument(op->t.outArgs, arg->argPtr)) ||
           (!strcmp(op->t.oentry->opname, "xout") &&
            names_argument(op->t.inArgs, arg->argPtr))))
        return 1;
  return 0;
}

int32_t jit_ir_find_gifts(const INSTRTXT *instr) {
  int32_t found = 0;
  for (const OPTXT *op = instr->nxtop; op != NULL; op = op->nxtop) {
    const OPCODINFO *info =
        op->t.oentry != NULL ? op->t.oentry->useropinfo : NULL;
    /* the body that a call runs, which can be a newer one */
    if (info != NULL && LOAD_LINK(info->latest) != NULL)
      info = LOAD_LINK(info->latest);
    JIT_TEMPLATE *jit =
        info != NULL && info->ip != NULL ? jit_of(info->ip) : NULL;
    if (jit == NULL || jit->gives)
      continue;
    for (const ARG *arg = op->t.outArgs; arg != NULL; arg = arg->next)
      jit->gives |= arg->argPtr == NULL || gives_at_init(instr, arg);
    found |= jit->gives;
  }
  return found;
}

/* The caller's side of the arguments, inputs or outputs. */
static int32_t lower_passed(CSOUND *csound, JIR *ir, const CS_VARIABLE *type,
                            const ARG *arg, int32_t count, int32_t slot,
                            int32_t output, int32_t byReference,
                            int32_t gives, PASSED *passed) {
  for (int32_t i = 0; i < count; i++, type = type->next, arg = arg->next,
               slot += (int32_t)sizeof(cs_float *)) {
    if (type == NULL || arg == NULL)
      return 0;
    const int32_t audio = type->varType == &CS_VAR_TYPE_A;
    passed[i] = (PASSED){type->varType, -1, -1,
                         output && !byReference && gives};
    if (!audio && type->varType != &CS_VAR_TYPE_K &&
        type->varType != &CS_VAR_TYPE_I)
      return 0;
    /* By copy, the init pass gives these. It is as good as a constant then. */
    if (type->varType == &CS_VAR_TYPE_I && !byReference &&
        (output || arg->type != ARG_CONSTANT))
      continue;
    int32_t value = argument_value(csound, ir, arg, 0, slot);
    if (value < 0)
      return 0;
    const int32_t constant = ir->values[value].kind == JIR_CONSTANT;
    if (constant ? output || audio : is_audio(arg) != audio)
      return 0;
    if (constant) {
      passed[i].leader = ir->bindingCount;
      add_binding(csound, ir, slot, 0, -1, -1);
    }
    passed[i].value = value;
  }
  return arg == NULL;
}

/* In an inlined body, let a variable stand for a value of the caller. */
static void replace_variable(JIR *ir, JIR_NAME *name, int32_t value,
                             int32_t how, int32_t leader) {
  name->value = value;
  name->replaced = how;
  name->leader = leader;
  /* neither the call nor the body's xin or xout is a use of it now */
  ir->values[value].names += name->count - 2;
}

static int32_t is_passed(const PASSED *passed, int32_t count, int32_t value) {
  for (int32_t i = 0; i < count; i++)
    if (passed[i].value == value)
      return 1;
  return 0;
}

/* What each variable of xin and, by reference, of xout is. The names are those
   of the body. */
static int32_t lower_received(CSOUND *csound, JIR *ir, const BODY *body,
                              const PASSED *in, int32_t inputs,
                              const PASSED *out, int32_t outputs,
                              int32_t byReference) {
  const ARG *arg = body->xin != NULL ? body->xin->outArgs : NULL;
  for (int32_t i = 0; i < inputs; i++, arg = arg->next) {
    if (arg == NULL || arg->type != ARG_LOCAL || arg->structPath != NULL ||
        ((const CS_VARIABLE *)arg->argPtr)->varType != in[i].type)
      return 0;
    JIR_NAME *name = find_name(ir, arg->argPtr);
    const int32_t value = in[i].value;
    const int32_t given = is_passed(out, outputs, value);
    int32_t atInit = 0;
    for (int32_t j = 0; j < outputs; j++)
      atInit |= out[j].atInit;
    if (name->value >= 0)
      return 0; /* xin repeats it */
    if (value < 0) /* it has what the init pass put there */
      continue;
    const int32_t constant = ir->values[value].kind == JIR_CONSTANT;
    if (byReference && !given) {
      if (constant && name->written)
        return 0;
      replace_variable(ir, name, value, constant ? BY_LEADER : BY_REFERENCE,
                       in[i].leader);
    } else if (!byReference && !name->written && !name->reached &&
               !ir->enters &&
               (!name->initial || in[i].type == &CS_VAR_TYPE_I) &&
               !ir->values[value].shared &&
               !((given || atInit) &&
                 body->xout != NULL &&
                 names_argument(body->xout->inArgs, arg->argPtr))) {
      /* Nothing can tell the copy from the caller's variable. */
      replace_variable(ir, name, value, BY_COPY, -1);
    } else if (in[i].type != &CS_VAR_TYPE_I || byReference) {
      int32_t copy = argument_value(csound, ir, arg, 0, -1);
      if (copy < 0)
        return 0;
      lower_copy(csound, ir, copy, value);
    }
  }
  if (arg != NULL)
    return 0;
  arg = body->xout != NULL ? body->xout->inArgs : NULL;
  for (int32_t i = 0; byReference && i < outputs; i++, arg = arg->next) {
    if (arg == NULL || arg->type != ARG_LOCAL || arg->structPath != NULL)
      return 0;
    JIR_NAME *name = find_name(ir, arg->argPtr);
    /* anything else is copied, by rules of its own */
    if (is_audio(arg) != (out[i].type == &CS_VAR_TYPE_A) || name->value >= 0 ||
        !(name->written & WRITES))
      return 0;
    replace_variable(ir, name, out[i].value, BY_REFERENCE, -1);
  }
  return 1;
}

/* By copy, the caller gets what xout names, one after another. By reference
   it has them, and this checks that the engine sees it like that. */
static int32_t lower_returned(CSOUND *csound, JIR *ir, const BODY *body,
                              const PASSED *out, int32_t outputs,
                              int32_t byReference) {
  const ARG *arg = body->xout != NULL ? body->xout->inArgs : NULL;
  int32_t slot = body->xoutOffset + (int32_t)offsetof(XOUT, args);
  for (int32_t i = 0; i < outputs; i++, arg = arg->next,
               slot += (int32_t)sizeof(cs_float *)) {
    if (arg == NULL)
      return 0;
    if (out[i].value < 0)
      continue;
    int32_t value = argument_value(csound, ir, arg, 0, slot);
    if (value < 0)
      return 0;
    if (byReference)
      continue;
    /* An opcode can end the body early, and what xout names is then still what
       it was in the block before. */
    ir->values[value].output |= out[i].atInit || ir->enters;
    if ((ir->values[value].kind == JIR_AUDIO) !=
            (ir->values[out[i].value].kind == JIR_AUDIO) ||
        is_passed(out, outputs, value)) /* the engine keeps old values here */
      return 0;
    lower_copy(csound, ir, out[i].value, value);
  }
  return arg == NULL;
}

/* A call to a UDO, by the ops of its body. Returns 0 if it stays a call. If it
   can't be done after all, that is the reason to start again. */
static int32_t lower_udo(CSOUND *csound, JIR *ir, const TEXT *op,
                         int32_t stateOffset) {
  const OPCODINFO *info = op->oentry->useropinfo;
  JIR_INLINING *inlining = ir->inlining;
  PASSED in[MAX_PASSED], out[MAX_PASSED];
  BODY body;
  if (inlining == NULL || info == NULL || info->ip == NULL ||
      (op->oentry->flags & UNDEFINED) || info->inchns > MAX_PASSED ||
      info->outchns > MAX_PASSED || is_skipped(inlining, op))
    return 0;
  if (!examine_body(csound, ir, info->ip, ir->depth + 1, NULL, &body) ||
      ir->baseCount + body.calls > JIT_MAX_BASES - 8) /* some for variables */
    return 0;

  const int32_t byReference = info->newStyle && !body.setsRate;
  const int32_t slot = stateOffset + (int32_t)offsetof(UOPCODE, ar);
  const int32_t inputs = info->inchns, outputs = info->outchns;
  const JIT_TEMPLATE *jit = jit_of(info->ip);
  const int32_t gives = jit->gives;
  const JIR outer = *ir; /* for the names that the body replaces */
  int32_t copiesInputs = 0;
  int32_t done =
      lower_passed(csound, ir, info->out_arg_pool->head, op->outArgs, outputs,
                   slot, 1, byReference, gives, out) &&
      lower_passed(csound, ir, info->in_arg_pool->head, op->inArgs, inputs,
                   slot + outputs * (int32_t)sizeof(cs_float *), 0,
                   byReference, gives, in);
  if (info->newStyle && !byReference) /* these can be given again */
    for (int32_t i = 0; done && i < outputs; i++)
      done = out[i].type != &CS_VAR_TYPE_I;
  if (done) {
    for (int32_t i = 0; byReference && i < inputs; i++)
      copiesInputs |= is_passed(out, outputs, in[i].value);
    const int32_t base =
        add_base(csound, ir, JIT_BASE_CALL, ir->base, stateOffset);
    ir->bases[base].serial = jit->serial;
    ir->bases[base].byReference = byReference;
    ir->bases[base].copiesInputs = copiesInputs;
    ir->bases[base].enters = body.enters;
    ir->bases[base].gives = gives || byReference;
    inlining->calls[base] = op;
    if (body.enters) {
      emit(csound, ir, JIR_ENTER, JIR_BLOCK, -1, -1, -1, base);
      ir->reaches = 1;
    } else {
      if (ir->counterCount == 0)
        add_base(csound, ir, JIT_BASE_COUNTS, 0, 0);
      int32_t counter = add_value(csound, ir, JIR_MEMORY, 0, "(runs)");
      ir->values[counter].counter = base;
      ir->counterCount++;
      emit(csound, ir, JIR_ADD, JIR_BLOCK, counter, counter,
           constant_value(csound, ir, FL(1.0)), -1);
    }

    ir->instr = info->ip;
    ir->performs = jit->performs;
    ir->byReference = 0; /* its variables are all accounted for */
    ir->base = base;
    ir->enters = body.enters;
    ir->firstLabel = ir->labelCount;
    ir->labelCount += body.labels;
    ir->bodies[++ir->depth] = info->ip;
    collect_names(csound, ir, 0, INT32_MAX);
    done = ir->reason[0] == '\0' &&
           lower_received(csound, ir, &body, in, inputs, out, outputs,
                          byReference) &&
           lower_body(csound, ir, 0, INT32_MAX) &&
           lower_returned(csound, ir, &body, out, outputs, byReference);
    csound->Free(csound, ir->names);
    ir->instr = outer.instr;
    ir->performs = outer.performs;
    ir->byReference = outer.byReference;
    ir->base = outer.base;
    ir->enters = outer.enters;
    ir->firstLabel = outer.firstLabel;
    ir->depth = outer.depth;
    ir->names = outer.names;
    ir->nameMask = outer.nameMask;
    if (body.enters) { /* the interpreter could go on from here */
      flush_audio(csound, ir);
      emit(csound, ir, JIR_LEAVE, JIR_BLOCK, -1, -1, -1, base);
    }
  }
  if (!done || ir->reason[0] != '\0') {
    if (inlining->culprit == NULL)
      inlining->culprit = op;
    return jit_ir_reject(ir, "%s can't be inlined", info->name);
  }
  inlining->done++;
  return 1;
}

/* The opcodes numbered from up to but not including to. */
static int32_t lower_body(CSOUND *csound, JIR *ir, int32_t from, int32_t to) {
  const int32_t loop = ir->shape == JIT_SAMPLE_LOOP;
  int32_t stateOffset = first_opcode(ir->instr), label = ir->firstLabel;
  int32_t at = 0;
  for (const OPTXT *node = ir->instr->nxtop;
       node != NULL && !jit_ir_is_end(&node->t); node = node->nxtop, at++) {
    const TEXT *op = &node->t;
    int32_t outside = at < from || at >= to;
    if (is_label(op)) {
      if (!outside) {
        flush_audio(csound, ir);
        emit(csound, ir, JIR_LABEL, JIR_BLOCK, -1, -1, -1, label);
      }
      label++;
    } else if (!op_performs(ir, op, at)) {
      if (!loop && ir->depth == 0 && !strcmp(op->oentry->opname, "xout"))
        keep_outputs(csound, ir, op->inArgs);
      lower_init_only(csound, ir, op);
    } else if (!outside && !lower_udo(csound, ir, op, stateOffset) &&
               ir->reason[0] == '\0' &&
               !lower_inline(csound, ir, op, stateOffset) &&
               !lower_array(csound, ir, op, stateOffset) &&
               !lower_sample(csound, ir, op, stateOffset) &&
               !lower_call(csound, ir, op, stateOffset)) {
      return 0;
    }
    if (ir->reason[0] != '\0')
      return 0; /* it is too large */
    stateOffset += (int32_t)op->oentry->dsblksiz;
  }
  return 1;
}

/* Keep as few counters as will do. A body that runs whenever the code does
   needs none, and those that follow each other can have one together. */
static void share_counters(CSOUND *csound, JIR *ir) {
  int32_t *labels = csound->Calloc(
      csound, ((size_t)ir->labelCount + 1) * sizeof(int32_t));
  int32_t *spans = csound->Calloc(
      csound, ((size_t)ir->codeCount + 2) * sizeof(int32_t));
  int32_t spanned = 0, exits = 0, last = -1, kept = 0;
  ir->counterCount = 0;
  for (int32_t i = 0; i < ir->codeCount; i++)
    if (ir->code[i].op == JIR_LABEL)
      labels[ir->code[i].arg] = i;
  for (int32_t i = 0; i < ir->codeCount; i++)
    if (ir->code[i].op > JIR_LABEL) { /* some paths leave these out, or */
      int32_t to = labels[ir->code[i].arg]; /* pass them again */
      spans[to > i ? i + 1 : to]++;
      spans[to > i ? to : i + 1]--;
    }
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const JIR_INSTR in = ir->code[i];
    spanned += spans[i];
    if (in.dst >= 0 && ir->values[in.dst].counter) {
      JIT_BASE *call = &ir->bases[ir->values[in.dst].counter];
      if (spanned == 0 && !exits) {
        call->counter = -1;
        continue;
      }
      if (last >= 0) {
        call->counter = last;
        continue;
      }
      call->counter = last = ir->counterCount++;
      for (int32_t j = 1; j < ir->baseCount; j++)
        if (ir->bases[j].kind == JIT_BASE_COUNTS)
          ir->values[in.dst].base = j;
      ir->values[in.dst].offset = last * (int32_t)sizeof(cs_float);
    } else if (in.op >= JIR_LABEL || jit_ir_can_stop(&in) ||
               jit_ir_can_fail(&in)) {
      last = -1;
      exits |= jit_ir_can_stop(&in) || jit_ir_can_fail(&in);
    }
    ir->code[kept++] = in;
  }
  ir->codeCount = kept;
  csound->Free(csound, spans);
  csound->Free(csound, labels);
}

int32_t jit_ir_is_dead(const JIR *ir, int32_t value, int32_t i) {
  enum { FURTHEST = 400 }; /* it is only worth a short look */
  int32_t joined = 0; /* where all paths from op i have met again */
  if (ir->shape != JIT_SAMPLE_LOOP || ir->values[value].kind != JIR_MEMORY ||
      (i >= 0 && jit_ir_can_fail(&ir->code[i])))
    return 0;
  for (int32_t at = i + 1; at < ir->codeCount && at <= i + FURTHEST; at++) {
    const JIR_INSTR *in = &ir->code[at];
    if (in->a == value || in->b == value || in->c == value ||
        (in->op == JIR_SELECT && in->dst == value))
      return 0;
    /* these can end the loop, or read any variable */
    if (jit_ir_can_stop(in) || jit_ir_can_fail(in))
      return 0;
    if (in->dst == value)
      return at >= joined && !jit_ir_hoisted(ir, in);
    if (in->op > JIR_LABEL) {
      int32_t to = at + 1;
      while (to < ir->codeCount && to <= i + FURTHEST &&
             (ir->code[to].op != JIR_LABEL || ir->code[to].arg != in->arg))
        to++;
      if (to >= ir->codeCount || to > i + FURTHEST) /* or it goes back */
        return 0;
      if (to > joined)
        joined = to;
    }
  }
  return 0;
}

static void find_ranges(JIR *ir) {
  int32_t begin = 0;
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const JIR_INSTR *in = &ir->code[i];
    const int32_t used[4] = {in->a, in->b, in->c, in->dst};
    for (int32_t j = 0; j < 4; j++) {
      if (used[j] < 0) continue;
      JIR_VALUE *value = &ir->values[used[j]];
      if (value->first < 0) value->first = i;
      value->last = i;
      if (j < 3) value->uses++;
      else value->defs++;
    }
    /* What a loop reads must last until its last pass. */
    if (in->op == JIR_LOOP_BEGIN)
      begin = i;
    for (int32_t j = begin + 1; in->op == JIR_LOOP_END && j < i; j++) {
      const int32_t read[2] = {ir->code[j].a, ir->code[j].b};
      for (int32_t k = 0; k < 2; k++)
        if (read[k] >= 0 && ir->values[read[k]].first < begin)
          ir->values[read[k]].last = i;
    }
  }
}

/* What place_values() needs to know of a label. */
enum { LABEL_PASSED = 1, LABEL_LOOPED = 2 };

/* Mark the values that some path reads before writing them in the same sample,
   or since it came to a label that a branch leads back to. So no branch back is
   taken while one of the others is needed, and that is from its first op to its
   last. One pass will do, as what those labels lead to starts from nothing. */
static void find_stale(CSOUND *csound, const JIR *ir, const uint8_t *kinds,
                       uint8_t *stale) {
  size_t size = (size_t)ir->valueCount;
  uint8_t *state = csound->Calloc(csound, size * (size_t)(ir->labelCount + 1));
  uint8_t *labels = state + size;
  memset(labels, 1, size * (size_t)ir->labelCount);
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const JIR_INSTR *in = &ir->code[i];
    if (in->a >= 0 && !state[in->a]) stale[in->a] = 1;
    if (in->b >= 0 && !state[in->b]) stale[in->b] = 1;
    if (in->c >= 0 && !state[in->c]) stale[in->c] = 1;
    if (in->dst >= 0) state[in->dst] = 1;
    if (in->op < JIR_LABEL) continue; /* the rest name labels */
    uint8_t *label = labels + size * (size_t)in->arg;
    if (in->op == JIR_LABEL && kinds[in->arg] == LABEL_LOOPED)
      memset(state, 0, size);
    else if (in->op == JIR_LABEL)
      for (size_t v = 0; v < size; v++) state[v] &= label[v];
    else
      for (size_t v = 0; v < size; v++) label[v] &= state[v];
    if (in->op == JIR_JUMP) /* nothing falls through to what follows */
      memset(state, 1, size);
  }
  csound->Free(csound, state);
}

/* Decide where each value lives. Compiler temporaries (#names) need no memory
   if they are written before they are read, and if no call or loop comes
   between: the interpreter can take over after a call. */
static void place_values(CSOUND *csound, JIR *ir) {
  uint8_t *labels = csound->Calloc(csound, (size_t)ir->labelCount + 1);
  uint8_t *stale = csound->Calloc(csound, (size_t)ir->valueCount + 1);
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const JIR_INSTR *in = &ir->code[i];
    if (in->op == JIR_LABEL)
      labels[in->arg] = LABEL_PASSED;
    else if (in->op > JIR_LABEL && labels[in->arg])
      labels[in->arg] = LABEL_LOOPED; /* a jump back to it */
  }
  find_stale(csound, ir, labels, stale);
  for (int32_t v = 0; v < ir->valueCount; v++) {
    JIR_VALUE *value = &ir->values[v];
    if (value->kind != JIR_MEMORY)
      continue;
    int32_t temporary = ((value->name != NULL && value->name[0] == '#') ||
                         value->local) &&
                        value->defs > 0 && !stale[v] && !value->exposed &&
                        !value->output && !value->shared;
    if (temporary) { /* code that nothing leads to can read it first */
      const JIR_INSTR *in = &ir->code[value->first];
      temporary = in->dst == v && in->a != v && in->b != v && in->c != v;
    }
    for (int32_t i = value->first + 1; temporary && i < value->last; i++)
      if (jit_ir_can_stop(&ir->code[i]) || ir->code[i].op == JIR_ENTER ||
          (ir->code[i].op == JIR_LABEL && labels[ir->code[i].arg] == LABEL_LOOPED))
        temporary = 0;
    if (temporary)
      value->kind = JIR_TEMPORARY;
    else
      /* Opcodes, and in a loop the caller's inputs, can be other names for
         what is shared. Otherwise jit_bind rules that out. */
      value->inMemory = (value->exposed && ir->calls) || ir->reinit ||
                        (value->shared &&
                         (ir->calls || (value->defs > 0 &&
                                        ir->shape == JIT_SAMPLE_LOOP &&
                                        ir->instr->opcode_info != NULL)));
    if (value->shared && value->defs > 0)
      ir->sharedWrites = 1;
  }
  for (int32_t v = 0; v < ir->valueCount; v++)
    if (ir->values[v].shared && ir->values[v].slot >= 0)
      ir->bindings[ir->values[v].leader].written =
          ir->values[v].defs > 0 || ir->values[v].written;
  csound->Free(csound, stale);
  csound->Free(csound, labels);
}

int32_t jit_ir_hoisted(const JIR *ir, const JIR_INSTR *in) {
  return in->op == JIR_LOAD_INPUT && in->rate == JIR_BLOCK && !ir->calls &&
         !ir->sharedWrites && ir->values[in->dst].defs == 1;
}

int32_t jit_ir_sets_one_sample(const INSTRTXT *instr) {
  int32_t one = 0;
  for (const OPTXT *node = instr->nxtop; node != NULL; node = node->nxtop) {
    const ARG *arg = node->t.inArgs;
    if (node->t.oentry != NULL && node->t.oentry->opname != NULL &&
        !strcmp(node->t.oentry->opname, "setksmps"))
      one = arg != NULL && arg->type == ARG_CONSTANT &&
            ((const CS_VAR_MEM *)arg->argPtr)->value == FL(1.0);
  }
  return one;
}

static void skip_call(JIR_INLINING *inlining, int32_t base) {
  if (!is_skipped(inlining, inlining->calls[base]) &&
      inlining->skippedCount < JIR_MAX_SKIPPED)
    inlining->skipped[inlining->skippedCount++] = inlining->calls[base];
}

/* A call to an opcode leaves few registers as they are, or none. So a body that
   goes over single samples in a loop, and calls nothing, is slower among calls
   than on its own. Leave those out, with the bodies around them that call
   nothing either. Returns how many there were. */
static int32_t skip_sample_loops(JIR *ir) {
  JIR_INLINING *inlining = ir->inlining;
  const int32_t before = inlining->skippedCount;
  for (int32_t i = 0; i < ir->codeCount; i++) {
    int32_t start = 0, base = ir->code[i].base, samples = 0;
    if (ir->code[i].op != JIR_JUMP && ir->code[i].op != JIR_JUMP_IF &&
        ir->code[i].op != JIR_JUMP_IF_NOT)
      continue;
    while (start < i && (ir->code[start].op != JIR_LABEL ||
                         ir->code[start].arg != ir->code[i].arg))
      start++;
    for (; start < i; start++)
      samples |= ir->code[start].op == JIR_SAMPLE_GET ||
                 ir->code[start].op == JIR_SAMPLE_SET;
    if (!samples || base == 0 || ir->bases[base].enters)
      continue;
    while (ir->bases[base].from != 0 && !ir->bases[ir->bases[base].from].enters)
      base = ir->bases[base].from;
    skip_call(inlining, base);
  }
  return inlining->skippedCount - before;
}

/* Every inlined call is checked at the start of a block, also one in a branch
   that is not taken. Inlining a body that calls opcodes gains little, and with
   blocks of one sample less than that. So leave out those that may not run.
   Returns how many there were. */
static int32_t skip_rare_bodies(CSOUND *csound, JIR *ir) {
  const int32_t before = ir->inlining->skippedCount;
  int32_t open = 0; /* the furthest that a branch before here leads */
  int32_t *at = csound->Calloc(csound, (ir->labelCount + 1) * sizeof(int32_t));
  for (int32_t i = 0; i < ir->codeCount; i++)
    if (ir->code[i].op == JIR_LABEL)
      at[ir->code[i].arg] = i;
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const JIR_INSTR *in = &ir->code[i];
    if ((in->op == JIR_JUMP || in->op == JIR_JUMP_IF ||
         in->op == JIR_JUMP_IF_NOT) && at[in->arg] > open)
      open = at[in->arg];
    else if (in->op == JIR_ENTER && i < open)
      skip_call(ir->inlining, in->arg);
  }
  csound->Free(csound, at);
  return ir->inlining->skippedCount - before;
}

static int32_t build(CSOUND *csound, JIR *ir, INSTRTXT *instr, int32_t shape,
                     int32_t from, int32_t to, const uint8_t *performs,
                     JIR_INLINING *inlining) {
  const OPCODINFO *info = instr->opcode_info;
  const TEXT *xin = NULL, *xout = NULL;
  int32_t loop = shape == JIT_SAMPLE_LOOP, labels = 0;
  memset(ir, 0, sizeof(*ir));
  ir->shape = shape;
  ir->instr = ir->bodies[0] = instr;
  ir->performs = performs != NULL ? performs
                 : jit_of(instr) != NULL ? jit_of(instr)->performs : NULL;
  ir->byReference = info != NULL && info->newStyle;
  ir->inlining = inlining;

  for (OPTXT *node = instr->nxtop; node != NULL; node = node->nxtop) {
    const TEXT *op = &node->t;
    if (op->oentry == NULL || op->oentry->opname == NULL)
      return jit_ir_reject(ir, "an opcode is unresolved");
    const char *name = op->oentry->opname;
    if (!strcmp(name, "xin")) {
      if (xin != NULL && loop)
        return jit_ir_reject(ir, "more than one xin");
      xin = op;
    } else if (!strcmp(name, "xout")) {
      if (xout != NULL && loop)
        return jit_ir_reject(ir, "more than one xout");
      xout = op;
    } else if (sets_rate(name)) {
      ir->byReference = 0; /* as udo_call_is_pass_by_ref has it */
    } else if (is_label(op)) {
      ir->labelCount++;
    } else if (entry_perf(op->oentry) == (SUBR)reinit) {
      ir->inlining = NULL; /* it can set up the calls anew */
    }
  }
  collect_names(csound, ir, from, to);
  if (loop && info != NULL && !lower_inputs(csound, ir, info, xin))
    return 0;
  if (!lower_body(csound, ir, from, to))
    return 0;
  flush_audio(csound, ir);
  if (loop && info != NULL && !lower_outputs(csound, ir, info, xout))
    return 0;
  for (int32_t i = 0; i < ir->codeCount; i++)
    labels += ir->code[i].op == JIR_LABEL;
  if ((!loop || info == NULL) && ir->codeCount == labels)
    jit_ir_reject(ir, "it has no performance code");
  for (int32_t i = 0; i < ir->baseCount; i++)
    if (i > 0 && ir->bases[i].enters && !ir->calls)
      jit_ir_reject(ir, "it calls no opcode after all"); /* see put_code */
  if (ir->inlining != NULL && ir->calls && ir->reason[0] == '\0' &&
      (ir->shape == JIT_ANY_BLOCK ? skip_sample_loops(ir)
                                  : skip_rare_bodies(csound, ir)) > 0) {
    ir->inlining->again = 1;
    jit_ir_reject(ir, "some calls are better left alone");
  }
  if (ir->reason[0] != '\0')
    return 0;
  if (ir->baseCount > 0)
    share_counters(csound, ir);
  find_ranges(ir);
  place_values(csound, ir);
  return 1;
}

int32_t jit_ir_build(CSOUND *csound, JIR *ir, INSTRTXT *instr,
                     int32_t shape, const uint8_t *performs) {
  return build(csound, ir, instr, shape, 0, INT32_MAX, performs, NULL);
}

int32_t jit_ir_build_part(CSOUND *csound, JIR *ir, INSTRTXT *instr,
                          int32_t shape, int32_t from, int32_t to) {
  return build(csound, ir, instr, shape, from, to, NULL, NULL);
}

int32_t jit_ir_build_inlined(CSOUND *csound, JIR *ir, INSTRTXT *instr,
                             int32_t shape) {
  JIR_INLINING inlining = {.skippedCount = 0};
  for (;;) {
    inlining.culprit = NULL;
    inlining.caller = NULL;
    inlining.done = inlining.again = 0;
    int32_t built = build(csound, ir, instr, shape, 0, INT32_MAX, NULL, &inlining);
    ir->inlining = NULL;
    if (built)
      return inlining.done > 0;
    if (inlining.again) {
      jit_ir_free(csound, ir);
      continue;
    }
    if (inlining.caller != NULL && inlining.callerCount < JIR_MAX_SKIPPED) {
      inlining.callers[inlining.callerCount++] = inlining.caller;
      jit_ir_free(csound, ir);
      continue;
    }
    if (inlining.culprit == NULL || inlining.skippedCount == JIR_MAX_SKIPPED)
      return 0;
    inlining.skipped[inlining.skippedCount++] = inlining.culprit;
    jit_ir_free(csound, ir);
  }
}

/* The voices that go on from some point: some of them, by a bool value, or
   one of these. */
enum { EVERY = -1, NOBODY = -2 };

typedef struct {
  CSOUND *csound;
  JIR *ir;
  const JIR_INSTR *old;
  int32_t oldCount;
  int32_t *same;    /* by label: the first of the labels right after another */
  int32_t *at;      /* by label: where it is */
  int32_t *waiting; /* by label: the voices that jumped there */
  int32_t *joined;  /* by label: the voices that go on from there, or NOBODY if
                       not known */
  int32_t active;
} MASKING;

static int32_t mask_op(MASKING *m, JIR_OP op, int32_t a, int32_t b) {
  int32_t mask = add_value(m->csound, m->ir, JIR_TEMPORARY, 1, NULL);
  emit(m->csound, m->ir, op, JIR_BLOCK, mask, a, b, -1);
  return mask;
}

static int32_t either(MASKING *m, int32_t a, int32_t b) {
  if (a == EVERY || b == NOBODY) return a;
  if (b == EVERY || a == NOBODY) return b;
  return mask_op(m, JIR_OR, a, b);
}

/* Whether all voices that are active at i, and no others, go on from label
   to: no branch leads into what is between, nor from there past the label. */
static int32_t closed(const MASKING *m, int32_t i, int32_t to) {
  for (int32_t j = 0; j < m->oldCount; j++) {
    const JIR_INSTR *in = &m->old[j];
    if (in->op <= JIR_LABEL || j == i || m->same[in->arg] == to)
      continue;
    int32_t target = m->at[in->arg];
    if ((j > i && j < m->at[to]) != (target > i && target < m->at[to]))
      return 0;
  }
  return 1;
}

static void mask_branch(MASKING *m, int32_t i) {
  /* Shorter ones cost less to run than to test for. */
  enum { WORTH_A_TEST = 8 };
  const JIR_INSTR *in = &m->old[i];
  int32_t label = m->same[in->arg], active = m->active, taken = active;
  if (m->at[label] < i) {
    jit_ir_reject(m->ir, "it has a loop");
    return;
  }
  if (in->op != JIR_JUMP) {
    const JIR_VALUE *test = &m->ir->values[in->a];
    /* the condition can change before its voices meet again */
    int32_t holds = test->kind == JIR_TEMPORARY && test->defs == 1
                        ? in->a : mask_op(m, JIR_MOVE, in->a, -1);
    int32_t yes = active == EVERY ? holds : mask_op(m, JIR_AND, active, holds);
    int32_t no = active == EVERY ? mask_op(m, JIR_NOT, holds, -1)
                                 : mask_op(m, JIR_AND_NOT, active, holds);
    int32_t inside = closed(m, i, label);
    if (inside && m->joined[label] == NOBODY)
      m->joined[label] = either(m, active, m->waiting[label]);
    taken = in->op == JIR_JUMP_IF ? yes : no;
    m->active = in->op == JIR_JUMP_IF ? no : yes;
    if (inside && m->at[label] - i > WORTH_A_TEST)
      emit(m->csound, m->ir, JIR_JUMP_IF_NONE, JIR_BLOCK, -1, m->active, -1,
           label);
  } else {
    m->active = NOBODY;
  }
  m->waiting[label] = either(m, m->waiting[label], taken);
}

static void mask_label(MASKING *m, int32_t label) {
  int32_t left = 0;
  if (m->same[label] != label)
    return;
  emit(m->csound, m->ir, JIR_LABEL, JIR_BLOCK, -1, -1, -1, label);
  int32_t arrived = m->waiting[label];
  m->waiting[label] = NOBODY;
  for (int32_t i = 0; i < m->ir->labelCount; i++)
    left |= m->waiting[i] != NOBODY;
  if (!left)
    m->active = EVERY; /* nobody is anywhere else */
  else if (m->joined[label] != NOBODY)
    m->active = m->joined[label];
  else
    m->active = either(m, m->active, arrived);
}

/* Drop what works out temporaries that nothing reads. */
static void drop_unused(JIR *ir) {
  int32_t kept = ir->codeCount;
  for (int32_t i = ir->codeCount - 1; i >= 0; i--) {
    const JIR_INSTR in = ir->code[i];
    if (in.dst >= 0 && ir->values[in.dst].kind == JIR_TEMPORARY &&
        ir->values[in.dst].uses == 0) {
      if (in.a >= 0) ir->values[in.a].uses--;
      if (in.b >= 0) ir->values[in.b].uses--;
      if (in.c >= 0) ir->values[in.c].uses--;
    } else {
      ir->code[--kept] = in;
    }
  }
  ir->codeCount -= kept;
  memmove(ir->code, ir->code + kept, (size_t)ir->codeCount * sizeof(JIR_INSTR));
}

static void count_uses(JIR *ir) {
  for (int32_t i = 0; i < ir->valueCount; i++) {
    JIR_VALUE *value = &ir->values[i];
    value->first = value->last = -1;
    value->uses = value->defs = 0;
  }
  find_ranges(ir);
}

int32_t jit_ir_mask(CSOUND *csound, JIR *ir) {
  if (ir->shape != JIT_SAMPLE_LOOP || ir->calls)
    return jit_ir_reject(ir, "it calls %s", ir->called);
  if (ir->arrays)
    return jit_ir_reject(ir, "it uses arrays, or a power that could be 0^0");
  for (int32_t i = 0; i < ir->valueCount; i++)
    if (ir->values[i].kind == JIR_MEMORY && ir->values[i].first >= 0 &&
        (ir->values[i].shared || ir->values[i].inMemory))
      return jit_ir_reject(ir, "it uses a variable that is not its own");

  size_t labels = (size_t)ir->labelCount + 1;
  int32_t *tables = csound->Calloc(csound, 4 * labels * sizeof(int32_t));
  uint8_t *defined = csound->Calloc(csound, (size_t)ir->valueCount + 1);
  MASKING m = {.csound = csound, .ir = ir, .old = ir->code,
               .oldCount = ir->codeCount, .same = tables,
               .at = tables + labels, .waiting = tables + 2 * labels,
               .joined = tables + 3 * labels, .active = EVERY};
  for (int32_t i = 0; i < ir->labelCount; i++) {
    m.same[i] = i;
    m.at[i] = -1; /* it is not in the code: as good as a loop */
    m.waiting[i] = m.joined[i] = NOBODY;
  }
  for (int32_t i = 0; i < ir->codeCount; i++)
    if (m.old[i].op == JIR_LABEL) {
      m.at[m.old[i].arg] = i;
      if (i > 0 && m.old[i - 1].op == JIR_LABEL)
        m.same[m.old[i].arg] = m.same[m.old[i - 1].arg];
    }
  ir->code = NULL;
  ir->codeCount = ir->codeSpace = 0;
  for (int32_t i = 0; i < m.oldCount && ir->reason[0] == '\0'; i++) {
    const JIR_INSTR *in = &m.old[i];
    int32_t masked = in->op == JIR_FUNCTION || in->op == JIR_CHECK_DIVISOR;
    int32_t b = masked && m.active >= 0 ? m.active : in->b;
    if (in->op == JIR_LABEL) {
      mask_label(&m, in->arg);
    } else if (m.active == NOBODY) {
      continue;
    } else if (in->op > JIR_LABEL) {
      mask_branch(&m, i);
    } else if (in->dst < 0 || m.active == EVERY ||
               (ir->values[in->dst].kind == JIR_TEMPORARY &&
                !defined[in->dst])) {
      /* what the other voices get here is never read */
      emit(csound, ir, in->op, in->rate, in->dst, in->a, b, in->arg);
      ir->code[ir->codeCount - 1].c = in->c;
    } else {
      int32_t result = in->a;
      if (in->op != JIR_MOVE) {
        result = add_value(csound, ir, JIR_TEMPORARY,
                           ir->values[in->dst].isBool, NULL);
        emit(csound, ir, in->op, in->rate, result, in->a, b, in->arg);
        ir->code[ir->codeCount - 1].c = in->c;
      }
      emit(csound, ir, JIR_SELECT, in->rate, in->dst, result, m.active, -1);
    }
    if (in->dst >= 0)
      defined[in->dst] = 1;
  }
  csound->Free(csound, (void *)m.old);
  csound->Free(csound, defined);
  csound->Free(csound, tables);
  if (ir->reason[0] != '\0')
    return 0;
  count_uses(ir);
  drop_unused(ir);
  count_uses(ir);
  return 1;
}

void jit_ir_free(CSOUND *csound, JIR *ir) {
  csound->Free(csound, ir->values);
  csound->Free(csound, ir->code);
  csound->Free(csound, ir->bindings);
  csound->Free(csound, ir->names);
  csound->Free(csound, ir->bases);
  ir->names = NULL;
  ir->bases = NULL;
  ir->values = NULL;
  ir->code = NULL;
  ir->bindings = NULL;
}

static void dump_value(CSOUND *csound, const JIR *ir, int32_t index) {
  if (index < 0) return;
  const JIR_VALUE *value = &ir->values[index];
  if (value->kind == JIR_CONSTANT)
    csound->Message(csound, " %.17g", (cs_double)value->number);
  else
    csound->Message(csound, " v%d%s%s%s", (int)index,
                    value->name ? ":" : "", value->name ? value->name : "",
                    value->inMemory ? "[memory]" : "");
}

void jit_ir_dump(CSOUND *csound, const JIR *ir) {
  static const char *names[] = {
      "move", "add", "sub", "mul", "div", "abs", "sqrt",
      "floor", "ceil", "round", "trunc", "fraction", "power_of_two",
      "finite_or",
      "gt", "ge", "lt", "le", "eq", "ne", "and", "or", "not", "function",
      "check_divisor", "and_not",
      "select", "load_input", "store_output", "call", "enter", "leave",
      "array_get", "array_set", "array_get_block", "array_set_block",
      "array_length", "sample_get", "sample_set", "check_power",
      "splat", "loop_begin", "loop_end", "load_audio", "store_audio",
      "clear_edges", "copy_edges", "first_sample",
      "label", "may_jump", "jump", "jump_if", "jump_if_not",
      "jump_if_none"};
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const JIR_INSTR *in = &ir->code[i];
    csound->Message(csound, "  %-6s %s",
                    in->rate == JIR_SAMPLE ? "sample" : "block",
                    names[in->op]);
    int32_t audio = in->op >= JIR_LOAD_AUDIO && in->op <= JIR_FIRST_SAMPLE;
    if (audio) dump_value(csound, ir, in->arg);
    else if (in->op == JIR_FUNCTION)
      csound->Message(csound, " %s", jit_functions[in->arg].name);
    else if (in->arg >= 0) csound->Message(csound, " @%d", (int)in->arg);
    dump_value(csound, ir, in->dst);
    if (in->dst >= 0 && in->a >= 0) csound->Message(csound, " <-");
    dump_value(csound, ir, in->a);
    dump_value(csound, ir, in->b);
    dump_value(csound, ir, in->c);
    for (int32_t j = 0; in->op >= JIR_ARRAY_GET &&
                        in->op <= JIR_ARRAY_LENGTH && j < 2; j++)
      if (in->fixed[j] >= 0)
        csound->Message(csound, " [%d]", (int)in->fixed[j]);
    if (in->op == JIR_SAMPLE_GET || in->op == JIR_SAMPLE_SET ||
        in->op == JIR_COPY_EDGES)
      dump_value(csound, ir, in->fixed[0]);
    csound->Message(csound, "\n");
  }
}

#endif
