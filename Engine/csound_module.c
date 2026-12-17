/*
    csound_module.c:

    Copyright (C) 2024 Csound Developers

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

#include "csoundCore.h"
#include "corfile.h"
#include "csound_data_structures_internal.h"
#include "csound_module.h"
#include "csound_orc.h"
#include "csound_standard_types.h"
#include "environ.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

MODULE_STATE *csoundGetModuleState(CSOUND *csound)
{
    if (csound->module_state == NULL)
        csound->module_state = csound->Calloc(csound, sizeof(MODULE_STATE));
    return csound->module_state;
}

/* Public structs retain their develop layout; only module-aware objects need
   these private records. Pointer keys are copied by the existing hash table. */
static void pointer_key(char *key, size_t size, const void *pointer)
{
    snprintf(key, size, "%p", pointer);
}

CS_HASH_TABLE *csoundModuleBindings(CSOUND *csound, const CS_VAR_POOL *pool, int create)
{
    MODULE_STATE *state = csound->module_state;
    if (state == NULL && !create) return NULL;
    if (state == NULL) state = csoundGetModuleState(csound);
    if (state->pool_bindings == NULL) {
        if (!create) return NULL;
        state->pool_bindings = cs_hash_table_create(csound);
    }
    char key[2 * sizeof(void *) + 3];
    pointer_key(key, sizeof(key), pool);
    CS_HASH_TABLE *bindings = cs_hash_table_get(csound, state->pool_bindings, key);
    if (bindings == NULL && create) {
        bindings = cs_hash_table_create(csound);
        cs_hash_table_put(csound, state->pool_bindings, key, bindings);
    }
    return bindings;
}

void csoundFreeModuleBindings(CSOUND *csound, CS_VAR_POOL *pool)
{
    CS_HASH_TABLE *bindings = csoundModuleBindings(csound, pool, 0);
    if (bindings == NULL) return;
    char key[2 * sizeof(void *) + 3];
    pointer_key(key, sizeof(key), pool);
    cs_hash_table_remove_owned(csound, csound->module_state->pool_bindings, key);
    cs_hash_table_free(csound, bindings);
}

CS_MODULE_INSTRUMENT *csoundModuleInstrument(CSOUND *csound, const INSTRTXT *instrument)
{
    MODULE_STATE *state = csoundGetModuleState(csound);
    if (state->instruments == NULL) state->instruments = cs_hash_table_create(csound);
    char key[2 * sizeof(void *) + 3];
    pointer_key(key, sizeof(key), instrument);
    CS_MODULE_INSTRUMENT *scope = cs_hash_table_get(csound, state->instruments, key);
    if (scope == NULL) {
        scope = csound->Calloc(csound, sizeof(*scope));
        cs_hash_table_put(csound, state->instruments, key, scope);
    }
    return scope;
}

void csoundFreeModuleInstrument(CSOUND *csound, const INSTRTXT *instrument)
{
    MODULE_STATE *state = csound->module_state;
    if (state == NULL || state->instruments == NULL) return;
    char key[2 * sizeof(void *) + 3];
    pointer_key(key, sizeof(key), instrument);
    CS_MODULE_INSTRUMENT *scope = cs_hash_table_get(csound, state->instruments, key);
    if (scope == NULL) return;
    cs_hash_table_remove_owned(csound, state->instruments, key);
    csound->Free(csound, scope->dependencies.items);
    csound->Free(csound, scope);
}

static void initialize_module_system(CSOUND *csound)
{
    MODULE_STATE *state = csoundGetModuleState(csound);
    if (state->modules == NULL)
        state->modules = cs_hash_table_create(csound);
}

static CS_MODULE *create_module(CSOUND *csound, const char *name)
{
    MODULE_STATE *state = csoundGetModuleState(csound);
    CS_MODULE *module = csound->Calloc(csound, sizeof(*module));
    module->name = csoundStrdup(csound, name);
    module->id = state->next_module_id++;
    module->opcodes = cs_hash_table_create(csound);
    module->aliases = cs_hash_table_create(csound);
    module->types = cs_hash_table_create(csound);
    module->type_bindings = cs_hash_table_create(csound);
    module->varPool = csoundCreateVarPool(csound);
    return module;
}

CS_MODULE *csoundCreateRootModule(CSOUND *csound)
{
    initialize_module_system(csound);
    MODULE_STATE *state = csoundGetModuleState(csound);
    if (state->root_module == NULL) {
        state->root_module = create_module(csound, "<root>");
        csoundFreeVarPool(csound, state->root_module->varPool);
        state->root_module->varPool = csound->engineState.varPool;
    }
    if (state->current_module == NULL)
        state->current_module = state->root_module;
    return state->root_module;
}

