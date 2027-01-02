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

#ifdef USE_JIT /* not in the Intel half of a universal macOS build */

#include "jit_backend.h"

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

static void free_inlined(CSOUND *csound, JIT_CODE *code) {
  if (code->inlined != NULL) {
    csound->Free(csound, code->inlined->bindings);
    csound->Free(csound, code->inlined->bases);
  }
  csound->Free(csound, code->inlined);
  code->inlined = NULL;
}

static void free_template(CSOUND *csound, JIT_TEMPLATE *jit) {
  jit_voices_free(csound, jit);
  for (int32_t i = 0; i < JIT_SHAPES; i++) {
    csound->Free(csound, jit->shapes[i].bindings);
    free_inlined(csound, &jit->shapes[i]);
  }
  csound->Free(csound, jit->performs);
  jit_code_free(jit->code, jit->codeSize);
  if (jit->inlinedCode != NULL)
    jit_code_free(jit->inlinedCode, jit->inlinedSize);
  csound->Free(csound, jit);
}

#ifndef __wasm__ /* where functions have numbers, see jit_wasm.c */
uintptr_t jit_gather(CSOUND *csound, JIT_BYTES *all, JIT_BYTES *code) {
  size_t at = all->size;
  all->size += code->size;
  all->bytes = csound->ReAlloc(csound, all->bytes, all->size);
  memcpy(all->bytes + at, code->bytes, code->size);
  if (code->functionCount > 0) {
    all->functions = csound->ReAlloc(
        csound, all->functions,
        (size_t)(all->functionCount + code->functionCount) *
            sizeof(*all->functions));
    for (int32_t i = 0; i < code->functionCount; i++) {
      JIT_FUNCTION_ENTRY entry = code->functions[i];
      entry.begin += (uint32_t)at;
      entry.end += (uint32_t)at;
      entry.unwind += (uint32_t)at;
      all->functions[all->functionCount++] = entry;
    }
  }
  csound->Free(csound, code->bytes);
  csound->Free(csound, code->functions);
  return (uintptr_t)at + 1;
}
#endif

/* Have these point into the memory that the code was copied to. */
static void set_places(JIT_CODE *code, void *memory) {
  uint8_t *start = (uint8_t *)memory - 1;
  if (code->fn != NULL)
    code->fn = (JIT_FN)(start + (uintptr_t)code->fn);
  for (int32_t i = 0; i < JIT_VOICE_SIZES; i++)
    if (code->voices[i] != NULL)
      code->voices[i] = (JIT_VOICES_FN)(start + (uintptr_t)code->voices[i]);
}

/* Add what this IR gives to all. The functions are places there until
   set_places. Returns 0 if there is no code. */
static int32_t emit_shape(CSOUND *csound, JIR *ir, JIT_CODE *result,
                          JIT_BYTES *all) {
  JIT_BYTES code;
  if (!jit_emit(csound, ir, &code))
    return 0;
  result->fn = (JIT_FN)jit_gather(csound, all, &code);
  result->loop = ir->shape == JIT_SAMPLE_LOOP;
  result->calls = ir->calls;
  result->arrays = ir->arrays;
  result->bindings = ir->bindings;
  result->bindingCount = ir->bindingCount;
  result->bases = ir->bases;
  result->baseCount = ir->baseCount;
  result->counterCount = ir->counterCount;
  result->reaches = ir->reaches;
  ir->bindings = NULL;
  ir->bases = NULL;
  result->instructions = code.instructions;
  for (int32_t i = 0; i < ir->codeCount; i++)
    result->work += ir->code[i].op >= JIR_ADD && ir->code[i].op <= JIR_NOT;
  return 1;
}

/* The same for several voices, as far as there is code for them. Returns for
   how many. */
static int32_t emit_voices(CSOUND *csound, JIR *ir, JIT_CODE *result,
                           JIT_BYTES *all) {
  JIT_BYTES code;
  int32_t most = 0; /* long code can be left out for the most voices */
  if (jit_ir_mask(csound, ir))
    for (int32_t i = 0; i < JIT_VOICE_SIZES; i++) {
      if (!jit_emit_voices(csound, ir, 2 << i, &code))
        break;
      result->voices[i] = (JIT_VOICES_FN)jit_gather(csound, all, &code);
      most = 2 << i;
    }
  return most;
}

