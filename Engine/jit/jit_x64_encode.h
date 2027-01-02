/*
  jit_x64_encode.h: the x86-64 instructions the JIT backend uses.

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

#ifndef JIT_X64_ENCODE_H
#define JIT_X64_ENCODE_H

#include <stdint.h>

/* General registers as the hardware numbers them. r8 to r15 and xmm0 to
   xmm15 go by their numbers. */
enum { X64_RAX, X64_RCX, X64_RDX, X64_RBX, X64_RSP, X64_RBP, X64_RSI, X64_RDI };
enum { X64_NONE = -1 };

/* Condition codes. Flipping the low bit gives the opposite. After ucomisd of
   a and b, A and AE hold for a > b and a >= b and not if either is NaN. P is
   for NaN, which also sets E, B and BE. */
enum { X64_B = 2, X64_AE = 3, X64_E = 4, X64_NE = 5, X64_BE = 6, X64_A = 7,
       X64_P = 10, X64_NP = 11, X64_L = 12, X64_GE = 13, X64_LE = 14,
       X64_G = 15 };

/* One instruction. None is longer than 15 bytes. */
typedef struct {
  uint8_t size;
  uint8_t bytes[15];
} X64_INSTR;

/* The memory at base + (index << shift) + offset. Without a base, offset
   counts from the end of the instruction. The index cannot be rsp. */
typedef struct {
  int32_t base, index, shift, offset;
} X64_MEM;

static inline X64_MEM x64_at(int32_t base, int32_t offset) {
  X64_MEM mem = {base, X64_NONE, 0, offset};
  return mem;
}
static inline X64_MEM x64_indexed(int32_t base, int32_t index, int32_t shift,
                                  int32_t offset) {
  X64_MEM mem = {base, index, shift, offset};
  return mem;
}

static inline void x64_byte(X64_INSTR *in, int32_t byte) {
  in->bytes[in->size++] = (uint8_t)byte;
}
static inline void x64_int32(X64_INSTR *in, int32_t number) {
  for (int32_t i = 0; i < 4; i++)
    x64_byte(in, (int32_t)((uint32_t)number >> 8 * i));
}
static inline int32_t x64_is_int8(int32_t number) {
  return number >= -128 && number <= 127;
}

/* Bits of an opcode number above its last byte */
enum { X64_WIDE = 0x100,    /* 64-bit operands */
       X64_0F = 0x200,      /* 0F comes first */
       X64_BYTE_REG = 0x400, /* a register names its low byte */
       X64_3A = 0x800,      /* 3A comes after that 0F */
       X64_66 = 0x660000, X64_F2 = 0xF20000 };

/* An opcode with a register, or part of the opcode in its place, and either a
   register or memory. */
static inline X64_INSTR x64_code(int32_t opcode, int32_t reg, int32_t rm,
                                 const X64_MEM *mem) {
  X64_INSTR in = {0, {0}};
  int32_t prefix = opcode >> 16, base = mem != NULL ? mem->base : rm;
  int32_t index = mem != NULL ? mem->index : X64_NONE;
  int32_t rex = (opcode & X64_WIDE ? 8 : 0) | (reg > 7 ? 4 : 0) |
                (index > 7 ? 2 : 0) | (base > 7 ? 1 : 0);
  /* without this, bytes 4 to 7 are ah, ch, dh and bh */
  int32_t low = opcode & X64_BYTE_REG && mem == NULL && rm >= 4;
  if (prefix != 0)
    x64_byte(&in, prefix);
  if (rex != 0 || low)
    x64_byte(&in, 0x40 | rex);
  if (opcode & X64_0F)
    x64_byte(&in, 0x0F);
  if (opcode & X64_3A)
    x64_byte(&in, 0x3A);
  x64_byte(&in, opcode);
  reg = (reg & 7) << 3;
  if (mem == NULL) {
    x64_byte(&in, 0xC0 | reg | (rm & 7));
  } else if (base == X64_NONE) {
    x64_byte(&in, reg | 5);
    x64_int32(&in, mem->offset);
  } else {
    /* rbp and r13 as a base always have an offset, and rsp and r12 always
       have the byte for an index */
    int32_t isByte = x64_is_int8(mem->offset);
    int32_t mode = mem->offset == 0 && (base & 7) != X64_RBP ? 0
                   : isByte ? 0x40 : 0x80;
    if (index != X64_NONE || (base & 7) == X64_RSP) {
      x64_byte(&in, mode | reg | 4);
      x64_byte(&in, mem->shift << 6 |
                        (index == X64_NONE ? 4 : index & 7) << 3 | (base & 7));
    } else {
      x64_byte(&in, mode | reg | (base & 7));
    }
    if (mode == 0x40)
      x64_byte(&in, mem->offset);
    else if (mode == 0x80)
      x64_int32(&in, mem->offset);
  }
  return in;
}

