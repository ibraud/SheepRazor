/*
 *  a64-jit.cpp — PPC → AArch64 direct codegen JIT: the compiler: a block from guest code, and the interface to the CPU
 *
 *  Compiles PPC basic blocks to native ARM64 instructions.
 *  Generated code is called as: void block(powerpc_registers *regs)
 *  with x0 = regs pointer. Block reads/writes GPR/CR/LR/CTR/PC via
 *  LDR/STR at known offsets from x0 (moved to callee-saved x20).
 *
 *  Written by Rui Carmo (https://github.com/rcarmo/macemu-jit, at
 *  ba4a541f), GNU GPL, version 2 or later. Changes for SheepRazor
 *  Copyright (C) 2026 Isaac Braud. Changed here:
 *  register offsets come from this tree's powerpc_registers; guest
 *  memory is reached through VMBaseDiff, which is not zero on macOS;
 *  code is written inside the W^X write window macOS requires, through
 *  SheepStation's helpers in jit-target-cache.hpp; icbi
 *  goes through the CPU, which gathers its lines for isync as the
 *  interpreter does and flushes the decode cache as well; lswx and stswx are left to the interpreter; a compare's
 *  CR field, and a pending CR0, are built in 9 instructions after the
 *  compare where they took 14 to 18 (SS_JIT_SHORT_CR); bc and bclr
 *  test their CR bit with one TBZ, TBNZ or TST, on the CR word a
 *  compare just before left in a register where there is one
 *  (SS_JIT_CR_BIT_TEST). Fixed here: a
 *  CR0 left pending by a record form was built with XER[SO] as mtxer
 *  had since left it, and not built at all on the not-taken exit of
 *  bdnz and bdz; a full block table was flushed in the middle of a
 *  compile, leaving the new block pointing at code that later compiles
 *  overwrote; the report every 100,000 blocks (a64-jit-stats.cpp) left
 *  host FP flags raised, which the guest's next FPSCR read took as its
 *  own. Also changed here: when guest code changes, only the
 *  blocks over it are dropped, where any change over compiled code
 *  used to drop them all; every chainable exit is recorded so that it
 *  can be unlinked (see the block address cache). Guest stores over
 *  compiled code drop it (see ppc_jit_code_lines). The instruction
 *  cache is invalidated over the code written, not over the whole cache
 *  when there is much of it (a64-jit-written.h). A block that ends in
 *  bc keeps the register cache (SS_JIT_REGCACHE_BC).
 *  ppc_jit_aarch64_invalidate_range() has the name and purpose of a function
 *  in Ken Hawkins' SheepStation; the code here is written for this tree.
 */


#ifdef __aarch64__

#include "a64-jit-internal.h"
#include "jit-target-cache.hpp"

/* SS_JIT_DENY: instructions left to the interpreter, for finding a
 * miscompiled one. Comma-separated: "63" is a primary opcode, "31.266"
 * a primary opcode with its extended opcode (bits 1-10; for 59 and 63
 * also tried as bits 1-5). "all" compiles nothing. */
static bool jit_deny_primary[64];
static uint32_t jit_deny_pair[64];
static int jit_deny_pairs = -1;

static bool jit_denied(uint32_t op) {
	if (jit_deny_pairs < 0) {
		jit_deny_pairs = 0;
		const char *e = getenv("SS_JIT_DENY");
		while (e && *e) {
			if (!strncmp(e, "all", 3))
				for (int i = 0; i < 64; i++) jit_deny_primary[i] = true;
			else {
				char *end;
				unsigned long p = strtoul(e, &end, 10);
				if (*end == '.') {
					unsigned long x = strtoul(end + 1, &end, 10);
					if (jit_deny_pairs < 64 && p < 64) jit_deny_pair[jit_deny_pairs++] = (uint32_t)(p << 16 | x);
				} else if (p < 64)
					jit_deny_primary[p] = true;
				e = end;
			}
			const char *c = strchr(e, ',');
			e = c ? c + 1 : NULL;
		}
		if (getenv("SS_JIT_DENY"))
			fprintf(stderr, "PPC-JIT-A64: SS_JIT_DENY=%s\n", getenv("SS_JIT_DENY"));
	}
	uint32_t opc = op >> 26;
	if (jit_deny_primary[opc]) return true;
	for (int i = 0; i < jit_deny_pairs; i++) {
		uint32_t p = jit_deny_pair[i] >> 16, x = jit_deny_pair[i] & 0xffff;
		if (p != opc)
			continue;
		if (opc == 4) {
			/* AltiVec: the VA forms' 6 bits (4.46 vmaddfp), or the VX forms'
			 * 11, with Rc (4.1734 vcmpgtfp.) */
			if (((op & 0x30) ? op & 0x3f : op & 0x7ff) == x)
				return true;
		} else if (((op >> 1) & 0x3ff) == x || ((opc == 59 || opc == 63) && ((op >> 1) & 0x1f) == x))
			return true;
	}
	return false;
}

/* ---- One emitter for each PowerPC instruction ----
 *
 * Each takes the instruction and its address, emits its code, and returns
 * false to leave the instruction (and so the block from there) to the
 * interpreter. The tables after them say which opcode has which. */
typedef bool (*jit_emit_fn)(uint32_t op, uint32_t pc);

/* Instructions that are never compiled */
static bool jit_op_interpreted(uint32_t op, uint32_t pc) {
	(void)op; (void)pc;
	return false;
}

/* ---- Which emitter each opcode has ---- */

struct jit_op_entry {
	uint16_t code;
	jit_emit_fn emit;
};

static bool jit_op_x31(uint32_t op, uint32_t pc);
static bool jit_op_x19(uint32_t op, uint32_t pc);
static bool jit_op_altivec(uint32_t op, uint32_t pc);

