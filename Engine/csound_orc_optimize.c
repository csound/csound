 /*
    csound_orc_optimize.c:

    Copyright (C) 2006
    Steven Yi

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
#include "csound_orc.h"
#include "csound_orc_semantics.h"
#include "csound_orc_structs.h"
#include "csound_standard_types.h"
#include "aops.h"
#include "opcode.h"
#include "csound_orc_optimize.h"
#include <locale.h>

static int32_t copy_leaf(const TREE *arg)
{
    return arg && arg->value && arg->value->lexeme &&
           !arg->left && !arg->right;
}

/* Do not search parent/global pools. A local name with an explicit type need
   not start with its rate, so use its resolved type rather than its spelling. */
static int32_t copy_local(CSOUND *csound, CS_VAR_POOL *pool, TREE *arg,
                          const CS_TYPE *type)
{
    if (!copy_leaf(arg) || !pool ||
        (arg->type != T_IDENT && arg->type != T_TYPED_IDENT)) return 0;
    CS_VARIABLE *var = cs_hash_table_get(csound, pool->table, arg->value->lexeme);
    return var && var->varType == type && var->dimensions == 0;
}

static int32_t copy_scalar_input(CSOUND *csound, CS_VAR_POOL *pool, TREE *arg)
{
    return copy_leaf(arg) && (arg->type == INTEGER_TOKEN ||
           arg->type == NUMBER_TOKEN || is_pfield_name(arg->value->lexeme) ||
           copy_local(csound, pool, arg, &CS_VAR_TYPE_I));
}

static void count_copy_references(CSOUND *csound, CS_HASH_TABLE *uses, TREE *args)
{
    for (; args; args = args->next) {
      if (args->value && args->value->lexeme && args->value->lexeme[0] == '#') {
        int32_t *count = cs_hash_table_get(csound, uses, args->value->lexeme);
        if (!count) {
          count = csound->Calloc(csound, sizeof(*count));
          cs_hash_table_put(csound, uses, args->value->lexeme, count);
        }
        ++*count;
      }
      count_copy_references(csound, uses, args->left);
      count_copy_references(csound, uses, args->right);
    }
}

/* Init-only addition, subtraction or multiplication, then an init-only copy. */
static int32_t copy_init_pair(CSOUND *csound, CS_VAR_POOL *pool,
                              const TREE *node, const TREE *copy)
{
    const OENTRY *producer = node->markup, *consumer = copy->markup;
    return !entry_perf(producer) && !producer->deinit &&
        !entry_perf(consumer) && !consumer->deinit &&
        (consumer->init == (SUBR)assign || consumer->init == (SUBR)minit) &&
        (producer->init == (SUBR)addkk || producer->init == (SUBR)subkk ||
         producer->init == (SUBR)mulkk) &&
        producer->outypes && !strcmp(producer->outypes, "i") &&
        producer->intypes && !strcmp(producer->intypes, "ii") &&
        copy_scalar_input(csound, pool, node->right) &&
        copy_scalar_input(csound, pool, node->right->next) &&
        !node->right->next->next;
}

/* These built-ins read their inputs before overwriting them and complete
   the whole operation, even when UDO arguments alias. Operators such as
   apow can fail partway through a block and must keep their temporary. */
static const OENTRY *copy_perf_pair(const TREE *node, const TREE *copy, char rate)
{
    const OENTRY *producer = node->markup, *consumer = copy->markup;
    if (producer->init || producer->deinit || consumer->init || consumer->deinit ||
        !producer->outypes || !producer->intypes) return NULL;
    if (rate == 'k') {
      if ((entry_perf(consumer) != (SUBR)assign && entry_perf(consumer) != (SUBR)minit) ||
          strcmp(producer->outypes, "k") || strcmp(producer->intypes, "kk"))
        return NULL;
      SUBR perf = entry_perf(producer);
      return perf == (SUBR)addkk || perf == (SUBR)subkk || perf == (SUBR)mulkk ||
             perf == (SUBR)divkk || perf == (SUBR)modkk ? producer : NULL;
    }
    if (rate != 'a' ||
        (entry_perf(consumer) != (SUBR)laassign && entry_perf(consumer) != (SUBR)gaassign) ||
        strcmp(producer->outypes, "a")) return NULL;

    /* Normal arithmetic clears inactive samples like laassign. A gaassign
       leaves them intact, even if a later CSD enables sample accuracy. */
    for (const OENTRY *entry = aop_preserve_inactive_entries;
         entry->opname; ++entry) {
      if (entry_perf(producer) == entry->perf && producer->dsblksiz == entry->dsblksiz &&
          !strcmp(producer->intypes, entry->intypes))
        return entry_perf(consumer) == (SUBR)gaassign ? entry : producer;
    }
    return NULL;
}

/* This runs after overload resolution. The earlier expression-expansion helper
   still handles strings; extending it to numbers would bypass these checks.
   Leave instr 0 alone. Leave i-rate work in UDOs alone too: setksmps and the
   other rate settings check which operations come before them. */
