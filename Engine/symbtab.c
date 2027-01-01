
/*
    symbtab.c:

    Copyright (C) 2006
    John ffitch, Steven Yi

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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "csoundCore.h"
#include "tok.h"
#include "csound_orc.h"
#include "udo.h"
#include "namedins.h"
#include "interlocks.h"
#include "csound_orc_semantics.h"
#include "engine_clock.h"
#include "csound_standard_types.h"
#include "csound_orc_compile.h"
#include "opcode.h"

#ifndef PARSER_DEBUG
#define PARSER_DEBUG (0)
#endif

static char* map_udo_in_arg_type(char* in) {
    if(strlen(in) == 1) {
      if (strchr("ijopqvh", *in) != NULL) {
          return "i";
      } else if (strchr("kKOJPV", *in) != NULL) {
          return "k";
      }
    }
    return in;
}

static char* map_udo_out_arg_type(char* in) {
    if (strlen(in) == 1 && *in == 'K') {
        return "k";
    }
    return in;
}

/**
 *
  This function takes in the arguments from useropinfo in OENTRY and
  parses them, filling the OENTRY input and output types and creating
  the argument lists for xinset/xouset in insert.c argument
  pointerlists, stored in useropinfo->in_ndx_list and
  useropinfo->out_ndx_list.

  The argument lists are terminated by a -1 and are set in the
  following order:
  i-var args (i-time vars)
  S-var args (strings)
  i-arrays
  a-vars
  k-vars
  f-sigs
  arrays (a,k,f)

  This order is fixed and followed up in xinset/xoutset and
  useropcd1, useropcd2.

 Original code - IV Oct 12 2002
 modified by VL for Csound 6

    VL: 9.2.22 we are disabling the unused and confusing feature of
    a hidden local sampling rate parameter on 7.x

    Array Type Format Contract:
    ---------------------------
    This function calls split_args() which takes EXTERNAL format input
    (from OENTRY.intypes/outypes) and returns INTERNAL format output.

    After split_args(), array types are in INTERNAL format:
      - "[k]" for 1D k-rate array
      - "[[a]" for 2D audio array
      - "[:MyType;]" for UDT array

    The code below (line ~130: if (*in_arg == '[')) expects this
    INTERNAL format where dimension brackets precede the type.
*/
static int32_t parse_udo_arg_list(CSOUND *csound, OPCODINFO *inm,
                                  char **args, bool isInput, int32_t *err)
{
    int32_t i = 0;
    char typeSpecifier[256];
    char tempName[20];
    ARRAY_VAR_INIT varInit;
    CS_VAR_POOL *pool = isInput ? inm->in_arg_pool : inm->out_arg_pool;
    const char *dir = isInput ? "input" : "output";

    if (*args[0] == '0') {
      return 0;
    }

    while (args[i] != NULL) {
      char *arg = args[i];
      snprintf(tempName, sizeof(tempName), "%s%d", isInput ? "in" : "out", i);

      if (*arg == '[') {
        int32_t dimensions = 0;
        char *end;
        while (*arg == '[') {
          dimensions += 1;
          arg += 1;
        }

        end = arg;
        while (*end != '\0' && *end != ']') {
          end++;
        }
        if (*end != ']') {
          synterr(csound,
                  Str("invalid %s array type for opcode %s: missing ']' in '%s'\n"),
                  dir, inm->name, args[i]);
          (*err)++;
          i++;
          continue;
        }
        size_t length = (size_t)(end - arg);
        if (length >= sizeof(typeSpecifier)) {
          length = sizeof(typeSpecifier) - 1;
        }
        memcpy(typeSpecifier, arg, length);
        typeSpecifier[length] = '\0';
        const CS_TYPE *type =
          csoundGetTypeWithVarTypeName(csound->typePool, typeSpecifier);

        if (UNLIKELY(type == NULL)) {
          synterr(csound, Str("invalid %s array type '%s' for opcode %s\n"),
                  dir, args[i], inm->name);
          (*err)++;
          i++;
          continue;
        }

        varInit.dimensions = dimensions;
        varInit.type = type;
        CS_VARIABLE *var = csoundCreateVariable(csound, csound->typePool,
                                                &CS_VAR_TYPE_ARRAY,
                                                tempName, &varInit);
        var->dimensions = dimensions;
        csoundAddVariable(csound, pool, var);
      } else {
        char *mapped;
        // Preserve :TypeName; UDT entries directly on both inputs and outputs
        if (arg[0] == ':' && strchr(arg, ';') != NULL) {
          mapped = arg;
        } else {
          mapped = isInput ? map_udo_in_arg_type(arg)
                           : map_udo_out_arg_type(arg);
        }

        const CS_TYPE *type =
          csoundGetTypeWithVarTypeName(csound->typePool, mapped);

        if (UNLIKELY(type == NULL)) {
          synterr(csound, Str("invalid %s type '%s' for opcode %s\n"),
                  dir, args[i], inm->name);
          (*err)++;
          i++;
          continue;
        }

        CS_VARIABLE *var = csoundCreateVariable(csound, csound->typePool,
                                                type, tempName, type);
        csoundAddVariable(csound, pool, var);
      }
      i++;
    }
    return i;
}

