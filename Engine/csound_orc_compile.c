/*
  csound_orc_compile.c:
  (originally based on otran.c)

  Copyright (C) 1991, 1997, 2003, 2006, 2012, 2024
  Barry Vercoe, John ffitch, Steven Yi, Victor Lazzarini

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

#include "csoundCore.h"
#include "engine_clock.h"
#include "csound_data_structures_internal.h"
#include "csound_orc.h"
#include "parse_param.h"
#include <ctype.h>
#include <inttypes.h>
#include <math.h>
#include <string.h>
#include "oload.h"
#include "pstream.h"
#include "csound_orc_semantics.h"
#include "csound_orc_structs.h"
#include "csound_standard_types.h"
#include "csound_orc_compile.h"
#include "namedins.h"
#include "udo.h"
#ifdef USE_JIT
#include "jit.h"
#endif
#include "aops.h"
#include "entry.h"
#include "interlocks.h"
#include "opcode.h"

#include "csound_orc_expressions.h"

extern const char *SYNTHESIZED_ARG;
static const char *INSTR_NAME_FIRST = "::^inm_first^::";
static ARG *create_arg(CSOUND *csound, INSTRTXT *ip, char *s,
                       ENGINE_STATE *engineState);
static void set_arg(CSOUND *csound, INSTRTXT *ip, ARG *arg, char *s,
                    ENGINE_STATE *engineState);
static int32_t set_local_arg(CSOUND *csound, INSTRTXT *ip, ARG *arg,
                             char *name);
static void instr_prep(CSOUND *, INSTRTXT *, ENGINE_STATE *engineState);
static void prepare_templates(CSOUND *csound, ENGINE_STATE *engineState);
static void finish_templates(CSOUND *csound, ENGINE_STATE *engineState,
                             ENGINE_STATE *live);
static void discard_prepared(CSOUND *csound, ENGINE_STATE *engineState);
#ifdef USE_JIT
static void prepare_code(CSOUND *csound, ENGINE_STATE *engineState);
static void adopt_code(CSOUND *csound, ENGINE_STATE *engineState);
static CS_VARIABLE *setup_arg_for_var_name(CSOUND *csound, ARG *arg,
                                           CS_VAR_POOL *varPool, char *varName);
#endif
static void build_const_pool(CSOUND *, INSTRTXT *, char *, int32_t inarg,
                             ENGINE_STATE *engineState);
static void close_instrument(CSOUND *csound, ENGINE_STATE *engineState, INSTRTXT *ip);
static void debug_print(CSOUND *csound);
static int32_t named_instr_alloc(CSOUND *csound, char *s, INSTRTXT *ip, int32 insno,
                                 ENGINE_STATE *engineState, int32_t merge);

cs_float initialise_io(CSOUND *csound);
int32_t merge_state_enqueue(CSOUND *csound, ENGINE_STATE *e, TYPE_TABLE *t);
OENTRY* find_opcode(CSOUND*, char*);

static int32_t udo_entry_is_init_control(CSOUND *csound,
                                         const ENGINE_STATE *engineState,
                                         const INSTRTXT *ip,
                                         const TEXT *text) {
  const CS_VARIABLE *variable;
  const char *name;

  if (ip == NULL || text == NULL || text->oentry == NULL) {
    return 0;
  }
  if (strcmp(text->oentry->opname, "goto") == 0 ||
      strcmp(text->oentry->opname, "cggoto.0") == 0) {
    /* Generated switch control does not itself require a performance pass.
       Any opcode reached by the branch is inspected independently below. */
    return 1;
  }
  if (strcmp(text->oentry->opname, "cngoto") != 0 ||
      text->inlist == NULL || text->inlist->count < 1) {
    return 0;
  }
  name = text->inlist->arg[0];
  variable = csoundFindVariableWithName(csound, ip->varPool, name);
  /* true, false and a global are not in the UDO's own pool */
  if (variable == NULL) {
    variable = csoundFindVariableWithName(csound, engineState->varPool, name);
  }
  if (variable == NULL) {
    variable = csoundFindVariableWithName(csound, csound->engineState.varPool,
                                          name);
  }
  return variable != NULL && variable->varType == &CS_VAR_TYPE_b;
}

static int32_t variable_has_perf_type(const CS_VARIABLE *variable) {
  const CS_TYPE *type = variable->varType;
  const CS_TYPE *subtype = variable->subType;
  return type == &CS_VAR_TYPE_A || type == &CS_VAR_TYPE_K ||
         type == &CS_VAR_TYPE_B || type == &CS_VAR_TYPE_W ||
         type == &CS_VAR_TYPE_F || subtype == &CS_VAR_TYPE_A ||
         subtype == &CS_VAR_TYPE_K || subtype == &CS_VAR_TYPE_B ||
         subtype == &CS_VAR_TYPE_W || subtype == &CS_VAR_TYPE_F;
}

/* What the compiler puts where a boolean meets a number has a performance pass
   for a UDO that runs at performance. It is no reason for one to. */
static int32_t udo_entry_is_boolean_conversion(const OENTRY *entry) {
  return !strncmp(entry->opname, "##b2", 4) ||
         !strncmp(entry->opname, "##k2", 4);
}

static int32_t udo_pool_has_perf_types(const CS_VAR_POOL *pool) {
  const CS_VARIABLE *variable = pool != NULL ? pool->head : NULL;

  while (variable != NULL) {
    if (variable_has_perf_type(variable)) {
      return 1;
    }
    variable = variable->next;
  }
  return 0;
}

static OPCODINFO *udo_called_definition(const OENTRY *entry) {
  if (entry == NULL || entry->init != (SUBR)useropcdset ||
      entry->useropinfo == NULL) {
    return NULL;
  }
  return (OPCODINFO *)entry->useropinfo;
}

/* A UDO call is classified after every definition in this compilation has
   been built. Ignoring calls here lets mutually recursive, init-only UDOs
   reach the same fixed point as direct recursion. */
static int32_t udo_has_intrinsic_perf(CSOUND *csound,
                                      const ENGINE_STATE *engineState,
                                      INSTRTXT *ip, OPCODINFO *opinfo) {
  OPTXT *optxt = (OPTXT *) ip;
  if (opinfo != NULL &&
      (udo_pool_has_perf_types(LOAD_LINK(opinfo->in_arg_pool)) ||
       udo_pool_has_perf_types(LOAD_LINK(opinfo->out_arg_pool)))) {
    return 1;
  }
  while ((optxt = optxt->nxtop) != NULL) {
    TEXT *ttp = &optxt->t;
    if (ttp->oentry == NULL) continue;
    if (strcmp(ttp->oentry->opname, "$label") == 0) continue;
    if (strcmp(ttp->oentry->opname, "endop") == 0) break;
    if (udo_called_definition(ttp->oentry) != NULL) {
      continue;
    }
    if (udo_entry_is_init_control(csound, engineState, ip, ttp) ||
        udo_entry_is_boolean_conversion(ttp->oentry)) {
      continue;
    }
    if (entry_perf(ttp->oentry) != NULL) {
      return 1;
    }
  }
  return 0;
}

typedef struct {
  OENTRY *entry;
  SUBR perf;
  size_t callers; /* First reverse edge, one-based. Zero ends the list. */
} UDO_RATE;

/* The rates of the UDOs that a compilation defines, sorted by entry. An entry
   can be in service already, in running notes too, so what a compilation finds
   out stays here until it takes effect in publish_udos(). */
typedef struct udo_rates {
  UDO_RATE *nodes;
  size_t count;
  CONS_CELL *requiresPerf; /* UDO calls fed by performance-only array reads */
} UDO_RATES;

typedef struct {
  size_t caller;
  size_t next;
} UDO_RATE_EDGE;

static int compare_udo_rates(const void *left, const void *right) {
  uintptr_t a = (uintptr_t)((const UDO_RATE *)left)->entry;
  uintptr_t b = (uintptr_t)((const UDO_RATE *)right)->entry;
  return (a > b) - (a < b);
}

static UDO_RATE *find_udo_rate(const UDO_RATES *rates, OENTRY *entry) {
  UDO_RATE key = {entry, NULL, 0};
  if (rates->count == 0) return NULL;
  return bsearch(&key, rates->nodes, rates->count, sizeof(key),
                 compare_udo_rates);
}

/* Whether a new note's call of the entry performs. An older entry of a UDO
   keeps its performance pass for held notes, also once the body in service,
   which the call runs, is init-only. */
static int32_t called_entry_performs(const OENTRY *entry) {
  const OPCODINFO *udo = udo_called_definition(entry);
  const OPCODINFO *latest = udo != NULL ? LOAD_LINK(udo->latest) : NULL;
  if (latest != NULL && latest != udo && latest->oentry != NULL)
    entry = latest->oentry;
  return entry_perf(entry) != NULL;
}

/* A merge may change the shared callback. Never copy the whole entry to
   substitute the rate of a definition private to this compilation. */
int32_t entry_performs(const UDO_RATES *rates, const OENTRY *entry) {
  OPCODINFO *udo = rates != NULL ? udo_called_definition(entry) : NULL;
  UDO_RATE *rate = udo != NULL ? find_udo_rate(rates, udo->oentry) : NULL;
  return rate != NULL ? rate->perf != NULL : called_entry_performs(entry);
}

static int32_t udo_calls_perf_definition(const UDO_RATES *rates,
                                         INSTRTXT *body) {
  OPTXT *optxt = (OPTXT *)body;

  while ((optxt = optxt->nxtop) != NULL) {
    OPCODINFO *called = udo_called_definition(optxt->t.oentry);
    if (called == NULL || called == body->opcode_info ||
        called->oentry == NULL) {
      continue;
    }
    if (entry_performs(rates, called->oentry)) {
      return 1;
    }
  }
  return 0;
}

static void collect_udo_rates(CSOUND *csound, ENGINE_STATE *engineState,
                              UDO_RATES *rates) {
  INSTRTXT *instrument;
  size_t count = 0, used = 0;

  for (instrument = engineState->instxtanchor.nxtinstxt;
       instrument != NULL; instrument = instrument->nxtinstxt) {
    if (instrument->opcode_info != NULL) count++;
  }
  if (count == 0) return;
  rates->nodes = csound->Calloc(csound, count * sizeof(UDO_RATE));
  for (instrument = engineState->instxtanchor.nxtinstxt;
       instrument != NULL; instrument = instrument->nxtinstxt) {
    if (instrument->opcode_info != NULL)
      rates->nodes[used++].entry = instrument->opcode_info->oentry;
  }
  /* Use resolved definitions, never names. The entry holds the perf flag, so
     there is one node for each. A change then reaches every caller of it,
     including those compiled earlier. */
  qsort(rates->nodes, count, sizeof(UDO_RATE), compare_udo_rates);
  used = 0;
  for (size_t i = 0; i < count; i++) {
    if (used == 0 || rates->nodes[i].entry != rates->nodes[used-1].entry)
      rates->nodes[used++] = rates->nodes[i];
  }
  rates->count = used;
}

static void classify_udo_rates(CSOUND *csound, ENGINE_STATE *engineState,
                               UDO_RATES *rates) {
  INSTRTXT *instrument;

  if (rates->nodes == NULL) collect_udo_rates(csound, engineState, rates);
  if (rates->count == 0) return;
  /* Start from intrinsic work on every invocation. Getter specialization can
     remove that work between invocations. Init-only recursive groups must not
     inherit a performance callback from an earlier classification. */
  for (size_t i = 0; i < rates->count; i++) {
    rates->nodes[i].perf = NULL;
    rates->nodes[i].callers = 0;
  }
  /* Clear every flag before seeding. Definitions sharing an entry contribute
     together, so a later init-only body cannot erase earlier intrinsic work. */
  for (instrument = engineState->instxtanchor.nxtinstxt;
       instrument != NULL; instrument = instrument->nxtinstxt) {
    OPCODINFO *opinfo = instrument->opcode_info;
    if (opinfo != NULL &&
        udo_has_intrinsic_perf(csound, engineState, instrument, opinfo))
      find_udo_rate(rates, opinfo->oentry)->perf = (SUBR)useropcd;
  }
  /* One scan often settles small or callee-first graphs. Avoid allocating a
     graph when no rate changes, or when every definition is already perf. */
  int32_t changed = 0;
  size_t unresolved = 0;
  for (instrument = engineState->instxtanchor.nxtinstxt;
       instrument != NULL; instrument = instrument->nxtinstxt) {
    if (instrument->opcode_info == NULL) continue;
    UDO_RATE *rate = find_udo_rate(rates, instrument->opcode_info->oentry);
    if (rate->perf != NULL) continue;
    if (udo_calls_perf_definition(rates, instrument)) {
      rate->perf = (SUBR)useropcd;
      changed = 1;
    } else {
      unresolved++;
    }
  }
  if (!changed || unresolved == 0) return;

  UDO_RATE *nodes = rates->nodes;
  size_t *queue = csound->Malloc(csound, rates->count * sizeof(*queue));
  size_t head = 0, tail = 0, edgeCount = 0, capacity = rates->count;
  UDO_RATE_EDGE *edges = csound->Malloc(csound, capacity * sizeof(*edges));
  for (size_t i = 0; i < rates->count; i++) {
    if (nodes[i].perf != NULL) queue[tail++] = i;
  }
  for (instrument = engineState->instxtanchor.nxtinstxt;
       instrument != NULL; instrument = instrument->nxtinstxt) {
    OPCODINFO *opinfo = instrument->opcode_info;
    if (opinfo == NULL) continue;
    UDO_RATE *caller = find_udo_rate(rates, opinfo->oentry);
    if (caller->perf != NULL) continue;
    size_t i = (size_t)(caller - nodes);
    OPTXT *op = (OPTXT *)instrument;
    while ((op = op->nxtop) != NULL) {
      OPCODINFO *called = udo_called_definition(op->t.oentry);
      if (called == NULL || called->oentry == NULL ||
          called->oentry == opinfo->oentry) continue;
      UDO_RATE *callee = find_udo_rate(rates, called->oentry);
      /* The initial scan already handled calls to earlier definitions. */
      if (callee == NULL) continue;
      if (edgeCount == capacity) {
        capacity *= 2;
        edges = csound->ReAlloc(csound, edges, capacity * sizeof(*edges));
      }
      /* Keep one edge per call, including repeats. This stays linear in the
         call count; the perf check below enqueues each caller only once. */
      edges[edgeCount].caller = i;
      edges[edgeCount].next = callee->callers;
      callee->callers = ++edgeCount;
    }
  }
  /* Each shared perf flag enters the queue once. Revisit only its callers, rather
     than rescanning every body for each link of a caller-first chain. */
  while (head < tail) {
    size_t edge = nodes[queue[head++]].callers;
    while (edge != 0) {
      UDO_RATE_EDGE *link = &edges[edge-1];
      if (nodes[link->caller].perf == NULL) {
        nodes[link->caller].perf = (SUBR)useropcd;
        queue[tail++] = link->caller;
      }
      edge = link->next;
    }
  }
  csound->Free(csound, edges);
  csound->Free(csound, queue);
}

static int32_t body_calls_perf_udo(const INSTRTXT *body) {
  for (const OPTXT *op = body->nxtop; op != NULL; op = op->nxtop) {
    if (udo_called_definition(op->t.oentry) != NULL &&
        called_entry_performs(op->t.oentry))
      return 1;
  }
  return 0;
}

/* A redefinition can give an init-only UDO a performance pass. The bodies in
   service that call it, directly or through others, need one then as well. */
static void raise_udo_callers(CSOUND *csound) {
  /* A chain may be declared in either order. Alternate directions so a
     callee-first chain need not wait one full scan per level. */
  OPCODINFO *start = csound->opcodeInfo;
  int32_t raised, forward = 0;
  do {
    raised = 0;
    for (OPCODINFO *info = start; info != NULL;
         info = forward ? info->newer : info->prv) {
      start = info;
      OPCODINFO *latest = info->latest; /* the body that calls of it run */
      if (latest->ip == NULL || entry_perf(info->oentry) != NULL)
        continue;
      if (latest == info ? body_calls_perf_udo(info->ip)
                         : entry_perf(latest->oentry) != NULL) {
        set_udo_perf(csound, info->oentry, (SUBR)useropcd);
        raised = 1;
      }
    }
    forward = !forward;
  } while (raised);
}

/* A getter can start performing when both its immediate consumer and the
   enclosing statement perform. Only UDO rates and other init getters can
   change after compilation. Keep their guards on the owning definition. */
typedef struct getter_use {
  TEXT *getter;
  OENTRY *perform;
  const OENTRY *consumer, *statement; /* UDO calls whose rate can change */
  const TEXT *nested;                /* next getter in a chain of reads */
} GETTER_USE;

/* The compiler follows only generated temporaries. A user variable can
   have separate init and performance assignments. */
typedef struct {
  TEXT *text;
  CONS_CELL *users;
  size_t visited;
} GETTER_EXPR;

static int32_t is_init_getter(const TEXT *text) {
  const char *name = text->oentry != NULL ? text->oentry->opname : NULL;
  return name != NULL && text->outlist != NULL && text->outlist->count == 1 &&
    (!strcmp(name, "##member_get_init") || !strcmp(name, "##array_get_init"));
}

static void record_getter_use(CSOUND *csound, COMPILED_INSTR *def,
                              size_t *capacity, GETTER_USE use,
                              GETTER_EXPR *expr, size_t visit) {
  /* Branches can meet again at the same statement. */
  if (expr->visited == visit) return;
  expr->visited = visit;
  if (expr->users != NULL) {
    for (CONS_CELL *user = expr->users; user != NULL; user = user->next)
      record_getter_use(csound, def, capacity, use, user->value, visit);
    return;
  }
  const TEXT *text = expr->text;
  if (udo_called_definition(text->oentry) != NULL) {
    if (text->oentry != use.consumer)
      use.statement = text->oentry;
  } else if (opcode_is_init_only_value_consumer(text->oentry, NULL))
    return;

  if (def->getterCount == *capacity) {
    *capacity = *capacity == 0 ? 4 : *capacity * 2;
    def->getterUses = csound->ReAlloc(csound, def->getterUses,
                                      *capacity * sizeof(GETTER_USE));
  }
  def->getterUses[def->getterCount++] = use;
}

static OENTRY *getter_performance_entry(CSOUND *csound, INSTRTXT *instrument,
                                        const TEXT *getter) {
  if (!strcmp(getter->oentry->opname, "##member_get_init"))
    return find_opcode(csound, "##member_get");

  const CS_VARIABLE *value = csoundFindVariableWithName(
      csound, instrument->varPool, getter->outlist->arg[0]);
  if (value != NULL && value->varType == &CS_VAR_TYPE_S)
    return find_opcode_exact(csound, "##array_get", "S", "S[]m");
  if (value != NULL && value->varType == &CS_VAR_TYPE_COMPLEX)
    return find_opcode_exact(csound, "##array_get", ":Complex;", ":Complex;[]m");
  return NULL;
}

/* Link each temporary to its consumers once, while the template is private.
   Keep only the phase checks needed at merge. */
static void prepare_getter_uses(CSOUND *csound, INSTRTXT *instrument) {
  COMPILED_INSTR *def = (COMPILED_INSTR *)instrument;
  size_t count = 0, inputs = 0, capacity = 0, visit = 0;
  OPTXT *first = instrument->nxtop;
  while (first != NULL && !is_init_getter(&first->t))
    first = first->nxtop;
  if (first == NULL) return;

  for (OPTXT *op = first; op != NULL; op = op->nxtop) {
    count++;
    if (op->t.inlist != NULL) inputs += op->t.inlist->count;
  }
  if (inputs == 0) return;
  GETTER_EXPR *expr = csound->Calloc(csound, count * sizeof(*expr));
  size_t n = 0;
  for (OPTXT *op = first; op != NULL; op = op->nxtop)
    expr[n++].text = &op->t;

  /* Both branches of a ternary write the same temporary. Walking backwards
     gives each writer exactly the uses that follow it, even for self-copies.
     The lists share tails, so allocate their cells together. */
  CS_HASH_TABLE *users = cs_hash_table_create(csound);
  CONS_CELL *links = csound->Malloc(csound, inputs * sizeof(*links));
  CONS_CELL *link = links;
  while (n > 0) {
    GETTER_EXPR *node = &expr[--n];
    TEXT *text = node->text;
    if (text->outlist != NULL && text->outlist->count > 0 &&
        text->outlist->arg[0][0] == '#')
      node->users = cs_hash_table_get(csound, users, text->outlist->arg[0]);
    for (int32_t i = 0; text->inlist != NULL && i < text->inlist->count; i++) {
      char *name = text->inlist->arg[i];
      if (name == NULL || name[0] != '#') continue;
      link->next = cs_hash_table_get(csound, users, name);
      if (link->next != NULL && link->next->value == node) continue;
      link->value = node;
      cs_hash_table_put(csound, users, name, link++);
    }
  }
  cs_hash_table_free(csound, users);

  for (size_t i = 0; i < count; i++) {
    TEXT *getter = expr[i].text;
    if (!is_init_getter(getter)) continue;
    OENTRY *perform = NULL;
    for (CONS_CELL *u = expr[i].users; u != NULL; u = u->next) {
      GETTER_EXPR *user = u->value;
      TEXT *text = user->text;
      GETTER_USE use = {0};
      if (udo_called_definition(text->oentry) != NULL)
        use.consumer = text->oentry;
      else if (is_init_getter(text))
        use.nested = text;
      else if (opcode_is_init_only_value_consumer(text->oentry, NULL))
        continue;
      if (perform == NULL) {
        perform = getter_performance_entry(csound, instrument, getter);
        if (perform == NULL) break;
      }
      use.getter = getter;
      use.perform = perform;
      record_getter_use(csound, def, &capacity, use, user, ++visit);
    }
  }
  csound->Free(csound, links);
  csound->Free(csound, expr);
}

/* Users always follow their inputs. Walking backwards lets a promoted
   member getter promote its own inputs in the same pass. */