static void remove_copies(CSOUND *csound, TREE *root)
{
    for (TREE *scope = root; scope; scope = scope->next) {
      if ((scope->type != INSTR_TOKEN && scope->type != UDO_TOKEN) ||
          !scope->markup) continue;
      CS_VAR_POOL *pool = scope->markup;
      CS_HASH_TABLE *uses = cs_hash_table_create(csound);
      for (TREE *node = scope->right; node; node = node->next) {
        count_copy_references(csound, uses, node->left);
        count_copy_references(csound, uses, node->right);
      }
      for (TREE *node = scope->right; node && node->next; node = node->next) {
        TREE *copy = node->next;
        TREE *temp = node->left, *dest = copy->left;
        if (node->type != T_OPCALL || copy->type != T_ASSIGNMENT ||
            !node->markup || !copy->markup ||
            !copy_leaf(temp) || temp->next || temp->value->lexeme[0] != '#' ||
            !copy_leaf(dest) || dest->next || dest->value->lexeme[0] == '#' ||
            !copy_leaf(copy->right) || copy->right->next ||
            strcmp(temp->value->lexeme, copy->right->value->lexeme)) continue;
        char rate = temp->value->lexeme[1];
        const CS_TYPE *type = rate == 'i' ? &CS_VAR_TYPE_I :
            rate == 'k' ? &CS_VAR_TYPE_K : rate == 'a' ? &CS_VAR_TYPE_A : NULL;
        if (!type || !copy_local(csound, pool, temp, type) ||
            !copy_local(csound, pool, dest, type)) continue;
        int32_t *count = cs_hash_table_get(csound, uses, temp->value->lexeme);
        if (!count || *count != 2) continue; /* one definition, one read */

        /* Move the destination leaf with its metadata. Its old temporary's
           pool slot stays allocated unless a later pass removes it. */
        if (rate == 'i') {
          if (scope->type != INSTR_TOKEN ||
              !copy_init_pair(csound, pool, node, copy)) continue;
        }
        else {
          const OENTRY *entry = copy_perf_pair(node, copy, rate);
          if (!entry) continue;
          node->markup = (void *)entry;
          /* Expressions can carry the following line. Keep a breakpoint
             on the assignment attached to the operation that writes it. */
          node->line = copy->line;
          node->locn = copy->locn;
        }
        node->left = dest;
        copy->left = NULL;
        node->next = copy->next;
        copy->next = NULL;
        csoundDeleteTree(csound, temp);
        csoundDeleteTree(csound, copy);
      }
      cs_hash_table_mfree_complete(csound, uses);
    }
}

static CS_VARIABLE *fusion_local(CSOUND *csound, CS_VAR_POOL *pool,
                                TREE *arg, const CS_TYPE *type)
{
    if (!arg || arg->type != T_IDENT || !arg->value || !arg->value->lexeme ||
        arg->left || arg->right || arg->markup) return NULL;
    CS_VARIABLE *var = cs_hash_table_get(csound, pool->table, arg->value->lexeme);
    return var && var->varType == type && !var->dimensions && !var->subType &&
        !var->ctx && !var->memBlock && !var->refCount ? var : NULL;
}

static int32_t generated_audio(const char *name)
{
    if (name[0] != '#' || name[1] != 'a' || name[2] < '0' || name[2] > '9')
      return 0;
    name += 3;
    while (*name >= '0' && *name <= '9') name++;
    return *name == '\0';
}

extern const char *SYNTHESIZED_ARG;

/* Count both definitions and reads across all phases and control-flow regions.
   Opaque metadata could retain another reference, so reject that scope. */
static int32_t count_fusion_references(CSOUND *csound, CS_HASH_TABLE *uses,
                                     TREE *node)
{
    for (; node; node = node->next) {
      int32_t opcode = node->type == T_OPCALL || node->type == T_ASSIGNMENT ||
          node->type == '=' || node->type == GOTO_TOKEN ||
          node->type == IGOTO_TOKEN || node->type == KGOTO_TOKEN ||
          node->type == S_ADDIN || node->type == S_SUBIN ||
          node->type == S_MULIN || node->type == S_DIVIN;
      if (node->markup && !opcode && node->markup != &SYNTHESIZED_ARG) return 0;
      if (node->value && node->value->lexeme &&
          !strncmp(node->value->lexeme, "#a", 2)) {
        char *name = node->value->lexeme;
        char *base = cs_strndup(csound, name, strcspn(name, ".@"));
        int32_t *count = cs_hash_table_get(csound, uses, base);
        if (!count) {
          count = csound->Calloc(csound, sizeof(*count));
          cs_hash_table_put(csound, uses, base, count);
        }
        ++*count;
        csound->Free(csound, base);
      }
      if (!count_fusion_references(csound, uses, node->left) ||
          !count_fusion_references(csound, uses, node->right)) return 0;
    }
    return 1;
}

static int32_t fusion_operator(TREE *node, SUBR perf, const char *inputs)
{
    const OENTRY *entry = node->markup;
    return node->type == T_OPCALL && entry && entry_perf(entry) == perf &&
        !entry->init && !entry->deinit && entry->dsblksiz == sizeof(AOP) &&
        entry->outypes && !strcmp(entry->outypes, "a") &&
        entry->intypes && !strcmp(entry->intypes, inputs);
}

