/*
  csound_orc_expressions.c:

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
#include "opcode.h"
#include "csound_orc.h"
#include "csound_orc_expressions.h"
#include "csound_type_system.h"
#include "csound_orc_semantics.h"
#include "csound_standard_types.h"
#include "csound_orc_compile.h"
#include <inttypes.h>


ORCTOKEN *make_token(CSOUND *, char *, void *);
ORCTOKEN *make_label(CSOUND *, char *, void *);

static TREE *create_boolean_expression(CSOUND*, TREE*, int32_t,  uint64_t,
                                       TYPE_TABLE*, int32_t);
static int32_t boolean_expression_is_init_rate(CSOUND*, TREE*, TYPE_TABLE*);
static TREE *create_expression(CSOUND *, TREE *, int32_t,  uint64_t,
                               TYPE_TABLE*, int32_t);
static int32_t struct_expr_has_array_root(TREE* structExpr);
static int32_t array_has_k_rate_index(CSOUND* csound, TREE* indexExpr,
                                      TYPE_TABLE* typeTable);
TREE* expand_struct_array_member_read(CSOUND* csound,
                                      TREE* structExpr,
                                      int32_t line,
                                      uint64_t locn,
                                      TYPE_TABLE* typeTable,
                                      int32_t initContext);
static TREE *create_synthetic_label(CSOUND *csound, int32 count);

static int32_t opcode_uses_expression_types_only(const char* name)
{
  return name != NULL &&
    (!strcmp(name, "printtype") || !strcmp(name, "print_type") ||
     !strcmp(name, "typeof") || !strcmp(name, "typecheck"));
}

int32_t opcode_is_init_only_value_consumer(const OENTRY *entry,
                                            const struct udo_rates *rates)
{
  const char* name;

  if (entry == NULL || entry->init == NULL || entry->opname == NULL) {
    return 0;
  }
  name = entry->opname;
  /* xout wires UDO outputs; type-only opcodes inspect metadata. */
  if (!strcmp(name, "xout") || opcode_uses_expression_types_only(name)) {
    return 0;
  }
  /* A two-phase opcode may use init only for setup. Keep its expressions in
     performance context so k-indexed reads follow the array rate contract. */
  return !entry_performs(rates, entry);
}

static TREE* tree_tail(TREE* node) {
  TREE* t = node;
  if (t == NULL) {
    return NULL;
  }
  while (t->next != NULL) {
    t = t->next;
  }
  return t;
}

/* Append node to the end of head's sibling (->next) list and return
   the (possibly new) head; either argument may be NULL.  Walks the
   list from head on every call, so for a chain of consecutive appends
   prefer tree_append_at() with a saved tail cursor. */
TREE* tree_append(TREE *head, TREE *node) {
  if (node == NULL) {
    return head;
  }
  TREE *tail = tree_tail(head);
  if (tail == NULL) {
    return node;
  }
  tail->next = node;
  return head;
}

/* Attach node at a known tail and return the new tail.  Unlike
   tree_append() this never re-walks the list from its head, so a chain
   of consecutive appends stays O(total length): keep the returned tail
   and feed it to the next call. */
static TREE* tree_append_at(TREE *tail, TREE *node) {
  tail->next = node;
  return tree_tail(node);
}

char *remove_type_quoting(CSOUND *csound, const char *outype) {
     char *type, c;
     int32_t n = 0, i = 0;
     type = csound->Calloc(csound, strlen(outype) + 1);
     // remove any : or ; leftover in typename
     do  {
         c = outype[n++];
         if(c == ':' || c == ';') continue;
         type[i++] = c;
      } while (c);
     return type;
}

static int32_t find_brace(char *s) {
  while(*s != '\0') {
    if(*s++ == '[') return 1;
  }
  return 0;
}

static char *create_out_arg(CSOUND *csound, char* outype, int32_t argCount,
                     TYPE_TABLE* typeTable)
{
  char* s = (char *)csound->Malloc(csound, 256);
  if (strlen(outype) == 1) {
    switch(*outype) {
    case 'a': snprintf(s, 16, "#a%d", argCount); break;
    case 'K':
    case 'k': snprintf(s, 16, "#k%d", argCount); break;
    case 'B': snprintf(s, 16, "#B%d", argCount); break;
    case 'b': snprintf(s, 16, "#b%d", argCount); break;
    case 'f': snprintf(s, 16, "#f%d", argCount); break;
    case 't': snprintf(s, 16, "#k%d", argCount); break;
    case 'S': snprintf(s, 16, "#S%d", argCount); break;
    case '[': snprintf(s, 16, "#%c%d[]", outype[1], argCount);
      break;
    default:  snprintf(s, 16, "#i%d", argCount); break;
    }
    add_arg(csound, s, NULL, typeTable, NULL);
  } else {
     // VL 15.10.24
     // at this point new types defined with string type names
     // still have : prepended and ; appended to name
     // we need to remove these for the type system to recognise the type
    char *type = remove_type_quoting(csound, outype);
    if (find_brace(type)) {
      int32_t dims = 0;
      char *baseType = NULL;
      if (*type == '[') { // [type] or [[type] (internal array encoding)
        const char *p = type;
        while (*p == '[') {
          dims++;
          p++;
        }
        size_t baseLen = strlen(p);
        int32_t closing = 0;
        while (baseLen > 0 && closing < dims && p[baseLen - 1] == ']') {
          baseLen--;
          closing++;
        }
        baseType = (baseLen > 0) ? cs_strndup(csound, p, baseLen)
                                 : csoundParserStrdup(csound, type);
      } else { // type[] or type[][] (external array encoding)
        size_t typeLen = strlen(type);
        while (typeLen >= 2 && type[typeLen - 2] == '[' &&
               type[typeLen - 1] == ']') {
          dims++;
          typeLen -= 2;
        }
        baseType = (typeLen > 0) ? cs_strndup(csound, type, typeLen)
                                 : csoundParserStrdup(csound, type);
      }
      if (dims <= 0) {
        dims = 1;
      }
      int written = snprintf(s, 256, "#%s%d", baseType, argCount);
      if (written > 0 && written < 256) {
        size_t pos = (size_t)written;
        for (int32_t d = 0; d < dims && pos + 2 < 256; d++) {
          s[pos++] = '[';
          s[pos++] = ']';
        }
        s[pos] = '\0';
      }
      add_array_arg(csound, s, baseType, dims, typeTable);
      csound->Free(csound, baseType);
    }
    else {
      snprintf(s, 256, "#%s%d", type, argCount);
      add_arg(csound, s, type, typeTable, NULL);
    }
    csound->Free(csound, type);
  }
  return s;
}

/**
 * Handles expression opcode type, appending to passed in opname
 * returns outarg type
 */
static char * get_boolean_arg(CSOUND *csound, TYPE_TABLE* typeTable, int32_t type)
{
  char* s = (char *)csound->Malloc(csound, 8);
  snprintf(s, 8, "#%c%d", type?'B':'b', typeTable->localPool->synthArgCount++);
  return s;
}

static TREE *create_empty_token(CSOUND *csound)
{
  TREE *ans;
  ans = (TREE*)csoundParserOwn(csound, csound->Malloc(csound, sizeof(TREE)));
  if (UNLIKELY(ans==NULL)) {
    csound->ErrorMsg(csound, "%s\n", Str("Out of memory"));
    csound->LongJmp(csound, 1);
    return NULL;
  }
  ans->type = -1;
  ans->left = NULL;
  ans->right = NULL;
  ans->next = NULL;
  ans->len = 0;
  ans->rate = -1;
  ans->line = 0;
  ans->locn  = 0;
  ans->value = NULL;
  ans->markup = NULL;
  return ans;
}

static TREE *create_unary_token(CSOUND *csound, char *sym)
{
  TREE *ans;
  ans = (TREE*)csoundParserOwn(csound, csound->Malloc(csound, sizeof(TREE)));
  if (UNLIKELY(ans==NULL)) {
    csound->ErrorMsg(csound, "%s\n", Str("Out of memory"));
    csound->LongJmp(csound, 1);
    return NULL;
  }
  ans->type = INTEGER_TOKEN;
  ans->left = NULL;
  ans->right = NULL;
  ans->next = NULL;
  ans->len = 0;
  ans->rate = -1;
  ans->markup = NULL;
  ans->value = make_int(csound, sym, NULL);
  return ans;
}

// also used in csound_orc_semantics.c
TREE * create_opcode_token(CSOUND *csound, char* op)
{
  TREE *ans = create_empty_token(csound);
  ans->type = T_OPCALL;
  ans->value = make_token(csound, op, NULL);
  ans->value->type = T_OPCALL;
  return ans;
}

static TREE * create_ans_token(CSOUND *csound, char* var)
{
  TREE *ans = create_empty_token(csound);
  ans->type = T_IDENT;
  ans->value = make_token(csound, var, NULL);
  ans->value->type = ans->type;
  return ans;

}

static TREE * create_goto_token(CSOUND *csound, char * booleanVar,
                                TREE * gotoNode, int32_t type, int32_t inZero)
{
  char* op = (char *)csound->Malloc(csound, 8); /* Unchecked */
  TREE *opTree, *bVar;

  switch(gotoNode->type) {
  case KGOTO_TOKEN:
    strNcpy(op, "ckgoto", 8);
    break;
  case IGOTO_TOKEN:
    strNcpy(op, "cigoto", 8);
    break;
  case ITHEN_TOKEN:
    // *** yi ***
  icase:
    strNcpy(op, "cingoto", 8);
    break;
  case THEN_TOKEN:
    // *** yi ***
    if (inZero) goto icase;
    /* fall through */
  case KTHEN_TOKEN:
    strNcpy(op, "cngoto", 8);
    break;
  default:
    switch (type) {
    case 1: strNcpy(op, "ckgoto", 8); break;
    case 0x8001: strNcpy(op, "cnkgoto", 8); break;
    case 0: strNcpy(op, "cggoto", 8); break;
    case 0x8000:
      // *** yi ***
      strNcpy(op, inZero ? "cingoto" : "cngoto", 8);
      break;
    default: printf("Whooops %d\n", type);
    }
  }

  opTree = create_opcode_token(csound, op);
  bVar = create_empty_token(csound);
  bVar->type = T_IDENT;
  bVar->value = make_token(csound, booleanVar, NULL);
  bVar->value->type = bVar->type;

  opTree->left = NULL;
  opTree->right = bVar;
  opTree->right->next = gotoNode->right;
  csound->Free(csound, op);
  return opTree;
}

/* THIS PROBABLY NEEDS TO CHANGE TO RETURN DIFFERENT GOTO
   TYPES LIKE IGOTO, ETC */
static TREE *create_simple_goto_token(CSOUND *csound, TREE *label, int32_t type,
                                      int32_t inZero)
{
  char* op = (char *)csound->Calloc(csound, 6);
  TREE * opTree;
  char *gt[3] = {"kgoto", "igoto", "goto"};
  if (inZero && type == 2) type = 1;
  strNcpy(op, gt[type],6);       /* kgoto, igoto, goto ?? */
  opTree = create_opcode_token(csound, op);
  opTree->left = NULL;
  opTree->right = label;
  csound->Free(csound, op);
  return opTree;
}

/* Returns true if passed in TREE node is a numerical expression */
int32_t is_expression_node(TREE *node)
{
  if (node == NULL) {
    return 0;
  }

  switch(node->type) {
  case '+':
  case '-':
  case '*':
  case '/':
  case '%':
  case '^':
  case T_FUNCTION:
  case S_UMINUS:
  case S_UPLUS:
  case '|':
  case '&':
  case S_BITSHIFT_RIGHT:
  case S_BITSHIFT_LEFT:
  case '#':
  case '~':
  case '?':
  case T_ARRAY:
    return 1;
  }
  return 0;
}

/* Returns if passed in TREE node is a boolean expression */
int32_t is_boolean_expression_node(TREE *node)
{
  if (node == NULL) {
    return 0;
  }

  switch(node->type) {
  case S_EQ:
  case S_NEQ:
  case S_GE:
  case S_LE:
  case S_GT:
  case S_LT:
  case S_AND:
  case S_OR:
  case S_UNOT:
    return 1;
  }
  return 0;
}

/* Puts a condition's statements on the chain at *anchor, and returns the
   boolean they leave. create_boolean_expression returns a name, true or
   false as it is: that is the boolean, and not a statement, so it stays off
   the chain. */
static TREE *append_condition(TREE **anchor, TREE *nodes)
{
  if (nodes->type == T_IDENT) {
    return nodes;
  }
  *anchor = tree_append(*anchor, nodes);
  return tree_tail(nodes)->left;
}

/* Whether the jumps on a condition run at performance, as its type says: a b
   is read at init, and a B, or the #k a boolean ternary leaves when it
   selects at performance, is not. A name in global code, which has no
   performance, takes init jumps. */
static int32_t condition_is_perf_rate(CSOUND *csound, TREE *nodes,
                                      TREE *condition, TYPE_TABLE *typeTable)
{
  if (nodes->type == T_IDENT) {
    return typeTable->localPool != typeTable->instr0LocalPool &&
      !boolean_expression_is_init_rate(csound, condition, typeTable);
  }
  return !boolean_expression_is_init_rate(csound, condition, typeTable);
}