/* A dependency is a file, irrespective of how many aliases or edits refer
   to it. Keep just the set of selected names for missing-import diagnostics. */
static CS_HASH_TABLE *record_import(CSOUND *csound, CS_MODULE *target,
                                    CS_MODULE *source, bool wildcard)
{
    int32_t i;
    for (i = 0; i < target->import_count; ++i) {
        if (target->imports[i] != source) continue;
        if (wildcard && target->import_info[i] != NULL) {
            cs_hash_table_free(csound, target->import_info[i]);
            target->import_info[i] = NULL;
        }
        return target->import_info[i];
    }
    target->imports = csound->ReAlloc(csound, target->imports,
                                      (i + 1) * sizeof(*target->imports));
    target->import_info = csound->ReAlloc(csound, target->import_info,
                                          (i + 1) * sizeof(*target->import_info));
    target->import_count++;
    target->imports[i] = source;
    target->import_info[i] = wildcard ? NULL : cs_hash_table_create(csound);
    return target->import_info[i];
}

void csoundDiscardModuleUpdate(CSOUND *csound, CS_MODULE *scope)
{
    if (scope == NULL || scope->owner == NULL) return;
    if (scope->varPool != NULL) csoundFreeParserVarPool(csound, scope->varPool);
    cs_hash_table_free(csound, scope->opcodes);
    cs_hash_table_free(csound, scope->aliases);
    cs_hash_table_free(csound, scope->types);
    cs_hash_table_free(csound, scope->type_bindings);
    if (scope->resolved_aliases) cs_hash_table_free(csound, scope->resolved_aliases);
    if (scope->resolved_variables) cs_hash_table_free(csound, scope->resolved_variables);
    for (int32_t i = 0; i < scope->import_count; i++)
        if (scope->import_info[i]) cs_hash_table_free(csound, scope->import_info[i]);
    csound->Free(csound, scope->import_info);
    csound->Free(csound, scope->imports);
    csound->Free(csound, scope->required.items);
    csound->Free(csound, scope->name);
    /* A provisional type may have been adopted by another parsed tree.
       Its owner and generation must outlive this edit's lookup tables. */
    if (scope->type_count == 0) csound->Free(csound, scope);
    else {
        CS_MODULE identity = {0};
        identity.owner = scope->owner;
        identity.id = scope->id;
        identity.type_count = scope->type_count;
        *scope = identity;
    }
}

/* Only the compiler edits this chain. A queued merge signals completion
   after its final use of the scope. A later parse reclaims it off the render
   thread and keeps any still-pending declarations visible to the parser. */
static void collect_published_scopes(CSOUND *csound, CS_MODULE *root)
{
    CS_MODULE **link = &root->compiler_scope;
    while (*link != NULL) {
        CS_MODULE *scope = *link;
        if (PERF_ATOMIC_GET(scope->published)) {
            *link = scope->compiler_scope;
            csoundDiscardModuleUpdate(csound, scope);
        } else {
            link = &scope->compiler_scope;
        }
    }
}

CS_MODULE *csoundBeginModuleUpdate(CSOUND *csound)
{
    MODULE_STATE *state = csoundGetModuleState(csound);
    CS_MODULE *root = state->current_module;
    if (root != state->root_module) return NULL;
    collect_published_scopes(csound, root);
    CS_MODULE *scope = create_module(csound, root->name);
    scope->owner = root;
    scope->varPool->parent = csound->engineState.varPool;
    state->current_module = scope;
    return scope;
}

/* Never replace the namespace with a snapshot from an earlier parse. Only
   declarations made by this edit become visible. The retained bindings used
   to prepare its templates are independent of these declaration tables. */
void csoundPublishBindings(CSOUND *csound, CS_HASH_TABLE *target,
                           CS_HASH_TABLE *local)
{
    if (local->count == 0) return;
    for (int32_t i = 0; i < local->table_size; i++)
        for (CS_HASH_TABLE_ITEM *item = local->buckets[i]; item; item = item->next)
            cs_hash_table_put(csound, target, item->key, item->value);
}

void csoundAcceptModuleUpdate(CSOUND *csound, CS_MODULE *scope)
{
    if (scope == NULL || scope->owner == NULL) return;
    CS_MODULE *root = scope->owner;
    csoundPublishBindings(csound, root->opcodes, scope->opcodes);
    csoundPublishBindings(csound, root->aliases, scope->aliases);
    csoundPublishBindings(csound, root->types, scope->types);
    csoundPublishBindings(csound, root->type_bindings, scope->type_bindings);
    for (int32_t i = 0; i < scope->import_count; ++i) {
        CS_HASH_TABLE *items = scope->import_info[i];
        CS_HASH_TABLE *selected = record_import(csound, root, scope->imports[i], !items);
        if (selected != NULL) csoundPublishBindings(csound, selected, items);
    }
    scope->compiler_scope = root->compiler_scope;
    root->compiler_scope = scope;
}

