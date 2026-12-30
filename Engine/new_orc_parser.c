/*
    new_orc_parser.c:

    Copyright (C) 2006
    Steven Yi
    Modifications 2009 by Christopher Wilson for multicore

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
#include "corfile.h"
#include "score_param.h"
#include "csound_orc_semantics.h"
#include "csound_orc_structs.h"
#include "new_orc_parser.h"
#include "csmodule.h"
#include "opcode.h"

#if defined(HAVE_DIRENT_H)
#  include <dirent.h>
#endif

#if defined(WIN32) && !defined(__CYGWIN__)
#  include <io.h>
#  include <direct.h>
#endif

uint64_t make_location(PRE_PARM *qq)
{
    int32_t d = qq->depth;
    uint64_t loc = 0;
    int32_t n = (d>8?d-7:0);
    for (; n<=d; n++) {
      loc = (loc<<8)+(qq->lstack[n]);
    }
    return loc;
}

// Code to add #includes of UDOs
static void add_include_udo_dir(CSOUND *csound, CORFIL *xx)
{
#if defined(HAVE_DIRENT_H)
    char *dir = getenv("CS_UDO_DIR");
    if (dir) {
      DIR *udo = opendir(dir);
      if (udo) {
        struct dirent *f;
        CORFIL *tmp = corfile_create_w(csound);
        corfile_puts(csound, "#line 0\n", tmp);
        while ((f = readdir(udo)) != NULL) {
          char *fname = &(f->d_name[0]);
          int32_t n = (int32_t)strlen(fname);
          if (n > 4 && (strcmp(&fname[n-4], ".udo") == 0)) {
            corfile_puts(csound, "#include \"", tmp);
            corfile_puts(csound, dir, tmp);
            corfile_puts(csound, "/", tmp);
            corfile_puts(csound, fname, tmp);
            corfile_puts(csound, "\"\n", tmp);
          }
        }
        closedir(udo);
        corfile_puts(csound, "###\n", tmp);
        corfile_preputs(csound, corfile_body(tmp), xx);
        corfile_rm(csound, &tmp);
      }
    }
#endif
}

/* Install the definitions preceding 'end' with the registry locked. Another
   parse may have defined a name since our snapshot, even if it was absent
   then. Keep just one definition so #undef cannot reveal an older one. */
static void install_macros(CSOUND *csound, MACRO *first, MACRO *end)
{
    if (first == end) return;
    MACRO **link = &first;
    while (*link != end) {
      csound_pre_undef_macro_quiet(csound, &csound->orc_macros, (*link)->name);
      link = &(*link)->next;
    }
    *link = csound->orc_macros;
    csound->orc_macros = first;
}

/* The macros persist from one parse to the next, and other threads may be
   parsing: each works on a copy, and publishes what it changed. */
static void inherit_macros(CSOUND *csound, PRE_PARM *qq)
{
    MACRO **link = &qq->macros;
    /* Invalid options can jump out of the preprocessor. Decode them before
       taking the registry mutex, including any host message callbacks. */
    MACRO *options = NULL;
    csound_pre_init_cli_macros(csound, &options, csound->omacros, "--omacro");
    TABLES_HOLD hold;
    compile_tables_lock(csound, &hold);
    cs_init_math_constants_macros(csound);
    install_macros(csound, options, NULL);
    for (const MACRO *mm = csound->orc_macros; mm != NULL; mm = mm->next) {
      size_t size = sizeof(MACRO) + (size_t)mm->margs * sizeof(char *);
      MACRO *copy = csound->Calloc(csound, size);
      copy->name = csoundStrdup(csound, mm->name);
      copy->body = csoundStrdup(csound, mm->body);
      copy->margs = mm->margs;
      copy->acnt = mm->acnt;
      for (int32_t i = 0; i < mm->acnt; i++)
        copy->arg[i] = csoundStrdup(csound, mm->arg[i]);
      *link = copy;
      link = &copy->next;
    }
    compile_tables_unlock(&hold);
    qq->inherited = qq->macros;
}

static void publish_macros(CSOUND *csound, PRE_PARM *qq)
{
    CONS_CELL *cell;
    TABLES_HOLD hold;
    compile_tables_lock(csound, &hold);
    for (cell = qq->undefined; cell != NULL; cell = cell->next)
      csound_pre_undef_macro_quiet(csound, &csound->orc_macros, cell->value);
    install_macros(csound, qq->macros, qq->inherited);
    compile_tables_unlock(&hold);
    csound_pre_delete_macro_list(csound, &qq->inherited);
    qq->macros = NULL;
    cs_cons_free_complete(csound, qq->undefined);
    qq->undefined = NULL;
}

