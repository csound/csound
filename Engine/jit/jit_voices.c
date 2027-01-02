/*
  jit_voices.c: run the notes of one instrument together.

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
#include "entry.h"
#include "interlocks.h"
#include "rendered_note.h"

/* Notes of one instrument that follow each other in the active list can run
   their calls of one UDO together. For that, what each note does before the
   call must not be noticed by the notes ahead of it, which are not finished
   yet. The opcodes before the last such call must be local: they read and
   write only the note's own memory, or read tables and globals that nothing in
   the instrument writes. After it each note runs to its end in turn, so there
   opcodes can also add to the output and write globals. */

/* Opcodes that are local. The names are without the part after a period. */
static const char *const local_opcodes[] = {
    "##add", "##addin", "##div", "##divin", "##mod", "##mul", "##muladd",
    "##mulin", "##pow", "##sub", "##subin", "##b2k", "##k2B", "&&", "||", "!",
    "!=", "<", "<=", "==", ">", ">=", "=", "K35_hpf", "K35_lpf", "a", "abs",
    "adsr", "ampdb", "ampdbfs", "areson", "atone", "atonek", "balance",
    "balance2", "biquad", "bqrez", "butbp", "butbr", "buthp", "butlp",
    "butterbp", "butterbr", "butterhp", "butterlp", "ceil", "cent", "cos",
    "cosh", "cosinv", "cpsmidinn", "cpsoct", "cpspch", "dbamp", "dcblock",
    "dcblock2", "delay", "delay1", "diode_ladder", "diodeladder", "divz",
    "downsamp", "exp", "expon", "expseg", "expsegb", "expsegr", "floor",
    "foscil", "foscili", "frac", "gain", "i", "int", "interp", "k", "k35hpf",
    "k35lpf", "lfo", "limit", "line", "linen", "linenr", "linseg", "linsegb",
    "linsegr", "log", "log10", "log2", "lowpass2", "lpf18", "madsr", "max",
    "metro", "min", "mirror", "moogladder", "moogladder2", "moogvcf",
    "moogvcf2", "mxadsr", "ntrpol", "octave", "octcps", "oscil", "oscil3",
    "oscili", "pan2", "phasor", "port", "portk", "poscil", "poscil3", "pow",
    "release", "reson", "resonk", "resonr", "resonz", "rezzy", "rms", "round",
    "samphold", "semitone", "sin", "sinh", "sininv", "sqrt", "statevar",
    "table", "table3", "tablei", "tan", "taninv", "taninv2", "tanh",
    "timeinstk", "timeinsts", "tone", "tonek", "upsamp", "vco2", "vdelay",
    "vdelay3", "wrap", "xadsr", "zdf_2pole", "zdf_ladder", "zdfladder"};
/* Opcodes that are local but for adding to the output. */
static const char *const output_opcodes[] = {
    "out", "outall", "outc", "outch", "outh", "outo", "outq", "outs", "outs1",
    "outs2", "outx"};

/* Others that the compiler knows by name. */
static const char *const other_opcodes[] = {
    "init", "setksmps", "xin", "xout", "##array_get", "##array_set", "vaget",
    "vaset"};

static int compare_builtins(const void *first, const void *second) {
  const JIT_BUILTIN *a = first, *b = second;
  uintptr_t x = (uintptr_t)a->perf, y = (uintptr_t)b->perf;
  if (x == y) {
    x = (uintptr_t)a->init;
    y = (uintptr_t)b->init;
  }
  return (x > y) - (x < y);
}

/* Add the opcodes with these names to state->builtins, if there is one, and
   in any case to its count. */
static void add_builtins(CSOUND *csound, JIT_STATE *state,
                         const char *const *names, size_t count) {
  for (size_t i = 0; i < count; i++)
    for (const CONS_CELL *cell = cs_hash_table_get(csound, csound->opcodes,
                                                   (char *)names[i]);
         cell != NULL; cell = cell->next, state->builtinCount++) {
      const OENTRY *entry = cell->value;
      if (state->builtins != NULL)
        state->builtins[state->builtinCount] =
            (JIT_BUILTIN){entry->init, entry->perf};
    }
}

