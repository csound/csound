/*
  native_udo.c: compile, own and run native code of UDOs and instruments.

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

static NATIVE_STATE *native_state(CSOUND *csound) {
  return csoundQueryGlobalVariable(csound, "__native_udo");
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

static void free_native(CSOUND *csound, NATIVE_UDO *native) {
  native_voices_free(csound, native);
  for (int32_t i = 0; i < NATIVE_SHAPES; i++)
    csound->Free(csound, native->shapes[i].bindings);
  native_code_free(native->code, native->codeSize);
  csound->Free(csound, native);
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

static uint32_t *mapped(const NATIVE_UDO *native, uintptr_t place) {
  return (uint32_t *)native->code + (place - 1);
}

void native_udo_compile(CSOUND *csound, INSTRTXT *instr) {
  static const char *names[] = {"sample loop", "one sample", "any block"};
  NATIVE_STATE *state = native_state(csound);
  if (state == NULL || state->mode == NATIVE_UDO_OFF ||
      instr->varPool == NULL || instr->native != NULL)
    return;
  int32_t dump = csoundGetDebug(csound) & DEBUG_OPTIMIZER;
  int32_t oneSample = native_ir_sets_one_sample(instr);
  NATIVE_UDO *native = csound->Calloc(csound, sizeof(NATIVE_UDO));
  GATHERED all = {NULL, 0};
  char reason[sizeof(((NIR *)NULL)->reason)] = "", name[128];
  if (dump)
    name_template(csound, instr, name, sizeof(name));

  /* The shapes share one piece of memory, which is mapped in whole pages. */
  for (int32_t shape = 0; shape < NATIVE_SHAPES; shape++) {
    size_t count = 0;
    uint32_t *code = NULL;
    NIR ir;
    if (shape == (oneSample ? NATIVE_ANY_BLOCK : NATIVE_SAMPLE_LOOP))
      continue;
    if (native_ir_build(csound, &ir, instr, shape))
      code = native_arm64_emit(csound, &ir, &count);
    if (code != NULL) {
      native->shapes[shape].fn =
          (NATIVE_UDO_FN)gather(csound, &all, code, count);
      native->shapes[shape].loop = shape == NATIVE_SAMPLE_LOOP;
      native->shapes[shape].calls = ir.calls;
      native->shapes[shape].bindings = ir.bindings;
      native->shapes[shape].bindingCount = ir.bindingCount;
      ir.bindings = NULL;
      if (dump) {
        csound->Message(csound, "NATIVE-UDO %s compiled for %s: "
                        "%d instructions, %d opcode calls\n",
                        name, names[shape], (int)count, (int)ir.calls);
        native_ir_dump(csound, &ir);
      }
      if (shape == NATIVE_SAMPLE_LOOP && instr->opcode_info != NULL) {
        if (native_ir_mask(csound, &ir))
          for (int32_t i = 0; i < NATIVE_VOICE_SIZES; i++) {
            code = native_arm64_emit_voices(csound, &ir, 2 << i, &count);
            if (code == NULL)
              break;
            native->shapes[shape].voices[i] =
                (NATIVE_VOICES_FN)gather(csound, &all, code, count);
          }
        if (dump && ir.reason[0] == '\0') {
          csound->Message(csound, "NATIVE-UDO %s for several voices:\n", name);
          native_ir_dump(csound, &ir);
        } else if (dump) {
          csound->Message(csound, "NATIVE-UDO %s runs one voice at a time: "
                          "%s\n", name, ir.reason);
        }
      }
    } else {
      snprintf(reason, sizeof(reason), "%s", ir.reason);
      if (dump)
        csound->Message(csound, "NATIVE-UDO %s not compiled for %s: %s\n",
                        name, names[shape], reason);
    }
    native_ir_free(csound, &ir);
  }
  if (all.count > 0) {
    if (state->mode != NATIVE_UDO_NO_MEMORY)
      native->code = native_code_alloc(all.code, all.count * sizeof(uint32_t),
                                       &native->codeSize);
    if (native->code == NULL)
      snprintf(reason, sizeof(reason), "executable memory is not available");
  }
  csound->Free(csound, all.code);
  if (native->code == NULL) {
    if (dump)
      csound->Message(csound, "NATIVE-UDO %s interpreted: %s\n", name, reason);
    for (int32_t i = 0; i < NATIVE_SHAPES; i++)
      csound->Free(csound, native->shapes[i].bindings);
    csound->Free(csound, native);
    return;
  }
  for (int32_t i = 0; i < NATIVE_SHAPES; i++) {
    NATIVE_CODE *shape = &native->shapes[i];
    if (shape->fn != NULL)
      shape->fn = (NATIVE_UDO_FN)mapped(native, (uintptr_t)shape->fn);
    for (int32_t j = 0; j < NATIVE_VOICE_SIZES; j++)
      if (shape->voices[j] != NULL)
        shape->voices[j] =
            (NATIVE_VOICES_FN)mapped(native, (uintptr_t)shape->voices[j]);
  }
  native->instr = instr;
  native->poolSize = instr->varPool->poolSize;
  native->next = state->all;
  state->all = native;
  instr->native = native;
}

void native_udo_plan(CSOUND *csound, INSTRTXT *instr) {
  for (; instr != NULL; instr = instr->nxtinstxt)
    if (instr->native != NULL && instr->native->stepCount == 0)
      native_voices_plan(csound, instr->native);
}

/* Whether the opcodes' argument pointers are what the code was made for. A
   by-reference call can pass one variable under two names, and code that
   keeps values in registers must not then write to either. */
