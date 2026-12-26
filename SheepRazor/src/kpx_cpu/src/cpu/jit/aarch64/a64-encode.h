/*
 *  a64-encode.h — AArch64 instruction words
 *
 *  Each function returns the word for one instruction and changes nothing:
 *  the emitters in ppc-codegen-aarch64.h write these into the code cache.
 *  Registers are numbers 0 to 31 (31 is SP or the zero register, by the
 *  instruction). tests/jit/encode_test.cpp checks every one against the
 *  word an assembler gives.
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2
 *  or later. The words are those ppc-codegen-aarch64.h and ppc-jit.cpp of
 *  rcarmo/macemu-jit (at ba4a541f) emitted.
 */

#ifndef A64_ENCODE_H
#define A64_ENCODE_H

#include <stdint.h>

/* ---- Moves ---- */

/* MOV Xd, Xn (ORR Xd, XZR, Xn) */
static inline uint32_t a64_enc_mov_reg(int rd, int rn) { return 0xAA0003E0 | (rn << 16) | rd; }
/* MOV Wd, Wn, which clears the high half of Xd (ORR Wd, WZR, Wn) */
static inline uint32_t a64_enc_mov_w_reg(int rd, int rn) { return 0x2A0003E0 | (rn << 16) | rd; }
/* MVN Wd, Wm (ORN Wd, WZR, Wm) */
static inline uint32_t a64_enc_mvn_w(int rd, int rm) { return 0x2A2003E0 | (rm << 16) | rd; }
/* MOVZ Xd, #imm16, LSL #(16 * hw): the rest of Xd cleared */
static inline uint32_t a64_enc_movz(int rd, uint16_t imm16, int hw) { return 0xD2800000 | (hw << 21) | ((uint32_t)imm16 << 5) | rd; }
/* MOVK Xd, #imm16, LSL #(16 * hw): the rest of Xd kept */
static inline uint32_t a64_enc_movk(int rd, uint16_t imm16, int hw) { return 0xF2800000 | (hw << 21) | ((uint32_t)imm16 << 5) | rd; }

/* ---- 32-bit arithmetic and logic on registers ---- */

/* ADD Wd, Wn, Wm */
static inline uint32_t a64_enc_add_w(int rd, int rn, int rm) { return 0x0B000000 | (rm << 16) | (rn << 5) | rd; }
/* ADDS Wd, Wn, Wm (sets flags) */
static inline uint32_t a64_enc_adds_w(int rd, int rn, int rm) { return 0x2B000000 | (rm << 16) | (rn << 5) | rd; }
/* SUB Wd, Wn, Wm */
static inline uint32_t a64_enc_sub_w(int rd, int rn, int rm) { return 0x4B000000 | (rm << 16) | (rn << 5) | rd; }
/* SUBS Wd, Wn, Wm (sets flags) */
static inline uint32_t a64_enc_subs_w(int rd, int rn, int rm) { return 0x6B000000 | (rm << 16) | (rn << 5) | rd; }
/* AND Wd, Wn, Wm */
static inline uint32_t a64_enc_and_w(int rd, int rn, int rm) { return 0x0A000000 | (rm << 16) | (rn << 5) | rd; }
/* ORR Wd, Wn, Wm */
static inline uint32_t a64_enc_orr_w(int rd, int rn, int rm) { return 0x2A000000 | (rm << 16) | (rn << 5) | rd; }
/* EOR Wd, Wn, Wm */
static inline uint32_t a64_enc_eor_w(int rd, int rn, int rm) { return 0x4A000000 | (rm << 16) | (rn << 5) | rd; }
/* BIC Wd, Wn, Wm: Wn AND NOT Wm */
static inline uint32_t a64_enc_bic_w(int rd, int rn, int rm) { return 0x0A200000 | (rm << 16) | (rn << 5) | rd; }
/* ORN Wd, Wn, Wm: Wn OR NOT Wm */
static inline uint32_t a64_enc_orn_w(int rd, int rn, int rm) { return 0x2A200000 | (rm << 16) | (rn << 5) | rd; }
/* LSLV Wd, Wn, Wm: Wn shifted left by Wm mod 32 */
static inline uint32_t a64_enc_lslv_w(int rd, int rn, int rm) { return 0x1AC02000 | (rm << 16) | (rn << 5) | rd; }
/* LSRV Wd, Wn, Wm: Wn shifted right by Wm mod 32 */
static inline uint32_t a64_enc_lsrv_w(int rd, int rn, int rm) { return 0x1AC02400 | (rm << 16) | (rn << 5) | rd; }
/* REV Wd, Wn: the four bytes reversed */
static inline uint32_t a64_enc_rev_w(int rd, int rn) { return 0x5AC00800 | (rn << 5) | rd; }
/* REV16 Wd, Wn: the bytes of each halfword swapped */
static inline uint32_t a64_enc_rev16_w(int rd, int rn) { return 0x5AC00400 | (rn << 5) | rd; }
/* CMP Wn, #0 (SUBS WZR, Wn, #0) */
static inline uint32_t a64_enc_cmp_w_zero(int rn) { return 0x7100001F | (rn << 5); }
/* CSEL Wd, Wn, Wm, cond: Wn when the condition holds, else Wm */
static inline uint32_t a64_enc_csel_w(int rd, int rn, int rm, int cond) { return 0x1A800000 | (rm << 16) | (cond << 12) | (rn << 5) | rd; }
/* CMP Wn, #imm12 (SUBS WZR, Wn, #imm12): imm12 0 to 4095 */
static inline uint32_t a64_enc_cmp_w_imm(int rn, uint32_t imm12) { return 0x7100001F | (imm12 << 10) | (rn << 5); }
/* CMN Wn, #imm12 (ADDS WZR, Wn, #imm12): N, Z and V as CMP Wn, #-imm12 gives
 * them, so the signed conditions and EQ are the same; C is not */