static void fuse_audio_mul_add(CSOUND *csound, TREE *root)
{
    for (TREE *scope = root; scope; scope = scope->next) {
      /* UDO inputs can alias caller storage. Keep global/shared pools too. */
      if (scope->type != INSTR_TOKEN || !scope->markup) continue;
      CS_VAR_POOL *pool = scope->markup;
      if (!pool->table || pool->parent || pool->varCount != pool->table->count)
        continue;
      CS_VARIABLE *var;
      int32_t count = 0;
      for (var = pool->head; var; var = var->next)
        if (++count > pool->varCount || !var->varName ||
            cs_hash_table_get(csound, pool->table, var->varName) != var) break;
      if (var || count != pool->varCount) continue;
      CS_HASH_TABLE *uses = cs_hash_table_create(csound);
      if (count_fusion_references(csound, uses, scope->right)) {
        TREE **link = &scope->right;
        while (*link && (*link)->next) {
          TREE *mul = *link, *add = mul->next;
          TREE *input = mul->right, *gain = input ? input->next : NULL;
          TREE *product = add->right, *other = product ? product->next : NULL;
          if (fusion_operator(mul, (SUBR)mulak, "ak") &&
              fusion_operator(add, (SUBR)addaa, "aa") &&
              mul->line == add->line &&
              mul->left && !mul->left->next && add->left && !add->left->next &&
              gain && !gain->next && other && !other->next) {
            CS_VARIABLE *temp = fusion_local(csound, pool, mul->left, &CS_VAR_TYPE_A);
            CS_VARIABLE *out = fusion_local(csound, pool, add->left, &CS_VAR_TYPE_A);
            CS_VARIABLE *a = fusion_local(csound, pool, input, &CS_VAR_TYPE_A);
            CS_VARIABLE *k = fusion_local(csound, pool, gain, &CS_VAR_TYPE_K);
            CS_VARIABLE *b = fusion_local(csound, pool, other, &CS_VAR_TYPE_A);
            CS_VARIABLE *read = fusion_local(csound, pool, product, &CS_VAR_TYPE_A);
            if (temp && out && a && k && b && read == temp &&
                generated_audio(temp->varName) && generated_audio(out->varName) &&
                out != temp && out != a && out != b && temp != a && temp != b) {
              int32_t *refs = cs_hash_table_get(csound, uses, temp->varName);
              if (refs && *refs == 2) {
                /* Keep the add's output and source location. The old temporary
                   stays allocated unless a later storage pass removes it. */
                gain->next = other;
                product->next = NULL;
                add->right = input;
                mul->right = NULL;
                add->markup = (void *)&audio_mul_add_entry;
                csound->Free(csound, add->value->lexeme);
                add->value->lexeme =
                    csoundParserStrdup(csound, audio_mul_add_entry.opname);
                *link = add;
                mul->next = NULL;
                csoundDeleteTree(csound, product);
                csoundDeleteTree(csound, mul);
                continue;
              }
            }
          }
          link = &(*link)->next;
        }
      }
      cs_hash_table_mfree_complete(csound, uses);
    }
}


/* Only these resolved built-ins may participate in scalar CSE. Unknown calls
   are barriers, even when their names look like arithmetic or assignment. */
static int32_t cse_scalar(CSOUND *csound, CS_VAR_POOL *pool, TREE *arg)
{
    if (!arg || !arg->value || !arg->value->lexeme || arg->left || arg->right)
      return 0;
    if (arg->type == INTEGER_TOKEN || arg->type == NUMBER_TOKEN) return 1;
    if (arg->type != T_IDENT && arg->type != T_TYPED_IDENT) return 0;
    /* Do not search parent pools, globals, array elements or struct members. */
    CS_VARIABLE *var = cs_hash_table_get(csound, pool->table, arg->value->lexeme);
    return var && !var->dimensions &&
           (var->varType == &CS_VAR_TYPE_I || var->varType == &CS_VAR_TYPE_K);
}

/* Return the execution phase, or zero for a barrier. Instruments have resolved
   scalar rates here. UDOs do not, and their arguments may alias caller storage. */
static int32_t cse_phase(CSOUND *csound, CS_VAR_POOL *pool, TREE *node)
{
    if (!node || (node->type != T_OPCALL && node->type != T_ASSIGNMENT) ||
        !node->markup || !cse_scalar(csound, pool, node->left) ||
        (node->left->type != T_IDENT && node->left->type != T_TYPED_IDENT) ||
        node->left->next) return 0;
    OENTRY *entry = node->markup;
    if (entry->deinit || (!!entry->init == !!entry_perf(entry))) return 0;
    SUBR callback = entry->init ? entry->init : entry_perf(entry);
    TREE *input = node->right;
    if (!cse_scalar(csound, pool, input)) return 0;
    if (callback == (SUBR)minit || callback == (SUBR)assign)
      return input->next ? 0 : entry->init ? 1 : 2;
    if (node->type != T_OPCALL ||
        (callback != (SUBR)addkk && callback != (SUBR)subkk &&
         callback != (SUBR)mulkk) ||
        !entry->outypes || strcmp(entry->outypes, entry->init ? "i" : "k") ||
        !entry->intypes || strcmp(entry->intypes, entry->init ? "ii" : "kk") ||
        !cse_scalar(csound, pool, input->next) || input->next->next) return 0;
    return entry->init ? 1 : 2;
}

typedef struct {
    int32_t reads, writes;
} CSE_USES;

static void cse_count_uses(CSOUND *csound, CS_HASH_TABLE *uses, TREE *args,
                            int32_t writing)
{
    for (; args; args = args->next) {
      if (args->value && args->value->lexeme && args->value->lexeme[0] == '#') {
        CSE_USES *count = cs_hash_table_get(csound, uses, args->value->lexeme);
        if (!count) {
          count = csound->Calloc(csound, sizeof(*count));
          cs_hash_table_put(csound, uses, args->value->lexeme, count);
        }
        if (writing) count->writes++;
        else count->reads++;
      }
      cse_count_uses(csound, uses, args->left, writing);
      cse_count_uses(csound, uses, args->right, writing);
    }
}

