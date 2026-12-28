/*
 *  a64-jit-fp.cpp — the AArch64 JIT: floating point
 *
 *  Part of SheepRazor's AArch64 JIT, which began as ppc-jit.cpp, written by
 *  Rui Carmo (https://github.com/rcarmo/macemu-jit, at ba4a541f), GNU GPL,
 *  version 2 or later. Changes for SheepRazor Copyright (C) 2026 Isaac
 *  Braud; a64-jit.cpp lists them.
 */

#ifdef __aarch64__

#include "a64-jit-internal.h"

/* ---- Native FP arithmetic, exact against the interpreter ----
 * Built without PPC_ENABLE_FPU_EXCEPTIONS, the interpreter keeps the FPSCR
 * status bits in the host's flags and in a record of the last operation
 * that rounds, and brings the FPSCR up to date from both before anything
 * reads it (ppc-cpu.hpp, fpscr_sync). Its usual case for an arithmetic
 * instruction (ppc-execute.cpp, execute_fp_arith) has no operand that is a
 * NaN or an infinity, and a normal result that one rounding gives: it
 * writes frD, FPRF from the result's sign alone and the record, and leaves
 * the host's flags raised. The compiled code does the same, with the host
 * operations that the interpreter's code compiles to, so that results and
 * flags come out bit for bit the same; the host FPCR already carries the
 * guest's rounding mode. It tests the result only (and, for the
 * arithmetic, FPSCR[OE] and FPSCR[UE] first): whenever an operand is a
 * NaN or an infinity, or fdiv's divisor a zero, the result is out of the
 * usual range too. A zero result, +0 or -0, exact or not, is the
 * interpreter's too when the host operation gave it: its stub writes FPRF
 * for a zero of that sign and goes on at the record (jit_fp_stub_zero).
 * Every other case, and mffs and mtfsf, which read or write the FPSCR
 * whole, call the interpreter's own instruction
 * (sheepshaver_jit_fp_interp), the other cases from a stub after the
 * block's last exit (see jit_fp_stubs). Nothing reads the host's invalid
 * flag (FPSR.IOC): the invalid-operation bits come from the operands. */

/* ARM64 FP register helpers */
/* LDR Dt, [Xn, #imm] (64-bit FP load, unsigned offset scaled by 8) */
static void emit_load_fpr(int fd, int fpr_num) {
	/* LDR Dt, [RSTATE, #offset] */
	uint32_t off = PPCR_FPR(fpr_num);
	emit32(0xFD400000 | ((off / 8) << 10) | (RSTATE << 5) | fd);
}

/* ---- The last arithmetic result, kept in D0 ----
 * After an arithmetic instruction (emit_fp_arith) D0 holds the value it
 * stored to frD, on every path to the code after it: the usual case and a
 * zero compute it there, and a stub that calls the interpreter loads it
 * back from frD before it returns (fp_reload). An arithmetic instruction
 * straight after it takes an operand that is that frD from D0 instead of
 * from memory. Anything else in between forgets it (jit_fp_forward_op), as
 * does a block's start, so that nothing else has to keep D0.
 * SS_JIT_FP_FORWARD=0 loads every operand, as before. */
static int jit_fp_d0 = -1;	/* the FPR whose value D0 holds; -1 none */

static bool jit_fp_forward_enabled(void) {
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("SS_JIT_FP_FORWARD");
		on = !(e && e[0] == '0');
		if (!on) fprintf(stderr, "PPC-JIT-A64: SS_JIT_FP_FORWARD off\n");
	}
	return on != 0;
}

void jit_fp_forward_forget(void) {
	jit_fp_d0 = -1;
}

/* Before op's code: what D0 holds stays known only for an arithmetic
 * instruction, as jit_op_fp_double and jit_op_fp_single take it to
 * emit_fp_arith */
void jit_fp_forward_op(uint32_t op) {
	const uint32_t opc = op >> 26;
	if ((opc == 59 || opc == 63) && !(op & 1))
		switch ((op >> 1) & 0x1F) {
		case 18: case 20: case 21: case 25: case 28: case 29: case 30: case 31:
			return;
		}
	jit_fp_d0 = -1;
}

/* Operand fpr_num into Dfd: from D0 when D0 holds it */
static void emit_load_fpr_fwd(int fd, int fpr_num, int in_d0) {
	if (fpr_num == in_d0)
		emit32(0x1E604000 | (0 << 5) | fd);	/* FMOV Dfd,D0 */
	else
		emit_load_fpr(fd, fpr_num);
}

