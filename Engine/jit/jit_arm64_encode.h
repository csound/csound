/*
  jit_arm64_encode.h: the arm64 instructions the JIT backend uses.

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

#ifndef JIT_ARM64_ENCODE_H
#define JIT_ARM64_ENCODE_H

#include <stdint.h>

/* Condition codes as the hardware numbers them. Flipping the low bit gives
   the opposite, including for unordered comparisons. */
enum { A64_EQ = 0, A64_NE = 1, A64_HS = 2, A64_LO = 3, A64_MI = 4, A64_VC = 7,
       A64_LS = 9, A64_GE = 10, A64_LT = 11, A64_GT = 12,
       A64_LE = 13 };

#define A64_3(base, m, n, d) \
  ((uint32_t)(base) | (uint32_t)(m) << 16 | (uint32_t)(n) << 5 | (uint32_t)(d))

/* Double-precision registers */
#define A64_FADD(d, n, m) A64_3(0x1E602800u, m, n, d)
#define A64_FSUB(d, n, m) A64_3(0x1E603800u, m, n, d)
#define A64_FMUL(d, n, m) A64_3(0x1E600800u, m, n, d)
#define A64_FDIV(d, n, m) A64_3(0x1E601800u, m, n, d)
#define A64_FABS(d, n) A64_3(0x1E60C000u, 0, n, d)
#define A64_FSQRT(d, n) A64_3(0x1E61C000u, 0, n, d)
/* to a whole number: down, up, by the current rounding mode, toward zero */
#define A64_FRINTM(d, n) A64_3(0x1E654000u, 0, n, d)
#define A64_FRINTP(d, n) A64_3(0x1E64C000u, 0, n, d)
#define A64_FRINTI(d, n) A64_3(0x1E67C000u, 0, n, d)
#define A64_FRINTZ(d, n) A64_3(0x1E65C000u, 0, n, d)
/* the bits as a whole number, times 2^52 */
#define A64_SHL_52(d, n) A64_3(0x5F745400u, 0, n, d)
#define A64_FMOV(d, n) A64_3(0x1E604000u, 0, n, d)
#define A64_FZERO(d) (0x9E6703E0u | (uint32_t)(d))
#define A64_FCMP(n, m) A64_3(0x1E602000u, m, n, 0)
#define A64_FCMP_ZERO(n) A64_3(0x1E602008u, 0, n, 0)
#define A64_FCSEL(d, n, m, cond) \
  (A64_3(0x1E600C00u, m, n, d) | (uint32_t)(cond) << 12)

/* Two doubles at a time */
#define A64_FADD_2D(d, n, m) A64_3(0x4E60D400u, m, n, d)
#define A64_FSUB_2D(d, n, m) A64_3(0x4EE0D400u, m, n, d)
#define A64_FMUL_2D(d, n, m) A64_3(0x6E60DC00u, m, n, d)
#define A64_DUP_2D(d, n) A64_3(0x4E080400u, 0, n, d)
#define A64_FABS_2D(d, n) A64_3(0x4EE0F800u, 0, n, d)
#define A64_FSQRT_2D(d, n) A64_3(0x6EE1F800u, 0, n, d)
#define A64_FRINTM_2D(d, n) A64_3(0x4E619800u, 0, n, d)
#define A64_FRINTP_2D(d, n) A64_3(0x4EE18800u, 0, n, d)
#define A64_FRINTI_2D(d, n) A64_3(0x6EE19800u, 0, n, d)
#define A64_FRINTZ_2D(d, n) A64_3(0x4EE19800u, 0, n, d)
#define A64_FNEG_2D(d, n) A64_3(0x6EE0F800u, 0, n, d)
#define A64_SHL_52_2D(d, n) A64_3(0x4F745400u, 0, n, d)
#define A64_ZERO_2D(d) (0x6F00E400u | (uint32_t)(d))
#define A64_FDIV_2D(d, n, m) A64_3(0x6E60FC00u, m, n, d)
#define A64_FCMGT_2D(d, n, m) A64_3(0x6EE0E400u, m, n, d)
#define A64_FCMGE_2D(d, n, m) A64_3(0x6E60E400u, m, n, d)
#define A64_FCMEQ_2D(d, n, m) A64_3(0x4E60E400u, m, n, d)
#define A64_FCMEQ_ZERO_2D(d, n) A64_3(0x4EE0D800u, 0, n, d)
#define A64_AND_V(d, n, m) A64_3(0x4E201C00u, m, n, d)
#define A64_BIC_V(d, n, m) A64_3(0x4E601C00u, m, n, d)
#define A64_ORR_V(d, n, m) A64_3(0x4EA01C00u, m, n, d)
#define A64_NOT_V(d, n) A64_3(0x6E205800u, 0, n, d)
#define A64_BSL_V(d, n, m) A64_3(0x6E601C00u, m, n, d) /* d = d ? n : m */
#define A64_BIT_V(d, n, m) A64_3(0x6EA01C00u, m, n, d) /* d = m ? n : d */
#define A64_ADDP_D(d, n) A64_3(0x5EF1B800u, 0, n, d)
/* LANE is 0 or 1. */
#define A64_INS_D1(d, n) A64_3(0x6E180400u, 0, n, d) /* high d = low n */
#define A64_DUP_D1(d, n) A64_3(0x5E180400u, 0, n, d) /* d = high n */
#define A64_INS_D_X(d, lane, n) \
  A64_3(0x4E081C00u | (uint32_t)(lane) << 20, 0, n, d)