static void restore_perf_getters(INSTRTXT *instrument) {
  COMPILED_INSTR *def = (COMPILED_INSTR *)instrument;
  for (size_t i = def->getterCount; i > 0; i--) {
    GETTER_USE *use = &def->getterUses[i - 1];
    if (use->getter != NULL) {
      if ((use->consumer && !called_entry_performs(use->consumer)) ||
          (use->statement && !called_entry_performs(use->statement)) ||
          (use->nested && !entry_perf(use->nested->oentry)))
        continue;
#if defined(HAVE_ATOMIC_BUILTIN) && !defined(MSVC)
      /* See the release fence in enginestate_merge(). */
      __atomic_store_n(&use->getter->oentry, use->perform, __ATOMIC_RELAXED);
#else
      PUBLISH(use->getter->oentry, use->perform);
#endif
      use->getter = NULL;
    }
    /* Promotion is permanent. Drop completed uses from the end. */
    if (i == def->getterCount) def->getterCount--;
  }
}

/* Puts a compilation's UDOs into service. Until then nothing that the engine
   can reach refers to their bodies or shows their rates: a note may start on
   another thread while they compile, and another compilation may merge. */
static int32_t publish_udos(CSOUND *csound, ENGINE_STATE *engineState,
                            const UDO_RATES *rates) {
  int32_t raised = 0;
  INSTRTXT *instrument;

  for (instrument = engineState->instxtanchor.nxtinstxt;
       instrument != NULL; instrument = instrument->nxtinstxt) {
    if (instrument->opcode_info != NULL)
      instrument->opcode_info->ip = instrument;
  }
  for (size_t i = 0; i < rates->count; i++)
    raised |= set_udo_perf(csound, rates->nodes[i].entry, rates->nodes[i].perf);
  /* A plan depends on the rates of the UDOs its body calls. */
  for (instrument = engineState->instxtanchor.nxtinstxt;
       instrument != NULL; instrument = instrument->nxtinstxt) {
    if (instrument->opcode_info != NULL)
      build_user_opcode_rewire_plan(csound, instrument->opcode_info);
  }
  return raised;
}

/* Expression lowering sees provisional UDO callbacks. Once their rates are
   final, reject performance-only array reads passed to init-only consumers.
   String reads need this check for built-ins too, including function calls
   nested inside performance-time statements.
   UDOs take values, including wrappers around type-only built-ins.
   Follow member getters too, so selecting a nested struct keeps the phase of
   the array read. Only generated temporaries are tracked: user variables can
   have separate init and performance assignments. */
static void verify_array_read_phases(CSOUND *csound,
                                      ENGINE_STATE *engineState,
                                      UDO_RATES *rates) {
  INSTRTXT *instrument;

  for (instrument = engineState->instxtanchor.nxtinstxt;
       instrument != NULL; instrument = instrument->nxtinstxt) {
    CS_HASH_TABLE *perfReads = NULL;
    OPTXT *optxt = (OPTXT *)instrument;

    while ((optxt = optxt->nxtop) != NULL) {
      TEXT *text = &optxt->t;
      OENTRY *entry = text->oentry;
      TEXT *source = NULL;
      int32_t i;

      if (entry == NULL) continue;
      if (perfReads != NULL && text->inlist != NULL) {
        for (i = 0; i < text->inlist->count; i++) {
          source = cs_hash_table_get(csound, perfReads,
                                      text->inlist->arg[i]);
          if (source == NULL) continue;
          if (!opcode_is_init_only_value_consumer(entry, rates)) {
            /* Recheck just these calls at merge, without rebuilding the
               per-instrument temporary maps on the performance thread. */
            if (engineState != &csound->engineState && udo_called_definition(entry))
              rates->requiresPerf = cs_cons(csound, text, rates->requiresPerf);
            break;
          }
          if (strcmp(source->oentry->opname, "##array_get.K") == 0) {
            synterr(csound,
                    Str("init-only opcode %s cannot take a performance-only "
                        "string array read; use i(kIndex) for an init-time "
                        "index or a performance-time consumer such as printf, "
                        "line %d\n"),
                    entry->opname, source->linenum);
          }
          else if (udo_called_definition(entry) != NULL) {
            synterr(csound,
                    Str("init-only UDO %s cannot take a performance-only "
                        "struct array read; "
                        "convert the index explicitly, line %d\n"),
                    entry->opname, source->linenum);
          }
        }
      }

      source = NULL;
      if (strcmp(entry->opname, "##array_get_struct") == 0 &&
          entry->init == NULL) {
        source = text;
      }
      else if (strcmp(entry->opname, "##array_get.K") == 0 &&
               entry->init == NULL && text->outlist != NULL &&
               text->outlist->count == 1) {
        CS_VARIABLE *variable = csoundFindVariableWithName(
          csound, instrument->varPool, text->outlist->arg[0]);
        if (variable != NULL && variable->varType == &CS_VAR_TYPE_S) {
          source = text;
        }
      }
      else if (perfReads != NULL && text->inlist != NULL &&
               text->inlist->count > 0 &&
               (strcmp(entry->opname, "##member_get") == 0 ||
                strncmp(entry->opname, "##member_get.", 13) == 0)) {
        source = cs_hash_table_get(csound, perfReads, text->inlist->arg[0]);
      }
      if (source != NULL && text->outlist != NULL) {
        for (i = 0; i < text->outlist->count; i++) {
          char *name = text->outlist->arg[i];
          if (name[0] != '#') continue;
          if (perfReads == NULL) perfReads = cs_hash_table_create(csound);
          cs_hash_table_put(csound, perfReads, name, source);
        }
      }
    }
    if (perfReads != NULL) cs_hash_table_free(csound, perfReads);
  }
}





#ifdef FLOAT_COMPARE
#undef FLOAT_COMPARE
#endif
#ifdef USE_DOUBLE
#define FLOAT_COMPARE(x, y) (fabs((cs_double)(x) / (cs_double)(y)-1.0) > 1.0e-12)
#else
#define FLOAT_COMPARE(x, y) (fabs((cs_double)(x) / (cs_double)(y)-1.0) > 5.0e-7)
#endif

static char *strsav_string(CSOUND *csound, ENGINE_STATE *engineState,
                           char *key) {
  int32_t state = live_tables_lock(csound); /* every compile adds to it */
  char *retVal =
    cs_hash_table_get_key(csound, csound->engineState.stringPool, key);
  if (retVal == NULL) {
    retVal = cs_hash_table_put_key(csound, engineState->stringPool, key);
  }
  live_tables_unlock(csound, state);
  return retVal;
}

/*
  Check a symbol for pfield format (pN, PN)
  and return the p-field num ( >= 0 )
  else return -1
*/
int32_t get_pfield(CSOUND *csound, ENGINE_STATE *engineState,
                   INSTRTXT *ip, char *s)
{
  CS_VARIABLE *var1 =
    csoundFindVariableWithName(csound,
                               engineState->varPool, s);
  CS_VARIABLE *var2 =
    csoundFindVariableWithName(csound,
                               csound->engineState.varPool, s);
  CS_VARIABLE *var3 =
    csoundFindVariableWithName(csound,
                               ip->varPool, s);
  // check if symbol does not exist anywhere as variable
  // and if it exists, that it has a pfield type
  if((var1 == NULL || var1->varType == &CS_VAR_TYPE_P) &&
     (var2 == NULL || var2->varType == &CS_VAR_TYPE_P) &&
     (var3 == NULL || var3->varType == &CS_VAR_TYPE_P)) {
    return get_pfield_index(s);
  }
  return (-1);
}

/* convert string constant */
static void unquote_string(char *dst, const char *src) {
  int32_t i, j, n = (int)strlen(src) - 1;
  for (i = 1, j = 0; i < n; i++) {
    if (src[i] != '\\')
      dst[j++] = src[i];
    else {
      switch (src[++i]) {
      case 'a':
        dst[j++] = '\a';
        break;
      case 'b':
        dst[j++] = '\b';
        break;
      case 'f':
        dst[j++] = '\f';
        break;
      case 'n':
        dst[j++] = '\n';
        break;
      case 'r':
        dst[j++] = '\r';
        break;
      case 't':
        dst[j++] = '\t';
        break;
      case 'v':
        dst[j++] = '\v';
        break;
      case '"':
        dst[j++] = '"';
        break;
      case '\\':
        dst[j++] = '\\';
        break;
      default:
        if (src[i] >= '0' && src[i] <= '7') {
          int32_t k = 0, l = (int)src[i] - '0';
          while (++k < 3 && src[i + 1] >= '0' && src[i + 1] <= '7')
            l = (l << 3) | ((int)src[++i] - '0');
          dst[j++] = (char)l;
        } else {
          dst[j++] = '\\';
          i--;
        }
      }
    }
  }
  dst[j] = '\0';
}

int32_t tree_arg_list_count(TREE *root) {
  int32_t count = 0;
  TREE *current = root;

  while (current != NULL) {
    current = current->next;
    count++;
  }
  return count;
}

/**
 * Returns last OPTXT of OPTXT chain optxt
 */
static OPTXT *last_optxt(OPTXT *optxt) {
  OPTXT *current = optxt;

  while (current->nxtop != NULL) {
    current = current->nxtop;
  }
  return current;
}

/* Read one scalar or array descriptor. Counting and splitting share this
   parser so they agree on both valid descriptors and malformed suffixes. */
static const char *next_arg_type(const char *start, const char **type,
                                 size_t *typeLen, size_t *dimensions)
{
  const char *t = start;
  int32_t internal = *t == '[';
  *dimensions = 0;
  while (*t == '[') {
    (*dimensions)++;
    t++;
  }
  *type = t;
  if (*t == ':') {
    t++;
    if (*t == ';') return NULL;
    while (*t != ';') {
      if (*t == '\0' || *t == ':' || *t == '[' || *t == ']' ||
          isspace((unsigned char)*t)) return NULL;
      t++;
    }
    t++;
  } else {
    if (*t == '\0' || *t == ']' || *t == ';' ||
        isspace((unsigned char)*t)) return NULL;
    t++;
  }
  *typeLen = (size_t)(t - *type);
  if (internal) {
    if (*t != ']') return NULL;
    return t + 1;
  }
  while (*t == '[') {
    if (t[1] != ']') return NULL;
    (*dimensions)++;
    t += 2;
  }
  return t;
}

/* Compare element types and distinguish scalars from arrays of any rank. */
int32_t same_overload_args(const char *found, const char *required)
{
  if (found == NULL || required == NULL) return 0;
  while (*found && *required) {
    const char *a, *b;
    size_t alen, blen, adims, bdims;
    found = next_arg_type(found, &a, &alen, &adims);
    required = next_arg_type(required, &b, &blen, &bdims);
    if (found == NULL || required == NULL) return 0;
    if ((adims == 0) != (bdims == 0) || alen != blen ||
        memcmp(a, b, alen) != 0) return 0;
  }
  return !*found && !*required;
}

/** Return the argument count, or -1 for a malformed type string. */
int32_t args_required(const char* argString)
{
  int32_t count = 0;
  const char *t = argString, *type;
  size_t typeLen, dimensions;
  while (t != NULL && *t != '\0') {
    t = next_arg_type(t, &type, &typeLen, &dimensions);
    if (t == NULL || count == INT32_MAX) return -1;
    count++;
  }
  return count;
}

/**
 * Splits a concatenated argument type string into individual type specifiers.
 *
 * Array Type Format Contract:
 * ---------------------------
 * INPUT:  argString in EXTERNAL format - types concatenated together
 *         Examples: "ik[]", "aS", ":MyType;[]", "k[]k[]"
 *         - Primitive arrays: type char followed by brackets ("k[]", "a[][]")
 *         - UDT arrays: ":TypeName;[]" format
 *         Internal descriptors such as "[[a]" and "[:MyType;]" are also
 *         accepted. Malformed strings return NULL without allocating.
 *
 * OUTPUT: Array of strings in INTERNAL format
 *         Examples: "[k]", "[[a]", "[:MyType;]"
 *         - Brackets precede the type, single closing bracket at end
 *         - Dimension count = number of leading '[' chars
 *
 * This function is the bridge between human-readable OENTRY definitions
 * and the internal representation used by parse_opcode_args().
 */
char** split_args(CSOUND* csound, const char* argString)
{
  int32_t argCount = args_required(argString);
  char** args;
  const char *start = argString;
  int32_t i = 0;

  /* Validate the whole string before allocating or writing any tokens. */
  if (argCount < 0 || (size_t)argCount >= SIZE_MAX / sizeof(char*)) {
    return NULL;
  }
  args = csound->Malloc(csound, sizeof(char*) * ((size_t)argCount + 1));
  for (i = 0; i < argCount; i++) {
    const char *type;
    size_t len, dimensions;
    char *part;
    start = next_arg_type(start, &type, &len, &dimensions);
    part = csound->Malloc(csound, dimensions + len + (dimensions ? 2 : 1));
    memset(part, '[', dimensions);
    memcpy(part + dimensions, type, len);
    if (dimensions) part[dimensions + len++] = ']';
    part[dimensions + len] = '\0';
    args[i] = part;
  }
  args[argCount] = NULL;
  return args;
}

void free_split_args(CSOUND *csound, char **args)
{
  int32_t i;
  if (args == NULL) return;
  for (i = 0; args[i] != NULL; i++) csound->Free(csound, args[i]);
  csound->Free(csound, args);
}
static void append_struct_str(CSOUND *csound, char **buf, size_t *cap,
                              size_t *len, const char *s, size_t slen) {
  if (*len + slen + 1 > *cap) {
    size_t newCap = (*cap == 0) ? 128 : *cap;
    while (*len + slen + 1 > newCap) {
      newCap *= 2;
    }
    *buf = (char *)csound->ReAlloc(csound, *buf, newCap);
    *cap = newCap;
  }
  memcpy(*buf + *len, s, slen);
  *len += slen;
  (*buf)[*len] = '\0';
}

char* get_struct_expr_string(CSOUND* csound, TREE* structTree) {
  char *buf = NULL;
  size_t cap = 0, len = 0;
  TREE *current = structTree->right;

  // Handle nested STRUCT_EXPR (e.g., var1.complex_num.imaginary)
  if (structTree->left->type == STRUCT_EXPR) {
    char* nestedStr = get_struct_expr_string(csound, structTree->left);
    if (nestedStr == NULL) {
      return NULL;
    }
    append_struct_str(csound, &buf, &cap, &len, nestedStr, strlen(nestedStr));
    csound->Free(csound, nestedStr);
  }
  // Handle both simple struct access (struct.member) and array struct access (array[index].member)
  else if (structTree->left->value == NULL) {
    // This is likely an array expression like var0[indx], so we need to look at structTree->left->left
    if (structTree->left->left == NULL || structTree->left->left->value == NULL ||
        structTree->left->left->value->lexeme == NULL) {
      return NULL; // Cannot get struct name for array access
    }
    const char *base = structTree->left->left->value->lexeme;
    append_struct_str(csound, &buf, &cap, &len, base, strlen(base));
  } else {
    // Simple struct access
    if (structTree->left->value->lexeme == NULL) {
      return NULL; // Cannot get struct name
    }
    const char *base = structTree->left->value->lexeme;
    append_struct_str(csound, &buf, &cap, &len, base, strlen(base));
  }

  while (current != NULL) {
    if (current->value == NULL || current->value->lexeme == NULL) {
      csound->Free(csound, buf);
      return NULL;
    }
    append_struct_str(csound, &buf, &cap, &len, ".", 1);
    append_struct_str(csound, &buf, &cap, &len, current->value->lexeme,
                      strlen(current->value->lexeme));
    current = current->next;
  }

  return buf;
}

static char *strip_global_annotation(CSOUND *csound, const char *varName);

/* Private to compiled call sites. Keep the resolved name and flags for
   diagnostics and dependencies, with one argument slot after OPDS. */
static OENTRY out_single_entry = {
    "out.a", sizeof(OUTM), IR, "", "a", ochn, out_single
};

/**
 * Create an Opcode (OPTXT) from the AST node given for a given engineState
 */
static OPTXT *create_opcode(CSOUND *csound, TREE *root, INSTRTXT *ip,
                            ENGINE_STATE *engineState) {
  TEXT *tp;
  TREE *inargs, *outargs;
  OPTXT *optxt;
  char *arg;
  int32_t n; // nreqd;
  optxt = (OPTXT *)csound->Calloc(csound, (int32)sizeof(OPTXT));
  tp = &(optxt->t);
  tp->linenum = root->line; tp->locn = root->locn;
  OENTRY *labelOpcode, *declareOpcode;

  switch (root->type) {
  case T_DECLARE:
    declareOpcode = find_opcode(csound, "declare");
    tp->oentry = declareOpcode;
    tp->opcod = strsav_string(csound, engineState, root->value->lexeme);
    tp->outlist = (ARGLST *)csound->Malloc(csound, sizeof(ARGLST));
    tp->outlist->count = 0;
    tp->inlist = (ARGLST *)csound->Malloc(csound, sizeof(ARGLST));
    tp->inlist->count = 0;

    break;
  case LABEL_TOKEN:
    labelOpcode = find_opcode(csound, "$label");
    /* TODO - Need to verify here or elsewhere that this label is not
       already defined */
    tp->oentry = labelOpcode;
    tp->opcod = strsav_string(csound, engineState, root->value->lexeme);

    tp->outlist = (ARGLST *)csound->Malloc(csound, sizeof(ARGLST));
    tp->outlist->count = 0;
    tp->inlist = (ARGLST *)csound->Malloc(csound, sizeof(ARGLST));
    tp->inlist->count = 0;
    ip->opdstot += labelOpcode->dsblksiz;

    break;
  case '=':
  case GOTO_TOKEN:
  case IGOTO_TOKEN:
  case KGOTO_TOKEN:
  case T_OPCALL:
  case S_ADDIN:
  case S_SUBIN:
  case S_DIVIN:
  case S_MULIN:
  case T_ASSIGNMENT:
    if (UNLIKELY(PARSER_DEBUG))
      csound->Message(csound, "create_opcode: Found node for opcode %s\n",
                      root->value->lexeme);
    /* INITIAL SETUP */
    tp->oentry = (OENTRY *)root->markup;
    if (UNLIKELY(tp->oentry == NULL)) {
      ++*orc_error_count();
      csound->Free(csound, optxt);
      return NULL;
    }
    tp->opcod = strsav_string(csound, engineState, tp->oentry->opname);
    /* BUILD ARG LISTS */
    {
      int32_t incount = tree_arg_list_count(root->right);
      int32_t outcount = tree_arg_list_count(root->left);
      int32_t argcount = 0;
      if (tp->oentry == csound->builtin_variadic_out &&
          incount == 1 && outcount == 0)
        tp->oentry = &out_single_entry;
      ip->opdstot += tp->oentry->dsblksiz;
      size_t m = sizeof(ARGLST) + (incount - 1) * sizeof(char *);
      tp->inlist = (ARGLST *)csound->ReAlloc(csound, tp->inlist, m);
      tp->inlist->count = incount;

      m = sizeof(ARGLST) + (outcount - 1) * sizeof(char *);
      tp->outlist = (ARGLST *)csound->ReAlloc(csound, tp->outlist, m);
      tp->outlist->count = outcount;

      tp->inArgCount = 0;

      for (inargs = root->right; inargs != NULL; inargs = inargs->next) {
        /* INARGS */
        int32_t freeArg = (inargs->type == STRUCT_EXPR);
        char *origArg;
        if (freeArg) {
          origArg = get_struct_expr_string(csound, inargs);
        } else {
          origArg = inargs->value->lexeme;
        }
        arg = strip_global_annotation(csound, origArg);
        tp->inlist->arg[argcount++] = strsav_string(csound, engineState, arg);

        if ((n = get_pfield(csound, engineState, ip, arg)) >= 0) {
	  if(csoundGetDebug(csound) & DEBUG_COMPILER)
            csoundMessage(csound, "in pfield found: %s %d\n", arg, n);
          if (n > ip->pmax)
            ip->pmax = n;
        }
        /* VL 14/12/11 : calling build_const_pool
           here seems to be problematic for
           undef arg checks */
        else {
          build_const_pool(csound, ip, arg, 1, engineState);
        }
        if (arg != origArg) {
          csound->Free(csound, arg);
        }
        if (freeArg) {
          csound->Free(csound, origArg);
        }
        if (inargs->markup != &SYNTHESIZED_ARG) {
          tp->inArgCount++;
        }
      }
    }
    /* VERIFY ARG LISTS MATCH OPCODE EXPECTED TYPES */
    {
      int32_t argcount = 0;
      for (outargs = root->left; outargs != NULL; outargs = outargs->next) {
        int32_t freeArg = (outargs->type == STRUCT_EXPR);
        char *origArg;
        if (freeArg) {
          origArg = get_struct_expr_string(csound, outargs);
        } else {
          origArg = outargs->value->lexeme;
        }
        arg = strip_global_annotation(csound, origArg);
        tp->outlist->arg[argcount++] = strsav_string(csound, engineState, arg);
        if (arg != origArg) {
          csound->Free(csound, arg);
        }
        if (freeArg) {
          csound->Free(csound, origArg);
        }
      }

      tp->outArgCount = 0;
      argcount = 0;
      /* OUTARGS */
      for (outargs = root->left; outargs != NULL; outargs = outargs->next) {
        arg = tp->outlist->arg[argcount++];

        if ((n = get_pfield(csound, engineState, ip, arg)) >= 0) {
	  if(csoundGetDebug(csound) & DEBUG_COMPILER)
            csoundMessage(csound, "out pfield found: %s %d\n", arg, n);
          if (n > ip->pmax)
            ip->pmax = n;
        } else {
	  if(csoundGetDebug(csound) & DEBUG_COMPILER)
            csoundMessage(csound, "Arg: %s\n", arg);
          build_const_pool(csound, ip, arg, 0, engineState);
        }
        tp->outArgCount++;

      }
    }
    break;
  default:
    csound->Message(csound, Str("create_opcode: No rule to handle statement of "
                                "type %d\n"),
                    root->type);
    if (PARSER_DEBUG)
      print_tree(csound, NULL, root);
  }

  return optxt;
}

