/*
  jit_backend.h: what the JIT needs from the code for one processor, and what
  the backends share.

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

#ifndef JIT_BACKEND_H
#define JIT_BACKEND_H

#include "jit_ir.h"

/* Machine code. Functions are put one after another, so the size must be a
   multiple of the alignment that the backend's functions need, up to 16. */
typedef struct {
  uint8_t *bytes; /* free this and functions with csound->Free */
  size_t size;
  int32_t instructions;
  struct jit_function *functions; /* in order, only on Windows. For
                                     WebAssembly, there is only a count. */
  int32_t functionCount;
} JIT_BYTES;

/* Where a function begins and ends in the code, and what Windows needs to undo
   its use of the stack, which is also in the code: UNWIND_INFO on x86-64, and
   an .xdata record on arm64. */
typedef struct jit_function {
  uint32_t begin, end, unwind;
} JIT_FUNCTION_ENTRY;

/* The build has one backend, which defines these two. They return 0 with
   ir->reason set if there is no code. */
/* A JIT_FN for this IR. */
int32_t jit_emit(CSOUND *csound, JIR *ir, JIT_BYTES *code);
/* A JIT_VOICES_FN for masked IR and this many voices. */
int32_t jit_emit_voices(CSOUND *csound, JIR *ir, int32_t voices,
                        JIT_BYTES *code);

/* Add code to all and free it. Returns its place, counted from 1 so that it is
   not NULL as a function pointer. */
uintptr_t jit_gather(CSOUND *csound, JIT_BYTES *all, JIT_BYTES *code);
/* Copy code to memory that can run it, or return NULL. For WebAssembly, the
   memory is a place in the function table, and mapped the number of functions. */
void *jit_code_alloc(CSOUND *csound, const JIT_BYTES *code, size_t *mapped);
void jit_code_free(void *code, size_t mapped);

/* The registers that hold values, by number, in the order to use them in. */
typedef struct {
  const uint8_t *fp;
  int32_t fpCount;
  int32_t fpSaved; /* how many calls preserve, which come last */
  const uint8_t *general;
  int32_t generalCount;
} JIT_REGISTERS;

/* Set the register of each value. For an op that reads or writes audio,
   pointers gets the register for its address. Either is -1 if there is none.
   Returns 0 if an expression needs more than there are. */
int32_t jit_allocate(JIR *ir, const JIT_REGISTERS *set, int32_t *pointers);

/* In code for several voices, each vector register holds a value of two. Where
   one that outlives a sample is: */
typedef struct {
  int32_t reg[JIT_MOST_LANES / 2]; /* by pair. The first is -1 if it is on the
                                      stack */
  int32_t stack;                   /* the first pair's place, in bytes */
} JIT_PLACE;

/* Set the register of each temporary, and the place of each other value. For an
   op that reads or writes audio, pointers gets the number of the pointer for its
   first voice, and otherwise -1. Returns the size of the stack that values need,
   or -1 with ir->reason set. */
int32_t jit_allocate_voices(JIR *ir, const uint8_t *order, int32_t count,
                            int32_t pairs, JIT_PLACE *places,
                            int32_t *pointers, int32_t *pointerCount);
/* The vector registers that must outlast a function that op i calls for pair p,
   one bit each. */
uint32_t jit_live_vectors(const JIR *ir, const JIT_PLACE *places,
                          int32_t pairs, int32_t i, int32_t p);

/* Labels after the IR's own: three exits, then one constant per value. */
static inline int32_t jit_error_exit(const JIR *ir) { return ir->labelCount; }
static inline int32_t jit_resume_exit(const JIR *ir) {
  return ir->labelCount + 1;
}
/* The same as jit_error_exit, once the error is in the frame. */
static inline int32_t jit_failed_exit(const JIR *ir) {
  return ir->labelCount + 2;
}
static inline int32_t jit_constant_label(const JIR *ir, int32_t value) {
  return ir->labelCount + 3 + value;
}
/* Where op i goes in its rare case: to warn about its divisor, or to call the
   array opcode it stands for. The next label is the way back. */
static inline int32_t jit_rare_label(const JIR *ir, int32_t i) {
  return jit_constant_label(ir, ir->valueCount) + 2 * i;
}

#endif
