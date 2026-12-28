/*
 *  a64-jit-fpsupport.cpp — the AArch64 JIT: what the floating-point and AltiVec emitters share: FPRF records, and the stubs and NaN fix-ups after a block
 *
 *  Part of SheepRazor's AArch64 JIT, which began as ppc-jit.cpp, written by
 *  Rui Carmo (https://github.com/rcarmo/macemu-jit, at ba4a541f), GNU GPL,
 *  version 2 or later. Changes for SheepRazor Copyright (C) 2026 Isaac
 *  Braud; a64-jit.cpp lists them.
 */

#ifdef __aarch64__

#include "a64-jit-internal.h"

/* The record emitted last in the block being compiled, [start, end), while
 * nothing since can have read it; start is NULL otherwise. A block is
 * straight-line code that leaves only at its end. The record is read only
 * when the FPSCR is (fpscr_sync), and each operation that writes one
 * writes it whole, in compiled code or in the interpreter's instruction
 * that its stub calls. So when a second record comes and nothing between
 * reads the FPSCR (jit_fp_record_barrier()), the first is dead, and
 * becomes a branch over itself. FPRF is written every time: an
 * operation whose stub finds an invalid operation with VE set leaves FPRF
 * as it was. */
uint32_t *jit_rec_start;

/* Whether op, compiled, leaves a pending record dead-able: it reads no
 * FPSCR status bit, as non-FP instructions, fsel and the moves, and fcmpu
 * and fcmpo, whose stubs raise VXSNAN and VXVC but read no record; or it
 * writes a record itself. Every other opcode 59 or 63 form is a barrier
 * (mffs and mtfsf, and those left to the interpreter), so that one
 * compiled later is safe until it is added here. Mirrors the case 59 and
 * 63 decoding. */
bool jit_fp_record_keeps_pending(uint32_t op) {
	const uint32_t opc = op >> 26;
	if (opc != 59 && opc != 63)
		return true;
	if (op & 1)
		return false;
	switch ((op >> 1) & 0x1F) {
	case 18: case 20: case 21: case 25: case 28: case 29: case 30: case 31:
		return true;	/* arithmetic */
	case 23:
		return opc == 63;	/* fsel */
	}
	if (opc == 63)
		switch ((op >> 1) & 0x3FF) {
		case 0: case 32:	/* fcmpu, fcmpo */
		case 12: case 15:	/* frsp, fctiwz */
		case 40: case 72: case 136: case 264:	/* fneg, fmr, fnabs, fabs */
			return true;
		}
	return false;
}

struct jit_nan_fixup jit_nan_fixups[512];
int jit_n_nan_fixups;	/* pending in the block being compiled */

/* The pending fix-ups, here: after the block's last exit */
static void emit_vfp_nan_fixup(int i);
void emit_nan_fixups(void) {
	for (int i = 0; i < jit_n_nan_fixups; i++) {
		patch_cond_to_here(jit_nan_fixups[i].branch, 6);			/* B.VS here */
		emit_vfp_nan_fixup(i);
	}
	jit_n_nan_fixups = 0;
}

struct jit_fp_stub jit_fp_stubs[512];
int jit_n_fp_stubs;	/* pending in the block being compiled */

bool jit_fp_stubs_full(void) {
	return jit_n_fp_stubs >= (int)(sizeof(jit_fp_stubs) / sizeof(jit_fp_stubs[0]));
}

/* A stub for opcode, reached from b0 (and b1) on c0 (and c1); its back is
 * set when the instruction's code is done. The table must have room. */
int jit_add_fp_stub(uint32_t *b0, uint8_t c0, uint32_t *b1, uint8_t c1, uint32_t opcode) {
	const int n = jit_n_fp_stubs++;
	jit_fp_stubs[n].branch[0] = b0;
	jit_fp_stubs[n].cond[0] = c0;
	jit_fp_stubs[n].branch[1] = b1;
	jit_fp_stubs[n].cond[1] = c1;
	jit_fp_stubs[n].branch[2] = NULL;
	jit_fp_stubs[n].back = NULL;
	jit_fp_stubs[n].opcode = opcode;
	jit_fp_stubs[n].load_single = false;
	jit_fp_stubs[n].vfp_saved = jit_vfp_saved;
	jit_fp_stubs[n].zero_negate = false;
	jit_fp_stubs[n].zero_join = NULL;
	jit_fp_stubs[n].fp_reload = -1;
	return n;
}