/* SSE2: d = d op s for one double or two */
typedef enum {
  X64_SQRT = 0x51, /* d = sqrt(s) */
  X64_ADD = 0x58, X64_MUL = 0x59, X64_SUB = 0x5C, X64_DIV = 0x5E
} X64_MATHS;
/* and for all 128 bits */
typedef enum {
  X64_UNPCKL = 0x14, /* high d = low s */
  X64_MOVA = 0x28,   /* d = s */
  X64_AND = 0x54, X64_ANDN = 0x55, /* d = ~d & s */
  X64_OR = 0x56, X64_XOR = 0x57
} X64_BITS;

static inline X64_INSTR x64_sd(X64_MATHS op, int32_t d, int32_t s) {
  return x64_code(X64_F2 | X64_0F | (int32_t)op, d, s, NULL);
}
static inline X64_INSTR x64_sd_mem(X64_MATHS op, int32_t d, X64_MEM s) {
  return x64_code(X64_F2 | X64_0F | (int32_t)op, d, 0, &s);
}
static inline X64_INSTR x64_pd(X64_MATHS op, int32_t d, int32_t s) {
  return x64_code(X64_66 | X64_0F | (int32_t)op, d, s, NULL);
}
static inline X64_INSTR x64_bits(X64_BITS op, int32_t d, int32_t s) {
  return x64_code(X64_66 | X64_0F | (int32_t)op, d, s, NULL);
}
/* SSE4.1: d = s as a whole number, for one double or two. X64_CURRENT goes by
   the current rounding mode. The 8 is for no exception if s was not whole. */
typedef enum { X64_DOWN = 8 | 1, X64_UP = 8 | 2, X64_TO_ZERO = 8 | 3,
               X64_CURRENT = 8 | 4 } X64_ROUND;
static inline X64_INSTR x64_round_sd(int32_t d, int32_t s, X64_ROUND how) {
  X64_INSTR in = x64_code(X64_66 | X64_0F | X64_3A | 0x0B, d, s, NULL);
  x64_byte(&in, (int32_t)how);
  return in;
}
static inline X64_INSTR x64_round_pd(int32_t d, int32_t s, X64_ROUND how) {
  X64_INSTR in = x64_code(X64_66 | X64_0F | X64_3A | 0x09, d, s, NULL);
  x64_byte(&in, (int32_t)how);
  return in;
}
/* d = all ones where it compares with s like this, and otherwise zeros, for two
   doubles. With NaN, only X64_UNEQUAL holds. */
typedef enum { X64_EQUAL = 0, X64_LESS = 1, X64_LESS_EQUAL = 2,
               X64_UNEQUAL = 4 } X64_COMPARE;
