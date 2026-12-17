/*
  csound_orc_semantics.c:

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
#include <stddef.h>
#include <stdlib.h>
#include <ctype.h>
#include "csoundCore.h"
#include "csound_data_structures_internal.h"
#include "csound_orc.h"
#include "interlocks.h"
#include "namedins.h"
#include "parse_param.h"
#include "csound_type_system.h"
#include "csound_standard_types.h"
#include "arrays_internal.h"
#include "csound_orc_expressions.h"
#include "csound_orc_semantics.h"
#include "csound_orc_compile.h"
#include "csound_module.h"
#include "entry.h"
#include "opcode.h"
#include "opcode_deprecation.h"


static CS_VAR_POOL *find_global_annotation(char *varName,
                                           TYPE_TABLE* typeTable);
static int32_t is_label(char* ident, CONS_CELL* labelList);
static char* convert_internal_to_external(CSOUND* csound, char* arg);
static int32_t is_reserved(char*);
static char *check_optional_type(CSOUND *csound, char *name);
static char *resolve_struct_expr_type(CSOUND *csound, TREE *tree,
                                      TYPE_TABLE *typeTable);
static int32_t index_is_krate(CSOUND* csound, TREE* indices,
                              TYPE_TABLE* typeTable);

char *csound_orcget_text ( void *scanner );
uint64_t csound_orcget_locn(void *);
int32_t add_udo_definition(CSOUND *csound, bool newStyle, char *opname,
                           char *outtypes, char *intypes, int32_t flags,
                           OPCODINFO **definition);

/**
 * Helper: Find which imported module contains a variable that wasn't imported
 * Returns the module name (file path) if found, NULL otherwise
 * This is used to provide better error messages for undefined variables.
 */
static const char* find_unimported_var_module(CSOUND *csound, const char *varName) {
  MODULE_STATE *module_state = csoundGetModuleState(csound);
  if (module_state == NULL || module_state->current_module == NULL) {
    return NULL;
  }

  CS_MODULE *current = module_state->current_module;
  for (CS_MODULE *scope = current; scope != NULL; scope = scope->owner) {
    for (int32_t i = 0; i < scope->import_count; i++) {
      CS_MODULE *imported = scope->imports[i];
      if (csoundFindModuleVariable(csound, imported, varName) == NULL &&
          csoundFindModuleOpcodes(csound, imported, varName) == NULL) continue;
      if (!csoundIsItemImportAllowed(csound, current, imported, varName))
        return imported->file_path ? imported->file_path : imported->name;
    }
  }
  return NULL;
}

const char* SYNTHESIZED_ARG = "_synthesized";

char* csoundStrdup(CSOUND* csound, const char* str) {
  size_t len;
  char* retVal;

  if (str == NULL) return NULL;

  len = strlen(str);
  retVal = csound->Malloc(csound, len + 1);

  if (len > 0) {
    memcpy(retVal, str, len);
  }
  retVal[len] = '\0';

  return retVal;
}

char* cs_strndup(CSOUND* csound, const char* str, size_t size) {
  size_t len;
  char* retVal;

  if (str == NULL || size == 0) return NULL;
  len = strlen(str);

  if (size > len) { // catches if str is empty string
    return csoundStrdup(csound, str);
  }

  retVal = csound->Malloc(csound, size + 1);
  memcpy(retVal, str, size);
  retVal[size] = '\0';

  return retVal;
}

static char* get_expression_opcode_type(CSOUND* csound, TREE* tree) {
  switch(tree->type) {
  case '+':
    return "##add";
  case '-':
    return "##sub";
  case '*':
    return "##mul";
  case '%':
    return "##mod";
  case '/':
    return "##div";
  case '^':
    return "##pow";
  case S_UMINUS:
    return "##mul";
  case S_UPLUS:
    return "##mul";
  case '|':
    return "##or";
  case '&':
    return "##and";
  case S_BITSHIFT_RIGHT:
    return "##shr";
  case S_BITSHIFT_LEFT:
    return "##shl";
  case '#':
    return "##xor";
  case '~':
    return "##not";
  case T_ARRAY:
    return "##array_get";
  }
  csound->Warning(csound, Str("Unknown function type found: %d [%c]\n"),
                  tree->type, tree->type);
  return NULL;
}

static char* get_boolean_expression_opcode_type(CSOUND* csound, TREE* tree) {
  switch(tree->type) {
  case S_EQ:
    return "==";
  case S_NEQ:
    return "!=";
  case S_GE:
    return ">=";
  case S_LE:
    return "<=";
  case S_GT:
    return ">";
  case S_LT:
    return "<";
  case S_AND:
    return "&&";
  case S_OR:
    return "||";
  case S_UNOT:
    return "!";
  }
  csound->Warning(csound,
                  Str("Unknown boolean expression type found: %d\n"),
                  tree->type);
  return NULL;
}

char* create_array_arg_type(CSOUND* csound, CS_VARIABLE* arrayVar) {
  if (arrayVar->subType == NULL) return NULL;

  const char* varTypeName = csoundModuleTypeSignature(csound, arrayVar->subType);
  int32_t typeLen = (int32_t) strlen(varTypeName);
  int32_t len = arrayVar->dimensions + typeLen + 2;
  char* retVal = csound->Malloc(csound, len);

  // Use internal format: [typename] or [[typename]] for multi-dimensional
  memset(retVal, '[', arrayVar->dimensions);
  strNcpy(retVal + arrayVar->dimensions, varTypeName, typeLen + 1);
  retVal[len - 1] = '\0';
  retVal[len - 2] = ']';

  return retVal;
}

/* this checks if the annotated type exists */
char *check_annotated_type(CSOUND* csound, OENTRIES* entries,
                           char* outArgTypes) {
  int32_t i;
  for (i = 0; i < entries->count; i++) {
    OENTRY* temp = entries->entries[i];
    if (check_out_args(csound, outArgTypes, temp->outypes))
      return outArgTypes;
  }
  return NULL;
}

static int32_t is_irate(TREE *t)
{ /* check that argument is an i-rate constant or variable */
  if (t->type == INTEGER_TOKEN) {
    return 1;
  }
  else if (t->type == T_IDENT) {
    if (t->value->lexeme[0] != 'p' &&
        t->value->lexeme[0] != 'i' &&
        (t->value->lexeme[0] != 'g' ||
         t->value->lexeme[1] != 'i')) return 0;
    return 1;
  }
  else if (t->type == T_ARRAY) {
    if (is_irate(t->right)==0) return 0;
    t = t->next;
    while (t) {
      if (is_irate(t)==0) return 0;
      t = t->next;
    }
    return 1;
  }
  else return 0;
}

static CS_VARIABLE *find_parser_global(CSOUND *csound, TYPE_TABLE *typeTable,
                                      const char *name)
{
  CS_MODULE *scope = typeTable != NULL ? typeTable->module : NULL;
  CS_VARIABLE *var = NULL;
  if (scope != NULL && scope->owner != NULL) {
    /* The compiler owns this chain. Never link queued variable pools to
       one another: a merge can still be preparing a different edit. */
    var = csoundFindModuleVariable(csound, scope, name);
    for (CS_MODULE *pending = scope->owner->compiler_scope;
         var == NULL && pending != NULL; pending = pending->compiler_scope)
      var = csoundFindModuleVariable(csound, pending, name);
  } else if (typeTable != NULL && typeTable->globalPool != NULL) {
    var = csoundFindVariableWithName(csound, typeTable->globalPool, name);
  }
  if (var == NULL && scope != NULL && csoundModuleOwner(scope) !=
      csoundGetModuleState(csound)->root_module)
    return csoundFindSystemVariable(csound, name);
  if (var == NULL) var = csoundFindVariableWithName(csound, csound->engineState.varPool, name);
  csoundRequireModuleVariable(csound, scope, name, var);
  return var != NULL ? var : find_provisional_instr_var(csound, name);
}

// VL 19-10-24
// this is now to be used everywhere to find a variable
// from any pool - global or local
// Look in the local pool before the module and engine globals.
CS_VARIABLE* find_var_from_pools(CSOUND* csound, const char* varName,
                                 const char* varBaseName, TYPE_TABLE* typeTable) {
  CS_VARIABLE *var = csoundFindVariableWithName(csound, typeTable->localPool,
                                                varBaseName);
  if (var == NULL)
    var = find_parser_global(csound, typeTable, varBaseName);

  return var;
}

/* Strip any @global suffix before searching variable pools, matching get_arg_type2. */
static CS_VARIABLE* find_var_from_pools_annotated(CSOUND* csound,
                                                  const char* varName,
                                                  TYPE_TABLE* typeTable) {
  char* stripped = csoundStrdup(csound, varName);
  find_global_annotation(stripped, typeTable);
  CS_VARIABLE* var = find_var_from_pools(csound, stripped, stripped, typeTable);
  csound->Free(csound, stripped);
  return var;
}

/* Match the complete name, including indices too large to represent. */
int32_t is_pfield_name(const char *name)
{
  if (name == NULL || (*name != 'p' && *name != 'P')) return 0;
  const char *digit = name + 1;
  if (*digit < '0' || *digit > '9') return 0;
  do { ++digit; } while (*digit >= '0' && *digit <= '9');
  return *digit == '\0';
}

/* Return -1 for other identifiers or an index outside int32_t range. */
int32_t get_pfield_index(const char *name)
{
  if (!is_pfield_name(name)) return -1;
  int32_t index = 0;
  for (const char *digit = name + 1; *digit != '\0'; ++digit) {
    int32_t value = *digit - '0';
    if (index > (INT32_MAX - value) / 10) return -1;
    index = index * 10 + value;
  }
  return index;
}

static int32_t is_pfield(CSOUND *csound, TYPE_TABLE* typeTable, char *s)
{
  CS_VARIABLE *var = find_var_from_pools(csound, s, s, typeTable);
  // if symbol does not exist as a variable
  // or if it is a pfield type var
  if(var == NULL || var->varType == &CS_VAR_TYPE_P) {
    return get_pfield_index(s);
  }
  return (-1);
}

static char *resolve_struct_expr_type(CSOUND *csound, TREE *tree,
                                      TYPE_TABLE *typeTable) {
  char *s;
  CS_VARIABLE *var = NULL;

  if (UNLIKELY(tree->left == NULL)) {
    synterr(csound, Str("STRUCT_EXPR: tree->left is NULL at line %d\n"),
            tree->line);
    do_baktrace(csound, tree->locn);
    return NULL;
  }

  // Handle nested STRUCT_EXPR (e.g., var1.complex.imag)
  if (tree->left->type == STRUCT_EXPR) {
    char *nestedType = resolve_struct_expr_type(csound, tree->left, typeTable);
    if (nestedType == NULL) {
      return NULL;
    }
    const CS_TYPE *nestedStructType =
        csoundResolveModuleType(csound, nestedType);
    csound->Free(csound, nestedType);
    if (nestedStructType == NULL) {
      synterr(csound, Str("Cannot find type for nested struct expression\n"));
      do_baktrace(csound, tree->locn);
      return NULL;
    }
    s = tree->right->value->lexeme;
    CONS_CELL *cell = nestedStructType->members;
    CS_VARIABLE *memberVar = NULL;
    while (cell != NULL) {
      CS_VARIABLE *member = (CS_VARIABLE *)cell->value;
      if (!strcmp(member->varName, s)) {
        memberVar = member;
        break;
      }
      cell = cell->next;
    }
    if (memberVar == NULL) {
      synterr(csound, Str("No member '%s' found for variable at line %d\n"), s, tree->line);
      do_baktrace(csound, tree->locn);
      return NULL;
    }
    // Return array notation if final member is array
    if (memberVar->varType == &CS_VAR_TYPE_ARRAY) {
      char *result = create_array_arg_type(csound, memberVar);
      if (result == NULL) {
        synterr(csound, Str("Array member has unknown type at line %d\n"), tree->line);
        do_baktrace(csound, tree->locn);
        return NULL;
      }
      return result;
    }
    return csoundStrdup(csound, csoundModuleTypeSignature(csound, memberVar->varType));
  }

  // Handle both simple struct access (struct.member) and array struct access
  if (tree->left->value == NULL) {
    // Array expression like var0[indx] or nested
    if (tree->left->type == T_ARRAY && tree->left->left != NULL) {
      if (tree->left->left->type == STRUCT_EXPR) {
        // structArray[index].member -> resolve element struct type
        char *structArrayType =
            resolve_struct_expr_type(csound, tree->left->left, typeTable);
        if (structArrayType == NULL) {
          return NULL;
        }

        char *elementType = NULL;
        int len = (int)strlen(structArrayType);
        if (len >= 3 && structArrayType[0] == '[' &&
            structArrayType[len - 1] == ']') {
          elementType = csound->Malloc(csound, len - 1);
          strncpy(elementType, structArrayType + 1, len - 2);
          elementType[len - 2] = '\0';
        } else if (structArrayType[0] == ':') {
          char *semicolon = strchr(structArrayType, ';');
          if (semicolon != NULL) {
            int typeNameLen = (int)(semicolon - structArrayType - 1);
            elementType = csound->Malloc(csound, typeNameLen + 1);
            strncpy(elementType, structArrayType + 1, typeNameLen);
            elementType[typeNameLen] = '\0';
          }
        } else if (len > 2 && structArrayType[len - 2] == '[' &&
                   structArrayType[len - 1] == ']') {
          elementType = csoundStrdup(csound, structArrayType);
          elementType[len - 2] = '\0';
        }
        if (elementType != NULL) {
          // Ensure user-defined names are in internal format :Type;
          char *internalElementType = NULL;
          if (strlen(elementType) > 1 && elementType[0] != ':' && elementType[0] != '[') {
            size_t bl = strlen(elementType);
            internalElementType = csound->Malloc(csound, bl + 3);
            internalElementType[0] = ':';
            memcpy(internalElementType + 1, elementType, bl);
            internalElementType[bl + 1] = ';';
            internalElementType[bl + 2] = '\0';
          } else {
            internalElementType = check_optional_type(csound, elementType);
            if (!internalElementType) internalElementType = csoundStrdup(csound, elementType);
          }
          const CS_TYPE *structType = csoundResolveModuleType(csound, internalElementType);
          csound->Free(csound, elementType);
          csound->Free(csound, internalElementType);
          csound->Free(csound, structArrayType);
          if (structType == NULL) {
            synterr(csound, Str("Cannot find struct type for array element at line %d\n"), tree->line);
            do_baktrace(csound, tree->locn);
            return NULL;
          }
          s = tree->right->value->lexeme;
          CONS_CELL *cell = structType->members;
          CS_VARIABLE *memberVar = NULL;
          while (cell != NULL) {
            CS_VARIABLE *member = (CS_VARIABLE *)cell->value;
            if (!strcmp(member->varName, s)) {
              memberVar = member;
              break;
            }
            cell = cell->next;
          }
          if (memberVar == NULL) {
            synterr(csound, Str("No member '%s' found in struct at line %d\n"), s, tree->line);
            do_baktrace(csound, tree->locn);
            return NULL;
          }
          char *result;
          if (memberVar->varType == &CS_VAR_TYPE_ARRAY) {
            result = create_array_arg_type(csound, memberVar);
            if (result == NULL) {
              synterr(csound, Str("Array member has unknown type at line %d\n"), tree->line);
              do_baktrace(csound, tree->locn);
              return NULL;
            }
          } else {
            result = csoundStrdup(csound, csoundModuleTypeSignature(csound, memberVar->varType));
          }
          return result;
        } else {
          synterr(csound, Str("Expected array type but got '%s' at line %d\n"),
                  structArrayType, tree->line);
          csound->Free(csound, structArrayType);
          do_baktrace(csound, tree->locn);
          return NULL;
        }
      } else if (tree->left->left->value != NULL &&
                 tree->left->left->value->lexeme != NULL) {
        // Simple array access like var0[indx]
        s = tree->left->left->value->lexeme;
      } else {
        synterr(csound,
                Str("STRUCT_EXPR: Cannot find struct name for array access at line %d\n"),
                tree->line);
        do_baktrace(csound, tree->locn);
        return NULL;
      }
    } else {
      synterr(csound,
              Str("STRUCT_EXPR: Unexpected structure for array access at line %d\n"),
              tree->line);
      do_baktrace(csound, tree->locn);
      return NULL;
    }
  } else {
    // Simple struct access
    if (UNLIKELY(tree->left->value->lexeme == NULL)) {
      synterr(
          csound,
          Str("STRUCT_EXPR: tree->left->value->lexeme is NULL at line %d\n"),
          tree->line);
      do_baktrace(csound, tree->locn);
      return NULL;
    }
    s = tree->left->value->lexeme;

    // Check if this is a module alias access (e.g., modX.giVar)
    CS_VARIABLE *local = cs_hash_table_get(csound, typeTable->localPool->table, s);
    CS_MODULE *aliased_module = local == NULL ? csoundFindModuleByAlias(csound, s) : NULL;
    if (aliased_module != NULL) {
      // This is module member access, look up the member in the module's varPool
      if (tree->right == NULL || tree->right->value == NULL ||
          tree->right->value->lexeme == NULL) {
        synterr(csound, Str("Module member access requires a member name at line %d\n"),
                tree->line);
        do_baktrace(csound, tree->locn);
        return NULL;
      }
      char *memberName = tree->right->value->lexeme;
      CS_VARIABLE *moduleVar = csoundFindModuleVariable(csound, aliased_module, memberName);
      if (moduleVar == NULL) {
        synterr(csound, Str("No member '%s' found in module '%s' at line %d\n"),
                memberName, aliased_module->name ? aliased_module->name : s, tree->line);
        do_baktrace(csound, tree->locn);
        return NULL;
      }
      // Return the type of the module variable
      if (moduleVar->varType == &CS_VAR_TYPE_ARRAY) {
        char *result = create_array_arg_type(csound, moduleVar);
        if (result == NULL) {
          synterr(csound, Str("Array member has unknown type at line %d\n"), tree->line);
          do_baktrace(csound, tree->locn);
          return NULL;
        }
        return result;
      }
      return csoundStrdup(csound, csoundModuleTypeSignature(csound, moduleVar->varType));
    }
  }

  // Only look up the variable if we have a simple identifier (not nested struct
  // arrays)
  if (s != NULL) {
    var = find_var_from_pools(csound, s, s, typeTable);
  }

  if (UNLIKELY(var == NULL)) {
    /* Check if variable exists in an imported module but wasn't imported */
    const char *source_module = find_unimported_var_module(csound, s);
    if (source_module != NULL) {
      synterr(csound, Str("Variable '%s' exists in module '%s' but was not imported at line %d\n"),
              s, source_module, tree->line);
    } else {
      synterr(csound, Str("Variable '%s' used before defined at line %d\n"), s, tree->line);
    }
    do_baktrace(csound, tree->locn);
    return NULL;
  }

  // For array access like var0[indx].member, use the element type for member
  // lookup
  const CS_TYPE *structType = var->varType;
  if (tree->left->value == NULL && tree->left->type == T_ARRAY) {
    if (var->varType != &CS_VAR_TYPE_ARRAY) {
      synterr(csound, Str("Variable '%s' is not an array at line %d\n"), s, tree->line);
      do_baktrace(csound, tree->locn);
      return NULL;
    }
    if (var->subType == NULL) {
      synterr(csound, Str("Array '%s' has no element type defined at line %d\n"), s, tree->line);
      do_baktrace(csound, tree->locn);
      return NULL;
    }
    structType = var->subType;
  }

  TREE *t = tree->right;
  while (t != NULL) {
    s = t->value->lexeme;
    CONS_CELL *cell = structType->members;
    CS_VARIABLE *nextVar = NULL;
    while (cell != NULL) {
      CS_VARIABLE *member = (CS_VARIABLE *)cell->value;
      if (!strcmp(member->varName, s)) {
        nextVar = member;
        break;
      }
      cell = cell->next;
    }
    if (nextVar == NULL) {
      synterr(csound, Str("No member '%s' found for variable at line %d\n"), s, tree->line);
      do_baktrace(csound, tree->locn);
      return NULL;
    }
    var = nextVar;
    structType = var->varType;
    t = t->next;
  }

  char *result;
  if (var->varType == &CS_VAR_TYPE_ARRAY) {
    result = create_array_arg_type(csound, var);
    if (result == NULL) {
      synterr(csound, Str("Array member has unknown type at line %d\n"), tree->line);
      do_baktrace(csound, tree->locn);
      return NULL;
    }
  } else {
    result = csoundStrdup(csound, csoundModuleTypeSignature(csound, var->varType));
  }
  return result;
}

/* Convert type[][] to [[type]. The caller owns the returned string,
   including when the annotation names a scalar type. */
static char *convert_array_type_string(CSOUND *csound,
                                       const char *str) {
  const char *check = str;
  size_t dim = 0;
  while(*check != '\0') {
    if(*check == '[') dim++;
    check++;
  }
  size_t typeLen = strlen(str) - 2 * dim;
  char *base = cs_strndup(csound, str, typeLen);
  const CS_TYPE *type = csoundResolveModuleType(csound, base);
  const char *name = type != NULL ? csoundModuleTypeSignature(csound, type) : base;
  typeLen = strlen(name);
  char *result;
  if(dim){
    char *arr = csoundCalloc(csound, dim + typeLen + 2);
    memset(arr, '[', dim);
    memcpy(arr + dim, name, typeLen);
    /* Internal array types have one closing bracket, at every rank. */
    arr[dim + typeLen] = ']';
    result = arr;
  } else result = csoundStrdup(csound, name);
  csound->Free(csound, base);
  return result;
}

/* Whether an index given to i(karray, ...) is computed in performance, and
   so has no value at init, where i reads it: a k-rate expression or
   comparison, or one that reads an array at a k index. An element read at
   i indexes is read at init, whatever its type. */
static int32_t is_perf_index(CSOUND* csound, TREE* index, TYPE_TABLE* typeTable)
{
  char* type;
  int32_t perf;
  if (tree_has_k_rate_array_index(csound, index->left, typeTable) ||
      tree_has_k_rate_array_index(csound, index->right, typeTable))
    return 1;
  if (index->type == T_ARRAY)
    return index_is_krate(csound, index->right, typeTable) > 0;
  type = get_arg_type2(csound, index, typeTable);
  perf = type != NULL && (*type == 'k' || *type == 'B');
  csound->Free(csound, type);
  return perf;
}

/* Deal with odd case of i(expressions). Called once the arguments are
   typed, so each index has a type. */
static void check_i_argument(CSOUND* csound, TREE* tree, TYPE_TABLE* typeTable)
{
  TREE* index;
  char* type;
  int32_t array;
  if(csoundGetDebug(csound) & DEBUG_SEMANTICS)
    print_tree(csound, "i()", tree);
  /* No argument: no form of i matches, which is the caller's error to report */
  if (tree->right == NULL)
    return;
  if (tree->right->type == T_ARRAY &&
      tree->right->left->type == T_IDENT &&
      is_irate(tree->right->right)) {
    synterr(csound, Str("Use of i() with array element ill formed on line %d\n"), tree->line);
  }
  else
    if (UNLIKELY(is_expression_node(tree->right)))
      synterr(csound,
              Str("Use of i() with expression not permitted on line %d\n"),
              tree->line);
  /* Only the array form, i(karray, index, ...), takes more arguments */
  if (tree->right->next == NULL)
    return;
  type = get_arg_type2(csound, tree->right, typeTable);
  array = type != NULL && *type == '[';
  csound->Free(csound, type);
  if (!array)
    return;
  for (index = tree->right->next; index != NULL; index = index->next) {
    if (UNLIKELY((is_expression_node(index) ||
                  is_boolean_expression_node(index)) &&
                 is_perf_index(csound, index, typeTable)))
      synterr(csound, Str("Use of i() with a k-rate expression as index "
                          "not permitted on line %d\n"), tree->line);
  }
}

/* This function gets arg type with checking type table */
static char* get_arg_type2_impl(CSOUND* csound, TREE* tree,
                                TYPE_TABLE* typeTable);

/* Whether tree reads a member of an array element read at a k index, or an
   element of such a member, as fs[kIndex].flags[1] and
   hs[kIndex].points[1].on. */
static int32_t is_member_read_at_k_index(CSOUND* csound, TREE* tree,
                                         TYPE_TABLE* typeTable)
{
  if (tree->type == T_ARRAY && tree->left != NULL) tree = tree->left;
  if (tree->type != STRUCT_EXPR) return 0;
  while (tree->type == STRUCT_EXPR && tree->left != NULL) tree = tree->left;
  return tree->type == T_ARRAY &&
    (index_is_krate(csound, tree->right, typeTable) > 0 ||
     tree_has_k_rate_array_index(csound, tree->right, typeTable) ||
     (tree->left != NULL &&
      is_member_read_at_k_index(csound, tree->left, typeTable)));
}

char* get_arg_type2(CSOUND* csound, TREE* tree, TYPE_TABLE* typeTable)
{
  char* type = get_arg_type2_impl(csound, tree, typeTable);
  /* A b member read through an array element at a k index changes at
     performance, so it is a B, as expand_struct_array_member_read types it:
     a statement chooses its entry from this type before the member is
     expanded, and = from a b to a B runs at init only. */
  if (type != NULL && !strcmp(type, "b") &&
      is_member_read_at_k_index(csound, tree, typeTable))
    type[0] = 'B';
  /* Callers own each returned type string. Register recursive results too,
     since a later argument can fail before its caller releases them. */
  return csoundParserOwn(csound, type);
}