static int32_t cse_same_operand(TREE *a, TREE *b)
{
    /* Keep literal spelling and operand order. No reassociation or algebraic
       identities, including for signed zero, infinities and NaNs. */
    return a->type == b->type && !strcmp(a->value->lexeme, b->value->lexeme);
}

static void reuse_scalar_expressions(CSOUND *csound, TREE *root)
{
    for (TREE *scope = root; scope; scope = scope->next) {
      if (scope->type != INSTR_TOKEN || !scope->markup) continue;
      CS_VAR_POOL *pool = scope->markup;
      CS_HASH_TABLE *uses = cs_hash_table_create(csound);
      for (TREE *node = scope->right; node; node = node->next) {
        cse_count_uses(csound, uses, node->left, 1);
        cse_count_uses(csound, uses, node->right, 0);
      }
      /* A bounded table keeps large, mostly unique scores linear in size. */
      TREE *available[64] = {0};
      int32_t phase = 0, nextSlot = 0;
      TREE **link = &scope->right;
      while (*link) {
        TREE *node = *link;
        int32_t currentPhase = cse_phase(csound, pool, node);
        if (!currentPhase || currentPhase != phase) {
          memset(available, 0, sizeof(available));
          phase = currentPhase;
        }
        if (!currentPhase) {
          link = &node->next;
          continue;
        }
        char *output = node->left->value->lexeme;
        TREE *match = NULL;
        for (int32_t i = 0; i < 64; i++) {
          TREE *prior = available[i];
          if (!prior) continue;
          /* Writes kill the old operand definitions and the saved result. */
          if (!strcmp(output, prior->left->value->lexeme) ||
              !strcmp(output, prior->right->value->lexeme) ||
              !strcmp(output, prior->right->next->value->lexeme)) {
            available[i] = NULL;
            continue;
          }
          if (node->markup == prior->markup && node->right->next &&
              cse_same_operand(node->right, prior->right) &&
              cse_same_operand(node->right->next, prior->right->next))
            match = prior;
        }
        CSE_USES *count = output[0] == '#'
            ? cs_hash_table_get(csound, uses, output) : NULL;
        /* Replace only a generated result whose entire use is the next known
           operation in this phase. This avoids extending aliases across calls,
           branches or a later overwrite. Named variable bindings stay intact. */
        if (match && count && count->writes == 1 && count->reads > 0 &&
            cse_phase(csound, pool, node->next) == currentPhase) {
          int32_t reads = 0;
          for (TREE *arg = node->next->right; arg; arg = arg->next)
            reads += !strcmp(arg->value->lexeme, output);
          if (reads == count->reads) {
            for (TREE *arg = node->next->right; arg; arg = arg->next) {
              if (strcmp(arg->value->lexeme, output)) continue;
              csound->Free(csound, arg->value->lexeme);
              arg->value->lexeme = csoundParserStrdup(csound,
                                                      match->left->value->lexeme);
            }
            *link = node->next;
            node->next = NULL;
            csoundDeleteTree(csound, node);
            continue;
          }
        }
        if (count && count->writes == 1 && node->right->next) {
          available[nextSlot] = node;
          nextSlot = (nextSlot + 1) % 64;
        }
        link = &node->next;
      }
      cs_hash_table_mfree_complete(csound, uses);
    }
}

/* Only these resolved built-ins may produce a folded value. Comparing callback
   identities, rather than names, keeps plugin and UDO overloads out. */
static int32_t literal_operator(const TREE *node)
{
    if (node->type != T_OPCALL || !node->markup) return 0;
    const OENTRY *op = node->markup;
    const char *out = LOAD_LINK(op->outypes), *in = LOAD_LINK(op->intypes);
    if (entry_perf(op) || op->deinit || !out || !in ||
        strcmp(out, "i") || strcmp(in, "ii")) return 0;
    if (op->init == (SUBR)addkk) return '+';
    if (op->init == (SUBR)subkk) return '-';
    if (op->init == (SUBR)mulkk) return '*';
    return 0;
}

/* A literal must not replace writable storage passed to an unknown opcode.
   Keep both producer and consumer in the same init-only straight-line block.
   In particular, do not move an init result into a performance-time read. */
static int32_t literal_consumer(const TREE *node)
{
    if (literal_operator(node)) return 1;
    if ((node->type != T_OPCALL && node->type != T_ASSIGNMENT) ||
        !node->markup) return 0;
    const OENTRY *op = node->markup;
    return (op->init == (SUBR)assign || op->init == (SUBR)minit) &&
           !entry_perf(op) && !op->deinit;
}

typedef struct {
    TREE *first, *last;
    int32_t count, firstBlock, lastBlock, input;
} LITERAL_USE;

static void count_literal_uses(CSOUND *csound, CS_HASH_TABLE *uses,
                               TREE *args, int32_t block, int32_t input)
{
    for (; args; args = args->next) {
      if (args->value && !strncmp(args->value->lexeme, "#i", 2)) {
        char *name = args->value->lexeme;
        LITERAL_USE *use = cs_hash_table_get(csound, uses, name);
        if (!use) {
          use = csound->Calloc(csound, sizeof(*use));
          use->first = args;
          use->firstBlock = block;
          cs_hash_table_put(csound, uses, name, use);
        }
        use->count++;
        use->last = args;
        use->lastBlock = block;
        use->input = input;
      }
      /* Count nested references too, but never replace them as plain scalars. */
      count_literal_uses(csound, uses, args->left, block, 0);
      count_literal_uses(csound, uses, args->right, block, 0);
    }
}