static const char *const shape_names[] = {"sample loop", "one sample",
                                          "any block"};

/* Whether link_perf_chain would link this opcode. rates can be NULL. */
static int32_t op_performs(const struct udo_rates *rates, const TEXT *op) {
  const OENTRY *entry = op->oentry;
  return entry != NULL && entry->opname != NULL &&
         strcmp(entry->opname, "$label") && strcmp(entry->opname, "pset") &&
         (rates != NULL ? entry_performs(rates, entry)
                        : entry_perf(entry) != NULL);
}

/* JIT_TEMPLATE.performs for a template, which the caller frees. Read once, as
   another thread can change the rate of a UDO while the code is made. */
static uint8_t *find_performs(CSOUND *csound, const INSTRTXT *instr,
                              const struct udo_rates *rates, int32_t *count) {
  const OPTXT *op;
  int32_t i = 0;
  *count = 0;
  for (op = instr->nxtop; op != NULL && !jit_ir_is_end(&op->t); op = op->nxtop)
    (*count)++;
  uint8_t *performs = csound->Calloc(csound, (size_t)*count + 1);
  for (op = instr->nxtop; i < *count; op = op->nxtop)
    performs[i++] = (uint8_t)op_performs(rates, &op->t);
  return performs;
}

/* Code for a template, which nothing else knows of yet, or NULL. performs is its
   own from here on. */
static JIT_TEMPLATE *make_template(CSOUND *csound, const JIT_STATE *state,
                                   INSTRTXT *instr, uint8_t *performs,
                                   int32_t opcodeCount) {
  int32_t dump = csoundGetDebug(csound) & DEBUG_OPTIMIZER;
  int32_t oneSample = jit_ir_sets_one_sample(instr);
  JIT_TEMPLATE *jit = csound->Calloc(csound, sizeof(JIT_TEMPLATE));
  JIT_BYTES all = {0};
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
    JIT_CODE *result = &jit->shapes[shape];
    JIR ir;
    if (shape == (oneSample ? JIT_ANY_BLOCK : JIT_SAMPLE_LOOP))
      continue;
    if (jit_ir_build(csound, &ir, instr, shape, performs) &&
        emit_shape(csound, &ir, result, &all)) {
      if (dump) {
        csound->Message(csound, "JIT %s compiled for %s: "
                        "%d instructions, %d opcode calls\n",
                        name, shape_names[shape], (int)result->instructions,
                        (int)ir.calls);
        jit_ir_dump(csound, &ir);
      }
      if (shape == JIT_SAMPLE_LOOP && instr->opcode_info != NULL) {
        int32_t most = emit_voices(csound, &ir, result, &all);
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
                        name, shape_names[shape], reason);
        if (shape != JIT_ONE_SAMPLE && counts->code[0] == '\0')
          snprintf(counts->code, sizeof(counts->code), "%s", reason);
      }
    }
    jit_ir_free(csound, &ir);
  }
  if (all.size > 0) {
    if (state->mode != JIT_NO_MEMORY)
      jit->code = jit_code_alloc(csound, &all, &jit->codeSize);
    if (jit->code == NULL)
      snprintf(reason, sizeof(reason), "executable memory is not available");
  }
  csound->Free(csound, all.bytes);
  csound->Free(csound, all.functions);
  if (jit->code == NULL) {
    if (dump)
      csound->Message(csound, "JIT %s interpreted: %s\n", name, reason);
    for (int32_t i = 0; i < JIT_SHAPES; i++)
      csound->Free(csound, jit->shapes[i].bindings);
    csound->Free(csound, performs);
    csound->Free(csound, jit);
    return NULL;
  }
  for (int32_t i = 0; i < JIT_SHAPES; i++)
    set_places(&jit->shapes[i], jit->code);
  jit->instr = instr;
  jit->performs = performs;
  jit->opcodeCount = opcodeCount;
  jit->counts = counts;
  jit->poolSize = instr->varPool->poolSize;
  return jit;
}