static char *unquote(CSOUND *csound, const char *path)
{
    size_t length = strlen(path);
    if (length >= 2 && path[0] == '"' && path[length - 1] == '"')
        return cs_strndup(csound, path + 1, length - 2);
    return csoundStrdup(csound, path);
}

typedef struct {
    char *path;
    void *handle;
    FILE *stream;
    CS_MODULE *cached;
} MODULE_SOURCE;

static int open_module_candidate(CSOUND *csound, const char *candidate,
                                 MODULE_SOURCE *source)
{
    struct stat info;
    if (stat(candidate, &info) == 0) {
#if defined(WIN32)
        if ((info.st_mode & _S_IFMT) != _S_IFREG) return 0;
#else
        if (!S_ISREG(info.st_mode)) return 0;
#endif
    } else if (csound->OpenFileCallback_ == NULL) {
        return 0;
    }

    char *path = csoundSourcePath(csound, candidate);
    if (path == NULL) return 0;
    CS_MODULE *cached = cs_hash_table_get(csound, csoundGetModuleState(csound)->modules, path);
    if (cached == NULL || (!cached->is_loading && cached->ast == NULL)) {
        source->handle = csound->FileOpen(csound, &source->stream, CSFILE_STD,
                                          candidate, "rb", NULL, CSFTYPE_ORCHESTRA, 0);
        if (source->handle == NULL) {
            csound->Free(csound, path);
            return 0;
        }
    }
    source->path = path;
    source->cached = cached;
    return 1;
}

static int open_relative_module(CSOUND *csound, const char *file, const char *name,
                                MODULE_SOURCE *source)
{
    if (file == NULL) return 0;
    char *directory = csound_get_directory_for_path(csound, file);
    if (directory == NULL) return 0;
    char *candidate = csound_concatenate_paths(csound, directory, name);
    int found = open_module_candidate(csound, candidate, source);
    csound->Free(csound, candidate);
    csound->Free(csound, directory);
    return found;
}

static int resolve_module_source(CSOUND *csound, const char *path, MODULE_SOURCE *source)
{
    if (path == NULL) return 0;
    MODULE_STATE *state = csoundGetModuleState(csound);
    char *name = unquote(csound, path);
    size_t length = strlen(name);
    if (length < 4 || strcmp(name + length - 4, ".orc") != 0) {
        name = csound->ReAlloc(csound, name, length + 5);
        strcpy(name + length, ".orc");
    }
    int found = 0;
    int absolute = name[0] == '/' || name[0] == '\\' ||
                   (strlen(name) > 1 && name[1] == ':');
    if (absolute) {
        found = open_module_candidate(csound, name, source);
    } else {
        if (state->current_module != NULL)
            found = open_relative_module(csound, state->current_module->file_path,
                                         name, source);
        if (!found && state->csd_source != NULL) {
            found = open_relative_module(csound, state->csd_source, name, source);
        } else if (!found) {
            const char *root = csound->csdname != NULL ? csound->csdname : csound->orchname;
            if (root != NULL && strcmp(root, "*string*") != 0 && strcmp(root, "cmd-string") != 0) {
                char *file = csoundSourcePath(csound, root);
                found = open_relative_module(csound, file, name, source);
                csound->Free(csound, file);
            }
        }
        char **paths = !found ? csoundGetSearchPathFromEnv(csound, "INCDIR") : NULL;
        for (int32_t i = 0; !found && paths != NULL && paths[i] != NULL; ++i) {
            char *candidate = csound_concatenate_paths(csound, paths[i], name);
            found = open_module_candidate(csound, candidate, source);
            csound->Free(csound, candidate);
        }
        const char *fallbacks[] = {".", "./lib", "./modules"};
        for (size_t i = 0; !found && i < sizeof(fallbacks) / sizeof(fallbacks[0]); ++i) {
            char *candidate = csound_concatenate_paths(csound, fallbacks[i], name);
            found = open_module_candidate(csound, candidate, source);
            csound->Free(csound, candidate);
        }
    }
    csound->Free(csound, name);
    return found;
}

