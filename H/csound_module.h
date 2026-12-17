/*
    csound_module.h:

    Copyright (C) 2025 Csound Developers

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
    Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA
    02110-1301 USA
*/

#ifndef CSOUND_MODULE_H
#define CSOUND_MODULE_H

#include "csoundCore.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cs_module_instrument {
    CS_MODULE *module;
    CS_MODULE *bindings;          /* Only needed through instr_prep. */
    CS_MODULE_DEPENDENCIES dependencies;
} CS_MODULE_INSTRUMENT;

struct cs_module_state {
    CS_HASH_TABLE *modules;
    CS_MODULE *current_module, *root_module;
    char *csd_source;              /* Canonical origin of a file-mode host CSD. */
    int32_t next_module_id;
    uint64_t next_publication;
    CS_HASH_TABLE *pool_bindings, *variable_owners;
    CS_HASH_TABLE *instruments;
    CS_HASH_TABLE *type_names, *type_signatures, *type_owners;
    CS_HASH_TABLE *public_opcodes, *compiler_opcodes;
};

CS_HASH_TABLE *csoundModuleBindings(CSOUND *, const CS_VAR_POOL *, int create);
void csoundFreeModuleBindings(CSOUND *, CS_VAR_POOL *);
void csoundPublishBindings(CSOUND *, CS_HASH_TABLE *target, CS_HASH_TABLE *local);
CS_MODULE_INSTRUMENT *csoundModuleInstrument(CSOUND *, const INSTRTXT *);
void csoundFreeModuleInstrument(CSOUND *, const INSTRTXT *);

/* The compiler can resolve a queued definition before the engine publishes
   its template. Only a completed initializer makes the values usable. */
enum {
    CS_MODULE_UNPUBLISHED, CS_MODULE_PUBLISHED, CS_MODULE_INITIALIZING,
    CS_MODULE_READY, CS_MODULE_FAILED
};

struct cs_module {
    CS_MODULE *owner;              /* Root edits share an identity, not parser storage. */
    CS_MODULE *compiler_scope;     /* Chain of edits awaiting collection after merge. */
    char *name;
    char *file_path;                /* Canonical file identity; NULL for root. */
    int32_t id;
    CS_HASH_TABLE *opcodes;        /* Name -> complete OENTRY list. */
    CS_HASH_TABLE *aliases;        /* Import aliases in this module only. */
    CS_HASH_TABLE *types;
    CS_HASH_TABLE *type_bindings;   /* Borrowed imported types, below local definitions. */
    CS_VAR_POOL *varPool;
    TREE *ast;
    INSTRTXT *instr0;
    bool is_loading;
    int32_t published;             /* Set by the merge thread after preparation. */
    int32_t type_count;            /* Types that still need this edit's identity. */
    CS_HASH_TABLE *resolved_aliases, *resolved_variables;
    int32_t init_state;
    CS_MODULE_DEPENDENCIES required; /* Unready dependencies of this edit, in order. */
    OPCODINFO *checking_udo;        /* Root overload whose body is being verified. */
    CS_MODULE **imports;
    CS_HASH_TABLE **import_info;   /* Selected source names, NULL for wildcard. */
    int32_t import_count;
};

void csoundRequireModule(CSOUND *, CS_MODULE *scope, CS_MODULE *source);
void csoundRequireModuleVariable(CSOUND *, CS_MODULE *scope, const char *, CS_VARIABLE *);
CS_MODULE *csoundBeginModuleUpdate(CSOUND *csound);
void csoundAcceptModuleUpdate(CSOUND *csound, CS_MODULE *scope);
void csoundDiscardModuleUpdate(CSOUND *csound, CS_MODULE *scope);
static inline CS_MODULE *csoundModuleOwner(CS_MODULE *module) {
    return module != NULL && module->owner != NULL ? module->owner : module;
}

const char *csoundModuleTypeSignature(CSOUND *, const CS_TYPE *);
void csoundReportModuleTypeOrigins(CSOUND *, const char *signature);
int csoundRegisterModuleType(CSOUND *, CS_MODULE *, const char *, const CS_TYPE *);
CS_MODULE *csoundModuleTypeOwner(CSOUND *, const CS_TYPE *);
void csoundUnregisterModuleType(CSOUND *, const CS_TYPE *);
void csoundPublishModuleTypes(CSOUND *, CS_MODULE *);
typedef enum {
    CS_SIGNATURE_COMPILER,
    CS_SIGNATURE_PUBLIC,
    CS_SIGNATURE_PLUGIN
} CS_SIGNATURE_MODE;
char *csoundModuleSignature(CSOUND *, const char *, CS_SIGNATURE_MODE);
const OENTRY *csoundPublicOpcode(CSOUND *, const OENTRY *);
OENTRY *csoundCompilerOpcode(CSOUND *, OENTRY *);
const CS_TYPE *csoundResolveModuleType(CSOUND *, const char *);
MODULE_STATE *csoundGetModuleState(CSOUND *csound);
CS_MODULE *csoundCreateRootModule(CSOUND *csound);
CS_MODULE *csoundGetOrLoadModule(CSOUND *csound, const char *path);
CS_VARIABLE *csoundFindModuleVariable(CSOUND *csound, CS_MODULE *module,
                                     const char *name);
CS_VARIABLE *csoundFindSystemVariable(CSOUND *csound, const char *name);
const CS_TYPE *csoundFindModuleType(CSOUND *csound, CS_MODULE *module,
                                   const char *name);
CONS_CELL *csoundFindModuleOpcodes(CSOUND *csound, CS_MODULE *module,
                                  const char *name);
CS_MODULE *csoundFindModuleByAlias(CSOUND *csound, const char *alias);
int csoundProcessImportStatements(CSOUND *csound, CS_MODULE *source,
                                  TREE *tree, CS_VAR_POOL *pool);
int csoundIsItemImportAllowed(CSOUND *csound, CS_MODULE *target,
                              CS_MODULE *source, const char *name);
char *csoundModuleInstrumentName(CSOUND *csound, CS_MODULE *module,
                                 const char *name);

#ifdef __cplusplus
}
#endif
#endif