/* By primary opcode */
static const jit_op_entry jit_ops_primary[] = {
	{ 14, jit_op_addi },	/* addi / li */
	{ 15, jit_op_addis },	/* addis / lis */
	{ 23, jit_op_rlwnm },	/* rlwnm rA,rS,rB,MB,ME (rotate left word then AND mask) */
	{ 24, jit_op_ori },	/* ori (and NOP = ori 0,0,0) */
	{ 25, jit_op_oris },	/* oris */
	{ 26, jit_op_xori },	/* xori rA,rS,UIMM */
	{ 27, jit_op_xoris },	/* xoris rA,rS,UIMM */
	{ 28, jit_op_andi_rc },	/* andi. */
	{ 29, jit_op_andis_rc },	/* andis. — rA = rS & (UIMM << 16), always updates CR0 */
	{ 32, jit_op_lwz },	/* lwz rD,d(rA) */
	{ 36, jit_op_stw },	/* stw rS,d(rA) */
	{ 34, jit_op_lbz },	/* lbz rD,d(rA) */
	{ 38, jit_op_stb },	/* stb rS,d(rA) */
	{ 40, jit_op_lhz },	/* lhz rD,d(rA) */
	{ 44, jit_op_sth },	/* sth rS,d(rA) */
	{ 12, jit_op_addic },	/* addic rD,rA,SIMM (sets XER[CA]) */
	{ 21, jit_op_rlwinm },	/* rlwinm rA,rS,SH,MB,ME */
	{ 20, jit_op_rlwimi },	/* rlwimi rA,rS,SH,MB,ME (insert) */
	{ 33, jit_op_lwzu },	/* lwzu rD,d(rA) — load word and update rA */
	{ 37, jit_op_stwu },	/* stwu rS,d(rA) — store word and update rA */
	{ 8, jit_op_subfic },	/* subfic rD,rA,SIMM (rD = SIMM - rA, set CA) */
	{ 10, jit_op_cmpli },	/* cmpli (cmplwi) crD,rA,UIMM */
	{ 11, jit_op_cmpi },	/* cmpi (cmpwi) crD,rA,SIMM */
	{ 16, jit_op_bc },	/* bc/bdnz/bdz/beq/bne family */
	{ 17, jit_op_interpreted },	/* sc — system call: fall back so interpreter raises it */
	{ 18, jit_op_b },	/* b/bl (unconditional branch) */
	{ 6, jit_op_sheep },	/* SheepShaver custom EMUL_OP / EXEC_NATIVE opcode */
	{ 42, jit_op_lha },	/* lha rD,d(rA) — load halfword algebraic (sign-extended) */
	{ 2, jit_op_interpreted },	/* tdi — trap doubleword immediate: fall back to interpreter */
	{ 3, jit_op_interpreted },	/* twi — trap word immediate: fall back so trap conditions are evaluated */
	{ 7, jit_op_mulli },	/* mulli rD,rA,SIMM */
	{ 13, jit_op_addic_rc },	/* addic. rD,rA,SIMM (sets XER[CA] + CR0) */
	{ 35, jit_op_lbzu },	/* lbzu rD,d(rA) */
	{ 39, jit_op_stbu },	/* stbu rS,d(rA) */
	{ 41, jit_op_lhzu },	/* lhzu rD,d(rA) */
	{ 43, jit_op_lhau },	/* lhau rD,d(rA) */
	{ 45, jit_op_sthu },	/* sthu rS,d(rA) */
	{ 49, jit_op_lfsu },	/* lfsu frD,d(rA) */
	{ 51, jit_op_lfdu },	/* lfdu frD,d(rA) */
	{ 53, jit_op_stfsu },	/* stfsu frS,d(rA) */
	{ 55, jit_op_stfdu },	/* stfdu frS,d(rA) */
	{ 46, jit_op_lmw },	/* lmw rD,d(rA) — load multiple words */
	{ 47, jit_op_stmw },	/* stmw rS,d(rA) — store multiple words */
	{ 48, jit_op_lfs },	/* lfs frD,d(rA) — load float single */
	{ 50, jit_op_lfd },	/* lfd frD,d(rA) — load float double */
	{ 52, jit_op_stfs },	/* stfs frS,d(rA) — store float single */
	{ 54, jit_op_stfd },	/* stfd frS,d(rA) — store float double */
	{ 30, jit_op_interpreted },	/* rld* — EXCLUDED: 64-bit G5/PPC970 rotate/shift family is out-of-ISA for the 32-bit PPC profile */
	{ 58, jit_op_interpreted },	/* ld/ldu/lwa — EXCLUDED: raw 64-bit memory path needs guarded helpers */
	{ 62, jit_op_interpreted },	/* std/stdu — EXCLUDED: raw 64-bit memory path needs guarded helpers */
	{ 56, jit_op_interpreted },	/* lq — EXCLUDED: raw paired 64-bit memory path needs guarded helpers */
	{ 31, jit_op_x31 },
	{ 19, jit_op_x19 },	/* CR ops, bclr, bcctr, isync */
	{ 4, jit_op_altivec },	/* AltiVec via NEON */
	{ 63, jit_op_fp_double },
	{ 59, jit_op_fp_single },
};

