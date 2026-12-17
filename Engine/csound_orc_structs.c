/*
  csound_orc_structs.c:

  Copyright (C) 2025
  John ffitch, Steven Yi, Hlöðver Sigurðsson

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
#include "csound_module.h"
#include "csound_orc.h"
#include "csound_orc_structs.h"
#include "csound_type_system.h"
#include "csound_orc_semantics.h"
#include "csound_standard_types.h"
#include "csound_orc_compile.h"
#include "arrays_internal.h"
#include "aops.h"
#include "entry.h"
#include "opcode.h"

static int find_struct_member_entry(CONS_CELL* members, const char* memberName,
                                    CS_VARIABLE** outMember) {
    int i = 0;
    while (members != NULL) {
        CS_VARIABLE* member = (CS_VARIABLE*)members->value;
        if (!strcmp(member->varName, memberName)) {
            if (outMember != NULL) {
                *outMember = member;
            }
            return i;
        }
        i++;
        members = members->next;
    }
    return -1;
}

int findStructMemberIndex(CONS_CELL* members, char* memberName) {
    return find_struct_member_entry(members, memberName, NULL);
}

CS_VARIABLE* getStructMember(CONS_CELL* members, char* memberName) {
    CS_VARIABLE* member = NULL;
    find_struct_member_entry(members, memberName, &member);
    return member;
}

typedef struct csound_type_path {
  const CS_TYPE *type;
  const struct csound_type_path *parent;
} CSOUND_TYPE_PATH;

static int32_t type_contains_type(const CS_TYPE *type,
                                  const CS_TYPE *target,
                                  const CSOUND_TYPE_PATH *path);

static int32_t variable_contains_type(const CS_VARIABLE *var,
                                      const CS_TYPE *target,
                                      const CSOUND_TYPE_PATH *path) {
  if (var == NULL || var->varType == NULL || target == NULL)
    return 0;
  if (var->varType == target)
    return 1;
  return type_contains_type(var->varType == &CS_VAR_TYPE_ARRAY
                              ? var->subType : var->varType,
                            target, path);
}

static int32_t type_contains_type(const CS_TYPE *type,
                                  const CS_TYPE *target,
                                  const CSOUND_TYPE_PATH *path) {
  const CSOUND_TYPE_PATH *current = path;
  const CONS_CELL *members;

  if (type == NULL || target == NULL)
    return 0;
  if (type == target)
    return 1;
  if (!type->userDefinedType)
    return 0;
  while (current != NULL) {
    if (current->type == type)
      return 0;
    current = current->parent;
  }

  CSOUND_TYPE_PATH next = { type, path };
  members = type->members;
  while (members != NULL) {
    if (variable_contains_type((const CS_VARIABLE *) members->value,
                               target, &next))
      return 1;
    members = members->next;
  }
  return 0;
}

int32_t csound_variable_contains_type(const CS_VARIABLE *var,
                                      const CS_TYPE *target) {
  return variable_contains_type(var, target, NULL);
}

/* Deep-free struct members if this instance owns them.
   Safe to call on aliases; does nothing if ownsMembers==0 or members==NULL. */
void csound_free_struct_members(CSOUND *csound, CS_STRUCT_VAR *var) {
  if (var == NULL || var->members == NULL || var->ownsMembers == 0) {
    return;
  }

  int32_t i;
  for (i = 0; i < var->memberCount; i++) {
    CS_VAR_MEM *mem = var->members[i];
    if (mem != NULL) {
      if (mem->varType && mem->varType->freeVariableMemory) {
        mem->varType->freeVariableMemory(csound, &mem->value);
      }
      if (var->ownsMembers != CSOUND_STRUCT_MEMBERS_POOLED) {
        csound->Free(csound, mem);
      }
      var->members[i] = NULL;  // Prevent double-free
    }
  }
  csound->Free(csound, var->members);
  var->members = NULL;
  var->memberCount = 0;
  var->ownsMembers = 0;
}

void freeStructVarMemory(void *csnd, void *p) {
  CSOUND *csound = (CSOUND *)csnd;
  CS_STRUCT_VAR *var = (CS_STRUCT_VAR *)p;
  csound_free_struct_members(csound, var);
}

/* Names are bounded by the type lookup/signature format used by the compiler. */
static int struct_identifier(const char *name)
{
  int first = 1;
  if (name == NULL || *name == '\0') return 0;
  for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
    if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
          *p == '_' || (!first && *p >= '0' && *p <= '9'))) return 0;
    first = 0;
  }
  return !first;
}

const CS_TYPE *csoundRegisterStruct(CSOUND *csound, const char *name,
                                    const CSOUND_STRUCT_MEMBER *members,
                                    size_t count)
{
  if (csound == NULL || !struct_identifier(name) || strlen(name) > 250 ||
      members == NULL || count == 0 || count > VARGMAX ||
      csoundGetTypeWithVarTypeName(csound->typePool, name) != NULL)
    return NULL;
  for (size_t i = 0; i < count; ++i) {
    if (!struct_identifier(members[i].name) ||
        strlen(members[i].name) > 250 || members[i].type == NULL)
      return NULL;
    for (size_t j = 0; j < i; ++j)
      if (!strcmp(members[i].name, members[j].name)) return NULL;
    size_t len = strlen(members[i].type);
    int array = len > 2 && !strcmp(members[i].type + len - 2, "[]");
    size_t base_len = len - (array ? 2u : 0u);
    if (base_len == 0 || base_len > 250) return NULL;
    char base[251];
    memcpy(base, members[i].type, base_len);
    base[base_len] = '\0';
    if (!struct_identifier(base)) return NULL;
    const CS_TYPE *type = csoundGetTypeWithVarTypeName(csound->typePool, base);
    if (type == NULL && !(array && !strcmp(base, name))) return NULL;
    if (type != NULL && (type->createVariable == NULL ||
                         type->copyValue == NULL)) return NULL;
    if (type != NULL) {
      ARRAY_VAR_INIT init = {1, type};
      CS_VARIABLE *probe = csoundCreateVariableForType(
        csound, array ? &CS_VAR_TYPE_ARRAY : type, array ? &init : NULL, NULL);
      if (probe == NULL) return NULL;
      int valid = probe->initializeVariableMemory != NULL;
      csound->Free(csound, probe);
      if (!valid) return NULL;
    }
  }

  /* Reuse the orchestra's constructors, ownership rules and init overloads. */
  TREE definition = {0}, name_tree = {0};
  ORCTOKEN name_token = {0};
  name_token.lexeme = (char *)name;
  name_tree.value = &name_token;
  definition.left = &name_tree;
  TREE *fields = csound->Calloc(csound, count * sizeof(TREE));
  ORCTOKEN *tokens = csound->Calloc(csound, count * sizeof(ORCTOKEN));
  for (size_t i = 0; i < count; ++i) {
    tokens[i].lexeme = (char *)members[i].name;
    tokens[i].optype = (char *)members[i].type;
    fields[i].value = &tokens[i];
    fields[i].next = i + 1 < count ? &fields[i + 1] : NULL;
  }
  definition.right = fields;
  int32_t result = add_struct_definition(csound, &definition);
  csound->Free(csound, tokens);
  csound->Free(csound, fields);
  if (!result) return NULL;
  CS_TYPE *type = (CS_TYPE *)csoundGetTypeWithVarTypeName(csound->typePool, name);
  type->varDescription = "plugin-defined struct";
  type->userDefinedType |= CS_TYPE_PLUGIN_DEFINED;
  return type;
}

/* Look up a type by its exact internal name (":Name;"), without the quote
   stripping that csoundGetTypeWithVarTypeName() applies. That fallback makes
   the lookup ":Name;" also match a builtin type called "Name", so a struct
   named after a builtin type would resolve to the builtin. Builtin types are
   registered from const storage, so writing through such a result crashes.
   Struct types are only ever registered under their internal name, so
   requiring an exact match is enough to tell them apart. */