static char* get_arg_type2_impl(CSOUND* csound, TREE* tree, TYPE_TABLE* typeTable)
{
  char* s;
  char* t;
  //CS_TYPE* type;
  CS_VARIABLE* var;
  char* varBaseName;

  if (is_expression_node(tree)) {
    TREE* nodeToCheck = tree;

    // Special case for STRUCT_EXPR: return the actual member type
    if (tree->type == STRUCT_EXPR) {
      char* memberType = resolve_struct_expr_type(csound, tree, typeTable);
      if (memberType) {
        return memberType;
      }
      // Fall through to generic expression handling if resolution fails
    }

    if (tree->type == T_ARRAY) {
      if (tree->left->type == T_FUNCTION) {
        char *fnReturn;
        if ((fnReturn = get_arg_type2(csound, tree->left, typeTable)) &&
            *fnReturn == '[') {
          // Strip both '[' and ']' from array type notation like "[i]" to get "i"
          size_t len = strlen(fnReturn);
          if (len >= 3 && fnReturn[len-1] == ']') {
            char *result = csound->Malloc(csound, len - 1);
            strncpy(result, &fnReturn[1], len - 2);
            result[len - 2] = '\0';
            csound->Free(csound, fnReturn);
            return result;
          } else {
            csound->Free(csound, fnReturn);
            return NULL;
          }
        } else {
          if (fnReturn) csound->Free(csound, fnReturn);
          synterr(csound,
                  Str("non-array type for function %s line %d\n"),
                  tree->left->value->lexeme, tree->line);
          do_baktrace(csound, tree->locn);
          return NULL;
        }
      } else if (tree->left->type == STRUCT_EXPR) {
        // Handle struct member array access like users.names[0]
        char *memberType = get_arg_type2(csound, tree->left, typeTable);
        if (memberType) {
          size_t len = strlen(memberType);
          // Check if it's an array type - internal format is [type] or [[type]] etc.
          if (len >= 3 && memberType[0] == '[' && memberType[len-1] == ']') {
            // Return the element type (strip the [ prefix and ] suffix)
            // memberType is like "[S]", we want "S"
            char *result = csound->Malloc(csound, len - 1); // len-2 for content + 1 for null terminator
            strncpy(result, &memberType[1], len - 2);
            result[len - 2] = '\0';
            csound->Free(csound, memberType);
            return result;
          } else {
            csound->Free(csound, memberType);
            synterr(csound,
                    Str("non-array type for struct member access at line %d\n"),
                    tree->line);
            do_baktrace(csound, tree->locn);
            return NULL;
          }
        } else {
          synterr(csound,
                  Str("non-array type for struct member access at line %d\n"),
                  tree->line);
          do_baktrace(csound, tree->locn);
          return NULL;
        }
      } else {
        varBaseName = tree->left->value->lexeme;
        var = find_var_from_pools_annotated(csound, varBaseName, typeTable);

        if (var == NULL) {
          synterr(csound,
                  Str("unable to find array operator for var %s line %d\n"),
                  varBaseName, tree->line);
          do_baktrace(csound, tree->locn);
          return NULL;
        } else {
          // Generic array (CS_VAR_TYPE_ARRAY) vs typed arrays (dimensions>0 with element varType)
          if (var->varType == &CS_VAR_TYPE_ARRAY) {
            // Generic array: element type in subType
            return csoundStrdup(csound, csoundModuleTypeSignature(csound, var->subType));
          } else if (var->dimensions > 0) {
            // Typed array (e.g., k[], i[], S[]): element type is varType itself
            return csoundStrdup(csound, csoundModuleTypeSignature(csound, var->varType));
          } else if (var->varType == &CS_VAR_TYPE_A) {
            return csoundStrdup(csound, "k");
          } else if (type_has_index_opcode(csound, var->varType, "##array_get")) {
            return resolve_index_get_type(csound, var->varType, tree->right, typeTable);
          } else if (tree->type == T_ARRAY) {
            // If we're accessing as T_ARRAY but have no subType/dimensions,
            // it's a typed array like k[], return the varType (element type)
            return csoundStrdup(csound, csoundModuleTypeSignature(csound, var->varType));
          }

          synterr(csound,
                  Str("invalid array type %s line %d\n"),
                  var->varType->varTypeName, tree->line);
          return NULL;
        }
      }
    }

    if (tree->type == '?') {
      char* arg1, *arg2, *ans, *out;
      char condInTypes[64];

      ans = get_arg_type2(csound, tree->left, typeTable);
      if (UNLIKELY(ans == NULL || (*ans != 'b' && *ans != 'B'))) {
        synterr(csound,
                Str("non-boolean expression found for ternary operator,"
                    " line %d\n"), tree->line);
        do_baktrace(csound, tree->locn);
        return NULL;
      }
      arg1 = get_arg_type2(csound, tree->right->left, typeTable);
      arg2 = get_arg_type2(csound, tree->right->right, typeTable);

      snprintf(condInTypes, 64, "%s%s%s", ans, arg1, arg2);

      OENTRIES* opentries = find_opcode2(csound, ":cond");
      out = resolve_opcode_get_outarg(csound,
                                      opentries,
                                      condInTypes);

      csound->Free(csound, opentries);
      if (UNLIKELY(out == NULL)) {
        char *displayCondition = csoundFormatTypeName(csound, ans, 0);
        char *displayTrue = csoundFormatTypeName(csound, arg1, 0);
        char *displayFalse = csoundFormatTypeName(csound, arg2, 0);
        synterr(csound,
                Str("unable to find ternary operator for "
                    "types '%s ? %s : %s' line %d\n"),
                displayCondition, displayTrue, displayFalse, tree->line);
        csound->Free(csound, displayCondition);
        csound->Free(csound, displayTrue);
        csound->Free(csound, displayFalse);
        do_baktrace(csound, tree->locn);
        return NULL;
      }

      csound->Free(csound, arg1);
      csound->Free(csound, arg2);
      csound->Free(csound, ans);
      return csoundStrdup(csound, out);

    }

    if (tree->type == T_FUNCTION) {
      char* argTypeRight = get_arg_string_from_tree(csound,
                                                    tree->right, typeTable);
      if (tree->right != NULL && argTypeRight == NULL) {
        return NULL;
      }
      char* opname = tree->value->lexeme;
      if (!strcmp(opname, "i")) {
        check_i_argument(csound, tree, typeTable);
      }
      OENTRIES* entries = find_opcode2(csound, opname);
      char * out;

      if (tree->value->optype != NULL) /* if there is type annotation */
        out = check_annotated_type(csound, entries, tree->value->optype);
      else  out = resolve_opcode_get_outarg(csound, entries, argTypeRight);


      if (UNLIKELY(out == 0)) {
        char *displayTypes = csoundFormatTypeList(csound, argTypeRight);
        synterr(csound, Str("opcode '%s' for expression with arg "
                            "types %s not found, line %d\n"),
                opname, displayTypes, tree->line);
        csound->Free(csound, displayTypes);
        do_baktrace(csound, tree->locn);
        csound->Free(csound, argTypeRight);
        csound->Free(csound, entries);
        return NULL;
      }

      if (args_required(out) == 1) {
        char** args = split_args(csound, out);
        char *ret = csoundStrdup(csound, args[0]);
        free_split_args(csound, args);
        csound->Free(csound, argTypeRight);
        csound->Free(csound, entries);
        return ret;
      }

      char *displayTypes = csoundFormatTypeList(csound, argTypeRight);
      synterr(csound, Str("opcode '%s' for expression with arg "
                          "types %s returns out-args != 1, line %d\n"),
              opname, displayTypes, tree->line);
      csound->Free(csound, displayTypes);
      do_baktrace(csound, tree->locn);

      csound->Free(csound, argTypeRight);
      csound->Free(csound, entries);
      return NULL;

    }

    char* argTypeRight = get_arg_type2(csound,
                                       nodeToCheck->right, typeTable);

    if (nodeToCheck->left != NULL) {
      char* argTypeLeft = get_arg_type2(csound, nodeToCheck->left, typeTable);

      char* opname = get_expression_opcode_type(csound, nodeToCheck);
      int32_t len1, len2;
      char* inArgTypes;
      char* out;

      if (UNLIKELY(argTypeLeft == NULL || argTypeRight == NULL)) {
        synterr(csound,
                Str("Unable to verify arg types for expression '%s' at line %d\n"),
                opname, tree->line);
        do_baktrace(csound, tree->locn);
        return NULL;
      }

      OENTRIES* entries = find_opcode2(csound, opname);

      argTypeLeft = csoundParserOwn(csound,
        convert_internal_to_external(csound, argTypeLeft));
      argTypeRight = csoundParserOwn(csound,
        convert_internal_to_external(csound, argTypeRight));


      len1 = (int32_t) strlen(argTypeLeft);
      len2 = (int32_t) strlen(argTypeRight);
      inArgTypes = csoundParserOwn(csound,
        csound->Malloc(csound, len1 + len2 + 1));



      memcpy(inArgTypes, argTypeLeft, len1);
      memcpy(inArgTypes + len1, argTypeRight, len2);

      inArgTypes[len1 + len2] = '\0';

      out = resolve_opcode_get_outarg(csound, entries, inArgTypes);
      csound->Free(csound, entries);

      if (UNLIKELY(out == NULL)) {
        char *displayTypes = csoundFormatTypeList(csound, inArgTypes);
        synterr(csound, Str("opcode '%s' for expression with arg "
                            "types %s not found, line %d\n"),
                opname, displayTypes, tree->line);
        csound->Free(csound, displayTypes);
        do_baktrace(csound, tree->locn);
        csound->Free(csound, inArgTypes);
        return NULL;
      }

      csound->Free(csound, argTypeLeft);
      csound->Free(csound, argTypeRight);
      csound->Free(csound, inArgTypes);
      return csoundStrdup(csound, out);

    } else {
      return argTypeRight;
    }

  }

  if (is_boolean_expression_node(tree)) {
    if (tree->type == S_UNOT) {
      return get_arg_type2(csound, tree->left, typeTable);
    }
    else {
      char* argTypeLeft = get_arg_type2(csound, tree->left, typeTable);
      char* argTypeRight = get_arg_type2(csound, tree->right, typeTable);

      char* opname = get_boolean_expression_opcode_type(csound, tree);
      int32_t len1, len2;
      char* inArgTypes;
      char* out;
      OENTRIES* entries;

      if (UNLIKELY(argTypeLeft == NULL || argTypeRight == NULL)) {
        synterr(csound,
                Str("Unable to verify arg types for boolean expression '%s'\n"
                    "Line %d\n"),
                opname, tree->line);
        do_baktrace(csound, tree->locn);
        return NULL;
      }

      entries = find_opcode2(csound, opname);

      len1 = (int32_t) strlen(argTypeLeft);
      len2 = (int32_t) strlen(argTypeRight);
      inArgTypes = csoundParserOwn(csound,
        csound->Malloc(csound, len1 + len2 + 1));

      memcpy(inArgTypes, argTypeLeft, len1);
      memcpy(inArgTypes + len1, argTypeRight, len2);

      inArgTypes[len1 + len2] = '\0';

      out = resolve_opcode_get_outarg(csound, entries, inArgTypes);
      csound->Free(csound, entries);

      if (UNLIKELY(out == NULL)) {
        char *displayLeft = csoundFormatTypeName(csound, argTypeLeft, 0);
        char *displayRight = csoundFormatTypeName(csound, argTypeRight, 0);
        synterr(csound, Str("error: boolean expression '%s' with arg "
                            "types %s, %s not found, line %d\n"),
                opname, displayLeft, displayRight, tree->line);
        csound->Free(csound, displayLeft);
        csound->Free(csound, displayRight);
        do_baktrace(csound, tree->locn);
        csound->Free(csound, inArgTypes);
        return NULL;
      }

      csound->Free(csound, argTypeLeft);
      csound->Free(csound, argTypeRight);
      csound->Free(csound, inArgTypes);
      return csoundStrdup(csound, out);

    }
  }

  if(tree == NULL) {
   synterr(csound, Str("NULL tree\n"));
#ifdef CSOUND_WASI_REALTIME
   csound->LongJmp(csound, 1);
#else
   jump_on(csound, 1);  /* as longjmp(csound->exitjmp, 0) gave */
#endif
   return 0;
  }

  switch(tree->type) {
  case NUMBER_TOKEN:
  case INTEGER_TOKEN:
    return csoundStrdup(csound, "c");     /* const */
  case FALSE_TOKEN: {  // trap false expr here
    CS_VARIABLE *var = find_var_from_pools(csound, "false",
                                           "false", typeTable);
    if(var == NULL) {
    var = add_global_variable(csound, csound->engineState.varPool,
                        (CS_TYPE*)&CS_VAR_TYPE_b, "false", NULL);
    int32_t *p = (int32_t *) &(var->memBlock->value);
    *p = 0;
    }
  }
  return csoundStrdup(csound, "b");  /* boolean */
  case TRUE_TOKEN: { // trap true expr here
     CS_VARIABLE *var = find_var_from_pools(csound, "true",
                                           "true", typeTable);
    if(var == NULL) {
     var = add_global_variable(csound, csound->engineState.varPool,
                        (CS_TYPE*)&CS_VAR_TYPE_b, "true", NULL);
    int32_t *p = (int32_t *) &(var->memBlock->value);
    *p = 1;
    }
  }
  return csoundStrdup(csound, "b");     /* boolean */
  case FALSEK_TOKEN: {  // trap false expr here
    CS_VARIABLE *var = find_var_from_pools(csound, "falsek",
                                           "falsek", typeTable);
    if(var == NULL) {
    var = add_global_variable(csound, csound->engineState.varPool,
                        (CS_TYPE*)&CS_VAR_TYPE_B, "falsek", NULL);
    int32_t *p = (int32_t *) &(var->memBlock->value);
    *p = 0;
    }
  }
  return csoundStrdup(csound, "B");  /* Boolean */
  case TRUEK_TOKEN: { // trap true expr here
     CS_VARIABLE *var = find_var_from_pools(csound, "truek",
                                           "truek", typeTable);
    if(var == NULL) {
     var = add_global_variable(csound, csound->engineState.varPool,
                        (CS_TYPE*)&CS_VAR_TYPE_B, "truek", NULL);
    int32_t *p = (int32_t *) &(var->memBlock->value);
    *p = 1;
    }
  }
  return csoundStrdup(csound, "B");     /* Boolean */
  case STRING_TOKEN:
    return csoundStrdup(csound, "S");   /* quoted String */
  case LABEL_TOKEN:
    //FIXME: Need to review why label token is used so much in parser,
    //for now treat as T_IDENT
  case T_ARRAY_IDENT:
    //check
    if((var = csoundFindVariableWithName(csound, typeTable->localPool,
                                         tree->value->lexeme)) != NULL) {
      if(var->varType != &CS_VAR_TYPE_ARRAY) {
      synterr(csound, Str("Array variable name '%s' used before as a different "
                          "type at line %d\n"),
              tree->value->lexeme, tree->line);
      do_baktrace(csound, tree->locn);
      return NULL;
      }
    }
    __attribute__((fallthrough));
  case T_IDENT:
    s = tree->value->lexeme;
    if (s == NULL) {
      /* VL: 8/3/2018
         something very wrong happened.
         To prevent a crash, we get out
         here. Not sure if any other
         diagnostics are due */
      return NULL;
    }

    /* Check instrument names staged by this parse, then cross-parse references. */
    var = find_parser_global(csound, typeTable, s);
    if (var != NULL && var->varType == &CS_VAR_TYPE_INSTR)
      return csoundStrdup(csound, csoundModuleTypeSignature(csound, var->varType));

    if(!strcmp(tree->value->lexeme, "this_instr")) {
      const CS_TYPE *varType = &CS_VAR_TYPE_INSTR;
       // found this, return type.
       return csoundStrdup(csound, csoundModuleTypeSignature(csound, varType));
     }

     if(!strcmp(tree->value->lexeme, "this")) {
      const CS_TYPE *varType = &CS_VAR_TYPE_INSTR_INSTANCE;
       // found this, return type.
       return csoundStrdup(csound, csoundModuleTypeSignature(csound, varType));
     }

    if (is_reserved(s)) {
      return csoundStrdup(csound, "r");                              /* rsvd */
    }

    if (is_label(s, typeTable->labelList)) {
      return csoundStrdup(csound, "l");
    }

    if ((*s >= '1' && *s <= '9') || *s == '.' || *s == '-' || *s == '+' ||
        (*s == '0' && strcmp(s, "0dbfs") != 0))
      return csoundStrdup(csound, "c");                          /* const */
    if (*s == '"')
      return csoundStrdup(csound, "S");

    if (is_pfield(csound, typeTable, s) >= 0)
      return csoundStrdup(csound, "p");                      /* p-field number */

    varBaseName = s;

    if (*s == '#') {
      // find synthetic vars
      s++;
      var = find_var_from_pools(csound, s, tree->value->lexeme, typeTable);
    }
    else {
      // other vars
      var = find_var_from_pools_annotated(csound, s, typeTable);
    }

    if (UNLIKELY(var == NULL)) {
      /* Check if variable exists in an imported module but wasn't imported */
      const char *source_module = find_unimported_var_module(csound, tree->value->lexeme);
      if (source_module != NULL) {
        synterr(csound, Str("Variable '%s' exists in module '%s' but was not imported, line %d\n"),
                tree->value->lexeme, source_module, tree->line);
      } else {
        synterr(csound, Str("get_arg_type2: Variable '%s' used before defined, line %d\n"),
                tree->value->lexeme, tree->line);
      }
      do_baktrace(csound, tree->locn);
      return NULL;
    }

     if (var->varType == &CS_VAR_TYPE_ARRAY) {
        char *res = create_array_arg_type(csound, var);
        if (res==NULL) {        /* **REVIEW** this double syntax error */
          synterr(csound, Str("Array of unknown type at line %d\n"), tree->line);
          do_baktrace(csound, tree->locn);
        }
        return res;
      } else {
        return csoundStrdup(csound, csoundModuleTypeSignature(csound, var->varType));
      }

  case T_TYPED_IDENT:
    // in the case of arrays, we need to convert from type[] to [type]
    // so that semantic analysis can identify the type correctly
    return convert_array_type_string(csound, tree->value->optype);
  case STRUCT_EXPR:
    return resolve_struct_expr_type(csound, tree, typeTable);

  case T_ARRAY:

    s = tree->value->lexeme;

    if (*s == '#') s++;
    if (*s == 'g') s++;

    t = s;

    int32_t len = 1;
    while (*t == '[') {
      t++;
      len++;
    }

    char* retVal = csound->Malloc(csound, (len + 2) * sizeof(char));
    memcpy(retVal, s, len);
    retVal[len] = ']';
    retVal[len + 1] = '\0';

    return retVal;

  default:
    csoundWarning(csound, Str("Unknown arg type: %d at line %d\n"), tree->type, tree->line);
    print_tree(csound, "Arg Tree\n", tree);
    return NULL;
  }
}



char* get_opcode_short_name(CSOUND* csound, char* opname) {

  char* dot = strchr(opname, '.');
  if (dot != NULL) {
    uint64_t opLen = dot - opname;
    return cs_strndup(csound, opname, opLen);
  }
  return opname;
}

/* find opcode with the specified name in opcode list */
/* returns index to opcodlst[], or zero if the opcode cannot be found */
OENTRY* find_opcode(CSOUND *csound, char *opname)
{
  char *shortName;
  CONS_CELL* head;
  OENTRY* retVal;

  if (opname[0] == '\0' || isdigit(opname[0]))
    return 0;

  shortName = get_opcode_short_name(csound, opname);

  head = cs_hash_table_get(csound, csound->opcodes, shortName);

  retVal = (head != NULL) ? head->value : NULL;
  if (shortName != opname) csound->Free(csound, shortName);

  return retVal;

   }

static OENTRIES* get_entries(CSOUND* csound, int32_t count)
{
  /* This lookup owns only its array; the OENTRY values remain borrowed. */
  OENTRIES* x = csoundParserOwn(csound,
    csound->Calloc(csound, sizeof(OENTRIES) + sizeof(OENTRY*) * count));
  x->count = count;
  return x;
}

OENTRIES *find_opcode_entries_locked(CSOUND *csound, char *shortName)
{
  CONS_CELL *head = cs_hash_table_get(csound, csound->opcodes, shortName);
  OENTRIES *entries = get_entries(csound, cs_cons_length(head));
  MODULE_STATE *state = csound->module_state;
  int32_t count = 0;
  for (; head != NULL; head = head->next) {
    OENTRY *entry = head->value;
    const OPCODINFO *info = entry->useropinfo;
    if (info == NULL || state == NULL || info->module == NULL ||
        info->module == state->root_module)
      entries->entries[count++] = entry;
  }
  entries->count = count;
  return entries;
}

/* Finds OENTRIES that match the given opcode name.  May return multiple
 * OENTRY*'s for each entry in a polyMorphic opcode.
 * Supports qualified names like "module.opcode" for module-scoped UDO access.
 */
OENTRIES* find_opcode2(CSOUND* csound, char* opname)
{
  char *shortName;
  OENTRIES* retVal;
#ifdef CSOUND_WASI_REALTIME
  CSOUND_WASI_COMPILE_JUMP *compile = csoundWasiCompileJumpContext(csound);
  int32_t canRecover = compile != NULL ? compile->enabled : 0;
#endif

  if (UNLIKELY(opname == NULL)) {
    return NULL;
  }

  CS_MODULE *scope = csoundGetModuleState(csound)->current_module;
  CONS_CELL *module_entries = NULL;
  char *dot = strchr(opname, '.');
  if (dot != NULL && dot != opname && dot[1] != '\0') {
    char *alias = cs_strndup(csound, opname, dot - opname);
    CS_MODULE *source = csoundFindModuleByAlias(csound, alias);
    csound->Free(csound, alias);
    if (source != NULL) {
      module_entries = csoundFindModuleOpcodes(csound, source, dot + 1);
      retVal = get_entries(csound, cs_cons_length(module_entries));
      int32_t i = 0;
      for (CONS_CELL *cell = module_entries; cell != NULL; cell = cell->next)
        retVal->entries[i++] = cell->value;
      return retVal;
    }
  } else {
    module_entries = csoundFindModuleOpcodes(csound, scope, opname);
  }
  shortName = get_opcode_short_name(csound, opname);

  /* Lock to protect hash table read during concurrent compilations */
#ifdef CSOUND_WASI_REALTIME
  /* Allocation failure must not unwind past a held recursive mutex. */
  if (compile != NULL)
    compile->enabled = 0;
#endif
  if (csound->init_pass_threadlock)
    csoundLockMutex(csound->init_pass_threadlock);

  if (scope == NULL) {
    retVal = find_opcode_entries_locked(csound, shortName);
  } else {
    CONS_CELL *head = cs_hash_table_get(csound, csound->opcodes, shortName);
    retVal = get_entries(csound, cs_cons_length(head) + cs_cons_length(module_entries));
    int32_t i = 0;
    for (CONS_CELL *cell = module_entries; cell != NULL; cell = cell->next)
      retVal->entries[i++] = cell->value;
    for (; head != NULL; head = head->next) {
      OENTRY *entry = head->value;
      if (entry->useropinfo == NULL)
        retVal->entries[i++] = csoundCompilerOpcode(csound, entry);
    }
    retVal->count = i;
  }

  if (csound->init_pass_threadlock)
    csoundUnlockMutex(csound->init_pass_threadlock);
#ifdef CSOUND_WASI_REALTIME
  if (compile != NULL)
    compile->enabled = canRecover;
#endif

  if (shortName != opname) {
    csound->Free(csound, shortName);
  }

  return retVal;

}

inline static int32_t is_in_optional_arg(const char* arg) {
  return (strlen(arg) == 1) && (strchr("opqvjhOJVP?", *arg) != NULL);
}

inline static int32_t is_in_var_arg(const char* arg) {
  return (strlen(arg) == 1) && (strchr("mMNnWyzZ*", *arg) != NULL);
}

static int32_t check_array_arg(const char* found, const char* required) {
  const char* f = found;
  const char* r = required;

  while (*r == '[') r++;

  if (*r == '.' || *r == '?' || *r == '*') {
    return 1;
  }

  while (*f == '[') f++;

  /* Array signatures accept any rank, but the whole element type must
     match: every named type starts with ':'. */
  return strcmp(f, r) == 0;
}

static int32_t check_array_arg_in(const char* found, const char* required) {
  const char* f = found;
  const char* r = required;

  while (*r == '[') r++;

  if (*r == '.' || *r == '?' || *r == '*') {
    return 1;
  }

  while (*f == '[') f++;

  // special case: k args with i inputs
  if (strcmp(r, "k]") == 0 && strcmp(f, "i]") == 0) return 1;
  return strcmp(f, r) == 0;
}