/* Emit LSR Xd,Xn,#imm (64-bit logical shift right, 1 <= imm <= 63) */
static void emit_lsr64_imm(int rd, int rn, int imm) {
	if (imm <= 0 || imm >= 64) return;
	emit32(0xD3400000 | (imm << 16) | (63 << 10) | (rn << 5) | rd);
}

/* The record's kinds (ppc-fpscr.hpp) */
enum {
	JIT_FP_ADD = 2, JIT_FP_SUB = 3, JIT_FP_MUL = 4, JIT_FP_DIV = 5,
	JIT_FP_MADD = 6, JIT_FP_MSUB = 7, JIT_FP_FRSP = 8, JIT_FP_FCTIWZ = 9,
	JIT_FP_SINGLE = 0x10
};

/* Where the record is, from RSTATE: fetched when the first FP operation is
 * compiled, since the CPU is made after the JIT. -2: not yet; -1: out of
 * reach, and the operations are left to the interpreter. */
static ptrdiff_t jit_fp_last_off = -2;

static bool jit_fp_record_ready(void) {
	if (jit_fp_last_off == -2) {
		const ptrdiff_t off = sheepshaver_jit_fp_last_offset();
		if (off < 0)
			return false;
		jit_fp_last_off = (off < (1 << 24) && (off & 7) == 0) ? off : -1;
		if (jit_stats_enabled())
			fprintf(stderr, "PPC-JIT-A64: the FP record is at the registers + %ld%s\n",
			        (long)off, jit_fp_last_off < 0 ? ", out of reach: FP arithmetic left to the interpreter" : "");
	}
	return jit_fp_last_off >= 0;
}

static uint32_t *jit_rec_end;

/* The record of an operation: kind, and its operands a, b and c from D1,
 * D2 and D3, as many as it has. Clobbers x3 and x4. */
static void emit_fp_record(uint32_t kind, int operands) {
	if (jit_rec_start) {
		*jit_rec_start = 0x14000000 | ((uint32_t)(jit_rec_end - jit_rec_start) & 0x3FFFFFF); /* B end */
		jit_stats.fp_records_dead++;
	}
	jit_rec_start = jit_code_ptr;
	const uint32_t lo = (uint32_t)jit_fp_last_off & 0xFFF, hi = ((uint32_t)jit_fp_last_off >> 12) & 0xFFF;
	a64_movz(RTMP3, kind, 0);
	emit32(0x91000000 | (lo << 10) | (RSTATE << 5) | RTMP4);				/* ADD X4,X20,#lo */
	if (hi)
		emit32(0x91400000 | (hi << 10) | (RTMP4 << 5) | RTMP4);			/* ADD X4,X4,#hi,LSL #12 */
	emit32(0xB9000000 | (RTMP4 << 5) | RTMP3);								/* STR W3,[X4] (kind) */
	if (operands == 1)
		emit32(0xFD000000 | (1 << 10) | (RTMP4 << 5) | 1);				/* STR D1,[X4,#8] */
	else
		emit32(0x6D000000 | (1 << 15) | (2 << 10) | (RTMP4 << 5) | 1);	/* STP D1,D2,[X4,#8] */
	if (operands == 3)
		emit32(0xFD000000 | (3 << 10) | (RTMP4 << 5) | 3);				/* STR D3,[X4,#24] */
	jit_rec_end = jit_code_ptr;
	jit_stats.fp_records++;
}

/* FPRF for a normal result whose sign is bit 63 of X1: FL (0x08) when
 * negative, else FG (0x04); negate: the sign is the other one. Clobbers
 * x2-x4. loaded: the FPSCR is in W4 already (emit_fp_enabled_test). */
static void emit_fprf_normal(bool negate, bool loaded = false) {
	const int fpscr = loaded ? RTMP4 : RTMP2, bits = loaded ? RTMP2 : RTMP4;
	emit_lsr64_imm(RTMP3, RTMP1, 63);
	a64_movz(bits, negate ? 0x08 : 0x04, 0);
	emit32((negate ? 0x1AC02400 : 0x1AC02000) | (RTMP3 << 16) | (bits << 5) | bits);	/* LSRV/LSLV Wbits,Wbits,W3 */
	if (!loaded)
		a64_ldr_w_imm(fpscr, RSTATE, PPCR_FPSCR);
	emit32(0x33000000 | (20 << 16) | (4 << 10) | (bits << 5) | fpscr);	/* BFI Wfpscr,Wbits,#12,#5 */
	a64_str_w_imm(fpscr, RSTATE, PPCR_FPSCR);
}