static void free_preprocessor(CSOUND *csound, PRE_PARM *qq)
{
    if (qq->yyscanner != NULL) {
      csound_pre_delete_buffers(qq->yyscanner);
      csound_prelex_destroy(qq->yyscanner);
    }
    csound->Free(csound, qq->buffers.parents);
    while (qq->ifdefStack != NULL) {
      IFDEFSTACK *entry = qq->ifdefStack;
      qq->ifdefStack = entry->prv;
      csound->Free(csound, entry);
    }
    if (qq->pending_macro != NULL) {
      MACRO *macro = qq->pending_macro;
      csound->Free(csound, macro->name);
      csound->Free(csound, macro->body);
      for (int32_t i = 0; i < macro->acnt; ++i)
        csound->Free(csound, macro->arg[i]);
      csound->Free(csound, macro);
    }
    csound->Free(csound, qq->macro_name_buffer);
    csound_pre_free_macro_args(csound, &qq->macros, qq->pending_arguments,
                              qq->pending_argument_count);
    for (uint32_t i = qq->macro_stack_ptr; i > 0; --i)
      csound_pre_free_macro_args(csound, &qq->macros, qq->alt_stack[i - 1].s,
                                qq->alt_stack[i - 1].n);
    /* Includes save their previous path in the macro stack. Compare the
       borrowed root by identity: an include may also allocate ".". */
    if (qq->path != NULL && qq->path != qq->initial_path)
      free(qq->path);
    for (uint32_t i = 0; i < qq->macro_stack_ptr; ++i) {
      char *path = qq->alt_stack[i].path;
      if (path != NULL && path != qq->initial_path)
        free(path);
    }
    csound->Free(csound, qq->alt_stack);
    corfile_rm(csound, &qq->source);
    publish_macros(csound, qq);
}

static int32_t preprocess_orc(CSOUND *csound, const char *str, PRE_PARM *qq)
{
      TABLES_HOLD hold;
      /* A failed live edit must not carry errors into the next request. */
      *orc_error_count() = 0;
      qq->csound = csound;
      csound_prelex_init(&qq->yyscanner);
      csound_preset_extra(qq, qq->yyscanner);
      qq->line = csound->orcLineOffset;
      qq->expanded = corfile_create_w(csound);
      /* The host may have left a text here: for this parse if it brings
         none. */
      compile_tables_lock(csound, &hold);
      qq->source = csound->orchstr;
      csound->orchstr = NULL;
      compile_tables_unlock(&hold);
      file_to_int(csound, "**unknown**");
      if (str==NULL) {
        char bb[80];
        if (UNLIKELY(qq->source==NULL && !csound->oparms->daemon))
          csound->Die(csound,
                      Str("parser: failed to open input file %s\n"),
                      csound->orchname);
        else if (qq->source==NULL && csound->oparms->daemon)  return CSOUND_ERROR;

        add_include_udo_dir(csound, qq->source);
        if (csound->orchname==NULL ||
            csound->orchname[0]=='\0') csound->orchname = csound->csdname;
        /* We know this is the start so stack is empty so far */
        snprintf(bb, 80, "#source %d\n",
                qq->lstack[0] = file_to_int(csound, csound->orchname));
        corfile_puts(csound, bb, qq->expanded);
        snprintf(bb, 80, "#line %d\n", csound->orcLineOffset);
        corfile_puts(csound, bb, qq->expanded);
      }
      else {
        char bb[80];
        if (qq->source == NULL || corfile_body(qq->source) == NULL)
          qq->source = corfile_create_w(csound);
        else
          corfile_reset(qq->source);
        snprintf(bb, 80, "#line %d\n", csound->orcLineOffset);
        corfile_puts(csound, bb, qq->source);
        corfile_puts(csound, str, qq->source);
        corfile_puts(csound, "\n#exit\n", qq->source);
        corfile_putc(csound, '\0', qq->source);
        corfile_putc(csound, '\0', qq->source);
      }
      if(csoundGetDebug(csound) & DEBUG_PARSER)
	csoundMessage(csound, "Calling preprocess on:\n %s \n",
              corfile_body(qq->source));
      inherit_macros(csound, qq);
      csound_prelex(csound, qq->yyscanner);
      if (UNLIKELY(qq->ifdefStack != NULL)) {
        csound->Message(csound, Str("Unmatched #ifdef or #ifndef\n"));
        csound->LongJmp(csound, 1);
      }
      if(csoundGetDebug(csound) & DEBUG_PARSER)
	csoundMessage(csound, "preprocessing result: \n %s\n",
                       corfile_body(qq->expanded));
    /* Some WASI file errors return instead of jumping. Reject them before
       the parser replaces the error count with its own error count. */
    return *orc_error_count() ? CSOUND_ERROR : CSOUND_SUCCESS;
}