void jit_create(CSOUND *csound) {
  /* what the engine puts in place of a registered opcode */
  const JIT_BUILTIN unregistered[] = {
      {ochn, out_single},
      {audio_mul_add_entry.init, audio_mul_add_entry.perf}};
  const size_t others = sizeof(unregistered) / sizeof(unregistered[0]);
  csoundCreateGlobalVariable(csound, "__jit", sizeof(JIT_STATE));
  JIT_STATE *state = csoundQueryGlobalVariable(csound, "__jit");
  if (state == NULL)
    return;
  csoundSpinLockInit(&state->lock);
  for (int32_t pass = 0; pass < 2; pass++) { /* count, then fill */
    if (pass > 0)
      state->builtins = csound->Calloc(
          csound, (state->builtinCount + others) * sizeof(JIT_BUILTIN));
    state->builtinCount = 0;
    add_builtins(csound, state, local_opcodes,
                 sizeof(local_opcodes) / sizeof(local_opcodes[0]));
    add_builtins(csound, state, output_opcodes,
                 sizeof(output_opcodes) / sizeof(output_opcodes[0]));
    add_builtins(csound, state, other_opcodes,
                 sizeof(other_opcodes) / sizeof(other_opcodes[0]));
  }
  memcpy(state->builtins + state->builtinCount, unregistered,
         sizeof(unregistered));
  state->builtinCount += others;
  qsort(state->builtins, state->builtinCount, sizeof(JIT_BUILTIN),
        compare_builtins);
}

int32_t jit_is_builtin(CSOUND *csound, const OENTRY *entry) {
  const JIT_STATE *state = csoundQueryGlobalVariable(csound, "__jit");
  const JIT_BUILTIN key = {entry->init, entry_perf(entry)};
  return state != NULL && state->builtins != NULL &&
         bsearch(&key, state->builtins, state->builtinCount,
                 sizeof(JIT_BUILTIN), compare_builtins) != NULL;
}

/* What an opcode is to the notes around its own. */
typedef enum {
  NOTHING,  /* it has no perf function */
  LOCAL,
  LOCAL_UDO, /* if the UDO it is bound to is local */
  OUTPUT,
  OTHER
} REACH;

static int32_t is_named(const char *name, const char *const *names,
                        size_t count) {
  size_t length = strcspn(name, ".");
  for (size_t i = 0; i < count; i++)
    if (!strncmp(names[i], name, length) && names[i][length] == '\0')
      return 1;
  return 0;
}

JIR_OP jit_sample_access(CSOUND *csound, const TEXT *op) {
  static const char *const getters[] = {"##array_get", "vaget"};
  static const char *const setters[] = {"##array_set", "vaset"};
  const char *name = op->oentry->opname;
  const int32_t old = !strncmp(name, "va", 2); /* which have the audio last */
  const int32_t get = is_named(name, getters, 2);
  if (!get && !is_named(name, setters, 2))
    return JIR_CALL;
  const int32_t inputs = get ? 2 : 3;
  if (op->inArgCount != inputs || op->outArgCount != get)
    return JIR_CALL;
  const ARG *audio = op->inArgs;
  for (int32_t i = 1; old && i < inputs; i++)
    audio = audio->next;
  /* the array opcodes have the same names */
  return (audio->type == ARG_LOCAL || audio->type == ARG_GLOBAL) &&
                 audio->structPath == NULL && audio->argPtr != NULL &&
                 ((const CS_VARIABLE *)audio->argPtr)->varType ==
                     &CS_VAR_TYPE_A &&
                 jit_is_builtin(csound, op->oentry)
             ? get ? JIR_SAMPLE_GET : JIR_SAMPLE_SET
             : JIR_CALL;
}

static const OPCODINFO *udo_of(const TEXT *op) {
  return op->oentry->useropinfo;
}

static int32_t names_global(const ARG *arg) {
  for (; arg != NULL; arg = arg->next)
    if (arg->type == ARG_GLOBAL)
      return 1;
  return 0;
}

/* Whether a call of this UDO gets its caller's own arguments to write to. */
static int32_t takes_references(const OPCODINFO *udo) {
  return udo != NULL && udo->newStyle;
}