static void publish_template(JIT_STATE *state, JIT_TEMPLATE *jit) {
  if (jit == NULL)
    return;
  csoundSpinLock(&state->lock);
  jit->serial = ++state->templates;
  jit->next = state->all;
  state->all = jit;
  csoundSpinUnLock(&state->lock);
  PUBLISH(((COMPILED_INSTR *)jit->instr)->jit, jit);
}

void jit_compile(CSOUND *csound, INSTRTXT *instr) {
  JIT_STATE *state = jit_state(csound);
  int32_t count;
  if (state == NULL || state->mode == JIT_OFF || instr->varPool == NULL ||
      jit_of(instr) != NULL)
    return;
  uint8_t *performs = find_performs(csound, instr, NULL, &count);
  publish_template(state, make_template(csound, state, instr, performs, count));
}

/* All that code without inlined UDOs is made from that another compilation can
   change, besides the arguments and JIT_TEMPLATE.performs: what the opcode table
   and a definition have. */
typedef struct {
  const char *name;
  SUBR init, perf;
  uint32_t size, flags;
  const OPCODINFO *udo;
  int32_t newStyle;
  const void *intypes, *outtypes, *inputs, *outputs;
} OPCODE_FACTS;

struct jit_ahead {
  JIT_AHEAD *next, **link; /* link is what points here */
  INSTRTXT *instr;
  JIT_TEMPLATE *jit; /* NULL if there can be no code */
  int32_t mode;      /* of the state */
  uint8_t *performs; /* as in the template */
  int32_t performsCount;
  int32_t count;
  OPCODE_FACTS facts[]; /* the template's own definition, then its opcodes */
};

static OPCODE_FACTS facts_of(const OENTRY *entry, const OPCODINFO *udo) {
  OPCODE_FACTS facts;
  memset(&facts, 0, sizeof(facts)); /* the padding too, for memcmp */
  if (entry != NULL) {
    facts.name = entry->opname;
    facts.init = entry->init;
    if (entry->useropinfo == NULL) /* the others are in performs */
      facts.perf = entry_perf(entry);
    facts.size = entry->dsblksiz;
    facts.flags = entry->flags;
    udo = entry->useropinfo;
  }
  if (udo != NULL) {
    facts.udo = udo;
    facts.newStyle = udo->newStyle;
    facts.intypes = LOAD_LINK(udo->intypes);
    facts.outtypes = LOAD_LINK(udo->outtypes);
    facts.inputs = LOAD_LINK(udo->in_arg_pool);
    facts.outputs = LOAD_LINK(udo->out_arg_pool);
  }
  return facts;
}

static int32_t facts_hold(const JIT_AHEAD *ahead) {
  int32_t i = 1;
  OPCODE_FACTS now = facts_of(NULL, ahead->instr->opcode_info);
  if (memcmp(&now, &ahead->facts[0], sizeof(now)))
    return 0;
  for (const OPTXT *op = ahead->instr->nxtop; op != NULL; op = op->nxtop) {
    now = facts_of(op->t.oentry, NULL);
    if (i == ahead->count || memcmp(&now, &ahead->facts[i++], sizeof(now)))
      return 0;
  }
  return i == ahead->count;
}

/* Whether new notes will perform what the code does. */
static int32_t performs_hold(const JIT_AHEAD *ahead) {
  const OPTXT *op = ahead->instr->nxtop;
  for (int32_t i = 0; i < ahead->performsCount; i++, op = op->nxtop)
    if (op_performs(NULL, &op->t) != ahead->performs[i])
      return 0;
  return 1;
}

int32_t jit_wants_ahead(CSOUND *csound) {
  const JIT_STATE *state = jit_state(csound);
  /* Messages name the instrument by its place in the engine, and notes are
     counted in a list that only the merge may add to. */
  return state != NULL && state->mode != JIT_OFF &&
         !(csoundGetDebug(csound) & DEBUG_OPTIMIZER);
}