static int32_t literal_value(TREE *arg, cs_float *value)
{
    if (!arg || !arg->value || arg->left || arg->right ||
        (arg->type != INTEGER_TOKEN && arg->type != NUMBER_TOKEN)) return 0;
    char *end;
    /* Match the conversion used by the runtime constant pool, including large
       integer spellings that do not fit ORCTOKEN's integer value member. */
    cs_double parsed = csoundStrtod(arg->value->lexeme, &end);
    *value = (cs_float)parsed;
    if (*value == FL(0.0)) {
      /* csoundStrtod itself returns sample precision in a pure-float build.
         Accept an explicit zero, not a nonzero mantissa that underflowed. */
      const char *tail = arg->value->lexeme + strspn(arg->value->lexeme, "+-0.");
      if (*tail != '\0' && *tail != 'e' && *tail != 'E') return 0;
    }
    return *end == '\0' && isfinite(*value) &&
           (*value == FL(0.0) || isnormal(*value));
}

static TREE *fold_scalar_literals(CSOUND *csound, TREE *root, CS_VAR_POOL *pool)
{
    CS_HASH_TABLE *uses = cs_hash_table_create(csound);
    int32_t block = 0;
    for (TREE *node = root; node; node = node->next) {
      if (node->type == INSTR_TOKEN || node->type == UDO_TOKEN) {
        node->right = fold_scalar_literals(csound, node->right, node->markup);
        ++block;
        continue;
      }
      int32_t safe = literal_consumer(node);
      if (!safe) ++block;
      count_literal_uses(csound, uses, node->left, block, 0);
      count_literal_uses(csound, uses, node->right, block, safe);
      if (!safe) ++block;
    }

    TREE **link = &root;
    while (*link) {
      TREE *node = *link;
      int32_t operation = literal_operator(node);
      TREE *out = node->left, *left = node->right;
      TREE *right = left ? left->next : NULL;
      cs_float a, b, result;
      if (!operation || !out || !out->value || out->next || out->left ||
          out->right || !right || right->next ||
          !literal_value(left, &a) || !literal_value(right, &b)) goto next;
      LITERAL_USE *use = cs_hash_table_get(csound, uses, out->value->lexeme);
      if (!use || use->count != 2 || use->first != out || !use->input ||
          use->firstBlock != use->lastBlock || use->last->left ||
          use->last->right) goto next;
      CS_VARIABLE *var = pool ? csoundFindVariableWithName(csound, pool,
                                                         out->value->lexeme) : NULL;
      if (!var || var->varType != &CS_VAR_TYPE_I) goto next;

      /* Each operation rounds to sample precision, just as its runtime callback
         does. Do not reassociate a chain or combine multiply and add. */
      if (operation == '+') result = a + b;
      else if (operation == '-') result = a - b;
      else result = a * b;
      if (!isfinite(result) || (result != FL(0.0) && !isnormal(result))) goto next;
      if (operation == '*' && a != FL(0.0) && b != FL(0.0) && result == FL(0.0))
        goto next;
      char text[64];
      int length = snprintf(text, sizeof(text),
                            sizeof(cs_float) == 4 ? "%.9g" : "%.17g", result);
      if (length < 0 || (size_t)length >= sizeof(text)) goto next;
      /* Generated literals use C syntax. Normalize the possibly multibyte
         decimal separator without changing the host's global/thread locale. */
      const char *point = localeconv()->decimal_point;
      if (*point && strcmp(point, ".")) {
        char *decimal = strstr(text, point);
        if (decimal) {
          char *fraction = decimal + strlen(point);
          *decimal = '.';
          memmove(decimal + 1, fraction, strlen(fraction) + 1);
        }
      }
      char *end;
      cs_float roundTrip = (cs_float)csoundStrtod(text, &end);
      if (*end || memcmp(&result, &roundTrip, sizeof(result))) goto next;

      /* Retain the use node's source location and siblings and the consumer's
         resolved opcode. The now-unused variable slot stays for a later pass. */
      TREE *arg = use->last;
      csound->Free(csound, arg->value->lexeme);
      csound->Free(csound, arg->value);
      arg->value = make_num(csound, text, NULL);
      /* make_num uses the host's atof; retain the value already computed. */
      arg->value->fvalue = result;
      arg->type = NUMBER_TOKEN;
      arg->markup = NULL;
      *link = node->next;
      node->next = NULL;
      csoundDeleteTree(csound, node);
      continue;
next:
      link = &node->next;
    }
    cs_hash_table_mfree_complete(csound, uses);
    return root;
}

/* Dumps are deliberately opt-in and never run in the performance callback.
   Names are numbered by first occurrence within a scope, without addresses or
   source locations. Types and callback phases describe the resolved overload;
   TREE phases are provisional until UDO classification finishes. */
typedef struct {
    CS_HASH_TABLE *names;
    CS_VAR_POOL *localPool, *globalPool;
    int32_t temporaries, labels, operations, init, perf, deinit;
} ORC_DUMP;

