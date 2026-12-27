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
#include "ugens6.h"
#include <math.h>
#include <stdarg.h>
#include <stddef.h>

#define MAX_VALUES 512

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
  value->loadArg = -1;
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

/* The value an argument names, or -1 with a reason. */
static int32_t argument_value(CSOUND *csound, NIR *ir, const TEXT *op,
                              const ARG *arg, int32_t isBool) {
  const char *name = op->oentry->opname;
  if (arg == NULL || arg->argPtr == NULL || arg->structPath != NULL)
    goto unsupported;
  if (arg->type == ARG_CONSTANT) {
    const CS_VAR_MEM *constant = arg->argPtr;
    if (isBool || !isfinite(constant->value))
      goto unsupported;
    return constant_value(csound, ir, constant->value);
  }
  if (arg->type == ARG_LOCAL) {
    const CS_VARIABLE *var = arg->argPtr;
    const CS_TYPE *type = var->varType;
    int32_t matches =
        isBool ? type == &CS_VAR_TYPE_B || type == &CS_VAR_TYPE_b
               : type == &CS_VAR_TYPE_A || type == &CS_VAR_TYPE_K ||
                 type == &CS_VAR_TYPE_I || type == &CS_VAR_TYPE_R;
    if (!matches) {
      native_ir_reject(ir, "%s uses %s, which is not a scalar number", name,
                       var->varName);
      return -1;
    }
    return memory_value(csound, ir,
                        var->memBlockIndex * (int32_t)sizeof(cs_float),
                        isBool, var->varName);
  }
unsupported:
  native_ir_reject(ir, "%s has an argument that is not a local or constant",
                   name);
  return -1;
}

static int32_t written_value(CSOUND *csound, NIR *ir, const TEXT *op,
                             int32_t isBool) {
  if (op->outArgCount != 1) {
    native_ir_reject(ir, "%s has %d results", op->oentry->opname,
                     (int)op->outArgCount);
    return -1;
  }
  int32_t value = argument_value(csound, ir, op, op->outArgs, isBool);
  if (value >= 0)
    ir->values[value].written = 1;
  return value;
}

static int32_t is_label(const TEXT *op) {
  return !strcmp(op->oentry->opname, "$label");
}

static int32_t is_end(const TEXT *op) {
  return !strcmp(op->oentry->opname, "endin") ||
         !strcmp(op->oentry->opname, "endop");
}

/* Number of the label with this name after from, or -1. A repeated name binds
   to its first definition, as find_label_mem_offset does. */
static int32_t forward_label(const INSTRTXT *instr, const OPTXT *from,
                             const char *name) {
  int32_t number = 0, passed = 0;
  for (const OPTXT *op = instr->nxtop; op != NULL; op = op->nxtop) {
    if (op == from)
      passed = 1;
    if (op->t.oentry == NULL || !is_label(&op->t))
      continue;
    if (!strcmp(op->t.opcod, name))
      return passed ? number : -1;
    number++;
  }
  return -1;
}