static TREE *create_cond_expression(CSOUND *csound,
                                    TREE *root, int32_t line, uint64_t locn,
                                    TYPE_TABLE* typeTable,
                                    int32_t initContext)
{
  TREE *anchor = NULL, *last = NULL, *condition;
  int32 ln1 = next_label(csound), ln2 = next_label(csound);
  TREE *L1 = create_synthetic_label(csound, ln1);
  TREE *L2 = create_synthetic_label(csound, ln2);
  TREE *b = create_boolean_expression(csound, root->left, line, locn,
                                      typeTable, initContext);
  TREE *c = root->right->left, *d = root->right->right;
  char *left, *right;
  int32_t type, perfRate, perfValues;
  TREE *xx;
  char *eq;

  if (b == NULL) {
    return NULL;
  }

  typeTable->labelList =
    csoundParserCons(csound,
            csoundParserStrdup(csound, L1->value->lexeme), typeTable->labelList);
  typeTable->labelList =
    csoundParserCons(csound,
            csoundParserStrdup(csound, L2->value->lexeme), typeTable->labelList);
  left = get_arg_type2(csound, c, typeTable);
  right  = get_arg_type2(csound, d, typeTable);
  if (left == NULL || right == NULL) {
    if (left != NULL) csound->Free(csound, left);
    if (right != NULL) csound->Free(csound, right);
    return NULL;
  }
  if (left[0]=='c') left[0] = 'i';
  if (right[0]=='c') right[0] = 'i';
  condition = append_condition(&anchor, b);

  if(condition == NULL) {
    csound->Message(csound,
                    Str("missing boolean expression in "
                    "conditional expression, line %d\n"), root->line-1);
    csound->Free(csound, left);
    csound->Free(csound, right);
    return NULL;
  }
  perfRate = condition_is_perf_rate(csound, b, condition, typeTable);
  /* a value that changes at performance, a B or an array read at a k index,
     selects there, as a k does, but global code has no performance, and
     selects at init. The values are read before they are expanded. */
  perfValues = typeTable->localPool != typeTable->instr0LocalPool &&
    (left[0]=='B' || right[0]=='B' ||
     tree_has_k_rate_array_index(csound, c, typeTable) ||
     tree_has_k_rate_array_index(csound, d, typeTable));

  if (left[0]=='S' || right[0]=='S') {
    type = (perfRate || perfValues) ? 2 : 1;
    /* Init-time selection must not put string copies in the perf chain. */
    eq = type == 2 ? "#=.S" : "strcpy";
  }
  else if (left[0] == 'a' && right[0] == 'a') {
    type = 0;
    eq = "=";
  }
  else if (left[0]=='a' || right[0]=='a') {
    csound->Warning(csound, Str("Unbanced rates in conditional expression\n"));
    csound->Free(csound, left);
    csound->Free(csound, right);
    return NULL;
  }
  else {
    type =
      (left[0]=='k' || right[0]=='k' || perfRate || perfValues) ?2 :   1;
    if (type==2) left[0] = right[0] = 'k';
    eq = "=";
  }

  last = create_opcode_token(csound, type==1?"cigoto":"ckgoto");
  anchor = tree_append(anchor, last);
  xx = create_empty_token(csound);
  xx->type = T_IDENT;
  xx->value = make_token(csound, condition->value->lexeme, NULL);
  xx->value->type = T_IDENT;
  last->left = NULL;
  last->right = xx;
  last->right->next = L1;
  last->line = line; root->locn = locn;
  // Need to get type of expression for newvariable
  {
    char *outArg = create_out_arg(csound, left,
                                  typeTable->localPool->synthArgCount++,
                                  typeTable);
    int32_t inZero = typeTable->localPool == typeTable->instr0LocalPool;
    csound->Free(csound, left);
    csound->Free(csound, right);
    {
      TREE *C = create_opcode_token(csound, eq);
      C->left = create_ans_token(csound, outArg); C->right = c;
      c = C;
    }
    {
      TREE *D = create_opcode_token(csound, eq);
      D->left = create_ans_token(csound, outArg); D->right = d;
      d = D;
    }
    /* last is the tail of the chain here; chain via tree_append_at so no
       node is walked twice */
    last = tree_append_at(last, d);
    last = tree_append_at(last, create_simple_goto_token(csound, L2,
                                                         type==2?0:type,
                                                         inZero));
    last = tree_append_at(last, create_synthetic_label(csound, ln1));
    last = tree_append_at(last, c);
    last = tree_append_at(last, create_synthetic_label(csound, ln2));
    last = tree_append_at(last, create_opcode_token(csound, eq));
    last->left = create_ans_token(csound, outArg);
    last->right = create_ans_token(csound, outArg);
    csound->Free(csound, outArg);
  }
  return anchor;
}

static char* create_out_arg_for_expression(CSOUND* csound, char* op, TREE* left,
                                           TREE* right, TYPE_TABLE* typeTable) {
  char* outType;
  char* outTypeInternal;
  char* outArg;

  OENTRIES* opentries = find_opcode2(csound, op);

  char* leftArgType = get_arg_string_from_tree(csound, left, typeTable);
  char* rightArgType = (right == NULL ? NULL
                       : get_arg_string_from_tree(csound, right, typeTable));
  char* argString = csound->Calloc(csound, 80);

  if (leftArgType == NULL || (right != NULL && rightArgType == NULL)) {
    csound->Free(csound, argString);
    csound->Free(csound, leftArgType);
    csound->Free(csound, rightArgType);
    csound->Free(csound, opentries);
    return NULL;
  }

  strNcpy(argString, leftArgType, 80);
  if (rightArgType != NULL)
    strlcat(argString, rightArgType, 80);

  outType = resolve_opcode_get_outarg(csound, opentries, argString);

  csound->Free(csound, argString);
  csound->Free(csound, leftArgType);
  csound->Free(csound, rightArgType);
  csound->Free(csound, opentries);

  if (outType == NULL) return NULL;

  outTypeInternal = convert_external_to_internal(csound, outType);
  outArg = create_out_arg(csound, outTypeInternal,
                          typeTable->localPool->synthArgCount++, typeTable);
  if (outTypeInternal != outType) {
    csound->Free(csound, outTypeInternal);
  }
  return outArg;
}

static TREE *expand_expression_arg_list(CSOUND *csound, TREE *current,
                                        TREE **anchor, int32_t line,
                                        uint64_t locn,
                                        TYPE_TABLE *typeTable,
                                        int32_t initContext)
{
  TREE *newArgList = NULL;
  TREE *newArgTail = NULL;
  TREE *anchorTail = tree_tail(*anchor);

  while (current != NULL) {
    TREE *expanded = NULL;
    TREE *newArg = current;
    TREE *next = current->next;

    current->next = NULL;
    if (current->type == STRUCT_EXPR && struct_expr_has_array_root(current)) {
      expanded = expand_struct_array_member_read(csound, current, line,
                                                 locn, typeTable,
                                                 initContext);
      if (expanded == NULL) {
        return NULL;
      }
    }
    else if (is_expression_node(current)) {
      expanded = create_expression(csound, current, line, locn, typeTable,
                                   initContext);
      if (expanded == NULL) {
        return NULL;
      }
    }

    if (expanded != NULL) {
      if (anchorTail == NULL) {
        *anchor = expanded;
        anchorTail = tree_tail(expanded);
      }
      else {
        anchorTail = tree_append_at(anchorTail, expanded);
      }
      newArg = create_ans_token(csound, anchorTail->left->value->lexeme);
    }
    if (newArgTail == NULL) {
      newArgList = newArg;
    }
    else {
      newArgTail->next = newArg;
    }
    newArgTail = newArg;
    current = next;
  }

  return newArgList;
}

/* An array member of a struct array's element read at a k index,
   fs[kIndex].flags, has no value at init, so an element of it is read in
   performance only: each i index is copied into a k, and the read takes
   its entry for k indices, as fs[kIndex].on does. */
static TREE *k_rate_indices(CSOUND *csound, TREE *indices, TREE **anchor,
                            int32_t line, uint64_t locn,
                            TYPE_TABLE *typeTable)
{
  TREE *list = NULL, *tail = NULL;

  while (indices != NULL) {
    TREE *index = indices;
    char *type = get_arg_type2(csound, index, typeTable);

    indices = indices->next;
    index->next = NULL;
    if (type == NULL) {
      return NULL;
    }
    if (type[0] != '\0' && type[1] == '\0' && strchr("icp", *type) != NULL) {
      char *name = create_out_arg(csound, "k",
                                  typeTable->localPool->synthArgCount++,
                                  typeTable);
      TREE *copy = create_opcode_token(csound, "=");
      copy->left = create_ans_token(csound, name);
      copy->right = index;
      copy->line = line;
      copy->locn = locn;
      *anchor = tree_append(*anchor, copy);
      index = create_ans_token(csound, name);
      csound->Free(csound, name);
    }
    csound->Free(csound, type);
    if (tail == NULL) {
      list = index;
    }
    else {
      tail->next = index;
    }
    tail = index;
  }
  return list;
}

/**
 * Create a chain of Opcode (OPTXT) text from the AST node given. Called from
 * create_opcode when an expression node has been found as an argument
 */
static TREE *create_expression(CSOUND *csound, TREE *root, int32_t line,
                               uint64_t locn,
                               TYPE_TABLE* typeTable,
                               int32_t initContext)
{
  char op[80], *outarg = NULL;
  TREE *anchor = NULL;
  TREE *expandedArgs;
  TREE *opTree;
  OENTRIES* opentries;
  CS_VARIABLE* var;
  int32_t childContext = initContext;
  OENTRY *indexEntry = NULL;
  int32_t memberReadAtKIndex = root->type == T_ARRAY &&
    root->left != NULL && root->left->type == STRUCT_EXPR &&
    tree_has_k_rate_array_index(csound, root->left, typeTable);

  /* HANDLE SUB EXPRESSIONS */
  if (root->type=='?') return create_cond_expression(csound, root, line,
                                                     locn, typeTable,
                                                     initContext);
  if (root->type == T_FUNCTION && root->value != NULL &&
      opcode_uses_expression_types_only(root->value->lexeme)) {
    childContext = 0;
  }
  if (root->type == T_ARRAY &&
      initContext &&
      array_has_k_rate_index(csound, root->right, typeTable)) {
    char* elementType = get_arg_type2(csound, root, typeTable);
    const CS_TYPE* elementCsType =
      elementType == NULL
        ? NULL
        : csoundGetTypeWithVarTypeName(csound->typePool, elementType);
    int32_t elementIsStruct =
      elementCsType != NULL && elementCsType->userDefinedType;

    if (elementType != NULL) {
      csound->Free(csound, elementType);
    }
    if (elementIsStruct) {
      synterr(csound,
              Str("struct array index must be i-rate during init; "
                  "convert the index explicitly, line %d\n"),
              line);
      return NULL;
    }
  }
  memset(op, 0, 80);
  if (root->left != NULL) {
    expandedArgs = expand_expression_arg_list(csound, root->left, &anchor,
                                              line, locn, typeTable,
                                              childContext);
    if (expandedArgs == NULL) {
      return NULL;
    }
    root->left = expandedArgs;
  }
  if (root->right != NULL) {
    expandedArgs = expand_expression_arg_list(csound, root->right, &anchor,
                                              line, locn, typeTable,
                                              childContext);
    if (expandedArgs == NULL) {
      return NULL;
    }
    root->right = expandedArgs;
  }
  /* a built-in array: a type with its own [] chooses its entries itself */
  if (memberReadAtKIndex && root->right != NULL &&
      root->left->value != NULL &&
      (var = find_var_from_pools(csound, root->left->value->lexeme,
                                 root->left->value->lexeme,
                                 typeTable)) != NULL &&
      (var->dimensions > 0 || var->varType == &CS_VAR_TYPE_ARRAY)) {
    root->right = k_rate_indices(csound, root->right, &anchor, line, locn,
                                 typeTable);
    if (root->right == NULL) {
      return NULL;
    }
  }

  switch(root->type) {
  case '+':
    strNcpy(op, "##add", 80);
    outarg = create_out_arg_for_expression(csound, op, root->left,
                                           root->right, typeTable);
    break;
  case '-':
    strNcpy(op, "##sub", 80);
    outarg = create_out_arg_for_expression(csound, op, root->left,
                                           root->right, typeTable);
    break;
  case '*':
    strNcpy(op, "##mul", 80);
    outarg = create_out_arg_for_expression(csound, op, root->left,
                                           root->right, typeTable);
    break;
  case '%':
    strNcpy(op, "##mod", 80);
    outarg = create_out_arg_for_expression(csound, op, root->left,
                                           root->right, typeTable);
    break;
  case '/':
    strNcpy(op, "##div", 80);
    outarg = create_out_arg_for_expression(csound, op, root->left,
                                           root->right, typeTable);
    break;
  case '^':
    strNcpy(op, "##pow", 80);
    outarg = create_out_arg_for_expression(csound, op, root->left,
                                           root->right, typeTable);
    break;
  case T_FUNCTION:
    {
      char *outtype, *outtype_internal;
      int32_t len = (int32_t) strlen(root->value->lexeme);
      strNcpy(op, root->value->lexeme, len+1);
      if (UNLIKELY(csoundGetDebug(csound) & DEBUG_EXPRESSIONS))
        csound->Message(csound, "Found OP: %s\n", op);

      opentries = find_called_opcodes(csound, root->value->lexeme, typeTable);
      if (UNLIKELY(opentries->count == 0)) {
        csound->Warning(csound,
                        Str("error: function %s not found, "
                            "line %d\n"),
                        root->value->lexeme, line);
        outtype = "i";
      }
      else {
        char* inArgTypes =
          get_arg_string_from_tree(csound, root->right, typeTable);
        if (root->right != NULL && inArgTypes == NULL) {
          csound->Free(csound, opentries);
          return NULL;
        }
        if (root->value->optype != NULL)
          outtype =
            check_annotated_type(csound, opentries, root->value->optype);
        /* if there are type annotations */
        else outtype =
               resolve_opcode_get_outarg(csound, opentries, inArgTypes);
        csound->Free(csound, inArgTypes);
      }

      csound->Free(csound, opentries);

      if (UNLIKELY(outtype == NULL)) {
        csound->Warning(csound,
                        Str("error: opcode %s with output type %s not found, "
                            "line %d\n"),
                        root->value->lexeme, root->value->optype, line);
        outtype = "i";
      }

      outtype_internal = convert_external_to_internal(csound, outtype);
      outarg = create_out_arg(csound, outtype_internal,
                              typeTable->localPool->synthArgCount++, typeTable);
      if (outtype_internal != outtype) {
        csound->Free(csound, outtype_internal);
      }

    }
    break;
  case S_UMINUS:
    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_EXPRESSIONS))
      csound->Message(csound, "HANDLING UNARY MINUS!");
    root->left = create_unary_token(csound, "-1");
    strNcpy(op, "##mul", 80);
    outarg = create_out_arg_for_expression(csound, op, root->left,
                                           root->right, typeTable);

    break;
   case S_UPLUS:
    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_EXPRESSIONS))
      csound->Message(csound, "HANDLING UNARY PLUS!");
    root->left = create_unary_token(csound, "1");
    strNcpy(op, "##mul", 80);
    outarg = create_out_arg_for_expression(csound, op, root->left,
                                           root->right, typeTable);
    break;

  case '|':
    strNcpy(op, "##or", 80);
    outarg = create_out_arg_for_expression(csound, op, root->left,
                                           root->right, typeTable);
    break;
  case '&':
    strNcpy(op, "##and", 80);
    outarg = create_out_arg_for_expression(csound, op, root->left,
                                           root->right, typeTable);
    break;
  case S_BITSHIFT_RIGHT:
    strNcpy(op, "##shr", 80);
    outarg = create_out_arg_for_expression(csound, op, root->left,
                                           root->right, typeTable);
    break;
  case S_BITSHIFT_LEFT:
    strNcpy(op, "##shl", 80);
    outarg = create_out_arg_for_expression(csound, op, root->left,
                                           root->right, typeTable);
    break;
  case '#':
    strNcpy(op, "##xor", 80);
    outarg = create_out_arg_for_expression(csound, op, root->left,
                                           root->right, typeTable);
    break;
  case '~':
    {
      strNcpy(op, "##not", 80);
      opentries = find_opcode2(csound, op);
      char* rightArgType = get_arg_string_from_tree(csound, root->right,
                                                    typeTable);

      if (rightArgType == NULL) {
        csound->Free(csound, opentries);
        return NULL;
      }

      char* outype = resolve_opcode_get_outarg(csound, opentries,
                                               rightArgType);
      csound->Free(csound, rightArgType);
      csound->Free(csound, opentries);

      if (outype == NULL) {
        return NULL;
      }

      outarg = create_out_arg(csound, outype,
                              typeTable->localPool->synthArgCount++, typeTable);

    }
    break;
  case T_ARRAY:
    {
      char* outype;
      int32_t hasKRateIndex =
        array_has_k_rate_index(csound, root->right, typeTable);
      int32_t initArrayRead =
        initContext && !hasKRateIndex;

      // Handle struct member access or other complex left expressions
      if (array_target_missing_lexeme(root)) {
        char* elementType = get_arg_type2(csound, root, typeTable);
        const CS_TYPE* elementCsType;
        if (elementType == NULL) {
          return NULL;
        }
        /* a b element read at a k index is a B, as below */
        if (hasKRateIndex && !strcmp(elementType, "b")) elementType[0] = 'B';

        elementCsType =
          csoundGetTypeWithVarTypeName(csound->typePool, elementType);
        if (elementCsType != NULL && elementCsType->userDefinedType) {
          strNcpy(op, "##array_get_struct", 80);
        }
        else {
          strNcpy(op, initArrayRead ? "##array_get_init" : "##array_get", 80);
        }

        // Use the element type directly (it's already the type of array[index])
        outarg = create_out_arg(csound, elementType,
                               typeTable->localPool->synthArgCount++, typeTable);
        csound->Free(csound, elementType);
        break;
      }

      char *varBaseName = root->left->value->lexeme;
      // search for the array variable in all pools
      var = find_var_from_pools(csound, varBaseName,
                                varBaseName, typeTable);
      if (var == NULL) {
        synterr(csound,
                Str("create_expression: unable to find array sub-type "
                    "for var %s line %d\n"),
                varBaseName, line);
        return NULL;
      } else {
        // Check if it's an array
        // For typed arrays like k[], i[], S[], the varType is the element type
        // and subType is NULL. For generic arrays, subType contains the element type.
      if (var->subType) {
          // Generic array or struct array
          if (var->subType->userDefinedType) {
            strNcpy(op, "##array_get_struct", 80);
          } else {
            strNcpy(op, initArrayRead ? "##array_get_init" : "##array_get",
                    80);
          }
          outype = strdup(var->subType->varTypeName);
	  /* VL: 9.2.22 pulled code from 6.x to check for array index type
             to provide the correct outype. Works with explicit types
	  */
          /* an i or b element read at a k index is a k or a B */
          if (hasKRateIndex && (outype[0] == 'i' || outype[0] == 'b') &&
              outype[1] == '\0')
            outype[0] = outype[0] == 'i' ? 'k' : 'B';
        } else if (var->dimensions > 0 || var->varType == &CS_VAR_TYPE_ARRAY) {
          // Generic array with dimensions (but no subType set yet)
          synterr(csound,
                  Str("create_expression: unable to find array sub-type "
                      "for var %s line %d\n"),
                  varBaseName, line);
          return NULL;
        } else if (var->varType == &CS_VAR_TYPE_A) {
          strNcpy(op, initArrayRead ? "##array_get_init" : "##array_get", 80);
          outype = strdup("k");
        } else if (type_has_index_opcode(csound, var->varType, "##array_get")) {
          /* As for a built-in array, the read follows changes unless an
             init-only consumer reads it with i indices; the type's entries
             for that rate give the element type. */
          indexEntry = resolve_index_read_entry(csound, var->varType, root->right,
                                                typeTable, !initArrayRead);
          if (indexEntry == NULL) {
            return NULL;
          }
          strNcpy(op, "##array_get", 80);
          char *elementType = remove_type_quoting(csound, indexEntry->outypes);
          outype = strdup(elementType);
          csound->Free(csound, elementType);
        } else {
          // Typed array like k[], varType is the element type
          strNcpy(op, initArrayRead ? "##array_get_init" : "##array_get", 80);
          outype = strdup(var->varType->varTypeName);
        }
      }
      if (outype == NULL) {
        return NULL;
      }

      outarg = create_out_arg(csound, outype,
                              typeTable->localPool->synthArgCount++, typeTable);
      free(outype);
    }

    break;
   default:
    /* it should not get here, but if it does, return NULL */
    return NULL;
  }
  if (outarg == NULL) {
    return NULL;
  }
  opTree = create_opcode_token(csound, op);
  if (root->value) opTree->value->optype = root->value->optype;
  /* verify_opcode keeps the entry the type's [] resolution chose */
  opTree->markup = indexEntry;
  if (root->left != NULL) {
    opTree->right = root->left;
    opTree->right->next = root->right;
    opTree->left = create_ans_token(csound, outarg);
    opTree->line = line;
    opTree->locn = locn;
  }
  else {
    opTree->right = root->right;
    opTree->left = create_ans_token(csound, outarg);
    opTree->line = line;
    opTree->locn = locn;

  }
  if (anchor == NULL) {
    anchor = opTree;
  }
  else {
    anchor = tree_append(anchor, opTree);
  }
  csound->Free(csound, outarg);
  return anchor;
}