static REACH reach_of(CSOUND *csound, const TEXT *op) {
  const OENTRY *entry = op->oentry;
  /* Csound's own list of what is shared, but for tables that are read. */
  const int32_t shared = ZR | ZW | TW | _CR | _CW | SK | WR | WI | UNDEFINED |
                         IR | IW | OBJW | VIEWW;
  if (udo_of(op) != NULL)
    return LOCAL_UDO;
  const SUBR perf = entry_perf(entry);
  if (perf == NULL)
    return NOTHING;
  if (perf == (SUBR)kgoto || perf == (SUBR)kcgoto || perf == (SUBR)kngoto)
    return LOCAL;
  if (!jit_is_builtin(csound, entry))
    return OTHER;
  if ((entry->flags & shared) == 0 &&
      is_named(entry->opname, local_opcodes,
               sizeof(local_opcodes) / sizeof(local_opcodes[0])))
    return LOCAL;
  JIR_OP sample = jit_sample_access(csound, op);
  if (sample == JIR_SAMPLE_GET ||
      (sample == JIR_SAMPLE_SET && !names_global(op->inArgs)))
    return LOCAL;
  return is_named(entry->opname, output_opcodes,
                  sizeof(output_opcodes) / sizeof(output_opcodes[0]))
             ? OUTPUT : OTHER;
}

static int32_t writes_global(const TEXT *op) {
  return names_global(op->outArgs) ||
         (takes_references(udo_of(op)) && names_global(op->inArgs));
}

static int32_t names_variable(const ARG *arg, const void *variable) {
  for (; arg != NULL; arg = arg->next)
    if (arg->type == ARG_GLOBAL && arg->argPtr == variable)
      return 1;
  return 0;
}

static int32_t is_label(const TEXT *op) {
  return !strcmp(op->oentry->opname, "$label");
}

/* An opcode in a body. */
typedef struct {
  const TEXT *op;
  int32_t offset;  /* from lclbas, in bytes */
  int32_t spanned; /* how many branches lead across it */
  REACH reach;
} PLACED_OP;

/* The body as an array that the caller frees, or NULL. */
static PLACED_OP *place_ops(CSOUND *csound, const INSTRTXT *instr,
                            int32_t *count) {
  const CS_VAR_POOL *pool = instr->varPool;
  const JIT_TEMPLATE *jit = jit_of(instr);
  int32_t offset = pool->poolSize +
      pool->varCount * CS_FLOAT_ALIGN(CS_VAR_TYPE_OFFSET);
  int32_t n = 0;
  for (const OPTXT *op = instr->nxtop; op != NULL; op = op->nxtop, n++)
    if (op->t.oentry == NULL || op->t.oentry->opname == NULL)
      return NULL;
  PLACED_OP *ops = csound->Calloc(csound, ((size_t)n + 1) * sizeof(PLACED_OP));
  n = 0;
  for (const OPTXT *op = instr->nxtop; op != NULL && !jit_ir_is_end(&op->t);
       op = op->nxtop) {
    ops[n].op = &op->t;
    ops[n].offset = offset;
    /* without a pass of its own, the code has nothing to do for it */
    ops[n].reach = is_label(&op->t) || (jit != NULL && !jit->performs[n])
                       ? NOTHING : reach_of(csound, &op->t);
    n++;
    offset += (int32_t)op->t.oentry->dsblksiz;
  }
  *count = n;
  return ops;
}

static void mark_branches(PLACED_OP *ops, int32_t count) {
  for (int32_t i = 0; i < count; i++) {
    for (const ARG *arg = ops[i].op->inArgs; arg != NULL; arg = arg->next) {
      int32_t to = 0;
      if (arg->type != ARG_LABEL)
        continue;
      while (to < count && !(is_label(ops[to].op) &&
                             !strcmp(ops[to].op->opcod, arg->argPtr)))
        to++;
      for (int32_t j = to < i ? to : i; j < (to < i ? i : to); j++)
        ops[j].spanned++;
    }
  }
}

/* Whether calls of a UDO copy a global in or out. xin and xout have no perf
   function, since the call does that for them. */
