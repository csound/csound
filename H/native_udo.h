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

/* Runs samples start to end - 1 (at least one). Returns 0 when it ran, or 1,
   having changed nothing, when the interpreter must run this block. */
typedef int32_t (*NATIVE_UDO_FN)(cs_float *lclbas, cs_float **ar,
                                 uint64_t start, uint64_t end);

/* Code for one UDO template. Offsets in it hold for that template only. */
typedef struct native_udo {
  struct native_udo *next;
  const INSTRTXT *instr;
  int32_t poolSize;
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
