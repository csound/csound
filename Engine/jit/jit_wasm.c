/*
  jit_wasm.c: WebAssembly for the JIT IR, one voice at a time.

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

#include "jit_backend.h"
#include <stddef.h>

/* The JavaScript that runs Csound turns a module into code, as WebAssembly has
   no other way to make any. The module's functions, count of them, go to
   neighbouring places in Csound's function table. Returns the first, or 0. */
extern int32_t csoundWasiJsJitLoad(const uint8_t *bytes, size_t size,
                                   int32_t count)
    __attribute__((__import_module__("env"),
                   __import_name__("csoundWasiJsJitLoad")));
extern void csoundWasiJsJitFree(int32_t first, int32_t count)
    __attribute__((__import_module__("env"),
                   __import_name__("csoundWasiJsJitFree")));

_Static_assert(sizeof(void *) == 4 && sizeof(size_t) == 4,
               "this is for 32-bit WebAssembly");
_Static_assert(sizeof(cs_float) == 8 || sizeof(cs_float) == 4,
               "unknown precision");

enum { I32 = 0x7F, I64 = 0x7E, F64 = 0x7C, NOTHING = 0x40 };

/* Instructions */
enum {
  W_BLOCK = 0x02, W_LOOP = 0x03, W_IF = 0x04, W_ELSE = 0x05, W_END = 0x0B,
  W_BR = 0x0C, W_BR_IF = 0x0D, W_CALL_INDIRECT = 0x11,
  W_SELECT = 0x1B, W_GET = 0x20, W_SET = 0x21, W_TEE = 0x22,
  W_I32_LOAD = 0x28, W_I64_LOAD = 0x29, W_F64_LOAD = 0x2B,
  W_I32_LOAD8_U = 0x2D,
  W_I32_STORE = 0x36, W_I64_STORE = 0x37, W_F64_STORE = 0x39,
  W_I32_CONST = 0x41, W_I64_CONST = 0x42, W_F64_CONST = 0x44,
  W_I32_EQZ = 0x45, W_I32_NE = 0x47, W_I32_LT_S = 0x48,
  W_I32_LT_U = 0x49, W_I32_GE_S = 0x4E, W_I32_GE_U = 0x4F,
  W_I64_GT_U = 0x56, W_I64_GE_U = 0x5A,
  W_F64_EQ = 0x61, W_F64_NE = 0x62, W_F64_LT = 0x63, W_F64_GT = 0x64,
  W_F64_LE = 0x65, W_F64_GE = 0x66,
  W_I32_ADD = 0x6A, W_I32_SUB = 0x6B, W_I32_AND = 0x71, W_I32_OR = 0x72,
  W_I32_SHL = 0x74, W_I32_SHR_U = 0x76,
  W_I64_ADD = 0x7C, W_I64_MUL = 0x7E, W_I64_SHL = 0x86,
  W_F64_ABS = 0x99, W_F64_CEIL = 0x9B, W_F64_FLOOR = 0x9C,
  W_F64_TRUNC = 0x9D, W_F64_NEAREST = 0x9E, W_F64_SQRT = 0x9F,
  W_F64_ADD = 0xA0, W_F64_SUB = 0xA1, W_F64_MUL = 0xA2, W_F64_DIV = 0xA3,
  W_F64_COPYSIGN = 0xA6,
  W_I32_WRAP = 0xA7, W_I64_EXTEND_U = 0xAD, W_F64_CONVERT_I32 = 0xB7,
  W_I64_REINTERPRET = 0xBD, W_F64_REINTERPRET = 0xBF,
  W_PREFIX = 0xFC,
  W_TRUNC_SAT_S = 2, W_TRUNC_SAT_U = 3, W_COPY = 10, W_FILL = 11
};

/* The types of functions, by their number in every module */
enum { TYPE_CODE, TYPE_OPCODE, TYPE_MATHS, TYPE_MATHS2, TYPE_LEAVE, TYPE_WARN,
       TYPE_FALL_BACK, TYPES };
static const uint8_t type_section[] = {
    TYPES,
    0x60, 1, I32, 1, I32,           /* JIT_FN */
    0x60, 2, I32, I32, 1, I32,      /* an opcode */
    0x60, 1, F64, 1, F64,
    0x60, 2, F64, F64, 1, F64,
    0x60, 2, I32, I64, 1, I32,      /* jit_leave */
    0x60, 2, I32, I64, 0,           /* jit_enter, jit_warn_zero_divisor */
    0x60, 3, I32, I64, I64, 1, I32  /* jit_fall_back */
};

/* The locals: the frame, which is the argument, these, and then one for each
   value or pointer that has one. */
enum { FRAME, LOCALS, ARGS, SAMPLE, STOP, ENGINE, INSTANCE, UDO, STATUS,
       OPCODE, OWNER, ARRAY, INDEX, INDEX2, LOOP_END, INTS_END,
       WIDE = INTS_END, /* the only I64 */
       SCRATCH, /* F64 */
       FIRST_VALUE };

typedef struct {
  CSOUND *csound;
  uint8_t *bytes;
  size_t size, space;
} BUFFER;

/* A block that jumps to a label after it leave, or a loop that jumps to a label
   at its start repeat: ops start to end - 1. */
typedef struct {
  int32_t start, end, loop, label;
  int32_t level; /* how deep it is, once open */
} SCOPE; /* in the end, the ones that end last come first */

typedef struct {
  BUFFER code;
  JIR *ir;
  int32_t instructions;
  int32_t level; /* how many blocks, loops and ifs are open */
  SCOPE *scopes;
  int32_t scopeCount;
  int32_t failed, resume; /* the levels of the blocks around the exits */
  int32_t *pointers; /* by op: the local with its audio pointer, or -1 */
} CODE;

static void put_byte(BUFFER *out, uint32_t byte) {
  if (out->size == out->space) {
    out->space = 2 * out->space + 256;
    out->bytes = out->csound->ReAlloc(out->csound, out->bytes, out->space);
  }
  out->bytes[out->size++] = (uint8_t)byte;
}

static void put_bytes(BUFFER *out, const void *bytes, size_t size) {
  for (size_t i = 0; i < size; i++)
    put_byte(out, ((const uint8_t *)bytes)[i]);
}