#define A64_UMOV_X_D(d, n, lane) \
  A64_3(0x4E083C00u | (uint32_t)(lane) << 20, 0, n, d)
#define A64_LDR_Q(t, n, off) A64_MEM(0x3DC00000u, t, n, (off) / 16)
#define A64_STR_Q(t, n, off) A64_MEM(0x3D800000u, t, n, (off) / 16)
#define A64_LDR_Q_LITERAL(t, off) (0x9C000000u | A64_IMM19(off) | (uint32_t)(t))
#define A64_LDR_Q_X(t, n, m) A64_3(0x3CE06800u, m, n, t)
#define A64_STR_Q_X(t, n, m) A64_3(0x3CA06800u, m, n, t)

/* Loads and stores. OFF is in bytes and must fit the scaled 12-bit field. */
#define A64_MEM(base, t, n, scaled) \
  ((uint32_t)(base) | (uint32_t)(scaled) << 10 | (uint32_t)(n) << 5 | \
   (uint32_t)(t))
#define A64_LDR_D(t, n, off) A64_MEM(0xFD400000u, t, n, (off) / 8)
#define A64_STR_D(t, n, off) A64_MEM(0xFD000000u, t, n, (off) / 8)
#define A64_LDR_W(t, n, off) A64_MEM(0xB9400000u, t, n, (off) / 4)
#define A64_STR_W(t, n, off) A64_MEM(0xB9000000u, t, n, (off) / 4)
#define A64_LDR_X(t, n, off) A64_MEM(0xF9400000u, t, n, (off) / 8)
#define A64_STR_X(t, n, off) A64_MEM(0xF9000000u, t, n, (off) / 8)
#define A64_LDRB_W(t, n, off) A64_MEM(0x39400000u, t, n, off)
/* OFF is in instructions from the load. */
#define A64_LDR_D_LITERAL(t, off) (0x5C000000u | A64_IMM19(off) | (uint32_t)(t))
#define A64_LDR_D_X(t, n, m) A64_3(0xFC606800u, m, n, t)
#define A64_STR_D_X(t, n, m) A64_3(0xFC206800u, m, n, t)
#define A64_LDR_W_X(t, n, m) A64_3(0xB8606800u, m, n, t)
#define A64_STR_W_X(t, n, m) A64_3(0xB8206800u, m, n, t)
#define A64_LDR_X_X(t, n, m) A64_3(0xF8606800u, m, n, t)
#define A64_STR_XZR_X(n, m) A64_3(0xF8206800u, m, n, 31)
#define A64_LDR_D_LSL3(t, n, m) A64_3(0xFC607800u, m, n, t)
#define A64_STR_D_LSL3(t, n, m) A64_3(0xFC207800u, m, n, t)
#define A64_PAIR(base, t, t2, n, off) \
  (A64_3(base, 0, n, t) | (uint32_t)(t2) << 10 | (uint32_t)((off) / 8) << 15)