static const CS_TYPE* get_struct_type_by_internal_name(const TYPE_POOL* pool,
                                                       const char* internalName) {
  const CS_TYPE_ITEM* current = pool->head;
  while (current != NULL) {
    if (strcmp(internalName, current->cstype->varTypeName) == 0)
      return current->cstype;
    current = current->next;
  }
  return NULL;
}

int32_t initStructVar(CSOUND* csound, void* p) {
  INIT_STRUCT_VAR* init = (INIT_STRUCT_VAR*)p;
  CS_STRUCT_VAR* structVar = (CS_STRUCT_VAR*)init->out;
  const CS_TYPE* type = csoundGetTypeForArg(init->out);
  int32_t len = cs_cons_length(type->members);
  int32_t incnt = (int32_t)init->h.optext->t.inArgCount;
  int32_t i;
  if(csoundGetDebug(csound) & DEBUG_SEMANTICS) {
     csound->Message(csound, "Initializing Struct...\n");
     csound->Message(csound, "Struct Type: %s\n", type->varTypeName);
  }
  if (incnt == 0) {
    return CSOUND_SUCCESS;
  }
  if (UNLIKELY(incnt != len)) {
    return csound->InitError(
      csound,
      Str("struct '%s' constructor expected %d arguments, got %d\n"),
      type->varTypeName, len, incnt);
  }
  for (i = 0; i < len; i++) {
    CS_VAR_MEM* mem = structVar->members[i];
    if (mem->varType == &CS_VAR_TYPE_ARRAY) {
      if (csound_array_copy_independent(
            csound, (ARRAYDAT *) &mem->value,
            (const ARRAYDAT *) init->inArgs[i], init->h.insdshead,
            CSOUND_ARRAY_COPY_ALLOW_ALLOCATION) != OK) {
        return csound->InitError(csound, Str("could not initialise struct member\n"));
      }
    }
    else if (mem->varType->userDefinedType) {
      if (csound_copy_struct_value(csound, mem->varType, &mem->value,
                                   init->inArgs[i], init->h.insdshead,
                                   CSOUND_STRUCT_COPY_INDEPENDENT_ALLOW_ALLOCATION)
          != OK) {
        return csound->InitError(csound, Str("could not initialise struct member\n"));
      }
    }
    else if (mem->varType == &CS_VAR_TYPE_OPCODEOBJ) {
      OPCODE_COPY_STATUS status = opcode_copy_value_checked(
        csound, (OPCODEOBJ *) &mem->value,
        (OPCODEOBJ *) init->inArgs[i], init->h.insdshead);
      if (status != OPCODE_COPY_OK && status != OPCODE_COPY_EMPTY)
        return csound->InitError(csound, Str("could not initialise struct member\n"));
    }
    else if (mem->varType->copyValue != NULL) {
      mem->varType->copyValue(csound, mem->varType, &mem->value,
                              init->inArgs[i], init->h.insdshead);
    }
    else return csound->InitError(csound, Str("could not initialise struct member\n"));
  }

  return CSOUND_SUCCESS;
}

static size_t align_struct_member(size_t size) {
  const size_t alignment = sizeof(void *) > sizeof(cs_float)
                            ? sizeof(void *) : sizeof(cs_float);
  return (size + alignment - 1) & ~(alignment - 1);
}

void initializeStructVar(CSOUND* csound, CS_VARIABLE* var, cs_float* mem) {
  CS_STRUCT_VAR* structVar = (CS_STRUCT_VAR*)mem;
  const CS_TYPE* type = var->varType;
  CONS_CELL* members = type->members;

  int32_t len = cs_cons_length(members);
  int32_t i;
  size_t offset = align_struct_member(len * sizeof(CS_VAR_MEM *));
  size_t size = offset;

  for (CONS_CELL *member = members; member != NULL; member = member->next) {
    CS_VARIABLE *field = member->value;
    /* Audio fields were sized before the orchestra header set ksmps. */
    if (field->updateMemBlockSize != NULL) {
      field->updateMemBlockSize(csound, field);
    }
    size += align_struct_member(CS_VAR_TYPE_OFFSET + field->memBlockSize);
  }
  structVar->members = csound->Calloc(csound, size);
  structVar->memberCount = len;  // Set the member count
  structVar->ownsMembers = CSOUND_STRUCT_MEMBERS_POOLED;
  if(csoundGetDebug(csound) & DEBUG_SEMANTICS) {
      csound->Message(csound, "Initializing Struct...\n");
      csound->Message(csound, "Struct Type: %s\n", type->varTypeName);
  }
  for (i = 0; i < len; i++) {
    CS_VARIABLE* memberVar = members->value;
    CS_VAR_MEM* memberMem = (CS_VAR_MEM *)((char *)structVar->members + offset);
    offset += align_struct_member(CS_VAR_TYPE_OFFSET + memberVar->memBlockSize);
    memberMem->varType = memberVar->varType;
    structVar->members[i] = memberMem;
    members = members->next;
  }

  /* Finish the layout before callbacks initialize nested values. */
  members = type->members;
  for (i = 0; i < len; i++, members = members->next) {
    CS_VARIABLE *field = members->value;
    if (field->initializeVariableMemory != NULL) {
      field->initializeVariableMemory(csound, field,
                                      &structVar->members[i]->value);
    }
  }
}

CS_VARIABLE* createStructVar(void* cs, const CS_TYPE* type,
                             const void* typeArg, INSDS *ctx) {
  CSOUND* csound = (CSOUND*)cs;
  IGN(typeArg);

  if (type == NULL) {
    csound->Message(csound, Str("ERROR: no type given for struct creation\n"));
    return NULL;
  }

  CS_VARIABLE* var = csound->Calloc(csound, sizeof (CS_VARIABLE));
  /* Array storage advances in cs_float units. On wasm32 CS_STRUCT_VAR is 12
     bytes, so leaving this unaligned would truncate the element stride. */
  var->memBlockSize = CS_FLOAT_ALIGN(sizeof(CS_STRUCT_VAR));
  var->initializeVariableMemory = initializeStructVar;
  var->ctx = ctx;

  //FIXME - implement
  return var;
}

int32_t csound_struct_opcode_sources_copyable(CSOUND *csound,
                                               const CS_TYPE *structType,
                                               const CS_STRUCT_VAR *var,
                                               INSDS *ctx) {
  int32_t i, count;
  if (structType == NULL || structType->members == NULL || var == NULL ||
      var->members == NULL) return NOTOK;
  count = cs_cons_length(structType->members);
  if (count != var->memberCount) return NOTOK;
  for (i = 0; i < count; i++) {
    CS_VAR_MEM *member = var->members[i];
    if (member == NULL || member->varType == NULL) return NOTOK;
    if (member->varType == &CS_VAR_TYPE_OPCODEOBJ) {
      OPDS *dataspace = NULL;
      OPCODE_COPY_STATUS status = opcode_dataspace_acquire_copy(
        csound, (OPCODEOBJ *) &member->value, ctx, &dataspace,
        NULL, NULL, NULL, NULL);
      if (status != OPCODE_COPY_OK && status != OPCODE_COPY_EMPTY) return NOTOK;
      if (dataspace != NULL)
        opcode_dataspace_release_acquired(csound, NULL, dataspace, 0);
    }
    else if (member->varType == &CS_VAR_TYPE_ARRAY) {
      if (csound_opcode_array_sources_copyable(
            csound, (const ARRAYDAT *) &member->value, ctx) != OK) {
        return NOTOK;
      }
    }
    else if (member->varType->userDefinedType &&
             csound_struct_opcode_sources_copyable(
               csound, member->varType,
               (const CS_STRUCT_VAR *) &member->value, ctx) != OK) {
      return NOTOK;
    }
  }
  return OK;
}