static inline X64_INSTR x64_compare_pd(int32_t d, int32_t s, X64_COMPARE how) {
  X64_INSTR in = x64_code(X64_66 | X64_0F | 0xC2, d, s, NULL);
  x64_byte(&in, (int32_t)how);
  return in;
}
static inline X64_INSTR x64_equal_pd(int32_t d, int32_t s) {
  return x64_compare_pd(d, s, X64_EQUAL);
}
/* The low bits of d = the signs of two doubles */
static inline X64_INSTR x64_signs(int32_t d, int32_t s) {
  return x64_code(X64_66 | X64_0F | 0x50, d, s, NULL);
}
/* Only the high half of a register, which leaves the low half as it is */
static inline X64_INSTR x64_load_high(int32_t d, X64_MEM s) {
  return x64_code(X64_66 | X64_0F | 0x16, d, 0, &s);
}
static inline X64_INSTR x64_store_high(X64_MEM d, int32_t s) {
  return x64_code(X64_66 | X64_0F | 0x17, s, 0, &d);
}
/* The bits of two doubles as whole numbers, times 2^52 */
static inline X64_INSTR x64_shift_left_52(int32_t d) {
  X64_INSTR in = x64_code(X64_66 | X64_0F | 0x73, 6, d, NULL);
  x64_byte(&in, 52);
  return in;
}
/* The memory must be aligned to 16 bytes. */
static inline X64_INSTR x64_bits_mem(X64_BITS op, int32_t d, X64_MEM s) {
  return x64_code(X64_66 | X64_0F | (int32_t)op, d, 0, &s);
}
/* A load clears the high half. */
static inline X64_INSTR x64_load_sd(int32_t d, X64_MEM s) {
  return x64_code(X64_F2 | X64_0F | 0x10, d, 0, &s);
}
static inline X64_INSTR x64_store_sd(X64_MEM d, int32_t s) {
  return x64_code(X64_F2 | X64_0F | 0x11, s, 0, &d);
}
static inline X64_INSTR x64_load_pd(int32_t d, X64_MEM s) {
  return x64_code(X64_66 | X64_0F | 0x10, d, 0, &s);
}
static inline X64_INSTR x64_store_pd(X64_MEM d, int32_t s) {
  return x64_code(X64_66 | X64_0F | 0x11, s, 0, &d);
}
static inline X64_INSTR x64_ucomisd(int32_t a, int32_t b) {
  return x64_code(X64_66 | X64_0F | 0x2E, a, b, NULL);
}
/* Toward zero, and INT32_MIN if it does not fit. */
static inline X64_INSTR x64_cvttsd2si(int32_t d, int32_t s) {
  return x64_code(X64_F2 | X64_0F | 0x2C, d, s, NULL);
}
static inline X64_INSTR x64_cvtsi2sd(int32_t d, int32_t s) {
  return x64_code(X64_F2 | X64_0F | 0x2A, d, s, NULL);
}

/* General registers, 64 bits if wide and otherwise 32, which clears the high
   half of a result. d = d op s; CMP and TEST only set flags. */
typedef enum { X64_ADD_R = 0, X64_OR_R = 1, X64_AND_R = 4, X64_SUB_R = 5,
               X64_XOR_R = 6, X64_CMP_R = 7 } X64_ALU;

static inline int32_t x64_width(int32_t wide) { return wide ? X64_WIDE : 0; }