JIT_AHEAD *jit_compile_ahead(CSOUND *csound, INSTRTXT *instr,
                             const struct udo_rates *rates) {
  JIT_STATE *state = jit_state(csound);
  int32_t count = 1;
  if (!jit_wants_ahead(csound) || instr->varPool == NULL)
    return NULL;
  for (const OPTXT *op = instr->nxtop; op != NULL; op = op->nxtop)
    count++;
  JIT_AHEAD *ahead = csound->Calloc(
      csound, sizeof(JIT_AHEAD) + (size_t)count * sizeof(OPCODE_FACTS));
  ahead->instr = instr;
  ahead->mode = state->mode;
  ahead->count = count;
  ahead->facts[0] = facts_of(NULL, instr->opcode_info);
  count = 1;
  for (const OPTXT *op = instr->nxtop; op != NULL; op = op->nxtop)
    ahead->facts[count++] = facts_of(op->t.oentry, NULL);
  ahead->performs = find_performs(csound, instr, rates, &ahead->performsCount);
  uint8_t *performs = csound->Calloc(csound, (size_t)ahead->performsCount + 1);
  memcpy(performs, ahead->performs, (size_t)ahead->performsCount);
  ahead->jit =
      make_template(csound, state, instr, performs, ahead->performsCount);
  csoundSpinLock(&state->lock);
  ahead->next = state->ahead;
  ahead->link = &state->ahead;
  if (ahead->next != NULL)
    ahead->next->link = &ahead->next;
  state->ahead = ahead;
  csoundSpinUnLock(&state->lock);
  /* The facts were read before the code was made. If they are the same after
     it, the code was made from them: these only ever change once. */
  if (!facts_hold(ahead)) {
    jit_ahead_free(csound, ahead);
    return NULL;
  }
  return ahead;
}

/* Free it and return the code, which is the caller's now. */
static JIT_TEMPLATE *take_ahead(CSOUND *csound, JIT_STATE *state,
                                JIT_AHEAD *ahead) {
  JIT_TEMPLATE *jit = ahead->jit;
  csoundSpinLock(&state->lock);
  *ahead->link = ahead->next;
  if (ahead->next != NULL)
    ahead->next->link = ahead->link;
  csoundSpinUnLock(&state->lock);
  csound->Free(csound, ahead->performs);
  csound->Free(csound, ahead);
  return jit;
}

void jit_ahead_free(CSOUND *csound, JIT_AHEAD *ahead) {
  if (ahead == NULL)
    return;
  JIT_TEMPLATE *jit = take_ahead(csound, jit_state(csound), ahead);
  if (jit != NULL)
    free_template(csound, jit);
}

void jit_adopt(CSOUND *csound, INSTRTXT *instr, JIT_AHEAD *ahead,
               int32_t holds) {
  JIT_STATE *state = jit_state(csound);
  /* The options can have changed too. With messages on, notes are counted. */
  if (ahead != NULL && holds && ahead->instr == instr &&
      jit_of(instr) == NULL &&
      ahead->mode == state->mode &&
      !(csoundGetDebug(csound) & DEBUG_OPTIMIZER) && facts_hold(ahead) &&
      performs_hold(ahead)) {
    publish_template(state, take_ahead(csound, state, ahead));
    state->adopted++;
    return;
  }
  jit_ahead_free(csound, ahead);
  jit_compile(csound, instr);
}

/* Compile the code again with the bodies of the UDOs that it calls, for the
   shapes where some can be put in. */