int32_t csound_copy_struct_value(CSOUND *csound,
                                 const CS_TYPE *structType,
                                 void *dest, const void *src, INSDS *ctx,
                                 CSOUND_STRUCT_COPY_MODE mode) {
  CS_STRUCT_VAR* varDest = (CS_STRUCT_VAR*)dest;
  const CS_STRUCT_VAR* varSrc = (const CS_STRUCT_VAR*)src;
  int32_t i, count;

  if (csound_struct_opcode_sources_copyable(csound, structType, varSrc, ctx) != OK)
    return NOTOK;

  if (dest == src) {
    return OK;
  }

  if (structType == NULL || varDest == NULL || varSrc == NULL ||
      varDest->members == NULL || varSrc->members == NULL) {
    return NOTOK;
  }

  count = cs_cons_length(structType->members);
  if (count != varDest->memberCount || count != varSrc->memberCount) {
    return NOTOK;
  }
  for (i = 0; i < count; i++) {
    CS_VAR_MEM* d = varDest->members[i];
    CS_VAR_MEM* s = varSrc->members[i];
    if (d == NULL || s == NULL || d->varType == NULL ||
        d->varType != s->varType) {
      return NOTOK;
    }
    if (d == s) {
      continue;
    }
    if (d->varType == &CS_VAR_TYPE_ARRAY) {
      int32_t result = mode == CSOUND_STRUCT_COPY_SHARED_ARRAYS
        ? csound_array_copy_shared(csound, (ARRAYDAT *) &d->value,
                                   (const ARRAYDAT *) &s->value, ctx)
        : csound_array_copy_independent(
            csound, (ARRAYDAT *) &d->value,
            (const ARRAYDAT *) &s->value, ctx,
            mode == CSOUND_STRUCT_COPY_INDEPENDENT_ALLOW_ALLOCATION
              ? CSOUND_ARRAY_COPY_ALLOW_ALLOCATION
              : CSOUND_ARRAY_COPY_NO_ALLOCATION);
      if (result != OK) {
        return NOTOK;
      }
    }
    else if (d->varType->userDefinedType) {
      if (csound_copy_struct_value(csound, d->varType,
                                   &d->value, &s->value, ctx,
                                   mode) != OK) {
        return NOTOK;
      }
    }
    else if (d->varType == &CS_VAR_TYPE_OPCODEOBJ) {
      OPCODE_COPY_STATUS status = opcode_copy_value_checked(
        csound, (OPCODEOBJ *) &d->value,
        (OPCODEOBJ *) &s->value, ctx);
      if (status != OPCODE_COPY_OK && status != OPCODE_COPY_EMPTY)
        return NOTOK;
    }
    else if (d->varType->copyValue != NULL) {
      d->varType->copyValue(csound, d->varType,
                            &d->value, &s->value, ctx);
    }
    else {
      return NOTOK;
    }
  }
  return OK;
}

void copyStructVar(CSOUND* csound, const CS_TYPE* structType, void* dest,
                   const void* src, INSDS *p) {
  if (UNLIKELY(csound_copy_struct_value(
                 csound, structType, dest, src, p,
                 CSOUND_STRUCT_COPY_SHARED_ARRAYS) != OK)) {
    csound->Message(csound, Str("struct not initialised - cannot copy\n"));
  }
}

#define STRUCT_PLACEHOLDER_DESC "user-defined struct (placeholder)"
#define STRUCT_COMPLETED_DESC "user-defined struct"

static int32_t struct_is_completed(const CS_TYPE *type) {
  return type != NULL &&
         (type->members != NULL ||
          (type->varDescription != NULL &&
           strcmp(type->varDescription, STRUCT_PLACEHOLDER_DESC) != 0));
}

static void free_struct_member_list(CSOUND *csound, CONS_CELL *members) {
  while (members != NULL) {
    CONS_CELL *next = members->next;
    CS_VARIABLE *var = (CS_VARIABLE *)members->value;
    if (var != NULL) {
      csound->Free(csound, var->varName);
      csound->Free(csound, var);
    }
    csound->Free(csound, members);
    members = next;
  }
}

static CS_VARIABLE *create_struct_member_var(CSOUND *csound, TREE *memberNode) {
  const char *memberName = memberNode->value->lexeme;
  const char *annotation = memberNode->value->optype;
  char *inferredAnnotation = NULL;
  ARRAY_VAR_INIT varInit;
  const void *typeArg;
  const CS_TYPE *memberType;
  CS_VARIABLE *var;

  if (annotation == NULL) {
    char elementType[] = { memberName[0], '\0' };
    int32_t dimensions = memberNode->type == T_ARRAY_IDENT
      ? tree_arg_list_count(memberNode->right) : 0;
    inferredAnnotation = csoundFormatTypeName(csound, elementType, dimensions);
    annotation = inferredAnnotation;
  }

  memberType = resolve_type_annotation(csound, annotation, &varInit, &typeArg);
  var = csoundCreateVariableForType(csound, memberType, typeArg, NULL);

  if (UNLIKELY(var == NULL)) {
    csound->ErrorMsg(csound,
                     Str("unknown type '%s' for member '%s' of struct\n"),
                     annotation, memberName);
    csound->Free(csound, inferredAnnotation);
    return NULL;
  }
  csound->Free(csound, inferredAnnotation);
  var->varName = csoundStrdup(csound, memberName);
  return var;
}

static int32_t struct_members_match(CSOUND *csound, const CS_TYPE *type,
                                    TREE *current) {
  CONS_CELL *existing = type->members;
  while (current != NULL && existing != NULL) {
    CS_VARIABLE *existingVar = (CS_VARIABLE *)existing->value;
    CS_VARIABLE *incomingVar = create_struct_member_var(csound, current);
    int32_t same;
    if (incomingVar == NULL) {
      return 0;
    }
    same = existingVar != NULL &&
           existingVar->varName != NULL &&
           strcmp(existingVar->varName, incomingVar->varName) == 0 &&
           existingVar->varType == incomingVar->varType &&
           existingVar->subType == incomingVar->subType &&
           existingVar->dimensions == incomingVar->dimensions;
    csound->Free(csound, incomingVar->varName);
    csound->Free(csound, incomingVar);
    if (!same) {
      return 0;
    }
    current = current->next;
    existing = existing->next;
  }
  return current == NULL && existing == NULL;
}

static int32_t check_struct_scalar_cycle(CSOUND *csound, const CS_TYPE *type,
                                         const CSOUND_TYPE_PATH *path,
                                         const CS_TYPE ***visited,
                                         size_t *visitedCount,
                                         size_t *visitedCap) {
  size_t i;
  const CSOUND_TYPE_PATH *cur = path;
  if (type == NULL || (type->userDefinedType & CS_TYPE_USER_DEFINED) == 0) {
    return 0;
  }
  while (cur != NULL) {
    if (cur->type == type) {
      return 1;
    }
    cur = cur->parent;
  }
  for (i = 0; i < *visitedCount; i++) {
    if ((*visited)[i] == type) {
      return 0;
    }
  }
  {
    CSOUND_TYPE_PATH next = { type, path };
    for (CONS_CELL *cell = type->members; cell != NULL; cell = cell->next) {
      CS_VARIABLE *field = (CS_VARIABLE *)cell->value;
      /* Only scalar struct members expand recursively during initialization;
         array members defer element construction. */
      if (field != NULL && field->varType != NULL &&
          field->subType == NULL &&
          (field->varType->userDefinedType & CS_TYPE_USER_DEFINED) != 0) {
        if (check_struct_scalar_cycle(csound, field->varType, &next,
                                      visited, visitedCount, visitedCap)) {
          return 1;
        }
      }
    }
  }
  if (*visitedCount >= *visitedCap) {
    size_t newCap = *visitedCap == 0 ? 16 : (*visitedCap * 2);
    *visited = (const CS_TYPE **)csound->ReAlloc(
      csound, (void *)*visited, sizeof(const CS_TYPE *) * newCap);
    *visitedCap = newCap;
  }
  (*visited)[(*visitedCount)++] = type;
  return 0;
}