/* An enabled overflow or underflow (FPSCR[OE] 0x40, FPSCR[UE] 0x20)
 * delivers an adjusted result, which the interpreter works out; the flags
 * of a computation here would stand in the FPSCR for the adjusted one's
 * (ppc-execute.cpp, fp_deliver_adjusted). With either set, the instruction
 * goes to its stub before anything is computed. The FPSCR stays in W4 for
 * emit_fprf_normal. Gives the branch, for jit_fp_stub_also. */
static uint32_t *emit_fp_enabled_test(void) {
	a64_ldr_w_imm(RTMP4, RSTATE, PPCR_FPSCR);
	emit32(0x721B049F);												/* TST W4,#0x60 */
	uint32_t *b = jit_code_ptr; emit32(0);							/* B.NE stub */
	return b;
}

/* fadd, fsub, fmul, fdiv, fmadd, fmsub, fnmadd and fnmsub, and their
 * single-precision forms (opcode 59), without Rc. The usual case, as the
 * interpreter has it: a double result with a biased exponent from 2 to
 * 0x7fe; for the single forms, from 898 to 1149 (2^-125 up to 2^127) and
 * not halfway between two singles (its low 29 bits not 0x10000000), so
 * that rounding it to single gives the result of one rounding, normal and
 * tiny in no way. A double result that is a zero leaves for the stub and
 * comes back at the record, with FPRF from its sign (negated for fnmadd
 * and fnmsub). With FPSCR[OE] or FPSCR[UE] set, the stub's call, first
 * (emit_fp_enabled_test). The record's operands are in decode order: frA,
 * then frB (frC for fmul); for the multiply-adds frA, frC, frB. */
static bool emit_fp_arith(uint32_t op, bool single) {
	const uint32_t frd = (op >> 21) & 0x1F, fra = (op >> 16) & 0x1F;
	const uint32_t frb = (op >> 11) & 0x1F, frc = (op >> 6) & 0x1F;
	const uint32_t xo5 = (op >> 1) & 0x1F;
	const int in_d0 = jit_fp_d0;
	jit_fp_d0 = -1;
	if (jit_fp_stubs_full() || !jit_fp_record_ready())
		return false;
	uint32_t kind;
	int operands = 2;
	bool negate = false;	/* fnmadd, fnmsub: after rounding to single */
	switch (xo5) {
	case 21: case 20: case 18: case 25: case 29: case 28: case 31: case 30:
		break;
	default:
		return false;
	}
	uint32_t *const enabled = emit_fp_enabled_test();
	switch (xo5) {
	case 21: case 20: case 18: /* fadd, fsub, fdiv: D0 = A op B */
		emit_load_fpr_fwd(1, fra, in_d0);
		emit_load_fpr_fwd(2, frb, in_d0);
		emit32((xo5 == 21 ? 0x1E602800 : xo5 == 20 ? 0x1E603800 : 0x1E601800) | (2 << 16) | (1 << 5) | 0);
		kind = xo5 == 21 ? JIT_FP_ADD : xo5 == 20 ? JIT_FP_SUB : JIT_FP_DIV;
		break;
	case 25: /* fmul: D0 = A * C */
		emit_load_fpr_fwd(1, fra, in_d0);
		emit_load_fpr_fwd(2, frc, in_d0);
		emit32(0x1E600800 | (2 << 16) | (1 << 5) | 0);
		kind = JIT_FP_MUL;
		break;
	case 29: case 28: case 31: case 30:
		emit_load_fpr_fwd(1, fra, in_d0);
		emit_load_fpr_fwd(2, frc, in_d0);
		emit_load_fpr_fwd(3, frb, in_d0);
		if (xo5 == 29 || xo5 == 31)
			emit32(0x1F400000 | (2 << 16) | (3 << 10) | (1 << 5) | 0);	/* FMADD D0,D1,D2,D3: A*C+B */
		else
			emit32(0x1F608000 | (2 << 16) | (3 << 10) | (1 << 5) | 0);	/* FNMSUB D0,D1,D2,D3: A*C-B */
		kind = (xo5 == 29 || xo5 == 31) ? JIT_FP_MADD : JIT_FP_MSUB;
		operands = 3;
		negate = xo5 == 31 || xo5 == 30;
		break;
	default:
		return false;
	}
	if (single)
		kind |= JIT_FP_SINGLE;
	emit32(0x9E660000 | (0 << 5) | RTMP1);								/* FMOV X1,D0 */
	emit32(0xD3400000 | (52 << 16) | (62 << 10) | (RTMP1 << 5) | RTMP2);	/* UBFX X2,X1,#52,#11 */
	uint32_t *b0, *b1 = NULL;
	if (single) {
		emit32(0x51000000 | (898 << 10) | (RTMP2 << 5) | RTMP2);			/* SUB W2,W2,#898 */
		emit_cmp_w_imm(RTMP2, 1149 - 898);
		b0 = jit_code_ptr; emit32(0);										/* B.HI stub */
		emit32(0xEB0003FF | (RTMP1 << 16) | (35 << 10));					/* NEGS XZR,X1,LSL #35: V when the low 29 bits are 0x10000000 */
		b1 = jit_code_ptr; emit32(0);										/* B.VS stub */
	} else {
		emit32(0x51000000 | (2 << 10) | (RTMP2 << 5) | RTMP2);			/* SUB W2,W2,#2 */
		emit_cmp_w_imm(RTMP2, 0x7FE - 2);
		b0 = jit_code_ptr; emit32(0);										/* B.HI stub */
	}
	const int n = jit_add_fp_stub(b0, 8, b1, 6, op);
	jit_fp_stub_also(n, enabled, 1);										/* B.NE */
	emit_fprf_normal(negate, true);
	jit_fp_stub_zero(n, jit_code_ptr, negate);								/* a zero goes on here */
	emit_fp_record(kind, operands);
	if (single)
		emit32(0x1E624000 | (0 << 5) | 0);							/* FCVT S0,D0 */
	if (negate)
		emit32(0x1E214000 | (single ? 0 : 1 << 22) | (0 << 5) | 0);	/* FNEG S0/D0 */
	if (single)
		emit32(0x1E22C000 | (0 << 5) | 0);							/* FCVT D0,S0 */
	emit_store_fpr(0, frd);
	jit_fp_stubs[n].back = jit_code_ptr;
	if (jit_fp_forward_enabled()) {
		jit_fp_stubs[n].fp_reload = (int8_t)frd;
		jit_fp_d0 = (int)frd;
	}
	return true;
}