static void put_unsigned(BUFFER *out, uint32_t n) {
  for (; n > 127; n >>= 7)
    put_byte(out, (n & 127) | 128);
  put_byte(out, n);
}

static void put_signed(BUFFER *out, int64_t n) {
  for (; n < -64 || n > 63; n >>= 7)
    put_byte(out, ((uint32_t)n & 127) | 128);
  put_byte(out, (uint32_t)n & 127);
}

/* An instruction, which for all but the ones below is one byte. */
static void put(CODE *out, int32_t instruction) {
  put_byte(&out->code, (uint32_t)instruction);
  out->instructions++;
}

static void put_long(CODE *out, int32_t instruction) {
  put(out, W_PREFIX);
  put_unsigned(&out->code, (uint32_t)instruction);
}

static void get_local(CODE *out, int32_t local) {
  put(out, W_GET);
  put_unsigned(&out->code, (uint32_t)local);
}

static void set_local(CODE *out, int32_t local) {
  put(out, W_SET);
  put_unsigned(&out->code, (uint32_t)local);
}

static void tee_local(CODE *out, int32_t local) {
  put(out, W_TEE);
  put_unsigned(&out->code, (uint32_t)local);
}

static void put_int(CODE *out, int32_t number) {
  put(out, W_I32_CONST);
  put_signed(&out->code, number);
}

static void put_wide(CODE *out, int64_t number) {
  put(out, W_I64_CONST);
  put_signed(&out->code, number);
}

static void put_number(CODE *out, cs_double number) {
  put(out, W_F64_CONST);
  put_bytes(&out->code, &number, sizeof(number));
}

/* Load or store at the address on the stack plus offset. */
static void access_memory(CODE *out, int32_t instruction, size_t offset) {
  int32_t align = 2;
  if (instruction == W_I32_LOAD8_U)
    align = 0;
  else if (instruction != W_I32_LOAD && instruction != W_I32_STORE)
    align = 3;
  put(out, instruction);
  put_unsigned(&out->code, (uint32_t)align);
  put_unsigned(&out->code, (uint32_t)offset);
}

/* Push a field of what a local points to. That is a pointer, 32 bits, or a
   count of 64 bits that is never so large. */
static void get_field(CODE *out, int32_t local, size_t offset) {
  get_local(out, local);
  access_memory(out, W_I32_LOAD, offset);
}

/* Copy or fill as the three numbers on the stack say. */
static void put_bulk(CODE *out, int32_t instruction) {
  put_long(out, instruction);
  put_byte(&out->code, 0);
  if (instruction == W_COPY)
    put_byte(&out->code, 0);
}

/* Open a block, loop or if. Returns its level. */
static int32_t open_block(CODE *out, int32_t instruction) {
  put(out, instruction);
  put_byte(&out->code, NOTHING);
  return ++out->level;
}

static void close_block(CODE *out) {
  put(out, W_END);
  out->level--;
}

/* Jump out of the block, or to the start of the loop, at this level. */
static void leave_to(CODE *out, int32_t instruction, int32_t level) {
  put(out, instruction);
  put_unsigned(&out->code, (uint32_t)(out->level - level));
}

/* Call a function of Csound's with the arguments on the stack. */
static void call_function(CODE *out, int32_t type, uintptr_t function) {
  put_int(out, (int32_t)function);
  put(out, W_CALL_INDIRECT);
  put_unsigned(&out->code, (uint32_t)type);
  put_byte(&out->code, 0);
}

/* The perf function of the opcode in this local */
static void call_opcode(CODE *out, int32_t opcode) {
  get_local(out, ENGINE);
  get_local(out, opcode);
  get_field(out, opcode, offsetof(OPDS, perf));
  put(out, W_CALL_INDIRECT);
  put_unsigned(&out->code, TYPE_OPCODE);
  put_byte(&out->code, 0);
}

/* Push what the offsets of a body count from. */
static void put_base(CODE *out, int32_t number) {
  if (number > 0)
    get_field(out, FRAME, offsetof(JIT_FRAME, bases) +
                          (size_t)number * sizeof(char *));
  else
    get_local(out, LOCALS);
}

/* Push the pointer that is offset bytes from there. */
static void put_slot(CODE *out, int32_t base, int32_t offset) {
  put_base(out, base);
  access_memory(out, W_I32_LOAD, (size_t)offset);
}

/* Push an address. Returns how far the value's memory is from that. */
static size_t put_place(CODE *out, const JIR_VALUE *value) {
  if (value->base <= 0 && value->slot >= 0) {
    put_slot(out, 0, value->slot);
    return 0;
  }
  put_base(out, value->base);
  return (size_t)value->offset;
}

/* Push the address of the value's memory. */
static void put_address(CODE *out, const JIR_VALUE *value) {
  const size_t offset = put_place(out, value);
  if (offset > 0) {
    put_int(out, (int32_t)offset);
    put(out, W_I32_ADD);
  }
}

static void put_load(CODE *out, const JIR_VALUE *value) {
  const size_t offset = put_place(out, value);
  access_memory(out, value->isBool ? W_I32_LOAD : W_F64_LOAD, offset);
}

/* Push an operand. */
static void operand(CODE *out, int32_t index) {
  const JIR_VALUE *value = &out->ir->values[index];
  if (value->kind == JIR_CONSTANT)
    put_number(out, value->number);
  else if (value->reg >= 0)
    get_local(out, value->reg);
  else
    put_load(out, value);
}

/* Around what pushes a result: if that goes to memory, its address comes
   first. */
static size_t begin_result(CODE *out, int32_t index) {
  const JIR_VALUE *value = &out->ir->values[index];
  return value->reg >= 0 ? 0 : put_place(out, value);
}
static void end_result(CODE *out, int32_t index, size_t offset) {
  const JIR_VALUE *value = &out->ir->values[index];
  if (value->reg >= 0)
    set_local(out, value->reg);
  else
    access_memory(out, value->isBool ? W_I32_STORE : W_F64_STORE, offset);
}