/* Read resolved metadata without rerunning semantic checking or creating ARGs. */
static CS_VARIABLE *dump_variable(CSOUND *csound, ORC_DUMP *dump, char *name)
{
    char *copy = csoundStrdup(csound, name);
    char *annotation = strstr(copy, "@global");
    if (annotation)
      memmove(annotation, annotation + 7, strlen(annotation + 7) + 1);
    char *state;
    char *base = cs_strtok_r(copy, ".", &state);
    CS_VAR_POOL *pools[] = {annotation ? NULL : dump->localPool,
                            dump->globalPool, csound->engineState.varPool};
    CS_VARIABLE *var = NULL;
    for (int32_t i = 0; base && !var && i < 3; i++)
      if (pools[i]) var = csoundFindVariableWithName(csound, pools[i], base);
    char *member;
    while (var && (member = cs_strtok_r(NULL, ".", &state)) != NULL)
      var = getStructMember(var->varType->members, member);
    csound->Free(csound, copy);
    return var;
}

static void dump_variable_type(CSOUND *csound, CS_VARIABLE *var)
{
    const CS_TYPE *actual = var && var->varType == &CS_VAR_TYPE_ARRAY
                             ? var->subType : var ? var->varType : NULL;
    char *display = csoundFormatTypeName(csound,
        actual ? actual->varTypeName : NULL, var ? var->dimensions : 0);
    csound->Message(csound, ":%s", display);
    csound->Free(csound, display);
}

static void dump_type(CSOUND *csound, ORC_DUMP *dump, char *name)
{
    const char *type = NULL;
    char c = *name;
    if (c == '"') type = "S";
    else if (((c >= '0' && c <= '9') && strcmp(name, "0dbfs")) ||
             c == '.' || c == '-' || c == '+') type = "c";
    else if (!strncmp(name, "__synthetic_", 12)) type = "l";
    if (type) {
      csound->Message(csound, ":%s", type);
      return;
    }
    CS_VARIABLE *var = dump_variable(csound, dump, name);
    if (var) dump_variable_type(csound, var);
    else csound->Message(csound, ":%s", is_pfield_name(name) ? "p" : "?");
}

static void dump_name(CSOUND *csound, ORC_DUMP *dump, char *name)
{
    char *member = *name == '#' ? strchr(name, '.') : NULL;
    if (member) {
      char *base = cs_strndup(csound, name, member - name);
      dump_name(csound, dump, base);
      csound->Message(csound, "%s", member);
      csound->Free(csound, base);
      return;
    }
    int temporary = name[0] == '#';
    int label = !strncmp(name, "__synthetic_", 12);
    if (temporary || label) {
      intptr_t id = (intptr_t)cs_hash_table_get(csound, dump->names, name);
      if (!id) {
        id = temporary ? ++dump->temporaries : ++dump->labels;
        cs_hash_table_put(csound, dump->names, name, (void *)id);
      }
      csound->Message(csound, "%s%d", temporary ? "t" : "L", (int)id);
    }
    else csound->Message(csound, "%s", name);
}

static void dump_entry(CSOUND *csound, ORC_DUMP *dump, const OENTRY *entry,
                       const struct udo_rates *rates)
{
    int32_t performs = entry_performs(rates, entry);
    const char *out = LOAD_LINK(entry->outypes), *in = LOAD_LINK(entry->intypes);
    dump->operations++;
    dump->init += entry->init != NULL;
    dump->perf += performs;
    dump->deinit += entry->deinit != NULL;
    csound->Message(csound, "  op %s out=%s in=%s phase=%s%s%s ",
                    entry->opname, out ? out : "", in ? in : "",
                    entry->init ? "i" : "", performs ? "p" : "",
                    entry->deinit ? "d" : "");
}

static void dump_end(CSOUND *csound, ORC_DUMP *dump)
{
    csound->Message(csound,
        "  counts ops=%d init=%d perf=%d deinit=%d temps=%d labels=%d\n",
        dump->operations, dump->init, dump->perf, dump->deinit,
        dump->temporaries, dump->labels);
    cs_hash_table_free(csound, dump->names);
}

/* Preserve the reference shape without populating cached struct markup. */
static void dump_tree_reference(CSOUND *csound, ORC_DUMP *dump, TREE *arg)
{
    if (arg->type == STRUCT_EXPR) {
      dump_tree_reference(csound, dump, arg->left);
      for (TREE *member = arg->right; member; member = member->next) {
        csound->Message(csound, ".");
        dump_tree_reference(csound, dump, member);
      }
    }
    else if (arg->type == T_ARRAY) {
      dump_tree_reference(csound, dump, arg->left);
      csound->Message(csound, "[");
      for (TREE *index = arg->right; index; index = index->next) {
        dump_tree_reference(csound, dump, index);
        if (index->next) csound->Message(csound, ",");
      }
      csound->Message(csound, "]");
    }
    else if (arg->value) dump_name(csound, dump, arg->value->lexeme);
    else csound->Message(csound, "<node:%d>", arg->type);
}

static CS_VARIABLE *dump_tree_variable(CSOUND *csound, ORC_DUMP *dump, TREE *arg)
{
    if (arg->type == STRUCT_EXPR) {
      CS_VARIABLE *var = dump_tree_variable(csound, dump, arg->left);
      const CS_TYPE *container = var ? var->varType : NULL;
      if (container == &CS_VAR_TYPE_ARRAY && arg->left->type == T_ARRAY)
        container = var->subType;
      for (TREE *member = arg->right; container && member; member = member->next) {
        var = getStructMember(container->members, member->value->lexeme);
        container = var ? var->varType : NULL;
      }
      return var;
    }
    if (arg->type == T_ARRAY) return dump_tree_variable(csound, dump, arg->left);
    return arg->value ? dump_variable(csound, dump, arg->value->lexeme) : NULL;
}