int32_t check_in_arg(const char* found, const char* required) {
  char* t;
  int32_t i;
  if (UNLIKELY(found == NULL || required == NULL ||
               *found == '\0' || *required == '\0')) {
    return 0;
  }

  if (strcmp(found, required) == 0) {
    return 1;
  }

  // For user-defined types, compare ignoring internal ':...;' wrapper
  if ((strlen(found) > 1 || strlen(required) > 1) &&
      type_names_equal(found, required)) {
    return 1;
  }



  // k-rate scalar can be used as k-rate boolean (B)
  if (found[0] == 'k' && required[0] == 'B') {
    return 1;
  }

  if (*required == '.' || *required == '?' || *required == '*') {
    return 1;
  }

  if (*found == '[' || *required == '[') {
    if (*found != *required) {
      return 0;
    }
    return check_array_arg_in(found, required);
  }

  t = (char*)POLY_IN_TYPES[0];

  for (i = 0; t != NULL; i += 2) {
    if (strcmp(required, t) == 0) {
      return (strchr(POLY_IN_TYPES[i + 1], *found) != NULL);
    }
    t = (char*)POLY_IN_TYPES[i + 2];
  }

  if (is_in_optional_arg(required)) {
    t = (char*)OPTIONAL_IN_TYPES[0];
    for (i = 0; t != NULL; i += 2) {
      if (strcmp(required, t) == 0) {
        return (strchr(OPTIONAL_IN_TYPES[i + 1], *found) != NULL);
      }
      t = (char*)OPTIONAL_IN_TYPES[i + 2];
    }
  }

  if (!is_in_var_arg(required)) {
    return 0;
  }

  t = (char*)VAR_ARG_IN_TYPES[0];
  for (i = 0; t != NULL; i += 2) {
    if (strcmp(required, t) == 0) {
      return (strchr(VAR_ARG_IN_TYPES[i + 1], *found) != NULL);
    }
    t = (char*)VAR_ARG_IN_TYPES[i + 2];
  }
  return 0;
}

/* Single-character scalar types need no split strings. Keep the general
   matcher below for arrays and named types, which have multi-byte tokens. */
static int32_t check_scalar_in_args(const char *found, const char *required)
{
  size_t foundCount = found == NULL ? 0 : strlen(found);
  size_t requiredCount = strlen(required);
  char foundArg[2] = {0, 0};
  char requiredArg[2] = {0, 0};
  int32_t varArg = 0;

  if (foundCount >= VARGMAX)
    return -1;
  if (foundCount > requiredCount) {
    requiredArg[0] = requiredCount == 0 ? '\0' : required[requiredCount - 1];
    if (!is_in_var_arg(requiredArg))
      return 0;
  }
  if (foundCount == 0) {
    requiredArg[0] = *required;
    if (is_in_var_arg(requiredArg))
      return 1;
  }
  while (found != NULL && *found != '\0') {
    foundArg[0] = *found++;
    requiredArg[0] = *required;
    if (!check_in_arg(foundArg, requiredArg))
      return 0;
    varArg = is_in_var_arg(requiredArg);
    if (!varArg)
      required++;
  }
  if (varArg)
    return 1;
  while (*required != '\0') {
    requiredArg[0] = *required++;
    if (!is_in_optional_arg(requiredArg) && !is_in_var_arg(requiredArg))
      return 0;
  }
  return 1;
}

int32_t check_in_args(CSOUND* csound, const char* inArgsFound, const char* opInArgs) {
  if ((inArgsFound == NULL || strlen(inArgsFound) == 0) &&
      (opInArgs == NULL || strlen(opInArgs) == 0)) {
    return 1;
  }

  if (UNLIKELY(opInArgs == NULL)) {
    return 0;
  }

  /* Keep complex and malformed descriptors on the validating path. */
  if ((inArgsFound == NULL ||
       strpbrk(inArgsFound, "[]:; \t\n\r\f\v") == NULL) &&
      strpbrk(opInArgs, "[]:; \t\n\r\f\v") == NULL) {
    return check_scalar_in_args(inArgsFound, opInArgs);
  }

  {
    int32_t argsFoundCount = args_required(inArgsFound);
    int32_t args_requiredCount = args_required(opInArgs);
    char** args_required;
    char** argsFound;
    int32_t i;
    int32_t argTypeIndex = 0;
    char* varArg = NULL;
    int32_t returnVal = 1;

    if (argsFoundCount < 0 || args_requiredCount < 0) {
      return 0;
    }
    if (args_requiredCount == 0) {
      return argsFoundCount == 0;
    }
    if (argsFoundCount>=VARGMAX) {
      return -1;
    }

    args_required = split_args(csound, opInArgs);
    if (args_required == NULL) {
      return 0;
    }

    if ((argsFoundCount > args_requiredCount) &&
        !(is_in_var_arg(args_required[args_requiredCount - 1]))) {
      free_split_args(csound, args_required);
      return 0;
    }

    argsFound = split_args(csound, inArgsFound);

    if (argsFoundCount == 0) {
      if (is_in_var_arg(args_required[0])) {
        varArg = args_required[0];
      }
    } else {
      for (i = 0; i < argsFoundCount; i++) {
        char* argFound = argsFound[i];

        if (varArg != NULL) {
          if (!check_in_arg(argFound, varArg)) {
            returnVal = 0;
            break;
          }
        } else {
          char* argRequired = args_required[argTypeIndex++];
          if (!check_in_arg(argFound, argRequired)) {
            returnVal = 0;
            break;
          }
          if (is_in_var_arg(argRequired)) {
            varArg = argRequired;
          }
        }
      }
    }

    if (returnVal && varArg == NULL) {
      while (argTypeIndex < args_requiredCount) {
        char* c = args_required[argTypeIndex++];

        if (!is_in_optional_arg(c) && !is_in_var_arg(c)) {
          returnVal = 0;
          break;
        }
      }

    }

    free_split_args(csound, argsFound);
    free_split_args(csound, args_required);

    return returnVal;
  }
}

inline static int32_t is_out_var_arg(const char* arg) {
  return strlen(arg) == 1 && (strchr("mzIXNvVF*", *arg) != NULL);
}

int32_t check_out_arg(const char* found, const char* required) {
  char* t;
  int32_t i;

  if (UNLIKELY(found == NULL || required == NULL ||
               *found == '\0' || *required == '\0')) {
    return 0;
  }

  // constants not allowed in out args
  if (strcmp(found, "c") == 0) {
    return 0;
  }

  if (*required == '.' || *required == '?' || *required == '*') {
    return 1;
  }

  if (*found == '[' || *required == '[') {
    if (*found != *required) {
      return 0;
    }
    return check_array_arg(found, required);
  }

  if (strcmp(found, required) == 0) {
    return 1;
  }

  // For user-defined types, compare ignoring internal ':...;' wrapper
  if ((strlen(found) > 1 || strlen(required) > 1) &&
      type_names_equal(found, required)) {
    return 1;
  }

  // check for multichar types now
  if(strlen(found) > 1 &&
     strcmp(found, required)) {
    return 0;
  }


  t = (char*)POLY_OUT_TYPES[0];
  for (i = 0; t != NULL; i += 2) {
    if (strcmp(required, t) == 0) {
      return (strchr(POLY_OUT_TYPES[i + 1], *found) != NULL);
    }
    t = (char*)POLY_OUT_TYPES[i + 2];
  }

  if (!is_out_var_arg(required)) {
    return 0;
  }

  t = (char*)VAR_ARG_OUT_TYPES[0];
  for (i = 0; t != NULL; i += 2) {
    if (strcmp(required, t) == 0) {
      return (strchr(VAR_ARG_OUT_TYPES[i + 1], *found) != NULL);
    }
    t = (char*)VAR_ARG_OUT_TYPES[i + 2];
  }
  return 0;
}

int32_t check_out_args(CSOUND* csound, const char* outArgsFound, const char* opOutArgs)
{

  if ((outArgsFound == NULL || strlen(outArgsFound) == 0) &&
      (opOutArgs == NULL || strlen(opOutArgs) == 0)) {
    return 1;
  }

  if (UNLIKELY(opOutArgs == NULL)) {
    return 0;
  }

  {
    int32_t argsFoundCount = args_required(outArgsFound);
    int32_t argsRequiredCount = args_required(opOutArgs);
    char** argsRequired;
    char** argsFound;
    int32_t i;
    int32_t argTypeIndex = 0;
    char* varArg = NULL;
    int32_t returnVal = 1;

    if (argsFoundCount < 0 || argsRequiredCount < 0) {
      return 0;
    }
    if (argsRequiredCount == 0) {
      return argsFoundCount == 0;
    }

    argsRequired = split_args(csound, opOutArgs);
    if (argsRequired == NULL) {
      return 0;
    }

    if ((argsFoundCount > argsRequiredCount) &&
        !(is_out_var_arg(argsRequired[argsRequiredCount - 1]))) {
      free_split_args(csound, argsRequired);
      return 0;
    }

    argsFound = split_args(csound, outArgsFound);

    for (i = 0; i < argsFoundCount; i++) {
      char* argFound = argsFound[i];

      if (varArg != NULL) {
        if (!check_out_arg(argFound, varArg)) {
          returnVal = 0;
          break;
        }
      } else {
        char* argRequired = argsRequired[argTypeIndex++];
        if (!check_out_arg(argFound, argRequired)) {
          returnVal = 0;
          break;
        }
        if (is_out_var_arg(argRequired)) {
          varArg = argRequired;
        }
      }
    }

    if (returnVal && varArg == NULL) {

      if (argTypeIndex < argsRequiredCount) {
        char* argRequired = argsRequired[argTypeIndex];
        returnVal = is_out_var_arg(argRequired);
      } else {
        returnVal = 1;
      }
    }
    free_split_args(csound, argsFound);
    free_split_args(csound, argsRequired);

    return returnVal;
  }
}


OENTRY* resolve_opcode_exact(CSOUND* csound, OENTRIES* entries,
                             const char* outArgTypes,
                             const char* inArgTypes) {
  IGN(csound);
  int32_t i;

  const char* outTest = (outArgTypes == NULL || !strcmp("0", outArgTypes)) ?
                          "" : outArgTypes;
  const char* inTest = (inArgTypes == NULL || !strcmp("0", inArgTypes)) ?
                         "" : inArgTypes;
  int32_t inCount = args_required(inTest);
  if (inCount < 0 || inCount >= VARGMAX ||
      args_required(outTest) < 0) return NULL;
  for (i = 0; i < entries->count; i++) {
    OENTRY* temp = entries->entries[i];
    if (temp->intypes != NULL && !strcmp(inTest, temp->intypes) &&
        temp->outypes != NULL && !strcmp(outTest, temp->outypes)) {
      return temp;
    }
  }
  return NULL;
}

/* Given an OENTRIES list, resolve to a single OENTRY* based on the
 * found in- and out- argtypes.  Returns NULL if opcode could not be
 * resolved. If more than one entry matches, mechanism assumes there
 * are multiple opcode entries with same types and last one should
 * override previous definitions.
 */
OENTRY* resolve_opcode(CSOUND* csound, OENTRIES* entries,
                       char* outArgTypes, char* inArgTypes) {
  int32_t i, inCount = args_required(inArgTypes);
  OENTRY* exact;

  if (inCount < 0 || args_required(outArgTypes) < 0) return NULL;
  if (inCount >= VARGMAX) {
    synterr(csound, Str("Found %d inputs, maximum is %d\n"),
            inCount, VARGMAX - 1);
    return NULL;
  }
  /* A polymorphic or variadic entry must not shadow a concrete signature. */
  if ((exact = resolve_opcode_exact(csound, entries,
                                    outArgTypes, inArgTypes)) != NULL) {
    return exact;
  }

  for (i = 0; i < entries->count; i++) {
    OENTRY* temp = entries->entries[i];
    if (check_in_args(csound, inArgTypes, temp->intypes) > 0 &&
        check_out_args(csound, outArgTypes, temp->outypes)) {
      return temp;
    }
  }
  return NULL;
}

static OENTRY *resolve_inplace_rate_opcode(CSOUND *csound,
                                           OENTRIES *entries, TREE *root,
                                           char *outArgTypes,
                                           char *inArgTypes) {
  char rate;
  int32_t i;

  if (root->type != S_ADDIN && root->type != S_SUBIN &&
      root->type != S_MULIN && root->type != S_DIVIN) {
    return NULL;
  }
  /* A typed output's signature does not carry its i/k phase. */
  rate = is_irate(root->left) ? 'i' : 'k';

  for (i = 0; i < entries->count; i++) {
    OENTRY *entry = entries->entries[i];
    const char *suffix = strchr(entry->opname, '.');
    if (suffix != NULL && suffix[1] == rate && suffix[2] == '.' &&
        check_in_args(csound, inArgTypes, entry->intypes) > 0 &&
        check_out_args(csound, outArgTypes, entry->outypes)) {
      return entry;
    }
  }
  return NULL;
}

/* used when creating T_FUNCTION's */
char* resolve_opcode_get_outarg(CSOUND* csound, OENTRIES* entries,
                                char* inArgTypes) {
  int32_t i;

  for (i = 0; i < entries->count; i++) {
    OENTRY* temp = entries->entries[i];
    if (temp->intypes == NULL && temp->outypes == NULL) {
      continue;
    }
    if (check_in_args(csound, inArgTypes, temp->intypes) > 0 &&
        args_required(temp->outypes) >= 0) {
      // FIXME this is only returning the first match, we need to check
      // if there are multiple matches and if so, return NULL to signify
      // ambiguity
      return temp->outypes;
    }
  }

  return NULL;
}

/* An entry belongs to a type when its first argument is exactly that type,
   ":Name;" and not ":Name;[]": the built-in array entries take ".[]". */
static int32_t entry_indexes_type(const OENTRY* entry, const char* quoted, size_t quotedLen) {
  return entry->intypes != NULL &&
    strncmp(entry->intypes, quoted, quotedLen) == 0 &&
    entry->intypes[quotedLen] != '[';
}

/* Struct types are already named ":Name;"; every other type gets quoted. */
static char* quote_type_name(CSOUND* csound, const CS_TYPE* type) {
  const char *name = csoundModuleTypeSignature(csound, type);
  size_t len = strlen(name);
  char* quoted;
  if (name[0] == ':') return csoundStrdup(csound, name);
  quoted = csound->Malloc(csound, len + 3);
  quoted[0] = ':';
  memcpy(quoted + 1, name, len);
  quoted[len + 1] = ';';
  quoted[len + 2] = '\0';
  return quoted;
}

int32_t type_has_index_opcode(CSOUND* csound, const CS_TYPE* type, const char* opname) {
  OENTRIES* entries;
  char* quoted;
  size_t quotedLen;
  int32_t i, found = 0;

  if (type == NULL || type->varTypeName == NULL ||
      type == &CS_VAR_TYPE_ARRAY || type == &CS_VAR_TYPE_A) {
    return 0;
  }
  entries = find_opcode2(csound, (char*) opname);
  if (entries == NULL) return 0;
  quoted = quote_type_name(csound, type);
  quotedLen = strlen(quoted);
  for (i = 0; i < entries->count && !found; i++) {
    found = entry_indexes_type(entries->entries[i], quoted, quotedLen);
  }
  csound->Free(csound, quoted);
  csound->Free(csound, entries);
  return found;
}

/* The length of the type at the start of a type list: ":Name;" or one
   letter, without any "[]" that follows. */
static size_t type_slot_length(const char* slot) {
  const char* end;
  if (*slot != ':') return *slot != '\0';
  end = strchr(slot, ';');
  return end != NULL ? (size_t) (end - slot) + 1 : strlen(slot);
}

/* The external types of an index list, concatenated, owned by the caller.
   Constants and p-fields are i values; with asK every i index is taken as
   k, the way a k argument takes an i one. NULL when an index has no type. */
static char* index_arg_types(CSOUND* csound, TREE* indices, TYPE_TABLE* typeTable, int32_t asK) {
  char* types = csoundStrdup(csound, "");
  TREE* index;

  for (index = indices; index != NULL; index = index->next) {
    char* indexType = get_arg_type2(csound, index, typeTable);
    char* external;
    char* joined;
    if (indexType == NULL) {
      csound->Free(csound, types);
      return NULL;
    }
    if (indexType[1] == '\0' && strchr("icp", indexType[0]) != NULL) {
      indexType[0] = asK ? 'k' : 'i';
    }
    external = convert_internal_to_external(csound, indexType);
    joined = csound->Malloc(csound, strlen(types) + strlen(external) + 1);
    strcpy(joined, types);
    strcat(joined, external);
    if (external != indexType) csound->Free(csound, external);
    csound->Free(csound, indexType);
    csound->Free(csound, types);
    types = joined;
  }
  return types;
}

static char* join_index_args(CSOUND* csound, const char* quoted, const char* value, const char* indices) {
  char* args = csound->Malloc(csound, strlen(quoted) + (value ? strlen(value) : 0) + strlen(indices) + 1);
  strcpy(args, quoted);
  if (value != NULL) strcat(args, value);
  strcat(args, indices);
  return args;
}

/* Picks the type's own entry of opname ("##array_get", "##array_set" or
   "##array_init") for an access, the same way whatever order the entries
   were registered in. A candidate takes the type, the value (writers only)
   and the indices. It ranks first when its value slot is the value's type
   rather than k taking an i value, then when its index slots match the
   access's rate: perf prefers entries that take k indices, so the access
   follows changes, and init prefers entries that take only i indices. Two
   candidates of the best rank are ambiguous. With outTypes set, only entries
   writing those types are candidates. With sharedOut set, it receives the
   output types of the best-ranked candidates when they all agree, even if
   they tie, NULL otherwise. NULL when no single entry ranks best, reported,
   with the line of the indices, when report is set. */
static OENTRY* choose_index_entry(CSOUND* csound, const CS_TYPE* type, const char* opname,
                                  const char* value, TREE* indices, TYPE_TABLE* typeTable,
                                  const char* outTypes, int32_t perf, int32_t report,
                                  const char** sharedOut) {
  OENTRIES* entries = find_opcode2(csound, (char*) opname);
  char* quoted = quote_type_name(csound, type);
  size_t quotedLen = strlen(quoted);
  char* iIndices = index_arg_types(csound, indices, typeTable, 0);
  char* kIndices = index_arg_types(csound, indices, typeTable, 1);
  char* args = NULL;
  char* kArgs = NULL;
  OENTRY* best = NULL;
  int32_t bestRank = INT32_MAX, count = 0, sameOut = 0, i;

  if (iIndices != NULL && kIndices != NULL) {
    args = join_index_args(csound, quoted, value, iIndices);
    kArgs = join_index_args(csound, quoted, value, kIndices);
  }
  if (entries != NULL && args != NULL) {
    for (i = 0; i < entries->count; i++) {
      OENTRY* entry = entries->entries[i];
      int32_t rank = 0, takesK;
      if (!entry_indexes_type(entry, quoted, quotedLen)) continue;
      if (outTypes != NULL &&
          !check_out_args(csound, (char*) outTypes, entry->outypes)) continue;
      if (value != NULL) {
        const char* slot = entry->intypes + quotedLen;
        size_t len = type_slot_length(slot);
        if (len == strlen(value) && !strncmp(slot, value, len)) rank = 0;
        else if (!strcmp(value, "i") && len == 1 && *slot == 'k') rank = 2;
        else continue;
      }
      if (check_in_args(csound, args, entry->intypes) <= 0) continue;
      takesK = check_in_args(csound, kArgs, entry->intypes) > 0;
      rank += perf ? !takesK : takesK;
      if (rank < bestRank) {
        best = entry;
        bestRank = rank;
        count = 1;
        sameOut = 1;
      } else if (rank == bestRank) {
        count++;
        sameOut = sameOut && !strcmp(entry->outypes, best->outypes);
      }
    }
  }

  if (sharedOut != NULL) *sharedOut = count > 0 && sameOut ? best->outypes : NULL;
  /* A NULL args means an index has no type, which get_arg_type2 reported. */
  if (report && args != NULL && count != 1) {
    char* display = csoundFormatTypeList(csound, args);
    char* name = csoundFormatTypeName(csound, type->varTypeName, 0);
    int32_t line = indices != NULL ? indices->line : 0;
    if (count == 0)
      synterr(csound, Str("no %s entry of type %s takes arg types %s, line %d\n"),
              opname, name, display, line);
    else
      synterr(csound, Str("ambiguous %s entries of type %s: %d take arg types %s "
                          "with the same rank, line %d\n"),
              opname, name, count, display, line);
    csound->Free(csound, name);
    csound->Free(csound, display);
  }
  if (args != NULL) csound->Free(csound, args);
  if (kArgs != NULL) csound->Free(csound, kArgs);
  if (iIndices != NULL) csound->Free(csound, iIndices);
  if (kIndices != NULL) csound->Free(csound, kIndices);
  csound->Free(csound, quoted);
  if (entries != NULL) csound->Free(csound, entries);
  return count == 1 ? best : NULL;
}

/* A type from an entry's type list in internal form ("k", or "Name" for
   ":Name;"), owned by the caller. */
static char* entry_slot_type(CSOUND* csound, const char* slot) {
  size_t len = type_slot_length(slot);
  char* type = csound->Malloc(csound, len + 1);
  memcpy(type, slot, len);
  type[len] = '\0';
  if (*type == ':') {
    char* unquoted = remove_type_quoting(csound, type);
    csound->Free(csound, type);
    return unquoted;
  }
  return type;
}

OENTRY* resolve_index_read_entry(CSOUND* csound, const CS_TYPE* type, TREE* indices,
                                 TYPE_TABLE* typeTable, int32_t perf) {
  return choose_index_entry(csound, type, "##array_get", NULL, indices,
                            typeTable, NULL, perf, 1, NULL);
}

/* Whether any index of type[...] is k-rate; -1 when an index has no type,
   which get_arg_type2 reported. */
static int32_t index_is_krate(CSOUND* csound, TREE* indices, TYPE_TABLE* typeTable) {
  TREE* index;
  int32_t krate = 0;
  for (index = indices; index != NULL; index = index->next) {
    char* indexType = get_arg_type2(csound, index, typeTable);
    if (indexType == NULL) return -1;
    krate = krate || *indexType == 'k';
    csound->Free(csound, indexType);
  }
  return krate;
}

/* The element type of type[...]: the output type of the best-ranked
   "##array_get" entries for the init-time read with i indices, for the
   perf-time read with any k index; entries tied there give it as long as
   they agree on it. When they do not, the other rate's entries give it.
   Silent, in internal form, owned by the caller; NULL when neither rate's
   entries agree on a type. */
static char* index_read_type(CSOUND* csound, const CS_TYPE* type, TREE* indices,
                             TYPE_TABLE* typeTable, int32_t krate) {
  const char* out = NULL;
  int32_t pass;
  for (pass = 0; pass < 2 && out == NULL; pass++) {
    choose_index_entry(csound, type, "##array_get", NULL, indices, typeTable,
                       NULL, pass ? !krate : krate, 0, &out);
  }
  return out != NULL ? entry_slot_type(csound, out) : NULL;
}

/* The element type of type[...] for choosing the statement's overload. The
   element of a plugin type has no rate of its own, so with i indices it is
   typed as the init-time read gives it and the statement decides when it is
   read: an init-only consumer reads it at init time, any other one at perf
   time (see create_expression). Only that access, which knows its rate,
   reports a tie between entries; a type is asked for when overloads are
   chosen, before the rate is known. Reported here only when no access of
   type[...] can have a type. Returned in internal form, owned by the caller. */
char* resolve_index_get_type(CSOUND* csound, const CS_TYPE* type, TREE* indices, TYPE_TABLE* typeTable) {
  int32_t krate = index_is_krate(csound, indices, typeTable);
  char* elementType;
  if (krate < 0) return NULL;
  elementType = index_read_type(csound, type, indices, typeTable, krate);
  if (elementType == NULL) {
    resolve_index_read_entry(csound, type, indices, typeTable, krate);
  }
  return elementType;
}

/* The entry writing type[...] through opname: "##array_set" for "=" and
   opcode outputs, "##array_init" for init. An assignment writes its value,
   as k when any index is k-rate, so that "=" runs at init time only when
   all its arguments are i-rate, as for any other variable; init always
   writes at init time. An opcode writing into the element writes the type
   the element has when read at init time with i indices, at perf time with
   any k index. *valueType receives the value slot's type in internal form,
   owned by the caller. NULL, reported, when no single entry takes it. */
OENTRY* resolve_index_set_entry(CSOUND* csound, const CS_TYPE* type, const char* opname,
                                TREE* value, TREE* indices, TYPE_TABLE* typeTable,
                                char** valueType) {
  int32_t init = !strcmp(opname, "##array_init");
  int32_t krate = index_is_krate(csound, indices, typeTable);
  char* wanted = NULL;
  char* external;
  OENTRY* entry;

  *valueType = NULL;
  if (krate < 0) return NULL;
  if (value != NULL) {
    wanted = get_arg_type2(csound, value, typeTable);
    if (wanted == NULL) return NULL;
  } else {
    wanted = index_read_type(csound, type, indices, typeTable, krate);
  }
  if (wanted == NULL) {
    char* name = csoundFormatTypeName(csound, type->varTypeName, 0);
    synterr(csound, Str("no ##array_get entry of type %s gives the element type "
                        "an opcode writes, line %d\n"),
            name, indices != NULL ? indices->line : 0);
    csound->Free(csound, name);
    return NULL;
  }
  if (wanted[1] == '\0' && strchr("icp", wanted[0]) != NULL) {
    wanted[0] = !init && value != NULL && krate ? 'k' : 'i';
  }
  external = convert_internal_to_external(csound, wanted);
  entry = choose_index_entry(csound, type, opname, external, indices, typeTable,
                             NULL, !init && (*external == 'k' || krate), 1, NULL);
  if (entry != NULL) {
    char* quoted = quote_type_name(csound, type);
    *valueType = entry_slot_type(csound, entry->intypes + strlen(quoted));
    csound->Free(csound, quoted);
  }
  if (external != wanted) csound->Free(csound, external);
  csound->Free(csound, wanted);
  return entry;
}

