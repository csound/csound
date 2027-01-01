/*
  jit_ir.h: IR shared by the JIT front end and its backends.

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

#ifndef JIT_IR_H
#define JIT_IR_H

#include "jit.h"
#include "opcode.h"
#include "aops.h"
#include "array_ops.h"
#include <stddef.h>

typedef enum {
  JIR_MOVE,
  JIR_ADD, JIR_SUB, JIR_MUL, JIR_DIV,
  JIR_ABS, JIR_SQRT,
  JIR_FLOOR, JIR_CEIL, JIR_ROUND, JIR_TRUNC, /* these keep the sign of zero */
  JIR_FRACTION,                        /* a - trunc(a), with the sign of a */
  JIR_POWER_OF_TWO,                    /* dst = 2^n for a = n +
                                          JIR_EXPONENT_BIAS, |n| < 1023 */
  JIR_FINITE_OR,                       /* dst = isfinite(a) ? a : b */
  JIR_GT, JIR_GE, JIR_LT, JIR_LE, JIR_EQ, JIR_NE,
  JIR_AND, JIR_OR, JIR_NOT,
  /* These two leave out the voices where b, if it is given, doesn't hold */
  JIR_FUNCTION,                        /* dst = jit_functions[arg](a), or of
                                          a and c if that is given */
  JIR_CHECK_DIVISOR,                   /* warn if a is zero */
  /* Only in code for several voices, which has no other branches than
     JIR_JUMP_IF_NONE and has a bool for each voice */
  JIR_AND_NOT,                         /* dst = a and not b */
  JIR_SELECT,                          /* dst = a where b holds */
  JIR_LOAD_INPUT,                      /* dst = sample of argument */
  JIR_STORE_OUTPUT,                    /* sample of argument = a */
  JIR_CALL,                            /* run the opcode at offset arg */
  /* Around the inlined body with base arg, if it calls opcodes: what the engine
     does before the body, and after it if nothing stopped it. JIR_CALL and
     JIR_LEAVE can end the code for the interpreter to go on. */
  JIR_ENTER, JIR_LEAVE,
  /* Array opcodes, at offset arg. Each has inline code for the usual case, and
     otherwise calls the opcode, which can fail but not jump. */
  JIR_ARRAY_GET,                       /* dst = element */
  JIR_ARRAY_SET,                       /* element = a */
  JIR_ARRAY_GET_BLOCK,                 /* the same for audio in blocks, by the */
  JIR_ARRAY_SET_BLOCK,                 /* opcode's own pointers */
  JIR_ARRAY_LENGTH,                    /* dst = size of dimension fixed[0] */
  JIR_SAMPLE_GET,                      /* dst = sample b of audio fixed[0] */
  JIR_SAMPLE_SET,                      /* that sample = a */
  JIR_CHECK_POWER,                     /* if a and b are zero, call the opcode
                                          at offset arg, which fails */
  /* Audio in blocks. Between the loop marks only audio loads and stores, ADD,
     SUB, MUL and ABS to FRACTION appear, and they run for every active
     sample. */
  JIR_SPLAT,                           /* dst = a, for use in a loop */
  JIR_LOOP_BEGIN, JIR_LOOP_END,
  JIR_LOAD_AUDIO,                      /* dst = this sample of value arg */
  JIR_STORE_AUDIO,                     /* this sample of value arg = a */
  JIR_CLEAR_EDGES,                     /* zero value arg's inactive samples */
  JIR_COPY_EDGES,                      /* copy those of fixed[0] there */
  JIR_FIRST_SAMPLE,                    /* dst = first active one of arg, or 0 */
  JIR_LABEL,
  JIR_MAY_JUMP,                        /* the call before can jump to arg */
  JIR_JUMP, JIR_JUMP_IF, JIR_JUMP_IF_NOT,
  JIR_JUMP_IF_NONE                     /* if a holds for no voice */
} JIR_OP;

/* A whole number added to 1.5 * 2^52 ends up in the lowest bits of the double.
   With the bias of exponents added too, those are the exponent field of 2^n. */