/* frsp: in line for frB from 2^-126 up to 2^127 (biased exponent 897 to
 * 1149), whose single is normal and no overflow, and for a zero, through
 * its stub; the interpreter's otherwise (denormals, overflow, NaNs,
 * infinities). */
static bool emit_frsp(uint32_t op) {
	if (jit_fp_stubs_full() || !jit_fp_record_ready())
		return false;
	emit_load_fpr(1, (op >> 11) & 0x1F);
	emit32(0x9E660000 | (1 << 5) | RTMP1);								/* FMOV X1,D1 */
	emit32(0xD3400000 | (52 << 16) | (62 << 10) | (RTMP1 << 5) | RTMP2);	/* UBFX X2,X1,#52,#11 */
	emit32(0x51000000 | (897 << 10) | (RTMP2 << 5) | RTMP2);				/* SUB W2,W2,#897 */
	emit_cmp_w_imm(RTMP2, 1149 - 897);
	uint32_t *b0 = jit_code_ptr; emit32(0);									/* B.HI stub */
	const int n = jit_add_fp_stub(b0, 8, NULL, 0, op);
	emit_fprf_normal(false);
	jit_fp_stub_zero(n, jit_code_ptr, false);								/* a zero goes on here */
	emit_fp_record(JIT_FP_FRSP, 1);
	emit32(0x1E624000 | (1 << 5) | 0);									/* FCVT S0,D1 */
	emit32(0x1E22C000 | (0 << 5) | 0);									/* FCVT D0,S0 */
	emit_store_fpr(0, (op >> 21) & 0x1F);
	jit_fp_stubs[n].back = jit_code_ptr;
	return true;
}

/* fctiwz: in line for |frB| up to 2^31-1, the truncated word,
 * sign-extended; inexact, the host's flag stands for XX and the record
 * gives FI. FPRF does not change. The interpreter's otherwise (out of
 * range, NaNs). */