/* Store a value's local in its memory, or load it from there. */
static void put_back(CODE *out, const JIR_VALUE *value) {
  const size_t offset = put_place(out, value);
  get_local(out, value->reg);
  access_memory(out, value->isBool ? W_I32_STORE : W_F64_STORE, offset);
}
static void put_reload(CODE *out, const JIR_VALUE *value) {
  put_load(out, value);
  set_local(out, value->reg);
}

/* What the interpreter does around each opcode. The error is on the stack after
   the call. */
static void put_checks(CODE *out, int32_t instance, int32_t base,
                       int32_t ip) {
  tee_local(out, STATUS);
  open_block(out, W_IF);
  get_local(out, FRAME);
  get_local(out, STATUS);
  access_memory(out, W_I32_STORE, offsetof(JIT_FRAME, error));
  leave_to(out, W_BR, out->failed);
  close_block(out);
  if (base >= 0) { /* a UDO's instance can go */
    put_slot(out, base, ip);
    put(out, W_I32_EQZ);
    leave_to(out, W_BR_IF, out->resume);
  } else if (out->ir->instr->opcode_info != NULL) {
    get_field(out, UDO, offsetof(UOPCODE, ip));
    put(out, W_I32_EQZ);
    leave_to(out, W_BR_IF, out->resume);
  }
  get_field(out, instance, offsetof(INSDS, pds));
  get_local(out, OPCODE);
  put(out, W_I32_NE);
  leave_to(out, W_BR_IF, out->resume);
  get_local(out, instance);
  access_memory(out, W_I32_LOAD8_U, offsetof(INSDS, actflg));
  put(out, W_I32_EQZ);
  leave_to(out, W_BR_IF, out->resume);
}

static void put_call(CODE *out, const JIR_INSTR *in) {
  int32_t instance = INSTANCE;
  put_base(out, in->base);
  put_int(out, in->arg);
  put(out, W_I32_ADD);
  set_local(out, OPCODE);
  if (in->base > 0) {
    instance = OWNER;
    get_field(out, OPCODE, offsetof(OPDS, insdshead));
    set_local(out, OWNER);
  }
  get_local(out, instance);
  get_local(out, OPCODE);
  access_memory(out, W_I32_STORE, offsetof(INSDS, pds));
  call_opcode(out, OPCODE);
  if (in->base > 0) {
    const JIT_BASE *body = &out->ir->bases[in->base];
    put_checks(out, instance, body->from,
               body->offset + (int32_t)offsetof(UOPCODE, ip));
  } else {
    put_checks(out, instance, -1, 0);
  }
}

/* Call the opcode of an op that can fail. It finds its operands in memory and
   leaves its result there. */
static void put_opcode(CODE *out, const JIR_INSTR *in) {
  const int32_t operands[3] = {in->a, in->b, in->c};
  for (int32_t j = 0; j < 3; j++) {
    const JIR_VALUE *value =
        operands[j] < 0 ? NULL : &out->ir->values[operands[j]];
    if (value != NULL && value->reg >= 0 && value->defs > 0)
      put_back(out, value);
  }
  if (in->base > 0) {
    get_local(out, FRAME);
    put_wide(out, in->base);
    put_wide(out, in->arg);
    call_function(out, TYPE_FALL_BACK, (uintptr_t)jit_fall_back);
  } else {
    get_local(out, LOCALS);
    put_int(out, in->arg);
    put(out, W_I32_ADD);
    set_local(out, OPCODE);
    get_local(out, INSTANCE);
    get_local(out, OPCODE);
    access_memory(out, W_I32_STORE, offsetof(INSDS, pds));
    get_local(out, FRAME);
    call_opcode(out, OPCODE);
    tee_local(out, STATUS);
    access_memory(out, W_I32_STORE, offsetof(JIT_FRAME, error));
    get_local(out, STATUS);
  }
  leave_to(out, W_BR_IF, out->failed);
  if (in->dst >= 0 && out->ir->values[in->dst].reg >= 0)
    put_reload(out, &out->ir->values[in->dst]);
}

/* Around inline code for the usual case. That leaves for the opcode, by way of
   the level that this returns, if the case is another one. */
static int32_t begin_usual(CODE *out) {
  open_block(out, W_BLOCK);
  return open_block(out, W_BLOCK);
}
static void end_usual(CODE *out, const JIR_INSTR *in) {
  leave_to(out, W_BR, out->level - 1);
  close_block(out);
  put_opcode(out, in);
  close_block(out);
}

/* Leave for the opcode unless the index is from 0 to the size of a dimension,
   and otherwise have it in a local. */
static void put_index(CODE *out, int32_t unusual, int32_t local,
                      int32_t dimension, int32_t value, int32_t fixed) {
  if (fixed >= 0) {
    put_int(out, fixed);
  } else { /* the opcode decides what becomes of NaN */
    operand(out, value);
    put_number(out, -1.0);
    put(out, W_F64_GT);
    put(out, W_I32_EQZ);
    leave_to(out, W_BR_IF, unusual);
    operand(out, value);
    put_long(out, W_TRUNC_SAT_S);
  }
  tee_local(out, local);
  get_field(out, ARRAY, offsetof(ARRAYDAT, sizes));
  access_memory(out, W_I32_LOAD, (size_t)dimension * sizeof(int32_t));
  put(out, W_I32_GE_S);
  leave_to(out, W_BR_IF, unusual);
}

/* An array op. Whatever could make the opcode do more than copy one element of
   an array that has it, and that nothing shares, is left to the opcode. */
