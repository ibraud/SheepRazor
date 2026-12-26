/*
 *  ppc-codegen-aarch64.h — ARM64 instruction encoding for PPC JIT
 *
 *  Reuses BasiliskII's codegen_arm64.h patterns adapted for PPC register model.
 *  This file provides the low-level ARM64 instruction emission macros.
 *
 *  Phase 2+ only — Phase 1 uses the optimized interpreter.
 *
 *  From rcarmo/macemu-jit at ba4a541f: written by Rui Carmo
 *  (https://github.com/rcarmo/macemu-jit), GNU GPL, version 2 or later.
 *  Changed for SheepRazor: the emission pointer is one variable, defined in
 *  a64-jit-emit.cpp, where each file that included this had its own; the
 *  instruction words come from a64-encode.h; the emitters nothing called
 *  and a register mapping nothing used are gone.
 *  The codegen_arm64.h it follows is Copyright (c) 2019 TomB, after the
 *  UAE JIT by Bernd Meyer and CCG by Ian Piumarta.
 */

#ifndef PPC_CODEGEN_AARCH64_H
#define PPC_CODEGEN_AARCH64_H

#include <stdint.h>
#include "a64-encode.h"

/* ---- Code emission pointer (defined in a64-jit-emit.cpp) ---- */
extern uint32_t *jit_code_ptr;

static inline void emit32(uint32_t insn) {
    *jit_code_ptr++ = insn;
}

/* ---- ARM64 register names ---- */
#define A64_X0   0
#define A64_X1   1
#define A64_X2   2
#define A64_X3   3
#define A64_X4   4
#define A64_X5   5
#define A64_X6   6
#define A64_X7   7
#define A64_X8   8
#define A64_X9   9
#define A64_X10  10
#define A64_X11  11
#define A64_X12  12
#define A64_X13  13
#define A64_X14  14
#define A64_X15  15
#define A64_X16  16
#define A64_X17  17
#define A64_X18  18
#define A64_X19  19
#define A64_X20  20
#define A64_X21  21
#define A64_X22  22
#define A64_X23  23
#define A64_X24  24
#define A64_X25  25
#define A64_X26  26
#define A64_X27  27
#define A64_X28  28
#define A64_FP   29
#define A64_LR   30
#define A64_SP   31
#define A64_XZR  31

/* ---- Emitters: one instruction word each, from a64-encode.h ---- */

static inline void a64_mov_reg(int rd, int rn) { emit32(a64_enc_mov_reg(rd, rn)); }
/* Use for 32-bit PPC GPR values cached in host regs; using a64_mov_reg() here
 * preserves stale upper 32 bits after handlers that intentionally use X ops
 * (e.g. 64-bit shifts for PPC shift>=32 semantics). */
static inline void a64_mov_w_reg(int rd, int rn) { emit32(a64_enc_mov_w_reg(rd, rn)); }
static inline void a64_mvn_w(int rd, int rm) { emit32(a64_enc_mvn_w(rd, rm)); }
static inline void a64_movz(int rd, uint16_t imm16, int hw) { emit32(a64_enc_movz(rd, imm16, hw)); }
static inline void a64_movk(int rd, uint16_t imm16, int hw) { emit32(a64_enc_movk(rd, imm16, hw)); }
static inline void a64_add_w(int rd, int rn, int rm) { emit32(a64_enc_add_w(rd, rn, rm)); }
static inline void a64_adds_w(int rd, int rn, int rm) { emit32(a64_enc_adds_w(rd, rn, rm)); }
static inline void a64_sub_w(int rd, int rn, int rm) { emit32(a64_enc_sub_w(rd, rn, rm)); }
static inline void a64_subs_w(int rd, int rn, int rm) { emit32(a64_enc_subs_w(rd, rn, rm)); }
static inline void a64_and_w(int rd, int rn, int rm) { emit32(a64_enc_and_w(rd, rn, rm)); }
static inline void a64_orr_w(int rd, int rn, int rm) { emit32(a64_enc_orr_w(rd, rn, rm)); }
static inline void a64_eor_w(int rd, int rn, int rm) { emit32(a64_enc_eor_w(rd, rn, rm)); }
static inline void a64_bic_w(int rd, int rn, int rm) { emit32(a64_enc_bic_w(rd, rn, rm)); }
static inline void a64_orn_w(int rd, int rn, int rm) { emit32(a64_enc_orn_w(rd, rn, rm)); }
static inline void a64_lslv_w(int rd, int rn, int rm) { emit32(a64_enc_lslv_w(rd, rn, rm)); }
static inline void a64_lsrv_w(int rd, int rn, int rm) { emit32(a64_enc_lsrv_w(rd, rn, rm)); }
static inline void a64_rev_w(int rd, int rn) { emit32(a64_enc_rev_w(rd, rn)); }
static inline void a64_rev16_w(int rd, int rn) { emit32(a64_enc_rev16_w(rd, rn)); }
static inline void a64_cmp_w_zero(int rn) { emit32(a64_enc_cmp_w_zero(rn)); }
static inline void a64_csel_w(int rd, int rn, int rm, int cond) { emit32(a64_enc_csel_w(rd, rn, rm, cond)); }
static inline void a64_cmp_w_imm(int rn, uint32_t imm12) { emit32(a64_enc_cmp_w_imm(rn, imm12)); }
static inline void a64_cmn_w_imm(int rn, uint32_t imm12) { emit32(a64_enc_cmn_w_imm(rn, imm12)); }
static inline void a64_csinc_w(int rd, int rn, int rm, int cond) { emit32(a64_enc_csinc_w(rd, rn, rm, cond)); }
static inline void a64_cset_w(int rd, int cond) { emit32(a64_enc_cset_w(rd, cond)); }
static inline void a64_bfi_w(int rd, int rn, int lsb, int width) { emit32(a64_enc_bfi_w(rd, rn, lsb, width)); }
static inline void a64_tst_w_bit(int rn, int bit) { emit32(a64_enc_tst_w_bit(rn, bit)); }
static inline void a64_ldr_w_imm(int rt, int rn, uint32_t offset) { emit32(a64_enc_ldr_w_imm(rt, rn, offset)); }
static inline void a64_str_w_imm(int rt, int rn, uint32_t offset) { emit32(a64_enc_str_w_imm(rt, rn, offset)); }
static inline void a64_stp_pre(int rt1, int rt2, int rn, int imm) { emit32(a64_enc_stp_pre(rt1, rt2, rn, imm)); }
static inline void a64_ldp_post(int rt1, int rt2, int rn, int imm) { emit32(a64_enc_ldp_post(rt1, rt2, rn, imm)); }
static inline void a64_br(int rn) { emit32(a64_enc_br(rn)); }
static inline void a64_ret(void) { emit32(a64_enc_ret()); }

/* ---- Condition codes ---- */
#define A64_CC_EQ  0x0
#define A64_CC_NE  0x1
#define A64_CC_CS  0x2
#define A64_CC_CC  0x3
#define A64_CC_MI  0x4
#define A64_CC_PL  0x5
#define A64_CC_VS  0x6
#define A64_CC_VC  0x7
#define A64_CC_HI  0x8
#define A64_CC_LS  0x9
#define A64_CC_GE  0xA
#define A64_CC_LT  0xB
#define A64_CC_GT  0xC
#define A64_CC_LE  0xD
#define A64_CC_AL  0xE


#endif /* PPC_CODEGEN_AARCH64_H */