/* Opcode 31, by extended opcode (bits 21 to 30) */
static const jit_op_entry jit_ops_x31[] = {
	{ 0, jit_op_cmp },	/* cmp (cmpw crD,rA,rB) — signed compare */
	{ 266, jit_op_add },	/* add / add. */
	{ 778, jit_op_add },	/* addo / addo. */
	{ 40, jit_op_subf },	/* subf (rD = rB - rA) */
	{ 552, jit_op_subf },	/* subfo / subfo. */
	{ 28, jit_op_and },	/* and */
	{ 444, jit_op_or },	/* or / or. (also mr) */
	{ 316, jit_op_xor },	/* xor */
	{ 104, jit_op_neg },	/* neg / neg. */
	{ 26, jit_op_cntlzw },	/* cntlzw */
	{ 922, jit_op_extsh },	/* extsh */
	{ 954, jit_op_extsb },	/* extsb */
	{ 747, jit_op_mullwo },	/* mullwo / mullwo. (OE bit set) */
	{ 235, jit_op_mullw },	/* mullw */
	{ 491, jit_op_divw },	/* divw */
	{ 1003, jit_op_divwo },	/* divwo / divwo. */
	{ 19, jit_op_mfcr },	/* mfcr rD */
	{ 144, jit_op_mtcrf },	/* mtcrf CRM,rS */
	{ 339, jit_op_mfspr },	/* mfspr */
	{ 467, jit_op_mtspr },	/* mtspr */
	{ 824, jit_op_srawi },	/* srawi rA,rS,SH (arithmetic shift right immediate, set CA) */
	{ 24, jit_op_slw },	/* slw rA,rS,rB (shift left word) */
	{ 536, jit_op_srw },	/* srw rA,rS,rB (shift right word) */
	{ 792, jit_op_sraw },	/* sraw rA,rS,rB (arithmetic shift right, set CA) */
	{ 32, jit_op_cmpl },	/* cmpl (cmplw crD,rA,rB) */
	{ 23, jit_op_lwzx },	/* lwzx rD,rA,rB */
	{ 103, jit_op_lvx },	/* lvx vD,rA,rB */
	{ 359, jit_op_lvx },	/* lvxl: as lvx; the LRU hint means nothing here */
	{ 231, jit_op_stvx },	/* stvx vS,rA,rB */
	{ 487, jit_op_stvx },	/* stvxl */
	{ 7, jit_op_lvex },	/* lvebx vD,rA,rB */
	{ 39, jit_op_lvex },	/* lvehx */
	{ 71, jit_op_lvex },	/* lvewx */
	{ 135, jit_op_stvex },	/* stvebx vS,rA,rB */
	{ 167, jit_op_stvex },	/* stvehx */
	{ 199, jit_op_stvex },	/* stvewx */
	{ 6, jit_op_lvs },	/* lvsl vD,rA,rB */
	{ 38, jit_op_lvs },	/* lvsr */
	{ 151, jit_op_stwx },	/* stwx rS,rA,rB */
	{ 8, jit_op_subfc },	/* subfc rD,rA,rB (rD = rB - rA, set CA) */
	{ 520, jit_op_subfc },	/* subfco / subfco. */
	{ 136, jit_op_subfe },	/* subfe rD,rA,rB (rD = ~rA + rB + CA) */
	{ 648, jit_op_subfe },	/* subfeo / subfeo. */
	{ 10, jit_op_addc },	/* addc rD,rA,rB (set CA) */
	{ 522, jit_op_addc },	/* addco / addco. */
	{ 138, jit_op_adde },	/* adde rD,rA,rB (rD = rA + rB + CA) */
	{ 650, jit_op_adde },	/* addeo / addeo. */
	{ 234, jit_op_addme },	/* addme rD,rA (rD = rA + CA - 1, set CA) */
	{ 202, jit_op_addze },	/* addze rD,rA (rD = rA + CA, set CA) */
	{ 232, jit_op_subfme },	/* subfme rD,rA (rD = ~rA + CA - 1, set CA) */
	{ 200, jit_op_subfze },	/* subfze rD,rA (rD = ~rA + CA, set CA) */
	{ 476, jit_op_nand },	/* nand rA,rS,rB  (rA = ~(rS & rB)) */
	{ 124, jit_op_nor },	/* nor rA,rS,rB */
	{ 284, jit_op_eqv },	/* eqv rA,rS,rB (XNOR) */
	{ 60, jit_op_andc },	/* andc rA,rS,rB */
	{ 412, jit_op_orc },	/* orc rA,rS,rB */
	{ 459, jit_op_divwu },	/* divwu rD,rA,rB (unsigned divide) */
	{ 971, jit_op_divwu },	/* divwuo / divwuo. */
	{ 75, jit_op_mulhw },	/* mulhw rD,rA,rB (high word of signed multiply) */
	{ 11, jit_op_mulhwu },	/* mulhwu rD,rA,rB (high word of unsigned multiply) */
	{ 87, jit_op_lbzx },	/* lbzx rD,rA,rB */
	{ 215, jit_op_stbx },	/* stbx rS,rA,rB */
	{ 279, jit_op_lhzx },	/* lhzx rD,rA,rB */
	{ 407, jit_op_sthx },	/* sthx rS,rA,rB */
	{ 343, jit_op_lhax },	/* lhax rD,rA,rB (load halfword algebraic indexed) */
	{ 371, jit_op_mftb },	/* mftb/mftbu rD — move from time base */
	{ 119, jit_op_lbzux },	/* lbzux rD,rA,rB */
	{ 247, jit_op_stbux },	/* stbux rS,rA,rB */
	{ 311, jit_op_lhzux },	/* lhzux rD,rA,rB */
	{ 439, jit_op_sthux },	/* sthux rS,rA,rB */
	{ 375, jit_op_lhaux },	/* lhaux rD,rA,rB */
	{ 55, jit_op_lwzux },	/* lwzux rD,rA,rB */
	{ 183, jit_op_stwux },	/* stwux rS,rA,rB */
	{ 790, jit_op_lhbrx },	/* lhbrx rD,rA,rB */
	{ 918, jit_op_sthbrx },	/* sthbrx rS,rA,rB */
	{ 534, jit_op_lwbrx },	/* lwbrx rD,rA,rB */
	{ 662, jit_op_stwbrx },	/* stwbrx rS,rA,rB */
	{ 535, jit_op_lfsx },	/* lfsx frD,rA,rB */
	{ 567, jit_op_lfsux },	/* lfsux frD,rA,rB */
	{ 599, jit_op_lfdx },	/* lfdx frD,rA,rB */
	{ 631, jit_op_lfdux },	/* lfdux frD,rA,rB */
	{ 663, jit_op_stfsx },	/* stfsx frS,rA,rB */
	{ 695, jit_op_stfsux },	/* stfsux frS,rA,rB */
	{ 727, jit_op_stfdx },	/* stfdx frS,rA,rB */
	{ 759, jit_op_stfdux },	/* stfdux frS,rA,rB */
	{ 1014, jit_op_dcbz },	/* dcbz rA,rB — zero cache line (32 bytes) */
	{ 54, jit_op_dcb_hint },	/* dcbst — data cache block store */
	{ 86, jit_op_dcb_hint },	/* dcbf  — data cache block flush */
	{ 246, jit_op_dcb_hint },	/* dcbt  — data cache block touch (prefetch hint) */
	{ 278, jit_op_dcb_hint },	/* dcbtst — data cache block touch for store */
	{ 982, jit_op_icbi },	/* icbi rA,rB — instruction cache block invalidate */
	{ 598, jit_op_sync },	/* sync  — synchronize */
	{ 854, jit_op_sync },	/* eieio — enforce in-order execution of I/O */
	{ 512, jit_op_mcrxr },	/* mcrxr crD — move XER[SO,OV,CA] to CR field, clear XER flags */
	{ 20, jit_op_lwarx },	/* lwarx rD,rA,rB — load word and reserve */
	{ 150, jit_op_stwcx_rc },	/* stwcx. rS,rA,rB — store word conditional (honors reservation) */
	{ 595, jit_op_interpreted },	/* mfsr — not in interpreter decode table; must not compile (interpreter treats as execute_illegal → skip with ignoreillegal) */
	{ 659, jit_op_interpreted },	/* mfsrin — same */
	{ 83, jit_op_mfmsr },	/* mfmsr rD — match interpreter's simplified MSR value */
	{ 310, jit_op_eciwx },	/* eciwx rD,rA,rB — external control in word: NOP */
	{ 438, jit_op_ecowx },	/* ecowx rS,rA,rB — external control out word: NOP */
	{ 822, jit_op_dss },	/* dss — data stream stop: NOP */
	{ 342, jit_op_dst },	/* dst — data stream touch: NOP */
	{ 374, jit_op_dstst },	/* dstst — data stream touch for store: NOP */
	{ 597, jit_op_lswi },	/* lswi rD,rA,NB */
	{ 725, jit_op_stswi },	/* stswi rS,rA,NB */
	{ 533, jit_op_interpreted },	/* lswx rD,rA,rB — runtime byte count from XER Left to the interpreter: the unrolled byte loop below reads guest memory without the valid-address check. */
	{ 661, jit_op_interpreted },	/* stswx rS,rA,rB — runtime byte count from XER as lswx */
	{ 27, jit_op_interpreted },	/* sld */
	{ 539, jit_op_interpreted },	/* srd */
	{ 794, jit_op_interpreted },	/* srad */
	{ 826, jit_op_interpreted },	/* sradi */
	{ 58, jit_op_interpreted },	/* cntlzd */
	{ 986, jit_op_interpreted },	/* extsw */
	{ 233, jit_op_interpreted },	/* mulld */
	{ 9, jit_op_interpreted },	/* mulhdu */
	{ 73, jit_op_interpreted },	/* mulhd */
	{ 457, jit_op_interpreted },	/* divdu */
	{ 489, jit_op_interpreted },	/* divd */
	{ 21, jit_op_interpreted },	/* ldx */
	{ 53, jit_op_interpreted },	/* ldux */
	{ 149, jit_op_interpreted },	/* stdx */
	{ 181, jit_op_interpreted },	/* stdux */
	{ 84, jit_op_interpreted },	/* ldarx */
	{ 214, jit_op_interpreted },	/* stdcx. */
	{ 4, jit_op_interpreted },	/* tw — trap word: to the interpreter, which tests the trap condition. This used to compile as nothing, trap or not. Mac OS 9.0.4 runs no tw while booting, so no block of it ends here. */
};

/* Opcode 19, by extended opcode */
static const jit_op_entry jit_ops_x19[] = {
	{ 16, jit_op_bclr },	/* bclr — branch conditional to LR */
	{ 528, jit_op_bcctr },	/* bcctr — branch conditional to CTR */
	{ 150, jit_op_isync },	/* isync */
	{ 0, jit_op_mcrf },	/* mcrf crfD,crfS — copy CR field */
	{ 257, jit_op_crlogic },	/* crand  crbD,crbA,crbB */
	{ 449, jit_op_crlogic },	/* cror   crbD,crbA,crbB */
	{ 193, jit_op_crlogic },	/* crxor  crbD,crbA,crbB */
	{ 33, jit_op_crlogic },	/* crnor  crbD,crbA,crbB */
	{ 129, jit_op_crlogic },	/* crandc crbD,crbA,crbB */
	{ 289, jit_op_crlogic },	/* creqv  crbD,crbA,crbB */
	{ 417, jit_op_crlogic },	/* crorc  crbD,crbA,crbB */
	{ 225, jit_op_crlogic },	/* crnand crbD,crbA,crbB */
};