static void inline_calls(CSOUND *csound, JIT_TEMPLATE *jit) {
  int32_t dump = csoundGetDebug(csound) & DEBUG_OPTIMIZER;
  JIT_BYTES all = {0};
  char name[128];
  if (dump)
    name_template(csound, jit->instr, name, sizeof(name));
  for (int32_t shape = 0; shape < JIT_SHAPES; shape++) {
    JIT_CODE *plain = &jit->shapes[shape];
    int32_t done = 0;
    JIR ir;
    if (plain->fn == NULL || !plain->calls)
      continue;
    JIT_CODE *result = csound->Calloc(csound, sizeof(JIT_CODE));
    if (jit_ir_build_inlined(csound, &ir, jit->instr, shape) &&
        emit_shape(csound, &ir, result, &all)) {
      plain->inlined = result;
      for (int32_t i = 1; i < result->baseCount; i++)
        done += result->bases[i].kind == JIT_BASE_CALL;
      if (dump) {
        csound->Message(csound, "JIT %s inlined %d UDO calls for %s: "
                        "%d instructions, %d opcode calls\n", name, (int)done,
                        shape_names[shape], (int)result->instructions,
                        (int)result->calls);
        jit_ir_dump(csound, &ir);
      }
      if (shape == JIT_SAMPLE_LOOP && jit->instr->opcode_info != NULL &&
          emit_voices(csound, &ir, result, &all) > 0 && jit->counts != NULL)
        jit->counts->code[0] = '\0';
    } else {
      if (dump)
        csound->Message(csound, "JIT %s inlined no UDO calls for %s%s%s\n",
                        name, shape_names[shape],
                        ir.reason[0] != '\0' ? ": " : "", ir.reason);
      csound->Free(csound, result);
    }
    jit_ir_free(csound, &ir);
  }
  if (all.size > 0)
    jit->inlinedCode = jit_code_alloc(csound, &all, &jit->inlinedSize);
  csound->Free(csound, all.bytes);
  csound->Free(csound, all.functions);
  if (dump && all.size > 0 && jit->inlinedCode == NULL)
    csound->Message(csound, "JIT %s runs no inlined UDO calls: executable "
                    "memory is not available\n", name);
  for (int32_t i = 0; i < JIT_SHAPES; i++) {
    if (jit->inlinedCode == NULL)
      free_inlined(csound, &jit->shapes[i]);
    else if (jit->shapes[i].inlined != NULL)
      set_places(jit->shapes[i].inlined, jit->inlinedCode);
  }
}

/* Give up inlined code with the body of a UDO that gives its outputs at init,
   if that wasn't known when it was made. */
static void retire_code(JIT_STATE *state) {
  csoundSpinLock(&state->lock);
  for (const JIT_TEMPLATE *jit = state->all; jit != NULL; jit = jit->next)
    for (int32_t i = 0; i < JIT_SHAPES; i++) {
      JIT_CODE *code = jit->shapes[i].inlined;
      for (int32_t j = 1; code != NULL && j < code->baseCount; j++)
        if (code->bases[j].kind == JIT_BASE_CALL && !code->bases[j].gives)
          for (const JIT_TEMPLATE *body = state->all; body != NULL;
               body = body->next)
            if (body->serial == code->bases[j].serial && body->gives)
              ATOMIC_SET(code->retired, 1);
    }
  csoundSpinUnLock(&state->lock);
}

void jit_plan(CSOUND *csound, INSTRTXT *instr) {
  JIT_STATE *state = jit_state(csound);
  JIT_COUNTS *counts;
  JIT_TEMPLATE *jit;
  int32_t gifts = 0;
  for (INSTRTXT *at = instr; at != NULL; at = at->nxtinstxt)
    gifts |= jit_ir_find_gifts(at);
  /* Who calls an earlier definition calls the latest now, in whatever way. */
  for (const OPCODINFO *info =
           state != NULL && state->inlining ? csound->opcodeInfo : NULL;
       info != NULL; info = info->prv) {
    const OPCODINFO *latest = LOAD_LINK(info->latest);
    if (latest != NULL && latest != info && latest->ip != NULL &&
        (jit = jit_of(latest->ip)) != NULL)
      jit->gives = 1;
  }
  if (gifts && state != NULL && state->inlining)
    retire_code(state);
  for (INSTRTXT *at = instr; at != NULL; at = at->nxtinstxt)
    if ((jit = jit_of(at)) != NULL && !jit->planned) {
      jit->planned = 1;
      if (state->inlining)
        inline_calls(csound, jit);
    }
  for (INSTRTXT *at = instr; at != NULL; at = at->nxtinstxt)
    if ((jit = jit_of(at)) != NULL && jit->stepCount == 0)
      jit_voices_plan(csound, jit);
  if (csoundGetDebug(csound) & DEBUG_OPTIMIZER)
    for (; instr != NULL; instr = instr->nxtinstxt)
      if (instr->opcode_info == NULL &&
          (counts = jit_counts_find(csound, instr)) != NULL)
        jit_voices_explain(csound, instr, counts);
}

/* Whether the opcodes' argument pointers are what the code was made for. A
   by-reference call can pass one variable under two names, and code that
   keeps values in registers must not then write to either. bases are those of
   the frame. */