CS_MODULE *csoundGetOrLoadModule(CSOUND *csound, const char *path)
{
    initialize_module_system(csound);
    MODULE_STATE *state = csoundGetModuleState(csound);
    MODULE_SOURCE source = {0};
    if (!resolve_module_source(csound, path, &source)) {
        synterr(csound, Str("Module file not found: %s\n"), path);
        return NULL;
    }
    CS_MODULE *module = source.cached;
    if (source.handle == NULL) {
        csound->Free(csound, source.path);
        if (module->is_loading) {
            synterr(csound, Str("Circular import detected: %s\n"), module->file_path);
            return NULL;
        }
        return module;
    }

    CORFIL *code = read_corefile(csound, source.stream, 0);
    csoundFileClose(csound, source.handle, CSFILE_CLOSE_SYNC);
    if (code == NULL) {
        synterr(csound, Str("Could not read module file: %s\n"), source.path);
        csound->Free(csound, source.path);
        return NULL;
    }
    if (module == NULL) {
        const char *base = strrchr(source.path, '/');
        const char *backslash = strrchr(source.path, '\\');
        if (backslash != NULL && (base == NULL || backslash > base)) base = backslash;
        module = create_module(csound, base != NULL ? base + 1 : source.path);
        char *extension = strrchr(module->name, '.');
        if (extension != NULL) *extension = '\0';
        module->file_path = source.path;
        cs_hash_table_put(csound, state->modules, module->file_path, module);
    } else {
        csound->Free(csound, source.path);
    }
    CS_MODULE *previous = state->current_module;
    module->is_loading = true;
    state->current_module = module;
    module->ast = csoundParseOrc(csound, code->body);
    state->current_module = previous;
    module->is_loading = false;
    corfile_rm(csound, &code);
    if (module->ast == NULL) {
        cs_hash_table_remove_owned(csound, state->modules, module->file_path);
        return NULL;
    }
    return module;
}

CS_VARIABLE *csoundFindModuleVariable(CSOUND *csound, CS_MODULE *module,
                                     const char *name)
{
    if (module == NULL || name == NULL) return NULL;
    CS_VARIABLE *var = cs_hash_table_get(csound, module->varPool->table, (char *)name);
    CS_HASH_TABLE *bindings = csoundModuleBindings(csound, module->varPool, 0);
    if (var == NULL && bindings != NULL)
        var = cs_hash_table_get(csound, bindings, (char *)name);
    return var;
}

CS_VARIABLE *csoundFindSystemVariable(CSOUND *csound, const char *name)
{
    CS_VARIABLE *var = csoundFindVariableWithName(csound, csound->engineState.varPool, name);
    if (var != NULL && (var->varType == &CS_VAR_TYPE_R ||
                        var->varType == &CS_VAR_TYPE_OPCODEREF ||
                        strcmp(name, "true") == 0 || strcmp(name, "false") == 0 ||
                        strcmp(name, "truek") == 0 || strcmp(name, "falsek") == 0))
        return var;
    return NULL;
}

const CS_TYPE *csoundFindModuleType(CSOUND *csound, CS_MODULE *module,
                                   const char *name)
{
    if (module == NULL) return NULL;
    const CS_TYPE *type = cs_hash_table_get(csound, module->types, (char *)name);
    if (type == NULL && module->owner != NULL)
        type = cs_hash_table_get(csound, module->owner->types, (char *)name);
    if (type == NULL) type = cs_hash_table_get(csound, module->type_bindings, (char *)name);
    if (type == NULL && module->owner != NULL)
        type = cs_hash_table_get(csound, module->owner->type_bindings, (char *)name);
    return type;
}

CONS_CELL *csoundFindModuleOpcodes(CSOUND *csound, CS_MODULE *module,
                                  const char *name)
{
    if (module == NULL) return NULL;
    CONS_CELL *entries = cs_hash_table_get(csound, module->opcodes, (char *)name);
    if (entries == NULL && module->owner != NULL)
        entries = cs_hash_table_get(csound, module->owner->opcodes, (char *)name);
    return entries;
}

/* Record uses, not just declarations. A previous edit may have compiled a
   dependency without ever running it. The file graph is acyclic by construction. */
static void require_dependency(CSOUND *csound, CS_MODULE_DEPENDENCIES *dependencies,
                               CS_MODULE *source)
{
    if (PERF_ATOMIC_GET(source->init_state) == CS_MODULE_READY) return;
    for (int32_t i = 0; i < dependencies->count; ++i)
        if (dependencies->items[i] == source) return;
    for (int32_t i = 0; i < source->import_count; ++i)
        require_dependency(csound, dependencies, source->imports[i]);
    dependencies->items = csound->ReAlloc(csound, dependencies->items,
                          (dependencies->count + 1) * sizeof(*dependencies->items));
    dependencies->items[dependencies->count++] = source;
}