static void put_array(CODE *out, const JIR_INSTR *in) {
  const int32_t blocks =
      in->op == JIR_ARRAY_GET_BLOCK || in->op == JIR_ARRAY_SET_BLOCK;
  const int32_t unusual = begin_usual(out);
  size_t offset;
  put_slot(out, in->base, in->arg + jit_ir_array_slot(in->op));
  tee_local(out, ARRAY);
  access_memory(out, W_I32_LOAD, offsetof(ARRAYDAT, dimensions));
  if (in->op == JIR_ARRAY_LENGTH) {
    put_int(out, in->fixed[0]);
    put(out, W_I32_LT_S);
    leave_to(out, W_BR_IF, unusual);
    offset = begin_result(out, in->dst);
    get_field(out, ARRAY, offsetof(ARRAYDAT, sizes));
    access_memory(out, W_I32_LOAD, (size_t)(in->fixed[0] - 1) * sizeof(int32_t));
    put(out, W_F64_CONVERT_I32);
    end_result(out, in->dst, offset);
    end_usual(out, in);
    return;
  }
  put_int(out, in->dimensions);
  put(out, W_I32_NE);
  leave_to(out, W_BR_IF, unusual);
  get_field(out, ARRAY, offsetof(ARRAYDAT, arrayType));
  put_int(out, (int32_t)(uintptr_t)in->type);
  put(out, W_I32_NE);
  leave_to(out, W_BR_IF, unusual);
  get_field(out, ARRAY, offsetof(ARRAYDAT, arrayMemberSize));
  if (blocks)
    get_field(out, FRAME, offsetof(JIT_FRAME, blockBytes));
  else
    put_int(out, sizeof(cs_float));
  put(out, W_I32_NE);
  leave_to(out, W_BR_IF, unusual);
  if (!jit_ir_array_reads(in->op)) {
    get_field(out, ARRAY, offsetof(ARRAYDAT, storage));
    leave_to(out, W_BR_IF, unusual);
  }
  get_field(out, ARRAY, offsetof(ARRAYDAT, data));
  put(out, W_I32_EQZ);
  leave_to(out, W_BR_IF, unusual);
  get_field(out, ARRAY, offsetof(ARRAYDAT, sizes));
  put(out, W_I32_EQZ);
  leave_to(out, W_BR_IF, unusual);
  put_index(out, unusual, INDEX, 0, in->b, in->fixed[0]);
  if (in->dimensions == 2)
    put_index(out, unusual, INDEX2, 1, in->c, in->fixed[1]);
  /* where the element is, in bytes, with room for any product */
  get_local(out, INDEX);
  put(out, W_I64_EXTEND_U);
  if (in->dimensions == 2) {
    get_field(out, ARRAY, offsetof(ARRAYDAT, sizes));
    access_memory(out, W_I32_LOAD, sizeof(int32_t));
    put(out, W_I64_EXTEND_U);
    put(out, W_I64_MUL);
    get_local(out, INDEX2);
    put(out, W_I64_EXTEND_U);
    put(out, W_I64_ADD);
  }
  tee_local(out, WIDE);
  if (blocks) { /* its end must be within the memory that the array has */
    put_wide(out, 1);
    put(out, W_I64_ADD);
    get_local(out, FRAME);
    access_memory(out, W_I64_LOAD, offsetof(JIT_FRAME, blockBytes));
    put(out, W_I64_MUL);
    get_field(out, ARRAY, offsetof(ARRAYDAT, allocated));
    put(out, W_I64_EXTEND_U);
    put(out, W_I64_GT_U);
  } else {
    get_field(out, ARRAY, offsetof(ARRAYDAT, allocated));
    put_int(out, 3);
    put(out, W_I32_SHR_U);
    put(out, W_I64_EXTEND_U);
    put(out, W_I64_GE_U);
  }
  leave_to(out, W_BR_IF, unusual);
  get_field(out, ARRAY, offsetof(ARRAYDAT, data));
  get_local(out, WIDE);
  if (blocks) {
    get_local(out, FRAME);
    access_memory(out, W_I64_LOAD, offsetof(JIT_FRAME, blockBytes));
  } else {
    put_wide(out, sizeof(cs_float));
  }
  put(out, W_I64_MUL);
  put(out, W_I32_WRAP);
  put(out, W_I32_ADD);
  set_local(out, INDEX);
  switch (in->op) {
  case JIR_ARRAY_GET:
    offset = begin_result(out, in->dst);
    get_local(out, INDEX);
    access_memory(out, W_F64_LOAD, 0);
    end_result(out, in->dst, offset);
    break;
  case JIR_ARRAY_SET:
    get_local(out, INDEX);
    operand(out, in->a);
    access_memory(out, W_F64_STORE, 0);
    break;
  case JIR_ARRAY_GET_BLOCK:
    put_slot(out, in->base, in->arg + (int32_t)offsetof(ARRAY_GET, out));
    get_local(out, INDEX);
    get_field(out, FRAME, offsetof(JIT_FRAME, blockBytes));
    put_bulk(out, W_COPY);
    break;
  default:
    get_local(out, INDEX);
    put_slot(out, in->base, in->arg + (int32_t)offsetof(ARRAY_SET, value));
    get_field(out, FRAME, offsetof(JIT_FRAME, blockBytes));
    put_bulk(out, W_COPY);
  }
  end_usual(out, in);
}

/* One sample of an audio variable. A negative index, or one that is not a
   number, ends the note, and one outside the active samples gives a warning. */
static void put_sample(CODE *out, const JIR_INSTR *in) {
  const JIR_VALUE *audio = &out->ir->values[in->fixed[0]];
  const int32_t unusual = begin_usual(out);
  operand(out, in->b);
  put_number(out, 0.0);
  put(out, W_F64_GE);
  put(out, W_I32_EQZ);
  leave_to(out, W_BR_IF, unusual);
  operand(out, in->b);
  put_long(out, W_TRUNC_SAT_U);
  tee_local(out, INDEX);
  get_field(out, FRAME, offsetof(JIT_FRAME, endByte));
  put_int(out, 3);
  put(out, W_I32_SHR_U);
  put(out, W_I32_GE_U);
  leave_to(out, W_BR_IF, unusual);
  get_local(out, INDEX);
  get_field(out, FRAME, offsetof(JIT_FRAME, firstByte));
  put_int(out, 3);
  put(out, W_I32_SHR_U);
  put(out, W_I32_LT_U);
  leave_to(out, W_BR_IF, unusual);
  put_address(out, audio);
  get_local(out, INDEX);
  put_int(out, 3);
  put(out, W_I32_SHL);
  put(out, W_I32_ADD);
  set_local(out, INDEX);
  if (in->op == JIR_SAMPLE_GET) {
    const size_t offset = begin_result(out, in->dst);
    get_local(out, INDEX);
    access_memory(out, W_F64_LOAD, 0);
    end_result(out, in->dst, offset);
  } else {
    get_local(out, INDEX);
    operand(out, in->a);
    access_memory(out, W_F64_STORE, 0);
  }
  end_usual(out, in);
}