static int32_t passes_global(const PLACED_OP *ops, int32_t count) {
  for (int32_t i = 0; i < count; i++)
    if ((!strcmp(ops[i].op->oentry->opname, "xin") &&
         names_global(ops[i].op->outArgs)) ||
        (!strcmp(ops[i].op->oentry->opname, "xout") &&
         names_global(ops[i].op->inArgs)))
      return 1;
  return 0;
}

/* The code of a UDO for several voices, or NULL. */
static const JIT_CODE *voices_code(const JIT_TEMPLATE *jit) {
  const JIT_CODE *code = &jit->shapes[JIT_SAMPLE_LOOP];
  if (code->voices[0] == NULL)
    code = code->inlined;
  return code != NULL && code->voices[0] != NULL ? code : NULL;
}

/* Running notes together costs time once a block, and saves some with each
   arithmetic op in each sample. This is how many of these a block needs to gain
   anything, as measured. Vector code gains less on x86-64, which has half as many
   registers. */
#if defined(__aarch64__) || defined(_M_ARM64)
enum { LEAST_WORK = 48 };
#else
enum { LEAST_WORK = 200 };
#endif

static int32_t is_worthwhile(CSOUND *csound, const JIT_CODE *code) {
  const JIT_STATE *state = csoundQueryGlobalVariable(csound, "__jit");
  return state->alwaysTogether ||
         (csound->ksmps > 1 &&
          (uint64_t)code->work * csound->ksmps >= LEAST_WORK);
}

/* Whether the call can be bound to code for several voices. */
static int32_t can_join(CSOUND *csound, const PLACED_OP *op) {
  if (op->reach != LOCAL_UDO || op->spanned > 0)
    return 0;
  const INSTRTXT *body = udo_of(op->op)->ip;
  const JIT_TEMPLATE *jit = body != NULL ? jit_of(body) : NULL;
  const JIT_CODE *code = jit != NULL && jit->local ? voices_code(jit) : NULL;
  return code != NULL && is_worthwhile(csound, code);
}

/* The number of opcodes up to and with the last call that notes can run
   together, or 0. */
static int32_t shared_part(CSOUND *csound, const PLACED_OP *ops,
                           int32_t count) {
  int32_t last = 0;
  for (int32_t i = 0; i < count; i++) {
    if (ops[i].reach == OUTPUT ||
        (ops[i].reach != NOTHING && writes_global(ops[i].op)))
      break;
    if (can_join(csound, &ops[i]))
      last = i + 1;
  }
  /* What one note writes in the rest, the next has already read. */
  for (int32_t i = last; i < count && last > 0; i++) {
    const ARG *lists[2] = {ops[i].op->outArgs, ops[i].op->inArgs};
    if (ops[i].reach == NOTHING || !writes_global(ops[i].op))
      continue;
    for (int32_t j = 0; j < 2; j++)
      for (const ARG *arg = lists[j]; arg != NULL; arg = arg->next)
        for (int32_t k = 0; arg->type == ARG_GLOBAL && k < last; k++)
          if (ops[k].reach != NOTHING &&
              names_variable(ops[k].op->inArgs, arg->argPtr))
            return 0;
  }
  return last;
}

/* Compile the opcodes from up to but not including to. Returns 0 if they need
   the interpreter, and leaves the code empty if they do nothing. */
static int32_t compile_part(CSOUND *csound, JIT_TEMPLATE *jit,
                            const PLACED_OP *ops, int32_t from, int32_t to,
                            JIT_CODE *result, JIT_BYTES *all) {
  int32_t runs = 0, done;
  JIT_BYTES code;
  JIR ir;
  for (int32_t i = from; i < to; i++)
    runs |= ops[i].reach != NOTHING;
  if (!runs)
    return 1;
  done = jit_ir_build_part(csound, &ir, jit->instr, JIT_ANY_BLOCK, from, to) &&
         jit_emit(csound, &ir, &code);
  if (done) {
    /* the place, counted from 1, until it is mapped */
    result->fn = (JIT_FN)jit_gather(csound, all, &code);
    result->calls = ir.calls;
    result->arrays = ir.arrays;
    result->bindings = ir.bindings;
    result->bindingCount = ir.bindingCount;
    ir.bindings = NULL;
  }
  jit_ir_free(csound, &ir);
  return done;
}

