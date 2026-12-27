/*
  native_ir.c: build the native IR from a resolved UDO or instrument template.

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
#include "aops.h"
#include "csound_standard_types.h"
#include "entry.h"
#include "interlocks.h"
#include "ugens6.h"
#include <math.h>
#include <stdarg.h>
#include <stddef.h>

#define MAX_VALUES 16384

enum { KERNEL_BINARY, KERNEL_COMPARE, KERNEL_LOGIC, KERNEL_NOT, KERNEL_MOVE,
       KERNEL_DOWNSAMP, KERNEL_INTERP, KERNEL_BRANCH };

/* Match resolved callbacks, not names, so an overload or a plugin opcode
   with a familiar name is never mistaken for one of these. */
static const struct {
  SUBR perf;
  int32_t kernel;
  NIR_OP op;
  NIR_RATE rate;
} kernels[] = {
    {(SUBR)addkk, KERNEL_BINARY, NIR_ADD, NIR_BLOCK},
    {(SUBR)subkk, KERNEL_BINARY, NIR_SUB, NIR_BLOCK},
    {(SUBR)mulkk, KERNEL_BINARY, NIR_MUL, NIR_BLOCK},
    {(SUBR)divkk, KERNEL_BINARY, NIR_DIV, NIR_BLOCK},
    {(SUBR)addak, KERNEL_BINARY, NIR_ADD, NIR_SAMPLE},
    {(SUBR)subak, KERNEL_BINARY, NIR_SUB, NIR_SAMPLE},
    {(SUBR)mulak, KERNEL_BINARY, NIR_MUL, NIR_SAMPLE},
    {(SUBR)divak, KERNEL_BINARY, NIR_DIV, NIR_SAMPLE},
    {(SUBR)addka, KERNEL_BINARY, NIR_ADD, NIR_SAMPLE},
    {(SUBR)subka, KERNEL_BINARY, NIR_SUB, NIR_SAMPLE},
    {(SUBR)mulka, KERNEL_BINARY, NIR_MUL, NIR_SAMPLE},
    {(SUBR)addaa, KERNEL_BINARY, NIR_ADD, NIR_SAMPLE},
    {(SUBR)subaa, KERNEL_BINARY, NIR_SUB, NIR_SAMPLE},
    {(SUBR)mulaa, KERNEL_BINARY, NIR_MUL, NIR_SAMPLE},
    {(SUBR)gt, KERNEL_COMPARE, NIR_GT, NIR_BLOCK},
    {(SUBR)ge, KERNEL_COMPARE, NIR_GE, NIR_BLOCK},
    {(SUBR)lt, KERNEL_COMPARE, NIR_LT, NIR_BLOCK},
    {(SUBR)le, KERNEL_COMPARE, NIR_LE, NIR_BLOCK},
    {(SUBR)eq, KERNEL_COMPARE, NIR_EQ, NIR_BLOCK},
    {(SUBR)ne, KERNEL_COMPARE, NIR_NE, NIR_BLOCK},
    {(SUBR)and, KERNEL_LOGIC, NIR_AND, NIR_BLOCK},
    {(SUBR)or, KERNEL_LOGIC, NIR_OR, NIR_BLOCK},
    {(SUBR)b_not, KERNEL_NOT, NIR_NOT, NIR_BLOCK},
    {(SUBR)assign, KERNEL_MOVE, NIR_MOVE, NIR_BLOCK},
    {(SUBR)minit, KERNEL_MOVE, NIR_MOVE, NIR_BLOCK},
    {(SUBR)laassign, KERNEL_MOVE, NIR_MOVE, NIR_SAMPLE},
    {(SUBR)gaassign, KERNEL_MOVE, NIR_MOVE, NIR_SAMPLE},
    {(SUBR)upsamp, KERNEL_MOVE, NIR_MOVE, NIR_SAMPLE},
    {(SUBR)downsamp, KERNEL_DOWNSAMP, NIR_MOVE, NIR_BLOCK},
    {(SUBR)interp, KERNEL_INTERP, NIR_ADD, NIR_SAMPLE},
    {(SUBR)kgoto, KERNEL_BRANCH, NIR_JUMP, NIR_BLOCK},
    {(SUBR)kcgoto, KERNEL_BRANCH, NIR_JUMP_IF, NIR_BLOCK},
    {(SUBR)kngoto, KERNEL_BRANCH, NIR_JUMP_IF_NOT, NIR_BLOCK},
};