/* Set the inactive samples, to zero or to those of another variable. */
static void put_edges(CODE *out, const JIR_VALUE *to, const JIR_VALUE *from) {
  get_field(out, FRAME, offsetof(JIT_FRAME, edges));
  open_block(out, W_IF);
  for (int32_t after = 0; after < 2; after++) {
    put_address(out, to);
    if (after) {
      get_field(out, FRAME, offsetof(JIT_FRAME, endByte));
      put(out, W_I32_ADD);
    }
    if (from == NULL) {
      put_int(out, 0);
    } else {
      put_address(out, from);
      if (after) {
        get_field(out, FRAME, offsetof(JIT_FRAME, endByte));
        put(out, W_I32_ADD);
      }
    }
    if (after) {
      get_field(out, FRAME, offsetof(JIT_FRAME, blockBytes));
      get_field(out, FRAME, offsetof(JIT_FRAME, endByte));
      put(out, W_I32_SUB);
    } else {
      get_field(out, FRAME, offsetof(JIT_FRAME, firstByte));
    }
    put_bulk(out, from == NULL ? W_FILL : W_COPY);
  }
  close_block(out);
}

/* Push the address of this sample of a caller's argument. */
static void put_argument(CODE *out, int32_t i) {
  const JIR_INSTR *in = &out->ir->code[i];
  if (out->pointers[i] >= 0) {
    get_local(out, out->pointers[i]);
    get_local(out, SAMPLE);
    put_int(out, 3);
    put(out, W_I32_SHL);
    put(out, W_I32_ADD);
  } else {
    get_field(out, ARGS, (size_t)in->arg * sizeof(cs_float *));
  }
}

/* Push the result of an op that only works on numbers. */
static void put_maths(CODE *out, const JIR_INSTR *in) {
  static const uint8_t simple[] = {
      [JIR_ADD] = W_F64_ADD, [JIR_SUB] = W_F64_SUB, [JIR_MUL] = W_F64_MUL,
      [JIR_DIV] = W_F64_DIV, [JIR_ABS] = W_F64_ABS, [JIR_SQRT] = W_F64_SQRT,
      [JIR_FLOOR] = W_F64_FLOOR, [JIR_CEIL] = W_F64_CEIL,
      [JIR_ROUND] = W_F64_NEAREST, [JIR_TRUNC] = W_F64_TRUNC,
      [JIR_GT] = W_F64_GT, [JIR_GE] = W_F64_GE, [JIR_LT] = W_F64_LT,
      [JIR_LE] = W_F64_LE, [JIR_EQ] = W_F64_EQ, [JIR_NE] = W_F64_NE};
  operand(out, in->a);
  switch (in->op) {
  case JIR_MOVE:
  case JIR_SPLAT: break;
  case JIR_FRACTION: /* infinity leaves 0, not NaN */
    set_local(out, SCRATCH);
    put_number(out, 0.0);
    get_local(out, SCRATCH);
    get_local(out, SCRATCH);
    put(out, W_F64_TRUNC);
    put(out, W_F64_SUB);
    get_local(out, SCRATCH);
    put(out, W_F64_TRUNC);
    get_local(out, SCRATCH);
    put(out, W_F64_EQ);
    put(out, W_SELECT);
    get_local(out, SCRATCH);
    put(out, W_F64_COPYSIGN);
    break;
  case JIR_POWER_OF_TWO:
    put(out, W_I64_REINTERPRET);
    put_wide(out, 52);
    put(out, W_I64_SHL);
    put(out, W_F64_REINTERPRET);
    break;
  case JIR_FINITE_OR: /* a - a is 0 only if a is finite */
    tee_local(out, SCRATCH);
    operand(out, in->b);
    get_local(out, SCRATCH);
    get_local(out, SCRATCH);
    put(out, W_F64_SUB);
    put_number(out, 0.0);
    put(out, W_F64_EQ);
    put(out, W_SELECT);
    break;
  case JIR_AND:
  case JIR_OR:
    put_int(out, 0);
    put(out, W_I32_NE);
    operand(out, in->b);
    put_int(out, 0);
    put(out, W_I32_NE);
    put(out, in->op == JIR_AND ? W_I32_AND : W_I32_OR);
    break;
  case JIR_NOT: put(out, W_I32_EQZ); break;
  case JIR_FUNCTION:
    if (in->c >= 0)
      operand(out, in->c);
    call_function(out, in->c >= 0 ? TYPE_MATHS2 : TYPE_MATHS,
         jit_function_address(in->arg));
    break;
  default:
    if (in->b >= 0)
      operand(out, in->b);
    put(out, simple[in->op]);
  }
}

/* The scope that a jump from op i to this label goes by. */
static int32_t jump_level(const CODE *out, int32_t i, int32_t label) {
  for (int32_t j = 0; j < out->scopeCount; j++) {
    const SCOPE *scope = &out->scopes[j];
    if (scope->label == label && scope->start <= i && i < scope->end)
      return scope->level;
  }
  return 0; /* cannot be */
}