void jit_voices_plan(CSOUND *csound, JIT_TEMPLATE *jit) {
  int32_t count = 0, local = 1, last, from = 0, step = 0, joins = 0;
  int32_t known = jit->shapes[JIT_ANY_BLOCK].fn != NULL;
  JIT_BYTES all = {0};
  PLACED_OP *ops = place_ops(csound, jit->instr, &count);
  if (ops == NULL)
    return;
  jit->localCallCount = 0;
  for (int32_t i = 0; i < count; i++) {
    if (ops[i].reach == OTHER) {
      if (known && (csoundGetDebug(csound) & DEBUG_OPTIMIZER))
        csound->Message(csound, "JIT notes cannot run together: "
                        "%s can reach outside its note\n",
                        ops[i].op->oentry->opname);
      known = 0;
    }
    if (ops[i].reach != NOTHING &&
        (ops[i].reach != LOCAL || names_global(ops[i].op->inArgs) ||
         names_global(ops[i].op->outArgs)))
      local = 0; /* a UDO in another is not looked into */
  }
  if (jit->instr->opcode_info != NULL) {
    /* What has code for several voices is local whatever its opcodes. But that
       code only copies to and from the caller what isn't a global. */
    const JIT_CODE *code = voices_code(jit);
    jit->local = passes_global(ops, count) ? 0
                 : local || code == &jit->shapes[JIT_SAMPLE_LOOP] ? 1
                 : code != NULL ? JIT_LOCAL_INLINED : 0;
    csound->Free(csound, ops);
    return;
  }
  mark_branches(ops, count);
  last = known ? shared_part(csound, ops, count) : 0;
  for (int32_t i = 0; i < count; i++) {
    joins += i < last && can_join(csound, &ops[i]);
    jit->localCallCount += ops[i].reach == LOCAL_UDO;
  }
  if (last > 0) {
    jit->steps =
        csound->Calloc(csound, ((size_t)joins + 1) * sizeof(JIT_STEP));
    jit->localCalls = csound->Calloc(
        csound, (size_t)jit->localCallCount * sizeof(int32_t));
    jit->localCallCount = 0;
    for (int32_t i = 0; i < count; i++)
      if (ops[i].reach == LOCAL_UDO)
        jit->localCalls[jit->localCallCount++] = ops[i].offset;
    int32_t done = 1;
    for (int32_t i = 0; done && i < last; i++) {
      if (!can_join(csound, &ops[i]))
        continue;
      done = compile_part(csound, jit, ops, from, i,
                          &jit->steps[step].code, &all);
      jit->steps[step++].call = ops[i].offset;
      from = i + 1;
    }
    done = done && compile_part(csound, jit, ops, from, count,
                                &jit->steps[step].code, &all);
    jit->steps[step++].call = -1;
    jit->stepCount = step;
    if (done && all.size > 0)
      jit->stepMemory =
          jit_code_alloc(csound, &all, &jit->stepMemorySize);
    if (!done || (all.size > 0 && jit->stepMemory == NULL))
      jit_voices_free(csound, jit);
    for (int32_t i = 0; i < jit->stepCount; i++)
      if (jit->steps[i].code.fn != NULL)
        jit->steps[i].code.fn = (JIT_FN)(
            (uint8_t *)jit->stepMemory +
            ((uintptr_t)jit->steps[i].code.fn - 1));
    if (jit->stepCount > 0 && (csoundGetDebug(csound) & DEBUG_OPTIMIZER))
      csound->Message(csound, "JIT notes run %d of %d opcodes, "
                      "with %d calls, together\n", (int)last, (int)count,
                      (int)joins);
  }
  csound->Free(csound, all.bytes);
  csound->Free(csound, all.functions);
  csound->Free(csound, ops);
}