int32_t native_ir_reject(NIR *ir, const char *format, ...) {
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

static int32_t add_value(CSOUND *csound, NIR *ir, NIR_KIND kind,
                         int32_t isBool, const char *name) {
  if (ir->valueCount == MAX_VALUES)
    native_ir_reject(ir, "too many values");
  ir->values = grow(csound, ir->values, ir->valueCount, &ir->valueSpace,
                    sizeof(NIR_VALUE));
  NIR_VALUE *value = &ir->values[ir->valueCount];
  memset(value, 0, sizeof(*value));
  value->kind = kind;
  value->isBool = isBool;
  value->slot = -1;
  value->name = name;
  value->first = value->last = value->reg = -1;
  return ir->valueCount++;
}

static void emit(CSOUND *csound, NIR *ir, NIR_OP op, NIR_RATE rate,
                 int32_t dst, int32_t a, int32_t b, int32_t arg) {
  ir->code = grow(csound, ir->code, ir->codeCount, &ir->codeSpace,
                  sizeof(NIR_INSTR));
  ir->code[ir->codeCount++] = (NIR_INSTR){op, rate, dst, a, b, arg};
}

static int32_t constant_value(CSOUND *csound, NIR *ir, cs_float number) {
  for (int32_t i = 0; i < ir->valueCount; i++)
    if (ir->values[i].kind == NIR_CONSTANT &&
        !memcmp(&ir->values[i].number, &number, sizeof(number)))
      return i;
  int32_t value = add_value(csound, ir, NIR_CONSTANT, 0, NULL);
  ir->values[value].number = number;
  return value;
}

/* A place at a fixed offset from lclbas. */
static int32_t memory_value(CSOUND *csound, NIR *ir, int32_t offset,
                            int32_t isBool, const char *name) {
  for (int32_t i = 0; i < ir->valueCount; i++)
    if (ir->values[i].kind == NIR_MEMORY && !ir->values[i].shared &&
        ir->values[i].offset == offset)
      return i;
  int32_t value = add_value(csound, ir, NIR_MEMORY, isBool, name);
  ir->values[value].offset = offset;
  return value;
}

/* The entry for this variable or p-field in the table, which has room for
   every argument. */
static NIR_NAME *find_name(NIR *ir, const void *key) {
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

static void count_names(NIR *ir, const ARG *arg, int32_t io, int32_t outside) {
  for (; arg != NULL; arg = arg->next)
    if ((arg->type == ARG_LOCAL || arg->type == ARG_GLOBAL) &&
        arg->argPtr != NULL) {
      NIR_NAME *name = find_name(ir, arg->argPtr);
      name->count++;
      name->io |= io;
      name->outside |= outside;
    }
}

/* Note how often the body names each variable, and which ones xin and xout
   name. */
static void collect_names(CSOUND *csound, NIR *ir, int32_t from, int32_t to) {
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
  ir->names = csound->Calloc(csound, size * sizeof(NIR_NAME));
  ir->nameMask = size - 1;
  for (const OPTXT *op = ir->instr->nxtop; op != NULL; op = op->nxtop, at++) {
    int32_t outside = at < from || at >= to;
    int32_t io = !strcmp(op->t.oentry->opname, "xin") ||
                 !strcmp(op->t.oentry->opname, "xout");
    count_names(ir, op->t.inArgs, io, outside);
    count_names(ir, op->t.outArgs, io, outside);
  }
}

/* Record that the pointer at slot leads to this value. Each slot is bound
   once, since each argument is lowered once. */
static void bind_value(CSOUND *csound, NIR *ir, int32_t value, int32_t slot) {
  NIR_VALUE *v = &ir->values[value];
  if (v->shared && v->slot < 0) {
    v->slot = slot;
    v->leader = ir->bindingCount;
  }
  ir->bindings = grow(csound, ir->bindings, ir->bindingCount,
                      &ir->bindingSpace, sizeof(NATIVE_BINDING));
  ir->bindings[ir->bindingCount] = (NATIVE_BINDING){
      slot, v->shared ? -1 : v->offset,
      v->shared ? v->leader : ir->bindingCount, 0};
  ir->bindingCount++;
}

/* The value an argument names, or -1 if it is not a scalar, audio or a finite
   constant. slot is where the opcode keeps its pointer, or -1 if the code will
   not use it. */
static int32_t argument_value(CSOUND *csound, NIR *ir, const ARG *arg,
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
    audio = type == &CS_VAR_TYPE_A && ir->shape == NATIVE_ANY_BLOCK;
  } else {
    return -1;
  }
  NIR_NAME *name = find_name(ir, key);
  int32_t value = name->value;
  if (value < 0) {
    int32_t shared = arg->type != ARG_LOCAL || (ir->byReference && name->io);
    name->value = value = add_value(csound, ir, audio ? NIR_AUDIO : NIR_MEMORY, isBool,
                      var != NULL ? var->varName : "(p-field)");
    ir->values[value].names = name->count;
    ir->values[value].output = name->outside;
    ir->values[value].shared = shared;
    if (!shared)
      ir->values[value].offset = var->memBlockIndex * (int32_t)sizeof(cs_float);
  }
  if (slot >= 0)
    bind_value(csound, ir, value, slot);
  return value;
}

static int32_t reject_argument(NIR *ir, const char *op, const ARG *arg) {
  const char *name = "an argument";
  if (arg->argPtr != NULL && (arg->type == ARG_LOCAL || arg->type == ARG_GLOBAL))
    name = ((const CS_VARIABLE *)arg->argPtr)->varName;
  return native_ir_reject(ir, "%s uses %s, which is not a local scalar number",
                          op, name);
}

static int32_t is_label(const TEXT *op) {
  return !strcmp(op->oentry->opname, "$label");
}

static int32_t is_end(const TEXT *op) {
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

/* Emit the pending audio ops as one loop. They all work sample by sample on
   whole blocks, so running them together for each sample gives what running
   them one after another does. */
static void flush_audio(CSOUND *csound, NIR *ir) {
  int32_t count = ir->pendingCount, known = 0;
  struct { int32_t value, temporary; } now[NIR_MAX_FUSED * 3];
  if (count == 0)
    return;
  for (int32_t i = 0; i < count; i++) { /* scalars are the same throughout */
    const int32_t operands[2] = {ir->pending[i].a, ir->pending[i].b};
    for (int32_t j = 0; j < 2; j++) {
      int32_t k = 0;
      if (operands[j] < 0 || ir->values[operands[j]].kind == NIR_AUDIO)
        continue;
      while (k < known && now[k].value != operands[j]) k++;
      if (k < known)
        continue;
      now[known].value = operands[j];
      now[known].temporary = add_value(csound, ir, NIR_TEMPORARY, 0, NULL);
      emit(csound, ir, NIR_SPLAT, NIR_BLOCK, now[known].temporary, operands[j],
           -1, -1);
      known++;
    }
  }
  emit(csound, ir, NIR_LOOP_BEGIN, NIR_SAMPLE, -1, -1, -1, -1);
  for (int32_t i = 0; i < count; i++) {
    const NIR_AUDIO_OP *op = &ir->pending[i];
    int32_t operands[2] = {op->a, op->b}, k, result;
    for (int32_t j = 0; j < 2; j++) {
      if (operands[j] < 0)
        continue;
      for (k = 0; k < known && now[k].value != operands[j]; k++);
      if (k == known) {
        now[known].value = operands[j];
        now[known].temporary = add_value(csound, ir, NIR_TEMPORARY, 0, NULL);
        emit(csound, ir, NIR_LOAD_AUDIO, NIR_SAMPLE, now[known].temporary, -1,
             -1, operands[j]);
        known++;
      }
      operands[j] = now[k].temporary;
    }
    if (op->op == NIR_MOVE) {
      result = operands[0];
    } else {
      result = add_value(csound, ir, NIR_TEMPORARY, 0, NULL);
      emit(csound, ir, op->op, NIR_SAMPLE, result, operands[0], operands[1],
           -1);
    }
    for (k = 0; k < known && now[k].value != op->dst; k++);
    now[k].value = op->dst;
    now[k].temporary = result;
    known += k == known;

    /* Store the last value it gets here, unless it is a compiler temporary
       that nothing outside this loop names. */
    int32_t names = 0, first = -1, last = -1;
    for (int32_t j = 0; j < count; j++) {
      const NIR_AUDIO_OP *other = &ir->pending[j];
      int32_t reads = (other->a == op->dst) + (other->b == op->dst);
      if (first < 0 && (reads || other->dst == op->dst))
        first = reads ? count : j;
      if (other->dst == op->dst) last = j;
      names += reads + (other->dst == op->dst);
    }
    const NIR_VALUE *dst = &ir->values[op->dst];
    if (last == i && (dst->name[0] != '#' || dst->shared || first == count ||
                      names != dst->names))
      emit(csound, ir, NIR_STORE_AUDIO, NIR_SAMPLE, -1, result, -1, op->dst);
  }
  emit(csound, ir, NIR_LOOP_END, NIR_SAMPLE, -1, -1, -1, -1);
  int32_t end = ir->codeCount;
  for (int32_t i = end - 1; ir->code[i].op != NIR_LOOP_BEGIN; i--) {
    int32_t clear = 0;
    if (ir->code[i].op != NIR_STORE_AUDIO)
      continue;
    for (int32_t j = 0; j < count; j++)
      clear |= ir->pending[j].dst == ir->code[i].arg && ir->pending[j].clear;
    if (clear)
      emit(csound, ir, NIR_CLEAR_EDGES, NIR_BLOCK, -1, -1, -1,
           ir->code[i].arg);
  }
  ir->pendingCount = 0;
}

static void add_audio(CSOUND *csound, NIR *ir, NIR_AUDIO_OP op) {
  /* Leave registers for the results: each different operand needs one. */
  enum { MAX_OPERANDS = 14 };
  int32_t seen[NIR_MAX_FUSED * 3], count = 0;
  for (int32_t i = 0; i <= ir->pendingCount; i++) {
    const NIR_AUDIO_OP *other = i < ir->pendingCount ? &ir->pending[i] : &op;
    const int32_t names[3] = {other->dst, other->a, other->b};
    for (int32_t j = 0; j < 3; j++) {
      int32_t k = 0;
      while (k < count && seen[k] != names[j]) k++;
      if (names[j] >= 0 && k == count) seen[count++] = names[j];
    }
  }
  if (ir->pendingCount == NIR_MAX_FUSED || count > MAX_OPERANDS)
    flush_audio(csound, ir);
  ir->pending[ir->pendingCount++] = op;
  ir->values[op.dst].written = 1;
}

/* A block-rate op can move ahead of pending audio ops, since it reads no
   audio, unless they read what it writes. */
static void before_scalar(CSOUND *csound, NIR *ir, int32_t dst) {
  for (int32_t i = 0; i < ir->pendingCount; i++)
    if (ir->pending[i].a == dst || ir->pending[i].b == dst) {
      flush_audio(csound, ir);
      return;
    }
}

/* One step of interp, in its order. */
static void lower_interp(CSOUND *csound, NIR *ir, int32_t dst, int32_t x,
                         int32_t stateOffset) {
  int32_t prev = memory_value(
      csound, ir, stateOffset + (int32_t)offsetof(INTERP, prev), 0,
      "(interp prev)");
  int32_t init = memory_value(
      csound, ir, stateOffset + (int32_t)offsetof(INTERP, init_k), 1,
      "(interp init_k)");
  int32_t from = add_value(csound, ir, NIR_TEMPORARY, 0, NULL);
  int32_t step = add_value(csound, ir, NIR_TEMPORARY, 0, NULL);
  int32_t started = ir->labelCount++;
  emit(csound, ir, NIR_JUMP_IF_NOT, NIR_BLOCK, -1, init, -1, started);
  emit(csound, ir, NIR_NOT, NIR_BLOCK, init, init, -1, -1); /* it was set */
  emit(csound, ir, NIR_MOVE, NIR_BLOCK, prev, x, -1, -1);
  emit(csound, ir, NIR_LABEL, NIR_BLOCK, -1, -1, -1, started);
  emit(csound, ir, NIR_FINITE_OR, NIR_SAMPLE, from, prev, x, -1);
  emit(csound, ir, NIR_SUB, NIR_SAMPLE, step, x, from, -1);
  emit(csound, ir, NIR_ADD, NIR_SAMPLE, dst, from, step, -1);
  emit(csound, ir, NIR_MOVE, NIR_BLOCK, prev, x, -1, -1);
}

/* x / y as x * (1 / y), if that is exact. */
static int32_t exact_reciprocal(CSOUND *csound, NIR *ir, int32_t y) {
  int exponent;
  if (ir->values[y].kind != NIR_CONSTANT ||
      fabs(frexp((double)ir->values[y].number, &exponent)) != 0.5 ||
      abs(exponent) > 100)
    return -1;
  return constant_value(csound, ir, FL(1.0) / ir->values[y].number);
}

/* Returns 0, having emitted nothing, if there is no native version of this
   opcode or not for these arguments. */
static int32_t lower_native(CSOUND *csound, NIR *ir, const TEXT *op,
                            int32_t stateOffset) {
  const ARG *a = op->inArgs, *b = a != NULL ? a->next : NULL;
  size_t i;
  for (i = 0; i < sizeof(kernels) / sizeof(kernels[0]); i++)
    if (kernels[i].perf == op->oentry->perf)
      break;
  if (i == sizeof(kernels) / sizeof(kernels[0]))
    return 0;

  int32_t kernel = kernels[i].kernel, dst = -1, x = -1, y = -1;
  int32_t blocks = ir->shape == NATIVE_ANY_BLOCK;
  int32_t audio = blocks && kernels[i].rate == NIR_SAMPLE;
  const int32_t pointer = (int32_t)sizeof(cs_float *);
  int32_t outSlot = stateOffset + (int32_t)sizeof(OPDS), inSlot;
  NIR_OP code = kernels[i].op;
  if (kernel == KERNEL_BRANCH) {
    if (code != NIR_JUMP) {
      if ((x = argument_value(csound, ir, a, 1, outSlot)) < 0)
        return 0;
      a = b;
    }
    int32_t label = a != NULL && a->type == ARG_LABEL
                        ? find_label(ir->instr, a->argPtr) : -1;
    if (label < 0)
      return 0;
    flush_audio(csound, ir);
    emit(csound, ir, code, NIR_BLOCK, -1, x, -1, label);
    return 1;
  }

  int32_t two = kernel == KERNEL_BINARY || kernel == KERNEL_COMPARE ||
                kernel == KERNEL_LOGIC;
  int32_t boolIn = kernel == KERNEL_LOGIC || kernel == KERNEL_NOT;
  int32_t boolOut = boolIn || kernel == KERNEL_COMPARE;
  if (op->outArgCount != 1 ||
      /* downsamp takes an option that a block of one makes no use of */
      (op->inArgCount != (two ? 2 : 1) &&
       (blocks || (kernel != KERNEL_DOWNSAMP && kernel != KERNEL_INTERP))))
    return 0;
  /* With -ffast-math, the compiler of the interpreter can turn this ramp into
     other arithmetic. Only the opcode itself gives the same bits. */
  if (blocks && kernel == KERNEL_INTERP)
    return 0;
  inSlot = outSlot +
           pointer * (kernels[i].perf == (SUBR)minit ? ASSIGNM_MAX : 1);
  if ((x = argument_value(csound, ir, a, boolIn, inSlot)) < 0 ||
      (two && (y = argument_value(csound, ir, b, boolIn, inSlot + pointer)) < 0))
    return 0;
  if (code == NIR_DIV && audio) { /* the same goes for division */
    if ((y = exact_reciprocal(csound, ir, y)) < 0)
      return 0;
    code = NIR_MUL;
  }
  /* The interpreter warns when it divides by zero. */
  if (code == NIR_DIV && (ir->values[y].kind != NIR_CONSTANT ||
                          ir->values[y].number == FL(0.0)))
    return 0;
  if ((dst = argument_value(csound, ir, op->outArgs, boolOut, outSlot)) < 0)
    return 0;

  int32_t first = blocks && kernel == KERNEL_DOWNSAMP;
  if ((ir->values[dst].kind == NIR_AUDIO) != audio ||
      (!audio && ((ir->values[x].kind == NIR_AUDIO) != first ||
                  (y >= 0 && ir->values[y].kind == NIR_AUDIO))))
    return 0;
  if (audio) {
    int32_t keeps = kernels[i].perf == (SUBR)gaassign ||
                    (kernel == KERNEL_BINARY &&
                     (op->oentry->flags & AOP_PRESERVE_INACTIVE));
    add_audio(csound, ir, (NIR_AUDIO_OP){code, dst, x, y, !keeps});
  } else if (first) {
    flush_audio(csound, ir);
    emit(csound, ir, NIR_FIRST_SAMPLE, NIR_BLOCK, dst, -1, -1, x);
  } else if (kernel == KERNEL_INTERP) {
    lower_interp(csound, ir, dst, x, stateOffset);
  } else {
    before_scalar(csound, ir, dst);
    emit(csound, ir, code, kernels[i].rate, dst, x, y, -1);
  }
  return 1;
}

/* Keep in memory what an opcode can reach through its arguments. Returns 1 if
   there is audio among them. */
static int32_t expose(CSOUND *csound, NIR *ir, const ARG *arg) {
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
static int32_t lower_call(CSOUND *csound, NIR *ir, const TEXT *op,
                          int32_t stateOffset) {
  /* the size of its block is not known until it is defined */
  if (op->oentry->flags & UNDEFINED)
    return native_ir_reject(ir, "%s is not defined yet", op->oentry->opname);
  flush_audio(csound, ir);
  int32_t audio = expose(csound, ir, op->inArgs);
  audio |= expose(csound, ir, op->outArgs);
  emit(csound, ir, NIR_CALL, audio ? NIR_SAMPLE : NIR_BLOCK, -1, -1, -1,
       stateOffset);
  ir->calls++;
  if (op->oentry->perf == (SUBR)reinit)
    ir->reinit = 1;
  for (const ARG *arg = op->inArgs; arg != NULL; arg = arg->next) {
    if (arg->type != ARG_LABEL)
      continue;
    int32_t label = find_label(ir->instr, arg->argPtr);
    if (label < 0)
      return native_ir_reject(ir, "%s has no label", op->oentry->opname);
    emit(csound, ir, NIR_MAY_JUMP, NIR_BLOCK, -1, -1, -1, label);
  }
  return 1;
}

/* An opcode that only runs at init can still keep a pointer to a variable, for
   another opcode or a host to use later. */
static void lower_init_only(CSOUND *csound, NIR *ir, const TEXT *op) {
  const char *name = op->oentry->opname;
  if (!strcmp(name, "xin") || !strcmp(name, "xout") ||
      !strcmp(name, "setksmps") || !strcmp(name, "init") ||
      !strncmp(name, "init.", 5))
    return;
  expose(csound, ir, op->inArgs);
  expose(csound, ir, op->outArgs);
}

/* Bind xin's locals to the caller's inputs. They are read before the body. */
static int32_t lower_inputs(CSOUND *csound, NIR *ir, const OPCODINFO *info,
                            const TEXT *xin) {
  const CS_VARIABLE *type = info->in_arg_pool->head;
  const ARG *arg = xin != NULL ? xin->outArgs : NULL;
  for (int32_t i = 0; i < info->inchns; i++) {
    if (type == NULL || arg == NULL)
      return native_ir_reject(ir, "xin does not match the inputs");
    int32_t before = ir->valueCount;
    int32_t local = argument_value(csound, ir, arg, 0, -1);
    if (local < 0)
      return reject_argument(ir, "xin", arg);
    if (ir->valueCount == before || ir->values[local].kind != NIR_MEMORY)
      return native_ir_reject(ir, "xin repeats a variable");
    if (type->varType == &CS_VAR_TYPE_A || type->varType == &CS_VAR_TYPE_K)
      emit(csound, ir, NIR_LOAD_INPUT,
           type->varType == &CS_VAR_TYPE_A ? NIR_SAMPLE : NIR_BLOCK, local, -1,
           -1, info->outchns + i);
    else if (type->varType != &CS_VAR_TYPE_I) /* copied to its local at init */
      return native_ir_reject(ir, "input %d is not a scalar number",
                              (int)i + 1);
    type = type->next;
    arg = arg->next;
  }
  return arg == NULL ? 1
                     : native_ir_reject(ir, "xin does not match the inputs");
}

/* The caller copies outputs from the variables that xout names. */
static void keep_outputs(CSOUND *csound, NIR *ir, const ARG *arg) {
  for (; arg != NULL; arg = arg->next) {
    int32_t value = argument_value(csound, ir, arg, 0, -1);
    if (value < 0)
      value = argument_value(csound, ir, arg, 1, -1);
    if (value >= 0)
      ir->values[value].output = 1;
  }
}

static int32_t lower_outputs(CSOUND *csound, NIR *ir, const OPCODINFO *info,
                             const TEXT *xout) {
  const CS_VARIABLE *type = info->out_arg_pool->head;
  const ARG *arg = xout != NULL ? xout->inArgs : NULL;
  for (int32_t i = 0; i < info->outchns; i++) {
    if (type == NULL || arg == NULL)
      return native_ir_reject(ir, "xout does not match the outputs");
    if (type->varType != &CS_VAR_TYPE_A && type->varType != &CS_VAR_TYPE_K &&
        type->varType != &CS_VAR_TYPE_I)
      return native_ir_reject(ir, "output %d is not a scalar number",
                              (int)i + 1);
    int32_t value = argument_value(csound, ir, arg, 0, -1);
    if (type->varType == &CS_VAR_TYPE_A) {
      if (value < 0 || ir->values[value].shared)
        return reject_argument(ir, "xout", arg);
      emit(csound, ir, NIR_STORE_OUTPUT, NIR_SAMPLE, -1, value, -1, i);
    } else if (value >= 0) { /* the caller's tail copies it from memory */
      ir->values[value].output = 1;
    }
    type = type->next;
    arg = arg->next;
  }
  return 1;
}

static void find_ranges(NIR *ir) {
  int32_t begin = 0;
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const NIR_INSTR *in = &ir->code[i];
    const int32_t used[3] = {in->a, in->b, in->dst};
    for (int32_t j = 0; j < 3; j++) {
      if (used[j] < 0) continue;
      NIR_VALUE *value = &ir->values[used[j]];
      if (value->first < 0) value->first = i;
      value->last = i;
      if (j < 2) value->uses++;
      else value->defs++;
    }
    /* What a loop reads must last until its last pass. */
    if (in->op == NIR_LOOP_BEGIN)
      begin = i;
    for (int32_t j = begin + 1; in->op == NIR_LOOP_END && j < i; j++) {
      const int32_t read[2] = {ir->code[j].a, ir->code[j].b};
      for (int32_t k = 0; k < 2; k++)
        if (read[k] >= 0 && ir->values[read[k]].first < begin)
          ir->values[read[k]].last = i;
    }
  }
}

/* Mark the values that some path reads before writing them in the same
   sample. Loops need repeated passes until the labels settle. */
static void find_stale(CSOUND *csound, const NIR *ir, uint8_t *stale) {
  size_t size = (size_t)ir->valueCount;
  uint8_t *state = csound->Calloc(csound, size * (size_t)(ir->labelCount + 1));
  uint8_t *labels = state + size;
  memset(labels, 1, size * (size_t)ir->labelCount);
  int32_t settled, changed = 1;
  do {
    settled = !changed;
    changed = 0;
    memset(state, 0, size);
    for (int32_t i = 0; i < ir->codeCount; i++) {
      const NIR_INSTR *in = &ir->code[i];
      if (settled && in->a >= 0 && !state[in->a]) stale[in->a] = 1;
      if (settled && in->b >= 0 && !state[in->b]) stale[in->b] = 1;
      if (in->dst >= 0) state[in->dst] = 1;
      if (in->op < NIR_LABEL) continue; /* the rest name labels */
      uint8_t *label = labels + size * (size_t)in->arg;
      for (size_t v = 0; v < size; v++) {
        if (in->op == NIR_LABEL) {
          state[v] &= label[v];
        } else if (label[v] && !state[v]) {
          label[v] = 0;
          changed = 1;
        }
      }
      if (in->op == NIR_JUMP) /* nothing falls through to what follows */
        memset(state, 1, size);
    }
  } while (!settled);
  csound->Free(csound, state);
}

/* Decide where each value lives. Compiler temporaries (#names) need no memory
   if they are written before they are read, and if no call or loop comes
   between: the interpreter can take over after a call. */
static void place_values(CSOUND *csound, NIR *ir) {
  enum { PASSED = 1, LOOPED = 2 };
  uint8_t *labels = csound->Calloc(csound, (size_t)ir->labelCount + 1);
  uint8_t *stale = csound->Calloc(csound, (size_t)ir->valueCount + 1);
  find_stale(csound, ir, stale);
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const NIR_INSTR *in = &ir->code[i];
    if (in->op == NIR_LABEL)
      labels[in->arg] = PASSED;
    else if (in->op > NIR_LABEL && labels[in->arg])
      labels[in->arg] = LOOPED; /* a jump back to it */
  }
  for (int32_t v = 0; v < ir->valueCount; v++) {
    NIR_VALUE *value = &ir->values[v];
    if (value->kind != NIR_MEMORY)
      continue;
    int32_t temporary = value->name != NULL && value->name[0] == '#' &&
                        value->defs > 0 && !stale[v] && !value->exposed &&
                        !value->output && !value->shared;
    for (int32_t i = value->first + 1; temporary && i < value->last; i++)
      if (ir->code[i].op == NIR_CALL ||
          (ir->code[i].op == NIR_LABEL && labels[ir->code[i].arg] == LOOPED))
        temporary = 0;
    if (temporary)
      value->kind = NIR_TEMPORARY;
    else
      /* Opcodes, and in a loop the caller's inputs, can be other names for
         what is shared. Otherwise native_udo_bind rules that out. */
      value->inMemory = (value->exposed && ir->calls) || ir->reinit ||
                        (value->shared &&
                         (ir->calls || (value->defs > 0 &&
                                        ir->shape == NATIVE_SAMPLE_LOOP &&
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

int32_t native_ir_hoisted(const NIR *ir, const NIR_INSTR *in) {
  return in->op == NIR_LOAD_INPUT && in->rate == NIR_BLOCK && !ir->calls &&
         !ir->sharedWrites && ir->values[in->dst].defs == 1;
}

int32_t native_ir_sets_one_sample(const INSTRTXT *instr) {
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

int32_t native_ir_build(CSOUND *csound, NIR *ir, INSTRTXT *instr,
                        int32_t shape) {
  return native_ir_build_part(csound, ir, instr, shape, 0, INT32_MAX);
}

int32_t native_ir_build_part(CSOUND *csound, NIR *ir, INSTRTXT *instr,
                             int32_t shape, int32_t from, int32_t to) {
  const OPCODINFO *info = instr->opcode_info;
  const TEXT *xin = NULL, *xout = NULL;
  const CS_VAR_POOL *pool = instr->varPool;
  int32_t loop = shape == NATIVE_SAMPLE_LOOP;
  memset(ir, 0, sizeof(*ir));
  ir->shape = shape;
  ir->instr = instr;
  ir->byReference = info != NULL && info->newStyle;

  for (OPTXT *node = instr->nxtop; node != NULL; node = node->nxtop) {
    const TEXT *op = &node->t;
    if (op->oentry == NULL || op->oentry->opname == NULL)
      return native_ir_reject(ir, "an opcode is unresolved");
    const char *name = op->oentry->opname;
    if (!strcmp(name, "xin")) {
      if (xin != NULL && loop)
        return native_ir_reject(ir, "more than one xin");
      xin = op;
    } else if (!strcmp(name, "xout")) {
      if (xout != NULL && loop)
        return native_ir_reject(ir, "more than one xout");
      xout = op;
    } else if (!strcmp(name, "setksmps") || !strcmp(name, "oversample") ||
               !strcmp(name, "undersample")) {
      ir->byReference = 0; /* as udo_call_is_pass_by_ref has it */
    } else if (is_label(op)) {
      ir->labelCount++;
    }
  }
  collect_names(csound, ir, from, to);
  if (loop && info != NULL && !lower_inputs(csound, ir, info, xin))
    return 0;

  /* The opcode memory layout that instantiate() lays out after the locals. */
  int32_t stateOffset = pool->poolSize +
      pool->varCount * CS_FLOAT_ALIGN(CS_VAR_TYPE_OFFSET);
  int32_t label = 0, labels = 0, at = 0;
  for (OPTXT *node = instr->nxtop; node != NULL && !is_end(&node->t);
       node = node->nxtop, at++) {
    int32_t outside = at < from || at >= to;
    if (is_label(&node->t)) {
      if (!outside) {
        flush_audio(csound, ir);
        emit(csound, ir, NIR_LABEL, NIR_BLOCK, -1, -1, -1, label);
        labels++;
      }
      label++;
    } else if (node->t.oentry->perf == NULL) {
      if (!loop && !strcmp(node->t.oentry->opname, "xout"))
        keep_outputs(csound, ir, node->t.inArgs);
      lower_init_only(csound, ir, &node->t);
    } else if (!outside && !lower_native(csound, ir, &node->t, stateOffset) &&
               !lower_call(csound, ir, &node->t, stateOffset)) {
      return 0;
    }
    if (ir->reason[0] != '\0')
      return 0; /* it is too large */
    stateOffset += (int32_t)node->t.oentry->dsblksiz;
  }
  flush_audio(csound, ir);
  if (loop && info != NULL && !lower_outputs(csound, ir, info, xout))
    return 0;
  if ((!loop || info == NULL) && ir->codeCount == labels)
    native_ir_reject(ir, "it has no performance code");
  if (ir->reason[0] != '\0')
    return 0;
  find_ranges(ir);
  place_values(csound, ir);
  return 1;
}

/* The voices that go on from some point: some of them, by a bool value, or
   one of these. */
enum { EVERY = -1, NOBODY = -2 };

typedef struct {
  CSOUND *csound;
  NIR *ir;
  const NIR_INSTR *old;
  int32_t oldCount;
  int32_t *same;    /* by label: the first of the labels right after another */
  int32_t *at;      /* by label: where it is */
  int32_t *waiting; /* by label: the voices that jumped there */
  int32_t *joined;  /* by label: the voices that go on from there, or NOBODY if
                       not known */
  int32_t active;
} MASKING;

static int32_t mask_op(MASKING *m, NIR_OP op, int32_t a, int32_t b) {
  int32_t mask = add_value(m->csound, m->ir, NIR_TEMPORARY, 1, NULL);
  emit(m->csound, m->ir, op, NIR_BLOCK, mask, a, b, -1);
  return mask;
}

static int32_t either(MASKING *m, int32_t a, int32_t b) {
  if (a == EVERY || b == NOBODY) return a;
  if (b == EVERY || a == NOBODY) return b;
  return mask_op(m, NIR_OR, a, b);
}

/* Whether all voices that are active at i, and no others, go on from label
   to: no branch leads into what is between, nor from there past the label. */
static int32_t closed(const MASKING *m, int32_t i, int32_t to) {
  for (int32_t j = 0; j < m->oldCount; j++) {
    const NIR_INSTR *in = &m->old[j];
    if (in->op <= NIR_LABEL || j == i || m->same[in->arg] == to)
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
  const NIR_INSTR *in = &m->old[i];
  int32_t label = m->same[in->arg], active = m->active, taken = active;
  if (m->at[label] < i) {
    native_ir_reject(m->ir, "it has a loop");
    return;
  }
  if (in->op != NIR_JUMP) {
    const NIR_VALUE *test = &m->ir->values[in->a];
    /* the condition can change before its voices meet again */
    int32_t holds = test->kind == NIR_TEMPORARY && test->defs == 1
                        ? in->a : mask_op(m, NIR_MOVE, in->a, -1);
    int32_t yes = active == EVERY ? holds : mask_op(m, NIR_AND, active, holds);
    int32_t no = active == EVERY ? mask_op(m, NIR_NOT, holds, -1)
                                 : mask_op(m, NIR_AND_NOT, active, holds);
    int32_t inside = closed(m, i, label);
    if (inside && m->joined[label] == NOBODY)
      m->joined[label] = either(m, active, m->waiting[label]);
    taken = in->op == NIR_JUMP_IF ? yes : no;
    m->active = in->op == NIR_JUMP_IF ? no : yes;
    if (inside && m->at[label] - i > WORTH_A_TEST)
      emit(m->csound, m->ir, NIR_JUMP_IF_NONE, NIR_BLOCK, -1, m->active, -1,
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
  emit(m->csound, m->ir, NIR_LABEL, NIR_BLOCK, -1, -1, -1, label);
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
static void drop_unused(NIR *ir) {
  int32_t kept = ir->codeCount;
  for (int32_t i = ir->codeCount - 1; i >= 0; i--) {
    const NIR_INSTR in = ir->code[i];
    if (in.dst >= 0 && ir->values[in.dst].kind == NIR_TEMPORARY &&
        ir->values[in.dst].uses == 0) {
      if (in.a >= 0) ir->values[in.a].uses--;
      if (in.b >= 0) ir->values[in.b].uses--;
    } else {
      ir->code[--kept] = in;
    }
  }
  ir->codeCount -= kept;
  memmove(ir->code, ir->code + kept, (size_t)ir->codeCount * sizeof(NIR_INSTR));
}

static void count_uses(NIR *ir) {
  for (int32_t i = 0; i < ir->valueCount; i++) {
    NIR_VALUE *value = &ir->values[i];
    value->first = value->last = -1;
    value->uses = value->defs = 0;
  }
  find_ranges(ir);
}

int32_t native_ir_mask(CSOUND *csound, NIR *ir) {
  if (ir->shape != NATIVE_SAMPLE_LOOP || ir->calls)
    return native_ir_reject(ir, "it calls opcodes");
  for (int32_t i = 0; i < ir->valueCount; i++)
    if (ir->values[i].kind == NIR_MEMORY &&
        (ir->values[i].shared || ir->values[i].inMemory))
      return native_ir_reject(ir, "it uses a variable that is not its own");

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
    if (m.old[i].op == NIR_LABEL) {
      m.at[m.old[i].arg] = i;
      if (i > 0 && m.old[i - 1].op == NIR_LABEL)
        m.same[m.old[i].arg] = m.same[m.old[i - 1].arg];
    }
  ir->code = NULL;
  ir->codeCount = ir->codeSpace = 0;
  for (int32_t i = 0; i < m.oldCount && ir->reason[0] == '\0'; i++) {
    const NIR_INSTR *in = &m.old[i];
    if (in->op == NIR_LABEL) {
      mask_label(&m, in->arg);
    } else if (m.active == NOBODY) {
      continue;
    } else if (in->op > NIR_LABEL) {
      mask_branch(&m, i);
    } else if (in->dst < 0 || m.active == EVERY ||
               (ir->values[in->dst].kind == NIR_TEMPORARY &&
                !defined[in->dst])) {
      /* what the other voices get here is never read */
      emit(csound, ir, in->op, in->rate, in->dst, in->a, in->b, in->arg);
    } else {
      int32_t result = in->a;
      if (in->op != NIR_MOVE) {
        result = add_value(csound, ir, NIR_TEMPORARY,
                           ir->values[in->dst].isBool, NULL);
        emit(csound, ir, in->op, in->rate, result, in->a, in->b, in->arg);
      }
      emit(csound, ir, NIR_SELECT, in->rate, in->dst, result, m.active, -1);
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

void native_ir_free(CSOUND *csound, NIR *ir) {
  csound->Free(csound, ir->values);
  csound->Free(csound, ir->code);
  csound->Free(csound, ir->bindings);
  csound->Free(csound, ir->names);
  ir->names = NULL;
  ir->values = NULL;
  ir->code = NULL;
  ir->bindings = NULL;
}

static void dump_value(CSOUND *csound, const NIR *ir, int32_t index) {
  if (index < 0) return;
  const NIR_VALUE *value = &ir->values[index];
  if (value->kind == NIR_CONSTANT)
    csound->Message(csound, " %.17g", (double)value->number);
  else
    csound->Message(csound, " v%d%s%s%s", (int)index,
                    value->name ? ":" : "", value->name ? value->name : "",
                    value->inMemory ? "[memory]" : "");
}

void native_ir_dump(CSOUND *csound, const NIR *ir) {
  static const char *names[] = {
      "move", "add", "sub", "mul", "div", "finite_or", "gt", "ge", "lt", "le",
      "eq", "ne", "and", "or", "not", "and_not", "select", "load_input", "store_output", "call",
      "splat", "loop_begin", "loop_end", "load_audio", "store_audio",
      "clear_edges", "first_sample",
      "label", "may_jump", "jump", "jump_if", "jump_if_not",
      "jump_if_none"};
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const NIR_INSTR *in = &ir->code[i];
    csound->Message(csound, "  %-6s %s",
                    in->rate == NIR_SAMPLE ? "sample" : "block",
                    names[in->op]);
    int32_t audio = in->op >= NIR_LOAD_AUDIO && in->op <= NIR_FIRST_SAMPLE;
    if (audio) dump_value(csound, ir, in->arg);
    else if (in->arg >= 0) csound->Message(csound, " @%d", (int)in->arg);
    dump_value(csound, ir, in->dst);
    if (in->dst >= 0 && in->a >= 0) csound->Message(csound, " <-");
    dump_value(csound, ir, in->a);
    dump_value(csound, ir, in->b);
    csound->Message(csound, "\n");
  }
}