/* Opcode 4 (AltiVec), by the low 11 bits */
static const jit_op_entry jit_ops_vx[] = {
	{ 0, jit_op_vx_binary },
	{ 64, jit_op_vx_binary },
	{ 128, jit_op_vx_binary },
	{ 10, jit_op_vfp_arith },	/* vaddfp FADD */
	{ 74, jit_op_vfp_arith },	/* vsubfp FSUB */
	{ 1034, jit_op_vfp_arith },	/* vmaxfp FMAX */
	{ 1098, jit_op_vfp_arith },	/* vminfp FMIN */
	{ 198, jit_op_vcmpfp },
	{ 198 | 0x400, jit_op_vcmpfp },	/* vcmpeqfp[.] FCMEQ */
	{ 454, jit_op_vcmpfp },
	{ 454 | 0x400, jit_op_vcmpfp },	/* vcmpgefp[.] FCMGE */
	{ 710, jit_op_vcmpfp },
	{ 710 | 0x400, jit_op_vcmpfp },	/* vcmpgtfp[.] FCMGT */
	{ 6, jit_op_vcmp_int },
	{ 6 | 0x400, jit_op_vcmp_int },	/* vcmpequb[.] CMEQ.16B */
	{ 70, jit_op_vcmp_int },
	{ 70 | 0x400, jit_op_vcmp_int },	/* vcmpequh[.] CMEQ.8H */
	{ 134, jit_op_vcmp_int },
	{ 134 | 0x400, jit_op_vcmp_int },	/* vcmpequw[.] CMEQ.4S */
	{ 518, jit_op_vcmp_int },
	{ 518 | 0x400, jit_op_vcmp_int },	/* vcmpgtub[.] CMHI.16B */
	{ 582, jit_op_vcmp_int },
	{ 582 | 0x400, jit_op_vcmp_int },	/* vcmpgtuh[.] CMHI.8H */
	{ 646, jit_op_vcmp_int },
	{ 646 | 0x400, jit_op_vcmp_int },	/* vcmpgtuw[.] CMHI.4S */
	{ 774, jit_op_vcmp_int },
	{ 774 | 0x400, jit_op_vcmp_int },	/* vcmpgtsb[.] CMGT.16B */
	{ 838, jit_op_vcmp_int },
	{ 838 | 0x400, jit_op_vcmp_int },	/* vcmpgtsh[.] CMGT.8H */
	{ 902, jit_op_vcmp_int },
	{ 902 | 0x400, jit_op_vcmp_int },	/* vcmpgtsw[.] CMGT.4S */
	{ 1024, jit_op_vx_binary },
	{ 1088, jit_op_vx_binary },
	{ 1152, jit_op_vx_binary },
	{ 1028, jit_op_vx_binary },
	{ 1092, jit_op_vx_binary },
	{ 1156, jit_op_vx_binary },
	{ 1220, jit_op_vx_binary },
	{ 1284, jit_op_vnor },
	{ 266, jit_op_vrefp },	/* vrefp */
	{ 330, jit_op_vrefp },	/* vrsqrtefp */
	{ 394, jit_op_vexptefp },
	{ 458, jit_op_vexptefp },
	{ 522, jit_op_vrfi },	/* vrfin FRINTN */
	{ 586, jit_op_vrfi },	/* vrfiz FRINTZ */
	{ 650, jit_op_vrfi },	/* vrfip FRINTP */
	{ 714, jit_op_vrfi },	/* vrfim FRINTM */
	{ 908, jit_op_vspltisw },
	{ 844, jit_op_vspltish },
	{ 780, jit_op_vspltisb },
	{ 258, jit_op_vx_binary },	/* vmaxsb SMAX.16B */
	{ 322, jit_op_vx_binary },	/* vmaxsh SMAX.8H */
	{ 386, jit_op_vx_binary },	/* vmaxsw SMAX.4S */
	{ 2, jit_op_vx_binary },	/* vmaxub UMAX.16B */
	{ 66, jit_op_vx_binary },	/* vmaxuh UMAX.8H */
	{ 130, jit_op_vx_binary },	/* vmaxuw UMAX.4S */
	{ 770, jit_op_vx_binary },	/* vminsb SMIN.16B */
	{ 834, jit_op_vx_binary },	/* vminsh SMIN.8H */
	{ 898, jit_op_vx_binary },	/* vminsw SMIN.4S */
	{ 514, jit_op_vx_binary },	/* vminub UMIN.16B */
	{ 578, jit_op_vx_binary },	/* vminuh UMIN.8H */
	{ 642, jit_op_vx_binary },	/* vminuw UMIN.4S */
	{ 260, jit_op_vshift },
	{ 324, jit_op_vshift },
	{ 388, jit_op_vshift },
	{ 516, jit_op_vshift },
	{ 580, jit_op_vshift },
	{ 644, jit_op_vshift },
	{ 772, jit_op_vshift },
	{ 836, jit_op_vshift },
	{ 900, jit_op_vshift },
	{ 4, jit_op_vshift },
	{ 68, jit_op_vshift },
	{ 132, jit_op_vshift },
	{ 524, jit_op_vspltb },	/* vspltb DUP.16B */
	{ 588, jit_op_vsplth },	/* vsplth DUP.8H */
	{ 652, jit_op_vspltw },	/* vspltw DUP.4S */
	{ 966, jit_op_vcmpbfp },
	{ 966 | 0x400, jit_op_vcmpbfp },
	{ 1026, jit_op_interpreted },	/* vavgub — EXCLUDED: rounded-average semantics not proven native */
	{ 1090, jit_op_interpreted },	/* vavguh — EXCLUDED: rounded-average semantics not proven native */
	{ 1154, jit_op_interpreted },	/* vavguw — EXCLUDED: rounded-average semantics not proven native */
	{ 1282, jit_op_interpreted },	/* vavgsb — EXCLUDED until signed average encoding/lane order is verified */
	{ 1346, jit_op_interpreted },	/* vavgsh — EXCLUDED until signed average encoding/lane order is verified */
	{ 1410, jit_op_interpreted },	/* vavgsw — EXCLUDED until signed average encoding/lane order is verified */
	{ 512, jit_op_vaddsub_sat },
	{ 576, jit_op_vaddsub_sat },
	{ 640, jit_op_vaddsub_sat },
	{ 768, jit_op_vaddsub_sat },
	{ 832, jit_op_vaddsub_sat },
	{ 896, jit_op_vaddsub_sat },
	{ 1536, jit_op_vaddsub_sat },
	{ 1600, jit_op_vaddsub_sat },
	{ 1664, jit_op_vaddsub_sat },
	{ 1792, jit_op_vaddsub_sat },
	{ 1856, jit_op_vaddsub_sat },
	{ 1920, jit_op_vaddsub_sat },
	{ 12, jit_op_vmrg },
	{ 76, jit_op_vmrg },
	{ 140, jit_op_vmrg },
	{ 268, jit_op_vmrg },
	{ 332, jit_op_vmrg },
	{ 396, jit_op_vmrg },
	{ 778, jit_op_vcfx },
	{ 842, jit_op_vcfx },
	{ 846, jit_op_vupkpx },
	{ 974, jit_op_vupkpx },
	{ 906, jit_op_vctxs },
	{ 970, jit_op_vctxs },
	{ 8, jit_op_vmul },
	{ 72, jit_op_vmul },
	{ 264, jit_op_vmul },
	{ 328, jit_op_vmul },
	{ 520, jit_op_vmul },
	{ 584, jit_op_vmul },
	{ 776, jit_op_vmul },
	{ 840, jit_op_vmul },
	{ 14, jit_op_vpk },
	{ 78, jit_op_vpk },
	{ 142, jit_op_vpk },
	{ 206, jit_op_vpk },
	{ 270, jit_op_vpk },
	{ 334, jit_op_vpk },
	{ 398, jit_op_vpk },
	{ 462, jit_op_vpk },
	{ 526, jit_op_vupk },
	{ 590, jit_op_vupk },
	{ 654, jit_op_vupk },
	{ 718, jit_op_vupk },
	{ 452, jit_op_vsl_vsr },
	{ 708, jit_op_vsl_vsr },
	{ 1036, jit_op_vslo_vsro },
	{ 1100, jit_op_vslo_vsro },
	{ 1540, jit_op_mfvscr },	/* mfvscr (AltiVec PEM, p. 6-23): vD = 96 zero bits || VSCR */
	{ 1604, jit_op_mtvscr },	/* mtvscr (AltiVec PEM, p. 6-24): VSCR = the last word of vB */
	{ 782, jit_op_vpkpx },
	{ 1544, jit_op_vsum4 },
	{ 1800, jit_op_vsum4 },
	{ 1608, jit_op_vsum4 },
	{ 1672, jit_op_vsum2sws },
	{ 1928, jit_op_vsumsws },
};