static int32_t lower(CSOUND *csound, NIR *ir, const INSTRTXT *instr,
                     const OPTXT *node, int32_t stateOffset) {
  const TEXT *op = &node->t;
  const ARG *a = op->inArgs, *b = a != NULL ? a->next : NULL;
  size_t i;
  for (i = 0; i < sizeof(kernels) / sizeof(kernels[0]); i++)
    if (kernels[i].perf == op->oentry->perf)
      break;
  if (i == sizeof(kernels) / sizeof(kernels[0]))
    return native_ir_reject(ir, "%s is not supported", op->oentry->opname);

  NIR_OP code = kernels[i].op;
  NIR_RATE rate = kernels[i].rate;
  int32_t dst = -1, x = -1, y = -1;
  switch (kernels[i].kernel) {
  case KERNEL_BINARY:
  case KERNEL_COMPARE:
  case KERNEL_LOGIC: {
    int32_t logic = kernels[i].kernel == KERNEL_LOGIC;
    if (op->inArgCount != 2)
      return native_ir_reject(ir, "%s has %d inputs", op->oentry->opname,
                              (int)op->inArgCount);
    if ((x = argument_value(csound, ir, op, a, logic)) < 0 ||
        (y = argument_value(csound, ir, op, b, logic)) < 0)
      return 0;
    /* The interpreter warns when it divides by zero. */
    if (code == NIR_DIV && (ir->values[y].kind != NIR_CONSTANT ||
                            ir->values[y].number == FL(0.0)))
      return native_ir_reject(ir, "%s does not divide by a non-zero constant",
                              op->oentry->opname);
    dst = written_value(csound, ir, op, kernels[i].kernel != KERNEL_BINARY);
    if (dst < 0)
      return 0;
    emit(csound, ir, code, rate, dst, x, y, -1);
    return 1;
  }
  case KERNEL_NOT:
    if ((x = argument_value(csound, ir, op, a, 1)) < 0 ||
        (dst = written_value(csound, ir, op, 1)) < 0)
      return 0;
    emit(csound, ir, code, rate, dst, x, -1, -1);
    return 1;
  case KERNEL_MOVE:
    if (op->inArgCount != 1)
      return native_ir_reject(ir, "%s has %d inputs", op->oentry->opname,
                              (int)op->inArgCount);
    /* fall through */
  case KERNEL_DOWNSAMP: /* a block of one has only one sample to read */
    if ((x = argument_value(csound, ir, op, a, 0)) < 0 ||
        (dst = written_value(csound, ir, op, 0)) < 0)
      return 0;
    emit(csound, ir, code, rate, dst, x, -1, -1);
    return 1;
  case KERNEL_INTERP: {
    if ((x = argument_value(csound, ir, op, a, 0)) < 0 ||
        (dst = written_value(csound, ir, op, 0)) < 0)
      return 0;
    /* One step of interp, in its order. Until init_k has been used, the
       interpreter runs the block. */
    int32_t prev = memory_value(
        csound, ir, stateOffset + (int32_t)offsetof(INTERP, prev), 0,
        "(interp prev)");
    ir->values[prev].written = 1;
    ir->guards = grow(csound, ir->guards, ir->guardCount, &ir->guardSpace,
                      sizeof(int32_t));
    ir->guards[ir->guardCount++] =
        stateOffset + (int32_t)offsetof(INTERP, init_k);
    int32_t from = add_value(csound, ir, NIR_TEMPORARY, 0, NULL);
    int32_t step = add_value(csound, ir, NIR_TEMPORARY, 0, NULL);
    emit(csound, ir, NIR_FINITE_OR, rate, from, prev, x, -1);
    emit(csound, ir, NIR_SUB, rate, step, x, from, -1);
    emit(csound, ir, NIR_ADD, rate, dst, from, step, -1);
    emit(csound, ir, NIR_MOVE, rate, prev, x, -1, -1);
    return 1;
  }
  default: { /* KERNEL_BRANCH */
    if (code != NIR_JUMP) {
      if ((x = argument_value(csound, ir, op, a, 1)) < 0)
        return 0;
      a = b;
    }
    if (a == NULL || a->type != ARG_LABEL)
      return native_ir_reject(ir, "%s has no label", op->oentry->opname);
    int32_t label = forward_label(instr, node, a->argPtr);
    if (label < 0)
      return native_ir_reject(ir, "%s jumps backwards", op->oentry->opname);
    emit(csound, ir, code, rate, -1, x, -1, label);
    return 1;
  }
  }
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
    int32_t local = argument_value(csound, ir, xin, arg, 0);
    if (local < 0)
      return 0;
    if (ir->valueCount == before || ir->values[local].kind != NIR_MEMORY)
      return native_ir_reject(ir, "xin repeats a variable");
    int32_t slot = info->outchns + i;
    if (type->varType == &CS_VAR_TYPE_A) {
      ir->values[local].written = 1;
      emit(csound, ir, NIR_LOAD_INPUT, NIR_SAMPLE, local, -1, -1, slot);
    } else if (type->varType == &CS_VAR_TYPE_K) {
      ir->values[local].loadArg = slot;
    } else if (type->varType != &CS_VAR_TYPE_I) {
      return native_ir_reject(ir, "input %d is not a scalar number",
                              (int)i + 1);
    } /* an i-rate input was copied to its local at init */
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
    /* The caller's tail copies k-rate and i-rate outputs from memory. */
    if (type->varType == &CS_VAR_TYPE_A) {
      int32_t value = argument_value(csound, ir, xout, arg, 0);
      if (value < 0)
        return 0;
      emit(csound, ir, NIR_STORE_OUTPUT, NIR_SAMPLE, -1, value, -1, i);
    }
    type = type->next;
    arg = arg->next;
  }
  return 1;
}

