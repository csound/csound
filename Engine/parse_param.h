/*
    parse-param.h:

    Copyright (C) 2012 John ffitch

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
#ifndef __PARSE_PARAM_H
#define __PARSE_PARAM_H

#include "scanner_buffers.h"
#include "csound_pre_shared.h"


struct CSOUND_;

typedef struct pre_parm_s {
    struct CSOUND_  *csound;
    void            *yyscanner;
    SCANNER_BUFFERS buffers;
    CORFIL          *source;    /* the text to preprocess */
    CORFIL          *expanded;  /* and the result */
    /* This parse's macros: a copy of csound->orc_macros under its own. What
       it defines and undefines reaches the others when it is over. */
    MACRO           *macros;
    MACRO           *inherited; /* the first of the copies in it */
    CONS_CELL       *undefined; /* names of copies it took out */
    MACRO           *options;   /* the command line's, until they are shared */
    MACRON          *alt_stack; //[MAX_INCLUDE_DEPTH];
    unsigned int macro_stack_ptr;
    unsigned int macro_stack_size;
    IFDEFSTACK      *ifdefStack;
    MACRO           *pending_macro; /* definition not yet linked to macros */
    char            *macro_name_buffer; /* temporary argument-name storage */
    MACRO           *pending_arguments; /* argument group not yet stacked */
    int32_t         pending_argument_count;
    int             rstr_depth;     /* nesting depth inside R{ ... }R raw strings */
    unsigned char   isIfndef;
    unsigned char   isString;
    uint16_t        line;
    uint64_t        locn;
    uint64_t        llocn;
    uint16_t        depth;
    uint16_t        lstack[1024];
    unsigned char   isinclude;
    char            *path;
    const char      *initial_path; /* borrowed root path */
} PRE_PARM;

typedef struct parse_parm_s {
    void            *yyscanner;
    CORFIL          *expanded;  /* what the preprocessor made */
    uint64_t        locn;
    char            *xstrbuff;
    int             xstrptr,xstrmax;
    uint64_t        iline;      /* Line number for start of instrument */
    uint64_t        ilocn;      /* and location */
    uint32_t        first_column;
    uint32_t        last_column;  
    int             previous_char;
    uint32_t        paren_depth;  /* suppress newlines inside parentheses */
    uint32_t        bracket_depth;
    /* Expression depth of each '?' still waiting for its ':'. */
    uint32_t        *ternary_depths;
    size_t          ternary_count, ternary_capacity;
    int             xsubstr;    /* count for substr */
    CONS_CELL       *structs;   /* types this parse owns, until its tree does */
} PARSE_PARM;

void    csound_pre_free_macro_args(CSOUND*, MACRO**, MACRO*, int32_t);
int32_t *orc_error_count(void);
void    cs_init_math_constants_macros(CSOUND*);

uint64_t make_location(PRE_PARM *);
extern uint8_t file_to_int(CSOUND*, const char*);

extern void csound_orcput_ilocn(void *, uint64_t, uint64_t);
extern uint64_t csound_orcget_iline(void *);
extern uint64_t csound_orcget_ilocn(void *);
extern uint32_t csound_orcget_first_column(void *);
extern uint32_t csound_orcget_last_column(void *);
#endif