#define A64_STP_D(t, t2, n, off) A64_PAIR(0x6D000000u, t, t2, n, off)
#define A64_LDP_D(t, t2, n, off) A64_PAIR(0x6D400000u, t, t2, n, off)
#define A64_STP_Q(t, t2, n, off) A64_PAIR(0xAD000000u, t, t2, n, (off) / 2)
#define A64_LDP_Q(t, t2, n, off) A64_PAIR(0xAD400000u, t, t2, n, (off) / 2)
#define A64_STP_X(t, t2, n, off) A64_PAIR(0xA9000000u, t, t2, n, off)
#define A64_LDP_X(t, t2, n, off) A64_PAIR(0xA9400000u, t, t2, n, off)

/* General registers */
#define A64_MOVZ(d, imm, shift) \
  (0xD2800000u | (uint32_t)((shift) / 16) << 21 | (uint32_t)(imm) << 5 | \
   (uint32_t)(d))
#define A64_MOVK(d, imm, shift) \
  (0xF2800000u | (uint32_t)((shift) / 16) << 21 | (uint32_t)(imm) << 5 | \
   (uint32_t)(d))
#define A64_ADD_IMM(d, n, imm) A64_MEM(0x91000000u, d, n, imm)
/* imm * 4096 */
#define A64_ADD_IMM_LSL12(d, n, imm) (A64_ADD_IMM(d, n, imm) | 1u << 22)
#define A64_SUB_IMM(d, n, imm) A64_MEM(0xD1000000u, d, n, imm)
#define A64_ADD_X(d, n, m) A64_3(0x8B000000u, m, n, d)
#define A64_MOV_X(d, m) A64_3(0xAA0003E0u, m, 0, d)
#define A64_NEG_X(d, m) A64_3(0xCB0003E0u, m, 0, d)
#define A64_CMP_X(n, m) A64_3(0xEB00001Fu, m, n, 0)
#define A64_CMP_X_LSR(n, m, shift) \
  (A64_3(0xEB40001Fu, m, n, 0) | (uint32_t)(shift) << 10)
#define A64_CMP_W(n, m) A64_3(0x6B00001Fu, m, n, 0)
#define A64_CMP_W_IMM(n, imm) A64_MEM(0x7100001Fu, 0, n, imm)
#define A64_SUBS_IMM(d, n, imm) A64_MEM(0xF1000000u, d, n, imm)
#define A64_SUB_X(d, n, m) A64_3(0xCB000000u, m, n, d)
#define A64_MUL_X(d, n, m) A64_3(0x9B007C00u, m, n, d)
#define A64_CMP_W0(n) A64_3(0x7100001Fu, 0, n, 0)
/* compare Wn with 0 if cond holds, otherwise set the flags to nzcv */
#define A64_CCMP_W0(n, nzcv, cond) \
  (A64_3(0x7A400800u, 0, n, nzcv) | (uint32_t)(cond) << 12)
#define A64_CSET_W(d, cond) \
  (0x1A9F07E0u | (uint32_t)((cond) ^ 1) << 12 | (uint32_t)(d))

#define A64_CSETM_X(d, cond) \
  (0xDA9F03E0u | (uint32_t)((cond) ^ 1) << 12 | (uint32_t)(d))
#define A64_AND_W1(d, n) A64_3(0x12000000u, 0, n, d)
/* toward zero, and to the nearest there is if it does not fit */
#define A64_FCVTZS_W_D(d, n) A64_3(0x1E780000u, 0, n, d)
#define A64_SCVTF_D_W(d, n) A64_3(0x1E620000u, 0, n, d)
#define A64_FMOV_X_D(d, n) A64_3(0x9E660000u, 0, n, d)

/* Branches. OFF is in instructions from the branch. */
#define A64_B(off) (0x14000000u | ((uint32_t)(off) & 0x3FFFFFFu))
#define A64_IMM19(off) (((uint32_t)(off) & 0x7FFFFu) << 5)
#define A64_B_COND(cond, off) (0x54000000u | A64_IMM19(off) | (uint32_t)(cond))
#define A64_CBZ_W(t, off) (0x34000000u | A64_IMM19(off) | (uint32_t)(t))
#define A64_CBNZ_W(t, off) (0x35000000u | A64_IMM19(off) | (uint32_t)(t))
#define A64_CBZ_X(t, off) (0xB4000000u | A64_IMM19(off) | (uint32_t)(t))
#define A64_CBNZ_X(t, off) (0xB5000000u | A64_IMM19(off) | (uint32_t)(t))
#define A64_BLR(n) (0xD63F0000u | (uint32_t)(n) << 5)
#define A64_RET 0xD65F03C0u

#endif