static int32_t bindings_hold(const JIT_CODE *code, char *const *bases) {
  for (int32_t i = 0; i < code->bindingCount; i++) {
    const JIT_BINDING *binding = &code->bindings[i];
    const char *target =
        *(char *const *)(bases[binding->slotBase] + binding->slot);
    if (target == NULL)
      return 0;
    if (binding->offset >= 0) {
      if (target != bases[binding->base] + binding->offset)
        return 0;
    } else if (binding->leader != i) {
      const JIT_BINDING *leader = &code->bindings[binding->leader];
      if (target != *(char *const *)(bases[leader->slotBase] + leader->slot))
        return 0;
    } else {
      for (int32_t j = 0; j < i; j++) {
        const JIT_BINDING *other = &code->bindings[j];
        if (other->offset < 0 && other->leader == j &&
            (binding->written || other->written) &&
            target == *(char *const *)(bases[other->slotBase] + other->slot))
          return 0;
      }
    }
  }
  return 1;
}
/* The same for code without inlined UDOs */
static int32_t plain_bindings_hold(const JIT_CODE *code, const INSDS *ip) {
  char *const bases[1] = {(char *)ip->lclbas};
  return bindings_hold(code, bases);
}

void jit_link(INSDS *ip) {
  JIT_TEMPLATE *jit = jit_of(ip->instr);
  const OPDS *linked = ip->nxtp;
  const OPTXT *op = ip->instr->nxtop;
  if (ip->private_data == NULL)
    return;
  for (int32_t i = 0; jit != NULL && i < jit->opcodeCount; i++, op = op->nxtop)
    if (jit->performs[i]) {
      if (linked == NULL || linked->optext != op)
        jit = NULL;
      else
        linked = linked->nxtp;
    }
  *(JIT_TEMPLATE **)ip->private_data = linked == NULL ? jit : NULL;
}

/* The code of an instance, unless the variables of its template have moved
   since. */
static const JIT_TEMPLATE *template_code(const INSDS *ip) {
  const JIT_TEMPLATE *jit = jit_of_instance(ip);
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
  return code->fn != NULL && plain_bindings_hold(code, ip)
             ? code : NULL;
}

void jit_instr_check(const INSDS *ip) {
  /* not only if this one has linked what the code performs: a later one can */
  JIT_TEMPLATE *jit = jit_of(ip->instr);
  if (jit == NULL || ip->instr->opcode_info != NULL ||
      jit->poolSize != ip->instr->varPool->poolSize) /* as in template_code */
    return;
  /* What holds for one instance holds for all of them, so this can only
     discard code that no instance has run yet. */
  for (int32_t i = 0; i < JIT_SHAPES; i++)
    if (jit->shapes[i].fn != NULL &&
        !plain_bindings_hold(&jit->shapes[i], ip))
      jit->shapes[i].fn = NULL;
  for (int32_t i = 0; i < jit->stepCount; i++)
    if (jit->steps[i].code.fn != NULL &&
        !plain_bindings_hold(&jit->steps[i].code, ip)) {
      jit_voices_free(ip->csound, jit);
      break;
    }
}

/* UOPCODE.inlined for a call that does not fit the code */
static const JIT_BASE refused;

/* Whether this call is what the code was made for. */
static int32_t call_fits(const JIT_BASE *base, UOPCODE *call) {
  const JIT_TEMPLATE *body = template_code(call->ip);
  return body != NULL && body->serial == base->serial &&
         user_opcode_can_inline(call, base->byReference, base->copiesInputs);
}

