/*
  jit_registers.c: give the values of the JIT IR registers.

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

#include "jit_backend.h"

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
static int32_t *try_allocate(JIR *ir, const JIT_REGISTERS *set,
                             int32_t *pointers, int32_t *fpLimit,
                             int32_t *generalLimit) {
  uint8_t used[2][32] = {{0}};
  int32_t general = 0, functions = 0;
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const JIR_INSTR *in = &ir->code[i];
    functions += in->op == JIR_FUNCTION;
    pointers[i] = -1;
    if ((in->op == JIR_LOAD_INPUT || in->op == JIR_STORE_OUTPUT) &&
        in->rate == JIR_SAMPLE && general < *generalLimit) {
      pointers[i] = take(set->general, set->generalCount, used[1]);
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
            !jit_ir_is_rare(value, functions) &&
            (best == NULL || weight(value) > weight(best)))
          best = value;
      }
      if (best == NULL)
        break;
      if (isBool)
        best->reg = take(set->general, set->generalCount, used[1]);
      else {
        /* a call to a C function has to save the other ones */
        if (ir->calls || functions)
          best->reg = take(set->fp + set->fpCount - set->fpSaved, set->fpSaved,
                           used[0]);
        if (best->reg < 0 && !ir->calls)
          best->reg = take(set->fp, set->fpCount, used[0]);
      }
    }
  }
  int32_t begin = 0;
  for (int32_t at = 0; at < ir->codeCount; at++) {
    const JIR_INSTR *in = &ir->code[at];
    if (in->op == JIR_LOOP_BEGIN) {
      /* Audio pointers get what general registers are free for this loop. */
      begin = at;
      for (int32_t i = at + 1; ir->code[i].op != JIR_LOOP_END; i++) {
        if (ir->code[i].op != JIR_LOAD_AUDIO &&
            ir->code[i].op != JIR_STORE_AUDIO)
          continue;
        int32_t j = at + 1;
        while (pointers[j] < 0 || ir->code[j].arg != ir->code[i].arg)
          if (++j >= i) break;
        pointers[i] = j < i ? pointers[j]
                            : take(set->general, set->generalCount,
                                   used[1]);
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
    result->reg = result->isBool ? take(set->general, set->generalCount, used[1])
                                 : take(set->fp, set->fpCount, used[0]);
    if (result->reg < 0)
      return result->isBool ? generalLimit : fpLimit;
    if (result->last == at) /* nothing reads it */
      used[result->isBool][result->reg] = 0;
  }
  return NULL;
}

int32_t jit_ir_demote(JIR *ir) {
  JIR_VALUE *longest = NULL;
  for (int32_t i = 0; i < ir->valueCount; i++) {
    JIR_VALUE *value = &ir->values[i];
    if (value->kind == JIR_TEMPORARY && value->base > 0 && value->first >= 0 &&
        (longest == NULL ||
         value->last - value->first > longest->last - longest->first))
      longest = value;
  }
  if (longest != NULL)
    longest->kind = JIR_MEMORY;
  return longest != NULL;
}

int32_t jit_allocate(JIR *ir, const JIT_REGISTERS *set, int32_t *pointers) {
  const int32_t mostFp = ir->calls ? set->fpSaved : set->fpCount;
  const int32_t mostGeneral = ir->calls ? 0 : set->generalCount;
  int32_t fpLimit = mostFp, generalLimit = mostGeneral, *over;
  while ((over = try_allocate(ir, set, pointers, &fpLimit, &generalLimit)) !=
         NULL)
    if (--*over < 0) {
      if (!jit_ir_demote(ir))
        return jit_ir_reject(ir, "an expression needs too many registers");
      fpLimit = mostFp;
      generalLimit = mostGeneral;
    }
  return 1;
}

/* Give at most limit registers to values that outlive a sample, best ones
   first, and one to every temporary. Returns 0 if that leaves too few. */
static int32_t try_allocate_voices(JIR *ir, const uint8_t *order,
                                   int32_t count, int32_t pairs,
                                   JIT_PLACE *places, int32_t limit) {
  uint8_t used[32] = {0};
  for (int32_t i = 0; i < ir->valueCount; i++) {
    ir->values[i].reg = -1;
    places[i].reg[0] = -1;
  }
  int32_t functions = 0;
  for (int32_t i = 0; i < ir->codeCount; i++)
    functions += ir->code[i].op == JIR_FUNCTION;
  while (limit > 0) {
    int32_t best = -1, most = 0;
    for (int32_t i = 0; i < ir->valueCount; i++) {
      const JIR_VALUE *value = &ir->values[i];
      if (value->kind != JIR_TEMPORARY && value->first >= 0 &&
          places[i].reg[0] < 0 && weight(value) > most &&
          !jit_ir_is_rare(value, functions) &&
          (value->kind == JIR_CONSTANT ? 1 : pairs) <= limit) {
        best = i;
        most = weight(value);
      }
    }
    if (best < 0)
      break;
    int32_t constant = ir->values[best].kind == JIR_CONSTANT;
    for (int32_t p = 0; p < pairs; p++)
      places[best].reg[p] = constant && p > 0 ? places[best].reg[0]
                                              : take(order, count, used);
    limit -= constant ? 1 : pairs;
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
    if ((result->reg = take(order, count, used)) < 0)
      return 0;
    if (result->last == at)
      used[result->reg] = 0;
  }
  return 1;
}

int32_t jit_allocate_voices(JIR *ir, const uint8_t *order, int32_t count,
                            int32_t pairs, JIT_PLACE *places,
                            int32_t *pointers, int32_t *pointerCount) {
  int32_t limit = count, size = 0;
  while (!try_allocate_voices(ir, order, count, pairs, places, limit))
    if (--limit < 0) {
      if (!jit_ir_demote(ir)) {
        jit_ir_reject(ir, "an expression needs too many registers");
        return -1;
      }
      limit = count;
    }
  for (int32_t i = 0; i < ir->valueCount; i++)
    if (ir->values[i].kind == JIR_MEMORY && ir->values[i].first >= 0 &&
        places[i].reg[0] < 0) {
      places[i].stack = size;
      size += pairs * 16;
    }
  *pointerCount = 0;
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const JIR_INSTR *in = &ir->code[i];
    pointers[i] = -1;
    if ((in->op == JIR_LOAD_INPUT || in->op == JIR_STORE_OUTPUT) &&
        !jit_ir_hoisted(ir, in)) {
      pointers[i] = *pointerCount;
      *pointerCount += 2 * pairs;
    }
  }
  return size;
}

uint32_t jit_live_vectors(const JIR *ir, const JIT_PLACE *places,
                          int32_t pairs, int32_t i, int32_t p) {
  uint32_t live = 0;
  for (int32_t j = 0; j < ir->valueCount; j++) {
    const JIR_VALUE *value = &ir->values[j];
    if (value->kind == JIR_TEMPORARY) {
      if (value->reg >= 0 && jit_ir_outlasts(value, i))
        live |= 1u << value->reg;
    } else {
      /* the pairs before this one are done with the sample, and the ones after
         it have yet to begin */
      for (int32_t q = 0; places[j].reg[0] >= 0 && q < pairs; q++)
        if (q < p || !jit_ir_is_dead(ir, j, q == p ? i : -1))
          live |= 1u << places[j].reg[q];
    }
  }
  return live;
}

#endif