static void dump_tree_args(CSOUND *csound, ORC_DUMP *dump, TREE *args,
                           int32_t typed)
{
    csound->Message(csound, "[");
    for (; args; args = args->next) {
      dump_tree_reference(csound, dump, args);
      if (typed) {
        if (args->type == STRUCT_EXPR)
          dump_variable_type(csound, dump_tree_variable(csound, dump, args));
        else if (args->value) dump_type(csound, dump, args->value->lexeme);
        else csound->Message(csound, ":?");
      }
      if (args->next) csound->Message(csound, ",");
    }
    csound->Message(csound, "]");
}

static void dump_tree(CSOUND *csound, TREE *root, CS_VAR_POOL *localPool,
                       CS_VAR_POOL *globalPool)
{
    ORC_DUMP dump = {0};
    dump.names = cs_hash_table_create(csound);
    dump.localPool = localPool;
    dump.globalPool = globalPool;
    for (; root; root = root->next) {
      if (root->type == INSTR_TOKEN || root->type == UDO_TOKEN) {
        csound->Message(csound, " scope %s\n",
                        root->type == INSTR_TOKEN ? "instrument" : "udo");
        dump_tree_args(csound, &dump, root->left, 0);
        csound->Message(csound, "\n");
        dump_tree(csound, root->right, (CS_VAR_POOL *)root->markup, globalPool);
        csound->Message(csound, " endscope\n");
      }
      else if (root->type == LABEL_TOKEN) {
        csound->Message(csound, "  label ");
        dump_name(csound, &dump, root->value->lexeme);
        csound->Message(csound, "\n");
      }
      else if ((root->type == T_OPCALL || root->type == T_ASSIGNMENT ||
                root->type == '=' || root->type == GOTO_TOKEN ||
                root->type == IGOTO_TOKEN || root->type == KGOTO_TOKEN ||
                root->type == S_ADDIN || root->type == S_SUBIN ||
                root->type == S_MULIN || root->type == S_DIVIN) && root->markup) {
        dump_entry(csound, &dump, (OENTRY *)root->markup, NULL);
        dump_tree_args(csound, &dump, root->left, 1);
        csound->Message(csound, " <- ");
        dump_tree_args(csound, &dump, root->right, 1);
        csound->Message(csound, "\n");
      }
    }
    dump_end(csound, &dump);
}

static void dump_args(CSOUND *csound, ORC_DUMP *dump, ARGLST *args)
{
    csound->Message(csound, "[");
    if (args) for (int32_t i = 0; i < args->count; i++) {
      dump_name(csound, dump, args->arg[i]);
      dump_type(csound, dump, args->arg[i]);
      if (i + 1 < args->count) csound->Message(csound, ",");
    }
    csound->Message(csound, "]");
}

void csound_orc_dump_templates(CSOUND *csound, ENGINE_STATE *state,
                               const struct udo_rates *rates)
{
    if (!(csoundGetDebug(csound) & DEBUG_OPTIMIZER)) return;
    csound->Message(csound, "ORC-OPT templates phase=resolved\n");
    for (INSTRTXT *ip = state->instxtanchor.nxtinstxt; ip; ip = ip->nxtinstxt) {
      ORC_DUMP dump = {0};
      dump.names = cs_hash_table_create(csound);
      dump.localPool = ip->varPool;
      dump.globalPool = state->varPool;
      csound->Message(csound, " scope %s\n", ip->insname ? ip->insname : "instrument");
      for (OPTXT *op = ip->nxtop; op; op = op->nxtop) {
        if (!op->t.oentry) continue;
        if (!strcmp(op->t.oentry->opname, "$label")) {
          csound->Message(csound, "  label ");
          dump_name(csound, &dump, op->t.opcod);
          csound->Message(csound, "\n");
          continue;
        }
        dump_entry(csound, &dump, op->t.oentry, rates);
        dump_args(csound, &dump, op->t.outlist);
        csound->Message(csound, " <- ");
        dump_args(csound, &dump, op->t.inlist);
        csound->Message(csound, "\n");
      }
      if (ip->varPool) {
        size_t audioBytes = 0;
        int32_t audioVariables = 0, allocatedTemps = 0;
        for (CS_VARIABLE *v = ip->varPool->head; v; v = v->next) {
          if (v->varName[0] == '#') allocatedTemps++;
          if (!strcmp(v->varType->varTypeName, "a")) {
            audioVariables++;
            audioBytes += v->memBlockSize;
          }
        }
        csound->Message(csound,
            "  storage pool_bytes=%d allocated_temps=%d audio_vars=%d "
            "audio_template_bytes=%zu\n", ip->varPool->poolSize,
            allocatedTemps, audioVariables, audioBytes);
      }
      dump_end(csound, &dump);
      csound->Message(csound, " endscope\n");
    }
    csound->Message(csound, "ORC-OPT end\n");
}

/* Simplification may unlink a producer as soon as it replaces the producer's
   last use. An unused variable-pool slot then does not imply that the opcode
   still runs; pool storage and the instruction chain have separate lifetimes.

   Add a separate unused-result pass only for a concrete chain left by an earlier
   transform. It must count uses across the whole scope, including init, perf and
   reinit, and prove the producer's entire lifecycle unobservable. An ignored
   result alone does not justify dropping warnings, state changes, or init/deinit
   work. Preserve named assignments and unknown/plugin/UDO calls. */

/* Mark reads and writes in every phase, including branches and reinit regions.
   Opaque argument metadata could retain a binding that this walk cannot see. */
