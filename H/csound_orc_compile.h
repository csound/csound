/*
    csound_orc_compile.h:

    Copyright (C) 2025 by Victor Lazzarini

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

#ifndef CSOUND_ORC_COMPILE_H
#define CSOUND_ORC_COMPILE_H

/* Compiler-owned definitions have a private tail. Keep the public INSTRTXT
   prefix intact (including the engine's embedded instxtanchor sentinel). */
typedef struct {
  INSTRTXT text;
  INSDS *live_instances;
  struct jit_template *jit; /* compiled code, or NULL: see jit.h */
  volatile long created; /* instances by create or play, in no list of these */
  struct getter_use *getterUses;
  size_t getterCount;
  int32_t merging; /* the merge that adds it is not done with it yet */
} COMPILED_INSTR;

int32_t get_pfield(CSOUND *csound, ENGINE_STATE *engineState,
                   INSTRTXT *ip, char *s);
int32_t tree_arg_list_count(TREE *root);
int32_t args_required(const char* argString);
int32_t same_overload_args(const char *found, const char *required);
char** split_args(CSOUND* csound, const char* argString);
void free_split_args(CSOUND *csound, char **args);
char* get_struct_expr_string(CSOUND* csound, TREE* structTree);
CS_VARIABLE *add_global_variable(CSOUND *csound, ENGINE_STATE *engineState,
                                 const CS_TYPE *type, char *name,
                                 const void *typeArg);
void *find_or_add_constant(CSOUND *csound, CS_HASH_TABLE *constantsPool,
                           const char *name, cs_float value);
int32_t free_instrtxt(CSOUND *csound, INSTRTXT *instrtxt);
int32_t csound_compile_tree(CSOUND *csound, TREE *root, int32_t async);
int32_t csound_compile_orc(CSOUND *csound, const char *str, int32_t async);
/* The global code of the last successful compile on this thread. */
const INSTRTXT *last_compiled_global_code(void);
uint8_t file_to_int(CSOUND *csound, const char *name);
void named_instr_assign_numbers(CSOUND *csound, ENGINE_STATE *engineState);
/* Give CSOUND_ERROR if the compilation cannot join what was merged since. */
int32_t merge_state(CSOUND *csound, ENGINE_STATE *engineState,
                    TYPE_TABLE *typetable);
int32_t merge_state_realtime(CSOUND *csound, ENGINE_STATE *engineState,
                             TYPE_TABLE *typetable);
#endif