static void rollback_completed_structs(CSOUND *csound, CS_TYPE **types,
                                       size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (types[i] != NULL) {
      free_struct_member_list(csound, types[i]->members);
      types[i]->members = NULL;
      types[i]->varDescription = STRUCT_PLACEHOLDER_DESC;
    }
  }
}

static void remove_type_from_pool(CSOUND *csound, TYPE_POOL *pool,
                                  const CS_TYPE *type) {
  CS_TYPE_ITEM **link;
  if (pool == NULL || type == NULL) {
    return;
  }
  link = &pool->head;
  while (*link != NULL) {
    CS_TYPE_ITEM *item = *link;
    if (item->cstype == type) {
      *link = item->next;
      csound->Free(csound, item);
      return;
    }
    link = &item->next;
  }
}

static void prune_varpool_by_type(CSOUND *csound, CS_VAR_POOL *pool,
                                  const CS_TYPE *type) {
  CS_VARIABLE **link;
  CS_VARIABLE *prev = NULL;
  int32_t removed = 0;
  int32_t count = 0;
  if (pool == NULL || type == NULL) {
    return;
  }
  link = &pool->head;
  while (*link != NULL) {
    CS_VARIABLE *v = *link;
    if (csound_variable_contains_type(v, type)) {
      *link = v->next;
      if (pool->table != NULL && v->varName != NULL &&
          cs_hash_table_get(csound, pool->table, v->varName) == v) {
        char *key = cs_hash_table_get_key(csound, pool->table, v->varName);
        cs_hash_table_remove(csound, pool->table, v->varName);
        if (pool == csound->engineState.varPool)
          opcode_def_namespace_changed(csound, v->varName);
        csound->Free(csound, key);
      }
      if (v->memBlock != NULL) {
        if (v->varType != NULL && v->varType->freeVariableMemory != NULL) {
          v->varType->freeVariableMemory(csound, &v->memBlock->value);
        }
        csound->Free(csound, v->memBlock);
      }
      csound->Free(csound, v->varName);
      csound->Free(csound, v);
      removed = 1;
    } else {
      prev = v;
      count++;
      link = &v->next;
    }
  }
  if (removed) {
    pool->tail = prev;
    pool->varCount = count;
    csoundRecalculateVarPoolMemory(csound, pool);
  }
}

static int32_t constructor_was_published(CSOUND *csound, OENTRY *entry) {
  /* A constructor still in the registry also appears in the newest complete
     init snapshot if any older snapshot exposed it. Copies keep these entries
     and their signature strings alive until reset. */
  OENTRIES *entries = csound->published_init_entries;
  if (entries != NULL) {
    for (int32_t i = 0; i < entries->count; i++) {
      if (entries->entries[i] == entry)
        return 1;
    }
  }
  return 0;
}

static void unregister_struct_opcodes(CSOUND *csound, const CS_TYPE *type) {
  CONS_CELL *origHead, *head, *prev, *cell;
  const char *signature = csoundModuleTypeSignature(csound, type);
  if (csound->opcodes == NULL || type == NULL || type->varTypeName == NULL) {
    return;
  }
  size_t nameLen = strlen(type->varTypeName);
  if (nameLen < 3) {
    return;
  }
  origHead = cs_hash_table_get(csound, csound->opcodes, (char *)"init");
  if (origHead == NULL) {
    return;
  }
  head = origHead;
  prev = NULL;
  cell = head;
  while (cell != NULL) {
    CONS_CELL *next = cell->next;
    OENTRY *ep = (OENTRY *)cell->value;
    if (ep != NULL && ep->opname != NULL &&
        (ep->init == initStructVar || ep->init == copy_var_generic_init) &&
        strncmp(ep->opname, "init.", 5) == 0 &&
        ep->outypes != NULL &&
        strcmp(ep->outypes, signature) == 0) {
      if (prev == NULL) {
        head = next;
      } else {
        prev->next = next;
      }
      if (!constructor_was_published(csound, ep)) {
        csound->Free(csound, ep->opname);
        csound->Free(csound, ep->outypes);
        csound->Free(csound, ep->intypes);
        csound->Free(csound, ep);
      }
      csound->Free(csound, cell);
      ATOMIC_INCR(csound->opcode_def_generation);
    } else {
      prev = cell;
    }
    cell = next;
  }
  if (head != origHead) {
    if (head == NULL) {
      char *key = cs_hash_table_get_key(csound, csound->opcodes, (char *)"init");
      cs_hash_table_remove(csound, csound->opcodes, (char *)"init");
      csound->Free(csound, key);
    } else {
      cs_hash_table_put(csound, csound->opcodes, (char *)"init", head);
    }
  }
}

typedef struct provisional_struct_entry {
  CS_TYPE *type;
  int32_t refCount;
  struct provisional_struct_entry *next;
} PROVISIONAL_STRUCT_ENTRY;

static PROVISIONAL_STRUCT_ENTRY *find_provisional_entry(CSOUND *csound,
                                                        const CS_TYPE *type) {
  PROVISIONAL_STRUCT_ENTRY *entry = csound->provisionalStructs;
  while (entry != NULL) {
    if (entry->type == type) {
      return entry;
    }
    entry = entry->next;
  }
  return NULL;
}

static void mark_varpool_provisional_structs(CS_VAR_POOL *pool,
                                             PROVISIONAL_STRUCT_ENTRY **entries,
                                             uint8_t *marked,
                                             size_t count) {
  CS_VARIABLE *var;
  if (pool == NULL) {
    return;
  }
  for (var = pool->head; var != NULL; var = var->next) {
    for (size_t i = 0; i < count; i++) {
      if (!marked[i] &&
          csound_variable_contains_type(var, entries[i]->type)) {
        marked[i] = 1;
      }
    }
  }
}

typedef struct {
  OENTRY *oentry;
  size_t entryIdx;
} PROVISIONAL_OENTRY_REF;

static size_t collect_provisional_oentries(CSOUND *csound,
                                           PROVISIONAL_STRUCT_ENTRY **entries,
                                           size_t count,
                                           PROVISIONAL_OENTRY_REF **outRefs) {
  CONS_CELL *head;
  size_t total = 0, idx = 0;
  PROVISIONAL_OENTRY_REF *refs;
  *outRefs = NULL;
  if (csound->opcodes == NULL || count == 0) {
    return 0;
  }
  head = cs_hash_table_get(csound, csound->opcodes, (char *)"init");
  if (head == NULL) {
    return 0;
  }
  for (CONS_CELL *cell = head; cell != NULL; cell = cell->next) {
    OENTRY *ep = (OENTRY *)cell->value;
    if (ep == NULL || ep->outypes == NULL ||
        (ep->init != initStructVar && ep->init != copy_var_generic_init)) {
      continue;
    }
    for (size_t i = 0; i < count; i++) {
      if (strcmp(ep->outypes, csoundModuleTypeSignature(csound, entries[i]->type)) == 0) {
        total++;
        break;
      }
    }
  }
  if (total == 0) {
    return 0;
  }
  refs = (PROVISIONAL_OENTRY_REF *)csound->Calloc(
    csound, sizeof(PROVISIONAL_OENTRY_REF) * total);
  for (CONS_CELL *cell = head; cell != NULL; cell = cell->next) {
    OENTRY *ep = (OENTRY *)cell->value;
    if (ep == NULL || ep->outypes == NULL ||
        (ep->init != initStructVar && ep->init != copy_var_generic_init)) {
      continue;
    }
    for (size_t i = 0; i < count; i++) {
      if (strcmp(ep->outypes, csoundModuleTypeSignature(csound, entries[i]->type)) == 0) {
        refs[idx].oentry = ep;
        refs[idx].entryIdx = i;
        idx++;
        break;
      }
    }
  }
  *outRefs = refs;
  return total;
}

static int32_t match_plain_struct_name(const char *internalName,
                                       const char *plainName,
                                       size_t plainLen) {
  size_t internalLen;
  if (internalName == NULL || plainName == NULL || plainLen == 0) {
    return 0;
  }
  internalLen = strlen(internalName);
  return internalLen == plainLen + 2 &&
         internalName[0] == ':' &&
         internalName[internalLen - 1] == ';' &&
         strncmp(internalName + 1, plainName, plainLen) == 0;
}