void jit_voices_explain(CSOUND *csound, const INSTRTXT *instr,
                        JIT_COUNTS *counts) {
  const size_t size = sizeof(counts->why);
  const JIT_TEMPLATE *jit = jit_of(instr);
  char outside[384] = "", text[512];
  int32_t count = 0, calls = 0;
  PLACED_OP *ops = place_ops(csound, instr, &count);
  counts->why[0] = '\0';
  if (ops == NULL)
    return;
  mark_branches(ops, count);
  for (int32_t i = 0; i < count; i++) {
    const char *name = ops[i].op->oentry->opname;
    if (ops[i].reach == OTHER)
      jit_list_add(outside, sizeof(outside), name);
    if (ops[i].reach != LOCAL_UDO)
      continue;
    calls++;
    if (ops[i].spanned > 0) {
      snprintf(text, sizeof(text), "%s is in a branch", name);
      jit_list_add(counts->why, size, text);
    }
    if (!can_join(csound, &ops[i]) && ops[i].spanned == 0) {
      const INSTRTXT *udo = udo_of(ops[i].op)->ip;
      const JIT_COUNTS *body = jit_counts_find(csound, udo);
      const char *why = "no code";
      const JIT_TEMPLATE *called = udo != NULL ? jit_of(udo) : NULL;
      if (called != NULL && !called->local && voices_code(called) != NULL)
        why = "its xin or xout has a global";
      else if (called != NULL && voices_code(called) != NULL)
        why = "too little work in each block";
      else if (body != NULL && body->code[0] != '\0')
        why = body->code;
      snprintf(text, sizeof(text), "%s cannot be shared (%s)", name, why);
      jit_list_add(counts->why, size, text);
    }
  }
  if (calls == 0) {
    jit_list_add(counts->why, size, "it calls no UDO");
  } else if (outside[0] != '\0') {
    snprintf(text, sizeof(text), "these can reach outside the note: %s",
             outside);
    jit_list_add(counts->why, size, text);
  }
  if (jit == NULL || jit->shapes[JIT_ANY_BLOCK].fn == NULL) {
    snprintf(text, sizeof(text), "it has no code for whole blocks%s%s",
             counts->code[0] != '\0' ? ": " : "", counts->code);
    jit_list_add(counts->why, size, text);
  } else if (jit->stepCount == 0 && counts->why[0] == '\0') {
    jit_list_add(counts->why, size,
                 "its calls come after output or a global that it writes");
  }
  csound->Free(csound, ops);
}

void jit_voices_free(CSOUND *csound, JIT_TEMPLATE *jit) {
  for (int32_t i = 0; i < jit->stepCount; i++)
    csound->Free(csound, jit->steps[i].code.bindings);
  if (jit->stepMemory != NULL)
    jit_code_free(jit->stepMemory, jit->stepMemorySize);
  csound->Free(csound, jit->steps);
  csound->Free(csound, jit->localCalls);
  jit->steps = NULL;
  jit->localCalls = NULL;
  jit->stepMemory = NULL;
  jit->stepCount = jit->localCallCount = 0;
}

static UOPCODE *call_at(const INSDS *ip, int32_t offset) {
  return (UOPCODE *)((char *)ip->lclbas + offset);
}

/* Whether this note can run in steps now. */
static int32_t runs_in_steps(CSOUND *csound, const INSDS *ip) {
  const JIT_TEMPLATE *jit = jit_of_instance(ip);
  if (jit == NULL || jit->stepCount == 0 ||
      ATOMIC_GET(ip->init_done) != 1 || !ATOMIC_GET8(ip->actflg) ||
      ip->nxtp == NULL || ip->ksmps != csound->ksmps || ip->ksmps == 1 ||
      jit->poolSize != ip->instr->varPool->poolSize)
    return 0;
  /* The UDOs may have been defined anew since the steps were made. */
  for (int32_t i = 0; i < jit->localCallCount; i++) {
    UOPCODE *call = call_at(ip, jit->localCalls[i]);
    const JIT_TEMPLATE *body =
        call->ip != NULL ? jit_of_instance(call->ip) : NULL;
    if (body == NULL || !body->local)
      return 0;
    /* One that can write its inputs after all: see writes_global. */
    if (takes_references(call->ip->instr->opcode_info) &&
        !takes_references(udo_of(&call->h.optext->t)))
      return 0;
    if (body->local == JIT_LOCAL_INLINED) {
      JIT_FRAME frame;
      const JIT_CODE *code = call->jit;
      jit_frame_init(&frame, csound, call, call->ip);
      if (code == NULL || !ATOMIC_GET(call->ip->init_done) ||
          jit_inlined(code, &frame) == code)
        return 0;
    }
  }
  return 1;
}