/* Reports reading [] of a variable that is neither an array nor an
   a-signal and whose type has no "##array_get" entry. */
static int32_t report_missing_index_read(CSOUND* csound, TREE* root, TYPE_TABLE* typeTable) {
  CS_VARIABLE* var;
  char* name;
  if (strcmp(root->value->lexeme, "##array_get") || root->right == NULL ||
      root->right->value == NULL) return 0;
  var = find_var_from_pools(csound, root->right->value->lexeme,
                            root->right->value->lexeme, typeTable);
  if (var == NULL || var->varType == NULL || var->subType != NULL ||
      var->dimensions > 0 || var->varType == &CS_VAR_TYPE_ARRAY ||
      var->varType == &CS_VAR_TYPE_A ||
      type_has_index_opcode(csound, var->varType, "##array_get")) return 0;
  name = csoundFormatTypeName(csound, var->varType->varTypeName, 0);
  synterr(csound, Str("variable %s of type %s cannot be read with []: the type "
                      "has no ##array_get entry, line %d\n"),
          var->varName, name, root->line);
  csound->Free(csound, name);
  return 1;
}

/* verify_opcode for "##array_get", "##array_set" and "##array_init" on a
   type that provides []: the entry the expansion chose, kept in markup, or
   else the choice remade from the arguments. NULL, without error, when the
   opcode is not one of those or the variable's type does not index itself;
   NULL with *reported set when no single entry takes the arguments, which
   is reported. */
static OENTRY* resolve_index_opcode(CSOUND* csound, TREE* root, char* outArgs,
                                    char* inArgs, TYPE_TABLE* typeTable,
                                    int32_t* reported) {
  const char* name = root->value->lexeme;
  const char* opname;
  CS_VARIABLE* var;
  OENTRY* chosen = (OENTRY*) root->markup;
  char* quoted;
  int32_t ours;
  TREE* value = NULL;
  TREE* indices;
  char* valueType = NULL;
  OENTRY* entry;

  if (!strcmp(name, "##array_get")) opname = "##array_get";
  else if (!strcmp(name, "##array_set")) opname = "##array_set";
  else if (!strcmp(name, "##array_init")) opname = "##array_init";
  else return NULL;
  if (root->right == NULL || root->right->value == NULL) return NULL;
  var = find_var_from_pools(csound, root->right->value->lexeme,
                            root->right->value->lexeme, typeTable);
  if (var == NULL || !type_has_index_opcode(csound, var->varType, opname)) return NULL;

  quoted = quote_type_name(csound, var->varType);
  ours = chosen != NULL && chosen->opname != NULL &&
    !strncmp(chosen->opname, opname, strlen(opname)) &&
    entry_indexes_type(chosen, quoted, strlen(quoted)) &&
    check_in_args(csound, inArgs, chosen->intypes) > 0 &&
    check_out_args(csound, outArgs, chosen->outypes);
  csound->Free(csound, quoted);
  if (ours) return chosen;

  indices = root->right->next;
  if (strcmp(opname, "##array_get")) {
    value = indices;
    indices = value != NULL ? value->next : NULL;
  }
  if (value != NULL) {
    char* type = get_arg_type2(csound, value, typeTable);
    if (type == NULL) return NULL;
    if (type[1] == '\0' && strchr("cp", type[0]) != NULL) type[0] = 'i';
    valueType = convert_internal_to_external(csound, type);
    if (valueType != type) csound->Free(csound, type);
  }
  entry = choose_index_entry(csound, var->varType, opname, valueType, indices,
                             typeTable, value == NULL ? outArgs : NULL,
                             strcmp(opname, "##array_init") &&
                             (value == NULL ? (outArgs == NULL || strcmp(outArgs, "i"))
                                            : *valueType == 'k'),
                             1, NULL);
  if (valueType != NULL) csound->Free(csound, valueType);
  *reported = entry == NULL;
  return entry;
}

/**
 * Converts array type from INTERNAL to EXTERNAL format.
 *
 * Array Type Format Contract:
 * ---------------------------
 * INTERNAL format: Brackets before type, single closing bracket
 *   - "[k]" = 1D k-rate array
 *   - "[[a]" = 2D audio array
 *   - "[:MyType;]" = 1D UDT array
 *
 * EXTERNAL format: Type followed by bracket pairs
 *   - "k[]" = 1D k-rate array
 *   - "a[][]" = 2D audio array
 *   - ":MyType;[]" = 1D UDT array
 *
 * EXTERNAL format is used in OENTRY.intypes/outypes and is human-readable.
 * INTERNAL format is used in parse trees and after split_args() processing.
 *
 * NOTE: This function also wraps non-array UDT names with :; delimiters.
 */
char* convert_internal_to_external(CSOUND* csound, char* arg) {
  int32_t i = 0, dimensions;
  char *start;
  char *retVal, *current;
  uint64_t nameLen, len;
  char *type;

  if (arg == NULL || arg[0] == '\0' || arg[1] == '\0') {
    return arg;
  }

  // VL 15.10.24
  // synthetic args reach here with
  // : prepended and ; appended to name
  // so we need to remove them to avoid
  // accummulation
  // now remove any : or ; leftover in typename
  type = csoundParserOwn(csound, remove_type_quoting(csound, arg));

  // Check if this is already a properly formatted struct array type
  // (e.g., ":MyType;[]")
  if (arg[0] == ':' && strstr(arg, ";[") != NULL) {
    // This is already in external format, return as-is
    csound->Free(csound, type);
    return csoundStrdup(csound, arg);
  }

  // If this is already in external primitive array form like "k[]" or "a[][]",
  // do not attempt to convert it; just return a copy as-is.
  if (arg[0] != '[' && arg[0] != ':' && strchr(arg, '[') != NULL) {
    csound->Free(csound, type);
    return csoundStrdup(csound, arg);
  }

  // Safely handle internal typename[] forms in the internal "[..."
  // representation Avoid reading past the end by using explicit bounds checks
  {
    size_t tlen = strlen(type);
    if (tlen >= 2) {
      char *scan = type + 1;   // start after first char
      char *end = type + tlen; // points at NUL
      while (scan < end) {
        if ((scan + 1) < end && *scan == '[' && *(scan + 1) == ']') {
          *scan = '\0';
          break;
        }
        scan++;
      }
    }
  }

  // update arg & len
  arg = type;
  len = strlen(arg);
  start = arg;

  if (strchr(type, '[') == NULL) {
    /* User-Defined Struct - use single-escaping for type strings */
    retVal = csound->Malloc(csound, sizeof(char) * (len + 3));
    current = retVal;
    *current++ = ':';
    strncpy(current, type, len);
    current += len;
    *current++ = ';';
    *current = '\0';
    csound->Free(csound, type);
    return retVal;
  }

  dimensions = 0;
  while (*arg == '[') {
    arg++;
    dimensions++;
  }

  nameLen = len - (arg - start) - 1;

  if (nameLen > 1) {
    nameLen += 2;  // Need 2 extra chars for single-escaping (:;)
  }

  retVal = csound->Malloc(csound, sizeof(char) * (nameLen + (dimensions * 2)
                                                  + 1));
  current = retVal;

  if (nameLen > 1) {
    *current++ = ':';
    strncpy(current, arg, nameLen - 2);
    current += (nameLen - 2);
    *current++ = ';';
  } else {
    *current++ = *arg;
  }

  for (i = 0; i < dimensions * 2; i += 2) {
    *current++ = '[';
    *current++ = ']';
  }
  *current = '\0';
  csound->Free(csound, type);
  return retVal;
}

/* ASSUMES VALID ARRAY SPECIFIER! */
char* convert_external_to_internal(CSOUND* csound, char* arg) {
  int32_t i, dimensions;
  char* retVal;
  const char* firstBracket;
  size_t baseLen;

  if (arg == NULL || arg[0] == '\0' || arg[0] == '[') {
    return arg;
  }

  firstBracket = strchr(arg + 1, '[');
  if (firstBracket == NULL) {
    return arg;
  }

  dimensions = (int32_t)strlen(firstBracket) / 2;
  if (dimensions <= 0) {
    return arg;
  }
  baseLen = (size_t)(firstBracket - arg);

  retVal = csound->Malloc(csound, (size_t)dimensions + baseLen + 2);
  for (i = 0; i < dimensions; i++) {
    retVal[i] = '[';
  }
  memcpy(retVal + dimensions, arg, baseLen);
  retVal[dimensions + baseLen] = ']';
  retVal[dimensions + baseLen + 1] = '\0';
  return retVal;
}


/* Formats a single raw type string (internal array "[k]", wrapped ":MyType;",
   primitive "k[]", or plain "MyType"/"MyType[]") into a newly allocated
   external signature component. Caller owns and must free the result. */
static char *format_external_arg_type(CSOUND *csound, const char *argType) {
  const char *brackets;
  size_t baseLen;
  size_t bracketLen;
  char *formatted;

  if (argType[0] == '[') {
    char *converted = convert_internal_to_external(csound, (char *)argType);
    return (converted == argType) ? csoundStrdup(csound, converted) : converted;
  }

  if (argType[0] == ':' && strchr(argType, ';') != NULL) {
    return csoundStrdup(csound, argType);
  }

  brackets = strchr(argType, '[');
  baseLen = brackets != NULL ? (size_t)(brackets - argType) : strlen(argType);
  if (baseLen == 1) {
    return csoundStrdup(csound, argType);
  }

  bracketLen = brackets != NULL ? strlen(brackets) : 0;
  formatted = csound->Malloc(csound, baseLen + 3 + bracketLen);
  formatted[0] = ':';
  memcpy(formatted + 1, argType, baseLen);
  formatted[baseLen + 1] = ';';
  if (bracketLen > 0) {
    memcpy(formatted + baseLen + 2, brackets, bracketLen);
  }
  formatted[baseLen + 2 + bracketLen] = '\0';
  return formatted;
}

static char *format_out_decl_type(CSOUND *csound, TREE *node) {
  const char *argType;
  size_t len;
  int32_t dims = 0;
  char *formatted;
  char *p;

  if (node == NULL || node->value == NULL || node->value->lexeme == NULL) {
    synterr(csound, Str("Could not parse type for argument\n"));
    return NULL;
  }

  argType = node->value->lexeme;
  len = strlen(argType);
  if (len > 1) {
    const CS_TYPE *type = csoundResolveModuleType(csound, argType);
    if (type == NULL) {
      synterr(csound, Str("Unknown output type: %s\n"), argType);
      return NULL;
    }
    argType = csoundModuleTypeSignature(csound, type);
    len = strlen(argType);
  }
  if (node->right != NULL && node->right->value != NULL &&
      node->right->value->lexeme != NULL &&
      *node->right->value->lexeme == '[') {
    dims = tree_arg_list_count(node->right);
  }

  if (len == 1 || argType[0] == ':') {
    formatted = csound->Malloc(csound, len + (size_t)dims * 2 + 1);
    memcpy(formatted, argType, len);
    p = formatted + len;
  } else {
    formatted = csound->Malloc(csound, len + 2 + (size_t)dims * 2 + 1);
    formatted[0] = ':';
    memcpy(formatted + 1, argType, len);
    formatted[len + 1] = ';';
    p = formatted + len + 2;
  }

  while (dims-- > 0) {
    *p++ = '[';
    *p++ = ']';
  }
  *p = '\0';
  return formatted;
}

static void free_arg_type_parts(CSOUND *csound, char **parts, int32_t count) {
  int32_t i;
  for (i = 0; i < count; i++) {
    csound->Free(csound, parts[i]);
  }
  csound->Free(csound, parts);
}

/* Builds a concatenated external type signature string from an argument AST. */
static char *build_arg_type_string(CSOUND *csound, TREE *tree,
                                   TYPE_TABLE *typeTable,
                                   int32_t from_out_decl,
                                   int32_t zero_if_empty) {
  int32_t len = tree_arg_list_count(tree);
  char **parts;
  TREE *current = tree;
  int32_t index = 0;
  size_t totalLen = 0;
  char *argString;
  char *dest;
  int32_t i;

  if (len == 0) {
    return zero_if_empty ? csoundParserStrdup(csound, "0") : NULL;
  }
  if (zero_if_empty && len == 1 && tree->value != NULL &&
      tree->value->lexeme != NULL && strcmp(tree->value->lexeme, "0") == 0) {
    return csoundParserStrdup(csound, "0");
  }

  parts = csound->Calloc(csound, (size_t)len * sizeof(char *));
  while (current != NULL) {
    char *formatted;
    if (from_out_decl) {
      formatted = format_out_decl_type(csound, current);
      if (formatted == NULL) {
        free_arg_type_parts(csound, parts, index);
        return NULL;
      }
    } else {
      int32_t prevErrCnt = csound->synterrcnt;
      char *rawType = get_arg_type2(csound, current, typeTable);
      if (rawType == NULL) {
        if (csound->synterrcnt == prevErrCnt) {
          synterr(csound, Str("Could not parse type for argument\n"));
        }
        free_arg_type_parts(csound, parts, index);
        return NULL;
      }
      formatted = format_external_arg_type(csound, rawType);
      csound->Free(csound, rawType);
    }
    totalLen += strlen(formatted);
    parts[index++] = formatted;
    current = current->next;
  }

  argString = csoundParserOwn(csound,
    csound->Malloc(csound, (totalLen + 1) * sizeof(char)));
  dest = argString;
  for (i = 0; i < index; i++) {
    size_t partLen = strlen(parts[i]);
    memcpy(dest, parts[i], partLen);
    dest += partLen;
  }
  *dest = '\0';

  free_arg_type_parts(csound, parts, index);
  return argString;
}

char* get_arg_string_from_tree(CSOUND* csound, TREE* tree,
                               TYPE_TABLE* typeTable) {
  return build_arg_type_string(csound, tree, typeTable, 0, 0);
}

/**
 * Builds a concatenated input type string from the parse tree for new-style UDOs.
 * Output is in EXTERNAL format (e.g., "ik[]", "a:MyType;[]", "SS").
 */
static char* get_in_types_from_tree(CSOUND* csound, TREE* tree, TYPE_TABLE* typeTable) {
  return build_arg_type_string(csound, tree, typeTable, 0, 1);
}

/**
 * Builds a concatenated output type string from the parse tree for new-style UDOs.
 * Output is in EXTERNAL format (e.g., "k[]", ":MyType;[]", "aS").
 */
static char* get_out_types_from_tree(CSOUND* csound, TREE* tree) {
  return build_arg_type_string(csound, tree, NULL, 1, 1);
}


OENTRY* find_opcode_new(CSOUND* csound, char* opname,
                        char* outArgsFound, char* inArgsFound) {
  OENTRIES* opcodes = find_opcode2(csound, opname);
  if (opcodes == NULL || opcodes->count == 0) {
    csound->Free(csound, opcodes);
    return NULL;
  }
  char *outputs = outArgsFound != NULL && strchr(outArgsFound, ':') != NULL &&
                  strstr(outArgsFound, ":#module_") == NULL
      ? csoundModuleSignature(csound, outArgsFound, CS_SIGNATURE_COMPILER) : NULL;
  char *inputs = inArgsFound != NULL && strchr(inArgsFound, ':') != NULL &&
                 strstr(inArgsFound, ":#module_") == NULL
      ? csoundModuleSignature(csound, inArgsFound, CS_SIGNATURE_COMPILER) : NULL;
  OENTRY *retVal = resolve_opcode(csound, opcodes,
      outputs != NULL ? outputs : outArgsFound, inputs != NULL ? inputs : inArgsFound);
  csound->Free(csound, outputs);
  csound->Free(csound, inputs);
  csound->Free(csound, opcodes);
  return retVal;
}

OENTRY* find_opcode_exact(CSOUND* csound, char* opname,
                          char* outArgsFound, char* inArgsFound) {
  OENTRIES* opcodes = find_opcode2(csound, opname);
  if (opcodes == NULL || opcodes->count == 0) {
    csound->Free(csound, opcodes);
    return NULL;
  }
  char *outputs = outArgsFound != NULL && strchr(outArgsFound, ':') != NULL &&
                  strstr(outArgsFound, ":#module_") == NULL
      ? csoundModuleSignature(csound, outArgsFound, CS_SIGNATURE_COMPILER) : NULL;
  char *inputs = inArgsFound != NULL && strchr(inArgsFound, ':') != NULL &&
                 strstr(inArgsFound, ":#module_") == NULL
      ? csoundModuleSignature(csound, inArgsFound, CS_SIGNATURE_COMPILER) : NULL;
  OENTRY *retVal = resolve_opcode_exact(csound, opcodes,
      outputs != NULL ? outputs : outArgsFound, inputs != NULL ? inputs : inArgsFound);
  csound->Free(csound, outputs);
  csound->Free(csound, inputs);
  csound->Free(csound, opcodes);

  return retVal;
}


//FIXME - this needs to be updated to take into account array names
// that could clash with non-array names, i.e. kVar and kVar[]
static int32_t check_args_exist(CSOUND* csound, TREE* tree, TYPE_TABLE* typeTable) {
  CS_VARIABLE *var = 0;
  TREE* current;
  char* argType;
  char* varName;

  if (tree == NULL) {
    return 1;
  }

  current = tree;

  while (current != NULL) {

    if (is_expression_node(current) || is_boolean_expression_node(current)) {
      if (!(check_args_exist(csound, current->left, typeTable) &&
            check_args_exist(csound, current->right, typeTable))) {
        return 0;
      }
    } else {
      switch (current->type) {
      case LABEL_TOKEN:
      case T_IDENT:
        varName = current->value->lexeme;
        if(!strcmp(varName, "this_instr")) break;
        if(!strcmp(varName, "this")) break;
        if (is_label(varName, typeTable->labelList)) {
          break;
        }
        argType = get_arg_type2(csound, current, typeTable);
        if (UNLIKELY(argType==NULL)) {
          synterr(csound,
                  Str("Variable type for %s could not be determined, line %d\n"),
                  varName, current->line);
          do_baktrace(csound, current->locn);
          return 0;
        }

        //FIXME - this feels like a hack
        if (*argType == 'c' || *argType == 'r' || *argType == 'p') {
          csound->Free(csound, argType);
          break;
        }
        csound->Free(csound, argType);

        // search for the variable in all variable pools
        var = find_var_from_pools_annotated(csound, varName, typeTable);

        if (UNLIKELY(var == NULL)) {
            const char *source_module = find_unimported_var_module(csound, varName);
            if (source_module != NULL) {
              synterr(csound,
                      Str("Variable '%s' exists in module '%s' but was not imported\nline %d\n"),
                      varName, source_module, current->line);
            } else {
              synterr(csound,
                      Str("ArgCheck: variable '%s' used before defined\nline %d\n"),
                      varName, current->line);
            }
            do_baktrace(csound, current->locn);
            return 0;
        }
        break;
        case T_ARRAY:
        // Handle T_ARRAY - for complex expressions, delegate to recursive check
        if (current->left && current->left->value && current->left->value->lexeme) {
          varName = current->left->value->lexeme;
          // search for the variable in all variable pools
          var = find_var_from_pools_annotated(csound, varName, typeTable);
          if (UNLIKELY(var == NULL)) {
              /* Check if variable exists in an imported module but wasn't imported */
              const char *source_module = find_unimported_var_module(csound, varName);
              if (source_module != NULL) {
                synterr(csound,
                        Str("Variable '%s' exists in module '%s' but was not imported at line %d\n"),
                        varName, source_module, current->left->line);
              } else {
                synterr(csound,
                        Str("ArgCheck: variable '%s' used before defined at line %d\n"),
                        varName, current->left->line);
              }
              do_baktrace(csound, current->left->locn);
              return 0;
          }
        } else {
          // Complex expression (like struct member access), recursively check
          if (!(check_args_exist(csound, current->left, typeTable) &&
                check_args_exist(csound, current->right, typeTable))) {
            return 0;
          }
        }

        break;
      default:
        break;
      }

    }

    current = current->next;
  }

  return 1;
}

// returns the correct pool (local or global) and as side effect
// removes the global annotation from variable name.
// Expected syntax: var@global
CS_VAR_POOL *find_global_annotation(char *varName, TYPE_TABLE* typeTable) {
  CS_VAR_POOL* pool = typeTable->localPool;
  char *at = strchr(varName, '@');
  if (at != NULL && strcmp(at + 1, "global") == 0) {
    pool = typeTable->globalPool;
    *at = '\0';
  }
  return pool;
}

static CS_VAR_POOL *get_var_pool(CSOUND *csound, TYPE_TABLE *typeTable,
                                  const char *name) {
  CS_VAR_POOL *pools[] = {typeTable->localPool, typeTable->globalPool};
  for (int i = 0; i < 2; i++) {
    CS_VAR_POOL *pool = pools[i];
    CS_HASH_TABLE *bindings = csoundModuleBindings(csound, pool, 0);
    if (cs_hash_table_get(csound, pool->table, (char *)name) != NULL ||
        (bindings != NULL && cs_hash_table_get(csound, bindings, (char *)name) != NULL))
      return pool;
  }
  CS_MODULE *root = csoundGetModuleState(csound)->root_module;
  if (typeTable->module != NULL && csoundModuleOwner(typeTable->module) != root)
    return csoundFindSystemVariable(csound, name) != NULL ? typeTable->globalPool : NULL;
  CS_VAR_POOL *enginePool = csound->engineState.varPool;
  CS_VARIABLE *engineVar = csoundFindVariableWithName(csound, enginePool, name);
  if (engineVar != NULL && engineVar->varType == &CS_VAR_TYPE_OPCODEREF &&
      engineVar->memBlock != NULL &&
      ((const OPCODEREF *)&engineVar->memBlock->value)->readonly) {
    CS_VARIABLE *visible = csoundFindVariableWithName(csound, typeTable->globalPool,
                                                    name);
    if (visible == NULL || visible == engineVar)
      return enginePool;
  }
  return engineVar != NULL ? typeTable->globalPool : NULL;
}

static void remove_var_binding(CSOUND *csound, CS_VAR_POOL *pool, char *name) {
  if (pool != csound->engineState.varPool) {
    cs_hash_table_remove_owned(csound, pool->table, name);
    return;
  }
  void *mutex = opcode_registry_mutex(csound);
  if (mutex != NULL)
    csoundLockMutex(mutex);
  cs_hash_table_remove_owned(csound, pool->table, name);
  opcode_def_namespace_changed(csound, name);
  if (mutex != NULL)
    csoundUnlockMutex(mutex);
}

// on new-type UDOS type-annotations can
// be used for optional types
// this checks and converts it to i or k type names
static char *check_optional_type(CSOUND *csound, char *name) {
    if(is_in_optional_arg(name)) {
      char *t = (char*)OPTIONAL_IN_TYPES[0];
      char *o, str[2] =  {0};
      for (int i = 0; t != NULL; i += 2) {
        o = (char*)OPTIONAL_IN_TYPES[i + 1];
        if (strcmp(t, name) == 0) {
          str[0] = *o;
          return csoundStrdup(csound, str);
        }
        t = (char*)OPTIONAL_IN_TYPES[i + 2];
      }
    }
    return csoundStrdup(csound, name);
}

const CS_TYPE *resolve_type_annotation(CSOUND *csound,
                                        const char *annotation,
                                        ARRAY_VAR_INIT *varInit,
                                        const void **typeArg) {
  const CS_TYPE *type;
  const char *firstBracket = strchr(annotation, '[');

  *typeArg = NULL;
  if (firstBracket == NULL) {
    type = csoundResolveModuleType(csound, annotation);
    if (type == NULL)
      csound->ErrorMsg(csound, Str("Unknown type annotation: %s\n"), annotation);
    return type;
  }

  int32_t dimensions = 0;
  const char *p = firstBracket;
  while (p[0] == '[' && p[1] == ']') {
    dimensions++;
    p += 2;
  }

  size_t baseLen = (size_t) (firstBracket - annotation);
  char *baseType = csound->Malloc(csound, baseLen + 1);
  memcpy(baseType, annotation, baseLen);
  baseType[baseLen] = '\0';

  const CS_TYPE *elementType =
    csoundResolveModuleType(csound, baseType);
  csound->Free(csound, baseType);
  if (elementType == NULL || dimensions == 0 || *p != '\0') {
    csound->ErrorMsg(csound, Str("Invalid array type annotation: %s\n"),
                     annotation);
    return NULL;
  }

  varInit->dimensions = dimensions;
  varInit->type = elementType;
  *typeArg = varInit;
  return csoundResolveModuleType(csound, "[");
}