/**
 * Add a global variable and allocate memory
 * Globals, unlike locals, keep their memory space
 * in separate blocks, pointed by var->memBlock
 */
CS_VARIABLE *add_global_variable(CSOUND *csound, ENGINE_STATE *engineState,
                                 const CS_TYPE *type, char *name,
                                 const void *typeArg) {
  // Check for null or corrupted engineState and varPool to prevent segfault
  if (engineState == NULL || engineState->varPool == NULL ||
      (uintptr_t)engineState->varPool < 0x1000) {  // Detect corrupted small addresses
    csoundDie(csound, Str("add_global_variable: pool corruption detected (engineState=%p, varPool=%p)\n"),
              engineState, engineState ? engineState->varPool : NULL);
  }

  CS_VARIABLE *var =
    csoundCreateVariable(csound, csound->typePool, type, name, typeArg);
  size_t memSize = CS_VAR_TYPE_OFFSET + var->memBlockSize;
  CS_VAR_MEM *varMem = csound->Calloc(csound, memSize);
  varMem->varType = var->varType;
  var->memBlock = varMem;
  if (var->initializeVariableMemory != NULL) {
    var->initializeVariableMemory((void *)csound, var, &varMem->value);
  }
  csoundAddVariable(csound, engineState->varPool, var);
  return var;
}

void init_boolean_constants(CSOUND *csound) {
  ENGINE_STATE *engineState = &csound->engineState;
  /* Boolean literals are reserved tokens. Install them once so concurrent
     live parses only read the global pool. */
  CS_VARIABLE *b = add_global_variable(csound, engineState, &CS_VAR_TYPE_b,
                                       "true", NULL);
  *(int32_t *)&b->memBlock->value = 1;
  add_global_variable(csound, engineState, &CS_VAR_TYPE_b, "false", NULL);
  b = add_global_variable(csound, engineState, &CS_VAR_TYPE_B, "truek", NULL);
  *(int32_t *)&b->memBlock->value = 1;
  add_global_variable(csound, engineState, &CS_VAR_TYPE_B, "falsek", NULL);
}

void *find_or_add_constant(CSOUND *csound, CS_HASH_TABLE *constantsPool,
                           const char *name, cs_float value) {
  int32_t state = live_tables_lock(csound); /* it may be the live pool */
  void *retVal = cs_hash_table_get(csound, constantsPool, (char *)name);
  if (retVal == NULL) {
    CS_VAR_MEM *memValue = csound->Calloc(csound, sizeof(CS_VAR_MEM));
    memValue->varType = &CS_VAR_TYPE_C;
    memValue->value = value;
    cs_hash_table_put(csound, constantsPool, (char *)name, memValue);
    retVal = cs_hash_table_get(csound, constantsPool, (char *)name);
  }
  live_tables_unlock(csound, state);
  return retVal;
}

static void *find_live_constant(CSOUND *csound, const char *name) {
  int32_t state = live_tables_lock(csound);
  void *value = cs_hash_table_get(csound, csound->engineState.constantsPool,
                                  (char *)name);
  live_tables_unlock(csound, state);
  return value;
}

/**
 * NB - instr0 to be created only once, in the first compilation
 *  and stored in csound->instr0
 * Create an Instrument (INSTRTXT) from the AST node given for use as
 * Instrument0. Called from csound_orc_compile.
 */
static INSTRTXT *create_instrument0(CSOUND *csound, TREE *root,
                                    ENGINE_STATE *engineState, CS_VAR_POOL *varPool) {
  INSTRTXT *ip;
  OPTXT *op;
  TREE *current;
  cs_float sr = FL(-1.0), kr = FL(-1.0), ksmps = FL(-1.0), nchnls = DFLT_NCHNLS,
    inchnls = -FL(1.0), _0dbfs = FL(-1.0);
  int32_t krdef = 0; //, ksmpsdef = 0, srdef = 0;
  cs_double A4 = 0.0;
  const CS_TYPE *rType = &CS_VAR_TYPE_R;
  OPARMS *O = csound->oparms;

  add_global_variable(csound, engineState, rType, "sr", NULL);
  add_global_variable(csound, engineState, rType, "kr", NULL);
  add_global_variable(csound, engineState, rType, "ksmps", NULL);
  add_global_variable(csound, engineState, rType, "nchnls", NULL);
  add_global_variable(csound, engineState, rType, "nchnls_i", NULL);
  add_global_variable(csound, engineState, rType, "0dbfs", NULL);
  add_global_variable(csound, engineState, rType, "A4", NULL);
  add_global_variable(csound, engineState, rType, "$sr", NULL);
  add_global_variable(csound, engineState, rType, "$kr", NULL);
  add_global_variable(csound, engineState, rType, "$ksmps", NULL);
  find_or_add_constant(csound, engineState->constantsPool, "0", 0.0);

  CS_VARIABLE *var = csoundCreateVariable(csound, csound->typePool,
                                          &CS_VAR_TYPE_INSTR,
                                          "this_instr", NULL);

  // Check for null or corrupted varPool to prevent segfault
  if (varPool == NULL || (uintptr_t)varPool < 0x1000) {  // Detect corrupted small addresses
    csoundDie(csound, Str("create_instrument0: pool corruption detected (varPool=%p)\n"), varPool);
  }
  csoundAddVariable(csound, varPool, var);


  ip = (INSTRTXT *)csound->Calloc(csound, sizeof(COMPILED_INSTR));
  ip->varPool = varPool;
  op = (OPTXT *)ip;

  current = root;

  /* initialize */
  ip->opdstot = 0;
  ip->nocheckpcnt = 0;

  ip->pmax = 3L;

  /* start chain */
  ip->t.oentry = find_opcode(csound, "instr");
  /*  to hold global assigns */
  ip->t.opcod = strsav_string(csound, engineState, "instr");

  /* VL 20.10.24 this comment is very old - not sure if it still holds:
   * The following differs from otran and needs review.  otran keeps a
   * nulllist to point to for empty lists, while this is creating a new list
   * regardless
   */
  ip->t.outlist = (ARGLST *)csound->Malloc(csound, sizeof(ARGLST));
  ip->t.outlist->count = 0;
  ip->t.inlist = (ARGLST *)csound->Malloc(csound, sizeof(ARGLST));
  ip->t.inlist->count = 1;

  ip->t.inlist->arg[0] = strsav_string(csound, engineState, "0");

  while (current != NULL) {
    uint32_t uval;
    if (current->type != INSTR_TOKEN && current->type != UDO_TOKEN &&
        current->type != STRUCT_TOKEN && current->type != T_DECLARE) {
      if (UNLIKELY(PARSER_DEBUG))
        csound->Message(csound, "In INSTR 0: %s\n", current->value->lexeme);

      if (current->type == T_ASSIGNMENT) {
        /* Handle global system constant assignments at parse time regardless of
           the specific assignment opname. This covers cases like "0dbfs = 1"
           even if lowering or operator resolution changes the opname. */
        const char *lhs = (current->left && current->left->value) ?
          current->left->value->lexeme : NULL;
        const char *rhs = (current->right && current->right->value) ?
          current->right->value->lexeme : NULL;
        if (LIKELY(lhs != NULL && rhs != NULL) &&
            (strcmp(lhs, "sr") == 0 || strcmp(lhs, "kr") == 0 ||
             strcmp(lhs, "ksmps") == 0 || strcmp(lhs, "nchnls") == 0 ||
             strcmp(lhs, "nchnls_i") == 0 || strcmp(lhs, "0dbfs") == 0 ||
             strcmp(lhs, "A4") == 0)) {
          /* Validate rhs is numeric */
          char* endptr = NULL;
          cs_float val = (cs_float) csoundStrtod((char *) rhs, &endptr);
          if (endptr == rhs || *endptr != '\0') {
            csoundDie(csound, Str("System constant %s must be assigned a numeric value, got: %s\n"), lhs, rhs);
          }
          /* systems constants get set here and are not compiled into i-time code */
          find_or_add_constant(csound, csound->engineState.constantsPool, rhs, val);
          if (strcmp("sr", lhs) == 0) {
            sr = val;
          }
          else if (strcmp("kr", lhs) == 0) {
            kr = val;
            krdef = 1;
          }
          else if (strcmp("ksmps", lhs) == 0) {
            uval = (val <= 0 ? 1u : (unsigned int) val);
            ksmps = uval;
          }
          else if (strcmp("nchnls", lhs) == 0) {
            uval = (val <= 0 ? 1u : (unsigned int) val);
            nchnls = uval;
          }
          else if (strcmp("nchnls_i", lhs) == 0) {
            uval = (val <= 0 ? 1u : (unsigned int) val);
            inchnls = uval;
          }
          else if (strcmp("0dbfs", lhs) == 0) {
            _0dbfs = val;
          }
          else if (strcmp("A4", lhs) == 0) {
            A4 = val;
          }
          /* handled: fall through to increment 'current' below */
        } else {
          /* Compile other global assignments into instr0 so values are initialized
             before dependent globals (like array sizes) are used. */
          op->nxtop = create_opcode(csound, current, ip, engineState);
          op = last_optxt(op);
        }

      } else {
        op->nxtop = create_opcode(csound, current, ip, engineState);
        op = last_optxt(op);
      }
    }
    current = current->next;
  }

  /* Deal with defaults and consistency */
  if (ksmps == FL(-1.0)) {
    if (sr == FL(-1.0))
      sr = csound->oparms->sr_default;//   DFLT_SR;
    if (kr == FL(-1.0))
      kr = csound->oparms->kr_default;//  DFLT_KR;
    ksmps = (cs_float)((int)(sr / kr + FL(0.5)));
    kr = sr / ksmps; /* VL - avoid inconsistency */
  } else if (kr == FL(-1.0)) {
    if (sr == FL(-1.0))
      sr = csound->oparms->sr_default;//  DFLT_SR;
    kr = sr / ksmps;
  } else if (sr == FL(-1.0)) {
    sr = kr * ksmps;
  }
  /* That deals with missing values, however we do need ksmps to be integer */
  {
    CSOUND *p = (CSOUND *)csound;
    char err_msg[128];
    CS_SPRINTF(err_msg, "sr = %.7g, kr = %.7g, ksmps = %.7g\nerror:", sr, kr,
               ksmps);
    if (UNLIKELY(sr <= FL(0.0)))
      synterr(p, Str("%s invalid sample rate\n"), err_msg);
    if (UNLIKELY(kr <= FL(0.0)))
      synterr(p, Str("%s invalid control rate\n"), err_msg);
    if (UNLIKELY(ksmps <= FL(0.0)))
      synterr(p, Str("%s invalid number of samples\n"), err_msg);
    else if (UNLIKELY(ksmps < FL(0.75) ||
                      FLOAT_COMPARE(ksmps, CS_FLOAT2LRND(ksmps)))) {
      /* VL 14/11/18: won't fail but correct values to make ksmps integral */
      csound->Warning(p, Str("%s invalid ksmps value, needs to be integral.\n"),
                      err_msg);
      ksmps = floor(ksmps);
      kr = sr/ksmps;
      csound->Warning(p, Str("resetting orc parameters to: "
                      "sr = %.7g, kr = %.7g, ksmps = %.7g\n"), sr, kr,
                      ksmps);
    }
    else if (UNLIKELY(FLOAT_COMPARE(sr, (cs_double)kr * ksmps)
                      && !(O->ksmps_override || O->sr_override ||
                           O->kr_override)))
      synterr(p, Str("%s inconsistent sr, kr, ksmps\n"), err_msg);
    else if (UNLIKELY((ksmps > sr) && !(O->ksmps_override || O->sr_override)))
      synterr(p, Str("%s inconsistent sr, kr, ksmps\n"), err_msg);
  }

  csound->ksmps = ksmps;
  csound->nchnls = nchnls;
  if (inchnls < 0)
    csound->inchnls = nchnls;
  else
    csound->inchnls = inchnls;
  csound->esr = sr;
  csound->ekr = kr;
  if (_0dbfs < 0)
    csound->e0dbfs = DFLT_DBFS;
  else
    csound->e0dbfs = _0dbfs;
  if (A4 == 0)
    csound->A4 = 440.0;
  else {
    csound->A4 = A4;
    csound_aops_init_tables(csound);
  }

  if (O->nchnls_override > 0)
    csound->nchnls = csound->inchnls = O->nchnls_override;
  if (O->nchnls_i_override > 0)
    csound->inchnls = O->nchnls_i_override;
  if (O->e0dbfs_override > 0)
    csound->e0dbfs = O->e0dbfs_override;

  // VL 01-05-2019
  // if --use-system-sr is applied, then we need to
  // initialise IO early to get the sampling rate
  // at this stage we have enough data on channels
  // to do this.
  if(O->sr_override == -1.0 && ((O->outfilename &&
                                 !strncmp(O->outfilename, "dac",3)) ||
				(O->infilename &&
				 !strncmp(O->infilename, "adc",3)))
     ) {
    cs_float tmp_sr = csound->esr;
    if(O->outformat == 0){
      O->outformat = AE_SHORT;
    }
    if (O->filetyp <= 0) {
      const char *envoutyp;
      envoutyp = csoundGetEnv(csound, "SFOUTYP");
      if (envoutyp != NULL && envoutyp[0] != '\0') {
        if (strcmp(envoutyp, "AIFF") == 0)
          O->filetyp = TYP_AIFF;
        else if (strcmp(envoutyp, "WAV") == 0 || strcmp(envoutyp, "WAVE") == 0)
          O->filetyp = TYP_WAV;
        else if (strcmp(envoutyp, "IRCAM") == 0)
          O->filetyp = TYP_IRCAM;
        else if (strcmp(envoutyp, "RAW") == 0)
          O->filetyp = TYP_RAW;
        else {
          csound->Die(csound, Str("%s not a recognised SFOUTYP env setting\n"), envoutyp);
        }
      } else
#if !defined(__MACH__)
        O->filetyp = TYP_WAV; /* default to WAV if even SFOUTYP is unset */
#else
      O->filetyp = TYP_AIFF; /* ... or AIFF on the Mac */
#endif
    }
    csound->esr = -1.0;
    O->sr_override = initialise_io(csound);
    if(O->sr_override > 0) {
      if(O->msglevel || csoundGetDebug(csound) & DEBUG_COMPILER)
        csound->Message(csound,
                        Str("Using system sampling rate %.1f\n"), O->sr_override);
    }
    else {
      if(O->msglevel || csoundGetDebug(csound) & DEBUG_COMPILER)
        csound->Message(csound, Str("System sr not available\n"));
      O->sr_override = FL(0.0);
    }
    csound->esr = tmp_sr;
  }

  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
    csound->Message(csound, "esr = %7.1f, ekr = %7.1f, ksmps = %d, nchnls = %d "
                    "0dbfs = %.1f\n",
                    csound->esr, csound->ekr, csound->ksmps, csound->nchnls,
                    csound->e0dbfs);

  if (O->sr_override || O->kr_override ||
      O->ksmps_override) { /* if command-line overrides, apply now */
    cs_float ensmps;

    if (!O->ksmps_override) {
      csound->esr = (cs_float)(O->sr_override ? O->sr_override : csound->esr);
      if (krdef) {
        csound->ekr = (cs_float)(O->kr_override ? O->kr_override : csound->ekr);
        csound->ksmps =
          (int)((ensmps = ((cs_float)csound->esr / (cs_float)csound->ekr)) +
                FL(0.5));
      } else {
        csound->ekr = csound->esr / csound->ksmps;
        ensmps = csound->ksmps;
      }
    } else {
      csound->ksmps = (ensmps = O->ksmps_override);
      if (O->sr_override) {
        csound->ekr = O->sr_override / csound->ksmps;
        csound->esr = csound->ekr * ensmps; // force SR
      } else if (O->kr_override) {
        csound->esr = O->kr_override * csound->ksmps;
        csound->ekr = O->kr_override;
      } else {
        csound->ekr = csound->esr / csound->ksmps;
      }
    }

    /* chk consistency one more time */
    {
      char s[256];
      CS_SPRINTF(s, Str("sr = %.7g, kr = %.7g, ksmps = %.7g\n"),
                 csound->esr, csound->ekr, ensmps);
      if (UNLIKELY(csound->ksmps < 1 || FLOAT_COMPARE(ensmps, csound->ksmps))) {
        /* VL 14/11/18: won't fail but correct values to make ksmps integral */
        csound->Warning(csound,
                        Str("%s invalid ksmps value, needs to be integral.\n"), s);
        ensmps = csound->ksmps = floor(ensmps);
        csound->ekr  = csound->esr/csound->ksmps;
        csound->Warning(csound, Str("resetting orc parameters to: "
                                    "sr = %.7g, kr = %.7g, ksmps = %u\n"),
                        csound->esr, csound->ekr, csound->ksmps);
      }
      if (UNLIKELY(csound->esr <= FL(0.0)))
        csoundDie(csound, Str("%s invalid sample rate\n"), s);
      if (UNLIKELY(csound->ekr <= FL(0.0)))
        csoundDie(csound, Str("%s invalid control rate\n"), s);
      if (UNLIKELY(FLOAT_COMPARE(csound->esr, (cs_double)csound->ekr * ensmps)))
        csoundDie(csound, Str("%s inconsistent sr, kr, ksmps\n"), s);
    }
    if(csoundGetDebug(csound) & DEBUG_COMPILER)
      csound->Message(csound, Str("sample rate overrides: "
                                  "esr = %7.4f, ekr = %7.4f, ksmps = %d\n"),
                      csound->esr, csound->ekr, csound->ksmps);
  }

  csound->tpidsr = TWOPI_F / csound->esr; /* now set internal  */
  csound->mtpdsr = -(csound->tpidsr);     /*    consts         */
  csound->pidsr = PI_F / csound->esr;
  csound->mpidsr = -(csound->pidsr);
  csound->onedksmps = FL(1.0) / (cs_float)csound->ksmps;
  csound->sicvt = FMAXLEN / csound->esr;
  csound->kicvt = FMAXLEN / csound->ekr;
  csound->onedsr = FL(1.0) / csound->esr;
  csound->onedkr = FL(1.0) / csound->ekr;
  ENGINE_CLOCK_SET(csound, global_kcounter, engine_kcounter(csound));

  if (csound->ksmps != DFLT_KSMPS) {
    csoundReallocateVarPoolMemory(csound, engineState->varPool);
    if(csound->GetDebug(csound) > 99)
      csound->Message(csound, "recalculate varpool\n");
  }
  close_instrument(csound, engineState, ip);

  csound->inZero = 0;
  return ip;
}

/**
   This global instrument replaces instr 0 in
   subsequent compilations. It does not allow the
   setting of system parameters such as ksmps etc,
   but it allows i-time code to be compiled and run.
**/
static INSTRTXT *create_global_instrument(CSOUND *csound, TREE *root,
                                          ENGINE_STATE *engineState,
                                          CS_VAR_POOL *varPool) {
  INSTRTXT *ip;
  OPTXT *op;
  TREE *current;
  CS_VARIABLE *var = csoundCreateVariable(csound, csound->typePool,
                                          &CS_VAR_TYPE_INSTR,
                                          "this_instr", NULL);
  csoundAddVariable(csound, varPool, var);
  find_or_add_constant(csound, engineState->constantsPool, "0", 0);

  ip = (INSTRTXT *)csound->Calloc(csound, sizeof(COMPILED_INSTR));
  ip->varPool = varPool;
  op = (OPTXT *)ip;

  current = root;

  /* initialize */
  ip->opdstot = 0;
  ip->pmax = 3L;

  /* start chain */
  ip->t.oentry = find_opcode(csound, "instr");
  /*  to hold global assigns */
  ip->t.opcod = strsav_string(csound, engineState, "instr");

  /* The following differs from otran and needs review.  otran keeps a
   * nulllist to point to for empty lists, while this is creating a new list
   * regardless
   */
  ip->t.outlist = (ARGLST *)csound->Malloc(csound, sizeof(ARGLST));
  ip->t.outlist->count = 0;
  ip->t.inlist = (ARGLST *)csound->Malloc(csound, sizeof(ARGLST));
  ip->t.inlist->count = 1;

  ip->t.inlist->arg[0] = strsav_string(csound, engineState, "0");

  while (current != NULL) {
    if (current->type != INSTR_TOKEN && current->type != UDO_TOKEN &&
        current->type != STRUCT_TOKEN) {
      OENTRY *oentry = (OENTRY *)current->markup;
      if (UNLIKELY(PARSER_DEBUG))
        csound->Message(csound, "In INSTR GLOBAL: %s\n",
                        current->value->lexeme);
      if (UNLIKELY(current->type == T_ASSIGNMENT &&
                   strcmp(oentry->opname, "=.r") == 0)){
        if (csoundGetDebug(csound) & DEBUG_COMPILER)
          csound->Warning(csound, Str("system constants can only be set once\n"));
      }
      else {
        op->nxtop = create_opcode(csound, current, ip, engineState);
        op = last_optxt(op);
      }
    }
    current = current->next;
  }

  close_instrument(csound, engineState, ip);
  return ip;
}

/**
 * Create an Instrument (INSTRTXT) from the AST node given. Called from
 * csound_orc_compile.
 */