static int32_t preprocess_orc_scoped(CSOUND *csound, const char *str,
                                     CORFIL **expanded)
{
#ifdef CSOUND_WASI_REALTIME
    CSOUND_WASI_COMPILE_JUMP *parent = csoundWasiCompileJumpContext(csound);
    if (parent != NULL && parent->enabled) {
      /* Keep resources in heap storage: automatic variables modified after
         setjmp have indeterminate values after a jump. Recover while the
         scanner and partial macro definition still have an owner. */
      PRE_PARM *qq = csound->Calloc(csound, sizeof(PRE_PARM));
      CSOUND_WASI_COMPILE_JUMP context;
      int32_t result;
      context.csound = csound;
      context.enabled = 1;
      context.execution = opcode_execution_current();
      csoundWasiSwapCompileJumpContext(&context);
      if (setjmp(context.target)) {
        result = CSOUND_ERROR;
        *orc_error_count() = 0;
      } else {
        result = preprocess_orc(csound, str, qq);
      }
      csoundWasiSwapCompileJumpContext(parent);
      free_preprocessor(csound, qq);
      if (result != CSOUND_SUCCESS)
        corfile_rm(csound, &qq->expanded);
      *expanded = qq->expanded;
      csound->Free(csound, qq);
      return result;
    }
#endif
    PRE_PARM qq = {0};
    int32_t result = preprocess_orc(csound, str, &qq);
    free_preprocessor(csound, &qq);
    if (result != CSOUND_SUCCESS)
      corfile_rm(csound, &qq.expanded);
    *expanded = qq.expanded;
    return result;
}

/* These pools have not reached compilation. Each variable and name was
   allocated by csoundCreateVariable; type descriptors are borrowed. Walk the
   list, since replacing a declaration can remove its old hash entry. */
void csoundFreeParserVarPool(CSOUND *csound, void *ptr)
{
    CS_VAR_POOL *pool = ptr;
    CS_VARIABLE *var = pool->head;
    while (var != NULL) {
      CS_VARIABLE *next = var->next;
      csound->Free(csound, var->varName);
      csound->Free(csound, var);
      var = next;
    }
    /* Hash keys are copies; values were freed above. Never follow parent. */
    cs_hash_table_free(csound, pool->table);
    csound->Free(csound, pool);
}