/* This function creates a new variable for a rhs argument
   if the variable is not found in any of the pools
   If the variable is found, a consistency check is made
   to make sure the argument type matches the existing variable
*/
void add_arg(CSOUND* csound, char* varName, char* annotation,
             TYPE_TABLE* typeTable, TREE* tree) {

  const CS_TYPE* type = NULL;
  CS_VARIABLE* var;
  char *t = csoundStrdup(csound, varName);
  char *lvarName = csoundStrdup(csound, varName); // local copy
  CS_VAR_POOL* pool = typeTable->localPool;
  char argLetter[2] = {0};
  ARRAY_VAR_INIT varInit;
  const void* typeArg = NULL;
  // remove any global annotation
  find_global_annotation(t, typeTable);
  if (annotation != NULL && is_pfield_name(t)) {
    synterr(csound, Str("Variable name '%s' is reserved for p-fields\n"), t);
    if (tree != NULL) do_baktrace(csound, tree->locn);
    csound->Free(csound, t);
    csound->Free(csound, lvarName);
    csound->LongJmp(csound, 1);
    return;
  }
  // search on  all pools
  var = find_var_from_pools(csound, t, t, typeTable);
  csound->Free(csound, t);
  // VL: since arrays are now also created here now, we
  // need to apply similar checks to add_array_arg()
  if (var == NULL ||
      (var && var->varType == &CS_VAR_TYPE_OPCODEREF)) {
    if (annotation != NULL) {
      // check for global annotation in explicit-type rhs vars
      pool = find_global_annotation(lvarName, typeTable);

      if(pool == csound->engineState.varPool
         || pool == typeTable->globalPool) {
        // remove var from pool
        if(var)
          remove_var_binding(csound, get_var_pool(csound, typeTable,
                                                  var->varName), var->varName);
      }
      // check to see if annotation is optional type
      char *nm = check_optional_type(csound, annotation);
      type = resolve_type_annotation(csound, nm, &varInit, &typeArg);
      csound->Free(csound, nm);
      if (type == NULL) {
        csound->Free(csound, lvarName);
        return;
      }
    } else {
      // check for @global in implicit-type rhs vars
      // and if found, strip it and print warning
      if(find_global_annotation(lvarName, typeTable) == typeTable->globalPool)
        csound->Warning(csound, Str("%s: @global annotation ignored\n"), lvarName);

      t = lvarName;

      int32_t isSynthetic = 0;
      if (*t == '#') {
        isSynthetic = 1;
        t++;
      }
      if (*t == 'g') pool = typeTable->globalPool;
      if (*t == 'g') t++;

      if (*t == '[') {
        int32_t dimensions = 1;
        const CS_TYPE* varType;
        char* b = t + 1;

        while(*b == '[') {
          b++;
          dimensions++;
        }
        argLetter[0] = *b;

        varType = csoundResolveModuleType(csound, argLetter);

        varInit.dimensions = dimensions;
        varInit.type =  varType;
        typeArg = &varInit;
      } else if (isSynthetic) {
        char *syntheticType = csoundStrdup(csound, t);
        char *end = syntheticType + strlen(syntheticType);
        while (end > syntheticType && isdigit((unsigned char) end[-1])) {
          *--end = '\0';
        }
        if (strlen(syntheticType) > 1) {
          type = csoundResolveModuleType(csound, syntheticType);
        }
        csound->Free(csound, syntheticType);
      }

      if (type == NULL) {
        argLetter[0] = *t;
        type = csoundResolveModuleType(csound, argLetter);
      }
    }
    var = csoundCreateVariable(csound, csound->typePool,
				 type, lvarName, typeArg);
    csoundAddVariable(csound, pool, var);
  } else {
    // for explicit non-array types, we'll allow variable redeclaration
    if (annotation != NULL) {
      pool = find_global_annotation(lvarName, typeTable);
      CS_VAR_POOL *var_pool = get_var_pool(csound, typeTable, lvarName);
      // check for optional type
      t = check_optional_type(csound, annotation);
      type = resolve_type_annotation(csound, t, &varInit, &typeArg);
      if (type == NULL) {
        csound->Free(csound, t);
        csound->Free(csound, lvarName);
        return;
      }
      if(type && type != var->varType){
	char *previousType = csoundFormatTypeName(csound,
          var->subType ? var->subType->varTypeName : var->varType->varTypeName,
          var->dimensions);
	char *newType = csoundFormatTypeName(csound, type->varTypeName, 0);
	 // remove variable if it belongs to the same pool (local/global)
	if(pool == var_pool ||
	   (var_pool == csound->engineState.varPool
	    && pool == typeTable->globalPool)) {
	  if(tree)
	   csound->Warning(csound, Str("Replacing previous definition %s:%s by %s:%s, line %d\n"),
                              var->varName, previousType,
			  lvarName, newType, tree->line);
	  remove_var_binding(csound, var_pool, var->varName);
	}
	else if(pool == typeTable->globalPool)
	  if(tree) // synterr should not happen tree is NULL, as arg is synthetic
	  synterr(csound, Str("global variable %s:%s cannot shadow local variable %s:%s, line %d\n"),
		  lvarName, newType, var->varName, previousType, tree->line);
	csound->Free(csound, previousType);
	csound->Free(csound, newType);
      } else {
	// do nothing if it's the same type & pool
	if(pool == var_pool) goto end;
	// if it's a global var was requested, print warning, do nothing
        if(pool == typeTable->globalPool) {
	  if(tree)
	    csound->Warning(csound, Str("@global annotation ignored for variable %s, line %d\n"),
			    lvarName, tree->line);
	  goto end;
	}
      }
      // create a new variable (local vars shadow globals)
      var = csoundCreateVariable(csound, csound->typePool,
				   type, lvarName, typeArg);
      csoundAddVariable(csound, pool, var);
      csound->Free(csound, t);
    } else {
      // apply shadowing rule for implicit vars
      // for backwards compatibility
      var = find_parser_global(csound, typeTable, varName);
      // we are only concerned with opcoderef and instr vars
      // added by the compiler as global read-only, internally
      if(var && (var->varType == &CS_VAR_TYPE_OPCODEREF ||
		 var->varType == &CS_VAR_TYPE_INSTR)) {
        if(csoundFindVariableWithName(csound, typeTable->localPool, varName)
	      == NULL){
	   argLetter[0] = *varName;
           if(argLetter[0] == 'g') argLetter[0] = varName[1];
           type =
	   csoundResolveModuleType(csound, argLetter);
           var = csoundCreateVariable(csound, csound->typePool,
   	              type, varName, typeArg);
           csoundAddVariable(csound, typeTable->localPool, var);
        }
      }
    }
  }
 end:
  csound->Free(csound, lvarName);
}

/* This function creates a new array variable for a rhs argument
   if the variable is not found in any of the pools
   If the variable is found, a consistency check is made
   to make sure the argument type matches the existing array subtype
*/
void add_array_arg(CSOUND* csound, char* varName, char* annotation,
                   int32_t dimensions, TYPE_TABLE* typeTable) {

  CS_VARIABLE* var;
  char *t = csoundStrdup(csound, varName);
  char *lvarName = csoundStrdup(csound, varName); // local copy
  CS_VAR_POOL* pool = typeTable->localPool;
  char argLetter[2];
  ARRAY_VAR_INIT varInit;
  const void* typeArg = NULL;
  const CS_TYPE* varType;
  // remove any global annotation
  find_global_annotation(t, typeTable);
  if (is_pfield_name(t)) {
    synterr(csound, Str("Variable name '%s' is reserved for p-fields\n"), t);
    csound->Free(csound, t);
    csound->Free(csound, lvarName);
    csound->LongJmp(csound, 1);
    return;
  }
  // search on  all pools
  var = find_var_from_pools(csound, t, t, typeTable);
  csound->Free(csound, t);
  if (var == NULL ||
      // treat the case of global opcode ref vars
      (var && var->varType == &CS_VAR_TYPE_OPCODEREF)) {
    if (annotation != NULL) {
      // check for global annotation
      pool = find_global_annotation(lvarName, typeTable);
      if(pool == csound->engineState.varPool
         || pool == typeTable->globalPool) {
        // remove var from pool
        if(var)
          remove_var_binding(csound, get_var_pool(csound, typeTable,
                                                  var->varName), var->varName);
      }
      varType = csoundResolveModuleType(csound, annotation);
    } else {
      t = lvarName;
      argLetter[1] = 0;

      if (*t == '#') t++;
      if (*t == 'g') {
           pool = typeTable->globalPool;
       // remove var from pool
       if(var)
         remove_var_binding(csound, get_var_pool(csound, typeTable,
                                                 var->varName), var->varName);
      }
      if (*t == 'g') t++;

      argLetter[0] = *t;

      varType =
        csoundResolveModuleType(csound, argLetter);
    }


    varInit.dimensions = dimensions;
    varInit.type = varType;
    typeArg = &varInit;
    var = csoundCreateVariable(csound, csound->typePool,
				 &CS_VAR_TYPE_ARRAY,
				 lvarName, typeArg);
    csoundAddVariable(csound, pool, var);
  } else {
    //TODO - implement reference count increment
     if (annotation != NULL) {
       // check if a variable is declared with same name
       // and different type array subtype
       varType = csoundResolveModuleType(csound, annotation);
       if(varType != var->subType) {
         char *newType = csoundFormatTypeName(csound, annotation, dimensions);
         char *previousType = csoundFormatTypeName(csound,
           var->subType ? var->subType->varTypeName : var->varType->varTypeName,
           var->dimensions);
         synterr(csound, Str("%s:%s -- type mismatch for existing "
                          "array variable %s:%s\n"),
                 varName, newType, varName, previousType);
         csound->Free(csound, newType);
         csound->Free(csound, previousType);
       }
    }
  }
  csound->Free(csound, lvarName);
}

/* return 1 on succcess, 0 on failure */
static int32_t add_args(CSOUND* csound, TREE* tree, TYPE_TABLE* typeTable)
{
  TREE* current;
  char* varName;
  CS_VARIABLE *arrvar;

  if (tree == NULL) {
    return 1;
  }

  current = tree;
  while (current != NULL) {

    switch (current->type) {
    case T_ARRAY_IDENT:

      varName = current->value->lexeme;
      add_array_arg(csound, varName, current->value->optype,
                    tree_arg_list_count(current->right), typeTable);

      break;

    case LABEL_TOKEN:
    case T_IDENT:
    case T_TYPED_IDENT:
      varName = current->value->lexeme;

      /* TODO - This needs to check if someone put in
          sr:k or ksmps:i or something like that */
      if (is_reserved(varName)) {
        // skip reserved vars, these are handled elsewhere
        break;
      }
      add_arg(csound, varName, current->value->optype, typeTable, current);

      break;

    case T_ARRAY:

      if (array_target_missing_lexeme(current)) {
        char *arrayElementType = get_arg_type2(csound, current, typeTable);
        if (arrayElementType == NULL) {
          csound->LongJmp(csound, 1);
        }
        csound->Free(csound, arrayElementType);
        break;
      }

      varName = current->left->value->lexeme;
      // check if the array variable exists, it needs to be declared
      arrvar = find_var_from_pools(csound, varName, varName, typeTable);
      if(arrvar == NULL) {
        synterr(csound,Str("cannot find array variable %s, line %d\n"),
                varName, current->line);
        csound->LongJmp(csound, 1);
      }
      // & needs to be an array or asigs
      if(arrvar->varType != &CS_VAR_TYPE_ARRAY &&
         arrvar->varType != &CS_VAR_TYPE_A &&
         !type_has_index_opcode(csound, arrvar->varType, "##array_set") &&
         !type_has_index_opcode(csound, arrvar->varType, "##array_init")) {
        synterr(csound, Str("variable %s is not an array, line %d\n"), varName, current->line);
        csound->LongJmp(csound, 1);
      }
      add_arg(csound, varName, current->left->value->optype,
              typeTable, current);
      break;

    default:
      break;
    }

    current = current->next;
  }

  return 1;
}

static TREE* get_initial_unary_operator(TREE* tree) {
  if (tree == NULL) return NULL;

  TREE* current = tree;
  while (current->left != NULL) {
    current = current->left;
  }
  if (current->type == S_UMINUS || current->type == S_UPLUS) {
    return current;
  }
  return NULL;
}

static TREE* get_left_parent(TREE* root, TREE* node) {
  TREE* current = root;
  while (current != NULL) {
    if (current->left == node) {
      return current;
    }
    current = current->left;
  }
  return NULL;
}

static TREE* convert_unary_op_to_binary(CSOUND* csound, TREE* new_left, TREE* unary_op) {
  TREE* retVal = NULL;
  new_left->type = T_IDENT;

  if (unary_op->type == S_UMINUS) {
    retVal = make_node(csound, unary_op->line, unary_op->locn, '-', new_left, unary_op->right);
  } else if (unary_op->type == S_UPLUS) {
    retVal = make_node(csound, unary_op->line, unary_op->locn, '+', new_left, unary_op->right);
    //unary_op->markup = NULL;
  }

  return retVal;
}

char LEGACY_OPCODE_COMMA;
char LEGACY_QUALIFIED_OPCODE;

static int32_t is_simple_member(const TREE *member)
{
  return member != NULL && member->type == STRUCT_EXPR &&
         member->left->type == T_IDENT && member->right->type == T_MEMBER_IDENT;
}

static void restore_signed_member_expression(TREE *member, TREE *unary)
{
  member->next = NULL;
  unary->type = (unary->type == S_UMINUS) ? '-' : '+';
  unary->left = member;
}

static int32_t resolve_legacy_qualified_call(CSOUND *csound, TREE *call,
                                             TYPE_TABLE *typeTable)
{
  TREE *member = call->right;
  TREE *args = member->next;
  TREE *unary = get_initial_unary_operator(args);
  int32_t simple = is_simple_member(member);
  const char *alias = simple ? member->left->value->lexeme : NULL;
  const char *name = simple ? member->right->value->lexeme : NULL;
  call->markup = NULL;

  if (unary != NULL && call->left != NULL && call->left->type == T_IDENT &&
      call->left->next == NULL) {
    CS_MODULE *module = simple ? csoundFindModuleByAlias(csound, alias) : NULL;
    CS_VARIABLE *var = simple ? find_var_from_pools(csound, alias, alias, typeTable)
                              : NULL;
    /* Keep an unknown qualified call intact for the opcode diagnostic.
       A known module variable, like a struct member, can start an expression. */
    if (module == NULL || (var != NULL && var->varType != &CS_VAR_TYPE_OPCODEREF) ||
        (csoundFindModuleOpcodes(csound, module, name) == NULL &&
         csoundFindModuleVariable(csound, module, name) != NULL)) {
      /* The sign separates the struct read from the rest of the expression. */
      restore_signed_member_expression(member, unary);
      call->right = args;
      return 1;
    }
  }

  if (!simple) {
    synterr(csound, Str("Expected a qualified opcode name, line %d\n"), call->line);
    return 0;
  }
  size_t len = strlen(alias) + strlen(name) + 2;
  char *qualified = csound->Malloc(csound, len);
  snprintf(qualified, len, "%s.%s", alias, name);
  call->value = make_token(csound, qualified, NULL);
  csound->Free(csound, qualified);
  call->right = args;
  member->next = NULL;
  csoundDeleteTree(csound, member);
  return 1;
}

TREE* make_legacy_no_output_call(CSOUND *csound, TREE *opcode, TREE *suffix)
{
  int32_t qualified = is_simple_member(opcode);
  if (opcode->type != T_IDENT && !qualified) {
    synterr(csound, Str("Expected an opcode name before the comma, line %d\n"),
            opcode->line);
    goto invalid;
  }
  for (TREE *arg = opcode->next; arg != NULL; arg = arg->next) {
    if (arg->type != T_IDENT && arg->type != STRUCT_EXPR &&
        arg->type != T_ARRAY) {
      synterr(csound, Str("Expected an input argument after the comma, line %d\n"),
              arg->line);
      goto invalid;
    }
  }
  if (qualified) {
    opcode->next = tree_append(opcode->next, suffix);
    TREE *call = make_node(csound, opcode->line, opcode->locn, T_OPCALL,
                           NULL, opcode);
    call->markup = &LEGACY_QUALIFIED_OPCODE;
    return call;
  }
  opcode->type = T_OPCALL;
  opcode->right = tree_append(opcode->next, suffix);
  opcode->next = NULL;
  return opcode;

invalid:
  csoundDeleteTree(csound, opcode);
  csoundDeleteTree(csound, suffix);
  return NULL;
}

static int32_t can_use_legacy_output_call(CSOUND *csound, const TREE *outputs,
                                          const TREE *opcode)
{
  /* The grammar marks only bare identifiers followed by a separator. */
  if (csound->init_pass_threadlock)
    csoundLockMutex(csound->init_pass_threadlock);
  int32_t known = find_opcode(csound, opcode->value->lexeme) != NULL;
  if (csound->init_pass_threadlock)
    csoundUnlockMutex(csound->init_pass_threadlock);
  if (!known)
    return 0;

  /* Multiple outputs cannot represent a Csound 7 no-output call. */
  if (outputs->next != NULL || outputs->value == NULL)
    return 1;

  /* If the first name accepts zero outputs, leave it to normal resolution.
     Checking output signatures here avoids verifying either call twice. */
  OENTRIES *entries = find_opcode2(csound, outputs->value->lexeme);
  if (entries == NULL)
    return 1;
  int32_t can_call_without_outputs = 0;
  for (int32_t i = 0; i < entries->count; i++) {
    if (check_out_args(csound, NULL, entries->entries[i]->outypes)) {
      can_call_without_outputs = 1;
      break;
    }
  }
  csound->Free(csound, entries);
  return !can_call_without_outputs;
}

/* Analyze and restructures the statement node into an opcode call structure.
 * This function will reform the tree such that the top node will contain the
 * name of an opcode, the ->left will hold out-args, and ->right will hold
 * in-args.
 * This function does not try to expand any statements or do any semantic
 * verification, but reshapes trees so that they can all go through the
 * verify_opcode function. This is due to the ambiguous nature of Csound opcode
 * call syntax.
 * To note, this function requires that the typeTable be passed in. This is
 * because variables can (now) have names that shadow opcode names. Lookup needs * to give priority to an identifier being a variable over being an opcode.
 * This maintains future proofing so that if an opcode is later introduced
 * with the same name as a variable in an older project, the older project
 * will continue to work.
 *
 * For further reference, please see the rule for statement and opcall in
 * Engine/csound_orc.y.
 */
TREE* convert_statement_to_opcall(CSOUND* csound, TREE* root,
                                  TYPE_TABLE* typeTable) {
  int32_t leftCount, rightCount;

  if (root->type == T_ASSIGNMENT) {
    /* Rewrite tree if line is "a1, a2 = func(arg, arg1)"
       to "a1, a2 func arg, arg1" */
    TREE *right = root->right;
    if (right->type == T_FUNCTION &&
        right->left == NULL &&
        right->next == NULL) {
      TREE *arg = right->right;

      while (arg != NULL) {
        handle_negative_number(csound, arg);
        arg = arg->next;
      }

      right->next = root->next;
      right->left = root->left;
      right->type = T_OPCALL;
      root = right;
    }

    return root;
  }

  // If a function call made it here, such as:
  //  print(1,2,3)
  // then it should just be updated to T_OPCALL and returned
  if(root->type == T_FUNCTION) {
    root->type = T_OPCALL;
    return root;
  }

  if (root->type == GOTO_TOKEN ||
      root->type == KGOTO_TOKEN ||
      root->type == IGOTO_TOKEN) {
    // i.e. a = func(a + b)
    return root;
  }

  if (root->type == S_ADDIN ||
      root->type == S_SUBIN ||
      root->type == S_MULIN ||
      root->type == S_DIVIN) return root;

  if (root->type != T_OPCALL) {
    csound->Message(csound,
                    "DEBUG convert_statement_to_opcall: type=%d line=%d value=%s left=%p right=%p\n",
                    root->type, root->line,
                    root->value && root->value->lexeme ? root->value->lexeme : "(null)",
                    (void*)root->left, (void*)root->right);
    synterr(csound,
            Str("Internal Error: convert_statement_to_opcall "
                "received a non T_OPCALL TREE\n"));
    return NULL;
  }

  /* A single dotted name at the start of an opcode statement can be
     the name of a no-output UDO or a struct member used as an output. */
  TREE *first = root->left;
  if (root->value == NULL && is_simple_member(first) && first->next == NULL) {
    const char *alias = first->left->value->lexeme;
    CS_MODULE *module = csoundFindModuleByAlias(csound, alias);
    if (module != NULL &&
        find_var_from_pools(csound, alias, alias, typeTable) == NULL &&
        csoundFindModuleOpcodes(csound, module, first->right->value->lexeme) != NULL) {
      TREE *args = root->right;
      if (root->markup == &LEGACY_QUALIFIED_OPCODE) {
        TREE *unary = get_initial_unary_operator(args->next);
        if (unary != NULL) {
          TREE *expression = args->next;
          restore_signed_member_expression(args, unary);
          args = expression;
        }
      }
      first->next = args;
      root->left = NULL;
      root->right = first;
      root->markup = &LEGACY_QUALIFIED_OPCODE;
    }
  }

  if (root->markup == &LEGACY_QUALIFIED_OPCODE &&
      !resolve_legacy_qualified_call(csound, root, typeTable))
    return NULL;

  if (root->value != NULL) {
    /* Already processed T_OPCALL, return as-is */
    return root;
  }

  if (root->left == NULL) {
    synterr(csound,
            Str("Internal Error: convert_statement_to_opcall "
                "received an empty OPCALL\n"));
    return NULL;
  }

  if (root->left->type == T_OPCALL && root->right == NULL) {

    TREE* top = root->left;
    TREE* unary_op = get_initial_unary_operator(top->right);

    if (top->left->next == NULL && unary_op != NULL) {
      TREE* newTop;

      /* i.e. ksubst init -1 */
      /* TODO - this should check if it's a var first */
      CS_VARIABLE *var = find_var_from_pools(csound, top->value->lexeme,
                                          top->value->lexeme, typeTable);

      /* but if it's an opcoderef, then it can't be in an expression */
      if(var && var->varType == &CS_VAR_TYPE_OPCODEREF)
        var = NULL;

      if (find_opcode(csound, top->value->lexeme) != NULL && var == NULL
          ) {
        top->next = root->next;
        root->next = NULL;
        return top;
      }

      /* i.e. outs a1 + a2 + a3, a4, + a5 + a6 */
      newTop = top->left;
      newTop->next = root->next;
      newTop->type = T_OPCALL;

      if (top->right == unary_op) {
        newTop->right = convert_unary_op_to_binary(csound, top, unary_op);
        newTop->right->next = unary_op->next;
        unary_op->next = NULL;
      } else {
        TREE* unary_op_parent = get_left_parent(top->right, unary_op);
        newTop->right = top->right;
        unary_op_parent->left = convert_unary_op_to_binary(csound, top,
                                                           unary_op);
      }
      top->right = top->left = top->next = NULL;
      return newTop;
    }

    /* i.e. asig oscil 0.25, 440 */
    top->next = root->next;
    return top;

  } else if(root->right == NULL) {
    /* this branch catches this part of opcall rule:
       out_arg_list '(' ')' NEWLINE */

    if (tree_arg_list_count(root->left) != 1) {
      synterr(csound,
              Str("Internal Error: convert_statement_to_opcall "
                  "received invalid OPCALL\n"));
    }
    root->left->next = root->next;
    root->left->type = T_OPCALL;
    return root->left;
  }

  if (root->right == NULL) {
    synterr(csound,
            Str("Internal Error: convert_statement_to_opcall "
                "received invalid OPCALL\n"));
    return NULL;
  }

  /* Now need to disambiguate the rule : out_arg_list expr_list NEWLINE */
  leftCount = tree_arg_list_count(root->left);
  rightCount = tree_arg_list_count(root->right);

  if (root->markup == &LEGACY_OPCODE_COMMA &&
      can_use_legacy_output_call(csound, root->left, root->right)) {
    TREE *opcode = root->right;
    opcode->type = T_OPCALL;
    opcode->left = root->left;
    opcode->right = opcode->next;
    opcode->next = root->next;
    root->next = NULL;
    return opcode;
  }

  if (leftCount > 1 && rightCount > 1) {
    synterr(csound,
            Str("Internal Error: convert_statement_to_opcall "
                "received invalid OPCALL\n"));
    return NULL;
  }

  if (leftCount == 1 && rightCount == 1) {
    TREE* newTop;
    if(root->right->type == T_IDENT &&
       find_var_from_pools(csound, root->right->value->lexeme,
                           root->right->value->lexeme, typeTable) == NULL &&
       find_opcode(csound, root->right->value->lexeme) != NULL) {
      newTop = root->right;
      newTop->type = T_OPCALL;
      newTop->left = root->left;
      newTop->next = root->next;
      root->next = NULL;
    } else {
      newTop = root->left;
      newTop->type = T_OPCALL;
      newTop->right = root->right;
      newTop->next = root->next;
      root->next = NULL;
    }
    return newTop;
  } else if (leftCount == 1) {
    TREE* newTop = root->left;
    newTop->type = T_OPCALL;
    newTop->next = root->next;
    newTop->right = root->right;
    return newTop;
  } else {
    TREE* newTop = root->right;
    newTop->type = T_OPCALL;
    newTop->next = root->next;
    newTop->left = root->left;
    return newTop;
  }

  return NULL;
}

char *strip_extension(CSOUND *csound, const char *s) {
  char *s1 = csoundStrdup(csound, s);
  char *dot = strchr(s1, '.');
  if(dot != NULL)
      *dot = '\0';
  return s1;
}

static int32_t has_instrument_declaration(const TYPE_TABLE *types, const char *name)
{
  for (const TREE *node = types->firstInstrument; node != NULL; node = node->next) {
    if (node->type != INSTR_TOKEN)
      continue;
    for (const TREE *id = node->left; id != NULL; id = id->next) {
      const TREE *target = id->left != NULL ? id->left : id;
      if ((target->type == T_IDENT || target->type == T_PLUS_IDENT) &&
          target->value->lexeme != NULL && strcmp(target->value->lexeme, name) == 0)
        return 1;
    }
  }
  return 0;
}

