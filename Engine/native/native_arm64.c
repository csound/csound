/*
  native_arm64.c: arm64 code for a native UDO's IR.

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
#include "native_arm64_encode.h"

/* Registers on entry: x0 lclbas, x1 argument pointers, x2 sample, x3 end.
   d31 and x16 are scratch. The code makes no calls. */
enum { LOCALS = 0, ARGS = 1, SAMPLE = 2, STOP = 3, STACK = 31,
       SCRATCH_X = 16, SCRATCH_D = 31, FP_REGS = 31 };
static const uint8_t fp_order[FP_REGS] = {
    0,  1,  2,  3,  4,  5,  6,  7,  16, 17, 18, 19, 20, 21, 22, 23,
    24, 25, 26, 27, 28, 29, 30, 8,  9,  10, 11, 12, 13, 14, 15};
static const uint8_t general_order[] = {4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

typedef struct {
  CSOUND *csound;
  uint32_t *code;
  size_t count, space;
} CODE;

typedef struct {
  size_t at;
  int32_t label;
} FIXUP;

static void put(CODE *out, uint32_t instruction) {
  if (out->count == out->space) {
    out->space = out->space ? out->space * 2 : 256;
    out->code = out->csound->ReAlloc(out->csound, out->code,
                                     out->space * sizeof(uint32_t));
  }
  out->code[out->count++] = instruction;
}

static void put_number(CODE *out, int32_t reg, uint64_t bits) {
  put(out, A64_MOVZ(reg, bits & 0xFFFF, 0));
  for (int32_t shift = 16; shift < 64; shift += 16)
    if ((bits >> shift) & 0xFFFF)
      put(out, A64_MOVK(reg, (bits >> shift) & 0xFFFF, shift));
}

static void put_local(CODE *out, const NIR_VALUE *value, int32_t store) {
  int32_t t = value->reg, off = value->offset;
  if (off <= (value->isBool ? 4095 * 4 : 4095 * 8)) {
    if (value->isBool)
      put(out, store ? A64_STR_W(t, LOCALS, off) : A64_LDR_W(t, LOCALS, off));
    else
      put(out, store ? A64_STR_D(t, LOCALS, off) : A64_LDR_D(t, LOCALS, off));
    return;
  }
  put_number(out, SCRATCH_X, (uint64_t)off);
  if (value->isBool)
    put(out, store ? A64_STR_W_X(t, LOCALS, SCRATCH_X)
                   : A64_LDR_W_X(t, LOCALS, SCRATCH_X));
  else
    put(out, store ? A64_STR_D_X(t, LOCALS, SCRATCH_X)
                   : A64_LDR_D_X(t, LOCALS, SCRATCH_X));
}

static void put_argument(CODE *out, int32_t reg, int32_t index) {
  if (index <= 4095) {
    put(out, A64_LDR_X(reg, ARGS, index * 8));
  } else {
    put_number(out, SCRATCH_X, (uint64_t)index * 8);
    put(out, A64_LDR_X_X(reg, ARGS, SCRATCH_X));
  }
}

/* Values that outlive a sample keep one register for the whole loop. A
   temporary holds one from its first op to its last. */
static int32_t allocate(NIR *ir, int32_t *pointers) {
  uint8_t fp[FP_REGS] = {0}, general[sizeof(general_order)] = {0};
  const int32_t generalCount = (int32_t)sizeof(general_order);
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const NIR_INSTR *in = &ir->code[i];
    pointers[i] = -1;
    if (in->op != NIR_LOAD_INPUT && in->op != NIR_STORE_OUTPUT) continue;
    int32_t r = 0;
    while (r < generalCount && general[r]) r++;
    if (r == generalCount)
      return native_ir_reject(ir, "too many audio arguments for registers");
    general[r] = 1;
    pointers[i] = general_order[r];
  }
  for (int32_t at = -1; at < ir->codeCount; at++) { /* -1: whole loop */
    for (int32_t release = 1; release >= 0; release--) {
      for (int32_t i = 0; i < ir->valueCount; i++) {
        NIR_VALUE *value = &ir->values[i];
        int32_t temporary = value->kind == NIR_TEMPORARY;
        uint8_t *used = value->isBool ? general : fp;
        const uint8_t *order = value->isBool ? general_order : fp_order;
        int32_t count = value->isBool ? generalCount : FP_REGS, r = 0;
        if (release) {
          /* Inputs are read before the result is written, so a result can
             take the register of an input that ends here. */
          if (!temporary || at < 0 || value->last != at || value->first == at)
            continue;
          while (order[r] != value->reg) r++;
          used[r] = 0;
          continue;
        }
        if (temporary ? value->first != at || at < 0 : at >= 0) continue;
        while (r < count && used[r]) r++;
        if (r == count)
          return native_ir_reject(ir, "too many live values for registers");
        value->reg = order[r];
        /* a result nothing reads is free again after this op */
        if (!temporary || value->last != at) used[r] = 1;
      }
    }
  }
  return 1;
}