void csoundRequireModule(CSOUND *csound, CS_MODULE *scope, CS_MODULE *source)
{
    if (scope == NULL || scope->owner == NULL || source == NULL || source == scope->owner)
        return;
    require_dependency(csound, &scope->required, source);
    /* A later edit can call a root UDO without spelling the import. Record
       only dependencies used in its body, even if the edit already has them. */
    if (scope->checking_udo != NULL)
        require_dependency(csound, &scope->checking_udo->required, source);
}

void csoundRequireModuleVariable(CSOUND *csound, CS_MODULE *scope,
                                 const char *name, CS_VARIABLE *var)
{
    MODULE_STATE *state = csound->module_state;
    if (scope == NULL || scope->owner == NULL || var == NULL ||
        state == NULL || state->variable_owners == NULL) return;
    char key[2 * sizeof(void *) + 3];
    pointer_key(key, sizeof(key), var);
    CS_MODULE *source = cs_hash_table_get(csound, state->variable_owners, key);
    if (source == NULL) return;
    if (scope->resolved_variables == NULL)
        scope->resolved_variables = cs_hash_table_create(csound);
    cs_hash_table_put(csound, scope->resolved_variables, (char *)name, var);
    csoundRequireModule(csound, scope, source);
}

CS_MODULE *csoundFindModuleByAlias(CSOUND *csound, const char *alias)
{
    CS_MODULE *module = csoundGetModuleState(csound)->current_module;
    CS_MODULE *source = module != NULL
        ? cs_hash_table_get(csound, module->aliases, (char *)alias) : NULL;
    if (module != NULL && module->owner != NULL) {
        if (source == NULL)
            source = cs_hash_table_get(csound, module->owner->aliases, (char *)alias);
        if (source != NULL) {
            if (module->resolved_aliases == NULL)
                module->resolved_aliases = cs_hash_table_create(csound);
            cs_hash_table_put(csound, module->resolved_aliases, (char *)alias, source);
            csoundRequireModule(csound, module, source);
        }
    }
    return source;
}

char *csoundModuleInstrumentName(CSOUND *csound, CS_MODULE *module, const char *name)
{
    if (module == NULL || csoundModuleOwner(module) == csoundGetModuleState(csound)->root_module)
        return csoundStrdup(csound, name);
    size_t size = strlen(name) + 32;
    char *result = csound->Malloc(csound, size);
    snprintf(result, size, "#module_%d_%s", module->id, name);
    return result;
}

static int bind_item(CSOUND *csound, CS_MODULE *target, CS_MODULE *source,
                     CS_VAR_POOL *pool, const char *name, const char *local)
{
    CS_VARIABLE *var = csoundFindModuleVariable(csound, source, name);
    CONS_CELL *opcodes = csoundFindModuleOpcodes(csound, source, name);
    const CS_TYPE *type = csoundFindModuleType(csound, source, name);
    if (var == NULL && opcodes == NULL && type == NULL) {
        synterr(csound, Str("Item '%s' not found in module '%s'\n"), name, source->file_path);
        return CSOUND_ERROR;
    }
    if (var != NULL) {
        /* A selective rename or re-export still refers to the original variable. */
        if (cs_hash_table_get(csound, source->varPool->table, (char *)name) == var) {
            MODULE_STATE *state = csoundGetModuleState(csound);
            if (state->variable_owners == NULL)
                state->variable_owners = cs_hash_table_create(csound);
            char key[2 * sizeof(void *) + 3];
            pointer_key(key, sizeof(key), var);
            cs_hash_table_put(csound, state->variable_owners, key, source);
        }
        cs_hash_table_put(csound, csoundModuleBindings(csound, pool, 1),
                          (char *)local, var);
    }
    if (opcodes != NULL) cs_hash_table_put(csound, target->opcodes, (char *)local, opcodes);
    if (type != NULL)
        cs_hash_table_put(csound, target->type_bindings, (char *)local, (void *)type);
    return CSOUND_SUCCESS;
}