const JIT_CODE *jit_find_inlined(const JIT_CODE *code, JIT_FRAME *frame) {
  JIT_CODE *inlined = code->inlined;
  int32_t known = 1;
  if (ATOMIC_GET(inlined->retired))
    return code;
  char **bases = frame->bases;
  bases[0] = (char *)frame->lclbas;
  for (int32_t i = 1; i < inlined->baseCount; i++) {
    const JIT_BASE *base = &inlined->bases[i];
    char *at = bases[base->from] + base->offset;
    switch (base->kind) {
    case JIT_BASE_CALL: {
      UOPCODE *call = (UOPCODE *)at;
      if (call->ip == NULL || call->inlined == &refused ||
          !ATOMIC_GET(call->ip->init_done) || !ATOMIC_GET8(call->ip->actflg))
        return code;
      if (call->inlined != base) {
        if (!call_fits(base, call)) {
          call->inlined = &refused;
          return code;
        }
        known = 0;
      }
      bases[i] = (char *)call->ip->lclbas;
      break;
    }
    case JIT_BASE_POINTER:
      if ((bases[i] = *(char **)at) == NULL)
        return code;
      break;
    case JIT_BASE_OFFSET: bases[i] = at; break;
    case JIT_BASE_COUNTS: bases[i] = (char *)frame->counts; break;
    }
  }
  if (!known) { /* This holds until a call is set up again or bound anew. */
    const int32_t fits = bindings_hold(inlined, bases);
    for (int32_t i = 1; i < inlined->baseCount; i++) {
      const JIT_BASE *base = &inlined->bases[i];
      if (base->kind == JIT_BASE_CALL)
        ((UOPCODE *)(bases[base->from] + base->offset))->inlined =
            fits ? base : &refused;
    }
    if (!fits)
      return code;
  }
  for (int32_t i = 0; i < inlined->counterCount; i++)
    frame->counts[i] = FL(0.0);
  if (inlined->reaches) {
    frame->code = inlined;
    frame->execution = opcode_execution_current();
    frame->depth = 0;
  }
  return inlined;
}

/* The call to the UDO that has this base. */
static UOPCODE *call_of(const JIT_FRAME *frame, int64_t base) {
  const JIT_BASE *at = &frame->code->bases[base];
  return (UOPCODE *)(frame->bases[at->from] + at->offset);
}

/* What useropcd_pass_by_copy and useropcd_pass_by_ref do before the body. */
static void enter_body(JIT_FRAME *frame, int64_t base) {
  UOPCODE *call = call_of(frame, base);
  INSDS *caller = call->h.insdshead, *ip = call->ip;
  caller->pds = &call->h;
  ip->relesing = ATOMIC_GET8(caller->relesing);
  ip->spin = caller->spin;
  ip->spout = caller->spout;
  ip->ksmps_offset = caller->ksmps_offset;
  ip->ksmps_no_end = caller->ksmps_no_end;
  OPCODE_EXECUTION *scope = &frame->scopes[frame->depth++];
  opcode_execution_enter(frame->csound, scope, OPCODE_PERF, ip, NULL);
  frame->execution = scope;
  frame->call = base;
}

static void leave_scope(JIT_FRAME *frame) {
  opcode_execution_leave(frame->execution);
  frame->execution = frame->execution->outer;
  frame->depth--;
}

/* And after it */
static void leave_body(JIT_FRAME *frame, int64_t base) {
  UOPCODE *call = call_of(frame, base);
  if (frame->code->bases[base].byReference) {
    call->ip->pds = NULL;
  } else {
    call->ip->ksmps_offset = 0;
    call->ip->ksmps_no_end = 0;
  }
  leave_scope(frame);
  frame->call = frame->code->bases[base].from;
}

void jit_enter(JIT_FRAME *frame, int64_t base) {
  enter_body(frame, base);
  call_of(frame, base)->ip->kcounter++;
}

int32_t jit_leave(JIT_FRAME *frame, int64_t base) {
  UOPCODE *call = call_of(frame, base);
  const INSDS *caller = call->h.insdshead;
  leave_body(frame, base);
  const UOPCODE *outer =
      frame->call != 0 ? call_of(frame, frame->call) : frame->udo;
  return (outer != NULL && outer->ip == NULL) || caller->pds != &call->h ||
         !ATOMIC_GET8(caller->actflg);
}

/* Enter the bodies that lead to this one, from the innermost that is entered
   already. */
static void enter_bodies(JIT_FRAME *frame, int64_t base, int64_t entered) {
  if (base != entered) {
    enter_bodies(frame, frame->code->bases[base].from, entered);
    enter_body(frame, base);
  }
}

int32_t jit_fall_back(JIT_FRAME *frame, int64_t base, int64_t offset) {
  OPDS *op = (OPDS *)(frame->bases[base] + offset);
  const int64_t entered = frame->call;
  enter_bodies(frame, base, entered);
  op->insdshead->pds = op;
  frame->error = op->perf(frame->csound, op);
  while (frame->error == OK && frame->call != entered)
    leave_body(frame, frame->call);
  return frame->error;
}