static bool emit_fctiwz(uint32_t op) {
	if (jit_fp_stubs_full() || !jit_fp_record_ready())
		return false;
	emit_load_fpr(1, (op >> 11) & 0x1F);
	emit32(0x1E60C000 | (1 << 5) | 0);									/* FABS D0,D1 */
	emit_load_imm64(RTMP2, 0x41DFFFFFFFC00000ULL);						/* 2^31-1 */
	emit32(0x9E670000 | (RTMP2 << 5) | 2);								/* FMOV D2,X2 */
	emit32(0x1E602000 | (2 << 16) | (0 << 5));								/* FCMP D0,D2 */
	uint32_t *b0 = jit_code_ptr; emit32(0);									/* B.HI stub (greater or unordered) */
	const int n = jit_add_fp_stub(b0, 8, NULL, 0, op);
	emit32(0x1E780000 | (1 << 5) | RTMP1);								/* FCVTZS W1,D1 */
	emit32(0x93407C00 | (RTMP1 << 5) | RTMP1);							/* SXTW X1,W1 */
	emit_fp_record(JIT_FP_FCTIWZ, 1);
	emit32(0x9E670000 | (RTMP1 << 5) | 0);								/* FMOV D0,X1 */
	emit_store_fpr(0, (op >> 21) & 0x1F);
	jit_fp_stubs[n].back = jit_code_ptr;
	return true;
}

/* fcmpu and fcmpo: c = 8 less, 4 greater, 2 equal, into FPSCR[FPCC] and CR
 * field crfD; unordered, the interpreter's, for VXSNAN and VXVC. CR0 must
 * have been materialised. */
static bool emit_fcmpu(uint32_t op) {
	if (jit_fp_stubs_full())
		return false;
	const uint32_t crfd = (op >> 23) & 7;
	emit_load_fpr(0, (op >> 16) & 0x1F);
	emit_load_fpr(1, (op >> 11) & 0x1F);
	emit32(0x1E602000 | (1 << 16) | (0 << 5));						/* FCMP D0,D1 */
	uint32_t *b0 = jit_code_ptr; emit32(0);							/* B.VS stub */
	const int n = jit_add_fp_stub(b0, 6, NULL, 0, op);
	a64_movz(RTMP4, 2, 0);
	a64_movz(RTMP3, 4, 0);
	a64_csel_w(RTMP4, RTMP3, RTMP4, 0xC);	/* CSEL W4,W3,W4,GT */
	a64_movz(RTMP3, 8, 0);
	a64_csel_w(RTMP4, RTMP3, RTMP4, 0x4);	/* CSEL W4,W3,W4,MI */
	a64_ldr_w_imm(RTMP2, RSTATE, PPCR_FPSCR);
	emit32(0x33000000 | (20 << 16) | (3 << 10) | (RTMP4 << 5) | RTMP2);		/* BFI W2,W4,#12,#4 */
	a64_str_w_imm(RTMP2, RSTATE, PPCR_FPSCR);
	const uint32_t lsb = (7 - crfd) * 4;
	a64_ldr_w_imm(RTMP2, RSTATE, PPCR_CR);
	emit32(0x33000000 | (((32 - lsb) & 31) << 16) | (3 << 10) | (RTMP4 << 5) | RTMP2);	/* BFI W2,W4,#lsb,#4 */
	a64_str_w_imm(RTMP2, RSTATE, PPCR_CR);
	jit_fp_stubs[n].back = jit_code_ptr;
	return true;
}

/* ---- Floating point ---- */

/* 63: double-precision FP ops */
/* fsel frD,frA,frC,frB: frA >= 0 ? frC : frB; FPSCR unchanged */
static bool emit_fsel(uint32_t op) {
	emit_load_fpr(0, PPC_RA(op));
	emit_load_fpr(1, (op >> 6) & 0x1F);
	emit_load_fpr(2, (op >> 11) & 0x1F);
	emit32(0x1E602008 | (0 << 5));	/* FCMP D0,#0.0 */
	emit32(0x1E600C00 | (2 << 16) | (0xA << 12) | (1 << 5) | 0);	/* FCSEL D0,D1,D2,GE (false if unordered) */
	emit_store_fpr(0, PPC_RD(op));
	return true;
}

static bool emit_fp_double_x_form(uint32_t op);