static void put_operation(CODE *out, int32_t i) {
  const JIR *ir = out->ir;
  const JIR_INSTR *in = &ir->code[i];
  size_t offset;
  switch (in->op) {
  case JIR_CHECK_DIVISOR:
    operand(out, in->a);
    put_number(out, 0.0);
    put(out, W_F64_EQ);
    open_block(out, W_IF);
    get_local(out, ENGINE);
    put_wide(out, 1);
    call_function(out, TYPE_WARN, (uintptr_t)jit_warn_zero_divisor);
    close_block(out);
    break;
  case JIR_CHECK_POWER:
    operand(out, in->a);
    put_number(out, 0.0);
    put(out, W_F64_EQ);
    operand(out, in->b);
    put_number(out, 0.0);
    put(out, W_F64_EQ);
    put(out, W_I32_AND);
    open_block(out, W_IF);
    put_opcode(out, in);
    close_block(out);
    break;
  case JIR_LOAD_INPUT:
    offset = begin_result(out, in->dst);
    put_argument(out, i);
    access_memory(out, W_F64_LOAD, 0);
    end_result(out, in->dst, offset);
    break;
  case JIR_STORE_OUTPUT:
    put_argument(out, i);
    operand(out, in->a);
    access_memory(out, W_F64_STORE, 0);
    break;
  case JIR_CALL: put_call(out, in); break;
  case JIR_ENTER:
  case JIR_LEAVE:
    get_local(out, FRAME);
    put_wide(out, in->arg);
    if (in->op == JIR_ENTER) {
      call_function(out, TYPE_WARN, (uintptr_t)jit_enter);
    } else {
      call_function(out, TYPE_LEAVE, (uintptr_t)jit_leave);
      leave_to(out, W_BR_IF, out->resume);
    }
    break;
  case JIR_ARRAY_GET:
  case JIR_ARRAY_SET:
  case JIR_ARRAY_GET_BLOCK:
  case JIR_ARRAY_SET_BLOCK:
  case JIR_ARRAY_LENGTH: put_array(out, in); break;
  case JIR_SAMPLE_GET:
  case JIR_SAMPLE_SET: put_sample(out, in); break;
  case JIR_CLEAR_EDGES: put_edges(out, &ir->values[in->arg], NULL); break;
  case JIR_COPY_EDGES:
    put_edges(out, &ir->values[in->arg], &ir->values[in->fixed[0]]);
    break;
  case JIR_FIRST_SAMPLE:
    put_number(out, 0.0);
    set_local(out, SCRATCH);
    get_field(out, FRAME, offsetof(JIT_FRAME, firstByte));
    get_field(out, FRAME, offsetof(JIT_FRAME, endByte));
    put(out, W_I32_LT_U);
    open_block(out, W_IF);
    put_address(out, &ir->values[in->arg]);
    get_field(out, FRAME, offsetof(JIT_FRAME, firstByte));
    put(out, W_I32_ADD);
    access_memory(out, W_F64_LOAD, 0);
    set_local(out, SCRATCH);
    close_block(out);
    offset = begin_result(out, in->dst);
    get_local(out, SCRATCH);
    end_result(out, in->dst, offset);
    break;
  case JIR_MAY_JUMP:
  case JIR_LABEL: break;
  case JIR_JUMP: leave_to(out, W_BR, jump_level(out, i, in->arg)); break;
  case JIR_JUMP_IF:
  case JIR_JUMP_IF_NOT:
    operand(out, in->a);
    if (in->op == JIR_JUMP_IF_NOT)
      put(out, W_I32_EQZ);
    leave_to(out, W_BR_IF, jump_level(out, i, in->arg));
    break;
  default:
    offset = begin_result(out, in->dst);
    put_maths(out, in);
    end_result(out, in->dst, offset);
  }
}

/* The samples of an audio loop. */
static void put_audio_loop(CODE *out, int32_t begin) {
  const JIR *ir = out->ir;
  for (int32_t i = begin + 1; ir->code[i].op != JIR_LOOP_END; i++)
    if (out->pointers[i] >= 0) {
      put_address(out, &ir->values[ir->code[i].arg]);
      set_local(out, out->pointers[i]);
    }
  get_field(out, FRAME, offsetof(JIT_FRAME, firstByte));
  tee_local(out, INDEX);
  get_field(out, FRAME, offsetof(JIT_FRAME, endByte));
  tee_local(out, LOOP_END);
  put(out, W_I32_LT_U);
  open_block(out, W_IF);
  const int32_t loop = open_block(out, W_LOOP);
  for (int32_t i = begin + 1; ir->code[i].op != JIR_LOOP_END; i++) {
    const JIR_INSTR *in = &ir->code[i];
    if (in->op == JIR_LOAD_AUDIO || in->op == JIR_STORE_AUDIO) {
      const size_t offset =
          in->op == JIR_LOAD_AUDIO ? begin_result(out, in->dst) : 0;
      get_local(out, out->pointers[i]);
      get_local(out, INDEX);
      put(out, W_I32_ADD);
      if (in->op == JIR_LOAD_AUDIO) {
        access_memory(out, W_F64_LOAD, 0);
        end_result(out, in->dst, offset);
      } else {
        operand(out, in->a);
        access_memory(out, W_F64_STORE, 0);
      }
    } else {
      put_operation(out, i);
    }
  }
  get_local(out, INDEX);
  put_int(out, sizeof(cs_float));
  put(out, W_I32_ADD);
  tee_local(out, INDEX);
  get_local(out, LOOP_END);
  put(out, W_I32_LT_U);
  leave_to(out, W_BR_IF, loop);
  close_block(out);
  close_block(out);
}

static int later_end_first(const void *a, const void *b) {
  return ((const SCOPE *)b)->end - ((const SCOPE *)a)->end;
}

/* WebAssembly has no labels, but blocks and loops, one inside another. Find
   where these go for the jumps in the code. That is possible unless a jump leads
   into a loop from outside, which only goto can do. */
static int32_t find_scopes(CODE *out) {
  JIR *ir = out->ir;
  int32_t *labels = out->code.csound->Calloc(
      out->code.csound, ((size_t)ir->labelCount + 1) * sizeof(int32_t));
  int32_t moved = 1, fine = 1;
  /* at most a block and a loop for each label, in that order */
  out->scopes = out->code.csound->Calloc(
      out->code.csound, (2 * (size_t)ir->labelCount + 1) * sizeof(SCOPE));
  SCOPE *scopes = out->scopes;
  for (int32_t i = 0; i < ir->codeCount; i++)
    if (ir->code[i].op == JIR_LABEL)
      labels[ir->code[i].arg] = i;
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const JIR_INSTR *in = &ir->code[i];
    if (in->op != JIR_JUMP && in->op != JIR_JUMP_IF &&
        in->op != JIR_JUMP_IF_NOT)
      continue;
    const int32_t at = labels[in->arg];
    SCOPE *scope = &scopes[2 * in->arg + (at <= i)];
    scope->label = in->arg;
    if (at <= i) {
      scope->loop = 1;
      scope->start = at;
      scope->end = i + 1; /* the last such jump counts */
    } else if (scope->end == 0) { /* the first one */
      scope->start = i;
      scope->end = at;
    }
  }
  out->code.csound->Free(out->code.csound, labels);
  for (int32_t i = 0; i < 2 * ir->labelCount; i++)
    if (scopes[i].end > 0)
      scopes[out->scopeCount++] = scopes[i];
  while (moved && fine) {
    moved = 0;
    for (int32_t i = 0; i < out->scopeCount; i++)
      for (int32_t j = 0; j < out->scopeCount; j++) {
        SCOPE *a = &scopes[i], *b = &scopes[j];
        if (!(a->start < b->start && b->start < a->end && a->end < b->end))
          continue;
        if (!b->loop)
          b->start = a->start; /* b goes around a */
        else if (a->loop)
          a->end = b->end;
        else
          fine = jit_ir_reject(ir, "a goto leads into a loop");
        moved = 1;
      }
  }
  qsort(scopes, (size_t)out->scopeCount, sizeof(SCOPE), later_end_first);
  return fine;
}