/**
 * Create a chain of Opcode (OPTXT) text from the AST node given. Called from
 * create_opcode when an expression node has been found as an argument
 */
static TREE *create_boolean_expression(CSOUND *csound, TREE *root,
                                       int32_t line, uint64_t locn,
                                       TYPE_TABLE* typeTable,
                                       int32_t initContext)
{
  char *op, *outarg;
  TREE *anchor = NULL, *last;
  TREE * opTree;

  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_EXPRESSIONS))
    csound->Message(csound, "Creating boolean expression\n");
  /* A boolean member is a value, not a binary expression. Give branch
     expansion a named result, just as for a comparison. */
  if (root->type == STRUCT_EXPR) {
    char *type = get_arg_type2(csound, root, typeTable);
    TREE *value = root;
    if (type == NULL) {
      return NULL;
    }
    outarg = get_boolean_arg(csound, typeTable, type[0] == 'B');
    csound->Free(csound, type);
    if (struct_expr_has_array_root(root)) {
      anchor = expand_struct_array_member_read(csound, root, line, locn,
                                               typeTable, initContext);
      if (anchor == NULL) {
        csound->Free(csound, outarg);
        return NULL;
      }
      value = create_ans_token(csound,
                               tree_tail(anchor)->left->value->lexeme);
    }
    add_arg(csound, outarg, NULL, typeTable, NULL);
    opTree = create_opcode_token(csound, "=");
    opTree->left = create_ans_token(csound, outarg);
    opTree->right = value;
    opTree->line = line;
    opTree->locn = locn;
    csound->Free(csound, outarg);
    return tree_append(anchor, opTree);
  }
  /* A call, a ternary or an array element is a value too: create_expression
     computes its arguments before it, as below would not */
  if (root->type == T_FUNCTION || root->type == '?' || root->type == T_ARRAY) {
    return create_expression(csound, root, line, locn, typeTable, initContext);
  }
  /* HANDLE SUB EXPRESSIONS */
  if (is_boolean_expression_node(root->left)) {
    anchor = create_boolean_expression(csound, root->left,
                                       line, locn, typeTable, initContext);
    if (anchor == NULL) {
      return NULL;
    }
    last = tree_tail(anchor);
    /* TODO - Free memory of old left node
       freetree */
    root->left = create_ans_token(csound, last->left->value->lexeme);
  } else if (is_expression_node(root->left)) {
    anchor = create_expression(csound, root->left, line, locn, typeTable,
                               initContext);
    if (anchor == NULL) {
      return NULL;
    }

    /* TODO - Free memory of old left node
       freetree */
    last = tree_tail(anchor);
    root->left = create_ans_token(csound, last->left->value->lexeme);
  }


  if (is_boolean_expression_node(root->right)) {
    TREE * remaining = root->right->next;
    TREE * newRight = create_boolean_expression(csound,
                                                root->right, line, locn,
                                                typeTable, initContext);
    if (newRight == NULL) {
      return NULL;
    }
    if (anchor == NULL) {
      anchor = newRight;
    }
    else {
      anchor = tree_append(anchor, newRight);
    }
    last = tree_tail(newRight);
    /* TODO - Free only the replaced right wrapper node/token here;
       do not recursively delete children since they are reused. */
    root->right = tree_append(create_ans_token(csound,
                                                  last->left->value->lexeme),
                                 remaining);
  }
  else if (is_expression_node(root->right)) {
    TREE * newRight = create_expression(csound, root->right, line,
                                        locn, typeTable, initContext);
    TREE * remaining = root->right->next;
    if (newRight == NULL) {
      return NULL;
    }

    if (anchor == NULL) {
      anchor = newRight;
    }
    else {
      anchor = tree_append(anchor, newRight);
    }
    last = tree_tail(newRight);

    // VL need to append any arguments following
    // the new expression
    root->right = tree_append(create_ans_token(csound,
                                                  last->left->value->lexeme),
                                 remaining);
    /* TODO - Free only the replaced right wrapper node/token here;
       do not recursively delete children since they are reused. */
    root->line = line;
    root->locn = locn;
  }


  if (root->type == T_IDENT) {
    return root;
  }

  if(root->type == TRUE_TOKEN)
    return create_ans_token(csound, "true");

  if(root->type == FALSE_TOKEN)
    return create_ans_token(csound, "false");

  if(root->type == TRUEK_TOKEN)
    return create_ans_token(csound, "truek");

  if(root->type == FALSEK_TOKEN)
    return create_ans_token(csound, "falsek");


  op = csound->Calloc(csound, 80);
  switch(root->type) {
  case S_UNOT:
    strNcpy(op, "!", 80);
    break;
  case S_EQ:
    strNcpy(op, "==", 80);
    break;
  case S_NEQ:
    strNcpy(op, "!=", 80);
    break;
  case S_GE:
    strNcpy(op, ">=", 80);
    break;
  case S_LE:
    strNcpy(op, "<=", 80);
    break;
  case S_GT:
    strNcpy(op, ">", 80);
    break;
  case S_LT:
    strNcpy(op, "<", 80);
    break;
  case S_AND:
    strNcpy(op, "&&", 80);
    break;
  case S_OR:
    strNcpy(op, "||", 80);
    break;
  }

  char *leftType = get_arg_type2(csound, root->left, typeTable);
  char *rightType = (root->type == S_UNOT)
    ? NULL
    : get_arg_type2(csound, root->right, typeTable);
  if (leftType == NULL || (root->type != S_UNOT && rightType == NULL)) {
    csound->Free(csound, leftType);
    csound->Free(csound, rightType);
    csound->Free(csound, op);
    return NULL;
  }

  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_EXPRESSIONS)) {
    if (root->type == S_UNOT)
      csound->Message(csound, "Operator Found: %s (%s)\n", op, leftType);
    else
      csound->Message(csound, "Operator Found: %s (%s %s)\n", op,
                      leftType, rightType);
  }


  /* Resolve the result type as for any other expression, so comparison
     operators can be overloaded for audio (and user-defined) types. */
  outarg = create_out_arg_for_expression(csound, op, root->left,
                                         root->type == S_UNOT ? NULL : root->right,
                                         typeTable);
  if (outarg == NULL) {
    char *displayLeft = csoundFormatTypeName(csound, leftType, 0);
    if (root->type == S_UNOT) {
      synterr(csound,
              Str("error: boolean expression '%s' with arg type %s "
                  "not found, line %d\n"),
              op, displayLeft != NULL ? displayLeft : leftType, line);
    }
    else {
      char *displayRight = csoundFormatTypeName(csound, rightType, 0);
      synterr(csound,
              Str("error: boolean expression '%s' with arg types "
                  "%s, %s not found, line %d\n"),
              op, displayLeft != NULL ? displayLeft : leftType,
              displayRight != NULL ? displayRight : rightType, line);
      csound->Free(csound, displayRight);
    }
    csound->Free(csound, displayLeft);
    csound->Free(csound, leftType);
    csound->Free(csound, rightType);
    csound->Free(csound, op);
    return NULL;
  }
  csound->Free(csound, leftType);
  csound->Free(csound, rightType);
  opTree = create_opcode_token(csound, op);
  opTree->right = root->type == T_IDENT ? root : root->left;
  opTree->right->next = root->right;
  opTree->left = create_ans_token(csound, outarg);
  if (anchor == NULL) {
    anchor = opTree;
  }
  else {
    anchor = tree_append(anchor, opTree);
  }
  csound->Free(csound, outarg);
  csound->Free(csound, op);
  return anchor;
}

static char* create_synthetic_var_name(CSOUND* csound, int32 count, int32_t prefix)
{
  char *name = (char *)csound->Calloc(csound, 36);
  snprintf(name, 36, "%c__synthetic_%"PRIi32, prefix, count);
  return name;
}



static char* create_synthetic_array_var_name(CSOUND* csound, int32 count, int32_t prefix)
{
  char *name = (char *)csound->Calloc(csound, 36);
  snprintf(name, 36, "%c__synthetic_%"PRIi32"[]", prefix, count);
  return name;
}





static TREE *create_synthetic_ident(CSOUND *csound, int32 count)
{
  char *label = (char *)csound->Calloc(csound, 32);
  ORCTOKEN *token;
  snprintf(label, 32, "__synthetic_%"PRIi32, count);
  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_EXPRESSIONS))
    csound->Message(csound, "Creating Synthetic T_IDENT: %s\n", label);
  token = make_token(csound, label, NULL);
  token->type = T_IDENT;
  csound->Free(csound, label);
  return make_leaf(csound, -1, 0, T_IDENT, token);
}

static TREE *create_synthetic_label(CSOUND *csound, int32 count)
{
  char *label = (char *)csound->Calloc(csound, 32);
  ORCTOKEN *token;
  snprintf(label, 32, "__synthetic_%"PRIi32":", count);
  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_EXPRESSIONS))
    csound->Message(csound, "Creating Synthetic label: %s\n", label);
  token = make_label(csound, label, NULL);
  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_EXPRESSIONS))
    csound->Message(csound, "**** label lexeme >>%s<<\n", token->lexeme);
  csound->Free(csound, label);
  return make_leaf(csound, -1, 0, LABEL_TOKEN, token);
}

