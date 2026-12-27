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
  /* Only in code for several voices, which has no other branches than
     NIR_JUMP_IF_NONE and has a bool for each voice */
  NIR_AND_NOT,                         /* dst = a and not b */
  NIR_SELECT,                          /* dst = a where b holds */
  NIR_LOAD_INPUT,                      /* dst = sample of argument */
  NIR_STORE_OUTPUT,                    /* sample of argument = a */
  NIR_CALL,                            /* run the opcode at offset arg */
  /* Audio in blocks. Between the loop marks only audio loads and stores and
     ADD, SUB and MUL appear, and they run for every active sample. */
  NIR_SPLAT,                           /* dst = a, for use in a loop */
  NIR_LOOP_BEGIN, NIR_LOOP_END,
  NIR_LOAD_AUDIO,                      /* dst = this sample of value arg */
  NIR_STORE_AUDIO,                     /* this sample of value arg = a */
  NIR_CLEAR_EDGES,                     /* zero value arg's inactive samples */
  NIR_FIRST_SAMPLE,                    /* dst = first active one of arg, or 0 */
  NIR_LABEL,
  NIR_MAY_JUMP,                        /* the call before can jump to arg */
  NIR_JUMP, NIR_JUMP_IF, NIR_JUMP_IF_NOT,
  NIR_JUMP_IF_NONE                     /* if a holds for no voice */
} NIR_OP;

typedef enum { NIR_BLOCK, NIR_SAMPLE } NIR_RATE;

typedef enum {
  NIR_CONSTANT,   /* number */
  NIR_MEMORY,     /* a variable, or opcode state */
  NIR_AUDIO,      /* a block of samples, named only by an op's arg */
  NIR_TEMPORARY   /* lives within one sample, never stored */
} NIR_KIND;

typedef struct {
  NIR_KIND kind;
  int32_t isBool;
  int32_t exposed;   /* a called opcode can read or write it */
  int32_t output;    /* the caller reads it from memory */
  int32_t inMemory;  /* load for every use and store every result */
  int32_t shared;    /* other names or instances can reach the storage */
  int32_t written;   /* audio: an op here writes it */
  /* Where it is: at offset bytes from lclbas or, if slot is not -1, where the
     opcode argument pointer at that offset points. */
  int32_t offset;
  int32_t slot;
  int32_t leader;    /* the binding for that slot */
  int32_t names;     /* how often the body names it */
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
  NIR_OP op;
  int32_t dst, a, b;
  int32_t clear;     /* the opcode zeroes inactive samples */
} NIR_AUDIO_OP;

enum { NIR_MAX_FUSED = 64 };

/* What the body says about one variable or p-field. */
typedef struct {
  const void *key;     /* the CS_VARIABLE, or a number made for the p-field */
  int32_t value;       /* or -1 */
  int32_t count;       /* how often it is named */
  int32_t io;          /* xin or xout names it */
  int32_t outside;     /* so does an opcode that this code leaves out */
} NIR_NAME;

typedef struct {
  int32_t shape;
  const INSTRTXT *instr;
  int32_t byReference; /* xin and xout variables can be the caller's */
  NIR_NAME *names;     /* hash table */
  size_t nameMask;
  NIR_VALUE *values;
  int32_t valueCount, valueSpace;
  NIR_INSTR *code;
  int32_t codeCount, codeSpace;
  int32_t labelCount;
  int32_t calls;     /* number of NIR_CALL */
  int32_t reinit;    /* a call can rerun the init pass of this instance */
  int32_t sharedWrites; /* a shared variable is written */
  NIR_AUDIO_OP pending[NIR_MAX_FUSED]; /* audio ops that will share a loop */
  int32_t pendingCount;
  NATIVE_BINDING *bindings;
  int32_t bindingCount, bindingSpace;
  char reason[160];  /* why it was rejected */
} NIR;

/* Returns 1 on success, or 0 with ir->reason set. Free either way. */
int32_t native_ir_build(CSOUND *csound, NIR *ir, INSTRTXT *instr,
                        int32_t shape);
/* The same for the opcodes numbered from up to but not including to, where no
   branch leads in or out. The rest run separately, before or after. */
int32_t native_ir_build_part(CSOUND *csound, NIR *ir, INSTRTXT *instr,
                             int32_t shape, int32_t from, int32_t to);
/* Turn a sample loop without calls into one that several voices can run in
   step, by writing under masks in place of branches. Like native_ir_build. */
int32_t native_ir_mask(CSOUND *csound, NIR *ir);
/* Whether every call has one-sample blocks, from a constant setksmps 1. */
int32_t native_ir_sets_one_sample(const INSTRTXT *instr);
void native_ir_free(CSOUND *csound, NIR *ir);
void native_ir_dump(CSOUND *csound, const NIR *ir);
int32_t native_ir_reject(NIR *ir, const char *format, ...);

/* An input that one load before the loop covers: no call can change the
   caller's variable, and nothing else writes the local. */
int32_t native_ir_hoisted(const NIR *ir, const NIR_INSTR *in);

char *native_c_emit(CSOUND *csound, const NIR *ir);

/* Returns instructions to be freed by the caller, or NULL with a reason. */
uint32_t *native_arm64_emit(CSOUND *csound, NIR *ir, size_t *count);
/* The same for masked IR and this many voices, as a NATIVE_VOICES_FN. */
uint32_t *native_arm64_emit_voices(CSOUND *csound, NIR *ir, int32_t voices,
                                   size_t *count);

/* Steps for running voices of this instrument together, in native->steps, or
   for a UDO whether they could run it in any order, in native->local. */
void native_voices_plan(CSOUND *csound, NATIVE_UDO *native);

void *native_code_alloc(const uint32_t *code, size_t length, size_t *mapped);
void native_code_free(void *code, size_t mapped);

#endif