static int32_t mark_pool_references(CSOUND *csound, TREE *node,
                                    CS_HASH_TABLE *used)
{
    for (; node; node = node->next) {
      int32_t opcode = node->type == T_OPCALL || node->type == T_ASSIGNMENT ||
          node->type == '=' || node->type == GOTO_TOKEN ||
          node->type == IGOTO_TOKEN || node->type == KGOTO_TOKEN ||
          node->type == S_ADDIN || node->type == S_SUBIN ||
          node->type == S_MULIN || node->type == S_DIVIN;
      if (node->markup && !opcode && node->markup != &SYNTHESIZED_ARG)
        return 0;
      if (node->value && node->value->lexeme && node->value->lexeme[0] == '#') {
        /* Also retain a base named through a member or scope annotation. */
        char *name = node->value->lexeme;
        size_t length = strcspn(name, ".@");
        char *base = cs_strndup(csound, name, length);
        if (!cs_hash_table_get_key(csound, used, base))
          cs_hash_table_put(csound, used, base, NULL);
        csound->Free(csound, base);
      }
      if (!mark_pool_references(csound, node->left, used) ||
          !mark_pool_references(csound, node->right, used)) return 0;
    }
    return 1;
}

static int32_t unused_numeric_temporary(CSOUND *csound, CS_VARIABLE *var,
                                        CS_HASH_TABLE *used)
{
    const char *name = var->varName;
    if (!name || name[0] != '#' || !name[1] || !name[2] ||
        !((name[1] == 'i' && var->varType == &CS_VAR_TYPE_I) ||
          (name[1] == 'k' && var->varType == &CS_VAR_TYPE_K) ||
          (name[1] == 'a' && var->varType == &CS_VAR_TYPE_A))) return 0;
    const char *digit = name + 2;
    if (*digit < '0' || *digit > '9') return 0;
    while (*digit >= '0' && *digit <= '9') digit++;
    return !*digit && !var->dimensions && !var->subType && !var->refCount &&
        !var->ctx && !var->memBlock &&
        !cs_hash_table_get_key(csound, used, var->varName);
}

/* Run after expression rewrites, before instr_prep creates runtime bindings.
   These are the new parse's instrument pools, never a live instance's storage.
   Leave UDO, global and parent pools alone until their ownership is as clear.
   Keeping synthArgCount avoids reusing a generated name later in compilation. */
static void prune_unused_temporaries(CSOUND *csound, TREE *root,
                                     TYPE_TABLE *types)
{
    for (; root; root = root->next) {
      if (root->type != INSTR_TOKEN) continue;
      CS_VAR_POOL *pool = root->markup;
      if (!pool || !pool->table || pool->parent ||
          pool == types->instr0LocalPool || pool == types->globalPool) continue;

      /* Extra hash aliases or replaced entries make ownership uncertain. */
      int32_t count = 0;
      CS_VARIABLE *last = NULL, *var;
      for (var = pool->head; var; var = var->next) {
        if (!var->varName || ++count > pool->varCount ||
            cs_hash_table_get(csound, pool->table, var->varName) != var) break;
        last = var;
      }
      if (var || count != pool->varCount || count != pool->table->count ||
          last != pool->tail) continue;

      CS_HASH_TABLE *used = cs_hash_table_create(csound);
      if (mark_pool_references(csound, root->right, used)) {
        CS_VARIABLE **link = &pool->head;
        last = NULL;
        while ((var = *link) != NULL) {
          if (unused_numeric_temporary(csound, var, used)) {
            char *key = cs_hash_table_get_key(csound, pool->table, var->varName);
            cs_hash_table_remove(csound, pool->table, var->varName);
            csound->Free(csound, key); /* remove does not free the key/value */
            *link = var->next;
            csound->Free(csound, var->varName);
            csound->Free(csound, var);
            pool->varCount--;
          }
          else {
            last = var;
            link = &var->next;
          }
        }
        pool->tail = last;
        if (pool->varCount != count) csoundRecalculateVarPoolMemory(csound, pool);
      }
      cs_hash_table_free(csound, used);
    }
}

TREE *csound_orc_optimize(CSOUND *csound, TREE *root, TYPE_TABLE *types)
{
    int32_t *selection = csoundQueryGlobalVariable(csound, "__orc_optimizer");
    int32_t passes = selection ? *selection : CSOUND_OPT_DEFAULT;
    int32_t dump = csoundGetDebug(csound) & DEBUG_OPTIMIZER;
    if (dump) {
      csound->Message(csound, "ORC-OPT before phase=provisional\n");
      dump_tree(csound, root, types->instr0LocalPool, types->globalPool);
      csound->Message(csound, "ORC-OPT end\n");
    }
    if (passes & CSOUND_OPT_CONSTANT_FOLDING)
      root = fold_scalar_literals(csound, root, types->instr0LocalPool);
    if (passes & CSOUND_OPT_CSE) reuse_scalar_expressions(csound, root);
    /* Fusion matches generated results, so it runs before they get their name. */
    if (passes & CSOUND_OPT_AUDIO_MUL_ADD) fuse_audio_mul_add(csound, root);
    if (passes & CSOUND_OPT_COPY_REMOVAL) remove_copies(csound, root);
    if (passes & CSOUND_OPT_UNUSED_TEMPORARY_REMOVAL)
      prune_unused_temporaries(csound, root, types);
    if (dump) {
      csound->Message(csound, "ORC-OPT after phase=provisional\n");
      dump_tree(csound, root, types->instr0LocalPool, types->globalPool);
      csound->Message(csound, "ORC-OPT end\n");
    }
    return root;
}