void handle_negative_number(CSOUND* csound, TREE* root)
{
  /* Fold unary +/- of a numeric literal into a constant token so
     k = init(-1) is the same shape as k = init(1). Otherwise the
     unary node is an expression and T_FUNCTION type-check matches a
     multi-out init overload. */
  if (root == NULL || root->right == NULL || root->right->value == NULL) {
    return;
  }
  if (root->type == S_UMINUS &&
      (root->right->type == INTEGER_TOKEN ||
       root->right->type == NUMBER_TOKEN)) {
    int32_t len = (int32_t) strlen(root->right->value->lexeme);
    char* negativeNumber = csoundParserOwn(csound,
                                          csound->Malloc(csound, len + 3));
    negativeNumber[0] = '-';
    strcpy(negativeNumber + 1, root->right->value->lexeme);
    negativeNumber[len + 2] = '\0';
    root->type = root->right->type;
    root->value = root->right->type == INTEGER_TOKEN ?
      make_int(csound, negativeNumber, NULL) : make_num(csound, negativeNumber, NULL);
    root->value->lexeme = negativeNumber;
  }
  else if (root->type == S_UPLUS &&
           (root->right->type == INTEGER_TOKEN ||
            root->right->type == NUMBER_TOKEN)) {
    int32_t len = (int32_t) strlen(root->right->value->lexeme);
    char* positiveNumber = csoundParserOwn(csound,
                                          csound->Malloc(csound, len + 1));
    strcpy(positiveNumber, root->right->value->lexeme);
    root->type = root->right->type;
    root->value = root->right->type == INTEGER_TOKEN ?
      make_int(csound, positiveNumber, NULL) : make_num(csound, positiveNumber, NULL);
    root->value->lexeme = positiveNumber;
  }
}


static void collapse_last_assigment(CSOUND* csound, TREE* anchor,
                                    TYPE_TABLE* typeTable)
{
  TREE *a, *b, *temp;
  temp = anchor;

  if (temp == NULL || temp->next == NULL) {
    return;
  }

  while (temp->next != NULL) {
    a = temp;
    b = temp->next;
    temp = temp->next;
  }

  if (b == NULL || a->left == NULL ||
      b->left == NULL || b->right == NULL) {
    return;
  }
  char *tmp1 = get_arg_type2(csound, b->left, typeTable);
  char *tmp2 = get_arg_type2(csound, b->right, typeTable);
  /* The current parser uses T_ASSIGNMENT. String expression assignments must
     inherit the expression's rate, including control-rate ternaries. A plain
     string-to-string assignment still uses the init-only =.S opcode. */
  if ((b->type == '=' ||
       (b->type == T_ASSIGNMENT && !strcmp(tmp1, "S"))) &&
      (!strcmp(a->left->value->lexeme, b->right->value->lexeme)) &&
      (!strcmp(tmp1, tmp2))) {
    a->left = b->left;
    a->next = NULL;
    csound->Free(csound, b);
  }
  csound->Free(csound, tmp1);
  csound->Free(csound, tmp2);
}

/* Expand struct array member assignment: array[index].member = value
 * A member written in each cycle becomes ##array_member_set, which writes
 * it in place. Otherwise, it transforms into:
 *   1. temp = ##array_get_struct(array, index)
 *   2. temp.member = value for init-rate scalars, otherwise ##member_set
 *   3. array[index] = temp (standard assignment, becomes ##array_set_struct)
 */
enum {
  STRUCT_ARRAY_MEMBER_PATH_MAX_DEPTH = 32
};

typedef struct {
  TREE* arrayExpr;
  const CS_TYPE* rootStructType;
  CS_VARIABLE* memberVars[STRUCT_ARRAY_MEMBER_PATH_MAX_DEPTH];
  int32_t memberIndices[STRUCT_ARRAY_MEMBER_PATH_MAX_DEPTH];
  int32_t memberCount;
  int32_t hasKRateIndex;
} STRUCT_ARRAY_MEMBER_PATH;

static int32_t resolve_struct_member(CSOUND* csound,
                                     const CS_TYPE* structType,
                                     const char* memberName,
                                     int32_t* memberIndex,
                                     CS_VARIABLE** memberVar)
{
  CONS_CELL* cell;
  int32_t i;

  if (!structType || !structType->userDefinedType || memberName == NULL) {
    return 0;
  }

  cell = structType->members;
  i = 0;
  while (cell != NULL) {
    CS_VARIABLE* currentMember = (CS_VARIABLE*)cell->value;
    if (currentMember != NULL && strcmp(currentMember->varName, memberName) == 0) {
      *memberIndex = i;
      *memberVar = currentMember;
      return 1;
    }
    cell = cell->next;
    i++;
  }

  IGN(csound);
  return 0;
}

static char* get_struct_array_element_type_name(CSOUND* csound,
                                                TREE* arrayVar,
                                                TYPE_TABLE* typeTable)
{
  char* arrayTypeName = get_arg_type2(csound, arrayVar, typeTable);
  char* elementTypeName = NULL;
  size_t len;

  if (arrayTypeName == NULL) {
    return NULL;
  }

  len = strlen(arrayTypeName);
  if (len >= 3 && arrayTypeName[0] == '[' && arrayTypeName[len - 1] == ']') {
    elementTypeName = csound->Malloc(csound, len - 1);
    strncpy(elementTypeName, arrayTypeName + 1, len - 2);
    elementTypeName[len - 2] = '\0';
  }
  else if (len > 2 && arrayTypeName[len - 2] == '[' &&
           arrayTypeName[len - 1] == ']') {
    elementTypeName = csound->Malloc(csound, len - 1);
    strncpy(elementTypeName, arrayTypeName, len - 2);
    elementTypeName[len - 2] = '\0';
  }

  csound->Free(csound, arrayTypeName);
  return elementTypeName;
}

static int32_t array_has_k_rate_index(CSOUND* csound, TREE* indexExpr,
                                      TYPE_TABLE* typeTable)
{
  while (indexExpr != NULL) {
    char* argType = get_arg_string_from_tree(csound, indexExpr, typeTable);
    if (argType == NULL) {
      return 0;
    }
    if (argType[0] == 'k' || argType[0] == 'K') {
      csound->Free(csound, argType);
      return 1;
    }
    csound->Free(csound, argType);
    indexExpr = indexExpr->next;
  }

  return 0;
}

int32_t tree_has_k_rate_array_index(CSOUND* csound, TREE* tree,
                                    TYPE_TABLE* typeTable)
{
  while (tree != NULL) {
    if ((tree->type == T_ARRAY &&
         array_has_k_rate_index(csound, tree->right, typeTable)) ||
        tree_has_k_rate_array_index(csound, tree->left, typeTable) ||
        tree_has_k_rate_array_index(csound, tree->right, typeTable)) {
      return 1;
    }
    tree = tree->next;
  }
  return 0;
}

static int32_t boolean_expression_is_init_rate(CSOUND* csound, TREE* tree,
                                               TYPE_TABLE* typeTable)
{
  char* type = get_arg_type2(csound, tree, typeTable);
  int32_t result = type != NULL && type[0] == 'b' &&
    !tree_has_k_rate_array_index(csound, tree, typeTable);

  if (type != NULL) {
    csound->Free(csound, type);
  }
  return result;
}

static int32_t struct_expr_has_array_root(TREE* structExpr)
{
  TREE* current = structExpr;

  while (current != NULL && current->type == STRUCT_EXPR) {
    if (current->left != NULL && current->left->type == T_ARRAY) {
      return 1;
    }
    current = current->left;
  }

  return 0;
}

static int32_t resolve_struct_array_member_path(CSOUND* csound,
                                                TREE* structExpr,
                                                TYPE_TABLE* typeTable,
                                                STRUCT_ARRAY_MEMBER_PATH* path)
{
  TREE* current;
  TREE* arrayExpr = NULL;
  const char* memberNames[STRUCT_ARRAY_MEMBER_PATH_MAX_DEPTH];
  int32_t rawMemberCount = 0;
  char* elementTypeName;
  const CS_TYPE* currentStructType;
  int32_t i;

  memset(path, 0, sizeof(*path));

  if (structExpr == NULL || structExpr->type != STRUCT_EXPR) {
    return 0;
  }

  current = structExpr;
  while (current != NULL && current->type == STRUCT_EXPR) {
    if (current->right == NULL || current->right->value == NULL ||
        current->right->value->lexeme == NULL ||
        rawMemberCount >= STRUCT_ARRAY_MEMBER_PATH_MAX_DEPTH) {
      return 0;
    }

    memberNames[rawMemberCount++] = current->right->value->lexeme;
    if (current->left != NULL && current->left->type == T_ARRAY) {
      arrayExpr = current->left;
      break;
    }

    current = current->left;
  }

  if (arrayExpr == NULL || arrayExpr->left == NULL) {
    return 0;
  }

  elementTypeName = get_struct_array_element_type_name(csound, arrayExpr->left,
                                                       typeTable);
  if (elementTypeName == NULL) {
    return 0;
  }

  currentStructType =
    csoundGetTypeWithVarTypeName(csound->typePool, elementTypeName);
  if (currentStructType == NULL || !currentStructType->userDefinedType) {
    csound->Free(csound, elementTypeName);
    return 0;
  }

  path->arrayExpr = arrayExpr;
  path->rootStructType = currentStructType;
  /* an index that reads an array at a k index changes too: fs[iArr[kI]],
     and so does an array member of an element read at one: hs[kI].points[1] */
  path->hasKRateIndex =
    array_has_k_rate_index(csound, arrayExpr->right, typeTable) ||
    tree_has_k_rate_array_index(csound, arrayExpr->right, typeTable) ||
    tree_has_k_rate_array_index(csound, arrayExpr->left, typeTable);

  for (i = rawMemberCount - 1; i >= 0; i--) {
    int32_t memberIndex = -1;
    CS_VARIABLE* memberVar = NULL;

    if (!resolve_struct_member(csound, currentStructType, memberNames[i],
                               &memberIndex, &memberVar)) {
      csound->Free(csound, elementTypeName);
      return 0;
    }

    path->memberIndices[path->memberCount] = memberIndex;
    path->memberVars[path->memberCount] = memberVar;
    path->memberCount++;

    if (i > 0) {
      if (memberVar->varType == NULL || !memberVar->varType->userDefinedType) {
        csound->Free(csound, elementTypeName);
        return 0;
      }
      currentStructType = memberVar->varType;
    }
  }

  csound->Free(csound, elementTypeName);
  return path->memberCount > 0;
}

/* At i indices, a member of a type that changes in performance, a k, a B
   or an a, or an array of one, is read and written in each cycle too, as
   an element of a k[], a B[] or an a[] is: read through
   ##array_get_struct_k, which copies the element, and written in place
   through ##array_member_set, where ##array_get_struct and
   ##array_set_struct run at init only. At a k index, these run in
   performance in any case. An array member's element, hs[1].points[1], is
   left as it was: the member is read from its struct at init only, and is
   written into a copy of the member that nothing writes back. */
static int32_t struct_member_follows_at_i_index(
  const STRUCT_ARRAY_MEMBER_PATH* path, int32_t initContext)
{
  const CS_VARIABLE* member = path->memberVars[path->memberCount - 1];
  const CS_TYPE* type = member->varType == &CS_VAR_TYPE_ARRAY ?
    member->subType : member->varType;

  return !initContext && !path->hasKRateIndex &&
    !array_target_missing_lexeme(path->arrayExpr) &&
    (type == &CS_VAR_TYPE_K || type == &CS_VAR_TYPE_B ||
     type == &CS_VAR_TYPE_A);
}

static TREE* create_ident_leaf(CSOUND* csound,
                               int32_t line,
                               uint64_t locn,
                               const char* ident)
{
  return make_leaf(csound, line, locn, T_IDENT,
                   make_token(csound, (char*)ident, NULL));
}

static TREE* create_member_index_leaf(CSOUND* csound,
                                      int32_t line,
                                      uint64_t locn,
                                      int32_t memberIndex)
{
  char indexBuf[32];
  snprintf(indexBuf, sizeof(indexBuf), "%d", memberIndex);
  return make_leaf(csound, line, locn, INTEGER_TOKEN,
                   make_int(csound, indexBuf, NULL));
}

static TREE* create_struct_array_get_call(CSOUND* csound,
                                          int32_t line,
                                          uint64_t locn,
                                          const char* outArg,
                                          TREE* arrayExpr,
                                          const char* opname)
{
  TREE* getOp = create_opcode_token(csound, (char*)opname);
  getOp->type = T_OPCALL;
  getOp->line = line;
  getOp->locn = locn;
  getOp->left = create_ans_token(csound, (char*)outArg);
  getOp->right = copy_node(csound, arrayExpr->left);
  getOp->right->next = copy_node(csound, arrayExpr->right);
  return getOp;
}

static TREE* create_struct_member_get_call(CSOUND* csound,
                                           int32_t line,
                                           uint64_t locn,
                                           const char* outArg,
                                           const char* structArg,
                                           int32_t memberIndex,
                                           int32_t initContext)
{
  TREE* getMemberOp = create_opcode_token(
    csound, initContext ? "##member_get_init" : "##member_get");
  getMemberOp->type = T_OPCALL;
  getMemberOp->line = line;
  getMemberOp->locn = locn;
  getMemberOp->left = create_ans_token(csound, (char*)outArg);
  getMemberOp->right = create_ident_leaf(csound, line, locn, structArg);
  getMemberOp->right->next =
    create_member_index_leaf(csound, line, locn, memberIndex);
  return getMemberOp;
}

static TREE* create_struct_member_set_call(CSOUND* csound,
                                           int32_t line,
                                           uint64_t locn,
                                           const char* structArg,
                                           int32_t memberIndex,
                                           TREE* valueExpr)
{
  TREE* setMemberOp = create_opcode_token(csound, "##member_set");
  setMemberOp->type = T_OPCALL;
  setMemberOp->line = line;
  setMemberOp->locn = locn;
  setMemberOp->right = create_ident_leaf(csound, line, locn, structArg);
  setMemberOp->right->next =
    create_member_index_leaf(csound, line, locn, memberIndex);
  setMemberOp->right->next->next = copy_node(csound, valueExpr);
  return setMemberOp;
}

static TREE* create_struct_member_set_from_ident_call(CSOUND* csound,
                                                      int32_t line,
                                                      uint64_t locn,
                                                      const char* structArg,
                                                      int32_t memberIndex,
                                                      const char* valueArg)
{
  TREE* setMemberOp = create_opcode_token(csound, "##member_set");
  setMemberOp->type = T_OPCALL;
  setMemberOp->line = line;
  setMemberOp->locn = locn;
  setMemberOp->right = create_ident_leaf(csound, line, locn, structArg);
  setMemberOp->right->next =
    create_member_index_leaf(csound, line, locn, memberIndex);
  setMemberOp->right->next->next =
    create_ident_leaf(csound, line, locn, valueArg);
  return setMemberOp;
}