int csoundProcessImportStatements(CSOUND *csound, CS_MODULE *source,
                                  TREE *tree, CS_VAR_POOL *pool)
{
    CS_MODULE *target = csoundGetModuleState(csound)->current_module;
    if (target == NULL || source == NULL) return CSOUND_ERROR;
    tree->markup = source;
    csoundRequireModule(csound, target, source);
    bool wildcard = tree->type == IMPORT_TOKEN ||
        (tree->right != NULL && tree->right->value != NULL &&
         strcmp(tree->right->value->lexeme, "*") == 0);
    CS_HASH_TABLE *selected = record_import(csound, target, source, wildcard);
    if (tree->type == IMPORT_TOKEN) {
        const char *alias = tree->right != NULL ? tree->right->value->lexeme : source->name;
        cs_hash_table_put(csound, target->aliases, (char *)alias, source);
    }
    if (wildcard) {
        CS_HASH_TABLE *tables[] = {source->varPool->table, csoundModuleBindings(csound, source->varPool, 0),
                                  source->opcodes, source->types, source->type_bindings};
        for (int t = 0; t < 5; t++) {
            CS_HASH_TABLE *table = tables[t];
            if (table == NULL) continue;
            for (int32_t i = 0; i < table->table_size; i++)
                for (CS_HASH_TABLE_ITEM *item = table->buckets[i]; item; item = item->next)
                    bind_item(csound, target, source, pool, item->key, item->key);
        }
    } else {
        for (TREE *item = tree->right; item != NULL; item = item->next) {
            const char *name = item->value->lexeme;
            const char *local = item->right != NULL ? item->right->value->lexeme : name;
            if (selected != NULL) cs_hash_table_put(csound, selected, (char *)name, source);
            if (bind_item(csound, target, source, pool, name, local) != CSOUND_SUCCESS)
                return CSOUND_ERROR;
        }
    }
    return CSOUND_SUCCESS;
}

int csoundIsItemImportAllowed(CSOUND *csound, CS_MODULE *target,
                              CS_MODULE *source, const char *name)
{
    if (source == NULL) return 0;
    for (; target != NULL; target = target->owner) {
        for (int32_t i = 0; i < target->import_count; i++) {
            if (target->imports[i] != source) continue;
            CS_HASH_TABLE *selected = target->import_info[i];
            if (selected == NULL || cs_hash_table_get(csound, selected, (char *)name))
                return 1;
        }
    }
    return 0;
}

const char *csoundModuleTypeSignature(CSOUND *csound, const CS_TYPE *type)
{
    if (type == NULL) return NULL;
    MODULE_STATE *state = csound->module_state;
    if (type->userDefinedType != CS_TYPE_USER_DEFINED || state == NULL ||
        state->type_signatures == NULL) return type->varTypeName;
    char key[2 * sizeof(void *) + 3];
    pointer_key(key, sizeof(key), type);
    const char *signature = cs_hash_table_get(csound, state->type_signatures, key);
    return signature != NULL ? signature : type->varTypeName;
}

int csoundRegisterModuleType(CSOUND *csound, CS_MODULE *module,
                             const char *name, const CS_TYPE *type)
{
    MODULE_STATE *state = csoundGetModuleState(csound);
    if (state->type_names == NULL) {
        state->type_names = cs_hash_table_create(csound);
        state->type_signatures = cs_hash_table_create(csound);
        state->type_owners = cs_hash_table_create(csound);
    }
    size_t size = strlen(name) + 32;
    char *signature = csound->Malloc(csound, size);
    snprintf(signature, size, ":#module_%d_%s;", module->id, name);
    if (cs_hash_table_get(csound, state->type_names, signature) != NULL) {
        csound->Free(csound, signature);
        return 0;
    }
    char key[2 * sizeof(void *) + 3];
    pointer_key(key, sizeof(key), type);
    cs_hash_table_put(csound, state->type_signatures, key, signature);
    cs_hash_table_put(csound, state->type_owners, key, module);
    module->type_count++;
    cs_hash_table_put(csound, state->type_names, signature, (void *)type);
    cs_hash_table_put(csound, module->types, (char *)name, (void *)type);
    return 1;
}

CS_MODULE *csoundModuleTypeOwner(CSOUND *csound, const CS_TYPE *type)
{
    MODULE_STATE *state = csound->module_state;
    if (state == NULL || state->type_owners == NULL) return NULL;
    char key[2 * sizeof(void *) + 3];
    pointer_key(key, sizeof(key), type);
    return cs_hash_table_get(csound, state->type_owners, key);
}

void csoundReportModuleTypeOrigins(CSOUND *csound, const char *signature)
{
    MODULE_STATE *state = csound->module_state;
    if (signature == NULL || state == NULL || state->type_names == NULL) return;
    const char *start = signature;
    while ((start = strstr(start, ":#module_")) != NULL) {
        const char *end = strchr(start, ';');
        if (end == NULL) break;
        char *key = cs_strndup(csound, start, (size_t)(end + 1 - start));
        const CS_TYPE *type = cs_hash_table_get(csound, state->type_names, key);
        csound->Free(csound, key);
        start = end + 1;
        if (type == NULL) continue;
        CS_MODULE *scope = csoundModuleTypeOwner(csound, type);
        if (scope == NULL) continue;
        char *name = csoundFormatTypeName(csound, type->varTypeName, 0);
        if (csoundModuleOwner(scope) == state->root_module) {
            csoundMessageS(csound, CSOUNDMSG_ERROR, Str("    %s from root edit %d\n"),
                           name, scope->id);
        } else {
            const char *source = scope->file_path != NULL ? scope->file_path : scope->name;
            csoundMessageS(csound, CSOUNDMSG_ERROR, Str("    %s from module '%s'\n"),
                           name, source);
        }
        csound->Free(csound, name);
    }
}