/* Opcode 4, by the low 6 bits, for what the low 11 do not name */
static const jit_op_entry jit_ops_va[] = {
	{ 46, jit_op_vmaddfp },	/* vmaddfp: vA*vC + vB, fused (FMLA) */
	{ 47, jit_op_vmaddfp },	/* vnmsubfp: -(vA*vC - vB), fused, so an exact zero comes out -0 */
	{ 44, jit_op_vsldoi },	/* vsldoi (AltiVec PEM, p. 6-136): bytes SH to SH+15 of vA || vB */
	{ 43, jit_op_vperm },	/* vperm — mask control bytes and map PPC architectural lanes to internal lanes before TBL */
	{ 42, jit_op_vsel },	/* vsel: BSL mask=vc, true=vb, false=va */
	{ 32, jit_op_vmhaddshs },
	{ 33, jit_op_vmhaddshs },
	{ 34, jit_op_vmladduhm },	/* vmladduhm (p. 6-88): the low half of vA * vB + vC */
	{ 36, jit_op_vmsum },
	{ 37, jit_op_vmsum },
	{ 38, jit_op_vmsum },
	{ 40, jit_op_vmsum },
	{ 39, jit_op_vmsum_sat },
	{ 41, jit_op_vmsum_sat },
};

/* The tables above, indexed by opcode; 0 where there is no emitter */
static jit_emit_fn jit_emit_primary[64];
static jit_emit_fn jit_emit_x31[1024];
static jit_emit_fn jit_emit_x19[1024];
static jit_emit_fn jit_emit_vx[2048];
static jit_emit_fn jit_emit_va[64];

static void jit_ops_fill(jit_emit_fn *by_code, const jit_op_entry *ops, size_t count) {
	for (size_t i = 0; i < count; i++)
		by_code[ops[i].code] = ops[i].emit;
}

#define JIT_OPS_FILL(by_code, ops) jit_ops_fill(by_code, ops, sizeof(ops) / sizeof(ops[0]))

static void jit_ops_init(void) {
	JIT_OPS_FILL(jit_emit_primary, jit_ops_primary);
	JIT_OPS_FILL(jit_emit_x31, jit_ops_x31);
	JIT_OPS_FILL(jit_emit_x19, jit_ops_x19);
	JIT_OPS_FILL(jit_emit_vx, jit_ops_vx);
	JIT_OPS_FILL(jit_emit_va, jit_ops_va);
}

static bool jit_op_x31(uint32_t op, uint32_t pc) {
	jit_emit_fn emit = jit_emit_x31[PPC_XO(op)];
	if (!emit) {
		jit_xo_miss[(op >> 1) & 0x3FF]++;
		return false;
	}
	return emit(op, pc);
}

static bool jit_op_x19(uint32_t op, uint32_t pc) {
	jit_emit_fn emit = jit_emit_x19[(op >> 1) & 0x3FF];
	return emit ? emit(op, pc) : false; /* unknown opcode 19 sub-op: stop compilation */
}

static bool jit_op_altivec(uint32_t op, uint32_t pc) {
	jit_emit_fn emit = jit_emit_vx[op & 0x7FF];
	if (!emit)
		emit = jit_emit_va[op & 0x3F];
	return emit ? emit(op, pc) : false;
}

/* ---- Compile one PPC instruction ---- */
static bool compile_one(uint32_t op, uint32_t pc) {
	uint32_t opc = PPC_OPC(op);
	jit_emit_fn emit = jit_emit_primary[opc];
	if (!emit) {
		jit_miss_count[opc]++;
		return false;
	}
	return emit(op, pc);
}

/* ---- Public API ---- */

bool ppc_jit_aarch64_init(size_t cache_size_kb)
{
	jit_ops_init();
	jit_cache_size = cache_size_kb * 1024;
	jit_cache_base = (uint8_t *)jit_cache_alloc(jit_cache_size);
	if (!jit_cache_base) {
		fprintf(stderr, "PPC-JIT-A64: failed to allocate %zu KB code cache\n", cache_size_kb);
		return false;
	}
	jit_cache_wp = (uint32_t *)jit_cache_base;
	jit_cache_high = jit_cache_wp;
	jit_cache_end = (uint32_t *)(jit_cache_base + jit_cache_size);
	jit_written_setup();
	jit_bc_flush();
	fprintf(stderr, "PPC-JIT-A64: code cache %zu KB at %p, block cache %d buckets / %d pool\n",
	        cache_size_kb, jit_cache_base, JIT_BC_BUCKETS, JIT_BC_POOL);
	return true;
}

void ppc_jit_aarch64_exit(void)
{
	jit_report_misses();
	if (jit_cache_base) {
		jit_cache_free(jit_cache_base, jit_cache_size);
		jit_cache_base = NULL;
	}
}

static bool opcode_may_touch_guest_memory(uint32_t op) {
	uint32_t opc = op >> 26;
	if ((opc >= 32 && opc <= 56) || opc == 58 || opc == 62)
		return true; /* D/DS-form scalar/FP/string/64-bit load-store family */
	if (opc == 31) {
		uint32_t xo = (op >> 1) & 0x3FF;
		switch (xo) {
		case 20: case 21: case 23: case 53: case 54: case 55: case 84: case 87:
		case 119: case 149: case 150: case 151: case 181: case 183: case 214: case 215:
		case 247: case 279: case 311: case 343: case 375: case 407: case 439:
		case 535: case 567: case 597: case 599: case 631: case 663: case 695:
		case 725: case 727: case 759: case 1014:
		/* The AltiVec loads and stores. Opcode 4 touches only VRs and VSCR */
		case 7: case 39: case 71: case 103: case 135: case 167: case 199: case 231:
		case 359: case 487:
			return true;
		default:
			break;
		}
	}
	return false;
}

/* RA gate: the register cache is path-insensitive, so it is used only
 * where every runtime path through the block sees the same mapping.
 * Guest-memory accesses are allowed: a flush+reset barrier is emitted
 * before each one, so the register struct is authoritative across the
 * access (helper, MMIO and fault paths read guest state through RSTATE).
 * A bc ends its block (jit_op_ends_block()) and leaves it by two
 * exits, each of which writes every dirty cached register back
 * (emit_branch_exits(), emit_epilogue_with_pc(): ra_flush_all() keeps
 * the mapping, so the second exit writes back what the first did), so
 * it ends the scan as b, blr, bclr and bcctr do. Before 2026-12-25 it
 * turned the cache off for the whole block, a rule from when a bc could
 * branch within its block; SS_JIT_REGCACHE_BC=0 brings that back
 * (jit_regcache_bc_enabled()). */