/* Stub n is also reached from b on c; from there it calls the interpreter
 * at once, zero or not */
void jit_fp_stub_also(int n, uint32_t *b, uint8_t c) {
	jit_fp_stubs[n].branch[2] = b;
	jit_fp_stubs[n].cond[2] = c;
}

/* SS_JIT_FP_ZERO=0: a zero result goes to the interpreter, as before
 * 2026-12-27 */
static bool jit_fp_zero_enabled(void) {
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("SS_JIT_FP_ZERO");
		on = !(e && e[0] == '0');
		if (!on) fprintf(stderr, "PPC-JIT-A64: SS_JIT_FP_ZERO off\n");
	}
	return on != 0;
}

/* A zero result, +0 or -0, reaching stub n from its first two branches,
 * is taken there and goes on at join, the instruction's record, then its
 * result, as the usual case does after FPRF. The interpreter's
 * instruction does the same with a zero (ppc-execute.cpp,
 * execute_fp_arith_full and execute_fp_round): no invalid operation or
 * zero divide gives one, it computes the same host operation, whose flags
 * stand as they were raised (an underflow to zero raises UX and XX here as
 * there), and it writes the same record and FPRF for the zero's class and
 * sign, FE (0x02) and C (0x10) when negative. negate: the result is X1's
 * zero negated (fnmadd and its kin). The branch of jit_fp_stub_also, with
 * FPSCR[OE] or FPSCR[UE] set, still calls the interpreter: an enabled
 * underflow delivers an adjusted result. */
void jit_fp_stub_zero(int n, uint32_t *join, bool negate) {
	if (!jit_fp_zero_enabled())
		return;
	jit_fp_stubs[n].zero_join = join;
	jit_fp_stubs[n].zero_negate = negate;
}

/* The zero's case of stub i, here: at most 10 words. Leaves for the call
 * when X1 is not a zero. Clobbers x2 to x4, as the usual case's FPRF
 * does. */
static void emit_fp_stub_zero(int i) {
	emit32(0xF240F81F | (RTMP1 << 5));								/* TST X1,#0x7fffffffffffffff */
	uint32_t *not_zero = jit_code_ptr; emit32(0);					/* B.NE call */
	emit32(0xD37FFC00 | (RTMP1 << 5) | RTMP3);						/* LSR X3,X1,#63 */
	if (jit_fp_stubs[i].zero_negate)
		emit32(0x52000000 | (RTMP3 << 5) | RTMP3);					/* EOR W3,W3,#1 */
	a64_movz(RTMP2, 0x02, 0);										/* FE */
	emit32(0x33000000 | (28 << 16) | (RTMP3 << 5) | RTMP2);			/* BFI W2,W3,#4,#1: C when negative */
	a64_ldr_w_imm(RTMP4, RSTATE, PPCR_FPSCR);
	emit32(0x33000000 | (20 << 16) | (4 << 10) | (RTMP2 << 5) | RTMP4);	/* BFI W4,W2,#12,#5 */
	a64_str_w_imm(RTMP4, RSTATE, PPCR_FPSCR);
	emit32(0x14000000 | ((uint32_t)(jit_fp_stubs[i].zero_join - jit_code_ptr) & 0x3FFFFFF));	/* B join */
	patch_cond_to_here(not_zero, 1);
}

/* The interpreter's instruction op, here. Clobbers what a call does. */
void emit_fp_interp_call(uint32_t op) {
	a64_mov_reg(RTMP0, RSTATE);
	emit_load_imm32(RTMP1, (int32_t)op);
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_fp_interp);
	emit_blr(RTMP4);	/* BLR x4 */
}