/* Bind literal names at the call site while keeping the string overload's
   behavior, including fractional tags and any string p-fields. */
static void bind_local_instrument_literal(CSOUND *csound, const OENTRY *opcode,
                                          TREE *arg, TYPE_TABLE *types)
{
  CS_MODULE *module = csoundModuleOwner(types->module);
  if (module == NULL || module == csoundGetModuleState(csound)->root_module ||
      arg == NULL)
    return;

  SUBR init = opcode->init;
  SUBR perf = opcode->perf;
  if (init == event_opcode_i_S || perf == event_opcode_S ||
      perf == kschedule) {
    arg = arg->next;
  } else if (init == triginset_S) {
    arg = arg->next->next->next;
  } else if (init != schedule && perf != schedule &&
             init != schedule_SN && perf != schedule_SN &&
             init != instance_opcode_S && perf != instance_opcode_S &&
             init != turnoff2S && perf != turnoff2S && perf != turnoff3S) {
    return;
  }
  if (arg == NULL || arg->type != STRING_TOKEN)
    return;

  const char *literal = arg->value->lexeme + 1;
  int negative = *literal == '-';
  const char *name = literal + negative;
  size_t length = strcspn(name, ".\"");
  if (length == 0 || name[length] == '\0')
    return;
  char *base = csound->Malloc(csound, length + 1);
  memcpy(base, name, length);
  base[length] = '\0';
  CS_VARIABLE *local = cs_hash_table_get(csound, types->globalPool->table, base);
  if (local != NULL && local->varType == &CS_VAR_TYPE_INSTR &&
      has_instrument_declaration(types, base)) {
    char *registered = csoundModuleInstrumentName(csound, module, base);
    size_t quoted_size = strlen(registered) + strlen(name + length) + negative + 2;
    char *quoted = csoundParserOwn(csound, csound->Malloc(csound, quoted_size));
    snprintf(quoted, quoted_size, "\"%s%s%s", negative ? "-" : "",
             registered, name + length);
    csound->Free(csound, arg->value->lexeme);
    arg->value->lexeme = quoted;
    csound->Free(csound, registered);
  }
  csound->Free(csound, base);
}

/*
 * Verifies:
 *    -number of args correct
 *    -types of arg correct
 *    -expressions are valid and types correct
 */
int32_t verify_opcode(CSOUND* csound, TREE* root, TYPE_TABLE* typeTable) {

  TREE* left = root->left;
  TREE* right = root->right;
  char* leftArgString;
  char* rightArgString;
  char* opcodeName;

  if (root->value == NULL) return 0;

  if (!check_args_exist(csound, root->right, typeTable)) {
    return 0;
  }

  add_args(csound, root->left, typeTable);

  opcodeName = root->value->lexeme;
  /* i reads its argument at init, written i(x) or as an opcode; a signed
     number is a number, as convert_statement_to_opcall makes it for i(-1) */
  if (!strcmp(opcodeName, "i"))
    handle_negative_number(csound, right);
  leftArgString = get_arg_string_from_tree(csound, left, typeTable);
  rightArgString = get_arg_string_from_tree(csound, right, typeTable);
  if ((left != NULL && leftArgString == NULL) ||
      (right != NULL && rightArgString == NULL)) {
    csound->Free(csound, leftArgString);
    csound->Free(csound, rightArgString);
    return 0;
  }
  if (!strcmp(opcodeName, "i"))
    check_i_argument(csound, root, typeTable);

  OENTRIES* entries = find_opcode2(csound, opcodeName);
  if (UNLIKELY(entries == NULL || entries->count == 0)) {
    /* Check if opcode exists in an imported module but wasn't imported */
    const char *source_module = find_unimported_var_module(csound, opcodeName);
    if (source_module != NULL) {
      synterr(csound, Str("Opcode '%s' exists in module '%s' but was not imported, line %d\n"),
              root->value->lexeme, source_module, root->line);
    } else {
      synterr(csound, Str("unable to find opcode with name: %s, line %d,"
                         " columns %d-%d\n"),
              root->value->lexeme, root->line,
              root->value->first_column, root->value->last_column);
    }
    if (entries != NULL) {
      csound->Free(csound, entries);
    }
    return 0;
  }

  OENTRY* oentry = resolve_inplace_rate_opcode(csound, entries, root,
                                               leftArgString,
                                               rightArgString);
  int32_t indexReported = 0;
  if (oentry == NULL) {
    oentry = resolve_index_opcode(csound, root, leftArgString,
                                  rightArgString, typeTable, &indexReported);
  }
  if (UNLIKELY(indexReported)) {
    csound->Free(csound, leftArgString);
    csound->Free(csound, rightArgString);
    csound->Free(csound, entries);
    return 0;
  }
  if (oentry == NULL && (root->value->optype == NULL ||
                         leftArgString == NULL)) {
    if(root->value->optype) {
      // in the special case of 'k' for 'i'
      // we enforce the annotation
      if(!strcmp(root->value->optype, "k"))
	*rightArgString = 'k';
      else // otherwise ignore it
	csound->Warning(csound, Str("ignoring annotation %s \n"
			"\t for opcode %s with no outputs, line %d\n"),
			root->value->optype, opcodeName,
			root->line);
    }
    oentry = resolve_opcode(csound, entries,
                            leftArgString, rightArgString);
  }
  /* if there is type annotation, try to resolve it */
  else if (oentry == NULL) {
    // if there is a discrepancy between out-types/annotation
    // print a warning and use out-types
    // except for 'p' and 'i'
    if(*leftArgString == 'p' && *root->value->optype == 'i')
    oentry = resolve_opcode(csound, entries,
                               root->value->optype, rightArgString);
    else if(leftArgString &&
       strcmp(leftArgString, root->value->optype)){
      char *displayLeft = csoundFormatTypeList(csound, leftArgString);
      char *displayAnnotation = csoundFormatTypeName(csound, root->value->optype, 0);
      csound->Warning(csound, Str(" output type(s) %s\n"
                      "\t not matching annotation %s\n"
                      "\t ignoring annotation for opcode %s, line %d\n"),
                      displayLeft, displayAnnotation,
		      opcodeName, root->line);
      csound->Free(csound, displayLeft);
      csound->Free(csound, displayAnnotation);
        oentry = resolve_opcode(csound, entries,
                            leftArgString, rightArgString);
      } else
      oentry = resolve_opcode(csound, entries,
                               root->value->optype, rightArgString);
  }

  /* Check the resolved overload, including legacy _QQ registrations. A
     statement verified again, once its expressions are expanded or an
     argument is converted, warned the first time. */
  if (oentry && oentry != root->markup &&
      (oentry->deprecated || (oentry->flags & _QQ))) {
    char message[512];
    csoundOpcodeDeprecationMessage(oentry->opname, oentry->deprecated == 2,
                                  message, sizeof(message));
    if (csound->oparms->error_deprecated) {
      synterr(csound, Str("%s, line %d, columns %d-%d\n"), message,
              root->line, root->value->first_column, root->value->last_column);
      csoundMessage(csound, Str(" %s %s %s\n"),
                    leftArgString ? leftArgString : "",
                    oentry->opname, rightArgString ? rightArgString : "");
      return 0;
    }
    csoundDeprecationWarning(csound, Str("%s, line %d\n"), message, root->line);
  }

  if (UNLIKELY(oentry == NULL) &&
      report_missing_index_read(csound, root, typeTable)) {
    csound->Free(csound, leftArgString);
    csound->Free(csound, rightArgString);
    csound->Free(csound, entries);
    return 0;
  }
  if (UNLIKELY(oentry == NULL)) {
    int32_t i;
    char *name = strip_extension(csound, opcodeName);
    synterr(csound, Str("Unable to find opcode entry for \'%s\'\n"
                        "  with matching argument types, line %d"
                        " columns %d-%d\n"), name, root->line,
                          root->value->first_column,
                         root->value->last_column);
    csound->Free(csound, name);
    name = strip_extension(csound, root->value->lexeme);
    char *displayLeft = csoundFormatTypeList(csound, leftArgString);
    char *displayRight = csoundFormatTypeList(csound, rightArgString);
    csoundMessageS(csound, CSOUNDMSG_ERROR, Str("Found:\n  %s %s %s\n"),
                   displayLeft, name, displayRight);
    csoundReportModuleTypeOrigins(csound, leftArgString);
    csoundReportModuleTypeOrigins(csound, rightArgString);
    csound->Free(csound, displayLeft);
    csound->Free(csound, displayRight);
    csound->Free(csound, name);
    csoundMessageS(csound, CSOUNDMSG_ERROR, Str("\nCandidates:\n"));

    for (i = 0; i < entries->count; i++) {
      OENTRY *entry = entries->entries[i];
      name = strip_extension(csound, entry->opname);
      displayLeft = csoundFormatTypeList(csound, entry->outypes);
      displayRight = csoundFormatTypeList(csound, entry->intypes);
      csoundMessageS(csound, CSOUNDMSG_ERROR, "  %s %s %s\n",
                     displayLeft, name, displayRight);
      csoundReportModuleTypeOrigins(csound, entry->outypes);
      csoundReportModuleTypeOrigins(csound, entry->intypes);
      csound->Free(csound, displayLeft);
      csound->Free(csound, displayRight);
      csound->Free(csound, name);
    }

    csoundMessageS(csound, CSOUNDMSG_ERROR, Str("\nLine: %d "
                                                " columns %d-%d\n"),
                   root->line,
                   root->value->first_column,
                   root->value->last_column);
    do_baktrace(csound, root->locn);

    csound->Free(csound, leftArgString);
    csound->Free(csound, rightArgString);
    csound->Free(csound, entries);

    return 0;
  }
  else {
    if (csound->oparms->sampleAccurate &&
        (strcmp(oentry->opname, "=.a")==0) &&
        (left!=NULL) && (left->value!=NULL) &&
        (left->value->lexeme[0]=='a')) {
         /* Deal with sample accurate assigns */
         int32_t i = 0;
         while (strcmp(entries->entries[i]->opname, "=.l")) {
         i++;
        }
        oentry = entries->entries[i];
    }
    else {
      if (csound->oparms->sampleAccurate &&
          (strcmp(oentry->opname, "=._")==0) &&
          (left->value->lexeme[0]=='a')) {
           int32_t i = 0;
           while (strcmp(entries->entries[i]->opname, "=.L")) {
            i++;
           }
          oentry = entries->entries[i];
        }
    }
    /* Only the resolved overload contributes requirements. Another
       overload of the same root UDO can already be usable. */
    const OPCODINFO *udo = oentry->useropinfo;
    if (udo != NULL) {
      csoundRequireModule(csound, typeTable->module, udo->module);
      for (int32_t i = 0; i < udo->required.count; ++i)
        csoundRequireModule(csound, typeTable->module, udo->required.items[i]);
    }
    bind_local_instrument_literal(csound, oentry, right, typeTable);
    root->markup = oentry;
  }
  csound->Free(csound, leftArgString);
  csound->Free(csound, rightArgString);
  csound->Free(csound, entries);
  return 1;
}

/* The opcode that converts a value of type found for a reader of type required,
   or NULL if it needs none. A reader of numbers takes a boolean as 0 or 1, and
   a reader of booleans takes a number as true unless it is 0. A b read at
   performance is converted then too: a global one can change in the meantime. */
static const char* boolean_conversion(const char* found, const char* required,
                                      int32_t numeric, int32_t perf, char* type) {
  if (found[1] != '\0') return NULL;
  if (*found == 'b' || *found == 'B') {
    if (!numeric && (required[1] != '\0' ||
                     strchr("mMNnzZikKa", *required) == NULL)) return NULL;
    *type = *found == 'b' ? 'i' : 'k';
    return *found == 'B' ? "##b2k" : perf ? "##b2i" : "i";
  }
  if (numeric || required[1] != '\0' ||
      (*required != 'b' && *required != 'B') ||
      strchr("cikpr", *found) == NULL) return NULL;
  *type = *required;
  return *required == 'B' ? "##k2B" : "##k2b";
}

/* A b or B holds an int32_t (see create_bool), a number a cs_float, and neither
   reads as the other. Yet a var-arg code takes a boolean, a k stands in for a B,
   xout takes anything, and == reads both its sides as numbers. So a value that
   would be read as the other kind goes through a variable of the right kind
   first. Only the statements that mix them run anything more. print is left
   alone: it reads a boolean by its type, and shows the argument's name.
   A UDO's outputs leave it at the end of its body, wherever xout stands, so
   what xout gives is converted at the end of the UDO's body, and at
   performance too: a reinit can change it, and stop at rireturn short of there.
   classify_udo_rates does not count a conversion as work at performance, so
   an init-only UDO stays one, and its conversion only runs at init. A UDO takes a
   parameter by reference and may write it, so a k it took for a B gets the
   boolean back after the call, if the UDO changed it. An a has no = from a
   boolean, so a1 = s finds =.generic, which copies a value of the a's own
   type: the boolean is read as a number there too, as a1 init s reads it. */
static TREE* convert_boolean_args(CSOUND* csound, TREE* statement,
                                  TYPE_TABLE* typeTable) {
  OENTRY* entry = statement->markup;
  TREE* anchor = NULL;
  TREE* last = statement;
  TREE** slot;
  char** required;
  const char* types;
  const char* varArg = NULL;
  int32_t i = 0, xout, numeric, audio = 0;

  if (entry == NULL || entry->init == printv) return statement;
  xout = !strcmp(entry->opname, "xout");
  numeric = entry->init == eq || entry->perf == eq;
  if (!strcmp(entry->opname, "=.generic") && statement->left != NULL) {
    char* out = get_arg_type2(csound, statement->left, typeTable);
    audio = out != NULL && !strcmp(out, "a");
    if (out != NULL) csound->Free(csound, out);
  }
  types = xout ? typeTable->udoOutTypes : audio ? "a" : entry->intypes;
  if (types == NULL || (!xout && !numeric && !audio &&
                        strpbrk(types, "mMNnzZB") == NULL)) return statement;
  if ((required = split_args(csound, types)) == NULL) return statement;

  for (slot = &statement->right; *slot != NULL; slot = &(*slot)->next) {
    const char* type = varArg != NULL ? varArg : required[i++];
    const char* opname;
    char* found;
    char target;
    int32_t perf;
    if (type == NULL) break;
    if (is_in_var_arg(type)) varArg = type;
    perf = xout || entry->perf != NULL;
    if ((found = get_arg_type2(csound, *slot, typeTable)) == NULL) continue;
    opname = boolean_conversion(found, type, numeric, perf, &target);
    csound->Free(csound, found);
    if (opname != NULL) {
      char name[32], before[32];
      TREE* arg = *slot;
      int32_t back = target == 'B' && entry->useropinfo != NULL &&
        arg->type == T_IDENT;
      TREE* out;
      for (out = statement->left; back && out != NULL; out = out->next)
        if (out->value != NULL && !strcmp(out->value->lexeme,
                                          arg->value->lexeme))
          back = 0; /* what the call returns into the k stands */
      TREE* convert = create_opcode_token(csound,
                                          back ? "##k2Bref" : (char*) opname);
      snprintf(name, sizeof(name), "#%c%d", target,
               typeTable->localPool->synthArgCount++);
      add_arg(csound, name, NULL, typeTable, NULL);
      convert->line = statement->line;
      convert->locn = statement->locn;
      convert->left = make_leaf(csound, statement->line, statement->locn,
                                T_IDENT, make_token(csound, name, NULL));
      if (back) {
        TREE* after = create_opcode_token(csound, "##Bback");
        snprintf(before, sizeof(before), "#k%d",
                 typeTable->localPool->synthArgCount++);
        add_arg(csound, before, NULL, typeTable, NULL);
        convert->left->next = make_leaf(csound, statement->line,
                                        statement->locn, T_IDENT,
                                        make_token(csound, before, NULL));
        after->line = statement->line;
        after->locn = statement->locn;
        after->left = make_leaf(csound, statement->line, statement->locn,
                                T_IDENT, make_token(csound, arg->value->lexeme,
                                                    NULL));
        after->right = make_leaf(csound, statement->line, statement->locn,
                                 T_IDENT, make_token(csound, name, NULL));
        after->right->next = make_leaf(csound, statement->line,
                                       statement->locn, T_IDENT,
                                       make_token(csound, before, NULL));
        after->next = last->next;
        last->next = after;
        last = after;
      }
      convert->right = arg;
      *slot = make_leaf(csound, statement->line, statement->locn,
                        T_IDENT, make_token(csound, name, NULL));
      (*slot)->next = arg->next;
      arg->next = NULL;
      if (xout)
        tree_append(statement, convert);
      else
        anchor = tree_append(anchor, convert);
    }
  }
  free_split_args(csound, required);
  return anchor != NULL ? tree_append(anchor, statement) : statement;
}

/* An array output takes the UDO's array with the element type it has, and
   these are read right through the output's type: an array of the same
   element type, whatever its rank or the quoting of a named type ([:Complex;]
   is [Complex]), an i[] and a k[] for each other, an array of numbers or
   booleans for a b[] or B[], whose reads take a boolean from either, and an
   a[] for a k[], read as each member's first sample. */
static int32_t array_read_as(const char* want, const char* got) {
  size_t n;
  if (*want != '[' || *got != '[') return 0;
  want += strspn(want, "[:");
  got += strspn(got, "[:");
  n = strcspn(want, ";]");
  if (n == strcspn(got, ";]") && !strncmp(want, got, n)) return 1;
  if (n != 1 || strcspn(got, ";]") != 1) return 0;
  return (strchr("ik", *want) && strchr("ik", *got)) ||
         (*want == 'k' && *got == 'a') ||
         (strchr("bB", *want) && strchr("ikbB", *got));
}

/* A new-style UDO copies each output by the type it declares, whatever xout
   gives it: a number read as a block of audio is read past its end, a block
   of audio written to a number writes over what follows it, and a string read
   as a number gives the bits of its pointer. So xout must give each output
   one value that reads as its type. What an opcode's input of that type takes
   is taken, and so are a k for an i output and the arrays array_read_as
   lists. A number for an a output goes through =, as a1 = k1 does, so it
   fills the block, and an a for a k output gives its first sample, as
   k1 = a1 does. These go at the end of the body, as the boolean conversions
   do, and after them. Anything else is refused. The xout of a UDO with no
   outputs gives nothing to anyone, and is left as it is. Old-style UDOs keep
   verify_xin_xout, which is stricter. */
static int32_t check_xout_args(CSOUND* csound, TREE* statement,
                               TYPE_TABLE* typeTable) {
  OENTRY* entry = statement->markup;
  const char* types = typeTable->udoOutTypes;
  char** required;
  TREE** slot;
  int32_t i, outputs, given, ok = 1;

  if (typeTable->udoName == NULL || types == NULL || entry == NULL ||
      strcmp(entry->opname, "xout")) return 1;
  typeTable->udoHasXout = 1;
  if (!strcmp(types, "0")) return 1;
  outputs = args_required(types);
  given = tree_arg_list_count(statement->right);
  if (outputs <= 0) return 1;
  if (UNLIKELY(given != outputs)) {
    synterr(csound, Str("xout in UDO %s gives %d values for %d outputs, "
                        "line %d\n"),
            typeTable->udoName, given, outputs, statement->line);
    do_baktrace(csound, statement->locn);
    return 0;
  }
  if ((required = split_args(csound, types)) == NULL) return 1;
  for (i = 0, slot = &statement->right; ok && i < outputs;
       i++, slot = &(*slot)->next) {
    const char* type = required[i];
    char* found = get_arg_type2(csound, *slot, typeTable);
    int32_t scalar;
    if (found == NULL) continue;
    scalar = *found != '\0' && found[1] == '\0' && type[1] == '\0';
    if (check_in_arg(found, type) ||
        (scalar && *type == 'i' && *found == 'k') ||
        array_read_as(type, found)) {
      /* taken as it is */
    } else if (scalar && ((*type == 'a' && strchr("ikcpr", *found)) ||
                          (*type == 'k' && *found == 'a'))) {
      char name[32];
      TREE* arg = *slot;
      TREE* convert = create_opcode_token(csound, "=");
      snprintf(name, sizeof(name), "#%c%d", *type,
               typeTable->localPool->synthArgCount++);
      add_arg(csound, name, NULL, typeTable, NULL);
      convert->line = statement->line;
      convert->locn = statement->locn;
      convert->left = make_leaf(csound, statement->line, statement->locn,
                                T_IDENT, make_token(csound, name, NULL));
      convert->right = arg;
      *slot = make_leaf(csound, statement->line, statement->locn,
                        T_IDENT, make_token(csound, name, NULL));
      (*slot)->next = arg->next;
      arg->next = NULL;
      tree_append(statement, convert);
    } else {
      char* want = csoundFormatTypeName(csound, type, 0);
      char* got = csoundFormatTypeName(csound, found, 0);
      synterr(csound, Str("xout in UDO %s gives %s for output %d, which is %s, "
                          "line %d\n"),
              typeTable->udoName, got, i + 1, want, statement->line);
      do_baktrace(csound, statement->locn);
      csound->Free(csound, want);
      csound->Free(csound, got);
      ok = 0;
    }
    csound->Free(csound, found);
  }
  free_split_args(csound, required);
  return ok;
}

/* =.generic copies a value into a variable of its own type. Given two types,
   it stops the note at init unless they are a number for an i, k or a, or a
   p-field for a string (copy_var_generic_impl), so an = that resolves to it
   with any other two, as b1 = kB or i1 = k1, is refused here, when the
   orchestra compiles. */
static int32_t check_generic_assign(CSOUND* csound, TREE* statement,
                                    TYPE_TABLE* typeTable) {
  OENTRY* entry = statement->markup;
  char *want, *got, *wantName, *gotName;
  int32_t ok;

  if (entry == NULL || strcmp(entry->opname, "=.generic") ||
      statement->left == NULL || statement->right == NULL) return 1;
  want = get_arg_type2(csound, statement->left, typeTable);
  got = get_arg_type2(csound, statement->right, typeTable);
  ok = want == NULL || got == NULL;
  if (!ok) {
    /* one type, quoted (:Name;) or not */
    wantName = remove_type_quoting(csound, want);
    gotName = remove_type_quoting(csound, got);
    ok = !strcmp(wantName, gotName);
    csound->Free(csound, wantName);
    csound->Free(csound, gotName);
  }
  ok = ok || (*want == '[' && *got == '[') ||
    (want[1] == '\0' && got[1] == '\0' &&
     (((*want == 'i' || *want == 'k') && (*got == 'c' || *got == 'p')) ||
      (*want == 'a' && (*got == 'c' || *got == 'i' || *got == 'k')) ||
      (*want == 'S' && *got == 'p')));
  if (!ok) {
    const char* name = statement->left->value != NULL ?
      statement->left->value->lexeme : NULL;
    wantName = csoundFormatTypeName(csound, want, 0);
    gotName = csoundFormatTypeName(csound, got, 0);
    /* a struct member is not named, nor the temporary that holds what is
       written into an array element */
    if (name == NULL || *name == '#')
      synterr(csound, Str("cannot assign %s to %s, line %d\n"),
              gotName, wantName, statement->line);
    else
      synterr(csound, Str("cannot assign %s to %s, which is %s, line %d\n"),
              gotName, name, wantName, statement->line);
    do_baktrace(csound, statement->locn);
    csound->Free(csound, wantName);
    csound->Free(csound, gotName);
  }
  if (want != NULL) csound->Free(csound, want);
  if (got != NULL) csound->Free(csound, got);
  return ok;
}

/* Walks tree and finds all label: definitions */
static CONS_CELL* get_label_list(CSOUND* csound, TREE* root) {
  CONS_CELL* head = NULL, *ret = NULL;
  TREE* current = root;
  char* labelText;

  while (current != NULL) {
    switch(current->type) {
    case LABEL_TOKEN:
      labelText = current->value->lexeme;
      head = csoundParserCons(csound, csoundParserStrdup(csound, labelText), head);
      break;

    case IF_TOKEN:
    case ELSEIF_TOKEN:
      if (current->right->type == THEN_TOKEN ||
          current->right->type == KTHEN_TOKEN ||
          current->right->type == ITHEN_TOKEN) {

        ret = get_label_list(csound, current->right->right);
        head = cs_cons_append(head, ret);
        ret = get_label_list(csound, current->right->next);
        head = cs_cons_append(head, ret);
      }
      break;

    case ELSE_TOKEN:
    case UNTIL_TOKEN:
    case WHILE_TOKEN:
      ret = get_label_list(csound, current->right);
      head = cs_cons_append(head, ret);
      break;

    default:
      break;
    }

    current = current->next;
  }

  return head;
}

static int32_t is_label(char* ident, CONS_CELL* labelList) {
  CONS_CELL* current;

  if (labelList == NULL) return 0;

  current = labelList;

  while  (current != NULL) {
    if (strcmp((char*)current->value, ident) == 0) {
      return 1;
    }
    current = current->next;
  }
  return 0;
}

int32_t is_reserved(char* varname) {
  return (strcmp("sr", varname) == 0 ||
          strcmp("kr", varname) == 0 ||
          strcmp("ksmps", varname) == 0 ||
          strcmp("0dbfs", varname) == 0 ||
          strcmp("nchnls", varname) == 0 ||
          strcmp("nchnls_i", varname) == 0) ||
          strcmp("A4", varname) == 0;
}