static TREE *parse_orc(CSOUND *csound, PARSE_PARM *pp)
{
    int32_t err;
    {
      /* VL 15.3.2015 allocating memory here will cause
         unwanted growth.
         We just pass a pointer, which will be allocated
         by make leaf */
      TREE* astTree = NULL;
      TREE* origTree = NULL;
      TREE* newRoot;
      TYPE_TABLE* typeTable = NULL;
      CONS_CELL *newStructTypes = NULL;
      int32_t hadStatements = 0;

      /* Parse */
      csound_orclex_init(&pp->yyscanner);

      csound_orcset_extra(pp, pp->yyscanner);
      csound_orc_scan_buffer(corfile_body(pp->expanded),
                             corfile_tell(pp->expanded), pp->yyscanner);
      err = csound_orcparse(pp, pp->yyscanner, csound, &astTree);
      csound->Free(csound, pp->ternary_depths);
      pp->ternary_depths = NULL;
      corfile_rm(csound, &pp->expanded);
      if (UNLIKELY(*orc_error_count())) err = 3;
      if (LIKELY(err == 0)) {
        if (csoundGetDebug(csound) & DEBUG_PARSER)
	  csound->Message(csound,Str("Parsing successful!\n"));
      }
      else {
        if (err == 1){
          csoundErrorMsg(csound, Str("Parsing failed due to invalid input!\n"));
        }
        else if (err == 2){
          csoundErrorMsg(csound,
                          Str("Parsing failed due to memory exhaustion!\n"));
        }
        else if (err == 3){
          csoundErrorMsg(csound, Str("Parsing failed due to %d syntax error%s\n"),
                         *orc_error_count(), *orc_error_count()==1?"":"s");
        }
        goto ending;
      }
      if (UNLIKELY(csoundGetDebug(csound) & DEBUG_PARSER)) {
        print_tree(csound, "AST - INITIAL\n", astTree);
      }

      // EARLY two-phase struct processing: must happen before any variable declarations
      // This ensures struct types are available when parsing variable declarations like john:Person
      TABLES_HOLD hold;
      compile_tables_lock(csound, &hold);
      int32_t structsDone =
        process_struct_definitions_two_phase_tracked(csound, astTree,
                                                     &newStructTypes);
      compile_tables_unlock(&hold);
      if (!structsDone) {
        csound->ErrorMsg(csound, Str("Error in early two-phase struct processing\n"));
        err = 3;
        goto ending;
      }

      typeTable = csoundParserOwn(csound, csound->Calloc(csound, sizeof(TYPE_TABLE)));
      typeTable->udos = NULL;
      typeTable->retainedStructs = NULL;
      typeTable->retainedInstrs = NULL;

      typeTable->globalPool = csoundParserCreateVarPool(csound);
      if (typeTable->globalPool == NULL) {
        csound->ErrorMsg(csound, Str("Failed to create globalPool in parser\n"));
        csound->Free(csound, typeTable);
        typeTable = NULL;
        err = 3;
        goto ending;
      }


      typeTable->instr0LocalPool = csoundParserCreateVarPool(csound);
      if (typeTable->instr0LocalPool == NULL) {
        csound->ErrorMsg(csound, Str("Failed to create instr0LocalPool in parser\n"));
        csoundFreeVarPool(csound, typeTable->globalPool);
        csound->Free(csound, typeTable);
        typeTable = NULL;
        err = 3;
        goto ending;
      }

      typeTable->localPool = typeTable->instr0LocalPool;
      typeTable->labelList = NULL;
      stage_instr_variables(csound, astTree, typeTable);

      /* Empty input parses to no statements, which is valid: the compiler is
         then given just the sentinel root carrying the TYPE_TABLE and can
         still create instr0 and initialise the system constants. Verification
         returns NULL both for that case and for failure, so remember whether
         there was anything to verify rather than inferring it from the result.
         The error count alone is not sufficient: some verify_tree failures, such
         as a rejected struct definition, report through ErrorMsg only and
         leave it unchanged. */
      hadStatements = (astTree != NULL);
      origTree = astTree;
      astTree = verify_tree(csound, astTree, typeTable);

      if (UNLIKELY(*orc_error_count() || (hadStatements && astTree == NULL))) {
        err = 3;
        if (astTree)
          csound->Message(csound,
                          Str("Parsing failed due to %d semantic error%s!, line %d\n"),
                          *orc_error_count(), *orc_error_count()==1?"":"s", astTree->line);
        else if (*orc_error_count())
          csoundErrorMsg(csound, Str("Parsing failed due to syntax errors\n"));
        else
          csoundErrorMsg(csound, Str("Parsing failed due to semantic errors\n"));
        goto ending;
      }
      err = 0;

      if (UNLIKELY(csoundGetDebug(csound) & DEBUG_PARSER)) {
        print_tree(csound, "AST - AFTER VERIFICATION/EXPANSION\n", astTree);
      }

    ending:
      csound_orclex_destroy(pp->yyscanner);
      pp->yyscanner = NULL;
      free(pp->xstrbuff);
      pp->xstrbuff = NULL;
      if (UNLIKELY(err)) {
        csound->ErrorMsg(csound, "%s", Str("Stopping on parser failure\n"));
        rollback_struct_definitions(csound, &newStructTypes);
#ifdef CSOUND_WASI_REALTIME
        /* The scope also owns nodes discarded by Bison or detached during
           rewriting. A tree walk cannot safely recover those allocations. */
        if (csoundWasiHasAllocScope(csound)) return NULL;
#endif
        TREE *cleanupTree = (astTree != NULL) ? astTree : origTree;
        TREE *node = cleanupTree;
        while (node != NULL) {
          if ((node->type == INSTR_TOKEN || node->type == UDO_TOKEN ||
               node->type == T_DECLARE) &&
              node->markup != NULL &&
              (typeTable == NULL ||
               (node->markup != typeTable->localPool &&
                node->markup != typeTable->instr0LocalPool))) {
            csoundFreeParserVarPool(csound, node->markup);
            node->markup = NULL;
          }
          node = node->next;
        }
        csoundDeleteTree(csound, cleanupTree);
        if (typeTable != NULL) {
          if (typeTable->globalPool != NULL) {
            csoundFreeParserVarPool(csound, typeTable->globalPool);
          }
          if (typeTable->instr0LocalPool != NULL) {
            csoundFreeParserVarPool(csound, typeTable->instr0LocalPool);
          }
          if (typeTable->localPool != NULL &&
              typeTable->localPool != typeTable->instr0LocalPool) {
            csoundFreeParserVarPool(csound, typeTable->localPool);
          }
          if (typeTable->foundInstrs != NULL)
            csoundFreeParserVarPool(csound, typeTable->foundInstrs);
          cs_cons_free_complete(csound, typeTable->labelList);
          typeTable->labelList = NULL;
          csound->Free(csound, typeTable);
        }
        return NULL;
      }

      astTree = csound_orc_optimize(csound, astTree, typeTable);
      retain_parsed_provisional_structs(csound, astTree, typeTable,
                                        &newStructTypes);
      retain_parsed_provisional_instrs(csound, astTree, typeTable);
      /* Prepend a sentinel node to the statement list to carry the
         TYPE_TABLE across to the compilation step, which receives only the
         tree root and reads the table back from root->markup. The node is
         type 0 with no value, which is how csound_compile_tree recognises and
         skips it. For empty input astTree is NULL, so this node is the only
         one in the list and carries the table by itself. */
      newRoot = make_leaf(csound, 0, 0, 0, NULL);
      newRoot->markup = typeTable;
      newRoot->next = astTree;

      return newRoot;
    }
}

