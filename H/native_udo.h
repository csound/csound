/*
  native_udo.h: experimental native code for UDOs (USE_NATIVE_UDO).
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

/* Values of the private "__native_udo" engine variable. */
enum {
  NATIVE_UDO_OFF = 0,
  NATIVE_UDO_ON = 1,
  NATIVE_UDO_NO_MEMORY = 2 /* tests: executable memory cannot be had */
};

/* What compiled code needs from one call. Its layout is known to that code. */
typedef struct {
  CSOUND *csound;
  UOPCODE *udo;
  INSDS *ip;
  cs_float *lclbas;
  cs_float **ar;     /* the caller's arguments */
  uint64_t sample;   /* in: the first to run. out: the last one started */
  uint64_t end;      /* must be above sample */
  uint64_t spinStep; /* bytes of spin in one sample */
  int32_t error;     /* what the failing opcode returned */
} NATIVE_UDO_FRAME;

enum {
  NATIVE_UDO_DONE = 0,
  /* An opcode moved ip->pds or stopped the instance. The interpreter must
     finish this sample, from ip->pds->nxtp on. */
  NATIVE_UDO_RESUME = 1,
  NATIVE_UDO_ERROR = 2 /* an opcode failed, which ends this sample's chain */
};
typedef int32_t (*NATIVE_UDO_FN)(NATIVE_UDO_FRAME *frame);

/* Code for one UDO template. Offsets in it hold for that template only. */
typedef struct native_udo {
  struct native_udo *next;
  const INSTRTXT *instr;
  int32_t poolSize;
  int32_t calls;     /* it calls opcodes, and keeps kcounter, spin and spout
                        up to date for them */
  NATIVE_UDO_FN fn;
  void *code;
  size_t codeSize;   /* bytes mapped */
  size_t codeLength; /* bytes of instructions */
} NATIVE_UDO;

/* Call once the template's variable offsets are final. Does nothing unless
   the option is on, and leaves UDOs it cannot compile to the interpreter. */
void native_udo_compile(CSOUND *csound, INSTRTXT *instr);
void native_udo_free_template(CSOUND *csound, const INSTRTXT *instr);
void native_udo_free_all(CSOUND *csound, OPCODINFO *info);

/* C for the same IR, as a function named native_udo, or NULL. Free the
   result with csound->Free. The tests use it as a reference. */
char *native_udo_c_source(CSOUND *csound, INSTRTXT *instr);

#endif