static TREE* create_struct_array_set_call(CSOUND* csound,
                                          int32_t line,
                                          uint64_t locn,
                                          TREE* arrayExpr,
                                          const char* valueArg,
                                          const char* opname)
{
  TREE* arraySetOp = create_opcode_token(csound, (char*)opname);
  arraySetOp->type = T_OPCALL;
  arraySetOp->line = line;
  arraySetOp->locn = locn;
  arraySetOp->right = copy_node(csound, arrayExpr->left);
  arraySetOp->right->next = create_ident_leaf(csound, line, locn, valueArg);
  arraySetOp->right->next->next = copy_node(csound, arrayExpr->right);
  return arraySetOp;
}

static int32_t tree_calls_function(TREE* tree)
{
  for (; tree != NULL; tree = tree->next) {
    if (tree->type == T_FUNCTION || tree_calls_function(tree->left) ||
        tree_calls_function(tree->right)) {
      return 1;
    }
  }
  return 0;
}

/* ##array_member_set takes the value before the indexes, where the
   element's copy read them before the value (and once more after it, for
   the copy back): an index that calls a function, boxes[Index()], is
   expanded here, before the write, as the write's own expansion would
   expand it, so the call runs before the value, once. Any other index is
   read when the member is written, as the copy back read it. An index
   that does not expand is left to the write's expansion, which reports
   it. */
static TREE* struct_array_calls_before_value(CSOUND* csound, TREE* indexes,
                                             TREE** anchor,
                                             TYPE_TABLE* typeTable)
{
  TREE *list = NULL, *tail = NULL, *next;
  TREE* mark = tree_tail(*anchor);

  for (TREE* index = copy_node(csound, indexes); index != NULL;
       index = next) {
    next = index->next;
    index->next = NULL;
    if (tree_calls_function(index)) {
      if (is_boolean_expression_node(index)) {
        TREE* expanded = create_boolean_expression(csound, index, index->line,
                                                   index->locn, typeTable, 0);
        index = expanded == NULL ? NULL : create_ans_token(
          csound, tree_tail(expanded)->left->value->lexeme);
        *anchor = tree_append(*anchor, expanded);
      }
      else {
        index = expand_expression_arg_list(csound, index, anchor, index->line,
                                           index->locn, typeTable, 0);
      }
      if (index == NULL) {
        if (mark == NULL) {
          *anchor = NULL;
        }
        else {
          mark->next = NULL;
        }
        return copy_node(csound, indexes);
      }
    }
    if (tail == NULL) {
      list = index;
    }
    else {
      tail->next = index;
    }
    tail = index;
  }
  return list;
}

/* ##array_member_set array, value, depth, member indexes..., indexes... */
static TREE* create_struct_array_member_set_call(
  CSOUND* csound, TREE* current, const STRUCT_ARRAY_MEMBER_PATH* path,
  TREE* indexes)
{
  TREE* setOp = create_opcode_token(csound, "##array_member_set");
  TREE* arg;
  int32_t i;

  setOp->type = T_OPCALL;
  setOp->line = current->line;
  setOp->locn = current->locn;
  setOp->right = copy_node(csound, path->arrayExpr->left);
  arg = setOp->right->next = copy_node(csound, current->right);
  arg = arg->next = create_member_index_leaf(csound, current->line,
                                             current->locn, path->memberCount);
  for (i = 0; i < path->memberCount; i++) {
    arg = arg->next = create_member_index_leaf(csound, current->line,
                                               current->locn,
                                               path->memberIndices[i]);
  }
  arg->next = indexes;
  return setOp;
}

static TREE* create_struct_member_assignment(CSOUND* csound,
                                             TREE* current,
                                             const char* structArg,
                                             const STRUCT_ARRAY_MEMBER_PATH* path)
{
  TREE* member = create_ident_leaf(csound, current->line, current->locn,
                                   structArg);
  for (int32_t i = 0; i < path->memberCount; i++) {
    member = make_node(csound, current->line, current->locn, STRUCT_EXPR,
                       member,
                       create_ident_leaf(csound, current->line, current->locn,
                                          path->memberVars[i]->varName));
  }
  TREE* assignment = make_node(csound, current->line, current->locn,
                                T_ASSIGNMENT, member,
                                copy_node(csound, current->right));
  assignment->value = make_token(csound, "=", NULL);
  assignment->value->type = T_ASSIGNMENT;
  return assignment;
}

int expand_struct_array_member_assignment(CSOUND* csound,
                                          TREE* current,
                                          TYPE_TABLE* typeTable,
                                          TREE** anchor)
{
  STRUCT_ARRAY_MEMBER_PATH path;
  TREE* assignmentOps = NULL;
  char* structTemps[STRUCT_ARRAY_MEMBER_PATH_MAX_DEPTH];
  int32_t i;
  /* Generic member setters need their intermediate reads at performance too. */
  const int32_t initContext = 0;
  int32_t follows;

  if (!current || !current->left || current->left->type != STRUCT_EXPR ||
      current->right == NULL) {
    return 0;
  }

  if (!resolve_struct_array_member_path(csound, current->left, typeTable,
                                        &path)) {
    return 0;
  }

  /* The member copier needs a full audio block. A typed assignment expression
     applies plain audio assignment's conversions and type checks. Keep it in
     the value expression to preserve the order of index and value calls. */
  if (path.memberVars[path.memberCount - 1]->varType == &CS_VAR_TYPE_A) {
    char* valueType = get_arg_type2(csound, current->right, typeTable);
    if (valueType != NULL && strcmp(valueType, "a") != 0) {
      TREE* value = current->right;
      TREE* convert = make_node(csound, current->line, current->locn,
                                  T_FUNCTION, NULL, value);
      convert->value = make_token(csound, "=", NULL);
      convert->value->optype = csoundParserStrdup(csound, "a");
      convert->next = value->next;
      value->next = NULL;
      current->right = convert;
    }
    if (valueType != NULL) csound->Free(csound, valueType);
  }

  follows = struct_member_follows_at_i_index(&path, initContext);
  const CS_TYPE* memberType = path.memberVars[path.memberCount - 1]->varType;
  /* A scalar member, or an array of scalars, written in each cycle, at an
     i index that follows or at a k index, is written in place: copying the
     element out and back again wrote the same member, and copied every
     other member twice. An index that is an i but reads an array at a k
     index, fs[iArr[kI]] or fs[i(kArr[kI])], keeps the copy and the rate it
     had, and so do a struct member and an array of structs, which the copy
     back copied apart from the value. */
  const CS_TYPE* elementType = memberType == &CS_VAR_TYPE_ARRAY ?
    path.memberVars[path.memberCount - 1]->subType : memberType;
  if ((follows ||
       array_has_k_rate_index(csound, path.arrayExpr->right, typeTable)) &&
      current->right->next == NULL &&
      !array_target_missing_lexeme(path.arrayExpr) &&
      (elementType == NULL || !elementType->userDefinedType)) {
    TREE* indexes = struct_array_calls_before_value(
      csound, path.arrayExpr->right, anchor, typeTable);
    *anchor = tree_append(*anchor,
      create_struct_array_member_set_call(csound, current, &path, indexes));
    return 1;
  }
  structTemps[0] = create_out_arg(csound,
                                  path.rootStructType->varTypeName,
                                  typeTable->localPool->synthArgCount++,
                                  typeTable);
  assignmentOps =
    tree_append(assignmentOps,
                   create_struct_array_get_call(csound, current->line,
                                                current->locn,
                                                structTemps[0],
                                                path.arrayExpr,
                                                "##array_get_struct"));

  if (!path.hasKRateIndex &&
      (memberType == &CS_VAR_TYPE_I || memberType == &CS_VAR_TYPE_b)) {
    /* An i or a b member at i indices is written at init, by a typed
       assignment, which takes a value as an i or a b variable does and
       refuses one that changes in performance. A full member path also
       avoids two-phase getters for nested structs. */
    assignmentOps = tree_append(assignmentOps,
      create_struct_member_assignment(csound, current, structTemps[0], &path));
    assignmentOps = tree_append(assignmentOps,
      create_struct_array_set_call(csound, current->line, current->locn,
                                    path.arrayExpr, structTemps[0],
                                    "##array_set_struct"));
    csound->Free(csound, structTemps[0]);
    *anchor = tree_append(*anchor, assignmentOps);
    return 1;
  }

  for (i = 0; i < path.memberCount - 1; i++) {
    structTemps[i + 1] = create_out_arg(csound,
                                        path.memberVars[i]->varType->varTypeName,
                                        typeTable->localPool->synthArgCount++,
                                        typeTable);
    assignmentOps =
      tree_append(assignmentOps,
                     create_struct_member_get_call(csound, current->line,
                                                   current->locn,
                                                   structTemps[i + 1],
                                                   structTemps[i],
                                                   path.memberIndices[i],
                                                   initContext));
  }

  assignmentOps =
    tree_append(assignmentOps,
                   create_struct_member_set_call(csound, current->line,
                                                 current->locn,
                                                 structTemps[path.memberCount - 1],
                                                 path.memberIndices[path.memberCount - 1],
                                                 current->right));

  for (i = path.memberCount - 2; i >= 0; i--) {
    assignmentOps =
      tree_append(assignmentOps,
                     create_struct_member_set_from_ident_call(
                       csound, current->line, current->locn,
                       structTemps[i], path.memberIndices[i], structTemps[i + 1]));
  }

  assignmentOps =
    tree_append(assignmentOps,
                   create_struct_array_set_call(csound, current->line,
                                                current->locn,
                                                path.arrayExpr,
                                                structTemps[0],
                                                "##array_set_struct"));

  for (i = 0; i < path.memberCount; i++) {
    csound->Free(csound, structTemps[i]);
  }

  *anchor = tree_append(*anchor, assignmentOps);
  return 1;
}

/* Expand struct array member read: var = array[index].member
 * Transforms into:
 *   1. temp = ##array_get_struct(array, index)
 *   2. var = temp.member (converted to ##member_get or direct assignment)
 * Returns the new anchor, or NULL if not applicable
 */
TREE* expand_struct_array_member_read(CSOUND* csound,
                                      TREE* structExpr,
                                      int32_t line,
                                      uint64_t locn,
                                      TYPE_TABLE* typeTable,
                                      int32_t initContext)
{
  STRUCT_ARRAY_MEMBER_PATH path;
  TREE* readOps = NULL;
  TREE* getOp;
  char* currentStructArg;
  int32_t i;
  const char* memberType;
  const char* outType;
  char* arrayMemberType = NULL;
  char* outArg;

  if (!resolve_struct_array_member_path(csound, structExpr, typeTable, &path)) {
    return NULL;
  }
  if (initContext && path.hasKRateIndex) {
    synterr(csound,
            Str("struct array index must be i-rate during init; "
                "convert the index explicitly, line %d\n"),
            line);
    return NULL;
  }

  currentStructArg = create_out_arg(csound,
                                    path.rootStructType->varTypeName,
                                    typeTable->localPool->synthArgCount++,
                                    typeTable);
  getOp = create_struct_array_get_call(
    csound, line, locn, currentStructArg, path.arrayExpr,
    struct_member_follows_at_i_index(&path, initContext)
      ? "##array_get_struct_k" : "##array_get_struct");
  /* an element of an array member read at a k index, hs[kI].points[1] */
  if (tree_has_k_rate_array_index(csound, path.arrayExpr->left, typeTable)) {
    getOp->right->next = k_rate_indices(csound, getOp->right->next, &readOps,
                                        line, locn, typeTable);
    if (getOp->right->next == NULL) {
      csound->Free(csound, currentStructArg);
      return NULL;
    }
  }
  readOps = tree_append(readOps, getOp);

  for (i = 0; i < path.memberCount - 1; i++) {
    char* nextStructArg = create_out_arg(csound,
                                         path.memberVars[i]->varType->varTypeName,
                                         typeTable->localPool->synthArgCount++,
                                         typeTable);
    readOps = tree_append(readOps,
                             create_struct_member_get_call(
                               csound, line, locn, nextStructArg,
                               currentStructArg, path.memberIndices[i],
                               initContext));
    csound->Free(csound, currentStructArg);
    currentStructArg = nextStructArg;
  }

  if (path.memberVars[path.memberCount - 1]->varType == &CS_VAR_TYPE_ARRAY) {
    arrayMemberType = create_array_arg_type(csound,
                                            path.memberVars[path.memberCount - 1]);
    if (arrayMemberType == NULL) {
      csound->Free(csound, currentStructArg);
      return NULL;
    }
    outType = arrayMemberType;
  }
  else {
    memberType = path.memberVars[path.memberCount - 1]->varType->varTypeName;
    outType = memberType;
    if (path.hasKRateIndex && memberType[0] == 'i' && memberType[1] == '\0') {
      outType = "k";
    }
    if (path.hasKRateIndex && memberType[0] == 'b' && memberType[1] == '\0') {
      outType = "B";
    }
  }

  outArg = create_out_arg(csound, (char*)outType,
                          typeTable->localPool->synthArgCount++, typeTable);
  readOps = tree_append(readOps,
                           create_struct_member_get_call(
                             csound, line, locn, outArg, currentStructArg,
                             path.memberIndices[path.memberCount - 1],
                             initContext));

  csound->Free(csound, currentStructArg);
  if (arrayMemberType != NULL) {
    csound->Free(csound, arrayMemberType);
  }
  csound->Free(csound, outArg);
  return readOps;
}

/* returns the head of a list of TREE* nodes, expanding all RHS
   expressions into statements prior to the original statement line,
   and LHS expressions (array sets) after the original statement
   line */