/* The pending stubs, here: after the block's last exit */
void emit_fp_stubs(void) {
	const bool vfp_saved = jit_vfp_saved;
	for (int i = 0; i < jit_n_fp_stubs; i++) {
		jit_vfp_saved = jit_fp_stubs[i].vfp_saved;
		const bool zero = jit_fp_stubs[i].zero_join != NULL;
		for (int k = 0; k < (zero ? 2 : 3); k++)
			if (jit_fp_stubs[i].branch[k])
				patch_cond_to_here(jit_fp_stubs[i].branch[k], jit_fp_stubs[i].cond[k]);
		if (zero) {
			emit_fp_stub_zero(i);
			if (jit_fp_stubs[i].branch[2])		/* FPSCR[OE] or FPSCR[UE]: the call */
				patch_cond_to_here(jit_fp_stubs[i].branch[2], jit_fp_stubs[i].cond[2]);
		}
		if (jit_fp_stubs[i].load_single)
			emit_load_single_special();
		else
			emit_fp_interp_call(jit_fp_stubs[i].opcode);
		if (jit_fp_stubs[i].fp_reload >= 0)	/* D0 as the code after it has it */
			emit32(0xFD400000 | ((PPCR_FPR(jit_fp_stubs[i].fp_reload) / 8) << 10) | (RSTATE << 5) | 0);	/* LDR D0,[x20,#frD] */
		emit32(0x14000000 | ((uint32_t)(jit_fp_stubs[i].back - jit_code_ptr) & 0x3FFFFFF));	/* B back */
	}
	jit_vfp_saved = vfp_saved;
	jit_n_fp_stubs = 0;
}

/* The fix-up: each lane of the result that is a NaN becomes the first
 * source of that lane that is a NaN, made quiet, or, when none is, the
 * default NaN 0x7FC00000 (AltiVec PEM, 3.2.4.1, p. 3-12, and 3.2.4.2,
 * p. 3-13; see ppc-altivec-fp.hpp). The sources are taken from regs, last
 * first, so that the first NaN is the one left. */
static void emit_vfp_nan_fixup(int i) {
	const uint32_t vr = jit_nan_fixups[i].vres;
	emit32(0x4F0367FD);	/* MOVI v29.4s, #0x7F, LSL #24 */
	emit32(0x4F06541D);	/* ORR v29.4s, #0xC0, LSL #16: the default NaN */
	emit32(0x4F02441C);	/* MOVI v28.4s, #0x40, LSL #16: the quiet bit */
	for (int k = jit_nan_fixups[i].vsrc - 1; k >= 0; k--) {
		emit_load_vr(30, jit_nan_fixups[i].reg[k]);
		emit32(0x4E3EE7DF);	/* FCMEQ v31.4s, v30.4s, v30.4s: not a NaN */
		emit32(0x4EBC1FDE);	/* ORR v30.16b, v30.16b, v28.16b */
		emit32(0x6EFF1FDD);	/* BIF v29.16b, v30.16b, v31.16b: the NaN lanes of v30 */
	}
	emit32(0x4E20E400 | (vr << 16) | (vr << 5) | 31);	/* FCMEQ v31.4s, vr.4s, vr.4s */
	emit32(0x6EE01C00 | (31 << 16) | (29 << 5) | vr);	/* BIF vr.16b, v29.16b, v31.16b */
	emit32(0x14000000 | ((uint32_t)(jit_nan_fixups[i].back - jit_code_ptr) & 0x3FFFFFF));	/* B back */
}

/* AltiVec arithmetic rounds to nearest, whatever FPSCR[RN] says (AltiVec
 * PEM, 3.2.3, p. 3-12), and so do vcfsx and vcfux (pp. 6-49, 6-50). NEON
 * rounds by FPCR, which follows RN for the scalar instructions. So the
 * first compiled instruction of a block that rounds tests RN: LDR, TST
 * and B.EQ, taken in round to nearest. In another mode the block returns
 * to the dispatcher at that instruction, and the interpreter, whose model
 * rounds to nearest in any mode, runs the block from there
 * (jit_rn_interp_pc).
 *
 * Within the block RN can change only by mtfsf, which is compiled: the
 * next instruction that rounds tests again (jit_rn_tested). mtfsfi,
 * mtfsb0, mtfsb1 and mcrfs are not compiled, so they end the block, and
 * mcrfs leaves RN alone. A block is entered only at its start, and
 * conditional branches leave it, so no path reaches an instruction past
 * the test without going through it. */
bool jit_rn_tested;				/* the block being compiled has tested RN */
uint32_t jit_rn_interp_pc = 1;	/* the PC the last such return left at; 1 is no PC */

#endif /* __aarch64__ */