static bool block_allows_register_allocation(uint32_t pc, const uint8_t *host_base, uint32_t guest_base, size_t region_size) {
	uint32_t cur_pc = pc;
	const uint64_t guest_end = (uint64_t)guest_base + region_size;
	for (int i = 0; i < 512; i++, cur_pc += 4) {
		if (cur_pc < guest_base || (uint64_t)cur_pc + 4 > guest_end)
			break;
		const uint8_t *p = host_base + (cur_pc - guest_base);
		uint32_t op = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
		              ((uint32_t)p[2] << 8) | p[3];
		if (op == 0x00000000 || op == 0x4E800020) break;
		uint32_t opc = op >> 26;
		if (opc == 16) {             /* bc ends the block, by two exits */
			if (!jit_regcache_bc_enabled())
				return false;
			break;
		}
		if (opc == 18) break;        /* b/bl terminates the block */
		if (opc == 19) {
			uint32_t xo = (op >> 1) & 0x3FF;
			if (xo == 16 || xo == 528) break; /* bclr/bcctr terminate */
		}
	}
	return true;
}

/* A big-endian instruction word of the guest code being compiled */
static inline uint32_t jit_guest_op(const uint8_t *host_base, uint32_t guest_base, uint32_t pc) {
	const uint8_t *p = host_base + (pc - guest_base);
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | p[3];
}

void (*ppc_jit_aarch64_recovered)(const char *what) = NULL;

/* Block address cache lookup — return cached block without recompiling.
 * False when there is none, or it was dropped as corrupt. */
static bool jit_block_from_cache(uint32_t pc, ppc_jit_block *out) {
	const struct jit_bc_entry *cached = jit_bc_lookup(pc);
	if (!cached)
		return false;
	/* A cached block's code MUST point inside the code cache. Under heavy
	 * icbi/isync flushing the dispatch was observed to call fn(jblk.code)
	 * with code pointing outside the cache (a mapped library ELF header) ->
	 * wild BLR -> SIGILL. Validate and, if corrupt, drop the stale entry and
	 * recompile fresh (safe: a block is always recompilable from guest RAM). */
	uint8_t *cc = (uint8_t *)cached->code;
	if (cc >= jit_cache_base && cc < jit_cache_base + jit_cache_size) {
#ifdef SS_JIT_BENCH_CENSUS
		jit_bench_stats.cache_hits++;
#endif
		out->code       = cached->code;
		out->chain_code = cached->chain_code;
		out->code_size    = 0; /* not tracked for cached entries */
		out->ppc_start_pc = pc;
		out->ppc_end_pc   = pc; /* not tracked for cached entries */
		out->n_insns      = cached->n_insns;
		out->complete     = cached->complete;
		return true;
	}
	if (ppc_jit_aarch64_recovered)
		ppc_jit_aarch64_recovered("a JIT block table entry outside the code cache");
	/* Stale/corrupt cache invariant: a direct predecessor may already have been
	 * patched to this entry's chain_code, so a per-PC unlink would not be enough. */
	ppc_jit_aarch64_flush();
	/* stale/corrupt entry: drop it and recompile fresh from a clean cache */
	return false;
}

/* Flushes everything when the code cache or the block table is full. False
 * when there is no code cache to write into. */
static bool jit_make_room(void) {
	if (!jit_cache_wp || jit_cache_wp >= jit_cache_end - 2048 || jit_bc_full()) {
		/* Code cache full — flush everything and start over. The 2048-word (8KB)
		 * margin guarantees a fresh block has room to compile before the
		 * per-instruction overflow guard below can trip; the old 256-word margin
		 * was far smaller than a large block's emission (guarded load/store
		 * sequences, unrolled string ops), so a block compiled near the end
		 * overflowed past jit_cache_end into the adjacent mapping -> executing it
		 * ran off the cache into foreign bytes -> wild branch / SIGILL. */
		fprintf(stderr, "PPC-JIT-A64: %s full, flushing\n",
		        jit_bc_full() ? "block table" : "code cache");
		ppc_jit_aarch64_flush();
		jit_stats.flush_full++;
		jit_stats.flush_other--;
		if (!jit_cache_wp) return false;
	}
	return true;
}

/* Starts a block at the cache's write pointer: the compiler's state for one
 * block, and the prologue. Returns the chain entry: the code position after
 * the prologue. Other blocks chain here via B <chain_code> — RSTATE (x20)
 * must already be valid and callee-saved regs remain on the outer frame. */
static uint32_t *jit_block_begin(uint32_t pc) {
	jit_code_ptr = jit_cache_wp;
	jit_compiling_block_pc = pc;
	jit_exit_tag = JIT_EXIT_OTHER;
	jit_compile_sites = -1;
	jit_fp_record_barrier();
	jit_fp_forward_forget();
	jit_n_fp_stubs = 0;
	jit_n_nan_fixups = 0;
	jit_rn_tested = false;
	jit_vfp_saved = false;

	/* Prologue: save callee-saved regs, set x20 = regs ptr from x0 */
	a64_stp_pre(A64_FP, A64_LR, A64_SP, -16);
	a64_stp_pre(19, RSTATE, A64_SP, -16);  /* save x19, x20 */
	a64_stp_pre(21, 22, A64_SP, -16);      /* save x21, x22 */
	a64_stp_pre(23, 24, A64_SP, -16);      /* save x23, x24 */
	a64_stp_pre(25, 26, A64_SP, -16);      /* save x25, x26 */
	a64_stp_pre(27, 28, A64_SP, -16);      /* save x27, x28 */
	a64_mov_reg(RSTATE, A64_X0);
	uint32_t *chain_entry = jit_code_ptr;

	jit_blocks_attempted++;
	lazy_cr0_valid = false;
	lazy_cr0_reg = -1;
	jit_cr_word_forget();
	jit_vr_flushed = 0;
	ra_reset();
	return chain_entry;
}

/* Per-instruction overflow guard (asked once a block has an instruction): never let a block's emitted code cross
 * jit_cache_end. A single PPC instruction can expand to several KB: the
 * runtime-count lswx generator emits >1024 words in the worst case, so use
 * the same 2048-word (8KB) margin as the fresh-block cache-full pre-check.
 * The NaN fix-ups still to come after the block's exit count too, and
 * the first must stay in reach of its B.VS (2^18 words). */
static bool jit_block_short_of_room(void) {
	return jit_code_ptr + jit_n_fp_stubs * JIT_FP_STUB_MAX_WORDS
	           + jit_n_nan_fixups * JIT_NAN_FIXUP_MAX_WORDS >= jit_cache_end - 2048
	    || (jit_n_fp_stubs > 0 && jit_code_ptr - jit_fp_stubs[0].branch[0] >= (1 << 18) - 16384)
	    || (jit_n_nan_fixups > 0 && jit_code_ptr - jit_nan_fixups[0].branch >= (1 << 18) - 16384);
}

/* Block-terminating opcodes. Conditional branches emit both taken and
 * fall-through return epilogues in their emitters, so no later instruction
 * belongs to this compiled block. Keeping the dead fall-through bytes in
 * n_insns also makes retirement accounting wrong. */
