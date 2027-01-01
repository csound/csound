/*
    csound_orc.h:

    Copyright (C) 2007, 2017 by Stee Yi ad John ffitch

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

#ifndef __CSOUND_ORC_H

#define __CSOUND_ORC_H

#ifndef YYDEBUG
#define YYDEBUG 1
#endif

#include "parse_param.h"
#include "score_param.h"
#include "tok.h"
#include "csound_orcparse.h"
#include "csoundCore.h"

typedef struct type_table {
    OENTRY* udos;
    CS_VAR_POOL* globalPool;
    CS_VAR_POOL* instr0LocalPool;
    CS_VAR_POOL* localPool;
    CONS_CELL* labelList;
    const char* udoOutTypes; /* of the UDO being verified, for its xout */
    const char* udoName; /* of the new-style UDO being verified, for its xout */
    int32_t udoHasXout; /* and whether its body has an xout */
    CONS_CELL* retainedStructs; /* provisional CS_TYPE* entries retained by this tree */
    CONS_CELL* retainedInstrs; /* provisional named-instr entries retained by this tree */
    CS_VAR_POOL* foundInstrs; /* its own variables for other trees' provisional instrs */
    CONS_CELL* typedArrays; /* CS_VARIABLE* of the arrays in globalPool with a declared type */
    long parse; /* the number of this one */
    const OENTRY* pendingUdo; /* the declaration that the UDO being verified completes */
} TYPE_TABLE;

/* Parser nodes can be detached or share children during rewriting. Track
   their allocations directly for worker error recovery, without walking a
   partially rewritten tree. Native parsing keeps its existing ownership. */
static inline void *csoundParserOwn(CSOUND *csound, void *ptr)
{
#ifdef CSOUND_WASI_REALTIME
    return csoundWasiOwnAllocation(csound, ptr, NULL);
#else
    (void) csound;
    return ptr;
#endif
}

void csoundFreeParserVarPool(CSOUND *csound, void *ptr);
static inline CS_VAR_POOL *csoundParserCreateVarPool(CSOUND *csound)
{
    CS_VAR_POOL *pool = csoundCreateVarPool(csound);
#ifdef CSOUND_WASI_REALTIME
    csoundWasiOwnAllocation(csound, pool, csoundFreeParserVarPool);
#endif
    return pool;
}

static inline char *csoundParserStrdup(CSOUND *csound, const char *value)
{
    return (char *)csoundParserOwn(csound, csoundStrdup(csound, value));
}

static inline CONS_CELL *csoundParserCons(CSOUND *csound, void *value,
                                         CONS_CELL *next)
{
    return (CONS_CELL *)csoundParserOwn(csound, cs_cons(csound, value, next));
}


#ifndef PARSER_DEBUG

#define PARSER_DEBUG (0)
#endif

TREE* make_node(CSOUND *, int32_t, uint64_t, int32_t, TREE*, TREE*);
TREE* make_leaf(CSOUND *, int32_t, uint64_t, int32_t, ORCTOKEN*);
ORCTOKEN* make_int(CSOUND *,char *, void*);
ORCTOKEN* make_num(CSOUND *,char *, void *);
ORCTOKEN *make_token(CSOUND *csound, char *s, void *);
TREE* copy_node(CSOUND*, TREE*);

/* The errors found by the parse or compile that this thread is in. */
int32_t *orc_error_count(void);

/* A number for a generated name, once per instance. */
static inline int32_t next_label(CSOUND *csound)
{
#if defined(MSVC)
    return InterlockedExchangeAdd((volatile LONG *)&csound->genlabs, 1);
#elif defined(HAVE_ATOMIC_BUILTIN)
    return __atomic_fetch_add(&csound->genlabs, 1, __ATOMIC_RELAXED);
#else
    return csound->genlabs++;
#endif
}

/* Whether an opcode is a UDO that this parse defines. The rate of its body is
   not known until the compile, and its entry has that of the body in service, if
   there is one: other parses can find the entry meanwhile, and this one may come
   to nothing. */
int32_t is_udo_of_parse(const TYPE_TABLE *, const OENTRY *);

struct udo_rates;
int32_t entry_performs(const struct udo_rates *, const OENTRY *);

/* Diagnostic only, called after execution-rate resolution. */
void csound_orc_dump_templates(CSOUND *, ENGINE_STATE *,
                               const struct udo_rates *);


#endif