static int32_t parse_opcode_args(CSOUND *csound, OENTRY *opc,
                                 OPCODINFO *inm)
{
    if (inm == NULL) {
      synterr(csound, Str("invalid opcode info for opcode %s\n"),
              opc && opc->opname ? opc->opname : "(unknown)");
      return NOTOK;
    }
    char** in_args;
    char** out_args;
    int32_t err = 0;
    int32_t n = 0;

    in_args = split_args(csound, inm->intypes);
    out_args = split_args(csound, inm->outtypes);

    if (UNLIKELY(in_args == NULL)) {
      synterr(csound,
              Str("invalid input argument types found for opcode %s: %s\n"),
              inm->name, inm->intypes);
      err++;
    }
    if (UNLIKELY(out_args == NULL)) {
      synterr(csound,
              Str("invalid output argument types found for opcode %s: %s\n"),
              inm->name, inm->outtypes);
      err++;
    }

    if (UNLIKELY(err > 0)) goto early_exit;

    inm->inchns = parse_udo_arg_list(csound, inm, in_args, true, &err);
    inm->outchns = parse_udo_arg_list(csound, inm, out_args, false, &err);

    opc->dsblksiz = (uint16) (sizeof(UOPCODE) +
                              sizeof(cs_float*) * (inm->inchns + inm->outchns));
    opc->dsblksiz = ((opc->dsblksiz + (uint16) 15)
                     & (~((uint16) 15)));   /* align (needed ?) */
    opc->intypes = csoundStrdup(csound, (inm->intypes[0] == '0') ? "" :
                                                                 inm->intypes);
    opc->outypes = csoundStrdup(csound, (inm->outtypes[0] == '0') ? "" :
                                                                 inm->outtypes);
    // Keep the internal format for type matching - do NOT apply map_args here

early_exit:
    if(in_args != NULL) {
      while(in_args[n] != NULL)  {
        csound->Free(csound, in_args[n]);
        n++;
      }
      csound->Free(csound, in_args);
    }
    if (out_args != NULL) {
      n = 0;
      while(out_args[n] != NULL)  {
        csound->Free(csound, out_args[n]);
        n++;
      }
      csound->Free(csound, out_args);
    }
    return err;
}


static void free_udo_arg_pool(CSOUND *csound, CS_VAR_POOL *pool)
{
    CS_VARIABLE *var;
    if (pool == NULL) {
      return;
    }
    for (var = pool->head; var != NULL; var = var->next) {
      csound->Free(csound, var->varName);
    }
    csoundFreeVarPool(csound, pool);
}

/* Called under the registry mutex, which also guards struct rollback.
   A rolled-back struct can leave an incomplete declaration. Rebuild only
   those pools and keep the matching signature visible throughout. */
static int32_t restore_declared_pools(CSOUND *csound, void *data)
{
    OPCODINFO *info = data;
    if (info->in_arg_pool->varCount == info->inchns &&
        info->out_arg_pool->varCount == info->outchns)
      return OK;

    OPCODINFO args = {0};
    OENTRY entry = {0};
    entry.opname = args.name = info->name;
    args.intypes = info->intypes;
    args.outtypes = info->outtypes;
    args.in_arg_pool = csoundCreateVarPool(csound);
    args.out_arg_pool = csoundCreateVarPool(csound);
    int32_t result = parse_opcode_args(csound, &entry, &args);
    csound->Free(csound, entry.intypes);
    csound->Free(csound, entry.outypes);
    if (result == OK) {
      free_udo_arg_pool(csound, info->in_arg_pool);
      free_udo_arg_pool(csound, info->out_arg_pool);
      info->in_arg_pool = args.in_arg_pool;
      info->out_arg_pool = args.out_arg_pool;
    } else {
      free_udo_arg_pool(csound, args.in_arg_pool);
      free_udo_arg_pool(csound, args.out_arg_pool);
    }
    return result;
}