TREE* expand_statement(CSOUND* csound, TREE* current, TYPE_TABLE* typeTable)
{
  /* This is WRONG in optional argsq */
  TREE* anchor = NULL;
  TREE* originalNext = current->next;
  TREE* previousArg = NULL;
  TREE* currentArg = current->right;
  OENTRY* statementEntry = (OENTRY*)current->markup;
  int32_t initContext =
    (current->value != NULL && current->value->lexeme != NULL &&
     strcmp(current->value->lexeme, "init") == 0) ||
    (opcode_is_init_only_value_consumer(statementEntry, NULL) &&
     !is_udo_of_parse(typeTable, statementEntry));

  current->next = NULL;

  if (UNLIKELY(csoundGetDebug(csound) & DEBUG_EXPRESSIONS))
    csound->Message(csound, "Found Statement.\n");
  while (currentArg != NULL) {
    TREE* last;
    TREE *nextArg;
    TREE *newArgTree;
    TREE *expressionNodes;
    int32_t is_bool = 0;
    handle_negative_number(csound, currentArg);

    // Check for struct array member read: array[index].member
    if (currentArg->type == STRUCT_EXPR &&
        struct_expr_has_array_root(currentArg)) {
      TREE* expanded = expand_struct_array_member_read(csound, currentArg,
                                                       currentArg->line,
                                                       currentArg->locn,
                                                       typeTable,
                                                       initContext);
      if (expanded == NULL) {
        return NULL;
      }
      anchor = tree_append(anchor, expanded);
      last = tree_tail(anchor);
      char* newArg = last->left->value->lexeme;
      newArgTree = create_ans_token(csound, newArg);

      nextArg = currentArg->next;
      csound->Free(csound, currentArg);

      if (previousArg == NULL) {
        current->right = newArgTree;
      }
      else {
        previousArg->next = newArgTree;
      }
      newArgTree->next = nextArg;
      currentArg = newArgTree;
      continue;
    }

    if (is_expression_node(currentArg) ||
        (is_bool = is_boolean_expression_node(currentArg))) {
      char * newArg;
      if (UNLIKELY(csoundGetDebug(csound) & DEBUG_EXPRESSIONS))
        csound->Message(csound, "Found Expression.\n");
      if (is_bool == 0) {
        expressionNodes =
          create_expression(csound, currentArg,
                            currentArg->line, currentArg->locn, typeTable,
                            initContext);
        // free discarded node
      }
      else {
        expressionNodes =
          create_boolean_expression(csound, currentArg,
                                    currentArg->line, currentArg->locn,
                                    typeTable, initContext);
      }


      if (expressionNodes == NULL) {
        csound->Message(csound, Str("error creating expression.\n"));
        return NULL;
      }
      nextArg = currentArg->next;
      csound->Free(csound, currentArg);

      /* Set as anchor if necessary */
      anchor = tree_append(anchor, expressionNodes);

      /* reconnect into chain */
      last = tree_tail(expressionNodes);
      newArg = last->left->value->lexeme;

      if (UNLIKELY(csoundGetDebug(csound) & DEBUG_EXPRESSIONS))
        csound->Message(csound, "New Arg: %s\n", newArg);

      /* handle arg replacement of currentArg here */
      /* **** was a bug as currentArg could be freed above **** */
      newArgTree = create_ans_token(csound, newArg);

      if (previousArg == NULL) {
        current->right = newArgTree;
      }
      else {
        previousArg->next = newArgTree;
      }

      newArgTree->next = nextArg;
      currentArg = newArgTree;
      /* TODO - Delete the expression nodes here */
    }

    previousArg = currentArg;
    currentArg = currentArg->next;
  }

  anchor = tree_append(anchor, current);


  // handle LHS expressions (i.e. array-set's)
  previousArg = NULL;
  currentArg = current->left;
  int32_t init = 0;
  if (strcmp("init", current->value->lexeme)==0) {
    init = 1;
  }
  while (currentArg != NULL) {
    TREE* temp;

    if (currentArg->type == T_ARRAY) {
      char *outType;
      CS_VARIABLE* var;
      int32_t arrayElementIsStruct = 0;
      int32_t typeIndexed = 0;
      OENTRY* indexEntry = NULL;

      if (array_target_missing_lexeme(currentArg)) {
        const CS_TYPE* outCsType;
        outType = get_arg_type2(csound, currentArg, typeTable);
        if (outType == NULL) {
          return NULL;
        }
        outCsType = csoundGetTypeWithVarTypeName(csound->typePool, outType);
        arrayElementIsStruct = outCsType != NULL && outCsType->userDefinedType;
      } else {
        char *varBaseName = currentArg->left->value->lexeme;
        // search for the array variable in all pools
        var = find_var_from_pools(csound, varBaseName,
                                  varBaseName, typeTable);
        if (var == NULL) {
          synterr(csound,
                  Str("expand_statement: unable to find array sub-type "
                      "for var %s line %d\n"),
                  varBaseName, current->line);
          return NULL;
        } else {
          // Check if it's an array
          // For LHS array assignment, the temporary variable should have the element type
          // (e.g., "k" for k[], "S" for S[]) because it represents the value being assigned
          if (var->subType) {
            // Generic array, use subType (element type)
            outType = csoundParserStrdup(csound, var->subType->varTypeName);
          } else if (var->varType == &CS_VAR_TYPE_A) {
            outType = csoundParserStrdup(csound, "k");
          } else if (var->varType == &CS_VAR_TYPE_ARRAY) {
            synterr(csound,
                    Str("expand_statement: unable to find array sub-type "
                        "for var %s line %d\n"),
                    varBaseName, current->line);
            return NULL;
          } else if (type_has_index_opcode(csound, var->varType, "##array_set") ||
                     type_has_index_opcode(csound, var->varType, "##array_init")) {
            // The type's writer entries name the values they take; only an
            // assignment's right-hand side is the value written
            const char* writer = init ? "##array_init" : "##array_set";
            int32_t assigns = init || !strcmp(current->value->lexeme, "=");
            indexEntry = resolve_index_set_entry(csound, var->varType, writer,
                                                 assigns ? current->right : NULL,
                                                 currentArg->right, typeTable, &outType);
            if (indexEntry == NULL) {
              // resolve_index_set_entry said why
              return NULL;
            }
            typeIndexed = 1;
          } else {
            // Typed array like k[], varType is the element type
            outType = csoundParserStrdup(csound, var->varType->varTypeName);
          }
          arrayElementIsStruct = !typeIndexed &&
            ((var->subType && var->subType->userDefinedType) ||
             (var->subType == NULL && var->varType &&
              var->varType->userDefinedType));
        }
      }

      {
        char *tempName = create_out_arg(csound, outType,
                                        typeTable->localPool->synthArgCount++,
                                        typeTable);
        temp = create_ans_token(csound, tempName);
        csound->Free(csound, tempName);
      }
      csound->Free(csound, outType);

      if (previousArg == NULL) {
        current->left = temp;
      }
      else {
        previousArg->next = temp;
      }
      temp->next = currentArg->next;

      // Choose the appropriate array set opcode based on element type
      char* opcodeNameBase;
      if (init) {
        opcodeNameBase = "##array_init";
      } else if (arrayElementIsStruct) {
        opcodeNameBase = "##array_set_struct";
      } else {
        opcodeNameBase = "##array_set";
      }

      TREE* arraySet = create_opcode_token(csound, opcodeNameBase);
      arraySet->markup = indexEntry;
      arraySet->line = current->line;
      arraySet->locn = current->locn;
      arraySet->right = currentArg->left;
      arraySet->right->next =
        make_leaf(csound, temp->line, temp->locn,
                  T_IDENT, make_token(csound,
                                      temp->value->lexeme, NULL));
      arraySet->right->next->next =
        currentArg->right; // TODO - check if this handles expressions

      anchor = tree_append(anchor, arraySet);
      currentArg = temp;

    }
    previousArg = currentArg;
    currentArg = currentArg->next;
  }

  handle_optional_args(csound, current);
  collapse_last_assigment(csound, anchor, typeTable);
  tree_append(anchor, originalNext);
  return anchor;
}

/* Flattens one level of if-blocks, sub-if-blocks should get flattened
   when the expander goes through statements */
TREE* expand_if_statement(CSOUND* csound,
                          TREE* current, TYPE_TABLE* typeTable) {

  TREE* anchor = NULL;
  TREE* expressionNodes = NULL;

  TREE* left = current->left;
  TREE* right = current->right;
  TREE* condition;
  TREE* gotoToken;

  if (right->type == IGOTO_TOKEN ||
      right->type == KGOTO_TOKEN ||
      right->type == GOTO_TOKEN) {
    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_EXPRESSIONS))
      csound->Message(csound, "Found if-goto\n");
    expressionNodes =
      create_boolean_expression(csound, left, right->line,
                                right->locn, typeTable,
                                right->type == IGOTO_TOKEN);
    if (expressionNodes == NULL) {
      return NULL;
    }

    condition = append_condition(&anchor, expressionNodes);

    /* reconnect into chain */
    gotoToken = create_goto_token(csound,
                                  condition->value->lexeme,
                                  right,
                                  condition->type == 'k' ||
                                  right->type =='k',
                                  typeTable->localPool == typeTable->instr0LocalPool);
    anchor = tree_append(anchor, gotoToken);
    gotoToken->next = current->next;
  }
  else if (LIKELY(right->type == THEN_TOKEN ||
                  right->type == ITHEN_TOKEN ||
                  right->type == KTHEN_TOKEN)) {
    int32_t endLabelCounter = -1;
    TREE *tempLeft;
    TREE *tempRight;
    TREE* last;

    TREE *ifBlockCurrent = current;

    if (UNLIKELY(csoundGetDebug(csound) & DEBUG_EXPRESSIONS))
      csound->Message(csound, "Found if-then\n");
    if (right->next != NULL) {
      endLabelCounter = next_label(csound);
    }

    while (ifBlockCurrent != NULL) {
      tempLeft = ifBlockCurrent->left;
      tempRight = ifBlockCurrent->right;

      if (ifBlockCurrent->type == ELSE_TOKEN) {
        tree_append(anchor, tempRight);
        break;
      }

      expressionNodes =
        create_boolean_expression(csound, tempLeft,
                                  tempLeft->line, tempLeft->locn,
                                  typeTable,
                                  tempRight->type == ITHEN_TOKEN);
      if (expressionNodes == NULL) {
        return NULL;
      }

      condition = append_condition(&anchor, expressionNodes);

      /* reconnect into chain */
      {
        TREE *statements, *label, *labelEnd, *gotoToken;
        int32_t gotoType;

        statements = tempRight->right;
        int32_t labelNumber = next_label(csound);
        label = create_synthetic_ident(csound, labelNumber);
        labelEnd = create_synthetic_label(csound, labelNumber);
        tempRight->right = label;

        typeTable->labelList =
          csoundParserCons(csound,
                  csoundParserStrdup(csound,
                            labelEnd->value->lexeme),
                  typeTable->labelList);
        // a name in an ithen has only its init jumps to take
        gotoType = condition_is_perf_rate(csound, expressionNodes,
                                          condition, typeTable) &&
          (expressionNodes->type != T_IDENT || tempRight->type != ITHEN_TOKEN);
        gotoToken = create_goto_token(csound,
          condition->value->lexeme,
          tempRight,
          gotoType,
          typeTable->localPool == typeTable->instr0LocalPool
        );
        gotoToken->next = statements;
        anchor = tree_append(anchor, gotoToken);

        /* relinking */
        last = tree_tail(gotoToken);

        if (endLabelCounter > 0) {
          TREE *endLabel = create_synthetic_ident(csound,
                                                  endLabelCounter);
          int32_t type = (gotoType == 1) ? 0 : 2;
          TREE *gotoEndLabelToken =
            create_simple_goto_token(csound, endLabel, type,
                                     typeTable->localPool == typeTable->instr0LocalPool);
          if (UNLIKELY(csoundGetDebug(csound) & DEBUG_EXPRESSIONS))
            csound->Message(csound, "Creating simple goto token\n");

          tree_append(last, gotoEndLabelToken);

          gotoEndLabelToken->next = labelEnd;
        }
        else {
          tree_append(last, labelEnd);
        }

        ifBlockCurrent = tempRight->next;
      }
    }

    if (endLabelCounter > 0) {
      TREE *endLabel = create_synthetic_label(csound,
                                              endLabelCounter);
      anchor = tree_append(anchor, endLabel);

      typeTable->labelList = csoundParserCons(csound,
                                     csoundParserStrdup(csound,
                                               endLabel->value->lexeme),
                                     typeTable->labelList);
    }
    anchor = tree_append(anchor, current->next);
  }
  else {
    csound->Message(csound,
                    Str("ERROR: Neither if-goto or if-then found on line %d!!!"),
                    right->line);
  }

  return anchor;
}

static TREE* create_equality_statement(
  CSOUND* csound,
  TREE* left,
  TREE* right
) {
  TREE *equalityNode = create_empty_token(csound);
  equalityNode->value = make_token(csound, "==", NULL);
  equalityNode->type = S_EQ;
  equalityNode->value->type = S_EQ;
  equalityNode->left = left;
  equalityNode->right = right;
  return equalityNode;
}

static TREE* create_goto_node(
  CSOUND* csound,
  int isPerfRate
) {
  const int gotoType = isPerfRate ? KGOTO_TOKEN : GOTO_TOKEN;
  TREE* gotoOperator = create_opcode_token(csound, isPerfRate ? "kgoto" : "goto");
  gotoOperator->type = gotoType;
  gotoOperator->value->type = gotoType;
  return gotoOperator;
}

static TREE* create_cgoto_node(
  CSOUND* csound,
  int isPerfRate
) {
  TREE* cgotoOperator = create_opcode_token(csound, isPerfRate ? "ckgoto" : "cggoto");
  cgotoOperator->type = T_OPCALL;
  cgotoOperator->value->type = T_OPCALL;
  return cgotoOperator;
}