static INSTRTXT *create_instrument(CSOUND *csound, TREE *root,
                                   ENGINE_STATE *engineState, TYPE_TABLE* typeTable) {
  INSTRTXT *ip;
  OPTXT *op;
  char *c;
  TREE *statements, *current;

  ip = (INSTRTXT *)csound->Calloc(csound, sizeof(COMPILED_INSTR));
  ip->varPool = (CS_VAR_POOL *)root->markup;
  // ensure semantics-provided pool is usable; never replace it to avoid losing vars
  if (ip->varPool == NULL || (uintptr_t)ip->varPool < 0x1000) {
    csoundDie(csound, Str("create_instrument: pool corruption detected (varPool=%p)\n"), ip->varPool);
  } else if (ip->varPool->table == NULL) {
    // Initialize missing hash table in-place so all vars added by semantics remain visible
    ip->varPool->table = cs_hash_table_create(csound);
  }

  if (typeTable != NULL) {
    typeTable->localPool = ip->varPool;
  }
  root->markup = NULL; /* The instrument now owns the pool. */

  op = (OPTXT *)ip;
  statements = root->right;
  // ip->mdepends = 0;
  ip->opdstot = 0;
  ip->nocheckpcnt = 0;
  ip->pmax = 3L;
  /* Initialize */
  ip->t.oentry = find_opcode(csound, "instr");
  /*  to hold global assigns */
  ip->t.opcod = strsav_string(csound, engineState, "instr");

  /* The following differs from otran and needs review.  otran keeps a
   * nulllist to point to for empty lists, while this is creating a new list
   * regardless
   */
  ip->t.outlist = (ARGLST *)csound->Malloc(csound, sizeof(ARGLST));
  ip->t.outlist->count = 0;
  ip->t.inlist = (ARGLST *)csound->Malloc(csound, sizeof(ARGLST));
  ip->t.inlist->count = 1;

  /* create local ksmps variable */
  const CS_TYPE *rType = &CS_VAR_TYPE_R;
  CS_VARIABLE *var =
    csoundCreateVariable(csound, csound->typePool, rType, "ksmps", NULL);
  csoundAddVariable(csound, ip->varPool, var);
  /* same for kr */
  var = csoundCreateVariable(csound, csound->typePool, rType, "kr", NULL);
  csoundAddVariable(csound, ip->varPool, var);
  /* same for sr */
  var = csoundCreateVariable(csound, csound->typePool, rType, "sr", NULL);
  csoundAddVariable(csound, ip->varPool, var);
  /* same for this */
  var = csoundCreateVariable(csound, csound->typePool, &CS_VAR_TYPE_INSTR,
                             "this_instr", NULL);
  csoundAddVariable(csound, ip->varPool, var);
  var = csoundCreateVariable(csound, csound->typePool, &CS_VAR_TYPE_INSTR_INSTANCE,
                             "this", NULL);
  csoundAddVariable(csound, ip->varPool, var);

  /* Maybe should do this assignment at end when instr is setup?
   * Note: look into how "instr 4,5,6,8" is handled, i.e. if copies
   * are made or if they are all set to point to the same INSTRTXT
   *
   * Note2: For now am not checking if root->left is a list (i.e. checking
   * root->left->next is NULL or not to indicate list)
   */
  if (root->left->type == INTEGER_TOKEN) {            /* numbered instrument */
    int32 instrNum = (int32)root->left->value->value; /* Not used! */

    c = csound->Malloc(csound, 10); /* arbritrarily chosen number of digits */
    snprintf(c, 10, "%" PRIi32, instrNum);

    if (PARSER_DEBUG)
      csound->Message(csound, Str("create_instrument: instr num %" PRIi32 "\n"),
                      instrNum);

    ip->t.inlist->arg[0] = strsav_string(csound, engineState, c);

    csound->Free(csound, c);
  } else if (root->left->type == T_IDENT &&
             !(root->left->left != NULL &&
               root->left->left->type ==
               UDO_ANS_TOKEN)) { /* named instrument */
    c = root->left->value->lexeme;
    if (PARSER_DEBUG)
      csound->Message(csound, "create_instrument: instr name %s\n", c);
    ip->insname = csound->Malloc(csound, strlen(c) + 1);
    strcpy(ip->insname, c);
  }
  current = statements;
  while (current != NULL) {
    OPTXT *optxt = create_opcode(csound, current, ip, engineState);
    op->nxtop = optxt;
    op = last_optxt(op);
    current = current->next;
  }
  close_instrument(csound, engineState, ip);
  return ip;
}

void close_instrument(CSOUND *csound, ENGINE_STATE *engineState, INSTRTXT *ip) {
  OPTXT *bp, *current;
  int32_t n;
  bp = (OPTXT *)csound->Calloc(csound, (int32)sizeof(OPTXT));

  bp->t.oentry = find_opcode(csound, "endin"); /*  send an endin to */
  bp->t.opcod =
    strsav_string(csound, engineState, "endin"); /*  term instr 0 blk */
  bp->t.outlist = bp->t.inlist = NULL;
  bp->nxtop = NULL; /* terminate the optxt chain */
  current = (OPTXT *)ip;

  while (current->nxtop != NULL) {
    current = current->nxtop;
  }

  current->nxtop = bp;
  ip->pextrab = ((n = ip->pmax - 3L) > 0 ? (int)n * sizeof(cs_float) : 0);
  ip->pextrab = ((int)ip->pextrab + 7) & (~7);
  ip->muted = 1;
}

/**
   This function deletes an inactive instrument which has been replaced
*/
static void free_arg_list(CSOUND *csound, ARG *current) {
  while (current != NULL) {
    ARG *tmp = current;
    current = current->next;
    if (tmp->structPath != NULL) {
      csound->Free(csound, tmp->structPath);
    }
    if (tmp->type == ARG_LABEL && tmp->argPtr != NULL) {
      csound->Free(csound, tmp->argPtr);
    } else if (tmp->type == ARG_STRING && tmp->argPtr != NULL) {
      csound->Free(csound, (char *)tmp->argPtr - CS_VAR_TYPE_OFFSET);
    }
    csound->Free(csound, tmp);
  }
}

/* The template's private tail also belongs to discarded compiles and
   definitions explicitly removed with the remove opcode. */
void free_instr_template(CSOUND *csound, INSTRTXT *ip) {
#ifdef USE_JIT
  jit_free_template(csound, ip);
#endif
  csound->Free(csound, ((COMPILED_INSTR *)ip)->getterUses);
  csound->Free(csound, ip);
}

void free_instrtxt(CSOUND *csound, INSTRTXT *instrtxt) {
  INSTRTXT *ip = instrtxt;
  INSDS *active = ip->instance;
  while (active != NULL) { /* remove instance memory */
    INSDS *nxt = active->nxtinstance;
    if (active->fdchp != NULL)
      fdchclose(csound, active);
    if (active->auxchp != NULL)
      auxchfree(csound, active);
    free_instr_var_memory(csound, active);
    if (active->opcod_iobufs != NULL)
      csound->Free(csound, active->opcod_iobufs);
    free_instance_variables(csound, active);
    csound->Free(csound, active);
    active = nxt;
  }
  OPTXT *t = ip->nxtop;
  while (t) {
    OPTXT *s = t->nxtop;
    TEXT *ttp = &t->t;
    free_arg_list(csound, ttp->outArgs);
    csound->Free(csound, t->t.outlist);
    free_arg_list(csound, ttp->inArgs);
    csound->Free(csound, t->t.inlist);
    csound->Free(csound, t);
    t = s;
  }

  csound->Free(csound, ip->t.outlist);
  csound->Free(csound, ip->t.inlist);
  csound->Free(csound, ip->psetdata);
  csound->Free(csound, ip->insname);
  if (ip->varPool != NULL) {
    CS_VARIABLE *var = ip->varPool->head;
    while (var != NULL) {
      CS_VARIABLE *tmp = var;
      var = var->next;
      csound->Free(csound, tmp->varName);
    }
    csoundFreeVarPool(csound, ip->varPool);
  }
  free_instr_template(csound, ip);
  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
    csound->Message(csound, Str("-- deleted instr from deadpool\n"));
}

/**
 * This function has two purposes:
 * 1) check deadpool for active instances, and
 * if none is active, send it to be deleted
 * 2) add a dead instr to deadpool (because it still has active instances)
 */
static void add_to_deadpool(CSOUND *csound, INSTRTXT *instrtxt) {
  /* check current items in deadpool to see if they need deleting */
  int32_t i;
  for (i = 0; i < csound->dead_instr_no; i++) {
    if (csound->dead_instr_pool[i] != NULL) {
      if (!definition_in_use(csound, csound->dead_instr_pool[i])) {
        if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
          csound->Message(csound, Str(" -- free instr def %p %p\n"),
                          csound->dead_instr_pool[i]->instance,
                          csound->dead_instr_pool[i]);
        free_instrtxt(csound, csound->dead_instr_pool[i]);
        csound->dead_instr_pool[i] = NULL;
      }
    }
  }
  /* add latest instr to deadpool */
  /* check for free slots */
  for (i = 0; i < csound->dead_instr_no; i++) {
    if (csound->dead_instr_pool[i] == NULL) {
      csound->dead_instr_pool[i] = instrtxt;
      if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
        csound->Message(csound, Str(" -- added to deadpool slot %d\n"), i);
      return;
    }
  }
  /* no free slots, expand pool */
  csound->dead_instr_pool = (INSTRTXT **)
    csound->ReAlloc(csound, csound->dead_instr_pool,
                    ++csound->dead_instr_no * sizeof(INSTRTXT *));
  csound->dead_instr_pool[csound->dead_instr_no - 1] = instrtxt;
  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
    csound->Message(csound, Str(" -- added to deadpool slot %d\n"),
                    csound->dead_instr_no - 1);
}

static void unlink_instrtxt(CSOUND *csound, INSTRTXT *instrtxt,ENGINE_STATE  *engineState);
/**
   allocate entry for named instrument ip with name s
   instrument number is set to insno
   If named instr exists, it is replaced.
*/
/* Numbered instruments and UDOs share one table. Neither kind of growth may
   shrink storage reserved for the other. Both maxima are inclusive indices. */
static size_t instrtxtp_alloc_size(const ENGINE_STATE *state) {
  int32_t last = state->maxinsno > state->maxopcno
                   ? state->maxinsno : state->maxopcno;
  return ((size_t)last + 1) * sizeof(INSTRTXT *);
}

/* What performs may be reading the table, under the instance lock: the new
   one is filled in before it takes the old one's place. */
static void resize_instrtxtp(CSOUND *csound, ENGINE_STATE *state,
                             int32_t maxinsno, int32_t maxopcno) {
  INSTR_TABLE_HOLD hold;
  ENGINE_STATE sizes = {.maxinsno = maxinsno, .maxopcno = maxopcno};
  size_t size = instrtxtp_alloc_size(&sizes);
  size_t used = instrtxtp_alloc_size(state);
  INSTRTXT **old = state->instrtxtp;
  INSTRTXT **table = (INSTRTXT **) csound->Calloc(csound, size);
  if (old != NULL)
    memcpy(table, old, used < size ? used : size);
  /* these were UDOs, which get other numbers */
  for (int32_t i = state->maxinsno + 1; i <= maxinsno; i++)
    table[i] = NULL;
  instr_table_lock(csound, &hold);
  state->instrtxtp = table;
  state->maxinsno = maxinsno;
  state->maxopcno = maxopcno;
  instr_table_unlock(csound, &hold);
  csound->Free(csound, old);
}

static void ensure_instrtxtp_capacity(CSOUND *csound, ENGINE_STATE *state,
                                      int32_t insno) {
  int32_t maxinsno = state->maxinsno;
  if (insno <= maxinsno) return;
  while (insno > maxinsno)
    maxinsno += MAXINSNO;
  resize_instrtxtp(csound, state, maxinsno, state->maxopcno);
}

static int32_t has_number(const ENGINE_STATE *state,
                          const INSTRTXT *definition) {
  for (int32_t i = 0; i <= state->maxinsno; i++)
    if (state->instrtxtp[i] == definition) return 1;
  return 0;
}

/* The notes of a number count for the definition it has, and leave that count
   when they end. They move with their number; the last one takes all that is
   left. A UDO counts its own. */
static void set_definition(CSOUND *csound, ENGINE_STATE *state, int32_t insno,
                           INSTRTXT *definition) {
  INSTR_TABLE_HOLD hold;
  INSTRTXT *old = state->instrtxtp[insno];
  int32_t moves = old != NULL && old != definition && old->opcode_info == NULL;
  instr_table_lock(csound, &hold);
  state->instrtxtp[insno] = definition;
  if (moves) {
    int32_t active = 0, releasing = 0;
    if (has_number(state, old)) {
      /* a held note can be one of a definition replaced before this one */
      add_note_counts_locked(old, insno, &active, &releasing);
      for (int32_t i = 0; i < csound->dead_instr_no; i++)
        if (csound->dead_instr_pool[i] != NULL)
          add_note_counts_locked(csound->dead_instr_pool[i], insno, &active,
                                 &releasing);
    } else {
      active = PERF_ATOMIC_GET(old->active);
      releasing = PERF_ATOMIC_GET(old->pending_release);
    }
    PERF_ATOMIC_ADD(definition->active, active);
    PERF_ATOMIC_ADD(definition->pending_release, releasing);
    PERF_ATOMIC_ADD(old->active, -active);
    PERF_ATOMIC_ADD(old->pending_release, -releasing);
  }
  instr_table_unlock(csound, &hold);
}

/* Point what is found by name, and the global instrument references, at the
   definitions that took the place of old, each by its own number. */
static void redirect_definition(CSOUND *csound, ENGINE_STATE *state,
                                const INSTRTXT *old) {
  CS_HASH_TABLE *names = state->instrumentNames;
  for (int32_t i = 0; names != NULL && i < names->table_size; i++) {
    for (CS_HASH_TABLE_ITEM *item = names->buckets[i]; item != NULL;
         item = item->next) {
      INSTRNAME *name = item->value;
      if (name->ip == old) name->ip = state->instrtxtp[name->instno];
    }
  }
  for (CS_VARIABLE *var = state->varPool != NULL ? state->varPool->head : NULL;
       var != NULL; var = var->next) {
    if (var->varType == &CS_VAR_TYPE_INSTR && var->memBlock != NULL) {
      INSTREF *reference = (INSTREF *) &var->memBlock->value;
      if (LOAD_LINK(reference->instr) == old) {
        int32_t number = ATOMIC_GET(reference->number);
        PUBLISH(reference->instr, number >= 0 && number <= state->maxinsno ?
                                    state->instrtxtp[number] : NULL);
      }
    }
  }
}

/* The numbers that share a definition with one that is redefined, and are not
   redefined themselves, follow it: the last one, if there are several. */
static void move_shared_numbers(CSOUND *csound, ENGINE_STATE *state,
                                const ENGINE_STATE *added) {
  int32_t last = added->maxinsno < state->maxinsno
                   ? added->maxinsno : state->maxinsno;
  for (int32_t i = last; i > 0; i--) {
    INSTRTXT *old = state->instrtxtp[i];
    if (added->instrtxtp[i] == NULL || old == NULL) continue;
    for (int32_t j = 1; j <= state->maxinsno; j++)
      if (state->instrtxtp[j] == old &&
          (j > added->maxinsno || added->instrtxtp[j] == NULL))
        set_definition(csound, state, j, added->instrtxtp[i]);
  }
}

/* Replace the definition in service at insno. Once it has no number left, free
   it, or retire it until no note needs it. */
static void replace_definition(CSOUND *csound, ENGINE_STATE *state,
                               int32_t insno, INSTRTXT *definition) {
  INSTRTXT *old = state->instrtxtp[insno];
  if (old == definition) return;
  set_definition(csound, state, insno, definition);
  /* instr 0 is freed elsewhere */
  if (insno == 0 || has_number(state, old)) return;
  if (old->insname != NULL) redirect_definition(csound, state, old);
  if (definition_in_use(csound, old))
    add_to_deadpool(csound, old);
  else {
    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
      csound->Message(csound, Str("no active instances of instr %d\n"), insno);
    free_instrtxt(csound, old);
  }
}

static int32_t named_instr_alloc(CSOUND *csound, char *s, INSTRTXT *ip,
                                 int32 insno, ENGINE_STATE *engineState,
                                 int32_t merge) {
  INSTRNAME *inm, *inm2, *inm_head, *old_inm;
  int32_t no = insno;

  if (UNLIKELY(!engineState->instrumentNames))
    engineState->instrumentNames = cs_hash_table_create(csound);

  /* now check if instrument is already defined */
  old_inm = inm = cs_hash_table_get(csound, engineState->instrumentNames, s);
  if (old_inm != NULL) {
    if (!csound->oparms->redef && !merge) {
      synterr(csound, Str("named instr %s redefined\n"),
              ip->insname);
      return CSOUND_ERROR;
    }
    if (!merge) {
      // redefinition in the same compilation
      INSTRTXT *for_deletion = old_inm->ip;
      INSTRNAME *prev = NULL;
      INSTRNAME *cur = cs_hash_table_get(csound, engineState->instrumentNames,
                                         (char *)INSTR_NAME_FIRST);
      while (cur != NULL) {
        if ((INSTRNAME *)cur->name == old_inm) {
          if (prev == NULL) {
            if (cur->next != NULL) {
              cs_hash_table_put(csound, engineState->instrumentNames,
                                (char *)INSTR_NAME_FIRST, cur->next);
            } else {
              cs_hash_table_remove_owned(csound, engineState->instrumentNames,
                                         INSTR_NAME_FIRST);
            }
          } else {
            prev->next = cur->next;
          }
          csound->Free(csound, cur);
          break;
        }
        prev = cur;
        cur = cur->next;
      }
      if (csoundGetDebug(csound) & DEBUG_COMPILER)
        csoundMessage(csound, "delete instrument %s: %p \n",
                      ip->insname, ip);
      unlink_instrtxt(csound, for_deletion, engineState);
      free_instrtxt(csound, for_deletion);
      csound->Free(csound, old_inm->name);
      csound->Free(csound, old_inm);
    } else {
      int32_t oldNo = old_inm->instno;
      /* redefinition does not raise an error now, just a warning */
      if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
        csound->Warning(csound, Str("named instr %" PRIi32 " redefined, "
                                    "replacing previous definition\n"),
                        oldNo);
      // VL 26.05.2018 get the existing instr allocated number
      no = oldNo;
      if (oldNo >= 0 && oldNo <= engineState->maxinsno &&
          engineState->instrtxtp[oldNo] != NULL) {
        /* here we should move the old instrument definition into a deadpool
           which will be checked for active instances and freed when there are no
           further ones
        */
        replace_definition(csound, engineState, oldNo, ip);
      }
      csound->Free(csound, old_inm->name);
      csound->Free(csound, old_inm);
    }
  }

  /* allocate entry, */
  inm = (INSTRNAME *)csound->Calloc(csound, sizeof(INSTRNAME));

  /* and store parameters */
  inm->name = csoundStrdup(csound, s);
  inm->ip = ip;
  // VL 26.05.2018 copy existing number
  if(no > 0)
    inm->instno = no;

  /* link into chain */
  cs_hash_table_put(csound, engineState->instrumentNames, s, inm);

  if(!merge) {
    /* temporary chain for use by named_instr_assign_numbers()
       this is not needed at merge stage
    */
    inm2 = (INSTRNAME *)csound->Calloc(csound, sizeof(INSTRNAME));
    inm2->instno = insno;
    inm2->name = (char *) inm; /* hack */
    inm_head = cs_hash_table_get(csound, engineState->instrumentNames,
                                 (char *)INSTR_NAME_FIRST);

    if (inm_head == NULL) {
      cs_hash_table_put(csound, engineState->instrumentNames,
                        (char *)INSTR_NAME_FIRST, inm2);
    } else {
      while (inm_head->next != NULL) {
        inm_head = inm_head->next;
      }
      inm_head->next = inm2;
    }
  }

  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER) && engineState == &csound->engineState)
    csound->Message(csound, "named instr name = \"%s\", txtp = %p,\n", s,
                    (void *)ip);
  return CSOUND_SUCCESS;
}

/**
   assign instrument numbers to all named instruments
*/
void named_instr_assign_numbers(CSOUND *csound,
                                ENGINE_STATE *engineState) {
  INSTRNAME *inm, *inm2, *inm_first;
  int32_t num = 0, inum, insno_priority = 0;

  if (!engineState->instrumentNames)
    return; /* no named instruments */
  inm_first = cs_hash_table_get(csound, engineState->instrumentNames,
                                (char *)INSTR_NAME_FIRST);

  while (--insno_priority > -3) {
    for (inm = inm_first; inm; inm = inm->next) {
      INSTRNAME *temp = (INSTRNAME *)inm->name;
      int32_t no = 0;
      if ((int)inm->instno != insno_priority)
        continue;
      no = named_instr_find(csound, temp->name);

      if (no == 0) {
        /* find an unused number and use it */
        /* VL, start from instr 1 */
        num = 1;
        /* check both this state & current state */
        while ((num <= engineState->maxinsno &&
                engineState->instrtxtp[num] != NULL) ||
               (num <= csound->engineState.maxinsno &&
                csound->engineState.instrtxtp[num] != NULL))
          num++;

        /* we may need to expand the instrument array */
        ensure_instrtxtp_capacity(csound, engineState, num);
        inum = num;

      } else {
        inum = no; // else use existing number
        ensure_instrtxtp_capacity(csound, engineState, inum);
      }
      /* hack: "name" actually points to the corresponding INSTRNAME */
      inm2 = (INSTRNAME *)(inm->name); /* entry in the table */

      inm2->instno = (int32)inum;
      engineState->instrtxtp[inum] = inm2->ip;
      if (UNLIKELY((csoundGetDebug(csound) & DEBUG_COMPILER) || (csound->oparms->msglevel > 0)))
        csound->Message(csound, Str("instr %s uses instrument number %d\n"),
                        inm2->name, inum);
    }
  }
  /* clear temporary chains */
  inm = inm_first;
  while (inm) {
    INSTRNAME *nxtinm = inm->next;
    csound->Free(csound, inm);
    inm = nxtinm;
  }
  cs_hash_table_remove_owned(csound, engineState->instrumentNames,
                             INSTR_NAME_FIRST);
}

/** unlink it from instrument chain and
    NULL any references in the instrtxt list
*/
static void unlink_instrtxt(CSOUND *csound, INSTRTXT *instrtxt,ENGINE_STATE  *engineState) {
  INSTRTXT *ip = &(engineState->instxtanchor);
  INSTRTXT *prv = ip;
  int i;
  while ((ip = ip->nxtinstxt) != NULL) { /* unlink */
    if(ip == instrtxt) {
      if(csoundGetDebug(csound) & DEBUG_COMPILER)
        csoundMessage(csound, "unlink %p\n", instrtxt);
      prv->nxtinstxt = ip->nxtinstxt;
    }
    prv = ip;
  }
  for (i = 0; i <= engineState->maxinsno; i++) {
    /* check for duplicate numbers and NULL them */
    if (engineState->instrtxtp[i] == instrtxt) {
      engineState->instrtxtp[i] = NULL;
    }
  }
}