bool jit_op_fp_double(uint32_t op, uint32_t pc) {
	if (op & 1)
		return false; /* Rc/dot forms must update CR1 exactly */
	/* A-form, decoded on the 5-bit XO whatever frC holds */
	switch ((op >> 1) & 0x1F) {
	case 18: case 20: case 21: case 25: case 28: case 29: case 30: case 31:
		return emit_fp_arith(op, false);
	case 22: /* fsqrt, frsqrte: kept with the interpreter (rare; not checked yet) */
	case 26:
		return false;
	case 23:
		return emit_fsel(op);
	}
	return emit_fp_double_x_form(op);
}

/* X-form FP ops (10-bit XO) */
static bool emit_fp_double_x_form(uint32_t op) {
	uint32_t xo10 = (op >> 1) & 0x3FF;
	uint32_t frd = PPC_RD(op);
	uint32_t frb = (op >> 11) & 0x1F;

	switch (xo10) {
	case 72: /* fmr frD,frB — FP move register */
		emit_load_fpr(0, frb);
		emit_store_fpr(0, frd);
		return true;

	case 40: /* fneg frD,frB — FP negate */
		emit_load_fpr(0, frb);
		emit32(0x1E614000 | (0 << 5) | 0); /* FNEG Dd, Dn */
		emit_store_fpr(0, frd);
		return true;

	case 264: /* fabs frD,frB — FP absolute value */
		emit_load_fpr(0, frb);
		emit32(0x1E60C000 | (0 << 5) | 0); /* FABS Dd, Dn */
		emit_store_fpr(0, frd);
		return true;

	case 136: /* fnabs frD,frB — FP negative absolute */
		emit_load_fpr(0, frb);
		emit32(0x1E60C000 | (0 << 5) | 0); /* FABS */
		emit32(0x1E614000 | (0 << 5) | 0); /* FNEG */
		emit_store_fpr(0, frd);
		return true;

	case 0:  /* fcmpu crD,frA,frB */
	case 32: /* fcmpo crD,frA,frB: the same without FPU exceptions */
		lazy_flush_cr0(); /* it may write CR0 */
		return emit_fcmpu(op);

	case 12: /* frsp frD,frB */
		return emit_frsp(op);

	case 14: /* fctiw frD,frB — EXCLUDED: FPSCR.RN rounding/exception semantics not exact */
		/* The old native handler used FCVTZS (round toward zero), which is fctiwz
		 * semantics. fctiw must obey FPSCR.RN (default nearest), update FPSCR exception
		 * bits, and optionally CR1 for Rc. Delegate until exact semantics are native. */
		return false;

	case 15: /* fctiwz frD,frB */
		return emit_fctiwz(op);

	case 711: /* mtfsf FM,frB: the interpreter's, which writes the FPSCR whole, RN into the host, and CR1 for Rc */
	case 583: /* mffs frD: the interpreter's, which brings the FPSCR up to date first */
		emit_fp_interp_call(op);
		jit_rn_tested = false;	/* RN may have changed: the next instruction that rounds tests it again */
		return true;

	case 70:  /* mtfsb0 — EXCLUDED: record_fpscr/CR1 semantics not exact */
	case 38:  /* mtfsb1 — EXCLUDED: record_fpscr/CR1 semantics not exact */
	case 134: /* mtfsfi — EXCLUDED: FPSCR field/summary/CR1/RN semantics not exact */
	case 64:  /* mcrfs — EXCLUDED: copied FPSCR exception bits must be cleared */
		return false;

	/* 64-bit FP conversions (G5/PPC970) — EXCLUDED for SheepShaver's
	 * current 32-bit PPC CPU profile. These opcodes are not decoded by
	 * the interpreter table; executing them natively would wrongly run
	 * out-of-ISA instructions instead of taking the illegal-op path. */
	case 814: /* fctid frD,frB */
	case 815: /* fctidz frD,frB */
	case 846: /* fcfid frD,frB */
		return false;

	default:
		return false;
	}
}

/* 59: single-precision FP ops */
bool jit_op_fp_single(uint32_t op, uint32_t pc) {
	if (op & 1)
		return false; /* Rc/dot forms must update CR1 exactly */
	uint32_t xo5 = (op >> 1) & 0x1F;
	switch (xo5) {
	case 18: case 20: case 21: case 25: case 28: case 29: case 30: case 31:
		return emit_fp_arith(op, true);
	case 22: /* fsqrts: kept with the interpreter, as fsqrt */
	case 24: /* fres */
	default:
		return false;
	}
}

#endif /* __aarch64__ */