static int32_t verify_if_statement(CSOUND* csound, TREE* root, TYPE_TABLE* typeTable) {

  char* outArg;
  TREE* right = root->right;

  if (right->type == IGOTO_TOKEN ||
      right->type == KGOTO_TOKEN ||
      right->type == GOTO_TOKEN) {

    if (!check_args_exist(csound, root->left, typeTable)) {
      return 0;
    }

    outArg = get_arg_type2(csound, root->left, typeTable);
    int32_t valid = (outArg != NULL && (*outArg == 'b' || *outArg == 'B'));
    csound->Free(csound, outArg);
    return valid;

  }
  else if (right->type == THEN_TOKEN ||
           right->type == ITHEN_TOKEN ||
           right->type == KTHEN_TOKEN) {
    TREE* current = root;

    while (current != NULL) {
      if (current->type == ELSE_TOKEN) {
        break;
      }

      if (!check_args_exist(csound, current->left, typeTable)) {
        return 0;
      }

      outArg = get_arg_type2(csound, current->left, typeTable);

      if (outArg == NULL || (*outArg != 'b' && *outArg != 'B')) {
        csound->Free(csound, outArg);
        return 0;
      }
      csound->Free(csound, outArg);
      current = (current->right == NULL) ? NULL : current->right->next;
    }

  }

  return 1;

}

static int32_t verify_until_statement(CSOUND* csound, TREE* root,
                               TYPE_TABLE* typeTable) {
  char* outArg;

  if (!check_args_exist(csound, root->left, typeTable)) {
    return 0;
  };

  outArg = get_arg_type2(csound, root->left, typeTable);
  if (UNLIKELY(outArg == NULL || (*outArg != 'b' && *outArg != 'B'))) {
    csound->Free(csound, outArg);
    synterr(csound,
            Str("expression for until/while statement not a boolean "
                "expression, line %d\n"),
            root->line);
    do_baktrace(csound, root->locn);
    return 0;
  }
  csound->Free(csound, outArg);
  return 1;
}

/** Verifies if xin and xout statements are correct for UDO
    needs to check:
    xin/xout number of args matches UDO input/output arg specifications
    xin/xout statements exist if UDO in and out args are not 0 */
static int32_t verify_xin_xout(CSOUND *csound, TREE *udoTree, TYPE_TABLE *typeTable) {
  TREE* outArgsTree = udoTree->left->left;
  TREE* inArgsTree = udoTree->left->right;
  TREE* current = udoTree->right;
  TREE* xinArgs = NULL;
  TREE* xoutArgs = NULL;
  char* inArgs = inArgsTree->value->lexeme;
  char* outArgs = outArgsTree->value->lexeme;
  uint32_t i;

  for (i = 0; i < strlen(inArgs);i++) {
    if (inArgs[i] == 'K') {
      inArgs[i] = 'k';
    }
  }

  for (i = 0; i < strlen(outArgs);i++) {
    if (outArgs[i] == 'K') {
      outArgs[i] = 'k';
    }
  }

  while (current != NULL) {
    if (current->value != NULL) {
      if (strcmp("xin", current->value->lexeme) == 0) {
        if (UNLIKELY(xinArgs != NULL)) {
          synterr(csound,
                  Str("Multiple xin statements found. "
                      "Only one is allowed.\n"));
          return 0;
        }
        xinArgs = current->left;
      }
      if (strcmp("xout", current->value->lexeme) == 0) {
        if (UNLIKELY(xoutArgs != NULL)) {
          synterr(csound,
                  Str("Multiple xout statements found. "
                      "Only one is allowed.\n"));
          return 0;
        }
        xoutArgs = current->right;
      }
    }
    current = current->next;
  }

  char* inArgsFound = get_arg_string_from_tree(csound, xinArgs, typeTable);
  char* outArgsFound = get_arg_string_from_tree(csound, xoutArgs, typeTable);
  if ((xinArgs != NULL && inArgsFound == NULL) ||
      (xoutArgs != NULL && outArgsFound == NULL)) {
    csound->Free(csound, inArgsFound);
    csound->Free(csound, outArgsFound);
    return 0;
  }

  /* An empty body does nothing with its inputs, but its outputs still need
     an xout, or the caller's variables keep what they held. */
  if (udoTree->right != NULL &&
      check_in_args(csound, inArgsFound, inArgs) <= 0) {
    if (UNLIKELY(!(strcmp("0", inArgs) == 0 && xinArgs == NULL))) {
      synterr(csound,
              Str("invalid xin statement for UDO: defined '%s', found '%s'\n"),
              inArgs, inArgsFound ? inArgsFound : "(none)");
      csound->Free(csound, inArgsFound);
      csound->Free(csound, outArgsFound);
      return 0;
    }
  }

  if (check_in_args(csound, outArgsFound, outArgs) <= 0) {
    if (UNLIKELY(!(strcmp("0", outArgs) == 0 && xoutArgs == NULL))) {
      synterr(csound,
              Str("invalid xout statement for UDO: defined '%s', found '%s'\n"),
              outArgs, outArgsFound ? outArgsFound : "(none)");
      csound->Free(csound, inArgsFound);
      csound->Free(csound, outArgsFound);
      return 0;
    }
  }

  csound->Free(csound, inArgsFound);
  csound->Free(csound, outArgsFound);
  return 1;
}

TREE* verify_tree(CSOUND * csound, TREE *root, TYPE_TABLE* typeTable)
{
  TREE *anchor = NULL;
  TREE *current = root;
  TREE *previous = NULL;
  /* Empty input is valid: there is nothing to verify, so report success
     with no tree rather than treating it as a failure. */
  if (root == NULL)
    return NULL;
  TREE* newRight;
  TREE* transformed;
  TREE* top;
  char *udo_name = NULL;
  OPCODINFO *udo_definition = NULL;
  CONS_CELL* activeLoopStack = NULL;

  CONS_CELL* parentLabelList = typeTable->labelList;
  typeTable->labelList = get_label_list(csound, root);
  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_SEMANTICS))
          csound->Message(csound, "Verifying AST\n");

  while (current != NULL) {
    switch(current->type) {
    case STRUCT_TOKEN:
      if (csoundGetDebug(csound) & DEBUG_SEMANTICS)
        csound->Message(csound, "Struct definition found\n");
      break;
    case INSTR_TOKEN:
      if (UNLIKELY(csoundGetDebug(csound) & DEBUG_SEMANTICS))
	csound->Message(csound, "Instrument found\n");
      typeTable->localPool = csoundParserCreateVarPool(csound);
      current->markup = typeTable->localPool;

      if (current->right) {

        newRight = verify_tree(csound, current->right, typeTable);

        if (newRight == NULL) {
          anchor = NULL;
          goto cleanup;
        }

        current->right = newRight;
        newRight = NULL;
      }


      typeTable->localPool = typeTable->instr0LocalPool;

      break;
    case UDO_TOKEN:
      if (csoundGetDebug(csound) & DEBUG_SEMANTICS)
	csound->Message(csound, "UDO found\n");
      typeTable->localPool = csoundParserCreateVarPool(csound);
      current->markup = typeTable->localPool;
      top = current->left;
      if (top->left != NULL && top->left->type == UDO_ANS_TOKEN) {
        top->left->markup = csoundParserStrdup(csound, top->left->value->lexeme);
        top->right->markup = csoundParserStrdup(csound, top->right->value->lexeme);
        add_udo_definition(csound, false,
                           top->value->lexeme,
                           top->left->value->lexeme,
                           top->right->value->lexeme,
                           0x0000, &udo_definition);
        udo_name = top->value->lexeme;
      } else {
        if(UNLIKELY(csoundGetDebug(csound) & DEBUG_SEMANTICS))
	 csound->Message(csound, "New-style UDO found\n");
        if(current->left->right != NULL &&
           *current->left->right->value->lexeme != '0') {
          add_args(csound, current->left->right, typeTable);
        }
        char* outArgString = get_out_types_from_tree(csound,
                                                     current->left->left);
        char* inArgString = get_in_types_from_tree(csound,
                                                   current->left->right,
                                                   typeTable);
        if (outArgString == NULL || inArgString == NULL) {
          anchor = NULL;
          goto cleanup;
        }
        if (*inArgString != '0') {
          TREE* statements = current->right;
          TREE* xin = create_opcode_token(csound, "xin");
          xin->left = copy_node(csound, current->left->right);
          xin->next = statements;
          current->right = xin;
        }
        top->left->markup = csoundParserStrdup(csound, outArgString);
        top->right->markup = csoundParserStrdup(csound, inArgString);
        add_udo_definition(csound, true,
                           current->left->value->lexeme,
                           outArgString,
                           inArgString,
                           0x0000, &udo_definition);
        udo_name = current->left->value->lexeme;
      }
      top->markup = udo_definition;
      current->markup = typeTable->localPool;
      typeTable->udoHasXout = 0;

      if (current->right != NULL) {

        typeTable->udoOutTypes = top->left->markup;
        if (top->left->type != UDO_ANS_TOKEN) typeTable->udoName = udo_name;
        CS_MODULE *scope = typeTable->module;
        if (scope != NULL && scope->owner != NULL)
          scope->checking_udo = udo_definition;
        newRight = verify_tree(csound, current->right, typeTable);
        if (scope != NULL) scope->checking_udo = NULL;
        typeTable->udoOutTypes = NULL;
        typeTable->udoName = NULL;

        if (newRight == NULL) {
          anchor = NULL;
          goto cleanup;
        }

        current->right = newRight;
        newRight = NULL;
      }

      if (top->left != NULL && top->left->type == UDO_ANS_TOKEN) {
        if(!verify_xin_xout(csound, current, typeTable)) {
          synterr(csound, Str("%s UDO\n"), udo_name);
          anchor = NULL;
          goto cleanup;
        }
      }

      /* A new-style UDO's outputs are given only by xout: without one, the
         caller's variables keep what they held. */
      if (top->left->type != UDO_ANS_TOKEN && strcmp(top->left->markup, "0") &&
          !typeTable->udoHasXout) {
        char* outputs = csoundFormatTypeList(csound, top->left->markup);
        synterr(csound, Str("UDO %s has outputs %s and no xout, line %d\n"),
                udo_name, outputs, top->line);
        do_baktrace(csound, top->locn);
        csound->Free(csound, outputs);
        anchor = NULL;
        goto cleanup;
      }

      typeTable->localPool = typeTable->instr0LocalPool;

      break;

    case T_DECLARE: {
      char* outArgStringDecl = get_out_types_from_tree(csound,
                                                       current->left->left);
      char* inArgStringDecl = get_in_types_from_tree(csound,
                                                     current->left->right,
                                                     typeTable);
      if (outArgStringDecl == NULL || inArgStringDecl == NULL) {
        anchor = NULL;
        goto cleanup;
      }
      add_udo_definition(csound, false, current->value->lexeme,
                         outArgStringDecl, inArgStringDecl, UNDEFINED, NULL);
      if (UNLIKELY(csoundGetDebug(csound) & DEBUG_SEMANTICS))
	csound->Message(csound, "UDO declared\n");

      if (current->right != NULL) {
        typeTable->localPool = csoundParserCreateVarPool(csound);
        current->markup = typeTable->localPool;

        newRight = verify_tree(csound, current->right, typeTable);

        if (newRight == NULL) {
          anchor = NULL;
          goto cleanup;
        }

        current->right = newRight;
        newRight = NULL;

        typeTable->localPool = typeTable->instr0LocalPool;
      }

      break;
    }

    case IF_TOKEN:
      if (!verify_if_statement(csound, current, typeTable)) {
        synterr(csound, Str("conditional expression not valid, line %d\n"),
                current->line - 2);
        anchor = NULL;
        goto cleanup;
      }

      current = expand_if_statement(csound, current, typeTable);
      if (current == NULL) {
        anchor = NULL;
        goto cleanup;
      }

      if (previous != NULL) {
        previous->next = current;
      }

      continue;

    case UNTIL_TOKEN:
    case WHILE_TOKEN: {
      LOOP_JUMP_TARGETS* targets = csoundParserOwn(csound, csound->Calloc(csound, sizeof(LOOP_JUMP_TARGETS)));

      if (!verify_until_statement(csound, current, typeTable)) {
        synterr(csound, Str("loop conditional expression not valid, line %d\n"),
                current->line - 2);
        csound->Free(csound, targets);
        anchor = NULL;
        goto cleanup;
      }

      current = expand_until_statement(csound, current,
                                       typeTable, current->type==WHILE_TOKEN,
                                       targets);
      if (current == NULL) {
        csound->Free(csound, targets);
        anchor = NULL;
        goto cleanup;
      }

      if (previous != NULL) {
        previous->next = current;
      }

      activeLoopStack = csoundParserCons(csound, targets, activeLoopStack);
      continue;
    }

    case SWITCH_TOKEN: {
      char* switchArgType = get_arg_type2(csound, current->left, typeTable);
      if (switchArgType == NULL) {
        anchor = NULL;
        goto cleanup;
      }
      current = expand_switch_statement(csound, current, typeTable,
                                        switchArgType);
      csound->Free(csound, switchArgType);
      if (current == NULL) {
        anchor = NULL;
        goto cleanup;
      }

      if (previous != NULL) {
        previous->next = current;
      }
    }
    continue;

    case FOR_TOKEN: {
      /** for-loop typing:
          1) if loop variable does not exist, it takes the type of the array
          2) if it exists, the loop type follows the variable type when conversion is possible
      */

      char* arrayArgType = get_arg_type2(csound, current->right->left,
                                         typeTable);
      if (arrayArgType == NULL) {
        anchor = NULL;
        goto cleanup;
      }
      CS_VARIABLE* var = find_var_from_pools(csound,
                                             current->left->value->lexeme,
                                             current->left->value->lexeme,
                                             typeTable);
      if (*arrayArgType != '[') {
        csound->Free(csound, arrayArgType);
        if(current->right->left->value != NULL)
        synterr(csound,Str("line:%d invalid argument in for statement: "
                           "found '%s', which is not an array\n"),
          current->line,current->right->left->value->lexeme);
        else synterr(csound,Str("line:%d expected an array variable in for statement.\n"),
                     current->line);
        anchor = NULL;
        goto cleanup;
      }

      char* atype = csoundStrdup(csound, arrayArgType+1); // skip '['
      csound->Free(csound, arrayArgType);
      char* typ;
      atype[strlen(atype)-1] = '\0'; // remove ']'
      typ = remove_type_quoting(csound, atype);
      if(var == NULL) {
       // check for optype
        if(current->left->value->optype != NULL) {
          csoundFree(csound, typ);
          typ = csoundStrdup(csound, current->left->value->optype);
        } else if(!strcmp(typ, "i") &&
                  current->left->value->lexeme != NULL &&
                  current->left->value->lexeme[0] == 'k') {
          // A new loop variable takes the rate its legacy name prefix asks
          // for: a k-prefixed name over an i-rate range runs at control rate
          // rather than following the element type. An i-prefixed name over a
          // k-rate range keeps the k-rate of the range, which it can hold.
          // Only the plain i-rate scalar element changes rate; named element
          // types such as a struct "item" or an array type "i[]" keep their
          // declared type, or member and index access would fail.
          csoundFree(csound, typ);
          typ = csoundStrdup(csound, "k");
        }
       // now create the arg based on the array type
       add_arg(csound, current->left->value->lexeme, typ,
	       typeTable, current);
       } else {
        // now we need to check that the array matches the
        // var type - automatic conversion possible for i and k
        const CS_TYPE *iType = &CS_VAR_TYPE_I;
        const CS_TYPE *kType = &CS_VAR_TYPE_K;
        const CS_TYPE *avartyp = csoundResolveModuleType(csound, atype);
        if(var->varType != avartyp) {
	  char *otype = var->varType->varTypeName;
          if((avartyp == iType && var->varType == kType) ||
             (avartyp == kType && var->varType == iType)) {
            if(csoundGetDebug(csound) & DEBUG_SEMANTICS)
              csound->Message(csound, "%s-type loop with %s-type array\n",
                              var->varType->varTypeName, atype);
          }
          else {
	    // otherwise we just shadow the var with a new one
            add_arg(csound, current->left->value->lexeme, typ,
	                        typeTable, current);
	    var = find_var_from_pools(csound, current->left->value->lexeme,
                                              current->left->value->lexeme,
                                              typeTable);
            csound->Warning(csound, Str("redefining variable %s in loop (type: %s)\n"
			    "\t - now using %s type, line %d\n"),
			    var->varName, otype,
			    var->varType->varTypeName, current->line);
          }
	}
       csoundFree(csound, typ);
       typ = csoundStrdup(csound, csoundModuleTypeSignature(csound, var->varType));
      }
      LOOP_JUMP_TARGETS* targets = csoundParserOwn(csound, csound->Calloc(csound, sizeof(LOOP_JUMP_TARGETS)));
      current = expand_for_statement(csound, current, typeTable, typ, targets);
      csound->Free(csound, atype);
      csound->Free(csound, typ);
      if (current == NULL) {
        csound->Free(csound, targets);
        anchor = NULL;
        goto cleanup;
      }
      if (previous != NULL) {
        previous->next = current;
      }
      activeLoopStack = csoundParserCons(csound, targets, activeLoopStack);
    }
    continue;

    case LABEL_TOKEN: {
      if (activeLoopStack != NULL) {
        LOOP_JUMP_TARGETS* currentTargets = (LOOP_JUMP_TARGETS*)activeLoopStack->value;
        if (currentTargets->breakTargetLabel == current) {
          CONS_CELL* temp = activeLoopStack;
          activeLoopStack = activeLoopStack->next;
          csound->Free(csound, temp->value);
          csound->Free(csound, temp);
        }
      }
      break;
    }

    case T_TYPED_IDENT: {
      TREE *next = current->next;

      add_args(csound, current, typeTable);
      if (previous != NULL) {
        previous->next = next;
      }
      current = next;
      continue;
    }

    case BREAK_TOKEN: {
      TREE* breakGoto;

      if (activeLoopStack == NULL) {
        synterr(csound,Str("line:%d found break statement outside of loop.\n"),
                current->line);
        anchor = NULL;
        goto cleanup;
      }

      breakGoto = convert_break_to_goto(
        csound, (LOOP_JUMP_TARGETS*)activeLoopStack->value,
        typeTable->localPool == typeTable->instr0LocalPool);
      if (previous != NULL) {
        previous->next = breakGoto;
      }
      breakGoto->next = current->next;
      current = breakGoto;
      continue;
    }

    case CONTINUE_TOKEN: {
      TREE* continueGoto;

      if (activeLoopStack == NULL) {
        synterr(csound,Str("line:%d found continue statement outside of loop.\n"),
                current->line);
        anchor = NULL;
        goto cleanup;
      }

      continueGoto = convert_continue_to_goto(
        csound, (LOOP_JUMP_TARGETS*)activeLoopStack->value,
        typeTable->localPool == typeTable->instr0LocalPool);
      if (previous != NULL) {
        previous->next = continueGoto;
      }
      continueGoto->next = current->next;
      current = continueGoto;
      continue;
    }

    case '+':
    case '-':
    case '*':
    case '/':
      current->left = verify_tree(csound, current->left, typeTable);
      current->right = verify_tree(csound, current->right, typeTable);
      if ((current->left->type == INTEGER_TOKEN ||
           current->left->type == NUMBER_TOKEN) &&
          (current->right->type == INTEGER_TOKEN ||
           current->right->type == NUMBER_TOKEN)) {
        cs_float lval, rval;
        lval = (current->left->type == INTEGER_TOKEN ?
                (cs_double)current->left->value->value :
                current->left->value->fvalue);
        rval = (current->right->type == INTEGER_TOKEN ?
                (cs_double)current->right->value->value :
                current->right->value->fvalue);
        switch (current->type) {
        case '+':
          lval = lval + rval;
          break;
        case '-':
          lval = lval - rval;
          break;
        case '*':
          lval = lval * rval;
          break;
        case '/':
          lval = lval / rval;
          break;

        }
        current->type = NUMBER_TOKEN;
        current->value->fvalue = lval;
        csound->Free(csound, current->left); csound->Free(csound,
                                                          current->right);
      }
      break;
    case ENDIN_TOKEN:
    case UDOEND_TOKEN:
      /* fall through */
    case IMPORT_TOKEN:
    case FROM_TOKEN:
      /* Import statements are handled during compilation phase,
       * not during semantic analysis. Skip them here.
       */
      if (csound->GetDebug(csound) > 99) {
        csound->Message(csound, "Skipping semantic analysis for import statement\n");
      }
      break;
    default:
      // Check for struct array member assignments: array[index].member = value
      if ((current->type == '=' || current->type == T_ASSIGNMENT) &&
          current->left && current->left->type == STRUCT_EXPR) {

        TREE* anchor_expansion = NULL;
        if (expand_struct_array_member_assignment(csound, current, typeTable, &anchor_expansion)) {
          // Successfully expanded, replace current with the expanded sequence;
          // at the head, the first statement verified below is the anchor,
          // as for any statement an expansion replaces
          if (previous != NULL) {
            previous->next = anchor_expansion;
          }

          // Reconnect the expansion to the remaining statements.
          tree_append(anchor_expansion, current->next);

          current = anchor_expansion;
          continue;
        }
      }

      transformed = convert_statement_to_opcall(csound, current, typeTable);

      if (transformed != current) {
        current = transformed;
        if (previous != NULL) {
          previous->next = current;
        }
        continue;
      }

      current = transformed;

      if (current == NULL) {
        anchor = NULL;
        goto cleanup;
      }

      if(!verify_opcode(csound, current, typeTable)) {
        anchor = NULL;
        goto cleanup;
      }
      if (is_statement_expansion_required(current)) {
        current = expand_statement(csound, current, typeTable);
        if (current == NULL) {
          anchor = NULL;
          goto cleanup;
        }
        if (previous != NULL) {
          previous->next = current;
        }

        continue;
      } else {
        TREE* converted = convert_boolean_args(csound, current, typeTable);
        if (converted != current) {
          current = converted;
          if (previous != NULL) {
            previous->next = current;
          }
          continue;
        }
        if (!check_xout_args(csound, current, typeTable) ||
            !check_generic_assign(csound, current, typeTable)) {
          anchor = NULL;
          goto cleanup;
        }
        handle_optional_args(csound, current);
      }
    }

    if (anchor == NULL) {
      anchor = current;
    }

    previous = current;
    current = current->next;

  }

  if (csoundGetDebug(csound) & DEBUG_SEMANTICS)
    csound->Message(csound, "[End Verifying AST]\n");

cleanup:
  cs_cons_free_complete(csound, activeLoopStack);
  cs_cons_free_complete(csound, typeTable->labelList);
  typeTable->labelList = parentLabelList;

  return anchor;
}


/* BISON PARSER FUNCTION */
int32_t csound_orcwrap(void* dummy)
{
  IGN(dummy);
  return (1);
}

/* BISON PARSER FUNCTION */
void csound_orcerror(PARSE_PARM *pp, void *yyscanner,
                     CSOUND *csound, TREE **astTree, const char *str)
{

  pp->ternary_count = 0;
  IGN(astTree);
  int previous_char = csound_orcget_previous_char(yyscanner);
  int32_t line = csound_orcget_lineno(yyscanner);
  uint64_t files = csound_orcget_locn(yyscanner);
  uint32_t column1 = csound_orcget_first_column(yyscanner);
  uint32_t column2 = csound_orcget_last_column(yyscanner);
  if (UNLIKELY(previous_char=='\0' || previous_char=='\n')) line--;
  csound->ErrorMsg(csound, Str("%s (token \"%s\"), "),
                  str, csound_orcget_text(yyscanner));
  csound->ErrorMsg(csound, Str(" line %d, columns %d,%d\n"), line, column1, column2);
  do_baktrace(csound, files);
}

void do_baktrace(CSOUND *csound, uint64_t files)
{
  while (files) {
    uint32_t ff = files&0xff;
    files = files >>8;
    csound->ErrorMsg(csound, Str("from file %s (%d)\n"),
                    csound->filedir[ff], ff);
  }

}

/* HACK - a TREE type outside this range marks an uninitialized node.
 * This occurs for rules like in topstatement where the left hand
 * topstatement the first time around is not initialized to anything
 * useful; the bound 400 is arbitrary, chosen as it seemed to be a
 * value higher than all the type numbers that were being printed out. */
#define TREE_TYPE_IS_UNINITIALIZED(t) ((t)->type > 400 || (t)->type < 0)

/**
 * Grammar-rule variant of tree_append() (csound_orc_expressions.c):
 * the same sibling-list append, but additionally treats an
 * uninitialized `first` node as an empty list.
 * Only use this from parser rules; everywhere else use tree_append().
 */
TREE* parser_append(CSOUND * csound, TREE *first, TREE *newlast)
{
  IGN(csound);
  if (first != NULL && TREE_TYPE_IS_UNINITIALIZED(first)) {
    return newlast;
  }
  return tree_append(first, newlast);
}