/**
   Insert INSTRTXT into an engineState list of INSTRTXT's,
   checking to see if number is greater than number of pointers currently
   allocated and if so expand pool of instruments
*/
static void insert_instrtxt(CSOUND *csound, INSTRTXT *instrtxt,
                            int32 instrNum, ENGINE_STATE *engineState,
                            int32_t merge) {
  instrtxt->instance = instrtxt->act_instance = instrtxt->lst_instance = NULL;
  ((COMPILED_INSTR *)instrtxt)->live_instances = NULL;

  if (UNLIKELY(instrNum >= engineState->maxinsno)) {
    int32_t maxinsno = engineState->maxinsno;
    /* expand */
    while (instrNum >= maxinsno)
      maxinsno += MAXINSNO;
    resize_instrtxtp(csound, engineState, maxinsno, engineState->maxopcno);
  }

  if (!csound->oparms->redef && !merge &&
      engineState->instrtxtp[instrNum] != NULL) {
    synterr(csound, Str("instr %d redefinition not allowed.\n"),
            instrNum);
    return;
  }

  if (UNLIKELY(engineState->instrtxtp[instrNum] != NULL)) {
    if(!merge) {
      // redefinition in the same compilation
      INSTRTXT *for_deletion = engineState->instrtxtp[instrNum];
      if(csoundGetDebug(csound) & DEBUG_COMPILER)
        csoundMessage(csound, "delete instrument %d of %d: %p \n",
                      instrNum, engineState->maxinsno,
                      engineState->instrtxtp[instrNum]);
      unlink_instrtxt(csound, for_deletion, engineState);
      free_instrtxt(csound, for_deletion);
    }
    else {
      instrtxt->isNew = 1;
      /* redefinition of a previous compilation */
      if(csoundGetDebug(csound) & DEBUG_COMPILER)
        csoundMessage(csound, Str("instr %" PRIi32 " redefined, "
                                  "replacing previous definition\n"), instrNum);
      /* inherit maxalloc flag */
      instrtxt->maxalloc = engineState->instrtxtp[instrNum]->maxalloc;

      /* here we should move the old instrument definition into a deadpool
         which will be checked for active instances and freed when there are no
         further ones
      */
      replace_definition(csound, engineState, instrNum, instrtxt);
    }
  }
  set_definition(csound, engineState, instrNum, instrtxt);
  if(csound->GetDebug(csound) & DEBUG_COMPILER)
    csound->Message(csound, "instrument %d of %d: %p \n",
                    instrNum, engineState->maxinsno, instrtxt);
}

static void insert_opcodes(CSOUND *csound, OPCODINFO *opcodeInfo,
                           ENGINE_STATE *engineState) {
  /* Registrations are prepended. Keep assigned slots, including those
     reserved for parses whose bodies have not yet been merged. */
  int32_t last = engineState->maxinsno;
  for (OPCODINFO *inm = opcodeInfo; inm != NULL; inm = inm->prv)
    if (inm->instno > last) last = inm->instno;

  for (OPCODINFO *inm = opcodeInfo; inm != NULL; inm = inm->prv) {
    /* New registrations start at zero. Only growth of the numbered
       instruments can displace a UDO that already has a slot. */
    if (inm->instno <= engineState->maxinsno) {
      int32_t num = ++last;
      if (UNLIKELY(num > engineState->maxopcno))
        resize_instrtxtp(csound, engineState, engineState->maxinsno,
                         num + MAXINSNO - 1);
      if (inm->ip != NULL) {
        for (INSDS *ip = inm->ip->instance; ip != NULL; ip = ip->nxtinstance)
          ip->insno = (int16_t) num;
      }
      ATOMIC_SET(inm->instno, num);
    }
    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
      csound->Message(csound, Str("UDO INSTR NUM: %d\n"), inm->instno);
    /* A previously reserved slot can now have a body. */
    if (engineState->instrtxtp[inm->instno] != inm->ip)
      set_definition(csound, engineState, inm->instno, inm->ip);
  }
}

/* The list only grows, at this end, as other threads parse. */
static OPCODINFO *newest_udo(CSOUND *csound) {
  int32_t state = live_tables_lock(csound);
  OPCODINFO *info = csound->opcodeInfo;
  live_tables_unlock(csound, state);
  return info;
}

/**
 * Search a linked list of OPCODINFO for a UDO matching name and signature.
 * Prefers one from the caller's own parse: another thread may have parsed the
 * same definition since, to compile a body of its own.
 * Returns the matching OPCODINFO or NULL if not found.
 */
static OPCODINFO *find_opcode_info(CSOUND *csound, OPCODINFO *infoList,
                                   const TYPE_TABLE *typeTable, char *opname,
                                   char *outargs, char *inargs) {
  OPCODINFO *opinfo = infoList, *newest = NULL;
  if (UNLIKELY(opinfo == NULL)) {
    csound->Message(csound, Str("!!! opcodeInfo is NULL !!!\n"));
    return NULL;
  }

  while (opinfo != NULL) {
    if (UNLIKELY(strcmp(opinfo->name, opname) == 0 &&
                 inargs_match(LOAD_LINK(opinfo->intypes), inargs) == 0 &&
                 strcmp(LOAD_LINK(opinfo->outtypes), outargs) == 0)) {
      /* A concurrent definition may claim a forward declaration. */
      if (ATOMIC_GET(opinfo->parse) == typeTable->parse) return opinfo;
      if (newest == NULL) newest = opinfo;
    }
    opinfo = opinfo->prv; /* Move on: JPff suggestion */
  }

  return newest;
}

static void varpool_merge(CSOUND *csound, ENGINE_STATE *current_state,
                          CS_VAR_POOL *varPool) {
  int32_t count = 0;

  // Check for null or corrupted pointers to prevent segfault
  if (current_state == NULL || varPool == NULL ||
      current_state->varPool == NULL ||
      (uintptr_t)current_state->varPool < 0x1000) {  // Detect corrupted small addresses
    csoundDie(csound, Str("varpool_merge: pool corruption detected (current_state=%p, varPool=%p, current_state->varPool=%p)\n"),
              current_state, varPool, current_state ? current_state->varPool : NULL);
  }

  CS_VARIABLE *gVar = varPool->head;
  while (gVar != NULL) {
    CS_VARIABLE *var;
    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
      csound->Message(csound, Str(" merging %p %d) %s:%s\n"), gVar, count,
                      gVar->varName, gVar->varType->varTypeName);
    var = csoundFindVariableWithName(csound, current_state->varPool,
                                     gVar->varName);
    if (gVar->varType != &CS_VAR_TYPE_OPCODEREF && var != NULL &&
        var->varType == &CS_VAR_TYPE_OPCODEREF) {
      /* An instrument or a variable shadows the OpcodeDef a parser created for
         the same name: this one, or another since. Add it so that the hash
         publishes it instead of the opcode. */
      ARRAY_VAR_INIT varInit;
      varInit.dimensions = gVar->dimensions;
      varInit.type = gVar->subType;
      var = csoundCreateVariable(csound, csound->typePool,
                                 (void *) gVar->varType,
                                 gVar->varName, &varInit);
      var->memBlock = gVar->memBlock;
      csoundAddVariable(csound, current_state->varPool, var);
      opcode_def_namespace_changed(csound, gVar->varName);
      if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
        csound->Message(csound, Str(" shadowing %p %d) %s:%s\n"), var, count,
                        gVar->varName, gVar->varType->varTypeName);
      gVar = gVar->next;
    } else if (gVar->varType == &CS_VAR_TYPE_OPCODEREF && var != NULL &&
               var->varType != &CS_VAR_TYPE_OPCODEREF) {
      /* The parser's OpcodeDef is still in the linked list, but the hash now
         holds an instrument or a variable with the same name.
         Publish the current definition instead of the stale OpcodeDef. */
      opcode_def_namespace_changed(csound, gVar->varName);
      if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
        csound->Message(csound, Str(" skipping stale %p %d) %s:%s\n"), gVar,
                        count, gVar->varName, gVar->varType->varTypeName);
      gVar = gVar->next;
    } else if (var == NULL) {
      ARRAY_VAR_INIT varInit;
      varInit.dimensions = gVar->dimensions;
      varInit.type = gVar->subType;
      var = csoundCreateVariable(csound, csound->typePool,
                                 (void *) gVar->varType,
                                 gVar->varName, &varInit);
      /* memory has already been allocated, so we just point to it */
      /* when disposing of the engineState global vars, we do not
         delete the memBlock */
      var->memBlock = gVar->memBlock;
      csoundAddVariable(csound, current_state->varPool, var);
      if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
        csound->Message(csound, Str(" adding %p %d) %s:%s\n"), var, count,
                        gVar->varName, gVar->varType->varTypeName);
      gVar = gVar->next;
    } else {
      /* Variable already present; do not free here.
         Let csoundFreeVarPool clean up when disposing engineState. */
      gVar = gVar->next;
    }
  }
}

/* An array may change its number of dimensions, as giA[][] after giA[] does,
   unless it is declared with a type: the rule of add_arg(). */
static int32_t array_dimensions_conflict(const TYPE_TABLE *typeTable,
                                         const CS_VARIABLE *live,
                                         const CS_VARIABLE *var) {
  if (var->varType != &CS_VAR_TYPE_ARRAY || live->dimensions == var->dimensions)
    return 0;
  for (const CONS_CELL *cell = typeTable->typedArrays; cell != NULL;
       cell = cell->next) {
    if (cell->value == var) return 1;
  }
  return 0;
}

static char *variable_type_name(CSOUND *csound, const CS_VARIABLE *var) {
  return csoundFormatTypeName(
    csound, var->subType ? var->subType->varTypeName : var->varType->varTypeName,
    var->dimensions);
}

/* Whether a global of this compilation has the name of one in service, and
   another type. The parser refuses that, but could not see the other if it was
   merged since: the instruments here would then use its memory as theirs. */
static int32_t globals_conflict(CSOUND *csound, const ENGINE_STATE *state,
                                const TYPE_TABLE *typeTable) {
  int32_t conflict = 0;
  for (const CS_VARIABLE *var = state->varPool->head; var != NULL;
       var = var->next) {
    const CS_VARIABLE *live = csoundFindVariableWithName(
      csound, csound->engineState.varPool, var->varName);
    /* varpool_merge() has the variable shadow an opcode, in service or earlier
       in this orchestra */
    if (live == NULL || live->varType == &CS_VAR_TYPE_OPCODEREF ||
        csoundFindVariableWithName(csound, state->varPool, var->varName) != var ||
        (live->varType == var->varType && live->subType == var->subType &&
         !array_dimensions_conflict(typeTable, live, var)))
      continue;
    char *type = variable_type_name(csound, var);
    char *liveType = variable_type_name(csound, live);
    csound->ErrorMsg(csound, Str("global variable %s is of type %s, but was "
                                 "defined as %s since: orchestra not merged\n"),
                     var->varName, type, liveType);
    csound->Free(csound, type);
    csound->Free(csound, liveType);
    conflict = 1;
  }
  return conflict;
}

/* An argument that has to be looked up in the live engine. */
typedef struct {
  INSTRTXT *instrument;
  ARG *arg;
  char *name;
#ifdef USE_JIT
  ARG expected;           /* what the JIT took it to be */
  const CS_TYPE *type;    /* of a global in that */
  CS_VAR_MEM number;      /* and of a constant, the value */
#endif
} LIVE_ARG;

/* The argument lists of one opcode. */
typedef struct {
  INSTRTXT *instrument;
  TEXT *text;
  ARG *outArgs, *inArgs;
} PREPARED_ARGS;

/* The state of a compilation that will be merged into a live engine, which is
   any but the first. The merge can hold up the performance, so the work that
   needs nothing from the live engine is done before it and kept here. */
typedef struct {
  ENGINE_STATE state; /* first: the compiler and the merge pass this around */
  PREPARED_ARGS *prepared;
  size_t preparedCount;
  LIVE_ARG *liveArgs;
  size_t liveArgCount;
#ifdef USE_JIT
  JIT_AHEAD **code; /* for each instrument, in the order of their list */
  size_t codeCount;
#endif
  UDO_RATES udoRates;
} LATER_COMPILE;

typedef struct instrument_reference {
  INSTREF *destination;
  INSTRTXT *instrument;
  char *name;
  struct instrument_reference *next;
} INSTR_REFERENCE;

static void stage_instr_reference(CSOUND *csound, ENGINE_STATE *state,
                                  INSTREF *destination, INSTRTXT *instrument,
                                  const char *name) {
  INSTR_REFERENCE *reference = state->instrumentRefs;
  while (reference != NULL && reference->destination != destination)
    reference = reference->next;
  if (reference == NULL) {
    reference = csound->Calloc(csound, sizeof(*reference));
    reference->destination = destination;
    reference->name = csoundStrdup(csound, name);
    reference->next = state->instrumentRefs;
    state->instrumentRefs = reference;
  }
  reference->instrument = instrument;
}

static void bind_instr_variable(CSOUND *csound, ENGINE_STATE *state,
                                CS_VAR_POOL *pool, INSTRTXT *instrument,
                                const char *name) {
  CS_VARIABLE *variable = NULL;
  if (state->varPool != NULL) {
    variable = csoundFindVariableWithName(csound, state->varPool, name);
  }
  if (variable == NULL && pool != NULL && pool != state->varPool) {
    variable = csoundFindVariableWithName(csound, pool, name);
  }
  if (variable == NULL) return;
  if (variable->varType == &CS_VAR_TYPE_INSTR) {
    stage_instr_reference(csound, state,
                          (INSTREF *) &variable->memBlock->value, instrument,
                          name);
    return;
  }
  csound->Warning(csound,
                  Str("instr %s: cannot bind :InstrDef because %s is already"
                      " a :%s; refer to the instrument by string name \"%s\""
                      " instead\n"),
                  name, name,
                  variable->varType != NULL ?
                    variable->varType->varTypeName : "unknown",
                  name);
}

static void finish_instr_references(CSOUND *csound, ENGINE_STATE *state,
                                    int32_t publish) {
  INSTR_REFERENCE *reference = state->instrumentRefs;
  while (reference != NULL) {
    INSTR_REFERENCE *next = reference->next;
    if (publish) {
      ENGINE_STATE *live = &csound->engineState;
      /* of the numbers of a shared definition, the name's own */
      int32_t number =
        (int32_t) named_instr_find_in_engine(csound, reference->name, live);
      if (number <= 0 || number > live->maxinsno ||
          live->instrtxtp[number] != reference->instrument)
        number = 0;
      while (number <= live->maxinsno &&
             live->instrtxtp[number] != reference->instrument) number++;
      PUBLISH(reference->destination->instr, reference->instrument);
      if (!reference->destination->readonly)
        reference->destination->readonly = 1;
      /* A performance may be copying the reference, but it schedules by this
         number alone: it sees no retired template and no resized table. */
      ATOMIC_SET(reference->destination->number, number);
    }
    csound->Free(csound, reference->name);
    csound->Free(csound, reference);
    reference = next;
  }
  state->instrumentRefs = NULL;
}

/**
   Merge a new engineState into csound->engineState
   1) Add to stringPool, constantsPool and varPool (globals)
   2) Add to opinfo and UDOs
   3) Call insert_instrtxt() on csound->engineState for each new instrument
   4) Call finish_templates() to connect the arguments of the new instruments
   5) patch up nxtinstxt order
*/
static int32_t enginestate_merge(CSOUND *csound, ENGINE_STATE *engineState) {
  int32_t i, end = engineState->maxinsno;
  ENGINE_STATE *current_state = &csound->engineState;
  INSTRTXT *current;
  int32_t raised;
  int32_t tables = live_tables_lock(csound);
  cs_hash_table_merge(csound, current_state->constantsPool,
                      engineState->constantsPool);
  live_tables_unlock(csound, tables);
  varpool_merge(csound, current_state, engineState->varPool);
  /* An instr 0 replaced before it ran - a compilation's before the start -
     waits for the start, which runs every compilation's global code in
     order (init0_pending). */
  if (current_state->instrtxtp[0] != NULL &&
      current_state->instrtxtp[0]->instance == NULL)
    instr0_wait(csound, current_state->instrtxtp[0]);
  move_shared_numbers(csound, current_state, engineState);
  /* merge opcodinfo */
  insert_instrtxt(csound, engineState->instrtxtp[0], 0, current_state, 1);
  csound->instr0 = engineState->instrtxtp[0];
  for (i = 1; i <= end; i++) {
    current = engineState->instrtxtp[i];
    if (current != NULL) {
      if (current->insname == NULL) {
        if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
          csound->Message(csound, Str("merging instr %d\n"), i);
        /* a first attempt at this merge is to make it use
           insert_instrtxt again */
        /* insert instrument in current engine */
        insert_instrtxt(csound, current, i, current_state, 1);
      } else {
        if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
          csound->Message(csound, Str("merging named instr %s\n"),
                          current->insname);
        /* allocate a named_instr string in the current engine */
        /* find the assigned number in the engineState and use it for
           the current engine */
        int32 nnum =
          named_instr_find_in_engine(csound, current->insname, engineState);
        if (i == nnum) {
          named_instr_alloc(csound, current->insname, current, nnum,
                            current_state, 1);
          ensure_instrtxtp_capacity(csound, current_state, i);
          /* place it in the corresponding slot */
          set_definition(csound, current_state, i, current);
        } else if (i > current_state->maxinsno ||
                   current_state->instrtxtp[i] != current) {
          insert_instrtxt(csound, current, i, current_state, 1);
        }
      }
    }
  }

  raised = publish_udos(csound, engineState,
                        &((LATER_COMPILE *)engineState)->udoRates);

  /* inserts after all instruments are merged so
     that we get the correct number */
  OPCODINFO *opcodes = newest_udo(csound);
  insert_opcodes(csound, opcodes, current_state);
  /* connect the ARGs prepare_templates() made before the merge */
  finish_templates(csound, engineState, current_state);
  /* The chain still contains just this merge's definitions. */
  raised |= csound_publish_latest_udos(csound,
                                       engineState->instxtanchor.nxtinstxt);
  end = current_state->maxinsno;
  if (raised) raise_udo_callers(csound);
#if defined(HAVE_ATOMIC_BUILTIN) && !defined(MSVC)
  /* All replacement entries and UDO rates are ready. One release fence
     before the pointer stores pairs with each acquire in text_entry(). */
  __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
#ifdef USE_JIT
  const int32_t compiles = 1; /* it needs the entries that new notes get */
#else
  const int32_t compiles = 0;
#endif
  if (!raised || compiles) {
    /* a UDO may have got a performance pass since these were parsed */
    for (current = engineState->instxtanchor.nxtinstxt; current != NULL;
         current = current->nxtinstxt)
      restore_perf_getters(current);
  }
#ifdef USE_JIT
  adopt_code(csound, engineState);
  jit_plan(csound, engineState->instxtanchor.nxtinstxt);
#endif
  /* now we need to patch up instr order */
  {
    INSTRTXT sentinel;
    INSTRTXT *prev = &(current_state->instxtanchor);
    for (i = 0; i <= end; i++) {
      current = current_state->instrtxtp[i];
      if (current != NULL) {
        current->nxtinstxt = &sentinel;
      }
    }
    for (i = 0; i <= end; i++) {
      current = current_state->instrtxtp[i];
      if (current == NULL || current->nxtinstxt != &sentinel)
        continue;
      if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
        csound->Message(csound, "instr %d:%p\n", i, current);
      /* The same definition can have several instrument numbers. */
      if (raised) restore_perf_getters(current);
      current->nxtinstxt = NULL;
      prev->nxtinstxt = current;
      prev = current;
    }
    /* Preserve the traversal order used by free_inactive_instances():
       numbered instruments first, then UDOs in registration list order. */
    for (OPCODINFO *info = opcodes; info != NULL; info = info->prv) {
      if (info->ip == NULL) continue;
      if (raised) restore_perf_getters(info->ip);
      prev->nxtinstxt = info->ip;
      prev = info->ip;
    }
    prev->nxtinstxt = NULL;
  }
  finish_instr_references(csound, engineState, 1);
  named_instr_publish_numbers(csound);
  if (csound->oparms->numThreads > 1) {
    PERF_ATOMIC_ADD(csound->dag_changed, 1);
  }

  // VL 23-09-2022
  // At the moment, instr0 can't be freed anywhere because it may hold state
  // that is referred to elsewhere by instrument instances.
  // something to consider in 7.*
  return 0;
}

static int32_t enginestate_free(CSOUND *csound, ENGINE_STATE *engineState) {
  discard_prepared(csound, engineState);
  cs_hash_table_free(csound, engineState->constantsPool);
  csoundFreeVarPool(csound, engineState->varPool);
  if (engineState->instrumentNames != NULL) {
    CONS_CELL *values =
      cs_hash_table_values(csound, engineState->instrumentNames);
    CONS_CELL *head = values;
    while (values != NULL) {
      INSTRNAME *inm = (INSTRNAME *)values->value;
      if (inm != NULL) {
        csound->Free(csound, inm->name);
        csound->Free(csound, inm);
      }
      values = values->next;
    }
    cs_cons_free(csound, head);
    cs_hash_table_free(csound, engineState->instrumentNames);
  }
  csound->Free(csound, engineState->instrtxtp);
  csound->Free(csound, engineState);
  return 0;
}

static void free_typetable(CSOUND *csound, TYPE_TABLE *typeTable) {
  if (typeTable->retainedStructs != NULL) {
    cs_cons_free(csound, typeTable->retainedStructs);
    typeTable->retainedStructs = NULL;
  }
  if (typeTable->retainedInstrs != NULL) {
    cs_cons_free(csound, typeTable->retainedInstrs);
    typeTable->retainedInstrs = NULL;
  }
  if (typeTable->foundInstrs != NULL)
    csoundFreeParserVarPool(csound, typeTable->foundInstrs);
  cs_cons_free(csound, typeTable->typedArrays);
  cs_cons_free_complete(csound, typeTable->labelList);
  csound->Free(csound, typeTable);
}