static int32_t bindings_hold(const NATIVE_CODE *code, const char *lclbas) {
  for (int32_t i = 0; i < code->bindingCount; i++) {
    const NATIVE_BINDING *binding = &code->bindings[i];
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
        const NATIVE_BINDING *other = &code->bindings[j];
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
static const NATIVE_UDO *template_code(const INSDS *ip) {
  const NATIVE_UDO *native = ip->instr->native;
  return native != NULL && ip->nxtp != NULL &&
                 native->poolSize == ip->instr->varPool->poolSize
             ? native : NULL;
}

/* The shape for a local block of this size. loop allows a NATIVE_SAMPLE_LOOP. */
static const NATIVE_CODE *shape_code(const NATIVE_UDO *native, uint32_t ksmps,
                                     int32_t loop) {
  if (loop && ksmps == 1 && native->shapes[NATIVE_SAMPLE_LOOP].fn != NULL)
    return &native->shapes[NATIVE_SAMPLE_LOOP];
  return &native->shapes[ksmps == 1 ? NATIVE_ONE_SAMPLE : NATIVE_ANY_BLOCK];
}

const NATIVE_CODE *native_udo_bind(const INSDS *ip, int32_t loop) {
  const NATIVE_UDO *native = template_code(ip);
  if (native == NULL)
    return NULL;
  const NATIVE_CODE *code = shape_code(native, ip->ksmps, loop);
  return code->fn != NULL && bindings_hold(code, (const char *)ip->lclbas)
             ? code : NULL;
}

void native_instr_check(const INSDS *ip) {
  NATIVE_UDO *native = ip->instr->native;
  if (native == NULL || ip->instr->opcode_info != NULL)
    return;
  /* What holds for one instance holds for all of them, so this can only
     discard code that no instance has run yet. */
  for (int32_t i = 0; i < NATIVE_SHAPES; i++)
    if (native->shapes[i].fn != NULL &&
        !bindings_hold(&native->shapes[i], (const char *)ip->lclbas))
      native->shapes[i].fn = NULL;
  for (int32_t i = 0; i < native->stepCount; i++)
    if (native->steps[i].code.fn != NULL &&
        !bindings_hold(&native->steps[i].code, (const char *)ip->lclbas)) {
      native_voices_free(ip->csound, native);
      break;
    }
}

int32_t native_udo_run(CSOUND *csound, const NATIVE_CODE *code, UOPCODE *udo,
                       INSDS *ip, OPDS **next) {
  uint64_t size = ip->ksmps, first = 0, end = size;
  if (size != 1) { /* opcodes ignore the bounds of a block of one */
    first = ip->ksmps_offset;
    end -= ip->ksmps_no_end;
  }
  NATIVE_UDO_FRAME frame = {
      .csound = csound, .udo = udo, .ip = ip, .lclbas = ip->lclbas,
      .firstByte = first * sizeof(cs_float), .endByte = end * sizeof(cs_float),
      .blockBytes = size * sizeof(cs_float), .edges = first | (size - end)};
  int32_t status = code->fn(&frame);
  *next = status == NATIVE_UDO_RESUME && (udo == NULL || udo->ip != NULL) &&
                  ip->pds != NULL
              ? ip->pds->nxtp : NULL;
  return frame.error;
}

int32_t native_instr_run(CSOUND *csound, INSDS *ip, int32_t cycles,
                         OPDS **last, int32_t *error) {
  const NATIVE_UDO *native = template_code(ip);
  if (native == NULL || csound->csdebug_data != NULL ||
      !ATOMIC_GET8(ip->actflg))
    return 0;
  const NATIVE_CODE *code = shape_code(native, ip->ksmps, 1);
  if (code->fn == NULL)
    return 0;
  if (!code->loop) {
    OPDS *next;
    *error = native_udo_run(csound, code, NULL, ip, &next);
    *last = next != NULL ? ip->pds : NULL;
    return 0;
  }
  uint64_t kcounter = ip->kcounter, more;
  cs_float *spin = ip->spin, *spout = ip->spout;
  NATIVE_UDO_FRAME frame = {
      .csound = csound, .ip = ip, .lclbas = ip->lclbas,
      .end = cycles > 1 ? (uint64_t)cycles : 1,
      .spinStep = (uint64_t)csound->inchnls * sizeof(cs_float)};
  ip->kcounter--; /* the code counts a cycle as it begins */
  int32_t status = code->fn(&frame);
  more = status == NATIVE_UDO_DONE ? frame.end - 1 : frame.sample;
  ip->kcounter = kcounter + more;
  ip->spin = spin + more * (uint64_t)csound->inchnls;
  ip->spout = spout + more;
  *error = frame.error;
  *last = status == NATIVE_UDO_RESUME ? ip->pds : NULL;
  return (int32_t)more;
}

void native_udo_free_template(CSOUND *csound, const INSTRTXT *instr) {
  NATIVE_STATE *state = native_state(csound);
  if (instr->native == NULL || state == NULL)
    return;
  NATIVE_UDO **link = &state->all;
  while (*link != instr->native)
    link = &(*link)->next;
  *link = instr->native->next;
  free_native(csound, instr->native);
}

void native_udo_free_all(CSOUND *csound) {
  NATIVE_STATE *state = native_state(csound);
  while (state != NULL && state->all != NULL) {
    NATIVE_UDO *next = state->all->next;
    state->all->instr->native = NULL;
    free_native(csound, state->all);
    state->all = next;
  }
}

char *native_udo_c_source(CSOUND *csound, INSTRTXT *instr, int32_t shape) {
  NIR ir;
  char *source = NULL;
  if (native_ir_build(csound, &ir, instr, shape))
    source = native_c_emit(csound, &ir);
  native_ir_free(csound, &ir);
  return source;
}