TREE* expand_switch_statement(
  CSOUND* csound,
  TREE* current,
  TYPE_TABLE* typeTable,
  const char* switchArgType
) {
  int isPerfRate = switchArgType[0] == 'k';
  // TODO: assign to synthetic variable
  TREE* switchExpression = current->left;
  TREE* originalNext = current->next;

  TREE* endGoto = create_goto_node(csound, isPerfRate);
  TREE* endLabel = create_synthetic_label(csound, next_label(csound));
  typeTable->labelList = csoundParserCons(
    csound,
    csoundParserStrdup(csound, endLabel->value->lexeme),
    typeTable->labelList
  );
  endGoto->right = endLabel;

  TREE* tempNext = NULL;
  TREE* defaultCaseLabel;
  TREE* defaultCaseBody;
  TREE* gotoChainHead = NULL;
  TREE* gotoChainHeadAnchor = NULL;
  TREE* gotoChainHeadDefaultCase = NULL;
  TREE* gotoChainTail = NULL;
  TREE* gotoChainTailAnchor = NULL;
  int hasTrailingEmptyCases = 0;

  TREE* caseNode = current->right;
  TREE* caseLabel;

  while (caseNode) {
    tempNext = caseNode->next;

    if (caseNode->type == CASE_TOKEN) {
        caseLabel = create_synthetic_label(csound, next_label(csound));
        typeTable->labelList = csoundParserCons(
          csound,
          csoundParserStrdup(csound, caseLabel->value->lexeme),
          typeTable->labelList
        );

        gotoChainTailAnchor = copy_node(csound, caseLabel);


        if (gotoChainTail == NULL) {
          gotoChainTail = gotoChainTailAnchor;
        } else {
          tree_append(gotoChainTail, gotoChainTailAnchor);
        }

        TREE* caseArg = caseNode->left;
        while (caseArg != NULL) {
          if (gotoChainHeadAnchor == NULL) {
            gotoChainHeadAnchor = create_cgoto_node(csound, isPerfRate);
            if (gotoChainHead == NULL) {
              gotoChainHead = gotoChainHeadAnchor;
            }
          } else {
            gotoChainHeadAnchor = create_cgoto_node(csound, isPerfRate);
            tree_append(gotoChainHead, gotoChainHeadAnchor);
          }

          gotoChainHeadAnchor->right = create_equality_statement(
            csound,
            copy_node(csound, switchExpression),
            copy_node_shallow(csound, caseArg)
          );

          gotoChainHeadAnchor->right->next = copy_node(csound, caseLabel);
          caseArg = caseArg->next;
        }

        if (caseNode->right != NULL) {
          gotoChainTailAnchor = tree_append(gotoChainTailAnchor, caseNode->right);
          gotoChainTailAnchor = tree_append(gotoChainTailAnchor,
            copy_node(csound, endGoto)
          );
          hasTrailingEmptyCases = 0;
        } else {
          hasTrailingEmptyCases = 1;
        }
    } else if (caseNode->type == DEFAULT_TOKEN && gotoChainHeadDefaultCase == NULL) {
      if (hasTrailingEmptyCases) {
        gotoChainTailAnchor = tree_append(gotoChainTailAnchor,
          copy_node(csound, endGoto)
        );
        hasTrailingEmptyCases = 0;
      }
      gotoChainHeadDefaultCase = create_goto_node(csound, isPerfRate);
      defaultCaseLabel = create_synthetic_label(csound, next_label(csound));
      typeTable->labelList = csoundParserCons(
        csound,
        csoundParserStrdup(csound, defaultCaseLabel->value->lexeme),
        typeTable->labelList
      );
      gotoChainHeadDefaultCase->right = defaultCaseLabel;
      if (caseNode->right != NULL) {
        defaultCaseBody = caseNode->right;
        tree_append(defaultCaseBody, copy_node(csound, endGoto));
      } else {
        defaultCaseBody = copy_node(csound, endGoto);
      }
    } else {
      /* Ignore duplicate default clauses: print a warning */
      csound->Warning(csound,
                      Str("duplicate default case in switch, line %d\n"),
                      caseNode->line-1);
    }

    caseNode = tempNext;
  }

  if (gotoChainHeadDefaultCase != NULL) {
    gotoChainHeadAnchor = tree_append(gotoChainHeadAnchor,
      gotoChainHeadDefaultCase
    );
    gotoChainTailAnchor = tree_append(gotoChainTailAnchor,
      copy_node(csound, defaultCaseLabel)
    );
    gotoChainTailAnchor = tree_append(gotoChainTailAnchor,
      defaultCaseBody
    );
    if (gotoChainTail == NULL) {
      gotoChainTail = gotoChainTailAnchor;
    }
  }

  if (gotoChainHeadDefaultCase == NULL) {
    gotoChainHeadAnchor = tree_append(gotoChainHeadAnchor,
      endGoto
    );
  }

  gotoChainHeadAnchor = tree_append(gotoChainHeadAnchor,
    gotoChainTail
  );
  tree_append(gotoChainHeadAnchor,
    copy_node(csound, endLabel)
  );
  tree_append(gotoChainHeadAnchor, originalNext);

  return gotoChainHead != NULL ? gotoChainHead : gotoChainHeadAnchor;
}

/* 1. create top label to loop back to
   2. do boolean expression
   3. do goto token that checks boolean and goes to end label
   4. insert statements
   5. add goto token that goes to top label
   6. end label */
TREE* expand_until_statement(CSOUND* csound, TREE* current,
                             TYPE_TABLE* typeTable, int32_t dowhile,
                             LOOP_JUMP_TARGETS* targets)
{
  TREE* anchor = NULL;
  TREE* expressionNodes = NULL;

  TREE* gotoToken;

  int32 topLabelCounter = next_label(csound);
  int32 endLabelCounter = next_label(csound);
  TREE* tempRight = current->right;
  TREE* last = NULL;
  TREE* labelEnd;
  TREE* condition;
  int32_t gotoType;

  anchor = create_synthetic_label(csound, topLabelCounter);
  typeTable->labelList = csoundParserCons(csound,
                                 csoundParserStrdup(csound, anchor->value->lexeme),
                                 typeTable->labelList);

  expressionNodes = create_boolean_expression(
    csound,
    current->left,
    current->line,
    current->locn,
    typeTable,
    boolean_expression_is_init_rate(csound, current->left, typeTable)
  );
  if (expressionNodes == NULL) {
    return NULL;
  }
  condition = append_condition(&anchor, expressionNodes);
  last = tree_tail(anchor);
  gotoType = condition_is_perf_rate(csound, expressionNodes, condition,
                                    typeTable);

  labelEnd = create_synthetic_label(csound, endLabelCounter);
  typeTable->labelList = csoundParserCons(csound,
                                 csoundParserStrdup(csound, labelEnd->value->lexeme),
                                 typeTable->labelList);
  gotoToken =
    create_goto_token(csound,
                      condition->value->lexeme,
                      labelEnd,
                      gotoType+0x8000*dowhile,
                      typeTable->localPool == typeTable->instr0LocalPool);
  gotoToken->next = tempRight;
  gotoToken->right->next = labelEnd;


  last = tree_append(last, gotoToken);
  last = tree_tail(last);


  labelEnd = create_synthetic_label(csound, endLabelCounter);
  TREE *labelEndIdent = create_synthetic_ident(csound,
                                               endLabelCounter);
  TREE *topLabel = create_synthetic_ident(csound,
                                          topLabelCounter);
  TREE *gotoTopLabelToken = create_simple_goto_token(csound,
                                                     topLabel,
                                                     (gotoType==1 ? 0 : 1),
                                                     typeTable->localPool == typeTable->instr0LocalPool);

  tree_append(last, gotoTopLabelToken);
  gotoTopLabelToken->next = labelEnd;


  labelEnd->next = current->next;
  targets->continueTargetIdent = topLabel;
  targets->breakTargetIdent = labelEndIdent;
  targets->breakTargetLabel = labelEnd;
  targets->gotoType = (gotoType==1 ? 0 : 1);
  return anchor;
}

/* ---- for-in over a literal range: lower to a counter loop ---- */

/* Copy an expression subtree and detach it from the argument chain it came
   from, so it cannot capture the statements that follow the loop. */
static TREE *copy_range_arg(CSOUND *csound, TREE *node) {
  TREE *copy = copy_node(csound, node);
  if (copy != NULL) copy->next = NULL;
  return copy;
}

static TREE *range_assign(CSOUND *csound, TREE *left, TREE *right) {
  TREE *assign = create_empty_token(csound);
  assign->value = make_token(csound, "=", NULL);
  assign->type = T_ASSIGNMENT;
  assign->value->type = T_ASSIGNMENT;
  assign->left = left;
  assign->right = right;
  return assign;
}

static TREE *range_ident(CSOUND *csound, const char *name) {
  TREE *ident = create_empty_token(csound);
  ident->value = make_token(csound, (char *)name, NULL);
  ident->type = T_IDENT;
  ident->value->type = T_IDENT;
  return ident;
}

static TREE *range_synth_var(CSOUND *csound, TYPE_TABLE *typeTable,
                             int32_t isPerfRate, char **nameOut) {
  char *name = create_synthetic_var_name(csound, next_label(csound),
                                         isPerfRate ? 'k' : 'i');
  add_arg(csound, name, isPerfRate ? "k" : "i", typeTable, NULL);
  *nameOut = name;
  return range_ident(csound, name);
}

static TREE *range_label(CSOUND *csound, TYPE_TABLE *typeTable,
                         int32_t counter, int32_t isPerfRate, int32_t declare) {
  TREE *label = create_synthetic_label(csound, counter);
  label->type = LABEL_TOKEN;
  label->value->type = LABEL_TOKEN;
  if (declare) {
    CS_VARIABLE *var = csoundCreateVariable(
      csound, csound->typePool, isPerfRate ? &CS_VAR_TYPE_K : &CS_VAR_TYPE_I,
      label->value->lexeme, NULL);
    csoundAddVariable(csound, typeTable->localPool, var);
  }
  typeTable->labelList =
    csoundParserCons(csound, csoundParserStrdup(csound, label->value->lexeme),
                     typeTable->labelList);
  return label;
}

static TREE *range_int(CSOUND *csound, int32_t value) {
  char lexeme[16];
  TREE *node = create_empty_token(csound);
  snprintf(lexeme, sizeof(lexeme), "%" PRIi32, value);
  node->value = make_token(csound, lexeme, NULL);
  node->value->value = value;
  node->type = INTEGER_TOKEN;
  node->value->type = INTEGER_TOKEN;
  return node;
}

static TREE *range_one(CSOUND *csound) {
  return range_int(csound, 1);
}

/* Sign of a compile-time constant step, with the default step of 1. */
static int32_t range_step_sign(TREE *node, cs_double *value) {
  if (node == NULL) {
    *value = 1.0;
    return 1;
  }
  if ((node->type == INTEGER_TOKEN || node->type == NUMBER_TOKEN) &&
      node->value != NULL) {
    /* Read the literal's spelling, as the constant pool does. The lexer's
       32-bit integer cache overflows for a step such as 2147483648 and would
       otherwise turn its positive sign negative. */
    if (node->value->lexeme != NULL)
      *value = csoundStrtod(node->value->lexeme, NULL);
    else if (node->type == NUMBER_TOKEN)
      *value = node->value->fvalue;
    else
      *value = (cs_double)node->value->value;
    return 1;
  }
  if (node->type == S_UPLUS && node->right != NULL)
    return range_step_sign(node->right, value);
  if (node->type == S_UMINUS && node->right != NULL &&
      range_step_sign(node->right, value)) {
    *value = -*value;
    return 1;
  }
  return 0;
}

static TREE *expand_range_for_statement(CSOUND *csound, TREE *current,
                                        TYPE_TABLE *typeTable,
                                        int32_t isPerfRate,
                                        LOOP_JUMP_TARGETS *targets,
                                        int32_t stepSign) {
  TREE *range = current->right->left;
  TREE *startExpr = copy_range_arg(csound, range->right);
  TREE *endExpr = copy_range_arg(csound, range->right->next);
  TREE *stepExpr = range->right->next->next != NULL
    ? copy_range_arg(csound, range->right->next->next) : NULL;
  int32_t hasIndex = current->left->next != NULL;
  char *sName = NULL, *eName = NULL, *dName = NULL, *prevName = NULL;
  char *aName = NULL;
  TREE *sIdent = range_synth_var(csound, typeTable, isPerfRate, &sName);
  TREE *eIdent = range_synth_var(csound, typeTable, isPerfRate, &eName);
  TREE *dIdent = range_synth_var(csound, typeTable, isPerfRate, &dName);
  TREE *prevIdent = range_synth_var(csound, typeTable, isPerfRate, &prevName);
  TREE *aIdent = NULL;

  /* Hoist the bounds and step out of the loop: expression expansion must not
     re-evaluate them once per iteration. */
  TREE *anchor = range_assign(csound, copy_node(csound, sIdent), startExpr);
  TREE *last = anchor;
  last->next = range_assign(csound, copy_node(csound, eIdent), endExpr);
  last = last->next;
  last->next = range_assign(csound, copy_node(csound, dIdent),
                            stepExpr != NULL ? stepExpr : range_one(csound));
  last = last->next;
  if (stepSign < 0) {
    aIdent = range_synth_var(csound, typeTable, isPerfRate, &aName);
    TREE *negated = make_node(csound, current->line, current->locn,
                              S_UMINUS, NULL, copy_node(csound, dIdent));
    last->next = range_assign(csound, copy_node(csound, aIdent), negated);
    last = last->next;
  }

  int32_t loopCount = next_label(csound);
  int32_t contCount = next_label(csound);
  int32_t breakCount = next_label(csound);
  TREE *loopLabel = range_label(csound, typeTable, loopCount, isPerfRate, 1);
  TREE *contLabel = range_label(csound, typeTable, contCount, isPerfRate, 0);
  TREE *breakLabel = range_label(csound, typeTable, breakCount, isPerfRate, 0);
  TREE *contIdent = create_synthetic_ident(csound, contCount);
  TREE *breakIdent = create_synthetic_ident(csound, breakCount);

  /* A range whose direction cannot reach the end executes zero times. Enter an
     ascending range only when start <= end, and a descending one only when
     start >= end. Negating the comparison also skips a range with a NaN bound,
     which no comparison against it can satisfy. */
  TREE *reachesEnd = make_node(csound, current->line, current->locn,
                               stepSign > 0 ? S_LE : S_GE,
                               copy_node(csound, sIdent),
                               copy_node(csound, eIdent));
  TREE *emptyExpr = make_node(csound, current->line, current->locn,
                              S_UNOT, reachesEnd, NULL);
  TREE *emptyNodes = create_boolean_expression(
    csound, emptyExpr, current->line, current->locn, typeTable,
    boolean_expression_is_init_rate(csound, emptyExpr, typeTable));
  if (emptyNodes == NULL) return NULL;
  TREE *cond = append_condition(&anchor, emptyNodes);
  last = tree_tail(anchor);
  TREE *emptyGoto = create_goto_token(
    csound, cond->value->lexeme, breakIdent,
    condition_is_perf_rate(csound, emptyNodes, cond, typeTable) ? 1 : 0,
    typeTable->localPool == typeTable->instr0LocalPool);
  emptyGoto->right->next = copy_node(csound, breakIdent);
  last->next = emptyGoto;
  last = emptyGoto;

  /* The user's value variable is the iteration counter in both forms, so a
     body assignment to it changes the remaining iterations, as it would in
     the equivalent while loop. The optional index keeps its own counter. */
  TREE *valueIdent = current->left;
  TREE *indexIdent = NULL;
  if (hasIndex) {
    char *indexName = current->left->next->value->lexeme;
    indexIdent = range_ident(csound, indexName);
    CS_VARIABLE *old = find_var_from_pools(csound, indexName, indexName,
                                           typeTable);
    if (old != NULL)
      csound->Warning(csound, Str("redefining variable %s in loop (type: %s)\n"
                                  "\t - now using %s type, line %d\n"),
                      old->varName, old->varType->varTypeName,
                      isPerfRate ? "k" : "i", current->line);
    add_arg(csound, indexName, isPerfRate ? "k" : "i", typeTable, NULL);
    /* Detach the index from the value identifier before it is copied: a copy
       would carry it as a second output, turning the single value assignment
       into a multi-output assignment (minit at control rate). The index is
       initialised by its own assignment below. */
    current->left->next = NULL;
  }

  last->next = range_assign(csound, copy_node(csound, valueIdent),
                            copy_node(csound, sIdent));
  last = last->next;
  if (hasIndex) {
    /* The optional index counts completed iterations, as the array index
       did. */
    last->next = range_assign(csound, indexIdent, range_int(csound, 0));
    last = last->next;
  }
  last->next = loopLabel;
  last = loopLabel;

  if (current->right->right != NULL) {
    last->next = current->right->right;
    last = tree_tail(last);
  }
  last->next = contLabel;
  last = contLabel;

  if (hasIndex) {
    TREE *increment = create_empty_token(csound);
    increment->value = make_token(csound, "##addin", NULL);
    increment->type = S_ADDIN;
    increment->value->type = S_ADDIN;
    increment->left = copy_node(csound, indexIdent);
    increment->right = range_one(csound);
    last->next = increment;
    last = increment;
  }

  /* Remember the value the iteration works with before the loop opcode steps
     it. On a normal exit the counter is either one step past the last value or,
     when the step could not move it, still equal to the pre-step value; the
     saved value restores the last iteration's value in both cases without
     reconstructing it by inverse arithmetic. */
  last->next = range_assign(csound, copy_node(csound, prevIdent),
                            copy_node(csound, valueIdent));
  last = last->next;

  TREE *loopOp = create_opcode_token(
    csound, stepSign > 0 ? (isPerfRate ? "loople.k" : "loople.i")
                         : (isPerfRate ? "loopge.k" : "loopge.i"));
  loopOp->right = copy_node(csound, valueIdent);
  loopOp->right->next = stepSign > 0 ? copy_node(csound, dIdent)
                                     : copy_node(csound, aIdent);
  loopOp->right->next->next = copy_node(csound, eIdent);
  loopOp->right->next->next->next =
    range_ident(csound, loopLabel->value->lexeme);
  last->next = loopOp;

  /* The array lowering left the loop variable holding the last value it read
     and the index counting completed iterations. A break jumps to the end
     label and keeps the value of the iteration it left from, so both restores
     run only on a normal exit. */
  TREE *fixup = range_assign(csound, copy_node(csound, valueIdent),
                            copy_node(csound, prevIdent));
  loopOp->next = fixup;
  last = fixup;

  /* The index counter is restored with its own statement, separate from the
     value counter's. */
  if (hasIndex) {
    TREE *indexFixup = create_empty_token(csound);
    indexFixup->value = make_token(csound, "##subin", NULL);
    indexFixup->type = S_SUBIN;
    indexFixup->value->type = S_SUBIN;
    indexFixup->left = copy_node(csound, indexIdent);
    indexFixup->right = range_one(csound);
    last->next = indexFixup;
    last = indexFixup;
  }
  last->next = breakLabel;
  breakLabel->next = current->next;

  csound->Free(csound, sName);
  csound->Free(csound, eName);
  csound->Free(csound, dName);
  csound->Free(csound, prevName);
  if (aName != NULL) csound->Free(csound, aName);

  targets->continueTargetIdent = contIdent;
  targets->breakTargetIdent = breakIdent;
  targets->breakTargetLabel = breakLabel;
  targets->gotoType = (isPerfRate == 1 ? 0 : 1);

  return anchor;
}