static inline X64_INSTR x64_alu(X64_ALU op, int32_t wide, int32_t d,
                                int32_t s) {
  return x64_code(x64_width(wide) | (int32_t)op << 3 | 1, s, d, NULL);
}
static inline X64_INSTR x64_alu_mem(X64_ALU op, int32_t wide, int32_t d,
                                    X64_MEM s) {
  return x64_code(x64_width(wide) | (int32_t)op << 3 | 3, d, 0, &s);
}
/* If mem is not NULL it takes the place of d. It needs a base. */
static inline X64_INSTR x64_alu_number(X64_ALU op, int32_t wide, int32_t d,
                                       const X64_MEM *mem, int32_t number) {
  X64_INSTR in;
  if (x64_is_int8(number)) {
    in = x64_code(x64_width(wide) | 0x83, (int32_t)op, d, mem);
    x64_byte(&in, number);
    return in;
  }
  if (mem == NULL && d == X64_RAX) { /* this one has a shorter form */
    in.size = 0;
    if (wide)
      x64_byte(&in, 0x48);
    x64_byte(&in, (int32_t)op << 3 | 5);
  } else {
    in = x64_code(x64_width(wide) | 0x81, (int32_t)op, d, mem);
  }
  x64_int32(&in, number);
  return in;
}
static inline X64_INSTR x64_test(int32_t wide, int32_t a, int32_t b) {
  return x64_code(x64_width(wide) | 0x85, b, a, NULL);
}
static inline X64_INSTR x64_neg(int32_t d) {
  return x64_code(X64_WIDE | 0xF7, 3, d, NULL);
}
static inline X64_INSTR x64_imul(int32_t d, int32_t s) {
  return x64_code(X64_WIDE | X64_0F | 0xAF, d, s, NULL);
}
/* by 2 to 63 */
static inline X64_INSTR x64_shr(int32_t d, int32_t count) {
  X64_INSTR in = x64_code(X64_WIDE | 0xC1, 5, d, NULL);
  x64_byte(&in, count);
  return in;
}
static inline X64_INSTR x64_mov(int32_t wide, int32_t d, int32_t s) {
  return x64_code(x64_width(wide) | 0x89, s, d, NULL);
}
static inline X64_INSTR x64_load(int32_t wide, int32_t d, X64_MEM s) {
  return x64_code(x64_width(wide) | 0x8B, d, 0, &s);
}
static inline X64_INSTR x64_store(int32_t wide, X64_MEM d, int32_t s) {
  return x64_code(x64_width(wide) | 0x89, s, 0, &d);
}
static inline X64_INSTR x64_load_byte(int32_t d, X64_MEM s) {
  return x64_code(X64_0F | 0xB6, d, 0, &s);
}
/* The memory needs a base. */
static inline X64_INSTR x64_store_number(int32_t wide, X64_MEM d,
                                         int32_t number) {
  X64_INSTR in = x64_code(x64_width(wide) | 0xC7, 0, 0, &d);
  x64_int32(&in, number);
  return in;
}
static inline X64_INSTR x64_lea(int32_t d, X64_MEM s) {
  return x64_code(X64_WIDE | 0x8D, d, 0, &s);
}
/* All 64 bits, in as few bytes as it takes for a number that is not
   negative. */
static inline X64_INSTR x64_mov_number(int32_t d, uint64_t number) {
  X64_INSTR in = {0, {0}};
  int32_t wide = number >> 32 != 0;
  if (wide || d > 7)
    x64_byte(&in, 0x40 | wide << 3 | d >> 3);
  x64_byte(&in, 0xB8 | (d & 7));
  x64_int32(&in, (int32_t)(uint32_t)number);
  if (wide)
    x64_int32(&in, (int32_t)(uint32_t)(number >> 32));
  return in;
}
/* The low byte of d = 1 if cond holds, otherwise 0 */
static inline X64_INSTR x64_setcc(int32_t cond, int32_t d) {
  return x64_code(X64_0F | X64_BYTE_REG | 0x90 | cond, 0, d, NULL);
}
/* d = the low byte of s */
static inline X64_INSTR x64_movzx_byte(int32_t d, int32_t s) {
  return x64_code(X64_0F | X64_BYTE_REG | 0xB6, d, s, NULL);
}

static inline X64_INSTR x64_push(int32_t r) {
  X64_INSTR in = {0, {0}};
  if (r > 7)
    x64_byte(&in, 0x41);
  x64_byte(&in, 0x50 | (r & 7));
  return in;
}
static inline X64_INSTR x64_pop(int32_t r) {
  X64_INSTR in = x64_push(r);
  in.bytes[in.size - 1] |= 8;
  return in;
}
static inline X64_INSTR x64_call(int32_t r) {
  return x64_code(0xFF, 2, r, NULL);
}
static inline X64_INSTR x64_call_mem(X64_MEM mem) {
  return x64_code(0xFF, 2, 0, &mem);
}
/* Distances count from the end of the instruction, whose last four bytes they
   are. */
static inline X64_INSTR x64_jmp(int32_t distance) {
  X64_INSTR in = {1, {0xE9}};
  x64_int32(&in, distance);
  return in;
}
static inline X64_INSTR x64_jcc(int32_t cond, int32_t distance) {
  X64_INSTR in = {2, {0x0F, (uint8_t)(0x80 | cond)}};
  x64_int32(&in, distance);
  return in;
}
static inline X64_INSTR x64_ret(void) {
  X64_INSTR in = {1, {0xC3}};
  return in;
}

#endif