static void discard_compile_var_pool(CSOUND *csound, CS_VAR_POOL *pool) {
  CS_VARIABLE *variable = pool->head;
  while (variable != NULL) {
    CS_VARIABLE *next = variable->next;
    if (variable->memBlock != NULL) {
      if (variable->varType->freeVariableMemory != NULL)
        variable->varType->freeVariableMemory(csound,
                                              &variable->memBlock->value);
      csound->Free(csound, variable->memBlock);
    }
    csound->Free(csound, variable->varName);
    csound->Free(csound, variable);
    variable = next;
  }
  /* The list also owns variables shadowed by later entries in the table. */
  cs_hash_table_free(csound, pool->table);
  csound->Free(csound, pool);
}

static void discard_instr_chain(CSOUND *csound, INSTRTXT *instrument) {
  while (instrument != NULL) {
    INSTRTXT *next = instrument->nxtinstxt;
    OPTXT *opcode = (OPTXT *)instrument;
    /* Rejected unmerged templates have no instances or prepared ARG lists. */
    while (opcode != NULL) {
      OPTXT *nextOpcode = opcode->nxtop;
      csound->Free(csound, opcode->t.inlist);
      csound->Free(csound, opcode->t.outlist);
      if (opcode != (OPTXT *)instrument) csound->Free(csound, opcode);
      opcode = nextOpcode;
    }
    if (instrument->varPool != NULL)
      discard_compile_var_pool(csound, instrument->varPool);
    csound->Free(csound, instrument->insname);
    free_instr_template(csound, instrument);
    instrument = next;
  }
}

static void discard_instrument_names(CSOUND *csound, ENGINE_STATE *state) {
  if (state->instrumentNames != NULL) {
    INSTRNAME *name = cs_hash_table_get(csound, state->instrumentNames,
                                        (char *)INSTR_NAME_FIRST);
    /* named_instr_alloc(merge=0) stores a separately allocated INSTRNAME in
       each wrapper's name field. This chain still owns all entries before
       named_instr_assign_numbers, including ones replaced in the hash table. */
    while (name != NULL) {
      INSTRNAME *next = name->next;
      INSTRNAME *entry = (INSTRNAME *)name->name;
      csound->Free(csound, entry->name);
      csound->Free(csound, entry);
      csound->Free(csound, name);
      name = next;
    }
    cs_hash_table_free(csound, state->instrumentNames);
    state->instrumentNames = NULL;
  }
}

static void discard_compile_state(CSOUND *csound, ENGINE_STATE *state) {
  finish_instr_references(csound, state, 0);
  discard_prepared(csound, state);
  discard_instr_chain(csound, state->instxtanchor.nxtinstxt);
  discard_instrument_names(csound, state);
  cs_hash_table_mfree_complete(csound, state->constantsPool);
  discard_compile_var_pool(csound, state->varPool);
  csound->Free(csound, state->instrtxtp);
  csound->Free(csound, state);
}

static char *node2string(int32_t type) {
  /* Add new nodes here as necessary -- JPff */
  switch (type) {
  default:
    return "??";
  }
}

/* Check the body that a new note will run. An older entry can keep its
   performance callback for held notes even after a newer body is init-only. */
static int32_t udo_rates_conflict(CSOUND *csound, const UDO_RATES *rates) {
  for (CONS_CELL *cell = rates->requiresPerf; cell != NULL; cell = cell->next) {
    const TEXT *call = cell->value;
    OPCODINFO *udo = udo_called_definition(call->oentry);
    const UDO_RATE *own = find_udo_rate(rates, udo->oentry);
    if ((own != NULL ? own->perf : entry_perf(udo->latest->oentry)) == NULL) {
      csound->ErrorMsg(csound, Str("UDO %s is now init-only and cannot take a "
                                   "performance-only array read, line %d: "
                                   "orchestra not merged\n"), udo->name, call->linenum);
      return 1;
    }
  }
  return 0;
}

static int32_t merge_engine_state(CSOUND *csound, ENGINE_STATE *engineState,
                                  TYPE_TABLE *typetable) {
  int32_t result = CSOUND_SUCCESS;
  /* The compilation owns the struct types it defined until here. In service
     they stay for good. If it is refused, they go unless another has them, so
     that a corrected definition can take the name. */
  UDO_RATES *rates = &((LATER_COMPILE *)engineState)->udoRates;
  /* A dependency may have changed while this compilation was queued.
     Reclassify before publishing any part of the edit. */
  classify_udo_rates(csound, engineState, rates);
  if (UNLIKELY(globals_conflict(csound, engineState, typetable) ||
               udo_rates_conflict(csound, rates))) {
    discard_compile_state(csound, engineState);
    release_provisional_structs(csound, &typetable->retainedStructs);
    result = CSOUND_ERROR;
  } else {
    commit_provisional_structs(csound, &typetable->retainedStructs);
    /* Give the named instruments their numbers only now: another compilation
       could merge between the two and take the same ones. */
    named_instr_assign_numbers(csound, engineState);
    enginestate_merge(csound, engineState);
    enginestate_free(csound, engineState);
  }
  free_typetable(csound, typetable);
  return result;
}

static void run_merged_global_init(CSOUND *csound) {
  OPDS *ids = csound->ids; /* a note may be compiling this */
  /* run global i-time code, which before the start waits for it */
  if (engine_status(csound) & CS_STATE_COMP)
    init0(csound);
  csound->ids = ids;
}

/** Merge and Dispose of engine state and type table,
    and run global i-time code. A jump gives back the locks before it sends
    what was said under them, and lands here.
*/
int32_t merge_state(CSOUND *csound, ENGINE_STATE *engineState,
                    TYPE_TABLE *typetable) {
  INIT_LANDING landing;
  TABLES_HOLD hold;
  volatile int32_t result = CSOUND_SUCCESS;
  int32_t landed = init_landing_push(csound, &landing);
  if (!landed || setjmp(landing.target) == 0) {
    compile_tables_lock(csound, &hold);
#ifdef PARCS
    if (csound->oparms->numThreads > 1)
      (void)dag_publish_active_snapshot_locked(csound);
#endif
    result = merge_engine_state(csound, engineState, typetable);
    if (result == CSOUND_SUCCESS)
      run_merged_global_init(csound);
    compile_tables_unlock(&hold);
  }
  if (landed)
    init_landing_pop(&landing);
  return result;
}

int32_t merge_state_realtime(CSOUND *csound, ENGINE_STATE *engineState,
                             TYPE_TABLE *typetable) {
  INIT_LANDING landing;
  TABLES_HOLD hold;
  volatile int32_t result = CSOUND_SUCCESS;
  int32_t landed = init_landing_push(csound, &landing);
  if (!landed || setjmp(landing.target) == 0) {
    /* Arbitrary global opcodes may fail while holding their own locks. The
       hold keeps a WASI worker from recovering those errors by jumping out of
       a partly merged engine. */
    compile_tables_lock(csound, &hold);
    /* Keep the init-lock-before-allocation-lock order used by realtime init. */
    csoundSpinLock(&csound->alloc_spinlock);
    hold.alloc = 1;
#ifdef PARCS
    if (csound->oparms->numThreads > 1)
      (void)dag_publish_active_snapshot_locked(csound);
#endif
    result = merge_engine_state(csound, engineState, typetable);
    hold.alloc = 0;
    csoundSpinUnLock(&csound->alloc_spinlock);
    /* Global i-time opcodes may acquire the allocation lock themselves. */
    if (result == CSOUND_SUCCESS)
      run_merged_global_init(csound);
    compile_tables_unlock(&hold);
  }
  if (landed)
    init_landing_pop(&landing);
  return result;
}

typedef struct init_getter_use {
  TEXT *text;
  OENTRY *initEntry;
  int32_t uses;
  int32_t blocked;
  struct init_getter_use *next;
} INIT_GETTER_USE;

/* A generated getter may outlive expression lowering's provisional UDO rates.
   Keep its init copy, but omit performance copies when every value consumer
   runs only at init. User variables, xout wiring, and two-phase consumers keep
   their existing schedules. Repeating this pass lets a final init-only array
   lookup establish the phase of preceding member getters. */
static int32_t specialize_init_getters(CSOUND *csound,
                                       ENGINE_STATE *engineState,
                                       const UDO_RATES *rates) {
  INSTRTXT *instrument;
  int32_t changed = 0;

  for (instrument = engineState->instxtanchor.nxtinstxt;
       instrument != NULL; instrument = instrument->nxtinstxt) {
    CS_HASH_TABLE *getters = NULL;
    CS_HASH_TABLE *perfValues = NULL;
    INIT_GETTER_USE *head = NULL;
    INIT_GETTER_USE *use;
    OPTXT *op;

    for (op = instrument->nxtop; op != NULL; op = op->nxtop) {
      TEXT *text = &op->t;
      OENTRY *entry = text->oentry;
      OENTRY *initEntry;
      CS_VARIABLE *variable;
      const char *name;
      if (entry == NULL || entry->init == NULL || entry_perf(entry) == NULL ||
          text->outlist == NULL || text->outlist->count != 1 ||
          text->outlist->arg[0][0] != '#') continue;
      name = entry->opname;
      if (!strcmp(name, "##member_get") ||
          !strncmp(name, "##member_get.", 13)) {
        initEntry = find_opcode(csound, "##member_get_init");
      }
      /* ##array_get_init reads an ARRAYDAT: only a built-in array getter
         may be swapped for it, never a type's own [] entry. */
      else if (!strncmp(name, "##array_get.", 12) &&
               entry->intypes != NULL && strstr(entry->intypes, "[]")) {
        initEntry = find_opcode(csound, "##array_get_init");
      }
      else continue;
      variable = csoundFindVariableWithName(csound, instrument->varPool,
                                             text->outlist->arg[0]);
      /* An init consumer does not change the declared rate of numeric,
         audio, boolean, or spectral results, including array elements. */
      if (variable == NULL || variable_has_perf_type(variable)) continue;
      if (getters == NULL) getters = cs_hash_table_create(csound);
      use = csound->Calloc(csound, sizeof(INIT_GETTER_USE));
      use->text = text;
      use->initEntry = initEntry;
      use->next = head;
      head = use;
      cs_hash_table_put(csound, getters, text->outlist->arg[0], use);
    }
    if (getters == NULL) continue;

    for (op = instrument->nxtop; op != NULL; op = op->nxtop) {
      TEXT *text = &op->t;
      OENTRY *entry = text->oentry;
      int32_t unavailable;
      int32_t getter;
      int32_t i;
      if (entry == NULL) continue;
      unavailable = entry->init == NULL;
      getter = !strncmp(entry->opname, "##array_get", 11) ||
               !strncmp(entry->opname, "##member_get", 12);
      if (text->inlist != NULL) {
        for (i = 0; i < text->inlist->count; i++) {
          char *name = text->inlist->arg[i];
          use = cs_hash_table_get(csound, getters, name);
          if (use != NULL) {
            use->uses++;
            if (!opcode_is_init_only_value_consumer(entry, rates))
              use->blocked = 1;
          }
          if (getter && perfValues != NULL &&
              cs_hash_table_get(csound, perfValues, name) != NULL) {
            unavailable = 1;
          }
        }
      }
      if (text->outlist != NULL) {
        for (i = 0; i < text->outlist->count; i++) {
          char *name = text->outlist->arg[i];
          use = cs_hash_table_get(csound, getters, name);
          if (use != NULL && (use->text != text || unavailable)) {
            use->blocked = 1;
          }
          /* A getter fed by a performance-only temporary has no init value.
             Preserve it, including the later struct-read diagnostic. */
          if (unavailable && name[0] == '#') {
            if (perfValues == NULL) perfValues = cs_hash_table_create(csound);
            cs_hash_table_put(csound, perfValues, name, text);
          }
        }
      }
    }
    while (head != NULL) {
      use = head;
      head = use->next;
      if (use->uses > 0 && !use->blocked) {
        use->text->oentry = use->initEntry;
        use->text->opcod = strsav_string(csound, engineState,
                                         use->initEntry->opname);
        changed = 1;
      }
      csound->Free(csound, use);
    }
    cs_hash_table_free(csound, getters);
    if (perfValues != NULL) cs_hash_table_free(csound, perfValues);
  }
  return changed;
}

/**
 * Compile the given TREE node into structs

 In the the first compilation run, it:
 1) Uses the empty csound->engineState
 2) Creates instrument 0
 3) Creates other instruments and UDOs
 4) Runs instr_prep() and recalculateVarpool() for each instrument

 In any subsequent compilation run, it:
 1) Creates a new engineState
 2) instrument 0 is treated as a global i-time instrument, header constants
 are ignored.
 3) Creates other instruments
 4) Runs prepare_templates(), on the calling thread
 5) Calls enginestate_merge() and enginestate_free()

 async determines asynchronous operation of the
 merge stage.

 VL 20-12-12

 * ASSUMES: TREE has been validated prior to compilation
 */
static void print_instr(CSOUND *csound, INSTRTXT *tp, ENGINE_STATE *e);

/* The global code of the last compile on this thread. Another thread's may be
   in csound->instr0 by the time that this one asks. */
static ORC_THREAD_LOCAL INSTRTXT *compiled_global_code;

const INSTRTXT *last_compiled_global_code(void) { return compiled_global_code; }

