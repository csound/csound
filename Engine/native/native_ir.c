/*
  native_ir.c: build the native UDO IR from a resolved instrument template.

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

#define MAX_VALUES 2048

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

static int32_t memory_value(CSOUND *csound, NIR *ir, int32_t offset,
                            int32_t isBool, const char *name) {
  for (int32_t i = 0; i < ir->valueCount; i++)
    if (ir->values[i].kind == NIR_MEMORY && ir->values[i].offset == offset)
      return i;
  int32_t value = add_value(csound, ir, NIR_MEMORY, isBool, name);
  ir->values[value].offset = offset;
  return value;
}

/* The value an argument names, or -1 if it is not a scalar local or a finite
   constant. */
static int32_t argument_value(CSOUND *csound, NIR *ir, const ARG *arg,
                              int32_t isBool) {
  if (arg == NULL || arg->argPtr == NULL || arg->structPath != NULL)
    return -1;
  if (arg->type == ARG_CONSTANT) {
    const CS_VAR_MEM *constant = arg->argPtr;
    return isBool || !isfinite(constant->value)
               ? -1 : constant_value(csound, ir, constant->value);
  }
  if (arg->type != ARG_LOCAL)
    return -1;
  const CS_VARIABLE *var = arg->argPtr;
  const CS_TYPE *type = var->varType;
  if (isBool ? type != &CS_VAR_TYPE_B && type != &CS_VAR_TYPE_b
             : type != &CS_VAR_TYPE_A && type != &CS_VAR_TYPE_K &&
               type != &CS_VAR_TYPE_I && type != &CS_VAR_TYPE_R)
    return -1;
  return memory_value(csound, ir,
                      var->memBlockIndex * (int32_t)sizeof(cs_float), isBool,
                      var->varName);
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

/* Returns 0, having emitted nothing, if there is no native version of this
   opcode or not for these arguments. */
static int32_t lower_native(CSOUND *csound, NIR *ir, const INSTRTXT *instr,
                            const TEXT *op, int32_t stateOffset) {
  const ARG *a = op->inArgs, *b = a != NULL ? a->next : NULL;
  size_t i;
  for (i = 0; i < sizeof(kernels) / sizeof(kernels[0]); i++)
    if (kernels[i].perf == op->oentry->perf)
      break;
  if (i == sizeof(kernels) / sizeof(kernels[0]))
    return 0;

  int32_t kernel = kernels[i].kernel, dst = -1, x = -1, y = -1;
  NIR_OP code = kernels[i].op;
  if (kernel == KERNEL_BRANCH) {
    if (code != NIR_JUMP) {
      if ((x = argument_value(csound, ir, a, 1)) < 0)
        return 0;
      a = b;
    }
    int32_t label =
        a != NULL && a->type == ARG_LABEL ? find_label(instr, a->argPtr) : -1;
    if (label < 0)
      return 0;
    emit(csound, ir, code, NIR_BLOCK, -1, x, -1, label);
    return 1;
  }

  int32_t two = kernel == KERNEL_BINARY || kernel == KERNEL_COMPARE ||
                kernel == KERNEL_LOGIC;
  int32_t boolIn = kernel == KERNEL_LOGIC || kernel == KERNEL_NOT;
  int32_t boolOut = boolIn || kernel == KERNEL_COMPARE;
  if (op->outArgCount != 1 ||
      /* downsamp takes an option that a block of one makes no use of */
      (op->inArgCount != (two ? 2 : 1) && kernel != KERNEL_DOWNSAMP &&
       kernel != KERNEL_INTERP))
    return 0;
  if ((x = argument_value(csound, ir, a, boolIn)) < 0 ||
      (two && (y = argument_value(csound, ir, b, boolIn)) < 0))
    return 0;
  /* The interpreter warns when it divides by zero. */
  if (code == NIR_DIV && (ir->values[y].kind != NIR_CONSTANT ||
                          ir->values[y].number == FL(0.0)))
    return 0;
  if ((dst = argument_value(csound, ir, op->outArgs, boolOut)) < 0)
    return 0;
  if (kernel == KERNEL_INTERP)
    lower_interp(csound, ir, dst, x, stateOffset);
  else
    emit(csound, ir, code, kernels[i].rate, dst, x, y, -1);
  return 1;
}

/* Keep in memory what an opcode can reach through its arguments. Returns 1 if
   there is audio among them. */
static int32_t expose(CSOUND *csound, NIR *ir, const ARG *arg) {
  int32_t audio = 0;
  for (; arg != NULL; arg = arg->next) {
    int32_t value = argument_value(csound, ir, arg, 0);
    if (value < 0)
      value = argument_value(csound, ir, arg, 1);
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
static int32_t lower_call(CSOUND *csound, NIR *ir, const INSTRTXT *instr,
                          const TEXT *op, int32_t stateOffset) {
  /* the size of its block is not known until it is defined */
  if (op->oentry->flags & UNDEFINED)
    return native_ir_reject(ir, "%s is not defined yet", op->oentry->opname);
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
    int32_t label = find_label(instr, arg->argPtr);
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
    int32_t local = argument_value(csound, ir, arg, 0);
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
    int32_t value = argument_value(csound, ir, arg, 0);
    if (type->varType == &CS_VAR_TYPE_A) {
      if (value < 0)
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
      if (in->op < NIR_LABEL) continue;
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
                        !value->output;
    for (int32_t i = value->first + 1; temporary && i < value->last; i++)
      if (ir->code[i].op == NIR_CALL ||
          (ir->code[i].op == NIR_LABEL && labels[ir->code[i].arg] == LOOPED))
        temporary = 0;
    if (temporary)
      value->kind = NIR_TEMPORARY;
    else
      value->inMemory = value->exposed || ir->reinit;
  }
  csound->Free(csound, stale);
  csound->Free(csound, labels);
}

int32_t native_ir_hoisted(const NIR *ir, const NIR_INSTR *in) {
  return in->op == NIR_LOAD_INPUT && in->rate == NIR_BLOCK && !ir->calls &&
         ir->values[in->dst].defs == 1;
}

int32_t native_ir_build(CSOUND *csound, NIR *ir, INSTRTXT *instr) {
  const OPCODINFO *info = instr->opcode_info;
  const TEXT *xin = NULL, *xout = NULL;
  const CS_VAR_POOL *pool = instr->varPool;
  int32_t oneSample = 0;
  memset(ir, 0, sizeof(*ir));

  for (OPTXT *node = instr->nxtop; node != NULL; node = node->nxtop) {
    const TEXT *op = &node->t;
    if (op->oentry == NULL || op->oentry->opname == NULL)
      return native_ir_reject(ir, "an opcode is unresolved");
    const char *name = op->oentry->opname;
    if (!strcmp(name, "xin")) {
      if (xin != NULL) return native_ir_reject(ir, "more than one xin");
      xin = op;
    } else if (!strcmp(name, "xout")) {
      if (xout != NULL) return native_ir_reject(ir, "more than one xout");
      xout = op;
    } else if (!strcmp(name, "setksmps")) {
      const ARG *arg = op->inArgs;
      oneSample = arg != NULL && arg->type == ARG_CONSTANT &&
                  ((const CS_VAR_MEM *)arg->argPtr)->value == FL(1.0);
    } else if (is_label(op)) {
      ir->labelCount++;
    }
  }
  if (!oneSample)
    return native_ir_reject(ir, "it does not use setksmps 1");
  if (!lower_inputs(csound, ir, info, xin))
    return 0;

  /* The opcode memory layout that instantiate() lays out after the locals. */
  int32_t stateOffset = pool->poolSize +
      pool->varCount * CS_FLOAT_ALIGN(CS_VAR_TYPE_OFFSET);
  int32_t label = 0;
  for (OPTXT *node = instr->nxtop; node != NULL && !is_end(&node->t);
       node = node->nxtop) {
    if (is_label(&node->t))
      emit(csound, ir, NIR_LABEL, NIR_BLOCK, -1, -1, -1, label++);
    else if (node->t.oentry->perf == NULL)
      lower_init_only(csound, ir, &node->t);
    else if (!lower_native(csound, ir, instr, &node->t, stateOffset) &&
             !lower_call(csound, ir, instr, &node->t, stateOffset))
      return 0;
    stateOffset += (int32_t)node->t.oentry->dsblksiz;
  }
  if (!lower_outputs(csound, ir, info, xout) || ir->reason[0] != '\0')
    return 0;
  find_ranges(ir);
  place_values(csound, ir);
  return 1;
}

void native_ir_free(CSOUND *csound, NIR *ir) {
  csound->Free(csound, ir->values);
  csound->Free(csound, ir->code);
  ir->values = NULL;
  ir->code = NULL;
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
      "eq", "ne", "and", "or", "not", "load_input", "store_output", "call",
      "label", "may_jump", "jump", "jump_if", "jump_if_not"};
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const NIR_INSTR *in = &ir->code[i];
    csound->Message(csound, "  %-6s %s",
                    in->rate == NIR_SAMPLE ? "sample" : "block",
                    names[in->op]);
    if (in->arg >= 0) csound->Message(csound, " @%d", (int)in->arg);
    dump_value(csound, ir, in->dst);
    if (in->dst >= 0 && in->a >= 0) csound->Message(csound, " <-");
    dump_value(csound, ir, in->a);
    dump_value(csound, ir, in->b);
    csound->Message(csound, "\n");
  }
}