typedef struct {
    OENTRY *entry;
    char *outtypes, *intypes;
    bool newStyle;
    long parse;
    int32_t claimed;
} UDO_COMPLETION;

/* Called under the registry mutex. The declaration keeps its entry, so calls
   compiled before still refer to it. Other threads can be reading the old
   signature and pools: they stay allocated until reset. */
static int32_t complete_declaration(CSOUND *csound, void *data)
{
    UDO_COMPLETION *definition = data;
    OENTRY *opc = definition->entry, parsedEntry = {0};
    OPCODINFO *declInfo = opc->useropinfo, parsedInfo = {0};
    /* Only a definition changes the flag, and it holds the mutex as well. */
    if (!(opc->flags & UNDEFINED)) return OK;
    int32_t rankChanged = strcmp(declInfo->intypes, definition->intypes) ||
                          strcmp(declInfo->outtypes, definition->outtypes);
    if (!rankChanged) {
      if (restore_declared_pools(csound, declInfo) != OK) return NOTOK;
    }
    else {
      parsedEntry.opname = parsedInfo.name = opc->opname;
      parsedInfo.intypes = csoundStrdup(csound, definition->intypes);
      parsedInfo.outtypes = csoundStrdup(csound, definition->outtypes);
      parsedInfo.in_arg_pool = csoundCreateVarPool(csound);
      parsedInfo.out_arg_pool = csoundCreateVarPool(csound);
      if (UNLIKELY(parse_opcode_args(csound, &parsedEntry, &parsedInfo) != OK)) {
        csound->Free(csound, parsedEntry.intypes);
        csound->Free(csound, parsedEntry.outypes);
        csound->Free(csound, parsedInfo.intypes);
        csound->Free(csound, parsedInfo.outtypes);
        free_udo_arg_pool(csound, parsedInfo.in_arg_pool);
        free_udo_arg_pool(csound, parsedInfo.out_arg_pool);
        return NOTOK;
      }
    }
    int32_t state = live_tables_lock(csound);
    if (rankChanged) {
      /* The rank leaves the argument counts and the block size as they were. */
      PUBLISH(declInfo->intypes, parsedInfo.intypes);
      PUBLISH(declInfo->outtypes, parsedInfo.outtypes);
      PUBLISH(declInfo->in_arg_pool, parsedInfo.in_arg_pool);
      PUBLISH(declInfo->out_arg_pool, parsedInfo.out_arg_pool);
      PUBLISH(opc->intypes, parsedEntry.intypes);
      PUBLISH(opc->outypes, parsedEntry.outypes);
    }
    declInfo->newStyle = definition->newStyle;
    ATOMIC_SET(declInfo->parse, definition->parse);
    ATOMIC_SET(opc->flags, opc->flags & ~UNDEFINED);
    ATOMIC_INCR(csound->opcode_def_generation);
    live_tables_unlock(csound, state);
    definition->claimed = 1;
    return OK;
}

/* Makes a declaration the definition of this parse. Only one parse can: when
   another did so since, this definition replaces that one as any other does. */
int32_t complete_udo_declaration(CSOUND *csound, OENTRY *opc, bool newStyle,
                                 char *outtypes, char *intypes,
                                 const TYPE_TABLE *typeTable)
{
    UDO_COMPLETION definition = {opc, outtypes, intypes, newStyle,
                                 typeTable->parse, 0};
    if (UNLIKELY(with_opcode_registry_lock(csound, complete_declaration,
                                           &definition) != OK))
      return -3;
    return definition.claimed ? 0 :
      add_udo_definition(csound, newStyle, opc->opname, outtypes, intypes, 0,
                         typeTable, NULL);
}

/* Finds the entry a definition or declaration with this signature replaces or
   completes, NULL if none. A definition may complete a forward declaration of
   any array rank. Two declarations or two definitions cannot overload by rank
   alone: returns 0 for those. */