/* USED BY PARSER TO ASSEMBLE TREE NODES */
TREE* copy_node(CSOUND* csound, TREE* tree) {
  TREE *ans = NULL;

  if(tree != NULL) {
    ans = (TREE*)csoundParserOwn(csound, csound->Calloc(csound, sizeof(TREE)));
    if (UNLIKELY(ans==NULL)) {
      if(csoundGetDebug(csound) & DEBUG_SEMANTICS)
       csoundMessage(csound, Str("Out of memory\n"));
      exit(1);
    }
    ans->type = tree->type;
    ans->left = (tree->left == NULL) ? NULL : copy_node(csound, tree->left);
    ans->right = (tree->right == NULL) ? NULL : copy_node(csound, tree->right);
    if (tree->value != NULL) {
      ans->value = make_token(csound, tree->value->lexeme, NULL);
      ans->value->type = tree->value->type;
      ans->value->value = tree->value->value;
      ans->value->fvalue = tree->value->fvalue;
      ans->value->optype = csoundParserStrdup(csound, tree->value->optype);
      ans->value->first_column = tree->value->first_column;
      ans->value->last_column = tree->value->last_column;
    } else {
      ans->value = NULL;
    }

    ans->next = (tree->next == NULL) ? NULL : copy_node(csound, tree->next);
    ans->len = tree->len;
    ans->rate = tree->rate;
    ans->line = tree->line;
    ans->locn  = tree->locn;
    ans->markup = NULL;
  }
  return ans;
}

/* Copy only left and right branches (skips next) */
TREE* copy_node_shallow(CSOUND* csound, TREE* tree) {
  TREE *ans = NULL;

  if(tree != NULL) {
    ans = (TREE*)csoundParserOwn(csound, csound->Calloc(csound, sizeof(TREE)));
    if (UNLIKELY(ans==NULL)) {
      /* fprintf(stderr, "Out of memory\n"); */
      exit(1);
    }
    ans->type = tree->type;
    ans->left = tree->left;
    ans->right = tree->right;

    if (tree->value != NULL) {
      ans->value = make_token(csound, tree->value->lexeme, NULL);
      ans->value->type = tree->value->type;
      ans->value->value = tree->value->value;
      ans->value->fvalue = tree->value->fvalue;
      ans->value->optype = csoundParserStrdup(csound, tree->value->optype);
      ans->value->first_column = tree->value->first_column;
      ans->value->last_column = tree->value->last_column;
    } else {
      ans->value = NULL;
    }

    ans->next = NULL;
    ans->len = tree->len;
    ans->rate = tree->rate;
    ans->line = tree->line;
    ans->locn  = tree->locn;
    ans->markup = NULL;
  }
  return ans;
}

TREE* make_node(CSOUND *csound, int32_t line, uint64_t locn, int32_t type,
                TREE* left, TREE* right)
{
  TREE *ans;
  ans = (TREE*)csoundParserOwn(csound, csound->Calloc(csound, sizeof(TREE)));
  if (UNLIKELY(ans==NULL)) {
   if(csoundGetDebug(csound) & DEBUG_SEMANTICS)
    csound->Message(csound, Str("Out of memory\n"));
   exit(1);
  }
  ans->type = type;
  ans->left = left;
  ans->right = right;
  ans->value = NULL;          /* New code -- JPff */
  ans->next = NULL;
  ans->len = 2;
  ans->rate = -1;
  ans->line = line;
  ans->locn  = locn;
  ans->markup = NULL;
  return ans;
}

TREE* make_leaf(CSOUND *csound, int32_t line, uint64_t locn, int32_t type,
                ORCTOKEN *v)
{
  TREE *ans;
  ans = (TREE*)csoundParserOwn(csound, csound->Calloc(csound, sizeof(TREE)));
  if (UNLIKELY(ans==NULL)) {
   if(csoundGetDebug(csound) & DEBUG_SEMANTICS)
    csoundMessage(csound, Str("Out of memory\n"));
   exit(1);
  }
  ans->type = type;
  ans->left = NULL;
  ans->right = NULL;
  ans->next = NULL;
  ans->len = 0;
  ans->rate = -1;
  ans->value = v;
  ans->line = line;
  ans->locn  = locn;
  ans->markup = NULL;
  if(csoundGetDebug(csound) & DEBUG_SEMANTICS)
   csoundMessage(csound, "...csound_orc_semantics(%d) line = %d\n",
                   __LINE__, line);
  return ans;
}

TREE* make_opcall_from_func_start(CSOUND *csound, int32_t line, uint64_t locn,
                                  int32_t type, TREE* left, TREE* right) {
  TREE* firstArg = left->right;
  TREE* first = right;
  TREE* rest = right->next;

  right->next = NULL;
  TREE* operatorNode = make_node(csound, line, locn, type, firstArg, first);
  operatorNode->next = rest;
  left->right = operatorNode;

  return left;
}

typedef struct {
  const void **slots;
  size_t capacity;
  size_t count;
} TREE_PTR_SET;

static size_t tree_ptr_hash(const void *ptr)
{
  uintptr_t h = (uintptr_t)ptr >> 3;
  h ^= h >> 16;
  h *= (uintptr_t)0x45d9f3bu;
  h ^= h >> 16;
  return (size_t)h;
}

static int32_t tree_ptr_set_insert(CSOUND *csound, TREE_PTR_SET *set,
                                   const void *ptr)
{
  if (ptr == NULL) {
    return 0;
  }
  if (set->slots == NULL || (set->count + 1) * 10 >= set->capacity * 7) {
    size_t newCap = (set->capacity == 0) ? 64 : set->capacity * 2;
    const void **newSlots =
        (const void **)csound->Calloc(csound, newCap * sizeof(const void *));
    if (UNLIKELY(newSlots == NULL)) {
      return 0;
    }
    for (size_t i = 0; i < set->capacity; i++) {
      const void *existing = set->slots[i];
      if (existing != NULL) {
        size_t idx = tree_ptr_hash(existing) & (newCap - 1);
        while (newSlots[idx] != NULL) {
          idx = (idx + 1) & (newCap - 1);
        }
        newSlots[idx] = existing;
      }
    }
    csound->Free(csound, set->slots);
    set->slots = newSlots;
    set->capacity = newCap;
  }
  size_t mask = set->capacity - 1;
  size_t idx = tree_ptr_hash(ptr) & mask;
  while (set->slots[idx] != NULL) {
    if (set->slots[idx] == ptr) {
      return 0;
    }
    idx = (idx + 1) & mask;
  }
  set->slots[idx] = ptr;
  set->count++;
  return 1;
}

static void tree_ptr_set_free(CSOUND *csound, TREE_PTR_SET *set)
{
  if (set->slots != NULL) {
    csound->Free(csound, set->slots);
    set->slots = NULL;
  }
  set->capacity = 0;
  set->count = 0;
}

static void delete_tree(CSOUND *csound, TREE **l, TREE_PTR_SET *seen)
{
  TREE *tree = *l;
  while (tree != NULL) {
    if (!tree_ptr_set_insert(csound, seen, tree)) {
      break;
    }
    TREE *left = tree->left;
    TREE *right = tree->right;
    TREE *next = tree->next;
    if (tree->value != NULL && tree_ptr_set_insert(csound, seen, tree->value)) {
      if (tree->value->lexeme != NULL) {
        csound->Free(csound, tree->value->lexeme);
        tree->value->lexeme = NULL;
      }
      if (tree->value->optype != NULL) {
        csound->Free(csound, tree->value->optype);
        tree->value->optype = NULL;
      }
      csound->Free(csound, tree->value);
      tree->value = NULL;
    }
    delete_tree(csound, &left, seen);
    delete_tree(csound, &right, seen);
    csound->Free(csound, tree);
    tree = next;
  }
  *l = NULL;
}

void csoundDeleteTree(CSOUND *csound, TREE *tree)
{
  if (tree != NULL && tree->type == 0 && tree->value == NULL) {
    TYPE_TABLE *types = tree->markup;
    for (TREE *node = tree->next; node != NULL; node = node->next) {
      if ((node->type == INSTR_TOKEN || node->type == UDO_TOKEN ||
           node->type == T_DECLARE) && node->markup != NULL) {
        csoundFreeParserVarPool(csound, node->markup);
      }
    }
    if (types != NULL) {
      release_provisional_structs(csound, &types->retainedStructs);
      release_provisional_instrs(csound, &types->retainedInstrs);
      if (types->module == NULL)
        csoundFreeParserVarPool(csound, types->globalPool);
      else
        csoundDiscardModuleUpdate(csound, types->module);
      csoundFreeParserVarPool(csound, types->instr0LocalPool);
      cs_cons_free_complete(csound, types->labelList);
      csound->Free(csound, types);
    }
  }
  TREE_PTR_SET seen = {NULL, 0, 0};
  delete_tree(csound, &tree, &seen);
  tree_ptr_set_free(csound, &seen);
}


/* DEBUGGING FUNCTIONS */
enum {TREE_NONE, TREE_LEFT, TREE_RIGHT, TREE_NEXT};
static void print_tree_xml(CSOUND *csound, TREE *l, int32_t n, int32_t which)
{
  int32_t i;
  char *child[4] = {"", "left", "right", "next"};
  if (l==NULL) {
    return;
  }
  for (i=0; i<n; i++) {
    csound->Message(csound, " ");
  }

  csound->Message(csound,
                  "<tree%s addresses=\"(%p : %p)\" type=\"%d\" ",
                  child[which],l, l->value, l->type);

  switch (l->type) {
  case ',':
  case '?':
  case ':':
  case '!':
  case '+':
  case '-':
  case '*':
  case '/':
  case '%':
  case '^':
  case '(':
  case ')':
  case '|':
  case '&':
  case '#':
  case '~':
    csound->Message(csound,"name=\"%c\"", l->type); break;
  case T_ASSIGNMENT:
    csound->Message(csound,"name=\"T_ASSIGNMENT\""); break;
  case NEWLINE:
    csound->Message(csound,"name=\"NEWLINE\""); break;
  case S_NEQ:
    csound->Message(csound,"name=\"S_NEQ\""); break;
  case S_AND:
    csound->Message(csound,"name=\"S_AND\""); break;
  case S_OR:
    csound->Message(csound,"name=\"S_OR\""); break;
  case S_LT:
    csound->Message(csound,"name=\"S_LT\""); break;
  case S_LE:
    csound->Message(csound,"name=\"S_LE\""); break;
  case S_EQ:
    csound->Message(csound,"name=\"S_EQ\""); break;
  case S_UNOT:
    csound->Message(csound,"name=\"S_UNOT\""); break;
  case S_GT:
    csound->Message(csound,"name=\"S_GT\""); break;
  case S_GE:
    csound->Message(csound,"name=\"S_GE\""); break;
  case S_BITSHIFT_RIGHT:
    csound->Message(csound,"name=\"S_BITSHIFT_RIGHT\""); break;
  case S_BITSHIFT_LEFT:
    csound->Message(csound,"name=\"S_BITSHIFT_LEFT\""); break;
  case LABEL_TOKEN:
    csound->Message(csound,"name=\"LABEL_TOKEN\" label=\"%s\"",
                    l->value->lexeme); break;
  case IF_TOKEN:
    csound->Message(csound,"name=\"IF_TOKEN\""); break;
  case THEN_TOKEN:
    csound->Message(csound,"name=\"THEN_TOKEN\""); break;
  case ITHEN_TOKEN:
    csound->Message(csound,"name=\"ITHEN_TOKEN\""); break;
  case KTHEN_TOKEN:
    csound->Message(csound,"name=\"KTHEN_TOKEN\""); break;
  case ELSEIF_TOKEN:
    csound->Message(csound,"name=\"ELSEIF_TOKEN\""); break;
  case ELSE_TOKEN:
    csound->Message(csound,"name=\"ELSE_TOKEN\""); break;
  case UNTIL_TOKEN:
    csound->Message(csound,"name=\"UNTIL_TOKEN\""); break;
  case WHILE_TOKEN:
    csound->Message(csound,"name=\"WHILE_TOKEN\""); break;
  case DO_TOKEN:
    csound->Message(csound,"name=\"DO_TOKEN\""); break;
  case OD_TOKEN:
    csound->Message(csound,"name=\"OD_TOKEN\""); break;
  case GOTO_TOKEN:
    csound->Message(csound,"name=\"GOTO_TOKEN\""); break;
  case IGOTO_TOKEN:
    csound->Message(csound,"name=\"IGOTO_TOKEN\""); break;
  case KGOTO_TOKEN:
    csound->Message(csound,"name=\"KGOTO_TOKEN\""); break;
  case INSTR_TOKEN:
    csound->Message(csound,"name=\"INSTR_TOKEN\""); break;
  case STRING_TOKEN:
    csound->Message(csound,"name=\"T_STRCONST\" str=\"%s\"",
                    l->value->lexeme); break;
  case T_IDENT:
    csound->Message(csound,"name=\"T_IDENT\" varname=\"%s\"",
                    l->value->lexeme); break;
  case T_OPCALL:
    if (l->left && l->left->value)
      csound->Message(csound,"name=\"T_OPCALL\" varname=\"%s\"",
                      l->left->value->lexeme);
    else
       csound->Message(csound,"name=\"T_OPCALL\" varname=\"%s\"",
                       l->value->lexeme);
    break;
  case T_DECLARE:
    csound->Message(csound,"name=\"T_DECLARE\" declvar=\"%s\"",
                    l->value->lexeme); break;
  case T_ARRAY:
    csound->Message(csound,"name=\"T_ARRAY\""); break;

  case T_ARRAY_IDENT:
    csound->Message(csound,"name=\"T_ARRAY_IDENT\" varname=\"%s\"",
                    l->value->lexeme); break;

  case INTEGER_TOKEN:
    csound->Message(csound,"name=\"INTEGER_TOKEN\" value=\"%d\"",
                    l->value->value); break;
  case NUMBER_TOKEN:
    csound->Message(csound,"name=\"NUMBER_TOKEN\" value=\"%f\"",
                    l->value->fvalue); break;
  case T_FUNCTION:
    csound->Message(csound,"name=\"T_FUNCTION\" fname=\"%s\"",
                    l->value->lexeme); break;
  case S_UMINUS:
    csound->Message(csound,"name=\"S_UMINUS\""); break;
  case S_UPLUS:
    csound->Message(csound,"name=\"S_UPLUS\""); break;

  case UDO_TOKEN:
    csound->Message(csound,"name=\"UDO_TOKEN\""); break;
  case UDO_ANS_TOKEN:
    csound->Message(csound,"name=\"UDO_ANS_TOKEN\" signature=\"%s\"",
                    l->value->lexeme); break;
  case UDO_ARGS_TOKEN:
    csound->Message(csound,"name=\"UDO_ARGS_TOKEN\" signature=\"%s\"",
                    l->value->lexeme); break;
  case S_ADDIN:
    csound->Message(csound,"name=\"##addin\""); break;
    break;
  case S_SUBIN:
    csound->Message(csound,"name=\"##subin\""); break;
    break;
  case S_DIVIN:
    csound->Message(csound,"name=\"##divin\""); break;
    break;
  case S_MULIN:
    csound->Message(csound,"name=\"##mulin\""); break;
    break;
  case '[':
    csound->Message(csound,"name=\"[\""); break;
  default:
    csound->Message(csound,"name=\"unknown(%d)\"", l->type);
  }

  csound->Message(csound, " loc=\"%d:%s\">\n",
                  l->line, csound->filedir[(l->locn)&0xff]);

  print_tree_xml(csound, l->left,n+1, TREE_LEFT);
  print_tree_xml(csound, l->right,n+1, TREE_RIGHT);

  for (i=0; i<n; i++) {
    csound->Message(csound, " ");
  }

  csound->Message(csound, "</tree%s>\n", child[which]);

  if (l->next != NULL) {
    print_tree_xml(csound, l->next, n, TREE_NEXT);
  }
}

void print_tree(CSOUND * csound, char* msg, TREE *l)
{
  if (msg)
    csound->Message(csound, "%s", msg);
  else
    csound->Message(csound, "Printing Tree\n");
  csound->Message(csound, "<ast>\n");
  print_tree_xml(csound, l, 0, TREE_NONE);
  csound->Message(csound, "</ast>\n");
}

void handle_optional_args(CSOUND *csound, TREE *l)
{
  if (l == NULL || l->type == LABEL_TOKEN) return;
  {

    OENTRY *ep = (OENTRY*)l->markup;
    int32_t nreqd = 0;
    int32_t incnt = tree_arg_list_count(l->right);
    TREE * temp;
    char** inArgParts = NULL;

    if (UNLIKELY(ep==NULL)) { /* **** FIXME **** */
      csoundErrorMsg(csound,
                     Str("THIS SHOULD NOT HAPPEN -- ep NULL"
                     " csound_orc-semantics(%d)\n"),
                     __LINE__);
    }
    if (ep->intypes != NULL) {
      nreqd = args_required(ep->intypes);
      inArgParts = split_args(csound, ep->intypes);
    }

    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_SEMANTICS)) {
      csound->Message(csound, "Handling Optional Args for opcode %s, %d, %d",
                      ep->opname, incnt, nreqd);
      csound->Message(csound, "ep->intypes = >%s<\n", ep->intypes);
    }
    if (incnt < nreqd) {         /*  or set defaults: */
      do {
        switch (*inArgParts[incnt]) {
        case 'O':             /* Will this work?  Doubtful code.... */
        case 'o':
          temp = make_leaf(csound, l->line, l->locn, INTEGER_TOKEN,
                           make_int(csound, "0", NULL));
          temp->markup = &SYNTHESIZED_ARG;
          l->right = tree_append(l->right, temp);
          break;
        case 'P':
        case 'p':
          temp = make_leaf(csound, l->line, l->locn, INTEGER_TOKEN,
                           make_int(csound, "1", NULL));
          temp->markup = &SYNTHESIZED_ARG;
          l->right = tree_append(l->right, temp);
          break;
        case 'q':
          temp = make_leaf(csound, l->line, l->locn, INTEGER_TOKEN,
                           make_int(csound, "10", NULL));
          temp->markup = &SYNTHESIZED_ARG;
          l->right = tree_append(l->right, temp);
          break;

        case 'V':
        case 'v':
          temp = make_leaf(csound, l->line, l->locn, NUMBER_TOKEN,
                           make_num(csound, ".5", NULL));
          temp->markup = &SYNTHESIZED_ARG;
          l->right = tree_append(l->right, temp);
          break;
        case 'h':
          temp = make_leaf(csound, l->line, l->locn, INTEGER_TOKEN,
                           make_int(csound, "127", NULL));
          temp->markup = &SYNTHESIZED_ARG;
          l->right = tree_append(l->right, temp);
          break;
        case 'J':
        case 'j':
          temp = make_leaf(csound, l->line, l->locn, INTEGER_TOKEN,
                           make_int(csound, "-1", NULL));
          temp->markup = &SYNTHESIZED_ARG;
          l->right = tree_append(l->right, temp);
          break;
        case 'M':
        case 'N':
        case 'm':
        case 'W':
          nreqd--;
          break;
        default:
          synterr(csound,
                  Str("insufficient required arguments for opcode %s"
                      " on line %d:\n"),
                  ep->opname, l->line);
          do_baktrace(csound, l->locn);
        }
        incnt++;
      } while (incnt < nreqd);
    }
    if (inArgParts != NULL) {
      int32_t n;
      for (n=0; inArgParts[n] != NULL; n++) {
        csound->Free(csound, inArgParts[n]);
      }
      csound->Free(csound, inArgParts);
    }
  }
}


typedef struct provisional_instr_entry {
  char *name;
  CS_VARIABLE *var;
  int32_t refCount;
  struct provisional_instr_entry *next;
} PROVISIONAL_INSTR_ENTRY;

CS_VARIABLE *find_provisional_instr_var(CSOUND *csound, const char *name) {
  PROVISIONAL_INSTR_ENTRY *entry;
  if (csound == NULL || name == NULL) {
    return NULL;
  }
  for (entry = csound->provisionalInstrs; entry != NULL; entry = entry->next) {
    if (entry->name != NULL && strcmp(entry->name, name) == 0) {
      return entry->var;
    }
  }
  return NULL;
}

void retain_parsed_provisional_instrs(CSOUND *csound, TREE *astTree,
                                      TYPE_TABLE *typeTable) {
  TREE *node;
  if (csound == NULL || typeTable == NULL || typeTable->globalPool == NULL) {
    return;
  }
  if (typeTable->module != NULL && csoundModuleOwner(typeTable->module) !=
      csoundGetModuleState(csound)->root_module) {
    return;
  }
  for (node = astTree; node != NULL; node = node->next) {
    TREE *id;
    if (node->type != INSTR_TOKEN) {
      continue;
    }
    for (id = node->left; id != NULL; id = id->next) {
      TREE *target = (id->left != NULL) ? id->left : id;
      const char *varname;
      CS_VARIABLE *staged;
      PROVISIONAL_INSTR_ENTRY *entry = NULL;
      int32_t alreadyRetained = 0;
      CONS_CELL *cell;

      if ((target->type != T_IDENT && target->type != T_PLUS_IDENT) ||
          target->value == NULL || target->value->lexeme == NULL) {
        continue;
      }
      varname = target->value->lexeme;
      staged = csoundFindVariableWithName(csound, typeTable->globalPool,
                                          varname);
      if (staged == NULL || staged->varType != &CS_VAR_TYPE_INSTR) {
        continue;
      }
      for (entry = csound->provisionalInstrs; entry != NULL; entry = entry->next) {
        if (entry->name != NULL && strcmp(entry->name, varname) == 0) {
          break;
        }
      }
      if (entry != NULL) {
        for (cell = typeTable->retainedInstrs; cell != NULL; cell = cell->next) {
          if (cell->value == entry) {
            alreadyRetained = 1;
            break;
          }
        }
        if (alreadyRetained) {
          continue;
        }
      } else {
        entry = (PROVISIONAL_INSTR_ENTRY *)csound->Calloc(csound, sizeof(*entry));
        if (entry == NULL) {
          continue;
        }
        entry->name = csoundStrdup(csound, (char *)varname);
        entry->var = csoundCreateVariable(csound, csound->typePool,
                                          &CS_VAR_TYPE_INSTR,
                                          (char *)varname, NULL);
        if (entry->name == NULL || entry->var == NULL) {
          if (entry->var != NULL) {
            csound->Free(csound, entry->var->varName);
            csound->Free(csound, entry->var);
          }
          csound->Free(csound, entry->name);
          csound->Free(csound, entry);
          continue;
        }
        entry->next = csound->provisionalInstrs;
        csound->provisionalInstrs = entry;
      }
      entry->refCount++;
      typeTable->retainedInstrs = cs_cons(csound, entry, typeTable->retainedInstrs);
    }
  }
}

void release_provisional_instrs(CSOUND *csound, CONS_CELL **retainedInstrs) {
  CONS_CELL *cell;
  if (csound == NULL || retainedInstrs == NULL || *retainedInstrs == NULL) {
    return;
  }
  for (cell = *retainedInstrs; cell != NULL; cell = cell->next) {
    PROVISIONAL_INSTR_ENTRY *target = (PROVISIONAL_INSTR_ENTRY *)cell->value;
    PROVISIONAL_INSTR_ENTRY **link = &csound->provisionalInstrs;
    while (*link != NULL) {
      PROVISIONAL_INSTR_ENTRY *entry = *link;
      if (entry == target) {
        entry->refCount--;
        if (entry->refCount <= 0) {
          *link = entry->next;
          if (entry->var != NULL) {
            csound->Free(csound, entry->var->varName);
            csound->Free(csound, entry->var);
          }
          csound->Free(csound, entry->name);
          csound->Free(csound, entry);
        }
        break;
      }
      link = &entry->next;
    }
  }
  cs_cons_free(csound, *retainedInstrs);
  *retainedInstrs = NULL;
}

void stage_instr_variables(CSOUND *csound, TREE *astTree, TYPE_TABLE *typeTable) {
  /* Stage named instrument references into the parser's globalPool so a failed
     parse or compile never leaks InstrDef entries into csound->engineState. */
  TREE *node;
  if (csound == NULL || typeTable == NULL || typeTable->globalPool == NULL) {
    return;
  }
  for (node = astTree; node != NULL; node = node->next) {
    TREE *id;
    if (node->type != INSTR_TOKEN) {
      continue;
    }
    if (typeTable->firstInstrument == NULL)
      typeTable->firstInstrument = node;
    for (id = node->left; id != NULL; id = id->next) {
      TREE *target = (id->left != NULL) ? id->left : id;
      char *varname;
      CS_VARIABLE *existing;
      CS_VARIABLE *var;
      if ((target->type != T_IDENT && target->type != T_PLUS_IDENT) ||
          target->value == NULL || target->value->lexeme == NULL) {
        continue;
      }
      varname = target->value->lexeme;
      if (cs_hash_table_get(csound, typeTable->globalPool->table, varname) != NULL) {
        continue;
      }
      existing = typeTable->module == NULL ||
          csoundModuleOwner(typeTable->module) == csoundGetModuleState(csound)->root_module
        ? csoundFindVariableWithName(csound, csound->engineState.varPool, varname)
        : NULL;
      if (existing != NULL && existing->varType != &CS_VAR_TYPE_OPCODEREF) {
        continue;
      }
      var = csoundCreateVariable(csound, csound->typePool,
                                 &CS_VAR_TYPE_INSTR, varname, NULL);
      if (var == NULL ||
          csoundAddVariable(csound, typeTable->globalPool, var) != 0) {
        csound->Warning(csound, Str("Could not add instrument ref %s\n"),
                        varname);
      }
    }
  }
}