void csoundUnregisterModuleType(CSOUND *csound, const CS_TYPE *type)
{
    CS_MODULE *module = csoundModuleTypeOwner(csound, type);
    if (module == NULL) return;
    MODULE_STATE *state = csound->module_state;
    char key[2 * sizeof(void *) + 3];
    pointer_key(key, sizeof(key), type);
    char *signature = cs_hash_table_get(csound, state->type_signatures, key);
    const char *internal = type->varTypeName;
    char *name = cs_strndup(csound, internal + 1, strlen(internal) - 2);
    if (module->types != NULL && cs_hash_table_get(csound, module->types, name) == type)
        cs_hash_table_remove_owned(csound, module->types, name);
    csound->Free(csound, name);
    cs_hash_table_remove_owned(csound, state->type_names, signature);
    cs_hash_table_remove_owned(csound, state->type_owners, key);
    cs_hash_table_remove_owned(csound, state->type_signatures, key);
    csound->Free(csound, signature);
    if (--module->type_count == 0 && module->types == NULL)
        csound->Free(csound, module);
}

void csoundPublishModuleTypes(CSOUND *csound, CS_MODULE *scope)
{
    if (csoundModuleOwner(scope) != csoundGetModuleState(csound)->root_module) return;
    for (int i = 0; i < scope->types->table_size; ++i) {
        for (CS_HASH_TABLE_ITEM *item = scope->types->buckets[i]; item; item = item->next) {
            const CS_TYPE *type = item->value;
            CS_TYPE_ITEM *slot = csound->typePool->head;
            while (slot != NULL && strcmp(slot->cstype->varTypeName, type->varTypeName))
                slot = slot->next;
            if (slot != NULL) slot->cstype = type;
            else csoundAddVariableType(csound, csound->typePool, type);
        }
    }
}

const CS_TYPE *csoundResolveModuleType(CSOUND *csound, const char *name)
{
    if (name == NULL || *name == '\0') return NULL;
    MODULE_STATE *state = csound->module_state;
    if (state == NULL) return csoundGetTypeWithVarTypeName(csound->typePool, name);
    int canonical = !strncmp(name, ":#module_", 9) || !strncmp(name, "#module_", 8);
    if (canonical && state->type_names != NULL) {
        char *quoted = NULL;
        const char *key = name;
        if (*name != ':') {
            quoted = csound->Malloc(csound, strlen(name) + 3);
            sprintf(quoted, ":%s;", name);
            key = quoted;
        }
        const CS_TYPE *type = cs_hash_table_get(csound, state->type_names, (char *)key);
        csound->Free(csound, quoted);
        return type;
    }
    CS_MODULE *module = state->current_module;
    const CS_TYPE *global = csoundGetTypeWithVarTypeName(csound->typePool, name);
    /* Builtins retain their direct spelling, including one-letter types. */
    if (global != NULL && (global->userDefinedType != CS_TYPE_USER_DEFINED ||
        csoundModuleTypeSignature(csound, global) == global->varTypeName)) return global;
    if (module == NULL) return global;
    size_t len = strlen(name);
    const char *start = name;
    if (len > 2 && name[0] == ':' && name[len - 1] == ';') { ++start; len -= 2; }
    char *plain = cs_strndup(csound, start, len);
    const CS_TYPE *type = csoundFindModuleType(csound, module, plain);
    csound->Free(csound, plain);
    return type != NULL || csoundModuleOwner(module) != state->root_module
        ? type : global;
}

/* Translate only quoted descriptors; array rank and scalar rate tokens remain
   unchanged. Public lookup uses the published root registry, never a parser scope. */