/* A k-rate input is copied from the caller for every sample. If the body
   writes it, keep the caller's value apart and copy it at the top. */
static void restore_written_inputs(CSOUND *csound, NIR *ir) {
  int32_t count = ir->valueCount, moves = 0;
  for (int32_t i = 0; i < count; i++) {
    if (ir->values[i].loadArg < 0 || !ir->values[i].written)
      continue;
    int32_t argument =
        add_value(csound, ir, NIR_ARGUMENT, 0, ir->values[i].name);
    ir->values[argument].loadArg = ir->values[i].loadArg;
    emit(csound, ir, NIR_MOVE, NIR_BLOCK, i, argument, -1, -1);
    NIR_INSTR move = ir->code[ir->codeCount - 1];
    memmove(&ir->code[moves + 1], &ir->code[moves],
            (size_t)(ir->codeCount - 1 - moves) * sizeof(NIR_INSTR));
    ir->code[moves++] = move;
  }
}

/* Compiler temporaries (#names) need no memory if every path that reads one
   has written it in the same sample. Jumps only go forward, so one pass
   finds the ones that qualify. */
static void find_temporaries(CSOUND *csound, NIR *ir) {
  size_t size = (size_t)ir->valueCount;
  uint8_t *state = csound->Calloc(csound, size * (size_t)(ir->labelCount + 1));
  uint8_t *stale = csound->Calloc(csound, size);
  uint8_t *labels = state + size;
  memset(labels, 1, size * (size_t)ir->labelCount);
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const NIR_INSTR *in = &ir->code[i];
    if (in->a >= 0 && !state[in->a]) stale[in->a] = 1;
    if (in->b >= 0 && !state[in->b]) stale[in->b] = 1;
    if (in->dst >= 0) state[in->dst] = 1;
    if (in->op < NIR_LABEL) continue;
    uint8_t *label = labels + size * (size_t)in->arg;
    for (size_t v = 0; v < size; v++) {
      if (in->op == NIR_LABEL) state[v] &= label[v];
      else label[v] &= state[v];
    }
    if (in->op == NIR_JUMP) /* nothing falls through to restrict what follows */
      memset(state, 1, size);
  }
  for (int32_t i = 0; i < ir->valueCount; i++) {
    NIR_VALUE *value = &ir->values[i];
    if (value->kind == NIR_MEMORY && value->name != NULL &&
        value->name[0] == '#' && value->written && value->loadArg < 0 &&
        !stale[i])
      value->kind = NIR_TEMPORARY;
  }
  csound->Free(csound, stale);
  csound->Free(csound, state);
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
    }
  }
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
    else if (node->t.oentry->perf != NULL &&
             !lower(csound, ir, instr, node, stateOffset))
      return 0;
    stateOffset += (int32_t)node->t.oentry->dsblksiz;
  }
  if (!lower_outputs(csound, ir, info, xout))
    return 0;
  restore_written_inputs(csound, ir);
  if (ir->reason[0] != '\0')
    return 0;
  find_temporaries(csound, ir);
  find_ranges(ir);
  return 1;
}

void native_ir_free(CSOUND *csound, NIR *ir) {
  csound->Free(csound, ir->values);
  csound->Free(csound, ir->code);
  csound->Free(csound, ir->guards);
  ir->values = NULL;
  ir->code = NULL;
  ir->guards = NULL;
}

static void dump_value(CSOUND *csound, const NIR *ir, int32_t index) {
  if (index < 0) return;
  const NIR_VALUE *value = &ir->values[index];
  if (value->kind == NIR_CONSTANT)
    csound->Message(csound, " %.17g", (double)value->number);
  else
    csound->Message(csound, " v%d%s%s%s", (int)index,
                    value->name ? ":" : "", value->name ? value->name : "",
                    value->kind == NIR_ARGUMENT ? "(caller)" : "");
}

void native_ir_dump(CSOUND *csound, const NIR *ir) {
  static const char *names[] = {
      "move", "add", "sub", "mul", "div", "finite_or", "gt", "ge", "lt", "le",
      "eq", "ne", "and", "or", "not", "load_input", "store_output", "label",
      "jump", "jump_if", "jump_if_not"};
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
