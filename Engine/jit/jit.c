/*
  jit.c: compile, own and run machine code for UDOs and instruments.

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

#include "jit_ir.h"

static JIT_STATE *jit_state(CSOUND *csound) {
  return csoundQueryGlobalVariable(csound, "__jit");
}

void jit_warn_zero_divisor(CSOUND *csound, int64_t voices) {
  for (; voices > 0; voices--)
    csound->Warning(csound, Str("Division by zero\n"));
}

/* What to call a template in messages. */
static void name_template(CSOUND *csound, const INSTRTXT *instr, char *name,
                          size_t size) {
  const ENGINE_STATE *state = &csound->engineState;
  int32_t number = 0;
  if (instr->opcode_info != NULL) {
    snprintf(name, size, "%s", instr->opcode_info->name);
  } else if (instr->insname != NULL) {
    snprintf(name, size, "instr %s", instr->insname);
  } else {
    while (number <= state->maxinsno && state->instrtxtp[number] != instr)
      number++;
    snprintf(name, size, "instr %d", (int)number);
  }
}

static void free_template(CSOUND *csound, JIT_TEMPLATE *jit) {
  jit_voices_free(csound, jit);
  for (int32_t i = 0; i < JIT_SHAPES; i++)
    csound->Free(csound, jit->shapes[i].bindings);
  jit_code_free(jit->code, jit->codeSize);
  csound->Free(csound, jit);
}

/* Code on its way to one mapping. */
typedef struct {
  uint32_t *code;
  size_t count;
} GATHERED;

/* Add code and free it. Returns its place, counted from 1 so that it is not
   NULL as a function pointer. */
static uintptr_t gather(CSOUND *csound, GATHERED *all, uint32_t *code,
                        size_t count) {
  size_t at = all->count;
  all->count += count;
  all->code =
      csound->ReAlloc(csound, all->code, all->count * sizeof(uint32_t));
  memcpy(all->code + at, code, count * sizeof(uint32_t));
  csound->Free(csound, code);
  return (uintptr_t)at + 1;
}

static uint32_t *mapped(const JIT_TEMPLATE *jit, uintptr_t place) {
  return (uint32_t *)jit->code + (place - 1);
}

void jit_compile(CSOUND *csound, INSTRTXT *instr) {
  static const char *names[] = {"sample loop", "one sample", "any block"};
  JIT_STATE *state = jit_state(csound);
  if (state == NULL || state->mode == JIT_OFF ||
      instr->varPool == NULL || instr->jit != NULL)
    return;
  int32_t dump = csoundGetDebug(csound) & DEBUG_OPTIMIZER;
  int32_t oneSample = jit_ir_sets_one_sample(instr);
  JIT_TEMPLATE *jit = csound->Calloc(csound, sizeof(JIT_TEMPLATE));
  GATHERED all = {NULL, 0};
  char reason[sizeof(((JIR *)NULL)->reason)] = "", name[128];
  JIT_COUNTS *counts = NULL;
  if (dump) {
    name_template(csound, instr, name, sizeof(name));
    counts = jit_counts_add(csound, instr, name);
    snprintf(counts->code, sizeof(counts->code), "%s",
             instr->opcode_info == NULL ? "" :
             oneSample ? "" : "it has no setksmps 1");
  }

  /* The shapes share one piece of memory, which is mapped in whole pages. */
  for (int32_t shape = 0; shape < JIT_SHAPES; shape++) {
    size_t count = 0;
    uint32_t *code = NULL;
    JIR ir;
    if (shape == (oneSample ? JIT_ANY_BLOCK : JIT_SAMPLE_LOOP))
      continue;
    if (jit_ir_build(csound, &ir, instr, shape))
      code = jit_arm64_emit(csound, &ir, &count);
    if (code != NULL) {
      jit->shapes[shape].fn =
          (JIT_FN)gather(csound, &all, code, count);
      jit->shapes[shape].loop = shape == JIT_SAMPLE_LOOP;
      jit->shapes[shape].calls = ir.calls;
      jit->shapes[shape].arrays = ir.arrays;
      jit->shapes[shape].bindings = ir.bindings;
      jit->shapes[shape].bindingCount = ir.bindingCount;
      ir.bindings = NULL;
      if (dump) {
        csound->Message(csound, "JIT %s compiled for %s: "
                        "%d instructions, %d opcode calls\n",
                        name, names[shape], (int)count, (int)ir.calls);
        jit_ir_dump(csound, &ir);
      }
      if (shape == JIT_SAMPLE_LOOP && instr->opcode_info != NULL) {
        int32_t most = 0; /* long code can be left out for the most voices */
        if (jit_ir_mask(csound, &ir))
          for (int32_t i = 0; i < JIT_VOICE_SIZES; i++) {
            code = jit_arm64_emit_voices(csound, &ir, 2 << i, &count);
            if (code == NULL)
              break;
            jit->shapes[shape].voices[i] =
                (JIT_VOICES_FN)gather(csound, &all, code, count);
            most = 2 << i;
          }
        if (dump && most > 0) {
          csound->Message(csound, "JIT %s for up to %d voices:\n", name,
                          (int)most);
          jit_ir_dump(csound, &ir);
        } else if (dump) {
          csound->Message(csound, "JIT %s runs one voice at a time: "
                          "%s\n", name, ir.reason);
          snprintf(counts->code, sizeof(counts->code), "%s", ir.reason);
        }
      }
    } else {
      snprintf(reason, sizeof(reason), "%s", ir.reason);
      if (dump) {
        csound->Message(csound, "JIT %s not compiled for %s: %s\n",
                        name, names[shape], reason);
        if (shape != JIT_ONE_SAMPLE && counts->code[0] == '\0')
          snprintf(counts->code, sizeof(counts->code), "%s", reason);
      }
    }
    jit_ir_free(csound, &ir);
  }
  if (all.count > 0) {
    if (state->mode != JIT_NO_MEMORY)
      jit->code = jit_code_alloc(all.code, all.count * sizeof(uint32_t),
                                 &jit->codeSize);
    if (jit->code == NULL)
      snprintf(reason, sizeof(reason), "executable memory is not available");
  }
  csound->Free(csound, all.code);
  if (jit->code == NULL) {
    if (dump)
      csound->Message(csound, "JIT %s interpreted: %s\n", name, reason);
    for (int32_t i = 0; i < JIT_SHAPES; i++)
      csound->Free(csound, jit->shapes[i].bindings);
    csound->Free(csound, jit);
    return;
  }
  for (int32_t i = 0; i < JIT_SHAPES; i++) {
    JIT_CODE *shape = &jit->shapes[i];
    if (shape->fn != NULL)
      shape->fn = (JIT_FN)mapped(jit, (uintptr_t)shape->fn);
    for (int32_t j = 0; j < JIT_VOICE_SIZES; j++)
      if (shape->voices[j] != NULL)
        shape->voices[j] =
            (JIT_VOICES_FN)mapped(jit, (uintptr_t)shape->voices[j]);
  }
  jit->instr = instr;
  jit->counts = counts;
  jit->poolSize = instr->varPool->poolSize;
  jit->next = state->all;
  state->all = jit;
  instr->jit = jit;
}