/* Close the scopes that end before op i, and open those that start there. */
static void put_scopes(CODE *out, int32_t i) {
  for (int32_t j = 0; j < out->scopeCount; j++)
    if (out->scopes[j].end == i)
      close_block(out);
  for (int32_t j = 0; j < out->scopeCount; j++) {
    SCOPE *scope = &out->scopes[j];
    if (scope->start == i)
      scope->level = open_block(out, scope->loop ? W_LOOP : W_BLOCK);
  }
}

static void put_frame_load(CODE *out, int32_t local, size_t offset) {
  get_field(out, FRAME, offset);
  set_local(out, local);
}

static void put_code(CODE *out) {
  const JIR *ir = out->ir;
  const int32_t repeats = ir->shape == JIT_SAMPLE_LOOP;
  int32_t loop = 0, done, late;
  put_frame_load(out, LOCALS, offsetof(JIT_FRAME, lclbas));
  put_frame_load(out, ENGINE, offsetof(JIT_FRAME, csound));
  put_frame_load(out, INSTANCE, offsetof(JIT_FRAME, ip));
  put_frame_load(out, UDO, offsetof(JIT_FRAME, udo));
  put_frame_load(out, ARGS, offsetof(JIT_FRAME, ar));
  put_frame_load(out, SAMPLE, offsetof(JIT_FRAME, sample));
  put_frame_load(out, STOP, offsetof(JIT_FRAME, end));
  for (int32_t i = 0; i < ir->valueCount; i++)
    if (ir->values[i].kind == JIR_MEMORY && ir->values[i].reg >= 0)
      put_reload(out, &ir->values[i]);
  for (int32_t i = 0; i < ir->codeCount; i++) {
    if (out->pointers[i] >= 0 && ir->code[i].op < JIR_CALL) {
      get_field(out, ARGS, (size_t)ir->code[i].arg * sizeof(cs_float *));
      set_local(out, out->pointers[i]);
    }
    if (jit_ir_hoisted(ir, &ir->code[i]))
      put_operation(out, i);
  }

  done = open_block(out, W_BLOCK);
  late = open_block(out, W_BLOCK);
  out->resume = open_block(out, W_BLOCK);
  out->failed = open_block(out, W_BLOCK);
  if (repeats)
    loop = open_block(out, W_LOOP);
  if (repeats && ir->calls) {
    get_local(out, INSTANCE);
    get_local(out, INSTANCE);
    access_memory(out, W_I64_LOAD, offsetof(INSDS, kcounter));
    put_wide(out, 1);
    put(out, W_I64_ADD);
    access_memory(out, W_I64_STORE, offsetof(INSDS, kcounter));
  }
  for (int32_t i = 0; i < ir->codeCount; i++) {
    put_scopes(out, i);
    if (jit_ir_hoisted(ir, &ir->code[i]))
      continue;
    if (ir->code[i].op == JIR_LOOP_BEGIN) {
      put_audio_loop(out, i);
      while (ir->code[i].op != JIR_LOOP_END) i++;
    } else {
      put_operation(out, i);
    }
  }
  put_scopes(out, ir->codeCount);
  if (repeats && ir->calls) {
    get_local(out, INSTANCE);
    get_field(out, INSTANCE, offsetof(INSDS, spout));
    put_int(out, sizeof(cs_float));
    put(out, W_I32_ADD);
    access_memory(out, W_I32_STORE, offsetof(INSDS, spout));
    get_local(out, INSTANCE);
    get_field(out, INSTANCE, offsetof(INSDS, spin));
    get_field(out, FRAME, offsetof(JIT_FRAME, spinStep));
    put(out, W_I32_ADD);
    access_memory(out, W_I32_STORE, offsetof(INSDS, spin));
  }
  if (repeats) {
    get_local(out, SAMPLE);
    put_int(out, 1);
    put(out, W_I32_ADD);
    tee_local(out, SAMPLE);
    get_local(out, STOP);
    put(out, W_I32_LT_U);
    leave_to(out, W_BR_IF, loop);
    close_block(out);
  }
  put_int(out, JIT_DONE);
  set_local(out, STATUS);
  leave_to(out, W_BR, done);
  close_block(out); /* failed */
  put_int(out, JIT_ERROR);
  set_local(out, STATUS);
  leave_to(out, W_BR, late);
  close_block(out); /* resume */
  put_int(out, JIT_RESUME);
  set_local(out, STATUS);
  close_block(out); /* late */
  get_local(out, FRAME);
  get_local(out, SAMPLE); /* the high half is 0 */
  access_memory(out, W_I32_STORE, offsetof(JIT_FRAME, sample));
  close_block(out); /* done */
  for (int32_t i = 0; i < ir->valueCount; i++) {
    const JIR_VALUE *value = &ir->values[i];
    if (value->kind == JIR_MEMORY && value->defs > 0 && value->reg >= 0)
      put_back(out, value);
  }
  get_local(out, STATUS);
  put(out, W_END);
}

/* Give a local to every value that doesn't have to stay in memory, and to audio
   pointers. Returns the declaration of all locals. */