static void mark_optype_provisional_structs(const char *optype,
                                            PROVISIONAL_STRUCT_ENTRY **entries,
                                            uint8_t *marked,
                                            size_t count) {
  const char *bracket;
  size_t baseLen;
  if (optype == NULL || *optype == '\0') {
    return;
  }
  bracket = strchr(optype, '[');
  baseLen = bracket != NULL ? (size_t)(bracket - optype) : strlen(optype);
  if (baseLen == 0) {
    return;
  }
  for (size_t i = 0; i < count; i++) {
    if (!marked[i] &&
        match_plain_struct_name(entries[i]->type->varTypeName,
                                optype, baseLen)) {
      marked[i] = 1;
    }
  }
}

typedef struct {
  const TREE **slots;
  size_t cap;
  size_t count;
} STRUCT_VISIT_SET;

static int32_t struct_visit_seen(CSOUND *csound, STRUCT_VISIT_SET *set,
                                 const TREE *node) {
  size_t mask, idx;
  if (node == NULL) {
    return 1;
  }
  if ((set->count + 1) * 2 > set->cap) {
    size_t newCap = set->cap == 0 ? 64 : set->cap * 2;
    const TREE **newSlots =
      (const TREE **)csound->Calloc(csound, sizeof(const TREE *) * newCap);
    size_t newMask = newCap - 1;
    for (size_t i = 0; i < set->cap; i++) {
      const TREE *old = set->slots[i];
      if (old != NULL) {
        size_t j = ((uintptr_t)old * 11400714819323198485ULL) & newMask;
        while (newSlots[j] != NULL) {
          j = (j + 1) & newMask;
        }
        newSlots[j] = old;
      }
    }
    csound->Free(csound, (void *)set->slots);
    set->slots = newSlots;
    set->cap = newCap;
  }
  mask = set->cap - 1;
  idx = ((uintptr_t)node * 11400714819323198485ULL) & mask;
  while (set->slots[idx] != NULL) {
    if (set->slots[idx] == node) {
      return 1;
    }
    idx = (idx + 1) & mask;
  }
  set->slots[idx] = node;
  set->count++;
  return 0;
}

static void mark_ast_provisional_structs(CSOUND *csound, const TREE *node,
                                         STRUCT_VISIT_SET *seen,
                                         PROVISIONAL_STRUCT_ENTRY **entries,
                                         uint8_t *marked, size_t count,
                                         const PROVISIONAL_OENTRY_REF *refs,
                                         size_t refCount) {
  while (node != NULL && !struct_visit_seen(csound, seen, node)) {
    if (node->type == STRUCT_TOKEN && node->left != NULL &&
        node->left->value != NULL && node->left->value->lexeme != NULL) {
      size_t lexLen = strlen(node->left->value->lexeme);
      for (size_t i = 0; i < count; i++) {
        if (!marked[i] &&
            (node->markup == entries[i]->type ||
             (node->markup == NULL &&
              match_plain_struct_name(entries[i]->type->varTypeName,
                                      node->left->value->lexeme, lexLen)))) {
          marked[i] = 1;
        }
      }
    } else if ((node->type == INSTR_TOKEN || node->type == UDO_TOKEN ||
                node->type == T_DECLARE) && node->markup != NULL) {
      mark_varpool_provisional_structs((CS_VAR_POOL *)node->markup,
                                       entries, marked, count);
    }
    if (node->type == UDO_TOKEN && node->left != NULL) {
      const char *outSig = node->left->left != NULL
        ? (const char *)node->left->left->markup : NULL;
      const char *inSig = node->left->right != NULL
        ? (const char *)node->left->right->markup : NULL;
      for (size_t i = 0; i < count; i++) {
        const char *signature = csoundModuleTypeSignature(csound, entries[i]->type);
        if (!marked[i] &&
            ((outSig != NULL && strstr(outSig, signature) != NULL) ||
             (inSig != NULL && strstr(inSig, signature) != NULL))) {
          marked[i] = 1;
        }
      }
    }
    if (node->markup != NULL) {
      for (size_t r = 0; r < refCount; r++) {
        if (node->markup == refs[r].oentry) {
          marked[refs[r].entryIdx] = 1;
        }
      }
    }
    if (node->value != NULL && node->value->optype != NULL) {
      mark_optype_provisional_structs(node->value->optype,
                                      entries, marked, count);
    }
    if (node->left != NULL) {
      mark_ast_provisional_structs(csound, node->left, seen, entries, marked,
                                   count, refs, refCount);
    }
    if (node->right != NULL) {
      mark_ast_provisional_structs(csound, node->right, seen, entries, marked,
                                   count, refs, refCount);
    }
    node = node->next;
  }
}

static int32_t rollback_struct_definitions_locked(CSOUND *csound, void *data) {
  CONS_CELL **newTypes = data;
  CONS_CELL *cell;
  /* Prune variables referencing these struct types before freeing type->members. */
  for (cell = *newTypes; cell != NULL; cell = cell->next) {
    const CS_TYPE *target = (const CS_TYPE *)cell->value;
    if (csound->engineState.varPool != NULL) {
      prune_varpool_by_type(csound, csound->engineState.varPool, target);
    }
    for (OPCODINFO *inm = csound->opcodeInfo; inm != NULL; inm = inm->prv) {
      if (inm->ip == NULL) {
        prune_varpool_by_type(csound, inm->in_arg_pool, target);
        prune_varpool_by_type(csound, inm->out_arg_pool, target);
      }
    }
  }
  cell = *newTypes;
  while (cell != NULL) {
    CONS_CELL *next = cell->next;
    CS_TYPE *type = (CS_TYPE *)cell->value;
    if (type != NULL) {
      unregister_struct_opcodes(csound, type);
      remove_type_from_pool(csound, csound->typePool, type);
      csoundUnregisterModuleType(csound, type);
      free_struct_member_list(csound, type->members);
      type->members = NULL;
      csound->Free(csound, type->varTypeName);
      csound->Free(csound, type);
    }
    csound->Free(csound, cell);
    cell = next;
  }
  *newTypes = NULL;
  return OK;
}

void rollback_struct_definitions(CSOUND *csound, CONS_CELL **newTypes) {
  if (csound == NULL || newTypes == NULL || *newTypes == NULL)
    return;
  with_opcode_registry_lock(csound, rollback_struct_definitions_locked,
                            newTypes);
}