#define JIR_EXPONENT_BIAS (6755399441055744.0 + 1023.0)

typedef enum { JIR_BLOCK, JIR_SAMPLE } JIR_RATE;

typedef enum {
  JIR_CONSTANT,   /* number */
  JIR_MEMORY,     /* a variable, or opcode state */
  JIR_AUDIO,      /* a block of samples, named only by an op's arg */
  JIR_TEMPORARY   /* lives within one sample, never stored */
} JIR_KIND;

typedef struct {
  JIR_KIND kind;
  int32_t isBool;
  int32_t exposed;   /* a called opcode can read or write it */
  int32_t output;    /* the caller reads it from memory */
  int32_t inMemory;  /* load for every use and store every result */
  int32_t shared;    /* other names or instances can reach the storage */
  int32_t written;   /* audio: an op here writes it */
  int32_t local;     /* of an inlined body, and read only by its opcodes */
  int32_t counter;   /* counts the runs of an inlined body */
  const void *global; /* the CS_VARIABLE, if it is one */
  /* Where it is: at offset bytes from lclbas or, if slot is not -1, where the
     opcode argument pointer at that offset points. But if base is not 0, at
     offset bytes from that one of the frame's bases. */
  int32_t offset;
  int32_t slot;
  int32_t base;
  int32_t leader;    /* the binding for that slot */
  int32_t names;     /* how often the body names it */
  int32_t io;        /* xin or xout names it */
  cs_float number;
  const char *name;  /* borrowed, or NULL */
  int32_t first, last; /* op range, or -1 if no op names it */
  int32_t uses, defs;
  int32_t reg;
} JIR_VALUE;

typedef struct {
  JIR_OP op;
  JIR_RATE rate;
  int32_t dst, a, b; /* values, or -1 */
  int32_t arg;       /* argument index, label number, function number, or
                        offset of an opcode from base in bytes */
  int32_t base;      /* of the body that the op belongs to */
  /* The indexes of an array op: b then c, or if fixed is not -1 a constant */
  int32_t c;
  int32_t dimensions;
  int32_t fixed[2];
  const CS_TYPE *type; /* of its elements */
} JIR_INSTR;

typedef struct {
  JIR_OP op;
  int32_t dst, a, b;
  int32_t clear;     /* the opcode zeroes inactive samples, or copies them */
} JIR_AUDIO_OP;
enum { JIR_KEEP_EDGES, JIR_ZERO_EDGES, JIR_TAKE_EDGES };

enum { JIR_MAX_FUSED = 64 };

/* What the body says about one variable or p-field. */
typedef struct {
  const void *key;     /* the CS_VARIABLE, or a number made for the p-field */
  int32_t value;       /* or -1 */
  int32_t count;       /* how often it is named */
  int32_t io;          /* xin or xout names it */
  int32_t outside;     /* so does an opcode that this code leaves out */
  int32_t written;     /* an opcode other than xin can write it */
  int32_t initial;     /* the init pass can read it */
  int32_t reached;     /* an opcode that inline code can fall back on names it */
  /* In an inlined body, value can be the caller's. The pointer to it is then
     that of the binding leader, unless that is -1 and the variable is unused
     but still what the pointer leads to. */
  int32_t replaced, leader;
} JIR_NAME;

/* What one attempt at inlining tells the next. */
enum { JIR_MAX_SKIPPED = 64 };
typedef struct {
  const TEXT *skipped[JIR_MAX_SKIPPED]; /* calls to leave alone */
  int32_t skippedCount;
  const TEXT *culprit; /* the call that the last attempt failed at */
  const INSTRTXT *callers[JIR_MAX_SKIPPED]; /* bodies that call opcodes, */
  int32_t callerCount;    /* although one could think that they don't, */
  const INSTRTXT *caller; /* and what the last attempt found to be one */
  int32_t done;        /* how many it has inlined */
  int32_t again;       /* it knows now that some are best left alone */
  const TEXT *calls[JIT_MAX_BASES + 1]; /* those, by their base */
} JIR_INLINING;