int32_t csound_compile_tree(CSOUND *csound, TREE *root, int32_t async)
{
  INSTRTXT    *instrtxt = NULL;
  INSTRTXT    *ip = NULL;
  INSTRTXT    *prvinstxt;
  OPTXT       *bp;
  char        *opname;
  TREE * current = root;
  ENGINE_STATE *engineState;
  CS_VARIABLE* var;
  TYPE_TABLE* typeTable;
  CS_VAR_POOL *globalPool = csound->engineState.varPool;
  INSTRTXT *globalCode;
  UDO_RATES firstRates = {0}, *rates = &firstRates;

  if (current == NULL) {
    csound->Message(csound, Str("Error: root is NULL in csound_compile_tree\n"));
    return CSOUND_ERROR;
  }
  typeTable = (TYPE_TABLE*)current->markup;
  if (typeTable == NULL) {
    csound->Message(csound, Str("Error: missing TYPE_TABLE on AST root\n"));
    return CSOUND_ERROR;
  }

  root->markup = NULL; /* The compiler now owns the type table and global pools. */

  /* Advance past sentinel header node only if this node is the synthetic head
     created by the parser (type==0 and no value). If verify_tree returned a
     non-sentinel root (first real statement), do not skip it. */
  if (current && current->type == 0 && current->value == NULL) {
    current = current->next;
  }
  if (is_first_compile(csound)) {
    CS_VAR_POOL *oldGlobalPool = globalPool;
    engineState = &csound->engineState;

    // Validate typeTable->globalPool before assignment
    if (typeTable->globalPool == NULL || (uintptr_t)typeTable->globalPool < 0x1000) {
      csoundDie(csound, Str("ERROR: typeTable->globalPool pool corruption detected (%p)\n"), typeTable->globalPool);
    }

    engineState->varPool = typeTable->globalPool;
    // now we merge existing global variables (i.e. created by the parser)
    varpool_merge(csound, engineState, oldGlobalPool);
    if (oldGlobalPool != NULL && oldGlobalPool != engineState->varPool) {
      CS_VARIABLE *v = oldGlobalPool->head;
      while (v != NULL) {
        CS_VARIABLE *next = v->next;
        csound->Free(csound, v->varName);
        csound->Free(csound, v);
        v = next;
      }
      if (oldGlobalPool->table != NULL)
        cs_hash_table_free(csound, oldGlobalPool->table);
      csound->Free(csound, oldGlobalPool);
    }
    globalPool = engineState->varPool;
    csound->instr0 = globalCode = create_instrument0(csound, current, engineState,
                                        typeTable->instr0LocalPool);
    cs_hash_table_put_key(csound, engineState->stringPool, "\"\"");
    prvinstxt = &(engineState->instxtanchor);
    engineState->instrtxtp =
      (INSTRTXT **) csound->Calloc(csound, (1 + engineState->maxinsno)
                                   * sizeof(INSTRTXT*));
    prvinstxt = prvinstxt->nxtinstxt = csound->instr0;
    insert_instrtxt(csound, csound->instr0, 0, engineState,0);
    engineState->opcodeInfo = csound->opcodeInfo;
  }
  else {
    engineState = &((LATER_COMPILE *)
                    csound->Calloc(csound, sizeof(LATER_COMPILE)))->state;
    rates = &((LATER_COMPILE *)engineState)->udoRates;
    engineState->stringPool = csound->engineState.stringPool;
    engineState->constantsPool = cs_hash_table_create(csound);

    // Validate typeTable->globalPool before assignment
    if (typeTable->globalPool == NULL || (uintptr_t)typeTable->globalPool < 0x1000) {
      csoundDie(csound, Str("ERROR: typeTable->globalPool pool corruption detected (%p)\n"), typeTable->globalPool);
    }

    engineState->varPool = typeTable->globalPool;
    prvinstxt = &(engineState->instxtanchor);
    engineState->instrtxtp =
      (INSTRTXT **) csound->Calloc(csound, (1 + engineState->maxinsno) *
                                   sizeof(INSTRTXT*));
    /* VL: allowing global code to be evaluated in
       subsequent compilations */
    globalCode = create_global_instrument(csound, current, engineState,
                                         typeTable->instr0LocalPool);
    insert_instrtxt(csound, globalCode, 0, engineState, 1);
    engineState->opcodeInfo = newest_udo(csound);

    prvinstxt = prvinstxt->nxtinstxt = globalCode;
  }


  // allocate memory for global vars
  // if this variable already exists,
  // memory will be freed on merge.

  // Check for null or corrupted globalPool to prevent segfault
  if (typeTable->globalPool == NULL || (uintptr_t)typeTable->globalPool < 0x1000) {
    csoundDie(csound, Str("csound_compile_tree: pool corruption detected in globalPool (%p)\n"),
              typeTable->globalPool);
  }
  var = typeTable->globalPool->head;
  while(var != NULL) {
    // check if variable memory has not yet been allocated
    if(var->memBlock == NULL) {
      //  For audio variables, ensure we use the correct ksmps value
      // Global audio variables might have been created with wrong ksmps during compilation
      if (var->varType == &CS_VAR_TYPE_A && var->updateMemBlockSize != NULL) {
        var->updateMemBlockSize(csound, var);
      }

      size_t memSize = CS_VAR_TYPE_OFFSET + var->memBlockSize;
      CS_VAR_MEM* varMem = (CS_VAR_MEM*) csound->Calloc(csound, memSize);
      varMem->varType = var->varType;
      var->memBlock = varMem;
      if (var->initializeVariableMemory != NULL) {
        var->initializeVariableMemory(csound, var, &varMem->value);
      } else  memset(&varMem->value , 0, var->memBlockSize);

    }
    var = var->next;
  }


  while (current != NULL) {
    switch (current->type) {
    case T_ASSIGNMENT:
      if(csound->GetDebug(csound) > 99)
        csound->Message(csound, "Assignment found\n");
      break;
    case INSTR_TOKEN:
      if(csound->GetDebug(csound) > 99)
        print_tree(csound, "Instrument found\n", current);
      instrtxt = create_instrument(csound, current, engineState, typeTable);
      if (UNLIKELY(instrtxt == NULL)) {
        goto invalid;
      }
      prvinstxt = prvinstxt->nxtinstxt = instrtxt;

      /* Handle Inserting into CSOUND here by checking ids (name or
       * numbered) and using new insert_instrtxt?
       */
      TREE *p =  current->left;
      while (p) {
        if (p->left) {
          if (p->left->type == INTEGER_TOKEN) {
            int32 instrNum = (int32)p->left->value->value;
            insert_instrtxt(csound, instrtxt, instrNum, engineState,0);
          }
          else if (p->left->type == T_IDENT || p->left->type == T_PLUS_IDENT) {
            char *c;
            c = p->left->value->lexeme;
            if (UNLIKELY(!check_instr_name(c))) {
              synterr(csound, Str("invalid name for instrument: %s\n"), c);
            }
            csound->Free(csound, instrtxt->insname);
            instrtxt->insname = csound->Malloc(csound, strlen(c) + 1);
            strcpy(instrtxt->insname, c);
            // the parser has created a variable with the instrument name
            bind_instr_variable(csound, engineState,
                                csound->engineState.varPool, instrtxt, c);
          }
        } else {
          if (p->type == INTEGER_TOKEN) {
            insert_instrtxt(csound, instrtxt, p->value->value, engineState,
                            0);
          } else if (p->type == T_IDENT  || p->type == T_PLUS_IDENT) {
            int32 insno_priority = -1L;
            char *c;
            c = p->value->lexeme;
            if (UNLIKELY(p->type == T_PLUS_IDENT)) {
              insno_priority--;
            }
            if (UNLIKELY(!check_instr_name(c))) {
              synterr(csound, Str("invalid name for instrument: %s\n"), c);
            }

            if(named_instr_alloc(csound, c, instrtxt, insno_priority,
                                 engineState, 0) == 0) {
              csound->Free(csound, instrtxt->insname);
              instrtxt->insname = csound->Malloc(csound, strlen(c) + 1);
              strcpy(instrtxt->insname, c);

              // the parser has created a variable with the instrument name
              // in globalPool
              bind_instr_variable(csound, engineState, globalPool, instrtxt, c);
            }
          }
        }
        p = p->next;
      }
      /* Sanity: ensure numbered instrument was actually inserted (p-walk
        can miss)
        Use the number stored in inlist[0] bycreate_instrument when
        insname is NULL. */
      if (instrtxt && instrtxt->insname == NULL && instrtxt->t.inlist
          && instrtxt->t.inlist->count > 0 && instrtxt->t.inlist->arg[0]) {
        const char* numStr = instrtxt->t.inlist->arg[0];
        int num = 0;
        /* guard: accept only pure integer ASCII here */
        if (numStr && *numStr) {
          const char* pnum = numStr; int ok = 1; if (*pnum=='+'||*pnum=='-') pnum++;
          for (const char* q=pnum; *q; ++q) {
            if (*q < '0' || *q > '9') { ok = 0; break; } }
          if (ok) num = atoi(numStr);
        }
        if (num > 0) {
          if (num >= engineState->maxinsno ||
              engineState->instrtxtp[num] != instrtxt) {
            insert_instrtxt(csound, instrtxt, num, engineState, 0);
          }
        }
      }

      break;
    case UDO_TOKEN:
      /* csound->Message(csound, "UDO found\n"); */
      instrtxt = create_instrument(csound, current, engineState, typeTable);
      if (UNLIKELY(instrtxt == NULL)) goto invalid;
      prvinstxt = prvinstxt->nxtinstxt = instrtxt;
      opname = current->left->value->lexeme;
      OPCODINFO *opinfo =
        find_opcode_info(csound, newest_udo(csound), typeTable, opname,
                         current->left->left->markup,
                         current->left->right->markup);

      if (UNLIKELY(opinfo == NULL)) {
        csound->Message(csound,
                        Str("ERROR: Could not find OPCODINFO for opname: %s, line %d"),
                        opname, current->line);
      } else {
        instrtxt->insname = csoundStrdup(csound, opname);
        instrtxt->opcode_info = opinfo;
        // replace ip oentry by the UDO oentry
        ((OPTXT *)instrtxt)->t.oentry = opinfo->oentry;

      }

      break;
    case T_OPCALL:
    case LABEL_TOKEN:
    case STRUCT_TOKEN:
    case T_DECLARE:
    case S_ADDIN:
    case S_SUBIN:
    case S_DIVIN:
    case S_MULIN:
      break;

    default:
      csound->Warning(csound,
                      Str("Unknown TREE node of type %d (%s) found in root.\n"),
                      current->type, node2string(current->type));
      if (PARSER_DEBUG)
        print_tree(csound, NULL, current);
    }
    current = current->next;
  }

  classify_udo_rates(csound, engineState, rates);
  while (specialize_init_getters(csound, engineState, rates)) {
    classify_udo_rates(csound, engineState, rates);
  }
  verify_array_read_phases(csound, engineState, rates);
  csound_orc_dump_templates(csound, engineState, rates);

  if (UNLIKELY(*orc_error_count())) {
    print_opcodedir_warning(csound);
    csound->Warning(csound, Str("%d syntax errors in orchestra.  "
                                "compilation invalid\n"),
                    *orc_error_count());
    goto invalid;
  }

  for (ip = engineState->instxtanchor.nxtinstxt; ip != NULL; ip = ip->nxtinstxt)
    prepare_getter_uses(csound, ip);

  if (engineState != &csound->engineState) {
    /* any compilation other than the first one */
    /* merge ENGINE_STATE */
    /* lock to ensure thread-safety */
    if (!async) {
      int32_t merged;
      release_provisional_instrs(csound, &typeTable->retainedInstrs);
      prepare_templates(csound, engineState);
      if (csound->oparms->realtime && csound->realtime_locks_initialized) {
        /* A synchronous background caller needs the same publication lock
           as the realtime init queue. Rendering only tries this spinlock. */
        merged = merge_state_realtime(csound, engineState, typeTable);
      } else {
        merged = merge_state(csound, engineState, typeTable);
      }
      if (UNLIKELY(merged != CSOUND_SUCCESS))
        return merged;
    } else {
      CONS_CELL *retainedInstrs = typeTable->retainedInstrs;
      typeTable->retainedInstrs = NULL;
      prepare_templates(csound, engineState);
      if (UNLIKELY(merge_state_enqueue(csound, engineState,
                                       typeTable) != CSOUND_SUCCESS)) {
        typeTable->retainedInstrs = retainedInstrs;
        csound->ErrorMsg(csound, "%s", Str("cannot merge compiled orchestra: "
                                           "async queue is full or busy\n"));
        goto invalid;
      }
      release_provisional_instrs(csound, &retainedInstrs);
    }
  } else {
    /* now add the instruments with names, assigning them fake instr numbers */
    named_instr_assign_numbers(csound, engineState);
    /* first compilation */
    publish_udos(csound, engineState, rates);
    insert_opcodes(csound, csound->opcodeInfo, engineState);
    ip = engineState->instxtanchor.nxtinstxt;
    /* check for perf opcode in instr0 */
    if(csoundGetDebug(csound)) {
      bp = (OPTXT *)ip;
      while (bp != (OPTXT *)NULL && (bp = bp->nxtop) != NULL) {
        OENTRY *oentry = bp->t.oentry;
        if (strcmp(oentry->opname, "endin") == 0)
          break;
        if (strcmp(oentry->opname, "$label") == 0)
          continue;
        if(csoundGetDebug(csound) & DEBUG_COMPILER)
          csoundMessage(csound, "Instr 0 check on opcode=%s\n", bp->t.opcod);
        /* VL: now the check is simply for oentry->perf, which is the
           only condition possible for perf-time code
        */
        if (UNLIKELY(entry_perf(oentry) != NULL)) {
          if(csoundGetDebug(csound) & DEBUG_COMPILER)
            csoundMessage(csound,
                          Str("%s: perf-time code in global space, ignored"),
                          oentry->opname);
        }

      }
    }

    ip = &(engineState->instxtanchor);
    while ((ip = ip->nxtinstxt) != NULL) { /* add all other entries */

      instr_prep(csound, ip, engineState);    /*   as combined offsets */
      if(csoundGetDebug(csound) & DEBUG_INSTR)
        print_instr(csound, ip, engineState);
      csoundRecalculateVarPoolMemory(csound, ip->varPool);
    }

    finish_instr_references(csound, engineState, 1);
    named_instr_publish_numbers(csound);
    CS_VARIABLE *var;
    var = csoundFindVariableWithName(csound, engineState->varPool, "sr");
    if (var && var->memBlock) {
      var->memBlock->value = csound->esr;
    } else {
      csound->Message(csound, Str("Warning: Could not find or access 'sr' variable\n"));
    }
    var = csoundFindVariableWithName(csound, engineState->varPool, "kr");
    if (var && var->memBlock) {
      var->memBlock->value = csound->ekr;
    } else {
      csound->Message(csound, Str("Warning: Could not find or access 'kr' variable\n"));
    }
    var = csoundFindVariableWithName(csound, engineState->varPool, "ksmps");
    if (var && var->memBlock) {
      var->memBlock->value = csound->ksmps;
    } else {
      csound->Message(csound, Str("Warning: Could not find or access 'ksmps' variable\n"));
    }
    var = csoundFindVariableWithName(csound, engineState->varPool, "nchnls");
    if (var && var->memBlock) {
      var->memBlock->value = csound->nchnls;
    } else {
      csound->Message(csound, Str("Warning: Could not find or access 'nchnls' variable\n"));
    }
    if (csound->inchnls < 0)
      csound->inchnls = csound->nchnls;
    var = csoundFindVariableWithName(csound, engineState->varPool, "nchnls_i");
    if (var && var->memBlock) {
      var->memBlock->value = csound->inchnls;
    } else {
      csound->Message(csound, Str("Warning: Could not find or access 'nchnls_i' variable\n"));
    }
    var = csoundFindVariableWithName(csound, engineState->varPool, "0dbfs");
    if (var && var->memBlock) {
      var->memBlock->value = csound->e0dbfs;
    } else {
      csound->Message(csound, Str("Warning: Could not find or access '0dbfs' variable\n"));
    }
    var = csoundFindVariableWithName(csound, engineState->varPool, "A4");
    if (var && var->memBlock) {
      var->memBlock->value = csound->A4;
    } else {
      csound->Message(csound, Str("Warning: Could not find or access 'A4' variable\n"));
    }
  }
  csound->Free(csound, firstRates.nodes);
  compiled_global_code = globalCode;
  if (engineState == &csound->engineState) {
    csound_publish_latest_udos(csound, engineState->instxtanchor.nxtinstxt);
#ifdef USE_JIT
    /* This needs to know which of several definitions of a UDO calls run. */
    for (ip = engineState->instxtanchor.nxtinstxt; ip != NULL;
         ip = ip->nxtinstxt)
      jit_compile(csound, ip);
    jit_plan(csound, engineState->instxtanchor.nxtinstxt);
#endif
    commit_provisional_structs(csound, &typeTable->retainedStructs);
    release_provisional_instrs(csound, &typeTable->retainedInstrs);
    free_typetable(csound, typeTable);
  }
  return CSOUND_SUCCESS;

 invalid:
  *orc_error_count() = 0;
  csound->Free(csound, firstRates.nodes);
  if (engineState != &csound->engineState) {
    discard_compile_state(csound, engineState);
  } else {
    finish_instr_references(csound, engineState, 0);
    csound->instr0 = NULL;
    discard_instr_chain(csound, engineState->instxtanchor.nxtinstxt);
    engineState->instxtanchor.nxtinstxt = NULL;
    discard_instrument_names(csound, engineState);
    if (engineState->instrtxtp != NULL) {
      csound->Free(csound, engineState->instrtxtp);
      engineState->instrtxtp = NULL;
    }
    engineState->maxinsno = 0;
  }
  /* Release only structs and instruments no other live parsed tree or committed compile owns. */
  release_provisional_structs(csound, &typeTable->retainedStructs);
  release_provisional_instrs(csound, &typeTable->retainedInstrs);
  free_typetable(csound, typeTable);
  return CSOUND_ERROR;
}


/**
   Parse and compile an orchestra given on an string (OPTIONAL)
   if str is NULL the string is taken from the internal corfile
   containing the initial orchestra file passed to Csound.
   Also evaluates any global space code.
   async determines asynchronous operation of the
   merge stage.
   open is set once the caller has to close_compile().
*/
static int32_t compile_orc(CSOUND *csound, const char *str, int32_t async,
                           volatile int32_t *open) {
  TREE *root;
  int32_t retVal = 1;

  root = open_parse_orc(csound, str);
  if (LIKELY(root != NULL)) {
    *open = 1;
    // Parser already ran verify_tree; do not re-verify here to avoid pool/markup reentrancy hazards
    TYPE_TABLE* typeTable = (TYPE_TABLE*)root->markup;
    if (typeTable == NULL) {
      csound->Message(csound, Str("Error: missing TYPE_TABLE on AST root (markup==NULL)\n"));
      csoundDeleteTree(csound, root);
      return CSOUND_ERROR;
    }
#ifdef CSOUND_WASI_REALTIME
    CSOUND_WASI_COMPILE_JUMP *context = csoundWasiCompileJumpContext(csound);
    /* Parsing owns a cleanup path. The compiler may publish engine references,
       so invariant/allocation failures after this point must remain fatal. */
    if (context != NULL) context->enabled = 0;
#endif
    retVal = csound_compile_tree(csound, root, async);
    csoundDeleteTree(csound, root);
  } else {
    /* csoundParseOrc only returns NULL when parsing itself failed; empty
       input yields a valid sentinel root holding just the TYPE_TABLE, so
       any NULL here is a genuine error and must not be reported as success */
    return CSOUND_ERROR;
  }

  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
    debug_print(csound);
  return retVal;
}

/* compile_orc, taking the jumps made inside it at the call's target: this
   frame's. The API_CALL is the caller's, out of this setjmp's frame. */
static CS_NOINLINE int32_t compile_orc_own_jumps(CSOUND *csound,
                                                API_CALL *call,
                                                const char *str, int32_t async,
                                                volatile int32_t *open)
{
  int32_t retVal;
  if ((retVal = setjmp(call->target)))
    return retVal;
  return compile_orc(csound, str, async, open);
}

static int32_t compile_orc_call(CSOUND *csound, const char *str,
                                int32_t async) {
  int32_t retVal;
  volatile int32_t open = 0;
  /* A message callback may compile, for this instance or another, while a
     compile on this thread counts its errors. */
  const int32_t savedErrors = *orc_error_count();
  *orc_error_count() = 0;
#ifdef CSOUND_WASI_REALTIME
  if (csoundWasiIsWorkerThread()) {
    CSOUND_WASI_COMPILE_JUMP context;
    CSOUND_WASI_COMPILE_JUMP *previous;
    CSOUND_WASI_ALLOC_SCOPE *scope = NULL, *previousScope = NULL;
    /* A first compilation writes directly to persistent engine state. Only
       live edits have private compiler state that can be discarded on error.
       Keep the owner on the heap so longjmp cannot invalidate its list. */
    if (!is_first_compile(csound)) {
      scope = csound->Calloc(csound, sizeof(*scope));
      scope->csound = csound;
      previousScope = csoundWasiSwapAllocScope(scope);
    }
    context.csound = csound;
    context.enabled = 1;
    context.execution = opcode_execution_current();
    previous = csoundWasiSwapCompileJumpContext(&context);
    /* Never borrow the render caller's jump buffer. Only parser failures
       recover here; compilation disables the target before publishing state. */
    if (setjmp(context.target)) {
      retVal = CSOUND_ERROR;
    } else {
      retVal = compile_orc(csound, str, async, &open);
    }
    if (open)
      close_compile(csound);
    *orc_error_count() = savedErrors;
    csoundWasiSwapCompileJumpContext(previous);
    if (scope != NULL) {
      csoundWasiSwapAllocScope(previousScope);
      csoundWasiFinishAllocScope(scope, retVal != CSOUND_SUCCESS);
      csound->Free(csound, scope);
    }
    return retVal;
  }
#endif
  API_CALL call;
  api_call_begin(csound, &call);
  retVal = compile_orc_own_jumps(csound, &call, str, async, &open);
  api_call_end(&call);
  if (open)
    close_compile(csound);
  *orc_error_count() = savedErrors;
  /* the first jump that an init pass of the global code took, as exitjmp
     would give it */
  return call.jumped ? call.jumped : retVal;
}

int32_t csound_compile_orc(CSOUND *csound, const char *str, int32_t async) {
  TABLES_HOLD hold;
  int32_t first = first_compile_begin(csound, &hold);
  int32_t retVal = compile_orc_call(csound, str, async);
  if (first)
    first_compile_end(csound, &hold);
  return retVal;
}

static void print_instr(CSOUND *csound, INSTRTXT *tp, ENGINE_STATE *e) {
  OPTXT *optxt;
  OENTRY *ep;
  char **argp;
  int32_t n;
  ARGLST *outlist, *inlist;

  // find number
  for(n = 0; n < e->maxinsno; n++)
    if(e->instrtxtp[n] == tp) break;

  optxt = (OPTXT *)tp;
  if(tp != e->instxtanchor.nxtinstxt) {
    tp->insname ?
      csoundMessage(csound,"instr %s\n",tp->insname) :
      csoundMessage(csound, "instr %d\n", n);
  }
  else if(optxt->nxtop != NULL)
    csoundMessage(csound, "\n");

  while ((optxt = optxt->nxtop) != NULL) { /* for each op in instr */
    TEXT *ttp = &optxt->t;
    ep = ttp->oentry;
    if (strcmp(ep->opname, "endin") == 0 /*    (until ENDIN)     */
        || strcmp(ep->opname, "endop") == 0) {
      if(tp != e->instxtanchor.nxtinstxt)
        csound->Message(csound, "%s\n", ep->opname);
      break;
    }

    if (strcmp(ep->opname, "$label") == 0) {
      csound->Message(csound, "%s: \n", ep->opname);
      continue;
    }

    csoundMessage(csound, " ");
    if ((outlist = ttp->outlist) == NULL || !outlist->count)
      ttp->outArgs = NULL;
    else {
      n = outlist->count;
      argp = outlist->arg; /* get outarg indices */
      while (n--) {
        if (n > 0)
          csound->Message(csound, "%s,", *argp++);
        else
          csound->Message(csound, "%s ", *argp++);
      }
    }
    csound->Message(csound, " %s ", ep->opname);
    inlist = ttp->inlist;
    if (inlist != NULL && inlist->count) {
      n = inlist->count;
      argp = inlist->arg; /* get inarg indices */
      while (n--)
        if (n > 0)
          csound->Message(csound, "%s,", *argp++);
        else
          csound->Message(csound, "%s ", *argp++);
    }
    csound->Message(csound, "\n");
  }
  csound->Message(csound, "\n");
}


/* prep an instr template for efficient allocs  */
/* repl arg refs by offset ndx to lcl/gbl space */
static int32_t intype_is_label(const char *intypes, int32_t index)
{
  const char *p = intypes;
  if (intypes == NULL || index < 0) return 0;
  for (int32_t idx = 0; idx < index && *p != '\0'; idx++) {
    const char *next = udo_next_type_token(p);
    if (next == p) return 0;
    p = next;
  }
  if (*p == '\0') return 0;
  return (udo_next_type_token(p) - p == 1 && *p == 'l');
}

/* The arguments of one list. Those for `later` that need the live engine are
   left for finish_templates(). labelTypes is an opcode's input types. */
static ARG *create_arg_list(CSOUND *csound, INSTRTXT *tp, const ARGLST *list,
                            const char *labelTypes, ENGINE_STATE *engineState,
                            LATER_COMPILE *later) {
  ARG *head = NULL, **tail = &head;
  int32_t n, inreqd = labelTypes != NULL ? args_required(labelTypes) : 0;

  if (list == NULL)
    return NULL;
  for (n = 0; n < list->count; n++) {
    char *name = list->arg[n];
    ARG *arg;
    if (n < inreqd && intype_is_label(labelTypes, n)) {
      arg = csound->Calloc(csound, sizeof(ARG));
      arg->type = ARG_LABEL;
      arg->argPtr = csound->Malloc(csound, strlen(name) + 1);
      strcpy(arg->argPtr, name);
      if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
        csound->Message(csound, "\t%s:", name); /* if arg is label,  */
    } else if (later != NULL) {
      arg = csound->Calloc(csound, sizeof(ARG));
      if (!set_local_arg(csound, tp, arg, name)) {
        LIVE_ARG *live = &later->liveArgs[later->liveArgCount++];
        live->instrument = tp;
        live->arg = arg;
        live->name = name;
      }
    } else {
      arg = create_arg(csound, tp, name, engineState);
    }
    *tail = arg;
    tail = &arg->next;
  }
  return head;
}

static void check_intypes(CSOUND *csound, const TEXT *ttp) {
  if (ttp->inlist != NULL && ttp->inlist->count &&
      LOAD_LINK(ttp->oentry->intypes) == NULL)
    csoundDie(csound, Str("Malformed opcode type string for %s\n"),
              ttp->oentry->opname);
}

static void set_pset_data(CSOUND *csound, INSTRTXT *tp, TEXT *ttp) {
  cs_float *fp1;
  int32_t n;
  ARG *inArgs = ttp->inArgs;

  if (inArgs == NULL)
    return;
  if (tp->insname) {
    if(csound->oparms_.msglevel || csoundGetDebug(csound) & DEBUG_COMPILER)
      csound->Message(csound, "PSET: isname=\"%s\", pmax=%d\n",
                      tp->insname, tp->pmax);
  } else {
    if(csound->oparms_.msglevel || csoundGetDebug(csound) & DEBUG_COMPILER)
      csound->Message(csound, "PSET: isno=??, pmax=%d\n", tp->pmax);
  }
  if (UNLIKELY((n = ttp->inArgCount) != tp->pmax)) {
    csound->Warning(csound, Str("i[fixme] pset args != pmax\n"));
    if (n < tp->pmax)
      n = tp->pmax; /* cf pset, pmax    */
  }
  tp->psetdata = (cs_float *)csound->Calloc(csound, n * sizeof(cs_float));

  for (n = 0, fp1 = tp->psetdata; n < (int)ttp->inArgCount;
       n++, inArgs = inArgs->next) {
    switch (inArgs->type) {
    case ARG_CONSTANT:

      *fp1++ = ((CS_VAR_MEM *)inArgs->argPtr)->value;
      break;
      /* FIXME - to note, because this is done during
         compile time, pset does not work with local and
         global variables as they have not been initialized
         yet.  Csound5 also did not work with local/global
         variables.  In the future, use the test in
         tests/commandline/contrib/test_pset.csd for testing.
      */
    default:
      *fp1++ = 0.0;
      break;
    }
  }
  if(csound->GetDebug(csound) & DEBUG_COMPILER)
    csound->Message(csound, "\n");
}

/* The next opcode of an instrument that has arguments to connect, or NULL. */
static OPTXT *next_arg_opcode(OPTXT *optxt) {
  while ((optxt = optxt->nxtop) != NULL) { /* for each op in instr */
    const char *name = optxt->t.oentry->opname;
    if (strcmp(name, "endin") == 0 /*    (until ENDIN)     */
        || strcmp(name, "endop") == 0)
      return NULL;
    if (strcmp(name, "$label") != 0)
      return optxt;
  }
  return NULL;
}

static void instr_prep(CSOUND *csound, INSTRTXT *tp, ENGINE_STATE *engineState)
{
  OENTRY *pset = find_opcode(csound, "pset");
  OPTXT *optxt = (OPTXT *)tp;
  while ((optxt = next_arg_opcode(optxt)) != NULL) {
    TEXT *ttp = &optxt->t;

    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
      csound->Message(csound, "%s \targs:", ttp->oentry->opname);
    ttp->outArgs = create_arg_list(csound, tp, ttp->outlist, NULL,
                                   engineState, NULL);
    ttp->inArgs = NULL;
    check_intypes(csound, ttp);
    ttp->inArgs = create_arg_list(csound, tp, ttp->inlist,
                                  LOAD_LINK(ttp->oentry->intypes),
                                  engineState, NULL);
    if (ttp->oentry == pset)
      set_pset_data(csound, tp, ttp);
    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
      csound->Message(csound, "\n");
  }
}

/* The part of instr_prep() that needs nothing from the live engine, and the
   variable offsets, for a compilation to be merged. It runs on the thread that
   compiles. The lists stay out of the templates until finish_templates():
   build_user_opcode_rewire_plan(), which runs in between, works from the names
   of a template that has none. */