static int32_t find_udo_entry(CSOUND *csound, char *opname, const char *outtypes,
                              const char *intypes, int32_t flags, OENTRY **found)
{
    OENTRIES *entries = find_opcode2(csound, opname);
    int32_t allowed = 1;
    *found = resolve_opcode_exact(csound, entries, outtypes, intypes);
    if (*found == NULL && (strchr(intypes, '[') || strchr(outtypes, '['))) {
      const char *in = strcmp(intypes, "0") ? intypes : "";
      const char *out = strcmp(outtypes, "0") ? outtypes : "";
      for (int32_t i = 0; i < entries->count; i++) {
        OENTRY *entry = entries->entries[i];
        if (same_overload_args(in, LOAD_LINK(entry->intypes)) &&
            same_overload_args(out, LOAD_LINK(entry->outypes))) {
          if ((ATOMIC_GET(entry->flags) & UNDEFINED) &&
              entry->useropinfo != NULL &&
              !(flags & UNDEFINED))
            *found = entry;
          else allowed = 0;
          break;
        }
      }
    }
    csound->Free(csound, entries);
    return allowed;
}

typedef struct {
    const OENTRY *entry;
    OPCODINFO *info;
    int32_t flags, isRedefinition;
    int32_t outdated;      /* another parse changed what the lookup finds */
} UDO_REGISTRATION;

/* Called under the registry mutex. Other parses register too, so what this one
   found before it built the entry may not hold any more. */
static int32_t register_definition(CSOUND *csound, void *data)
{
    UDO_REGISTRATION *definition = data;
    const OPCODINFO *info = definition->info;
    OENTRY *current;
    if (!find_udo_entry(csound, info->name, info->outtypes, info->intypes,
                        definition->flags, &current) ||
        (current != NULL &&
         (!definition->isRedefinition ||
          ((ATOMIC_GET(current->flags) & UNDEFINED) &&
           current->useropinfo != NULL)))) {
      definition->outdated = 1;
      return CSOUND_ERROR;
    }
    return register_udo_entry(csound, definition->entry,
                              definition->isRedefinition, definition->info);
}

/** Adds a UDO definition as an T_OPCODE or T_OPCODE0 type to the symbol table
 * used at parse time.  An OENTRY is also added at this time so that at
 * verification time the opcode can be looked up to get its signature.
 */