typedef struct {
  int32_t shape;
  const INSTRTXT *instr;
  const uint8_t *performs; /* as in its JIT_TEMPLATE, or NULL */
  int32_t byReference; /* xin and xout variables can be the caller's */
  /* For inlining. In an inlined body, instr to nameMask are those of the body
     while it is translated. */
  JIR_INLINING *inlining; /* or NULL */
  int32_t depth;       /* how many calls the body is inside */
  int32_t base;        /* where its own variables are */
  int32_t firstLabel;
  int32_t enters;      /* it is between JIR_ENTER and JIR_LEAVE */
  const INSTRTXT *bodies[8]; /* the ones it is inside, by depth */
  JIT_BASE *bases;     /* the first is not used */
  int32_t baseCount, baseSpace;
  int32_t counterCount;
  JIR_NAME *names;     /* hash table */
  size_t nameMask;
  JIR_VALUE *values;
  int32_t valueCount, valueSpace;
  JIR_INSTR *code;
  int32_t codeCount, codeSpace;
  int32_t labelCount;
  int32_t calls;     /* number of JIR_CALL */
  int32_t arrays;    /* number of ops that can fail */
  int32_t reaches;   /* an inlined body can call an opcode */
  int32_t reinit;    /* a call can rerun the init pass of this instance */
  int32_t sharedWrites; /* a shared variable is written */
  JIR_AUDIO_OP pending[JIR_MAX_FUSED]; /* audio ops that will share a loop */
  int32_t pendingCount;
  JIT_BINDING *bindings;
  int32_t bindingCount, bindingSpace;
  char called[160];  /* the opcodes that are called, as a list */
  char reason[256];  /* why it was rejected */
} JIR;

int32_t jit_ir_is_end(const TEXT *op); /* endin or endop */
/* Returns 1 on success, or 0 with ir->reason set. Free either way. performs is
   as in JIT_TEMPLATE, or NULL to take that of the template. */
int32_t jit_ir_build(CSOUND *csound, JIR *ir, INSTRTXT *instr,
                     int32_t shape, const uint8_t *performs);
/* The same for the opcodes numbered from up to but not including to, where no
   branch leads in or out. The rest run separately, before or after. */
int32_t jit_ir_build_part(CSOUND *csound, JIR *ir, INSTRTXT *instr,
                          int32_t shape, int32_t from, int32_t to);
/* The same as jit_ir_build, with the bodies of UDOs in place of calls as far as
   that can be done. Repeats itself without the calls that don't work out. */
int32_t jit_ir_build_inlined(CSOUND *csound, JIR *ir, INSTRTXT *instr,
                             int32_t shape);
/* Set gives in the templates of UDOs that this instrument calls like that.
   Returns 1 if any of these did not have it. */
int32_t jit_ir_find_gifts(const INSTRTXT *instr);
/* Turn a sample loop without calls into one that several voices can run in
   step, by writing under masks in place of branches. Like jit_ir_build. */
int32_t jit_ir_mask(CSOUND *csound, JIR *ir);
/* Whether every call has one-sample blocks, from a constant setksmps 1. */
int32_t jit_ir_sets_one_sample(const INSTRTXT *instr);
void jit_ir_free(CSOUND *csound, JIR *ir);
void jit_ir_dump(CSOUND *csound, const JIR *ir);
int32_t jit_ir_reject(JIR *ir, const char *format, ...);

/* The functions that maths opcodes call. */
typedef struct {
  const char *name;
  cs_float (*call)(cs_float);
  cs_float (*call2)(cs_float, cs_float); /* or this, if it takes two */
} JIT_FUNCTION;
extern const JIT_FUNCTION jit_functions[];
static inline uintptr_t jit_function_address(int32_t number) {
  const JIT_FUNCTION *function = &jit_functions[number];
  return function->call != NULL ? (uintptr_t)function->call
                                : (uintptr_t)function->call2;
}

/* What JIR_CHECK_DIVISOR calls: warn as division opcodes do, once for each of
   this many voices. */
void jit_warn_zero_divisor(CSOUND *csound, int64_t voices);

/* What JIR_ENTER and JIR_LEAVE call. The second returns whether the caller of
   the body, or its own caller, has stopped or moved on. */