void retain_parsed_provisional_structs(CSOUND *csound, TREE *astTree,
                                       TYPE_TABLE *typeTable,
                                       CONS_CELL **newTypes) {
  PROVISIONAL_STRUCT_ENTRY *stackEntries[64];
  uint8_t stackMarked[64];
  PROVISIONAL_STRUCT_ENTRY **entries = stackEntries;
  uint8_t *marked = stackMarked;
  size_t count = 0;
  int32_t hadPriorProvisional;

  if (csound == NULL || typeTable == NULL) {
    if (csound != NULL && newTypes != NULL && *newTypes != NULL) {
      cs_cons_free(csound, *newTypes);
      *newTypes = NULL;
    }
    return;
  }
  if ((newTypes == NULL || *newTypes == NULL) &&
      csound->provisionalStructs == NULL) {
    return;
  }

  hadPriorProvisional = (csound->provisionalStructs != NULL);
  if (newTypes != NULL && *newTypes != NULL) {
    for (CONS_CELL *cell = *newTypes; cell != NULL; cell = cell->next) {
      CS_TYPE *type = (CS_TYPE *)cell->value;
      if (type != NULL && find_provisional_entry(csound, type) == NULL) {
        PROVISIONAL_STRUCT_ENTRY *entry =
          csound->Calloc(csound, sizeof(PROVISIONAL_STRUCT_ENTRY));
        entry->type = type;
        entry->refCount = 0;
        entry->next = csound->provisionalStructs;
        csound->provisionalStructs = entry;
      }
    }
  }

  for (PROVISIONAL_STRUCT_ENTRY *e = csound->provisionalStructs;
       e != NULL; e = e->next) {
    count++;
  }
  if (count == 0) {
    if (newTypes != NULL && *newTypes != NULL) {
      cs_cons_free(csound, *newTypes);
      *newTypes = NULL;
    }
    return;
  }
  if (count > 64) {
    entries = (PROVISIONAL_STRUCT_ENTRY **)csound->Calloc(
      csound, sizeof(PROVISIONAL_STRUCT_ENTRY *) * count);
    marked = (uint8_t *)csound->Calloc(csound, sizeof(uint8_t) * count);
  } else {
    memset(stackMarked, 0, sizeof(uint8_t) * count);
  }

  {
    size_t idx = 0;
    for (PROVISIONAL_STRUCT_ENTRY *e = csound->provisionalStructs;
         e != NULL; e = e->next) {
      entries[idx++] = e;
    }
  }

  if (newTypes != NULL && *newTypes != NULL) {
    for (CONS_CELL *cell = *newTypes; cell != NULL; cell = cell->next) {
      for (size_t i = 0; i < count; i++) {
        if (entries[i]->type == cell->value) {
          marked[i] = 1;
        }
      }
    }
    cs_cons_free(csound, *newTypes);
    *newTypes = NULL;
  }

  if (!hadPriorProvisional) {
    /* Fast path: every provisional struct belongs strictly to this parse. */
    for (size_t i = 0; i < count; i++) {
      marked[i] = 1;
    }
  } else {
    PROVISIONAL_OENTRY_REF *refs = NULL;
    size_t refCount = collect_provisional_oentries(csound, entries, count, &refs);
    STRUCT_VISIT_SET seen = {NULL, 0, 0};
    int32_t changed;

    mark_varpool_provisional_structs(typeTable->globalPool,
                                     entries, marked, count);
    mark_varpool_provisional_structs(typeTable->instr0LocalPool,
                                     entries, marked, count);
    mark_ast_provisional_structs(csound, astTree, &seen, entries, marked,
                                 count, refs, refCount);
    csound->Free(csound, (void *)seen.slots);
    csound->Free(csound, refs);

    /* Retain nested provisional member types transitively. */
    do {
      changed = 0;
      for (size_t i = 0; i < count; i++) {
        if (!marked[i] || entries[i]->type == NULL) {
          continue;
        }
        for (CONS_CELL *m = entries[i]->type->members;
             m != NULL; m = m->next) {
          const CS_VARIABLE *member = (const CS_VARIABLE *)m->value;
          for (size_t j = 0; j < count; j++) {
            if (!marked[j] &&
                csound_variable_contains_type(member, entries[j]->type)) {
              marked[j] = 1;
              changed = 1;
            }
          }
        }
      }
    } while (changed);
  }

  for (size_t i = 0; i < count; i++) {
    if (marked[i]) {
      entries[i]->refCount++;
      typeTable->retainedStructs =
        cs_cons(csound, entries[i]->type, typeTable->retainedStructs);
    }
  }

  if (count > 64) {
    csound->Free(csound, entries);
    csound->Free(csound, marked);
  }
}

static void commit_single_provisional_type(CSOUND *csound, const CS_TYPE *type) {
  PROVISIONAL_STRUCT_ENTRY **link;
  int32_t removed = 0;
  if (type == NULL || csound->provisionalStructs == NULL) {
    return;
  }
  link = &csound->provisionalStructs;
  while (*link != NULL) {
    PROVISIONAL_STRUCT_ENTRY *entry = *link;
    if (entry->type == type) {
      *link = entry->next;
      csound->Free(csound, entry);
      removed = 1;
      break;
    }
    link = &entry->next;
  }
  if (removed) {
    for (CONS_CELL *m = type->members; m != NULL; m = m->next) {
      const CS_VARIABLE *member = (const CS_VARIABLE *)m->value;
      if (member != NULL) {
        const CS_TYPE *memberType =
          member->varType == &CS_VAR_TYPE_ARRAY ? member->subType : member->varType;
        commit_single_provisional_type(csound, memberType);
      }
    }
  }
}

void commit_provisional_structs(CSOUND *csound, CONS_CELL **retainedTypes) {
  if (retainedTypes == NULL || *retainedTypes == NULL) {
    return;
  }
  if (csound != NULL && csound->provisionalStructs != NULL) {
    for (CONS_CELL *cell = *retainedTypes; cell != NULL; cell = cell->next) {
      commit_single_provisional_type(csound, (const CS_TYPE *)cell->value);
    }
  }
  cs_cons_free(csound, *retainedTypes);
  *retainedTypes = NULL;
}

void release_provisional_structs(CSOUND *csound, CONS_CELL **retainedTypes) {
  CONS_CELL *deadTypes = NULL;
  if (csound == NULL || retainedTypes == NULL || *retainedTypes == NULL) {
    return;
  }
  for (CONS_CELL *cell = *retainedTypes; cell != NULL; cell = cell->next) {
    CS_TYPE *type = (CS_TYPE *)cell->value;
    PROVISIONAL_STRUCT_ENTRY **link = &csound->provisionalStructs;
    while (*link != NULL) {
      PROVISIONAL_STRUCT_ENTRY *entry = *link;
      if (entry->type == type) {
        entry->refCount--;
        if (entry->refCount <= 0) {
          *link = entry->next;
          csound->Free(csound, entry);
          deadTypes = cs_cons(csound, type, deadTypes);
        }
        break;
      }
      link = &entry->next;
    }
  }
  cs_cons_free(csound, *retainedTypes);
  *retainedTypes = NULL;
  if (deadTypes != NULL) {
    rollback_struct_definitions(csound, &deadTypes);
  }
}

// Phase 1: Register struct name as placeholder type (for recursive references)
static int32_t register_struct_placeholder(CSOUND *csound, TREE *structDefTree,
                                           CONS_CELL **newTypesOut) {
  if (!structDefTree || !structDefTree->left || !structDefTree->left->value) {
    return 0;
  }

  if (structDefTree->markup != NULL) return 1;

  char *structName = structDefTree->left->value->lexeme;
  MODULE_STATE *state = csoundGetModuleState(csound);
  CS_MODULE *module = structDefTree->type == STRUCT_TOKEN
      ? state->current_module : NULL;
  if (module != NULL && module->owner == NULL && !module->is_loading)
    module = NULL;

  size_t nameLen = strlen(structName);
  char *internalName = csound->Malloc(csound, nameLen + 3);
  snprintf(internalName, nameLen + 3, ":%s;", structName);

  const CS_TYPE *global =
      get_struct_type_by_internal_name(csound->typePool, internalName);
  if (global != NULL && (global->userDefinedType & CS_TYPE_PLUGIN_DEFINED)) {
    synterr(csound, Str("Cannot redefine plugin struct: %s\n"), structName);
    csound->Free(csound, internalName);
    return 0;
  }

  const CS_TYPE *existing = global;
  if (module != NULL) {
    existing = cs_hash_table_get(csound, module->types, structName);
    if (csoundModuleOwner(module) == state->root_module) {
      if (existing == NULL) existing = global;
      /* Start with a provisional layout. Reuse a previous identity only
         after resolving member types in this edit. */
      if (existing != NULL && (csound->engineStatus & CS_STATE_COMP) &&
          csoundModuleTypeOwner(csound, existing) != module)
        existing = NULL;
    }
  }
  if (existing != NULL) {
    csound->Free(csound, internalName);
    if (existing->userDefinedType != CS_TYPE_USER_DEFINED) return 0;
    structDefTree->markup = (void *)existing;
    return 1;
  }

  CS_TYPE *type = csound->Calloc(csound, sizeof(CS_TYPE));
  type->varTypeName = internalName;
  type->varDescription = STRUCT_PLACEHOLDER_DESC;
  type->argtype = CS_ARG_TYPE_BOTH;
  type->createVariable = createStructVar;
  type->copyValue = copyStructVar;
  type->freeVariableMemory = freeStructVarMemory;
  type->userDefinedType = CS_TYPE_USER_DEFINED;

  if (!(module != NULL
        ? csoundRegisterModuleType(csound, module, structName, type)
        : csoundAddVariableType(csound, csound->typePool, type))) {
    csound->Free(csound, type->varTypeName);
    csound->Free(csound, type);
    return 0;
  }
  structDefTree->markup = type;
  if (newTypesOut != NULL)
    *newTypesOut = cs_cons(csound, type, *newTypesOut);

  return 1;
}