static void prepare_templates(CSOUND *csound, ENGINE_STATE *engineState) {
  LATER_COMPILE *later = (LATER_COMPILE *)engineState;
  INSTRTXT *tp;
  OPTXT *optxt;
  size_t opcodes = 0, args = 0;

  for (tp = engineState->instxtanchor.nxtinstxt; tp != NULL;
       tp = tp->nxtinstxt) {
    for (optxt = (OPTXT *)tp; (optxt = next_arg_opcode(optxt)) != NULL;) {
      opcodes++;
      if (optxt->t.outlist != NULL) args += optxt->t.outlist->count;
      if (optxt->t.inlist != NULL) args += optxt->t.inlist->count;
      check_intypes(csound, &optxt->t);
    }
  }
  later->prepared = csound->Calloc(csound, (opcodes + 1) *
                                   sizeof(PREPARED_ARGS));
  later->liveArgs = csound->Calloc(csound, (args + 1) * sizeof(LIVE_ARG));
  for (tp = engineState->instxtanchor.nxtinstxt; tp != NULL;
       tp = tp->nxtinstxt) {
    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
      csound->Message(csound, "prepare instr %p\n", tp);
    for (optxt = (OPTXT *)tp; (optxt = next_arg_opcode(optxt)) != NULL;) {
      PREPARED_ARGS *args = &later->prepared[later->preparedCount++];
      args->instrument = tp;
      args->text = &optxt->t;
      args->outArgs = create_arg_list(csound, tp, optxt->t.outlist, NULL,
                                      NULL, later);
      args->inArgs = create_arg_list(csound, tp, optxt->t.inlist,
                                     LOAD_LINK(optxt->t.oentry->intypes),
                                     NULL, later);
    }
    csoundRecalculateVarPoolMemory(csound, tp->varPool);
  }
#ifdef USE_JIT
  prepare_code(csound, engineState);
#endif
}

#ifdef USE_JIT
typedef struct {
  LIVE_ARG *live;
  char *name;
  ENGINE_STATE *engineState;
} EXPECTED_NAME;

/* What expect_arg() has to ask the live engine. A merge can add to its tables
   on another thread. */
static int32_t expect_name(CSOUND *csound, void *data) {
  const EXPECTED_NAME *at = data;
  ARG *arg = at->live->arg;
  int32_t n = get_pfield(csound, at->engineState, at->live->instrument,
                         at->name);
  if (n >= 0) {
    arg->type = ARG_PFIELD;
    arg->index = n;
    return 1;
  }
  if (setup_arg_for_var_name(csound, arg, at->engineState->varPool,
                             at->name) == NULL &&
      setup_arg_for_var_name(csound, arg, csound->engineState.varPool,
                             at->name) == NULL)
    return 0;
  arg->type = ARG_GLOBAL;
  at->live->type = ((CS_VARIABLE *)arg->argPtr)->varType;
  return 1;
}

/* Set live->arg to what the merge will most likely make of it. The JIT needs
   no more of a global than its type and name. Returns 0 if there is no
   telling. */
static int32_t expect_arg(CSOUND *csound, LIVE_ARG *live,
                          ENGINE_STATE *engineState) {
  ARG *arg = live->arg;
  char *s = strip_global_annotation(csound, live->name);
  char c = *s;
  int32_t known = 1;
  if ((c >= '1' && c <= '9') || c == '.' || c == '-' || c == '+' ||
      (c == '0' && strcmp(s, "0dbfs") != 0)) {
    live->number.varType = &CS_VAR_TYPE_C;
    live->number.value = csoundStrtod(s, NULL);
    arg->type = ARG_CONSTANT;
    arg->argPtr = &live->number;
  } else if (c == '"') {
    arg->type = ARG_STRING;
  } else {
    EXPECTED_NAME name = {live, s, engineState};
    known = c != '#' && with_opcode_registry_lock(csound, expect_name, &name) == 1;
  }
  if (s != live->name)
    csound->Free(csound, s);
  return known;
}

/* Whether set_arg() has made of it what expect_arg() did. */
static int32_t is_expected(const LIVE_ARG *live) {
  const ARG *arg = live->arg, *expected = &live->expected;
  if (arg->type != expected->type || arg->index != expected->index ||
      (arg->structPath == NULL) != (expected->structPath == NULL) ||
      (arg->structPath != NULL &&
       strcmp(arg->structPath, expected->structPath) != 0))
    return 0;
  if (arg->type == ARG_CONSTANT)
    return memcmp(&((CS_VAR_MEM *)arg->argPtr)->value, &live->number.value,
                  sizeof(cs_float)) == 0;
  if (arg->type == ARG_GLOBAL)
    return ((CS_VARIABLE *)arg->argPtr)->varType == live->type;
  return 1;
}

/* Have the JIT compile the templates before the merge. It wants the arguments
   in place, so put them there for as long as that takes. */
static void prepare_code(CSOUND *csound, ENGINE_STATE *engineState) {
  LATER_COMPILE *later = (LATER_COMPILE *)engineState;
  INSTRTXT *tp;
  size_t i, count = 0, next = 0;
  if (!jit_wants_ahead(csound))
    return;
  for (tp = engineState->instxtanchor.nxtinstxt; tp != NULL;
       tp = tp->nxtinstxt)
    count++;
  later->code = csound->Calloc(csound, (count + 1) * sizeof(JIT_AHEAD *));
  later->codeCount = count;
  for (i = 0; i < later->preparedCount; i++) {
    later->prepared[i].text->outArgs = later->prepared[i].outArgs;
    later->prepared[i].text->inArgs = later->prepared[i].inArgs;
  }
  for (i = 0, tp = engineState->instxtanchor.nxtinstxt; i < count;
       i++, tp = tp->nxtinstxt) {
    int32_t known = 1;
    for (; next < later->liveArgCount &&
           later->liveArgs[next].instrument == tp; next++)
      known &= expect_arg(csound, &later->liveArgs[next], engineState);
    if (known)
      later->code[i] = jit_compile_ahead(csound, tp, &later->udoRates);
  }
  for (i = 0; i < later->preparedCount; i++)
    later->prepared[i].text->outArgs = later->prepared[i].text->inArgs = NULL;
  for (i = 0; i < later->liveArgCount; i++) {
    LIVE_ARG *live = &later->liveArgs[i];
    ARG *following = live->arg->next;
    live->expected = *live->arg;
    live->expected.next = NULL;
    memset(live->arg, 0, sizeof(ARG));
    live->arg->next = following;
  }
}

/* In the merge: use that code where it still holds, and compile the rest. */
static void adopt_code(CSOUND *csound, ENGINE_STATE *engineState) {
  LATER_COMPILE *later = (LATER_COMPILE *)engineState;
  INSTRTXT *tp;
  size_t i = 0, next = 0;
  for (tp = engineState->instxtanchor.nxtinstxt; tp != NULL;
       tp = tp->nxtinstxt, i++) {
    int32_t holds = 1;
    JIT_AHEAD *code = NULL;
    if (i < later->codeCount) {
      code = later->code[i];
      later->code[i] = NULL;
    }
    for (; next < later->liveArgCount &&
           later->liveArgs[next].instrument == tp; next++)
      holds &= code != NULL && is_expected(&later->liveArgs[next]);
    jit_adopt(csound, tp, code, holds);
  }
}
#endif

/* The rest of instr_prep(), in the merge. */
static void finish_templates(CSOUND *csound, ENGINE_STATE *engineState,
                             ENGINE_STATE *live) {
  LATER_COMPILE *later = (LATER_COMPILE *)engineState;
  OENTRY *pset = find_opcode(csound, "pset");
  size_t i;

  for (i = 0; i < later->preparedCount; i++) {
    PREPARED_ARGS *args = &later->prepared[i];
    args->text->outArgs = args->outArgs;
    args->text->inArgs = args->inArgs;
    args->outArgs = args->inArgs = NULL; /* the template owns them now */
  }
  for (i = 0; i < later->liveArgCount; i++) {
    LIVE_ARG *arg = &later->liveArgs[i];
    set_arg(csound, arg->instrument, arg->arg, arg->name, live);
  }
  for (i = 0; i < later->preparedCount; i++) {
    PREPARED_ARGS *args = &later->prepared[i];
    if (args->text->oentry == pset)
      set_pset_data(csound, args->instrument, args->text);
  }
}

/* Releases what finish_templates() did not hand on. */
static void discard_prepared(CSOUND *csound, ENGINE_STATE *engineState) {
  LATER_COMPILE *later = (LATER_COMPILE *)engineState;
  for (size_t i = 0; i < later->preparedCount; i++) {
    free_arg_list(csound, later->prepared[i].outArgs);
    free_arg_list(csound, later->prepared[i].inArgs);
  }
#ifdef USE_JIT
  for (size_t i = 0; i < later->codeCount; i++)
    jit_ahead_free(csound, later->code[i]);
  for (size_t i = 0; i < later->liveArgCount; i++)
    csound->Free(csound, later->liveArgs[i].expected.structPath);
  csound->Free(csound, later->code);
  later->code = NULL;
  later->codeCount = 0;
#endif
  csound->Free(csound, later->prepared);
  csound->Free(csound, later->liveArgs);
  later->prepared = NULL;
  later->liveArgs = NULL;
  later->preparedCount = later->liveArgCount = 0;
  cs_cons_free(csound, later->udoRates.requiresPerf);
  csound->Free(csound, later->udoRates.nodes);
  later->udoRates = (UDO_RATES){0};
}

/* build pool of floating const values  */
/* build lcl/gbl list of ds names, offsets */
/* (no need to save the returned values) */
static void build_const_pool(CSOUND *csound, INSTRTXT *ip, char *s,
                             int32_t inarg, ENGINE_STATE *engineState) {
  IGN(ip);
  IGN(inarg);
  char c;
  char *temp;

  c = *s;
  /* must trap 0dbfs as name starts with a digit! */
  if ((c >= '1' && c <= '9') || c == '.' || c == '-' || c == '+' ||
      (c == '0' && strcmp(s, "0dbfs") != 0)) {
    if (find_live_constant(csound, s) == NULL) {
      find_or_add_constant(csound, engineState->constantsPool, s,
                           csoundStrtod(s, NULL));
    }
  } else if (c == '"') {
    temp = csound->Calloc(csound, strlen(s) + 1);
    if(csound->GetDebug(csound) & DEBUG_COMPILER)
      csound->Message(csound, "string const: %s\n", s);
    unquote_string(temp, s);
    int32_t state = live_tables_lock(csound);
    cs_hash_table_put_key(csound, engineState->stringPool, temp);
    live_tables_unlock(csound, state);
    csound->Free(csound, temp);
  }
}

static char *strip_global_annotation(CSOUND *csound, const char *varName) {
  const char *tag;
  if (varName == NULL || *varName == '"') return (char *)varName;
  tag = strstr(varName, "@global");
  if (tag != NULL && (tag[7] == '\0' || tag[7] == '.')) {
    size_t prefixLen = (size_t)(tag - varName);
    const char *suffix = tag + 7;
    size_t suffixLen = strlen(suffix);
    char *stripped = (char *)csound->Malloc(csound, prefixLen + suffixLen + 1);
    memcpy(stripped, varName, prefixLen);
    memcpy(stripped + prefixLen, suffix, suffixLen + 1);
    return stripped;
  }
  return (char *)varName;
}

static CS_VARIABLE *setup_arg_for_var_name(CSOUND* csound, ARG* arg,
                                   CS_VAR_POOL* varPool, char* varName) {
  char* delimit = strchr(varName, '.');
  if(delimit != NULL) {
    char *baseName = cs_strndup(csound, varName, delimit - varName);
    char *structPath = csoundStrdup(csound, delimit + 1);
    arg->argPtr = csoundFindVariableWithName(csound, varPool, baseName);
    csound->Free(csound, baseName);
    if (arg->argPtr == NULL) {
      csound->Free(csound, structPath);
      arg->structPath = NULL;
    } else {
      arg->structPath = structPath;
    }
  } else {
    arg->argPtr = csoundFindVariableWithName(csound, varPool, varName);
    arg->structPath = NULL;
  }
  return arg->argPtr;
}

static int32_t is_audio_var(CSOUND *csound, CS_VARIABLE *var,
                            const char *structPath) {
  if (structPath != NULL) {
    char *path = csoundStrdup(csound, structPath);
    char *th;
    char *memberName = cs_strtok_r(path, ".", &th);
    while (memberName != NULL && var != NULL) {
      if (var->varType == NULL || !var->varType->userDefinedType) {
        var = NULL;
        break;
      }
      var = getStructMember(var->varType->members, memberName);
      memberName = cs_strtok_r(NULL, ".", &th);
    }
    csound->Free(csound, path);
  }
  return csound_variable_contains_type(var, &CS_VAR_TYPE_A);
}


/* get storage ndx of const, pnum, lcl or gbl */
/* argument const/gbl indexes are positiv+1, */
/* pnum/lcl negativ-1 called only after      */
/* poolcount & lclpmax are finalised */
static void set_arg(CSOUND *csound, INSTRTXT *ip, ARG *arg, char *s,
                    ENGINE_STATE *engineState) {
  char c;
  char *temp;
  char *orig = s;
  int32_t n;
  // remove global annotation still present
  s = strip_global_annotation(csound, orig);

  c = *s;

  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_COMPILER))
    csound->Message(csound, "\t%s", s);

  /* must trap 0dbfs as name starts with a digit! */
  if ((c >= '1' && c <= '9') || c == '.' || c == '-' || c == '+' ||
      (c == '0' && strcmp(s, "0dbfs") != 0)) {
    arg->type = ARG_CONSTANT;
    /* Always use the global constants pool to ensure constants persist
     * across instrument compilations and UDO instantiations */
    arg->argPtr = find_or_add_constant(csound, csound->engineState.constantsPool, s,
                                       csoundStrtod(s, NULL));
  } else if (c == '"') {
    size_t memSize = CS_VAR_TYPE_OFFSET + sizeof(STRINGDAT);
    CS_VAR_MEM *varMem = csound->Calloc(csound, memSize);
    STRINGDAT *str = (STRINGDAT *)&varMem->value;
    varMem->varType = &CS_VAR_TYPE_S;
    arg->type = ARG_STRING;
    temp = csound->Calloc(csound, strlen(s) + 1);
    unquote_string(temp, s);
    str->data = strsav_string(csound, engineState, temp);
    str->size = strlen(temp) + 1;
    csound->Free(csound, temp);
    arg->argPtr = str;
  }
  else if ((n = get_pfield(csound, engineState, ip, s)) >= 0) {
    arg->type = ARG_PFIELD;
    arg->index = n;
    if(csoundGetDebug(csound) & DEBUG_COMPILER)
      csoundMessage(csound, "pfield found: %s %d\n", s, n);
  }
  /* trap local ksmps and kr and sr */
  else if ((strcmp(s, "ksmps") == 0 &&
            csoundFindVariableWithName(csound, ip->varPool, s)) ||
           (strcmp(s, "kr") == 0 &&
            csoundFindVariableWithName(csound, ip->varPool, s)) ||
           (strcmp(s, "sr") == 0 &&
            csoundFindVariableWithName(csound, ip->varPool, s))) {
    arg->type = ARG_LOCAL;
    arg->argPtr = csoundFindVariableWithName(csound, ip->varPool, s);
  }
  /* now check for local vars shadowing global vars */
  else if(setup_arg_for_var_name(csound, arg, ip->varPool,s) != NULL) {
    arg->type = ARG_LOCAL;
  } else if (s[0] == '#') {
    const char* t = s + 1; if (*t == '+' || *t == '-') t++;
    int allDigits = (*t != '\0');
    for (const char* p = t; *p; ++p) { if (*p < '0' || *p > '9') { allDigits = 0; break; } }
    if (allDigits) {
      arg->type = ARG_CONSTANT;
      arg->argPtr = find_live_constant(csound, t);
      if (arg->argPtr == NULL) {
        arg->argPtr = find_or_add_constant(csound, engineState->constantsPool, (char*)t,
                                           csoundStrtod((char*)t, NULL));
      }
    } else {
      if(setup_arg_for_var_name(csound, arg, ip->varPool, s) == NULL) {
        csoundDie(csound, Str("compile error:"
                              " missing variable '%s'\n"), s);
      }
      arg->type = ARG_LOCAL;
    }
  }
  /* now global vars are searched for */
  else if(engineState->varPool != NULL && (uintptr_t)engineState->varPool >= 0x1000 &&
          setup_arg_for_var_name(csound, arg, engineState->varPool, s) != NULL) {
       arg->type = ARG_GLOBAL;
       if(is_audio_var(csound, arg->argPtr, arg->structPath))
          ip->glbvarcnt++;
    }
    else if(csound->engineState.varPool != NULL && (uintptr_t)csound->engineState.varPool >= 0x1000 &&
            setup_arg_for_var_name(csound, arg, csound->engineState.varPool, s) != NULL) {
    arg->type = ARG_GLOBAL;
    if(is_audio_var(csound, arg->argPtr, arg->structPath))
          ip->glbvarcnt++;
  }
  /* otherwise we have a local arg */
  else {
    if (setup_arg_for_var_name(csound, arg, ip->varPool, s) == NULL) {
      if (s[0] == '#') {
        csoundDie(csound, Str("compile error:"
                              " missing temporary variable '%s'\n"), s);
      }
      else {
        csoundDie(csound, Str("compile error:"
                              " missing variable '%s'\n"), s);
      }
    }
    arg->type = ARG_LOCAL;
  }
  if (s != orig) {
    csound->Free(csound, s);
  }
}

static ARG *create_arg(CSOUND *csound, INSTRTXT *ip, char *s,
                       ENGINE_STATE *engineState) {
  ARG *arg = csound->Calloc(csound, sizeof(ARG));
  set_arg(csound, ip, arg, s, engineState);
  return arg;
}

/* What set_arg() does for a variable of the instrument's own, which hides
   anything the engine has under that name. Returns 0, with the argument
   unset, for any other: a constant, a string, a p-field or a global. */
static int32_t set_local_arg(CSOUND *csound, INSTRTXT *ip, ARG *arg, char *name) {
  char *s, c = *name;
  if ((c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+' || c == '"')
    return 0;
  s = strip_global_annotation(csound, name);
  if (get_pfield_index(s) < 0 &&
      setup_arg_for_var_name(csound, arg, ip->varPool, s) != NULL)
    arg->type = ARG_LOCAL;
  if (s != name)
    csound->Free(csound, s);
  return arg->type == ARG_LOCAL;
}

/* For diagnostics map file name or macro name to an index */
static uint8_t file_to_int_locked(CSOUND *csound, const char *name) {
  uint8_t n = 0;
  char **filedir = csound->filedir;
  while (n < 254 && filedir[n] != NULL) { /* Do we have it already? */
    if (strcmp(filedir[n], name) == 0)
      return n; /* yes */
    n++;      /* look again */
  }
  // Not there so add
  if (UNLIKELY(n == 254)) {
    if (filedir[254] == NULL) {
      filedir[254] = csoundStrdup(csound, Str("**unrecorded**"));
    }
    filedir[255] = NULL;
  } else {
    filedir[n] = csoundStrdup(csound, (char *)name);
    filedir[n + 1] = NULL;
  }
  return n;
}

uint8_t file_to_int(CSOUND *csound, const char *name) {
  TABLES_HOLD hold;
  compile_tables_lock(csound, &hold);
  uint8_t n = file_to_int_locked(csound, name);
  compile_tables_unlock(&hold);
  return n;
}

static void debug_print(CSOUND *csound) {
  INSTRTXT *current;
  int32_t state = live_tables_lock(csound);
  CONS_CELL *val = cs_hash_table_keys(csound, csound->engineState.stringPool);
  CONS_CELL *const_val =
    cs_hash_table_values(csound, csound->engineState.constantsPool);
  live_tables_unlock(csound, state);
  CONS_CELL *valHead = val;
  CONS_CELL *constHead = const_val;
  int32_t count = 0;
  csound->Message(csound, "Compile State:\n");
  csound->Message(csound, "String Pool:\n");

  while (val != NULL) {
    csound->Message(csound, "    %d) %s\n", count++, (char *)val->value);
    val = val->next;
  }

  csound->Message(csound, "Constants Pool:\n");
  while (const_val != NULL) {
    CS_VAR_MEM *mem = (CS_VAR_MEM *)const_val->value;
    csound->Message(csound, "  %d) %f\n", count++, mem->value);
    const_val = const_val->next;
  }
  csound->Message(csound, "Global Variables:\n");
  if (csound->engineState.varPool == NULL) {
    csound->Message(csound, "  varPool is NULL\n");
    cs_cons_free(csound, valHead);
    cs_cons_free(csound, constHead);
    return;
  }
  CS_VARIABLE *gVar = csound->engineState.varPool->head;
  count = 0;
  while (gVar != NULL) {
    csound->Message(csound, "  %d) %s:%s (%p)\n", count++, gVar->varName,
                    gVar->varType->varTypeName, &(gVar->memBlock->value));
    gVar = gVar->next;
  }
  current = &(csound->engineState.instxtanchor);
  current = current->nxtinstxt;
  count = 0;
  while (current != NULL) {
    csound->Message(csound, "Instrument %d %p %p\n", count, current,
                    current->nxtinstxt);
    csound->Message(csound, "Variables\n");

    if (current->varPool != NULL) {
      CS_VARIABLE *var = current->varPool->head;
      int32_t index = 0;
      while (var != NULL) {
        if (var->varType == &CS_VAR_TYPE_ARRAY) {
          csound->Message(csound, "  %d) %s:[%s]\n", index++, var->varName,
                          var->subType->varTypeName);
        } else {
          csound->Message(csound, "  %d) %s:%s\n", index++, var->varName,
                          var->varType->varTypeName);
        }

        var = var->next;
      }
    }
    count++;
    current = current->nxtinstxt;
  }
  cs_cons_free(csound, valHead);
  cs_cons_free(csound, constHead);
}