void jit_enter(JIT_FRAME *frame, int64_t base);
int32_t jit_leave(JIT_FRAME *frame, int64_t base);
/* Run the opcode at this offset in an inlined body, for an op that can fail.
   Sets the error of the frame and returns it. */
int32_t jit_fall_back(JIT_FRAME *frame, int64_t base, int64_t offset);

/* What the backends know of the opcode structs that array ops stand for. */
static inline int32_t jit_ir_array_reads(JIR_OP op) {
  return op == JIR_ARRAY_GET || op == JIR_ARRAY_GET_BLOCK;
}
/* Those, and the others that call their opcode in a rare case. */
static inline int32_t jit_ir_can_fail(const JIR_INSTR *in) {
  return in->op >= JIR_ARRAY_GET && in->op <= JIR_CHECK_POWER;
}
/* Whether the code can end after this op for the interpreter to go on. */
static inline int32_t jit_ir_can_stop(const JIR_INSTR *in) {
  return in->op == JIR_CALL || in->op == JIR_LEAVE;
}
static inline int32_t jit_ir_array_slot(JIR_OP op) {
  return (int32_t)(jit_ir_array_reads(op) ? offsetof(ARRAY_GET, arrayDat)
                   : op == JIR_ARRAY_LENGTH ? offsetof(TABQUERY1, tab)
                                            : offsetof(ARRAY_SET, arrayDat));
}

/* An input that one load before the loop covers: no call can change the
   caller's variable, and nothing else writes the local. */
int32_t jit_ir_hoisted(const JIR *ir, const JIR_INSTR *in);

/* Whether a register with this value is still needed after op i, other than
   for its result. */
static inline int32_t jit_ir_outlasts(const JIR_VALUE *value, int32_t i) {
  return value->kind != JIR_TEMPORARY || (value->first < i && value->last > i);
}

/* Whether what a variable holds after op i of a sample loop, or at its start if
   i is -1, is certain to be replaced before anything reads it. */
int32_t jit_ir_is_dead(const JIR *ir, int32_t value, int32_t i);

/* For want of registers: give a variable of an inlined body that doesn't need
   its place in memory that place after all. Returns 0 if there is none. */
int32_t jit_ir_demote(JIR *ir);

/* Whether a constant is best loaded where it is used. In a register, it has to
   be loaded again after every C function that the code calls. */
static inline int32_t jit_ir_is_rare(const JIR_VALUE *value,
                                     int32_t functions) {
  return value->kind == JIR_CONSTANT && functions > 0 &&
         value->uses <= functions;
}

char *jit_c_emit(CSOUND *csound, const JIR *ir);

/* Steps for running voices of this instrument together, in jit->steps, or
   for a UDO whether they could run it in any order, in jit->local. */
void jit_voices_plan(CSOUND *csound, JIT_TEMPLATE *jit);

/* One of the JIT_ALONE reasons, for a note that nothing ran with. */
int32_t jit_voices_why_alone(CSOUND *csound, const INSDS *ip);
/* Fill in why for an instrument. The rest must have been planned. */
void jit_voices_explain(CSOUND *csound, const INSTRTXT *instr,
                        JIT_COUNTS *counts);

/* The counts of a template, or NULL. */
JIT_COUNTS *jit_counts_find(CSOUND *csound, const INSTRTXT *instr);
JIT_COUNTS *jit_counts_add(CSOUND *csound, const INSTRTXT *instr,
                           const char *name);
/* Add to a list with commas, unless it is there already. A list that is full
   ends in dots. */
void jit_list_add(char *list, size_t size, const char *text);

/* Whether this is one of the opcodes that read or write one sample of an audio
   variable: JIR_SAMPLE_GET, JIR_SAMPLE_SET or, for any other, JIR_CALL. */
JIR_OP jit_sample_access(CSOUND *csound, const TEXT *op);

/* Whether this is one of Csound's own opcodes that the compiler knows by name.
   Plugins and hosts can add overloads with the same names. */
int32_t jit_is_builtin(CSOUND *csound, const OENTRY *entry);

#endif