int32_t register_struct_placeholders(CSOUND *csound, TREE *tree,
                                     CONS_CELL **newTypesOut) {
  for (; tree != NULL; tree = tree->next) {
    if (tree->type == STRUCT_TOKEN &&
        !register_struct_placeholder(csound, tree, newTypesOut))
      return 0;
  }
  return 1;
}

static int32_t populate_struct_definition(CSOUND* csound, TREE* structDefTree,
                                          CS_TYPE **outType,
                                          int32_t *outNewlyCompleted,
                                          CONS_CELL **newTypesOut) {
  TREE* current = structDefTree->right;
  CONS_CELL *newMembers = NULL;

  *outType = NULL;
  *outNewlyCompleted = 0;

  if (!register_struct_placeholder(csound, structDefTree, newTypesOut)) return 0;
  CS_TYPE *type = structDefTree->markup;
  if (struct_is_completed(type)) {
    if (struct_members_match(csound, type, current)) {
      *outType = type;
      return 1;
    }
    csound->ErrorMsg(csound, Str("conflicting redefinition of struct '%s'\n"),
                     structDefTree->left->value->lexeme);
    return 0;
  }

  while (current != NULL) {
    CS_VARIABLE* var = create_struct_member_var(csound, current);
    if (UNLIKELY(var == NULL)) {
      free_struct_member_list(csound, newMembers);
      return 0;
    }

    CONS_CELL* member = csound->Calloc(csound, sizeof(CONS_CELL));
    member->value = var;
    newMembers = cs_cons_append(newMembers, member);
    current = current->next;
  }

  type->members = newMembers;
  type->varDescription = STRUCT_COMPLETED_DESC;
  *outType = type;
  *outNewlyCompleted = 1;
  return 1;
}

static void register_struct_opcodes(CSOUND *csound, CS_TYPE *type) {
  size_t index = 0;
  char *temp;
  OENTRY oentry;

  const char *signature = csoundModuleTypeSignature(csound, type);
  memset(&oentry, 0, sizeof(OENTRY));
  size_t signature_size = 1;
  for (CONS_CELL *cell = type->members; cell != NULL; cell = cell->next) {
    CS_VARIABLE *field = cell->value;
    const CS_TYPE *fieldType = field->subType != NULL ? field->subType : field->varType;
    signature_size += strlen(csoundModuleTypeSignature(csound, fieldType)) + 4;
  }
  size_t temp_size = signature_size + strlen(type->varTypeName) + 8;
  temp = csound->Calloc(csound, temp_size);

  // Extract plain struct name from internal format (:name;) for opcode name
  char* plainName = type->varTypeName + 1;  // Skip leading ':'
  size_t plainNameLen = strlen(plainName) - 1;  // Exclude trailing ';'

  csoundSprintf(temp, "init.");
  strncat(temp, plainName, plainNameLen);
  oentry.opname = csoundStrdup(csound, temp);
  oentry.dsblksiz = CS_FLOAT_ALIGN(
    offsetof(INIT_STRUCT_VAR, inArgs) +
    cs_cons_length(type->members) * sizeof(cs_float *));
  oentry.flags = 0;
  oentry.init = initStructVar;
  oentry.perf = NULL;
  oentry.deinit = NULL;
  oentry.useropinfo = NULL;

  /* FIXME - this is not yet implemented */
  memset(temp, 0, temp_size);
  oentry.outypes = csoundStrdup(csound, signature);

  CONS_CELL* member = type->members;
  while (member != NULL) {
    CS_VARIABLE* memberVar = (CS_VARIABLE*)member->value;
    int32_t isArray = (memberVar->subType != NULL);

    // For arrays, get the base type from subType, otherwise use varType
    const CS_TYPE *memberType = isArray ? memberVar->subType : memberVar->varType;
    const char *memberTypeName = csoundModuleTypeSignature(csound, memberType);
    int32_t len = (int32_t) strlen(memberTypeName);

    if (len == 1) {
      temp[index++] = *memberTypeName;
      if (isArray) {
        temp[index++] = '[';
        temp[index++] = ']';
      }
    } else if (memberTypeName[0] == ':') {
      // Already in internal format (:Type;), copy as-is
      memcpy(temp + index, memberTypeName, len);
      index += len;
      if (isArray) {
        temp[index++] = '[';
        temp[index++] = ']';
      }
    } else {
      // Plain type name, add internal format escaping
      temp[index++] = ':';
      memcpy(temp + index, memberTypeName, len);
      index += len;
      temp[index++] = ';';
      if (isArray) {
        temp[index++] = '[';
        temp[index++] = ']';
      }
    }

    member = member->next;
  }
  temp[index] = 0;
  oentry.intypes = csoundStrdup(csound, "");
  csoundAppendOpcodes(csound, &oentry, 1);
  oentry.opname = csoundStrdup(csound, oentry.opname);
  oentry.outypes = csoundStrdup(csound, oentry.outypes);
  oentry.intypes = csoundStrdup(csound, temp);
  csoundAppendOpcodes(csound, &oentry, 1);

  /* Register an exact copy constructor without shadowing member-based
     constructors for the same struct. */
  oentry.opname = csoundStrdup(csound, oentry.opname);
  oentry.outypes = csoundStrdup(csound, signature);
  oentry.intypes = csoundStrdup(csound, signature);
  oentry.dsblksiz = sizeof(ASSIGN);
  oentry.init = copy_var_generic_init;
  csoundAppendOpcodes(csound, &oentry, 1);
  csound->Free(csound, temp);
}

int32_t add_struct_definition(CSOUND* csound, TREE* structDefTree) {
  CS_TYPE *type = NULL;
  int32_t newlyCompleted = 0;
  CONS_CELL *newTypes = NULL;
  const CS_TYPE **visited = NULL;
  size_t visitedCount = 0, visitedCap = 0;

  if (!populate_struct_definition(csound, structDefTree, &type,
                                  &newlyCompleted, &newTypes)) {
    rollback_struct_definitions(csound, &newTypes);
    return 0;
  }
  if (!newlyCompleted) {
    if (newTypes != NULL) cs_cons_free(csound, newTypes);
    return 1;
  }
  if (check_struct_scalar_cycle(csound, type, NULL, &visited,
                                &visitedCount, &visitedCap)) {
    csound->ErrorMsg(csound,
                     Str("cyclic scalar struct dependency involving '%s'\n"),
                     type->varTypeName);
    rollback_completed_structs(csound, &type, 1);
    rollback_struct_definitions(csound, &newTypes);
    csound->Free(csound, (void *)visited);
    return 0;
  }
  csound->Free(csound, (void *)visited);
  if (newTypes != NULL) cs_cons_free(csound, newTypes);
  register_struct_opcodes(csound, type);
  return 1;
}

typedef struct {
  const CS_TYPE *incoming;
  const CS_TYPE *previous;
} STRUCT_REDECLARATION;

static const CS_TYPE *reused_struct_type(const CS_TYPE *type,
                                        const STRUCT_REDECLARATION *edits,
                                        size_t count) {
  if (type != NULL && type->userDefinedType == CS_TYPE_USER_DEFINED) {
    for (size_t i = 0; i < count; ++i) {
      if (edits[i].incoming == type && edits[i].previous != NULL)
        return edits[i].previous;
    }
  }
  return type;
}