TREE* expand_for_statement(CSOUND* csound, TREE* current, TYPE_TABLE* typeTable,
                           char* arrayArgType, LOOP_JUMP_TARGETS* targets) {

  const CS_TYPE *iType = &CS_VAR_TYPE_I;
  const CS_TYPE *kType = &CS_VAR_TYPE_K;
  const CS_TYPE *aType = &CS_VAR_TYPE_A;
  const CS_TYPE *sType = &CS_VAR_TYPE_S;
  const CS_TYPE *xType = &CS_VAR_TYPE_COMPLEX;
  const CS_TYPE *arrayType =
    csoundGetTypeWithVarTypeName(csound->typePool, arrayArgType);
  int32_t isPerfRate = 0;

  // these array types generated perf-time loops
  if(arrayType == aType || arrayType == kType ||
     arrayType == &CS_VAR_TYPE_B || arrayType == xType) isPerfRate = 1;
  else isPerfRate = 0;

  // if an index var is given, we use it to define the loop time (i or k)
  if (current->left->next != NULL) {
    char *vartype;
    int32_t isItime = !isPerfRate;
    char *indexLexeme = current->left->next->value->lexeme;
    vartype = current->left->next->value->optype;
    if(vartype)
      isPerfRate = strcmp("k",vartype) == 0 ? 1 : 0;
    // an undeclared, unannotated k-prefixed index name asks for control rate,
    // the same way the value variable's prefix does
    else if (indexLexeme != NULL && indexLexeme[0] == 'k' &&
             find_var_from_pools(csound, indexLexeme, indexLexeme,
                                 typeTable) == NULL)
      isPerfRate = 1;
    if(isPerfRate == 0 &&
       isItime == 0) {
      synterr(csound, Str("cannot run a perf-time loop"
              " with an i-time index, line %d\n"),
              current->line);
      csoundLongJmp(csound, 0);
    }
  }

  /* A for-in over a literal range needs no array: lower it to a counter loop.
     A dynamic step still uses the array path, which handles it at the right
     rate and keeps genarray's zero-step diagnostic. */
  TREE *rangeExpr = current->right->left;
  cs_double stepValue = 1.0;
  /* A counter can only stand in for the sequence when the value and the loop
     share a rate: a k index over i values, say, needs the array to read
     from. */
  int32_t valueIsPerfRate = (arrayType == kType);
  int32_t valueRateMatches = (arrayType == iType || arrayType == kType) &&
                             valueIsPerfRate == isPerfRate;
  if (valueRateMatches && rangeExpr != NULL &&
      rangeExpr->type == T_FUNCTION && rangeExpr->value != NULL &&
      rangeExpr->value->value == 1 && rangeExpr->value->lexeme != NULL &&
      !strcmp(rangeExpr->value->lexeme, "genarray") &&
      rangeExpr->right != NULL && rangeExpr->right->next != NULL &&
      range_step_sign(rangeExpr->right->next->next, &stepValue) &&
      stepValue != 0.0) {
    return expand_range_for_statement(csound, current, typeTable, isPerfRate,
                                      targets, stepValue > 0.0 ? 1 : -1);
  }

  char* op = (char *)csound->Malloc(csound, 10);
  // create index counter
  TREE *indexAssign = create_empty_token(csound);
  indexAssign->value = make_token(csound, "=", NULL);
  indexAssign->type = T_ASSIGNMENT;
  indexAssign->value->type = T_ASSIGNMENT;
  char *indexName = create_synthetic_var_name(csound,next_label(csound),
                                              isPerfRate ? 'k' : 'i');
  TREE *indexIdent = create_empty_token(csound);
  indexIdent->value = make_token(csound, indexName, NULL);
  indexIdent->type = T_IDENT;
  indexIdent->value->type = T_IDENT;
  TREE *zeroToken = create_empty_token(csound);
  zeroToken->value = make_token(csound, "0", NULL);
  zeroToken->value->value = 0;
  zeroToken->type = INTEGER_TOKEN;
  zeroToken->value->type = INTEGER_TOKEN;
  indexAssign->left = indexIdent;
  indexAssign->right = zeroToken;

  TREE *arrayAssign = create_empty_token(csound);
  arrayAssign->value = make_token(csound, "=", NULL);
  arrayAssign->type = T_ASSIGNMENT;
  arrayAssign->value->type = T_ASSIGNMENT;

  // this array holds the data for each iteration
  // the array type generally matches the loop var type
  // with the exception of 'i' and 'k' which may be used interchangeably
  char *arrayName = create_synthetic_array_var_name(csound,next_label(csound),'x');
  TREE *arrayIdent = create_empty_token(csound);
  arrayIdent->value = make_token(csound, arrayName, NULL);
  arrayIdent->type = T_ARRAY_IDENT;
  arrayIdent->value->type = T_ARRAY_IDENT;
  add_array_arg(csound, arrayName, arrayArgType, 1, typeTable);

  arrayAssign->left = arrayIdent;
  arrayAssign->right = current->right->left;
  indexAssign->next = arrayAssign;

  TREE *arrayLength = create_empty_token(csound);
  arrayLength->value = make_token(csound, "=", NULL);
  arrayLength->type = T_ASSIGNMENT;
  arrayLength->value->type = T_ASSIGNMENT;
  char *arrayLengthName = create_synthetic_var_name(csound,next_label(csound),
                                                    isPerfRate ? 'k' : 'i');
  TREE *arrayLengthIdent = create_empty_token(csound);
  arrayLengthIdent->value = make_token(csound, arrayLengthName, NULL);
  arrayLengthIdent->type = T_IDENT;
  arrayLengthIdent->value->type = T_IDENT;
  arrayLength->left = arrayLengthIdent;
  TREE *arrayLengthFn = create_empty_token(csound);
  arrayLengthFn->value = make_token(csound, "lenarray", NULL);
  arrayLengthFn->type = T_FUNCTION;
  arrayLengthFn->value->type = T_FUNCTION;
  TREE *arrayLengthArrayIdent = copy_node(csound, arrayIdent);
  arrayLengthFn->right = arrayLengthArrayIdent;
  arrayLength->right = arrayLengthFn;
  arrayAssign->next = arrayLength;

  TREE* loopLabel = create_synthetic_label(csound, next_label(csound));
  loopLabel->type = LABEL_TOKEN;
  loopLabel->value->type = LABEL_TOKEN;
  CS_VARIABLE *loopLabelVar =
    csoundCreateVariable(csound, csound->typePool, isPerfRate ? kType : iType,
                         loopLabel->value->lexeme, NULL);
  csoundAddVariable(csound, typeTable->localPool, loopLabelVar);
  typeTable->labelList =
    csoundParserCons(csound, csoundParserStrdup(csound, loopLabel->value->lexeme),
                                 typeTable->labelList);
  arrayLength->next = loopLabel;

  // handle case where user provided an index identifier
  int32_t hasOptionalIndex = 0;
  if (current->left->next != NULL) {
    CS_VARIABLE* var = find_var_from_pools(csound, current->left->next->value->lexeme,
                                        current->left->next->value->lexeme, typeTable);
    // variable will replace any existing variable
    if(var != NULL)
    csound->Warning(csound, Str("redefining variable %s in loop (type: %s)\n"
		            "\t - now using %s type, line %d\n"),
		              var->varName,  var->varType->varTypeName,
		              isPerfRate ? "k" : "i", current->line);
    add_arg(csound, current->left->next->value->lexeme, isPerfRate ? "k" : "i", typeTable, NULL);
    hasOptionalIndex = 1;
    TREE *optionalUserIndexAssign = create_empty_token(csound);
    optionalUserIndexAssign->value = make_token(csound, "=", NULL);
    optionalUserIndexAssign->type = T_ASSIGNMENT;
    optionalUserIndexAssign->value->type = T_ASSIGNMENT;
    optionalUserIndexAssign->left = current->left->next;
    optionalUserIndexAssign->right = copy_node(csound, indexIdent);
    current->left->next = NULL;
    loopLabel->next = optionalUserIndexAssign;
  }

  char* array_get = isPerfRate ? "##array_get" :
    (arrayType == sType ? "##array_geti" : "##array_get");
  TREE* arrayGetStatement = create_opcode_token(csound, array_get);
  arrayGetStatement->left = current->left;

  arrayGetStatement->right = copy_node(csound, arrayIdent);
  arrayGetStatement->right->next = copy_node(csound, indexIdent);
  if (hasOptionalIndex) {
    loopLabel->next->next = arrayGetStatement;
  } else {
    loopLabel->next = arrayGetStatement;
  }
  arrayGetStatement->next = current->right->right;

  int32_t continueTargetCounter = next_label(csound);
  TREE* continueTargetLabel = create_synthetic_label(csound, continueTargetCounter);
  typeTable->labelList = csoundParserCons(csound,
                                 csoundParserStrdup(csound, continueTargetLabel->value->lexeme),
                                 typeTable->labelList);
  TREE* continueTargetIdent = create_synthetic_ident(csound, continueTargetCounter);

  int32_t breakTargetCounter = next_label(csound);
  TREE* breakTargetLabel = create_synthetic_label(csound, breakTargetCounter);
  typeTable->labelList = csoundParserCons(csound,
                                 csoundParserStrdup(csound, breakTargetLabel->value->lexeme),
                                 typeTable->labelList);
  TREE* breakTargetIdent = create_synthetic_ident(csound, breakTargetCounter);

  TREE* tail = tree_tail(current->right->right);
  if (tail == NULL)
    tail = arrayGetStatement;
  tail->next = continueTargetLabel;

  strNcpy(op, isPerfRate ? "looplt.k" : "looplt.i", 10);
  TREE* loopLtStatement = create_opcode_token(csound, op);
  continueTargetLabel->next = loopLtStatement;

  TREE* indexArgToken = copy_node(csound, indexIdent);
  loopLtStatement->right = indexArgToken;
  // VL: need to set the next statement after loop
  loopLtStatement->next = breakTargetLabel;
  breakTargetLabel->next = current->next;

  // loop less-than arg1: increment by 1
  TREE *oneToken = create_empty_token(csound);
  oneToken->value = make_token(csound, "1", NULL);
  oneToken->value->value = 1;
  oneToken->type = INTEGER_TOKEN;
  oneToken->value->type = INTEGER_TOKEN;
  indexArgToken->next = oneToken;

  // loop less-than arg2: max iterations (length of the array)
  TREE* arrayLengthArgToken = copy_node(csound, arrayLengthIdent);

  oneToken->next = arrayLengthArgToken;

  // loop less-than arg3: goto label
  TREE *labelGotoIdent = create_empty_token(csound);
  labelGotoIdent->value = make_token(csound, loopLabel->value->lexeme, NULL);
  labelGotoIdent->type = T_IDENT;
  labelGotoIdent->value->type = T_IDENT;
  arrayLengthArgToken->next = labelGotoIdent;


  csound->Free(csound, indexName);
  csound->Free(csound, arrayName);
  csound->Free(csound, arrayLengthName);
  csound->Free(csound, op);

  targets->continueTargetIdent = continueTargetIdent;
  targets->breakTargetIdent = breakTargetIdent;
  targets->breakTargetLabel = breakTargetLabel;
  targets->gotoType = (isPerfRate == 1 ? 0 : 1);

  return indexAssign;
}

int32_t is_statement_expansion_required(TREE* root) {
  TREE* current = root->right;
  while (current != NULL) {
    if (is_boolean_expression_node(current) || is_expression_node(current)) {
      return 1;
    }
    // Check for struct array member read: array[index].member
    if (current->type == STRUCT_EXPR &&
        struct_expr_has_array_root(current)) {
      return 1;
    }
    current = current->next;
  }

  /*  VL: do we  need  to always expand  ARRAY expressions?
      would this lead to unecessary copying at times?
   */
  current = root->left;
  while (current != NULL) {
    if (current->type == T_ARRAY) {
      return 1;
    }
    current = current->next;
  }
  return 0;
}

TREE* convert_break_to_goto(CSOUND* csound, LOOP_JUMP_TARGETS* targets, int32_t inZero) {
  return create_simple_goto_token(csound, copy_node(csound, targets->breakTargetIdent), targets->gotoType, inZero);
}

TREE* convert_continue_to_goto(CSOUND* csound, LOOP_JUMP_TARGETS* targets, int32_t inZero) {
  return create_simple_goto_token(csound, copy_node(csound, targets->continueTargetIdent), targets->gotoType, inZero);
}