int32_t jit_finish_bodies(JIT_FRAME *frame, int32_t status) {
  int32_t error = status == JIT_ERROR ? frame->error : OK;
  while (frame->call != 0) {
    UOPCODE *call = call_of(frame, frame->call);
    error = user_opcode_finish(frame->csound, call,
                               frame->execution->instrument, error);
    leave_scope(frame);
    frame->call = frame->code->bases[frame->call].from;
  }
  frame->error = error;
  return error != OK ? JIT_ERROR : JIT_RESUME;
}

void jit_add_counts(const JIT_CODE *code, const JIT_FRAME *frame,
                    uint64_t runs) {
  for (int32_t i = 1; i < code->baseCount; i++) {
    const JIT_BASE *base = &code->bases[i];
    if (base->kind != JIT_BASE_CALL || base->enters)
      continue;
    INSDS *ip = ((UOPCODE *)(frame->bases[base->from] + base->offset))->ip;
    if (ip != NULL)
      ip->kcounter += base->counter < 0
                          ? runs : (uint64_t)frame->counts[base->counter];
  }
}

int32_t jit_run(CSOUND *csound, const JIT_CODE *code, UOPCODE *udo,
                INSDS *ip, OPDS **next) {
  uint64_t size = ip->ksmps, first = 0, end = size;
  if (size != 1) { /* opcodes ignore the bounds of a block of one */
    first = ip->ksmps_offset;
    end -= ip->ksmps_no_end;
  }
  JIT_FRAME frame;
  jit_frame_init(&frame, csound, udo, ip);
  frame.firstByte = first * sizeof(cs_float);
  frame.endByte = end * sizeof(cs_float);
  frame.blockBytes = size * sizeof(cs_float);
  frame.edges = first | (size - end);
  /* In a block with no sample of the note, UDOs can leave their body out. */
  if ((uint64_t)ip->ksmps_offset + ip->ksmps_no_end < size)
    code = jit_inlined(code, &frame);
  int32_t status = code->fn(&frame);
  status = jit_end_inlined(code, &frame, 1, status);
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
  JIT_FRAME frame;
  jit_frame_init(&frame, csound, NULL, ip);
  frame.end = cycles > 1 ? (uint64_t)cycles : 1;
  frame.spinStep = (uint64_t)csound->inchnls * sizeof(cs_float);
  if (ip->ksmps_offset == 0 && ip->ksmps_no_end == 0)
    code = jit_inlined(code, &frame);
  ip->kcounter--; /* the code counts a cycle as it begins */
  int32_t status = code->fn(&frame);
  more = status == JIT_DONE ? frame.end - 1 : frame.sample;
  status = jit_end_inlined(code, &frame, more + 1, status);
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
    PUBLISH(counts->instr, NULL);
  JIT_TEMPLATE *jit = jit_of(instr);
  if (jit == NULL || state == NULL)
    return;
  csoundSpinLock(&state->lock);
  for (JIT_TEMPLATE **link = &state->all; *link != NULL; link = &(*link)->next)
    if (*link == jit) {
      *link = jit->next;
      break;
    }
  csoundSpinUnLock(&state->lock);
  free_template(csound, jit);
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
  while (state != NULL && state->ahead != NULL)
    jit_ahead_free(csound, state->ahead);
  while (state != NULL && state->all != NULL) {
    JIT_TEMPLATE *next = state->all->next;
    ((COMPILED_INSTR *)state->all->instr)->jit = NULL;
    free_template(csound, state->all);
    state->all = next;
  }
}

char *jit_c_source(CSOUND *csound, INSTRTXT *instr, int32_t shape) {
  JIR ir;
  char *source = NULL;
  if (jit_ir_build(csound, &ir, instr, shape, NULL))
    source = jit_c_emit(csound, &ir);
  jit_ir_free(csound, &ir);
  return source;
}

char *jit_c_source_inlined(CSOUND *csound, INSTRTXT *instr, int32_t shape) {
  JIR ir;
  char *source = NULL;
  if (jit_ir_build_inlined(csound, &ir, instr, shape))
    source = jit_c_emit(csound, &ir);
  jit_ir_free(csound, &ir);
  return source;
}

#endif