TREE *csoundParseOrc(CSOUND *csound, const char *str)
{
    PARSE_PARM parser = {0};
    /* A host may call this first. Once the plugins are loaded and no
       --opcode-lib is left, which is what csoundLoadRequestedPlugins()
       tests, there is nothing to load. */
    if (!csound->default_modules_loaded ||
        (csound->dl_opcodes_oplibs != NULL &&
         csound->dl_opcodes_oplibs[0] != '\0')) {
      if (UNLIKELY(csoundCatchJump(csound, csoundLoadRequestedPlugins)
                   != CSOUND_SUCCESS))
        return NULL;
    }
    if (UNLIKELY(add_opcode_defs(csound) != OK))
      return NULL;
    if (preprocess_orc_scoped(csound, str, &parser.expanded) != CSOUND_SUCCESS)
      return NULL;
#ifdef CSOUND_WASI_REALTIME
    CSOUND_WASI_COMPILE_JUMP *parent = csoundWasiCompileJumpContext(csound);
    if (parent != NULL && parent->enabled) {
      /* The scanner and allocation owner must survive longjmp unchanged. */
      struct parser_state {
        PARSE_PARM parser;
        CSOUND_WASI_ALLOC_SCOPE allocations;
      } *state = csound->Calloc(csound, sizeof(*state));
      CSOUND_WASI_COMPILE_JUMP context;
      CSOUND_WASI_ALLOC_SCOPE *previous;
      TREE *result;
      state->allocations.csound = csound;
      state->parser.expanded = parser.expanded;
      previous = csoundWasiSwapAllocScope(&state->allocations);
      context.csound = csound;
      context.enabled = 1;
      context.execution = opcode_execution_current();
      csoundWasiSwapCompileJumpContext(&context);
      if (setjmp(context.target)) {
        result = NULL;
        *orc_error_count() = 0;
      } else {
        result = parse_orc(csound, &state->parser);
      }
      csoundWasiSwapCompileJumpContext(parent);
      csoundWasiSwapAllocScope(previous);
      if (state->parser.yyscanner != NULL)
        csound_orclex_destroy(state->parser.yyscanner);
      free(state->parser.xstrbuff);
      csound->Free(csound, state->parser.ternary_depths);
      corfile_rm(csound, &state->parser.expanded);
      /* A live compiler still needs these allocations until validation ends.
         Standalone ParseOrc callers keep the usual tree ownership contract. */
      if (result != NULL && previous != NULL && previous->csound == csound)
        csoundWasiTransferAllocScope(&state->allocations, previous);
      else
        csoundWasiFinishAllocScope(&state->allocations, result == NULL);
      csound->Free(csound, state);
      return result;
    }
#endif
    return parse_orc(csound, &parser);
}