int32_t jit_voices_why_alone(CSOUND *csound, const INSDS *ip) {
  const JIT_TEMPLATE *jit = jit_of_instance(ip);
  if (jit == NULL || jit->stepCount == 0)
    return JIT_ALONE_ALWAYS;
  if (ip->ksmps != csound->ksmps || ip->ksmps == 1)
    return JIT_ALONE_KSMPS;
  return runs_in_steps(csound, ip) ? JIT_ALONE_SINGLE : JIT_ALONE_REDEFINED;
}

int32_t jit_voices_find(CSOUND *csound, INSDS *ip, INSDS **voices) {
  int32_t count = 0;
  const JIT_TEMPLATE *jit = jit_of_instance(ip);
  if (jit == NULL || jit->stepCount == 0 || csound->csdebug_data != NULL)
    return 0;
  for (; count < JIT_MAX_VOICES && ip != NULL && jit_of_instance(ip) == jit;
       ip = LOAD_LINK(ip->nxtact)) {
    /* No other thread starts the note again from here on. */
    if (!note_group_render_begin(csound, count, ip))
      break;
    voices[count] = ip;
    if (!runs_in_steps(csound, ip)) {
      /* only its own place, which is the last */
      if (csound->renderedNotes != NULL)
        rendered_slot_set(rendered_group(csound) + count, NULL);
      break;
    }
    count++;
  }
  return count;
}

void jit_voices_run(CSOUND *csound, INSDS **voices, int32_t count,
                    OPCODE_EXECUTION *execution) {
  const JIT_TEMPLATE *jit = jit_of_instance(voices[0]);
  INSDS *running[JIT_MAX_VOICES]; /* the notes still in step */
  OPDS *next[JIT_MAX_VOICES] = {NULL}; /* where the interpreter goes on */
  int32_t errors[JIT_MAX_VOICES];
  UOPCODE *calls[JIT_MAX_VOICES];
  int32_t at[JIT_MAX_VOICES], left = count, step;
  if (jit->counts != NULL)
    jit->counts->together += (uint64_t)count;
  for (int32_t i = 0; i < count; i++) {
    running[i] = voices[i];
    at[i] = i;
  }
  for (step = 0; jit->steps[step].call >= 0; step++) {
    const JIT_STEP *now = &jit->steps[step];
    int32_t kept = 0;
    for (int32_t i = 0; i < left; i++) {
      INSDS *ip = running[i];
      int32_t error = OK, v = at[i];
      execution->instrument = ip;
      if (now->code.fn != NULL)
        error = jit_run(csound, &now->code, NULL, ip, &next[v]);
      if (error != OK || next[v] != NULL || !ATOMIC_GET8(ip->actflg))
        continue;
      calls[kept] = call_at(ip, now->call);
      ip->pds = &calls[kept]->h;
      at[kept] = v;
      running[kept++] = ip;
    }
    left = kept;
    useropcd_run_voices(csound, calls, left, errors, execution);
    kept = 0;
    for (int32_t i = 0; i < left; i++) {
      INSDS *ip = running[i];
      if (errors[i] != OK || !ATOMIC_GET8(ip->actflg))
        continue;
      if (ip->pds != &calls[i]->h) {
        next[at[i]] = ip->pds != NULL ? ip->pds->nxtp : NULL;
        continue;
      }
      at[kept] = at[i];
      running[kept++] = ip;
    }
    left = kept;
  }
  for (int32_t v = 0, i = 0; v < count; v++) {
    INSDS *ip = voices[v];
    int32_t error = OK;
    execution->instrument = ip;
    if (i < left && at[i] == v) {
      i++;
      if (jit->steps[step].code.fn != NULL && ATOMIC_GET8(ip->actflg))
        error = jit_run(csound, &jit->steps[step].code, NULL, ip,
                        &next[v]);
    }
    while (error == OK && next[v] != NULL && ATOMIC_GET8(ip->actflg)) {
      ip->pds = next[v];
      error = (*next[v]->perf)(csound, next[v]);
      next[v] = ip->pds != NULL ? ip->pds->nxtp : NULL;
    }
  }
}

#endif
