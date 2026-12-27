/*
  native_ir.h: IR shared by the native UDO front end and its backends.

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

#ifndef NATIVE_IR_H
#define NATIVE_IR_H

#include "native_udo.h"

typedef enum {
  NIR_MOVE,
  NIR_ADD, NIR_SUB, NIR_MUL, NIR_DIV,
  NIR_FINITE_OR,                       /* dst = isfinite(a) ? a : b */
  NIR_GT, NIR_GE, NIR_LT, NIR_LE, NIR_EQ, NIR_NE,
  NIR_AND, NIR_OR, NIR_NOT,
  NIR_LOAD_INPUT,                      /* dst = sample of argument */
  NIR_STORE_OUTPUT,                    /* sample of argument = a */
  NIR_CALL,                            /* run the opcode at offset arg */
  NIR_LABEL,
  NIR_MAY_JUMP,                        /* the call before can jump to arg */
  NIR_JUMP, NIR_JUMP_IF, NIR_JUMP_IF_NOT
} NIR_OP;

typedef enum { NIR_BLOCK, NIR_SAMPLE } NIR_RATE;

typedef enum {
  NIR_CONSTANT,   /* number */
  NIR_MEMORY,     /* offset from lclbas: a local, or opcode state */
  NIR_TEMPORARY   /* lives within one sample, never stored */
} NIR_KIND;

typedef struct {
  NIR_KIND kind;
  int32_t isBool;
  int32_t exposed;   /* a called opcode can read or write it */
  int32_t output;    /* the caller reads it from memory */
  int32_t inMemory;  /* load for every use and store every result */
  int32_t offset;    /* bytes from lclbas */
  cs_float number;
  const char *name;  /* borrowed, or NULL */
  int32_t first, last; /* op range, or -1 if no op names it */
  int32_t uses, defs;
  int32_t reg;
} NIR_VALUE;

typedef struct {
  NIR_OP op;
  NIR_RATE rate;
  int32_t dst, a, b; /* values, or -1 */
  int32_t arg;       /* argument index, label number, or offset of an
                        opcode from lclbas in bytes */
} NIR_INSTR;

typedef struct {
  NIR_VALUE *values;
  int32_t valueCount, valueSpace;
  NIR_INSTR *code;
  int32_t codeCount, codeSpace;
  int32_t labelCount;
  int32_t calls;     /* number of NIR_CALL */
  int32_t reinit;    /* a call can rerun the init pass of this instance */
  char reason[160];  /* why the UDO was rejected */
} NIR;

/* Returns 1 on success, or 0 with ir->reason set. Free either way. */
int32_t native_ir_build(CSOUND *csound, NIR *ir, INSTRTXT *instr);
void native_ir_free(CSOUND *csound, NIR *ir);
void native_ir_dump(CSOUND *csound, const NIR *ir);
int32_t native_ir_reject(NIR *ir, const char *format, ...);

/* An input that one load before the loop covers: no call can change the
   caller's variable, and nothing else writes the local. */
int32_t native_ir_hoisted(const NIR *ir, const NIR_INSTR *in);

char *native_c_emit(CSOUND *csound, const NIR *ir);

/* Returns instructions to be freed by the caller, or NULL with a reason. */
uint32_t *native_arm64_emit(CSOUND *csound, NIR *ir, size_t *count);

void *native_code_alloc(const uint32_t *code, size_t length, size_t *mapped);
void native_code_free(void *code, size_t mapped);

#endif