int32_t add_udo_definition(CSOUND *csound, bool newStyle, char *opname,
                           char *outtypes, char *intypes, int32_t flags,
                           const TYPE_TABLE *typeTable, OENTRY **pending) {

    OENTRY    tmpEntry, *opc;
    OPCODINFO *inm;
    int32_t isRedefinition = 0;

    if (UNLIKELY(!check_instr_name(opname))) {
      synterr(csound, Str("invalid name for opcode\n"));
      return -1;
    }

    if (!find_udo_entry(csound, opname, outtypes, intypes, flags, &opc)) {
      synterr(csound, Str("cannot overload %s by array rank alone\n"), opname);
      return -1;
    }

    /* check if opcode is already defined */
    if (UNLIKELY(opc != NULL)) {

      if ((ATOMIC_GET(opc->flags) & UNDEFINED) && opc->useropinfo != NULL) {
        /* Recursive calls can already use the declaration. Only a new UDO
           needs registration before the compiler checks its body. */
        if (pending != NULL) {
          *pending = opc;
          return 0;
        }
        if (flags & UNDEFINED)
          return with_opcode_registry_lock(csound, restore_declared_pools,
                                           opc->useropinfo) == OK ? 0 : -3;
        return complete_udo_declaration(csound, opc, newStyle,
                                        outtypes, intypes, typeTable);
      }

      /* IV - Oct 31 2002: redefine old opcode if possible */
      if (UNLIKELY(!strcmp(opname, "instr") ||
                   !strcmp(opname, "endin") ||
                   !strcmp(opname, "opcode") ||
                   !strcmp(opname, "endop") ||
                   !strcmp(opname, "$label") ||
                   !strcmp(opname, "pset") ||
                   !strcmp(opname, "xin") ||
                   !strcmp(opname, "xout") ||
                   !strcmp(opname, "subinstr"))) {
        synterr(csound, Str("cannot redefine %s\n"), opname);
        return -2;
      }
      csound->Message(csound,
                      Str("WARNING: redefined opcode: %s\n"), opname);
      isRedefinition = 1;
    }
    /* IV - Oct 31 2002 */
    /* store the name in a linked list (note: must use csound->Calloc) */
    inm = (OPCODINFO *) csound->Calloc(csound, sizeof(OPCODINFO));
    inm->name = csoundStrdup(csound, opname);
    inm->newStyle = newStyle;
    inm->latest = inm;
    inm->parse = typeTable->parse;
    /* Duplicate strings to avoid dangling pointers to parser-allocated memory */
    inm->intypes = csoundStrdup(csound, intypes);
    inm->outtypes = csoundStrdup(csound, outtypes);
    inm->in_arg_pool = csoundCreateVarPool(csound);
    inm->out_arg_pool = csoundCreateVarPool(csound);

    /* Validate argument signatures before linking OPCODINFO or adding an OENTRY
       so a failed UDO definition never leaves a half-initialized opcode entry. */
    OENTRY parsedEntry = {0};
    parsedEntry.opname = (char *)opname;

    if (UNLIKELY(parse_opcode_args(csound, &parsedEntry, inm) != 0)) {
      csound->Free(csound, parsedEntry.intypes);
      csound->Free(csound, parsedEntry.outypes);
      csound->Free(csound, inm->name);
      csound->Free(csound, inm->intypes);
      csound->Free(csound, inm->outtypes);
      free_udo_arg_pool(csound, inm->in_arg_pool);
      free_udo_arg_pool(csound, inm->out_arg_pool);
      csound->Free(csound, inm);
      return -3;
    }

    /* Prepend a fresh entry for redefinitions so existing instances can
       continue to use the entry they were compiled against. */
    opc = find_opcode(csound, "##userOpcode");
    memcpy(&tmpEntry, opc, sizeof(OENTRY));
    tmpEntry.opname = csoundStrdup(csound, opname);
    tmpEntry.dsblksiz = parsedEntry.dsblksiz;
    tmpEntry.intypes = parsedEntry.intypes;
    tmpEntry.outypes = parsedEntry.outypes;
    tmpEntry.flags |= flags;

    UDO_REGISTRATION definition = {&tmpEntry, inm, flags, isRedefinition, 0};
    if (UNLIKELY(with_opcode_registry_lock(csound, register_definition,
                                           &definition) != CSOUND_SUCCESS)) {
      /* The entry may already be linked if publishing its OpcodeDef failed. */
      if (inm->oentry != NULL)
        return -3;
      csound->Free(csound, tmpEntry.opname);
      csound->Free(csound, parsedEntry.intypes);
      csound->Free(csound, parsedEntry.outypes);
      csound->Free(csound, inm->name);
      csound->Free(csound, inm->intypes);
      csound->Free(csound, inm->outtypes);
      free_udo_arg_pool(csound, inm->in_arg_pool);
      free_udo_arg_pool(csound, inm->out_arg_pool);
      csound->Free(csound, inm);
      return !definition.outdated ? -3 :
        add_udo_definition(csound, newStyle, opname, outtypes, intypes, flags,
                           typeTable, pending);
    }
    return 0;
}

int32_t is_udo_of_parse(const TYPE_TABLE *typeTable, const OENTRY *entry)
{
    return entry != NULL && entry->init == (SUBR) useropcdset &&
      entry->useropinfo != NULL &&
      (entry == typeTable->pendingUdo ||
       ATOMIC_GET(((OPCODINFO *) entry->useropinfo)->parse) ==
         typeTable->parse);
}

/* A parse and its compile stay on one thread, and count the errors they find
   from zero. */
int32_t *orc_error_count(void)
{
    static ORC_THREAD_LOCAL int32_t errors;
    return &errors;
}

void synterr(CSOUND *csound, const char *s, ...)
{
    va_list args;
    va_start(args, s);
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 199901L
    va_list args_copy;
    va_copy(args_copy, args);
#endif
    csoundErrMsgV(csound, "\nsyntax error, ", s, args);
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 199901L
    if(csoundGetDebug(csound)) {
    // Also echo semantic errors to the normal message channel to make them visible in verbose runs
     csound->Message(csound, "SEMERR: ");
     csoundMessageV(csound, 0, s, args_copy);
    }
    va_end(args_copy);
#endif
    va_end(args);
    ++*orc_error_count();
}