static inline uint32_t a64_enc_cmn_w_imm(int rn, uint32_t imm12) { return 0x3100001F | (imm12 << 10) | (rn << 5); }
/* CSINC Wd, Wn, Wm, cond: Wn when the condition holds, else Wm + 1 */
static inline uint32_t a64_enc_csinc_w(int rd, int rn, int rm, int cond) { return 0x1A800400 | (rm << 16) | (cond << 12) | (rn << 5) | rd; }
/* CSET Wd, cond: 1 when the condition holds, else 0 (CSINC Wd, WZR, WZR, the
 * opposite condition) */
static inline uint32_t a64_enc_cset_w(int rd, int cond) { return a64_enc_csinc_w(rd, 31, 31, cond ^ 1); }
/* BFI Wd, Wn, #lsb, #width: the low width bits of Wn into Wd from bit lsb,
 * the rest of Wd kept */
static inline uint32_t a64_enc_bfi_w(int rd, int rn, int lsb, int width) { return 0x33000000 | (((32 - lsb) & 31) << 16) | ((width - 1) << 10) | (rn << 5) | rd; }
/* TST Wn, #(1 << bit) (ANDS WZR, Wn, #imm): Z when that bit is 0 */
static inline uint32_t a64_enc_tst_w_bit(int rn, int bit) { return 0x7200001F | (((32 - bit) & 31) << 16) | (rn << 5); }
/* TBZ and TBNZ Wt, #bit, label: branch when bit (0 to 31) is 0, or 1;
 * imm14 is the offset in words, -8192 to 8191 */
static inline uint32_t a64_enc_tbz_w(int rt, int bit, int32_t imm14) { return 0x36000000 | (bit << 19) | ((imm14 & 0x3FFF) << 5) | rt; }
static inline uint32_t a64_enc_tbnz_w(int rt, int bit, int32_t imm14) { return 0x37000000 | (bit << 19) | ((imm14 & 0x3FFF) << 5) | rt; }

/* ---- Loads and stores ---- */

/* LDR Wt, [Xn, #offset]: offset a multiple of 4, under 16384 */
static inline uint32_t a64_enc_ldr_w_imm(int rt, int rn, uint32_t offset) { return 0xB9400000 | ((offset / 4) << 10) | (rn << 5) | rt; }
/* STR Wt, [Xn, #offset] */
static inline uint32_t a64_enc_str_w_imm(int rt, int rn, uint32_t offset) { return 0xB9000000 | ((offset / 4) << 10) | (rn << 5) | rt; }
/* STP Xt1, Xt2, [Xn, #imm]!: imm a multiple of 8, -512 to 504 (a push) */
static inline uint32_t a64_enc_stp_pre(int rt1, int rt2, int rn, int imm) { return 0xA9800000 | (((imm / 8) & 0x7F) << 15) | (rt2 << 10) | (rn << 5) | rt1; }
/* LDP Xt1, Xt2, [Xn], #imm (a pop) */
static inline uint32_t a64_enc_ldp_post(int rt1, int rt2, int rn, int imm) { return 0xA8C00000 | (((imm / 8) & 0x7F) << 15) | (rt2 << 10) | (rn << 5) | rt1; }

/* ---- Branches ---- */

/* BR Xn */
static inline uint32_t a64_enc_br(int rn) { return 0xD61F0000 | (rn << 5); }
/* RET (to x30) */
static inline uint32_t a64_enc_ret(void) { return 0xD65F03C0; }

#endif /* A64_ENCODE_H */