char *csoundModuleSignature(CSOUND *csound, const char *signature, CS_SIGNATURE_MODE mode)
{
    if (signature == NULL) return NULL;
    char *result = csound->Malloc(csound, strlen(signature) + 1);
    size_t used = 0;
    for (const char *p = signature; *p;) {
        const char *end = *p == ':' ? strchr(p, ';') : NULL;
        size_t length = end != NULL ? (size_t)(end - p) + 1 : 1;
        char *token = cs_strndup(csound, p, length);
        const char *replacement = token;
        const CS_TYPE *type = NULL;
        if (end != NULL) {
            if (mode == CS_SIGNATURE_PUBLIC) {
                MODULE_STATE *state = csound->module_state;
                if (state != NULL && state->type_names != NULL)
                    type = cs_hash_table_get(csound, state->type_names, token);
                if (type != NULL) replacement = type->varTypeName;
            } else {
                MODULE_STATE *state = csound->module_state;
                if (mode == CS_SIGNATURE_PLUGIN && state != NULL && state->current_module != NULL &&
                    csoundModuleOwner(state->current_module) == state->root_module)
                    type = csoundResolveModuleType(csound, token);
                else type = csoundGetTypeWithVarTypeName(csound->typePool, token);
                if (type != NULL && csoundModuleTypeSignature(csound, type) != type->varTypeName)
                    replacement = csoundModuleTypeSignature(csound, type);
            }
        }
        size_t size = strlen(replacement);
        result = csound->ReAlloc(csound, result, used + size + 1);
        memcpy(result + used, replacement, size);
        used += size;
        csound->Free(csound, token);
        p += length;
    }
    result[used] = '\0';
    return result;
}

const OENTRY *csoundPublicOpcode(CSOUND *csound, const OENTRY *entry)
{
    if (entry == NULL ||
        ((entry->intypes == NULL || strstr(entry->intypes, ":#module_") == NULL) &&
         (entry->outypes == NULL || strstr(entry->outypes, ":#module_") == NULL)))
        return entry;
    MODULE_STATE *state = csoundGetModuleState(csound);
    if (state->public_opcodes == NULL) state->public_opcodes = cs_hash_table_create(csound);
    char key[2 * sizeof(void *) + 3];
    pointer_key(key, sizeof(key), entry);
    OENTRY *view = cs_hash_table_get(csound, state->public_opcodes, key);
    char *inputs, *outputs;
    if (view == NULL) {
        view = csound->Calloc(csound, sizeof(*view));
        inputs = csoundModuleSignature(csound, entry->intypes, CS_SIGNATURE_PUBLIC);
        outputs = csoundModuleSignature(csound, entry->outypes, CS_SIGNATURE_PUBLIC);
        cs_hash_table_put(csound, state->public_opcodes, key, view);
    } else { inputs = view->intypes; outputs = view->outypes; }
    *view = *entry;
    view->intypes = inputs;
    view->outypes = outputs;
    return view;
}

/* Plugin declarations keep public type names; compiler candidates use the
   root type identity current at the call site. Never mutate a plugin entry. */
OENTRY *csoundCompilerOpcode(CSOUND *csound, OENTRY *entry)
{
    MODULE_STATE *state = csound->module_state;
    if (state == NULL || state->type_names == NULL || entry->useropinfo != NULL ||
        (entry->intypes != NULL && strstr(entry->intypes, ":#module_") != NULL) ||
        (entry->outypes != NULL && strstr(entry->outypes, ":#module_") != NULL) ||
        ((entry->intypes == NULL || strchr(entry->intypes, ':') == NULL) &&
         (entry->outypes == NULL || strchr(entry->outypes, ':') == NULL))) return entry;
    char *inputs = csoundModuleSignature(csound, entry->intypes, CS_SIGNATURE_PLUGIN);
    char *outputs = csoundModuleSignature(csound, entry->outypes, CS_SIGNATURE_PLUGIN);
    if ((inputs == NULL || !strcmp(inputs, entry->intypes)) &&
        (outputs == NULL || !strcmp(outputs, entry->outypes))) {
        csound->Free(csound, inputs);
        csound->Free(csound, outputs);
        return entry;
    }
    size_t size = strlen(inputs != NULL ? inputs : "") +
                  strlen(outputs != NULL ? outputs : "") + 2 * sizeof(void *) + 6;
    char *key = csound->Malloc(csound, size);
    snprintf(key, size, "%p|%s|%s", (void *)entry,
             inputs != NULL ? inputs : "", outputs != NULL ? outputs : "");
    if (state->compiler_opcodes == NULL) state->compiler_opcodes = cs_hash_table_create(csound);
    OENTRY *candidate = cs_hash_table_get(csound, state->compiler_opcodes, key);
    if (candidate == NULL) {
        candidate = csound->Malloc(csound, sizeof(*candidate));
        *candidate = *entry;
        candidate->intypes = inputs;
        candidate->outypes = outputs;
        cs_hash_table_put(csound, state->compiler_opcodes, key, candidate);
    } else {
        csound->Free(csound, inputs);
        csound->Free(csound, outputs);
        inputs = candidate->intypes;
        outputs = candidate->outypes;
        *candidate = *entry;
        candidate->intypes = inputs;
        candidate->outypes = outputs;
    }
    csound->Free(csound, key);
    return candidate;
}
