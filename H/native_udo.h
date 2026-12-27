/*
  native_udo.h: experimental native code for UDOs and instruments
  (USE_NATIVE_UDO).
  Design: docs/native-udo-compiler.md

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

#ifndef NATIVE_UDO_H
#define NATIVE_UDO_H

#include "csoundCore.h"
#include "udo.h"

/* Values of NATIVE_STATE.mode. */
enum {
  NATIVE_UDO_OFF = 0,
  NATIVE_UDO_ON = 1,
  NATIVE_UDO_NO_MEMORY = 2 /* tests: executable memory cannot be had */
};

/* What compiled code needs from one run. Its layout is known to that code. */
typedef struct {
  CSOUND *csound;
  UOPCODE *udo;        /* NULL for an instrument */
  INSDS *ip;
  cs_float *lclbas;
  int32_t error;       /* what the failing opcode returned */
  /* NATIVE_SAMPLE_LOOP */
  cs_float **ar;       /* the caller's arguments */
  uint64_t sample;     /* in: the first to run. out: the last one started */
  uint64_t end;        /* must be above sample */
  uint64_t spinStep;   /* bytes of spin in one sample */
  /* NATIVE_ANY_BLOCK: the active part of the block, in bytes */
  uint64_t firstByte;
  uint64_t endByte;
  uint64_t blockBytes;
  uint64_t edges;      /* not 0 if part of the block is inactive */
} NATIVE_UDO_FRAME;

enum {
  NATIVE_UDO_DONE = 0,
  /* An opcode moved ip->pds or stopped the instance. The interpreter must
     finish this cycle, from ip->pds->nxtp on. */
  NATIVE_UDO_RESUME = 1,
  NATIVE_UDO_ERROR = 2 /* an opcode failed, which ends this cycle's chain */
};
typedef int32_t (*NATIVE_UDO_FN)(NATIVE_UDO_FRAME *frame);

/* What a piece of code runs. */
enum {
  /* Every sample of the caller's block, for setksmps 1. For a UDO it also
     reads the caller's inputs and writes its audio outputs. */
  NATIVE_SAMPLE_LOOP,
  /* The opcode chain once, for a block of one sample. */
  NATIVE_ONE_SAMPLE,
  /* The opcode chain once, for a block of any size. */
  NATIVE_ANY_BLOCK,
  NATIVE_SHAPES
};

/* An argument pointer in an opcode struct that the code relies on. */
typedef struct {
  int32_t slot;    /* offset of the pointer from lclbas, in bytes */
  int32_t offset;  /* the pointer must be lclbas plus this, unless it is -1 */
  int32_t leader;  /* the binding it must equal, which can be itself */
  int32_t written; /* the code writes through it */
} NATIVE_BINDING;

typedef struct {
  NATIVE_UDO_FN fn;  /* NULL if this shape was not compiled */
  int32_t loop;      /* it is a NATIVE_SAMPLE_LOOP */
  int32_t calls;     /* it calls opcodes */
  int32_t bindingCount;
  NATIVE_BINDING *bindings;
} NATIVE_CODE;

/* Code for the template of one UDO or instrument, at instr->native. */
typedef struct native_udo {
  struct native_udo *next; /* all that the engine has */
  INSTRTXT *instr;
  int32_t poolSize;
  NATIVE_CODE shapes[NATIVE_SHAPES];
  void *code;
  size_t codeSize;   /* bytes mapped */
} NATIVE_UDO;

/* The "__native_udo" engine variable. */
typedef struct {
  int32_t mode;
  NATIVE_UDO *all;
} NATIVE_STATE;

/* The code for an initialised UDO call, or NULL if it must be interpreted.
   loop is 1 if its perf function is useropcd_local_ksmps. The arguments of
   the opcodes must not be rewired after this. */
const NATIVE_CODE *native_udo_bind(const INSDS *ip, int32_t loop);

/* Check a new instance of an instrument, whose arguments never move, against
   the code of its template. Discards code that does not fit. */
void native_instr_check(const INSDS *ip);

/* Run the opcode chain of ip once. Returns the error of the opcode that
   failed. *next is the opcode for the interpreter to go on from, or NULL if
   the chain is over. */
int32_t native_udo_run(CSOUND *csound, const NATIVE_CODE *code, UOPCODE *udo,
                       INSDS *ip, OPDS **next);

/* Run an instrument's opcode chain, if there is code for it. At most cycles
   local blocks are left, counting this one. Returns how many more were begun,
   and moves ip's clock and channels on by as many. *last is the opcode that
   the interpreter goes on after, or NULL if the chain is over. */
int32_t native_instr_run(CSOUND *csound, INSDS *ip, int32_t cycles,
                         OPDS **last, int32_t *error);

/* Call once the template's variable offsets are final. Does nothing unless
   the option is on, and leaves what it cannot compile to the interpreter. */
void native_udo_compile(CSOUND *csound, INSTRTXT *instr);
void native_udo_free_template(CSOUND *csound, const INSTRTXT *instr);
void native_udo_free_all(CSOUND *csound);

/* C for the same IR, as a function named native_udo, or NULL. Free the
   result with csound->Free. The tests use it as a reference. */
char *native_udo_c_source(CSOUND *csound, INSTRTXT *instr, int32_t shape);

#endif