static int32_t condition(NIR_OP op) { /* false when either side is NaN,
                                         except for != */
  switch (op) {
  case NIR_GT: return A64_GT;
  case NIR_GE: return A64_GE;
  case NIR_LT: return A64_MI;
  case NIR_LE: return A64_LS;
  case NIR_EQ: return A64_EQ;
  default:     return A64_NE;
  }
}

uint32_t *native_arm64_emit(CSOUND *csound, NIR *ir, size_t *count) {
  CODE out = {csound, NULL, 0, 0};
  size_t slots = (size_t)ir->codeCount + 1;
  int32_t *pointers = csound->Calloc(csound, slots * sizeof(int32_t));
  FIXUP *fixups = csound->Calloc(csound, slots * sizeof(FIXUP));
  size_t *labels =
      csound->Calloc(csound, ((size_t)ir->labelCount + 1) * sizeof(size_t));
  size_t fixupCount = 0;
  int32_t saved = 0;

  if (sizeof(cs_float) != 8) {
    native_ir_reject(ir, "this build uses single precision");
    goto done;
  }
  if (!allocate(ir, pointers))
    goto done;

  /* Leave before changing anything when a guard is set. */
  for (int32_t i = 0; i < ir->guardCount; i++) {
    NIR_VALUE guard = {.isBool = 1, .offset = ir->guards[i], .reg = SCRATCH_X};
    put_local(&out, &guard, 0);
    put(&out, A64_CBZ_W(SCRATCH_X, 3));
    put(&out, A64_MOVZ(0, 1, 0));
    put(&out, A64_RET);
  }
  for (int32_t i = 0; i < ir->valueCount; i++)
    if (!ir->values[i].isBool && ir->values[i].reg >= 8 &&
        ir->values[i].reg <= 15)
      saved = 1;
  if (saved) {
    put(&out, A64_SUB_IMM(STACK, STACK, 64));
    for (int32_t r = 0; r < 8; r += 2)
      put(&out, A64_STP_D(8 + r, 9 + r, STACK, r * 8));
  }
  for (int32_t i = 0; i < ir->valueCount; i++) {
    const NIR_VALUE *value = &ir->values[i];
    if (value->kind == NIR_TEMPORARY)
      continue;
    if (value->kind == NIR_CONSTANT) {
      uint64_t bits = 0;
      memcpy(&bits, &value->number, sizeof(value->number));
      put_number(&out, SCRATCH_X, bits);
      put(&out, A64_FMOV_X(value->reg, SCRATCH_X));
    } else if (value->loadArg >= 0) {
      put_argument(&out, SCRATCH_X, value->loadArg);
      put(&out, A64_LDR_D(value->reg, SCRATCH_X, 0));
    } else {
      put_local(&out, value, 0);
    }
  }
  for (int32_t i = 0; i < ir->codeCount; i++)
    if (pointers[i] >= 0)
      put_argument(&out, pointers[i], ir->code[i].arg);

  size_t loop = out.count;
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const NIR_INSTR *in = &ir->code[i];
    int32_t d = in->dst >= 0 ? ir->values[in->dst].reg : 0;
    int32_t a = in->a >= 0 ? ir->values[in->a].reg : 0;
    int32_t b = in->b >= 0 ? ir->values[in->b].reg : 0;
    switch (in->op) {
    case NIR_MOVE: if (d != a) put(&out, A64_FMOV(d, a)); break;
    case NIR_ADD: put(&out, A64_FADD(d, a, b)); break;
    case NIR_SUB: put(&out, A64_FSUB(d, a, b)); break;
    case NIR_MUL: put(&out, A64_FMUL(d, a, b)); break;
    case NIR_DIV: put(&out, A64_FDIV(d, a, b)); break;
    case NIR_FINITE_OR: /* a - a is NaN unless a is finite */
      put(&out, A64_FSUB(SCRATCH_D, a, a));
      put(&out, A64_FCMP(SCRATCH_D, SCRATCH_D));
      put(&out, A64_FCSEL(d, a, b, A64_VC));
      break;
    case NIR_AND:
    case NIR_OR:
      put(&out, A64_CMP_W0(a));
      put(&out, in->op == NIR_AND ? A64_CCMP_W0(b, 4, A64_NE)
                                  : A64_CCMP_W0(b, 0, A64_EQ));
      put(&out, A64_CSET_W(d, A64_NE));
      break;
    case NIR_NOT:
      put(&out, A64_CMP_W0(a));
      put(&out, A64_CSET_W(d, A64_EQ));
      break;
    case NIR_LOAD_INPUT:
      put(&out, A64_LDR_D_LSL3(d, pointers[i], SAMPLE));
      break;
    case NIR_STORE_OUTPUT:
      put(&out, A64_STR_D_LSL3(a, pointers[i], SAMPLE));
      break;
    case NIR_LABEL:
      labels[in->arg] = out.count;
      break;
    case NIR_JUMP:
      fixups[fixupCount++] = (FIXUP){out.count, in->arg};
      put(&out, A64_B(0));
      break;
    case NIR_JUMP_IF:
    case NIR_JUMP_IF_NOT:
      fixups[fixupCount++] = (FIXUP){out.count, in->arg};
      put(&out, in->op == NIR_JUMP_IF ? A64_CBNZ_W(a, 0) : A64_CBZ_W(a, 0));
      break;
    default: { /* comparison */
      const NIR_VALUE *result = &ir->values[in->dst];
      const NIR_INSTR *next = in + 1;
      int32_t cond = condition(in->op);
      put(&out, A64_FCMP(a, b));
      /* branch on the flags when only the next op reads the result */
      if (i + 1 < ir->codeCount && result->kind == NIR_TEMPORARY &&
          result->uses == 1 && next->a == in->dst &&
          (next->op == NIR_JUMP_IF || next->op == NIR_JUMP_IF_NOT)) {
        fixups[fixupCount++] = (FIXUP){out.count, next->arg};
        put(&out, A64_B_COND(next->op == NIR_JUMP_IF ? cond : cond ^ 1, 0));
        i++;
      } else {
        put(&out, A64_CSET_W(d, cond));
      }
    }
    }
  }
  put(&out, A64_ADD_IMM(SAMPLE, SAMPLE, 1));
  put(&out, A64_CMP_X(SAMPLE, STOP));
  put(&out, A64_B_COND(A64_LO, (int64_t)loop - (int64_t)out.count));
  for (size_t i = 0; i < fixupCount; i++) {
    uint32_t *branch = &out.code[fixups[i].at];
    int64_t distance = (int64_t)(labels[fixups[i].label] - fixups[i].at);
    if (distance >= 1 << 18) { /* the shortest branch range */
      native_ir_reject(ir, "the code is too long");
      goto done;
    }
    *branch |= *branch == A64_B(0) ? (uint32_t)distance : A64_IMM19(distance);
  }
  for (int32_t i = 0; i < ir->valueCount; i++) {
    const NIR_VALUE *value = &ir->values[i];
    if (value->kind == NIR_MEMORY && (value->written || value->loadArg >= 0))
      put_local(&out, value, 1);
  }
  if (saved) {
    for (int32_t r = 0; r < 8; r += 2)
      put(&out, A64_LDP_D(8 + r, 9 + r, STACK, r * 8));
    put(&out, A64_ADD_IMM(STACK, STACK, 64));
  }
  put(&out, A64_MOVZ(0, 0, 0));
  put(&out, A64_RET);

done:
  csound->Free(csound, pointers);
  csound->Free(csound, fixups);
  csound->Free(csound, labels);
  if (ir->reason[0] != '\0') {
    csound->Free(csound, out.code);
    return NULL;
  }
  *count = out.count;
  return out.code;
}