void jit_plan(CSOUND *csound, INSTRTXT *instr) {
  JIT_COUNTS *counts;
  for (INSTRTXT *at = instr; at != NULL; at = at->nxtinstxt)
    if (at->jit != NULL && at->jit->stepCount == 0)
      jit_voices_plan(csound, at->jit);
  if (csoundGetDebug(csound) & DEBUG_OPTIMIZER)
    for (; instr != NULL; instr = instr->nxtinstxt)
      if (instr->opcode_info == NULL &&
          (counts = jit_counts_find(csound, instr)) != NULL)
        jit_voices_explain(csound, instr, counts);
}

/* Whether the opcodes' argument pointers are what the code was made for. A
   by-reference call can pass one variable under two names, and code that
   keeps values in registers must not then write to either. */
static int32_t bindings_hold(const JIT_CODE *code, const char *lclbas) {
  for (int32_t i = 0; i < code->bindingCount; i++) {
    const JIT_BINDING *binding = &code->bindings[i];
    const char *target = *(char *const *)(lclbas + binding->slot);
    if (target == NULL)
      return 0;
    if (binding->offset >= 0) {
      if (target != lclbas + binding->offset)
        return 0;
    } else if (binding->leader != i) {
      if (target != *(char *const *)(lclbas +
                                     code->bindings[binding->leader].slot))
        return 0;
    } else {
      for (int32_t j = 0; j < i; j++) {
        const JIT_BINDING *other = &code->bindings[j];
        if (other->offset < 0 && other->leader == j &&
            (binding->written || other->written) &&
            target == *(char *const *)(lclbas + other->slot))
          return 0;
      }
    }
  }
  return 1;
}

/* The code of a template, unless its variables have moved since. */
static const JIT_TEMPLATE *template_code(const INSDS *ip) {
  const JIT_TEMPLATE *jit = ip->instr->jit;
  return jit != NULL && ip->nxtp != NULL &&
                 jit->poolSize == ip->instr->varPool->poolSize
             ? jit : NULL;
}

/* The shape for a local block of this size. loop allows a JIT_SAMPLE_LOOP. */
static const JIT_CODE *shape_code(const JIT_TEMPLATE *jit, uint32_t ksmps,
                                  int32_t loop) {
  if (loop && ksmps == 1 && jit->shapes[JIT_SAMPLE_LOOP].fn != NULL)
    return &jit->shapes[JIT_SAMPLE_LOOP];
  return &jit->shapes[ksmps == 1 ? JIT_ONE_SAMPLE : JIT_ANY_BLOCK];
}