static bool jit_op_ends_block(uint32_t op) {
	const uint32_t opc = op >> 26, xo = (op >> 1) & 0x3FF;
	if (opc == 16 || opc == 18 || opc == 6)
		return true;	/* bc, b/bl, or SheepShaver helper */
	/* isync does not end the block: it leaves it only when icbi lines are
	 * pending, and goes on past it otherwise */
	if (opc == 19)
		return xo == 16 || xo == 528;	/* bclr/bcctr */
	/* icbi: may invalidate code (the pending lines) + returns to dispatch;
	 * MUST end the block */
	return opc == 31 && xo == 982;
}

/* blr — block terminator */
static void jit_emit_blr(void) {
	lazy_flush_cr0();
	ra_flush_all();
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_LR);
	emit_clear_branch_target_low_bits(RTMP0);
	a64_str_w_imm(RTMP0, RSTATE, PPCR_PC);
	emit_indirect_exit();
}

/* What an instruction needs settled before its own code */
static void jit_emit_before_op(uint32_t op) {
	/* RA barrier: before any guest-memory access, write back all dirty cached
	 * GPRs and drop the cache so the struct is authoritative across the access.
	 * The guarded load/store helper (and any MMIO re-entry or fault/skip path)
	 * reads — and may modify — guest GPRs via RSTATE, so cached-only dirty values
	 * must be in the struct before the access, and post-access reads must reload
	 * in case the struct changed. This makes RA-enabled memory-touching blocks
	 * exactly equivalent to direct struct LDR/STR at every memory boundary while
	 * still caching the straight-line arithmetic runs between accesses. */
	if (ra_enabled && opcode_may_touch_guest_memory(op)) {
		ra_flush_all();
		ra_reset();
	}

	/* A CR0 left pending by an earlier record form is built with XER[SO]
	 * as it is when it is built: build it before anything that can change
	 * SO. That is mtxer, mcrxr and the OE forms; apart from mtxer, all are
	 * opcode 31 with 0x400 set (which a few others have too, at no harm). */
	if ((op >> 26) == 31 && ((op & 0x400)
	    || (((op >> 1) & 0x3FF) == 467 && (((op >> 16) & 0x1F) | ((op >> 6) & 0x3E0)) == 1)))
		lazy_flush_cr0();

	/* A scalar FP instruction raises or reads the host's flags: the
	 * vector instructions' go first */
	if ((op >> 26) == 59 || (op >> 26) == 63)
		emit_vfp_flags_settle();

	if (!jit_fp_record_keeps_pending(op))
		jit_fp_record_barrier();
	jit_fp_forward_op(op);
}

/* An instruction left to the interpreter: the block ends before it */
static void jit_emit_fallback_exit(uint32_t op, uint32_t pc) {
	jit_total_miss++;
	jit_miss_count[op >> 26]++;
	jit_cum_fail_opc[op >> 26]++;
	if ((op >> 26) == 31) jit_cum_fail_xo31[(op >> 1) & 0x3FF]++;
	jit_cum_fail_total++;
	lazy_flush_cr0();
	jit_exit_tag = JIT_EXIT_FALLBACK;
	emit_epilogue_with_pc(pc);
}

/* A block as it is compiled */
struct jit_block_build {
	uint32_t cur_pc;	/* the next instruction's guest address */
	int n_compiled;
	bool complete;		/* false when it stops at an instruction it could not take, or for room */
	bool emitted_exit;
};

/* Compiles instructions from b.cur_pc until one ends the block. False for a
 * block that would be empty. */
static bool jit_compile_insns(jit_block_build &b, const uint8_t *host_base, uint32_t guest_base, uint64_t guest_end) {
	for (int i = 0; i < 512; i++) {
		if (b.cur_pc < guest_base || (uint64_t)b.cur_pc + 4 > guest_end)
			break;

		if (b.n_compiled > 0 && jit_block_short_of_room()) {
			lazy_flush_cr0();
			emit_epilogue_with_pc(b.cur_pc);
			b.emitted_exit = true;
			b.complete = false;
			break;
		}

		const uint32_t op = jit_guest_op(host_base, guest_base, b.cur_pc);

		if (op == 0x4E800020 && !jit_denied(op)) {
			jit_emit_blr();
			b.emitted_exit = true;
			b.n_compiled++;
			b.cur_pc += 4;
			break;
		}

		if (op == 0x00000000) { /* illegal — end of test code / zero-filled memory */
			if (b.n_compiled == 0)
				return false; /* don't compile empty blocks */
			lazy_flush_cr0();
			jit_exit_tag = JIT_EXIT_FALLBACK;
			emit_epilogue_with_pc(b.cur_pc);
			b.emitted_exit = true;
			b.n_compiled++;
			b.cur_pc += 4;
			break;
		}

		jit_emit_before_op(op);

		if (jit_denied(op) || !compile_one(op, b.cur_pc)) {
			jit_emit_fallback_exit(op, b.cur_pc);
			b.emitted_exit = true;
			b.complete = false;
			break;
		}

		jit_total_hit++;
		b.n_compiled++;
		b.cur_pc += 4;

		/* The emitter of an instruction that ends the block already emitted
		 * the terminal epilogue/return, even when it ended in a direct chain
		 * branch instead of a RET. Mark that so the caller doesn't append a
		 * spurious fallthrough epilogue at cur_pc. */
		if (jit_op_ends_block(op)) {
			b.emitted_exit = true;
			break;
		}
	}
	return true;
}

/* SS_JIT_DUMP=FILE: append each block as guest pc, byte count, host
 * address and the code, for checking the generated code offline */
static void jit_dump_block(uint32_t pc, const uint32_t *code_start, size_t code_bytes, bool kept) {
	static FILE *dump = NULL;
	static int dump_on = -1;
	if (dump_on < 0) {
		const char *e = getenv("SS_JIT_DUMP");
		dump = e && *e ? fopen(e, "wb") : NULL;
		dump_on = dump != NULL;
	}
	if (!dump_on || !kept)
		return;
	uint32_t hdr[2] = { pc, (uint32_t)code_bytes };
	uint64_t at = (uint64_t)(uintptr_t)code_start;
	fwrite(hdr, sizeof(hdr), 1, dump);
	fwrite(&at, sizeof(at), 1, dump);
	fwrite(code_start, 1, code_bytes, dump);
	fflush(dump);	/* the tests leave through _exit */
}

/* A compiled block is counted and goes into the block address cache; one
 * with no instruction is dropped */
static void jit_block_finish(uint32_t pc, uint32_t *code_start, uint32_t *chain_entry_start, const jit_block_build &b) {
	if (b.complete && b.n_compiled > 0) jit_blocks_complete++;
#ifdef SS_JIT_BENCH_CENSUS
	if (b.n_compiled > 0) {
		jit_bench_stats.fresh_success++;
		if (b.complete) jit_bench_stats.fresh_complete++;
		else jit_bench_stats.fresh_partial++;
	} else {
		jit_bench_stats.compile_failures++;
	}
#endif

	/* Insert into block address cache so future executions skip recompilation.
	 * chain_entry_start is the code position immediately after the prologue;
	 * other blocks can branch directly there to skip the callee-save overhead. */
	if (b.n_compiled > 0) {
		jit_bc_insert(pc, code_start, chain_entry_start, b.complete, b.n_compiled);
		static unsigned inserts = 0;
		if (jit_check_enabled() && (++inserts & 1023) == 0)
			jit_check_tables(0, 0);
	} else {
		/* Not kept: its exits are not exits of any block */
		jit_sites_release(jit_compile_sites);
		jit_compile_sites = -1;
	}
}