static int32_t same_struct_layout(const STRUCT_REDECLARATION *edit,
                                  const STRUCT_REDECLARATION *edits,
                                  size_t count) {
  const CONS_CELL *incoming = edit->incoming->members;
  const CONS_CELL *previous = edit->previous->members;
  for (; incoming != NULL && previous != NULL;
       incoming = incoming->next, previous = previous->next) {
    const CS_VARIABLE *field = incoming->value;
    const CS_VARIABLE *oldField = previous->value;
    if (strcmp(field->varName, oldField->varName) ||
        field->dimensions != oldField->dimensions ||
        reused_struct_type(field->varType, edits, count) != oldField->varType ||
        reused_struct_type(field->subType, edits, count) != oldField->subType)
      return 0;
  }
  return incoming == NULL && previous == NULL;
}

static size_t reuse_root_struct_types(CSOUND *csound, TREE *definitions,
                                      CS_TYPE **completed, size_t count,
                                      CONS_CELL **newTypes) {
  MODULE_STATE *state = csoundGetModuleState(csound);
  CS_MODULE *scope = state->current_module;
  CS_MODULE *root = state->root_module;
  if (scope == NULL || scope->owner != root || root == NULL ||
      !(csound->engineStatus & CS_STATE_COMP) || count == 0 || newTypes == NULL)
    return count;

  STRUCT_REDECLARATION *edits = csound->Malloc(csound, count * sizeof(*edits));
  size_t editCount = 0;
  for (size_t i = 0; i < count; ++i) {
    const char *internal = completed[i]->varTypeName;
    char *name = cs_strndup(csound, internal + 1, strlen(internal) - 2);
    const CS_TYPE *previous = cs_hash_table_get(csound, root->types, name);
    csound->Free(csound, name);
    if (previous == NULL)
      previous = get_struct_type_by_internal_name(csound->typePool, internal);
    if (previous != completed[i] && struct_is_completed(previous) &&
        csoundModuleOwner(csoundModuleTypeOwner(csound, previous)) == root)
      edits[editCount++] = (STRUCT_REDECLARATION){ completed[i], previous };
  }
  if (editCount == 0) {
    csound->Free(csound, edits);
    return count;
  }

  /* Assume all redeclarations can reuse their old identities, then remove
     each mismatch and propagate it to members of other redeclared structs.
     Recursive array members can reuse their identities as a group. */
  int32_t changed;
  do {
    changed = 0;
    for (size_t i = 0; i < editCount; ++i) {
      if (edits[i].previous != NULL && !same_struct_layout(&edits[i], edits, editCount)) {
        edits[i].previous = NULL;
        changed = 1;
      }
    }
  } while (changed);

  for (TREE *node = definitions; node != NULL; node = node->next) {
    if (node->type == STRUCT_TOKEN) {
      const CS_TYPE *type = reused_struct_type(node->markup, edits, editCount);
      if (type != node->markup) {
        node->markup = (void *)type;
        cs_hash_table_put(csound, scope->types, node->left->value->lexeme, (void *)type);
      }
    }
  }

  /* Constructors are generated after this pass, using the final member
     identities even for newly declared structs that reference old ones. */
  size_t keepCount = 0;
  for (size_t i = 0; i < count; ++i) {
    CS_TYPE *type = completed[i];
    if (reused_struct_type(type, edits, editCount) != type)
      continue;
    for (CONS_CELL *cell = type->members; cell != NULL; cell = cell->next) {
      CS_VARIABLE *field = cell->value;
      field->varType = reused_struct_type(field->varType, edits, editCount);
      field->subType = reused_struct_type(field->subType, edits, editCount);
    }
    completed[keepCount++] = type;
  }

  CONS_CELL *discarded = NULL;
  for (CONS_CELL **link = newTypes; *link != NULL;) {
    CONS_CELL *cell = *link;
    if (reused_struct_type(cell->value, edits, editCount) != cell->value) {
      *link = cell->next;
      cell->next = discarded;
      discarded = cell;
    } else {
      link = &cell->next;
    }
  }
  csound->Free(csound, edits);
  rollback_struct_definitions(csound, &discarded);
  return keepCount;
}

int32_t process_struct_definitions_two_phase_tracked(CSOUND *csound,
                                                     TREE *structDefList,
                                                     CONS_CELL **newTypesOut) {
  if (structDefList == NULL) {
    return 1; // No struct definitions to process
  }

  size_t structCount = 0;
  TREE *current = structDefList;
  while (current != NULL) {
    if (current->type == STRUCT_TOKEN) {
      structCount++;
    }
    current = current->next;
  }
  if (structCount == 0) {
    return 1;
  }

  if (!register_struct_placeholders(csound, structDefList, newTypesOut)) {
    rollback_struct_definitions(csound, newTypesOut);
    return 0;
  }

  CS_TYPE **completedTypes =
    (CS_TYPE **)csound->Calloc(csound, sizeof(CS_TYPE *) * structCount);
  size_t completedCount = 0;

  // Phase 2a: Resolve all struct members without publishing constructors yet
  current = structDefList;
  while (current != NULL) {
    if (current->type == STRUCT_TOKEN) {
      char* structName = current->left->value->lexeme;
      CS_TYPE *type = NULL;
      int32_t newlyCompleted = 0;
      if (!populate_struct_definition(csound, current, &type,
                                      &newlyCompleted, newTypesOut)) {
        csound->ErrorMsg(csound, Str("[struct] Phase 2: ERROR processing struct '%s'\n"), structName ? structName : "(null)");
        rollback_completed_structs(csound, completedTypes, completedCount);
        rollback_struct_definitions(csound, newTypesOut);
        csound->Free(csound, completedTypes);
        return 0; // Error in Phase 2
      }
      if (newlyCompleted) {
        completedTypes[completedCount++] = type;
      }
    }
    current = current->next;
  }

  // Phase 2b: Reject scalar struct-member cycles before constructor registration
  const CS_TYPE **visited = NULL;
  size_t visitedCount = 0, visitedCap = 0;
  for (size_t i = 0; i < completedCount; i++) {
    if (check_struct_scalar_cycle(csound, completedTypes[i], NULL, &visited,
                                  &visitedCount, &visitedCap)) {
      csound->ErrorMsg(csound,
                       Str("cyclic scalar struct dependency involving '%s'\n"),
                       completedTypes[i]->varTypeName);
      rollback_completed_structs(csound, completedTypes, completedCount);
      rollback_struct_definitions(csound, newTypesOut);
      csound->Free(csound, (void *)visited);
      csound->Free(csound, completedTypes);
      return 0;
    }
  }
  csound->Free(csound, (void *)visited);

  completedCount = reuse_root_struct_types(csound, structDefList, completedTypes,
                                          completedCount, newTypesOut);

  // Phase 2c: Register constructors and assignment opcodes
  for (size_t i = 0; i < completedCount; i++) {
    CS_TYPE *type = completedTypes[i];
    register_struct_opcodes(csound, type);
    CS_MODULE *module = csoundModuleTypeOwner(csound, type);
    MODULE_STATE *state = csoundGetModuleState(csound);
    /* Preserve parse-ahead discovery of newly introduced root types. The
       retained-struct bookkeeping removes the slot if no parse adopts it. */
    if (module != NULL && csoundModuleOwner(module) == state->root_module &&
        get_struct_type_by_internal_name(csound->typePool, type->varTypeName) == NULL)
      csoundAddVariableType(csound, csound->typePool, type);
  }
  csound->Free(csound, completedTypes);
  return 1;
}

int32_t process_struct_definitions_two_phase(CSOUND *csound,
                                             TREE *structDefList) {
  CONS_CELL *newTypes = NULL;
  int32_t ok = process_struct_definitions_two_phase_tracked(csound,
                                                            structDefList,
                                                            &newTypes);
  if (newTypes != NULL) {
    cs_cons_free(csound, newTypes);
  }
  return ok;
}