const JIT_CODE *jit_bind(const INSDS *ip, int32_t loop) {
  const JIT_TEMPLATE *jit = template_code(ip);
  if (jit == NULL)
    return NULL;
  const JIT_CODE *code = shape_code(jit, ip->ksmps, loop);
  return code->fn != NULL && bindings_hold(code, (const char *)ip->lclbas)
             ? code : NULL;
}

void jit_instr_check(const INSDS *ip) {
  JIT_TEMPLATE *jit = ip->instr->jit;
  if (jit == NULL || ip->instr->opcode_info != NULL)
    return;
  /* What holds for one instance holds for all of them, so this can only
     discard code that no instance has run yet. */
  for (int32_t i = 0; i < JIT_SHAPES; i++)
    if (jit->shapes[i].fn != NULL &&
        !bindings_hold(&jit->shapes[i], (const char *)ip->lclbas))
      jit->shapes[i].fn = NULL;
  for (int32_t i = 0; i < jit->stepCount; i++)
    if (jit->steps[i].code.fn != NULL &&
        !bindings_hold(&jit->steps[i].code, (const char *)ip->lclbas)) {
      jit_voices_free(ip->csound, jit);
      break;
    }
}

int32_t jit_run(CSOUND *csound, const JIT_CODE *code, UOPCODE *udo,
                INSDS *ip, OPDS **next) {
  uint64_t size = ip->ksmps, first = 0, end = size;
  if (size != 1) { /* opcodes ignore the bounds of a block of one */
    first = ip->ksmps_offset;
    end -= ip->ksmps_no_end;
  }
  JIT_FRAME frame = {
      .csound = csound, .udo = udo, .ip = ip, .lclbas = ip->lclbas,
      .firstByte = first * sizeof(cs_float), .endByte = end * sizeof(cs_float),
      .blockBytes = size * sizeof(cs_float), .edges = first | (size - end)};
  int32_t status = code->fn(&frame);
  *next = status == JIT_RESUME && (udo == NULL || udo->ip != NULL) &&
                  ip->pds != NULL
              ? ip->pds->nxtp : NULL;
  return frame.error;
}

int32_t jit_instr_run(CSOUND *csound, INSDS *ip, int32_t cycles,
                      OPDS **last, int32_t *error) {
  const JIT_TEMPLATE *jit = template_code(ip);
  if (jit == NULL || csound->csdebug_data != NULL ||
      !ATOMIC_GET8(ip->actflg))
    return 0;
  const JIT_CODE *code = shape_code(jit, ip->ksmps, 1);
  if (code->fn == NULL)
    return 0;
  if (!code->loop) {
    OPDS *next;
    *error = jit_run(csound, code, NULL, ip, &next);
    *last = next != NULL ? ip->pds : NULL;
    return 0;
  }
  uint64_t kcounter = ip->kcounter, more;
  cs_float *spin = ip->spin, *spout = ip->spout;
  JIT_FRAME frame = {
      .csound = csound, .ip = ip, .lclbas = ip->lclbas,
      .end = cycles > 1 ? (uint64_t)cycles : 1,
      .spinStep = (uint64_t)csound->inchnls * sizeof(cs_float)};
  ip->kcounter--; /* the code counts a cycle as it begins */
  int32_t status = code->fn(&frame);
  more = status == JIT_DONE ? frame.end - 1 : frame.sample;
  ip->kcounter = kcounter + more;
  ip->spin = spin + more * (uint64_t)csound->inchnls;
  ip->spout = spout + more;
  *error = frame.error;
  *last = status == JIT_RESUME ? ip->pds : NULL;
  return (int32_t)more;
}

void jit_free_template(CSOUND *csound, const INSTRTXT *instr) {
  JIT_STATE *state = jit_state(csound);
  JIT_COUNTS *counts = jit_counts_find(csound, instr);
  if (counts != NULL)
    counts->instr = NULL;
  if (instr->jit == NULL || state == NULL)
    return;
  JIT_TEMPLATE **link = &state->all;
  while (*link != instr->jit)
    link = &(*link)->next;
  *link = instr->jit->next;
  free_template(csound, instr->jit);
}

void jit_free_all(CSOUND *csound) {
  JIT_STATE *state = jit_state(csound);
  if (state != NULL) {
    csound->Free(csound, state->builtins);
    state->builtins = NULL;
    state->builtinCount = 0;
    while (state->counts != NULL) {
      JIT_COUNTS *next = state->counts->next;
      csound->Free(csound, state->counts);
      state->counts = next;
    }
  }
  while (state != NULL && state->all != NULL) {
    JIT_TEMPLATE *next = state->all->next;
    state->all->instr->jit = NULL;
    free_template(csound, state->all);
    state->all = next;
  }
}

char *jit_c_source(CSOUND *csound, INSTRTXT *instr, int32_t shape) {
  JIR ir;
  char *source = NULL;
  if (jit_ir_build(csound, &ir, instr, shape))
    source = jit_c_emit(csound, &ir);
  jit_ir_free(csound, &ir);
  return source;
}