/* Kept out of line, away from the cache-hit path in ppc_jit_aarch64_compile() */
__attribute__((noinline)) static bool jit_compile_block(
	uint32_t pc,
	const uint8_t *host_base,
	uint32_t guest_base,
	size_t region_size,
	ppc_jit_block *out)
{
#ifdef SS_JIT_BENCH_CENSUS
	jit_bench_stats.compile_requests++;
#endif
	if (jit_block_from_cache(pc, out))
		return true;
	if (!jit_make_room())
		return false;

#ifdef SS_JIT_BENCH_CENSUS
	jit_bench_stats.fresh_attempts++;
#endif
	uint32_t *code_start = jit_cache_wp;
	uint32_t *chain_entry_start = jit_block_begin(pc);
	ra_enabled = block_allows_register_allocation(pc, host_base, guest_base, region_size);

	jit_block_build b = { pc, 0, true, false };
	if (!jit_compile_insns(b, host_base, guest_base, (uint64_t)guest_base + region_size)) {
#ifdef SS_JIT_BENCH_CENSUS
		jit_bench_stats.compile_failures++;
#endif
		return false;
	}

	/* Periodic report */
	if ((jit_blocks_attempted) % 100000 == 0 && jit_blocks_attempted > 0)
		jit_report_misses();

	/* If the block ran off the end of our straight-line window without any
	 * explicit terminator/failure epilogue, end it at the next PPC PC. */
	if (!b.emitted_exit && b.n_compiled > 0 && jit_code_ptr > code_start) {
		lazy_flush_cr0();
		emit_epilogue_with_pc(b.cur_pc);
		b.complete = false;
	}
	emit_nan_fixups();	/* After the last exit: reached only through their B.VS */
	emit_fp_stubs();	/* Likewise, through their conditional branches */

	size_t code_bytes = (uint8_t *)jit_code_ptr - (uint8_t *)code_start;
	jit_note_written(code_start, code_bytes);
	jit_dump_block(pc, code_start, code_bytes, b.n_compiled > 0);
	jit_cache_wp = jit_code_ptr;
	if (jit_cache_wp > jit_cache_high)
		jit_cache_high = jit_cache_wp;

	out->code = code_start;
	out->chain_code = chain_entry_start;
	out->code_size = code_bytes;
	out->ppc_start_pc = pc;
	out->ppc_end_pc = b.cur_pc;
	out->n_insns = b.n_compiled;
	out->complete = b.complete;

	jit_cum_report();

	jit_block_finish(pc, code_start, chain_entry_start, b);
	return b.n_compiled > 0;
}

/* No block at pc yet: compile one, inside the write window. A PC whose
 * first instruction does not compile is remembered (jit_nc_pc). */
__attribute__((noinline)) static bool jit_compile_fresh(
	uint32_t pc,
	const uint8_t *host_base,
	uint32_t guest_base,
	size_t region_size,
	ppc_jit_block *out)
{
	jit_cache_begin_write();
	jit_writing = true;
	bool ok = jit_compile_block(pc, host_base, guest_base, region_size, out);
	jit_writing = false;
	jit_cache_end_write_only();
	jit_sync_written();
	jit_stats.compiles++;
	if (!ok) jit_stats.failed++;
	if (jit_stats_on > 0)
		jit_exit_note(pc, ok);
	jit_stats_report();
	if (!ok && jit_stats_on > 0 && pc - guest_base < region_size) {
		static struct jit_log log = { "failed compiles" };
		const uint8_t *at = host_base + (pc - guest_base);
		if (jit_log_ok(&log))
			fprintf(stderr, "PPC-JIT-A64: no code for %08x (%02x%02x%02x%02x), left to the interpreter\n",
			        pc, at[0], at[1], at[2], at[3]);
	}

	if (!ok) {
		ppc_jit_aarch64_misses++;
		if (jit_stats_on > 0 && pc - guest_base < region_size)
			jit_miss_note(pc, host_base + (pc - guest_base));
		jit_nc_pc[(pc >> 2) & (JIT_NC_SIZE - 1)] = pc | 1;
		if (pc < jit_nc_min) jit_nc_min = pc;
		if ((uint64_t)pc + 4 > jit_nc_max) jit_nc_max = (uint64_t)pc + 4;
	}
	return ok;
}

uint64_t ppc_jit_aarch64_lookups, ppc_jit_aarch64_misses;

bool ppc_jit_aarch64_compile(
	uint32_t pc,
	const uint8_t *host_base,
	uint32_t guest_base,
	size_t region_size,
	ppc_jit_block *out)
{
	/* A block already compiled: one lookup, no write window, and none of
	 * jit_compile_block()'s large frame. The dispatcher comes here after
	 * every block that returns, so this is the hot path. An entry whose
	 * code is outside the cache goes on to jit_compile_block(), which
	 * flushes and compiles afresh. */
	/* A block that has just returned at pc because FPSCR[RN] is not round
	 * to nearest (emit_vfp_rn_test): the interpreter runs from pc, once.
	 * The mark is cleared on the next call whatever its PC, so it cannot
	 * hold back a later one. */
	if (__builtin_expect(jit_rn_interp_pc != 1, 0)) {
		const bool here = pc == jit_rn_interp_pc;
		jit_rn_interp_pc = 1;
		if (here)
			return false;
	}
	ppc_jit_aarch64_lookups++;
	const struct jit_bc_entry *cached = jit_bc_lookup(pc);
	if (cached) {
		const uint8_t *cc = (const uint8_t *)cached->code;
		if (cc >= jit_cache_base && cc < jit_cache_base + jit_cache_size) {
			if (jit_stats_on > 0) {
				if (jit_exit_now == JIT_EXIT_INDIRECT) {
					/* Why the jump cache sent a compiled target here */
					const struct jit_jc_entry *j = &jit_jc[jit_jc_index(pc)];
					jit_jc_why[j->pc == pc ? 0 : (j->pc == 1 ? 1 : 2)]++;
				}
				jit_exit_note(pc, true);
			}
#ifdef SS_JIT_BENCH_CENSUS
			jit_bench_stats.compile_requests++;
			jit_bench_stats.cache_hits++;
#endif
			out->code         = cached->code;
			out->chain_code   = cached->chain_code;
			out->code_size    = 0;  /* not tracked for cached entries */
			out->ppc_start_pc = pc;
			out->ppc_end_pc   = pc; /* not tracked for cached entries */
			out->n_insns      = cached->n_insns;
			out->complete     = cached->complete;
			/* Its jump cache slot may hold another PC by now */
			jit_jc_set(pc, cached->chain_code);
			/* SS_JIT_STATS counts these with the compiles. The report reads
			 * the clock, which on every hit would double the cost of a
			 * return to the dispatcher, so it is only tried now and then. */
			if (jit_stats_on > 0 && (++jit_stats.compiles & 1023) == 0)
				jit_stats_report();
			return true;
		}
	}

	const uint32_t nc = (pc >> 2) & (JIT_NC_SIZE - 1);
	if (jit_nc_pc[nc] == (pc | 1)) {
		ppc_jit_aarch64_misses++;
		if (jit_stats_on > 0) {
			jit_exit_note(pc, false);
			jit_miss_note(pc, host_base + (pc - guest_base));
			if ((jit_miss_total & 1023) == 0)
				jit_stats_report();
		}
		return false;
	}

	return jit_compile_fresh(pc, host_base, guest_base, region_size, out);
}

#endif /* __aarch64__ */