static BUFFER allocate(CODE *out) {
  JIR *ir = out->ir;
  int32_t next = FIRST_VALUE, ints, floats;
  BUFFER locals = {.csound = out->code.csound};
  for (int32_t isBool = 0; isBool < 2; isBool++) {
    for (int32_t i = 0; i < ir->valueCount; i++) {
      JIR_VALUE *value = &ir->values[i];
      if (isBool == 0)
        value->reg = -1;
      if (value->isBool == isBool && value->first >= 0 && !value->inMemory &&
          (value->kind == JIR_MEMORY || value->kind == JIR_TEMPORARY))
        value->reg = next++;
    }
    if (!isBool)
      floats = next;
  }
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const JIR_INSTR *in = &ir->code[i];
    const int32_t argument =
        (in->op == JIR_LOAD_INPUT || in->op == JIR_STORE_OUTPUT) &&
        in->rate == JIR_SAMPLE;
    out->pointers[i] =
        argument || in->op == JIR_LOAD_AUDIO || in->op == JIR_STORE_AUDIO
            ? next++ : -1;
  }
  ints = next - floats;
  floats -= SCRATCH;
  put_unsigned(&locals, 4);
  put_unsigned(&locals, INTS_END - 1);
  put_byte(&locals, I32);
  put_unsigned(&locals, 1);
  put_byte(&locals, I64);
  put_unsigned(&locals, (uint32_t)floats);
  put_byte(&locals, F64);
  put_unsigned(&locals, (uint32_t)ints);
  put_byte(&locals, I32);
  return locals;
}

/* The bytes are a function as a module's code section has it. */
int32_t jit_emit(CSOUND *csound, JIR *ir, JIT_BYTES *code) {
  /* what engines allow, with room to spare */
  enum { MOST_LOCALS = 40000, MOST_BYTES = 4 << 20 };
  CODE out = {.code = {.csound = csound}, .ir = ir};
  BUFFER whole = {.csound = csound};
  memset(code, 0, sizeof(*code));
  if (sizeof(cs_float) != 8)
    return jit_ir_reject(ir, "this build uses single precision");
  out.pointers =
      csound->Calloc(csound, ((size_t)ir->codeCount + 1) * sizeof(int32_t));
  if (ir->valueCount + ir->codeCount > MOST_LOCALS) {
    jit_ir_reject(ir, "the code is too long");
  } else if (find_scopes(&out)) {
    BUFFER locals = allocate(&out);
    put_code(&out);
    if (out.code.size > MOST_BYTES) {
      jit_ir_reject(ir, "the code is too long");
    } else {
      put_unsigned(&whole, (uint32_t)(locals.size + out.code.size));
      put_bytes(&whole, locals.bytes, locals.size);
      put_bytes(&whole, out.code.bytes, out.code.size);
      code->bytes = whole.bytes;
      code->size = whole.size;
      code->instructions = out.instructions;
      code->functionCount = 1;
    }
    csound->Free(csound, locals.bytes);
  }
  csound->Free(csound, out.code.bytes);
  csound->Free(csound, out.scopes);
  csound->Free(csound, out.pointers);
  return code->bytes != NULL;
}

int32_t jit_emit_voices(CSOUND *csound, JIR *ir, int32_t voices,
                        JIT_BYTES *code) {
  (void)csound;
  (void)voices;
  memset(code, 0, sizeof(*code));
  return jit_ir_reject(ir, "WebAssembly code runs one voice at a time");
}

/* Functions are known by their number in the module, from 1. */
uintptr_t jit_gather(CSOUND *csound, JIT_BYTES *all, JIT_BYTES *code) {
  all->bytes = csound->ReAlloc(csound, all->bytes, all->size + code->size);
  memcpy(all->bytes + all->size, code->bytes, code->size);
  all->size += code->size;
  all->functionCount += code->functionCount;
  csound->Free(csound, code->bytes);
  return (uintptr_t)all->functionCount;
}

static void put_section(BUFFER *out, int32_t id, BUFFER *section) {
  put_byte(out, (uint32_t)id);
  put_unsigned(out, (uint32_t)section->size);
  put_bytes(out, section->bytes, section->size);
  section->size = 0;
}

static void put_import(BUFFER *out, const char *name) {
  put_unsigned(out, 3);
  put_bytes(out, "env", 3);
  put_unsigned(out, (uint32_t)strlen(name));
  put_bytes(out, name, strlen(name));
}

void *jit_code_alloc(CSOUND *csound, const JIT_BYTES *code, size_t *mapped) {
  static const uint8_t header[] = {0, 'a', 's', 'm', 1, 0, 0, 0};
  const uint32_t count = (uint32_t)code->functionCount;
  BUFFER module = {.csound = csound}, part = {.csound = csound};
  put_bytes(&module, header, sizeof(header));
  put_bytes(&part, type_section, sizeof(type_section));
  put_section(&module, 1, &part);
  put_unsigned(&part, 3);
  put_import(&part, "memory");
  put_bytes(&part, (const uint8_t[]){2, 0, 1}, 3); /* at least 1 page */
  put_import(&part, "table");
  put_bytes(&part, (const uint8_t[]){1, 0x70, 0, 1}, 4); /* of functions */
  put_import(&part, "first");
  put_bytes(&part, (const uint8_t[]){3, I32, 0}, 3); /* a constant */
  put_section(&module, 2, &part);
  put_unsigned(&part, count);
  for (uint32_t i = 0; i < count; i++)
    put_byte(&part, TYPE_CODE);
  put_section(&module, 3, &part);
  /* put them all in the table from first on */
  put_bytes(&part, (const uint8_t[]){1, 0, 0x23, 0, W_END}, 5);
  put_unsigned(&part, count);
  for (uint32_t i = 0; i < count; i++)
    put_unsigned(&part, i);
  put_section(&module, 9, &part);
  put_unsigned(&part, count);
  put_bytes(&part, code->bytes, code->size);
  put_section(&module, 10, &part);
  const int32_t first =
      csoundWasiJsJitLoad(module.bytes, module.size, (int32_t)count);
  csound->Free(csound, module.bytes);
  csound->Free(csound, part.bytes);
  *mapped = count;
  return (void *)(uintptr_t)first;
}

void jit_code_free(void *code, size_t mapped) {
  if (code != NULL)
    csoundWasiJsJitFree((int32_t)(uintptr_t)code, (int32_t)mapped);
}
