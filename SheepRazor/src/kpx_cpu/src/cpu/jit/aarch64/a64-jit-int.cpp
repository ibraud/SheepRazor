/*
 *  a64-jit-int.cpp — the AArch64 JIT: integer arithmetic, logic, compares, rotates, shifts and the condition register
 *
 *  Part of SheepRazor's AArch64 JIT, which began as ppc-jit.cpp, written by
 *  Rui Carmo (https://github.com/rcarmo/macemu-jit, at ba4a541f), GNU GPL,
 *  version 2 or later. Changes for SheepRazor Copyright (C) 2026 Isaac
 *  Braud; a64-jit.cpp lists them.
 */

#ifdef __aarch64__

#include "a64-jit-internal.h"

/* Direct-host GPR accessors that avoid the RTMP<->host round-trip moves emitted by
 * emit_load_gpr/emit_store_gpr when register allocation is enabled. A handler reads
 * its sources with gpr_in() and writes its result into the register returned by
 * gpr_out(), then calls gpr_out_commit(). With RA on this operates directly on the
 * x21-x28 cache (no moves); with RA off it falls back to the scratch register + an
 * explicit struct LDR/STR, exactly matching emit_load_gpr/emit_store_gpr.
 * Smaller emitted blocks => the 8MB code cache holds more before filling (fewer
 * cache-full flushes / recompiles) plus lower icache/issue pressure. */
static int gpr_in(int n, int scratch) {
	if (ra_enabled) return ra_load(n);
	a64_ldr_w_imm(scratch, RSTATE, PPCR_GPR(n));
	return scratch;
}
static int gpr_out(int n, int scratch) {
	return ra_enabled ? ra_store(n) : scratch;
}
static void gpr_out_commit(int n, int reg) {
	if (!ra_enabled) a64_str_w_imm(reg, RSTATE, PPCR_GPR(n));
}

/* Read XER.CA byte into ARM64 register rd (0 or 1) */
static void emit_read_xer_ca(int rd) {
	emit32(0x39400000 | (PPCR_XER_CA << 10) | (RSTATE << 5) | rd); /* LDRB Wt, [Xn, #off] */
}

/* Write ARM64 carry flag (from last ADDS/SUBS) into XER.CA byte */
static void emit_write_xer_ca_from_carry(void) {
	/* CSET Wd, CS (carry set) — Wd = 1 if C=1, else 0 */
	emit32(0x1A9F37E0 | RTMP2); /* CSET W(RTMP2), CS = CSINC WZR, WZR, CC */
	emit32(0x39000000 | (PPCR_XER_CA << 10) | (RSTATE << 5) | RTMP2); /* STRB */
}

/* Write ARM64 signed overflow flag (from last ADDS/SUBS/ADCS/SBCS) into
 * XER.OV and accumulate it into XER.SO. */
static void emit_write_xer_ov_so_from_overflow(void) {
	emit32(0x1A9F77E0 | RTMP2); /* CSET W(RTMP2), VS */
	emit32(0x39000000 | (PPCR_XER_OV << 10) | (RSTATE << 5) | RTMP2); /* STRB OV */
	emit32(0x39400000 | (PPCR_XER_SO << 10) | (RSTATE << 5) | RTMP1); /* LDRB SO */
	emit32(0x2A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* ORR SO,SO,OV */
	emit32(0x39000000 | (PPCR_XER_SO << 10) | (RSTATE << 5) | RTMP1); /* STRB SO */
}

static void emit_write_xer_ov_so_from_reg(int reg) {
	emit32(0x39000000 | (PPCR_XER_OV << 10) | (RSTATE << 5) | reg); /* STRB OV */
	emit32(0x39400000 | (PPCR_XER_SO << 10) | (RSTATE << 5) | RTMP1); /* LDRB SO */
	emit32(0x2A000000 | (reg << 16) | (RTMP1 << 5) | RTMP1); /* ORR SO,SO,OV */
	emit32(0x39000000 | (PPCR_XER_SO << 10) | (RSTATE << 5) | RTMP1); /* STRB SO */
}

/* Set XER.CA byte to a specific value (0 or 1) */
static void emit_set_xer_ca(int val) {
	if (val) {
		emit_load_imm32(RTMP0, 1);
	} else {
		a64_movz(RTMP0, 0, 0);
	}
	emit32(0x39000000 | (PPCR_XER_CA << 10) | (RSTATE << 5) | RTMP0); /* STRB */
}

/* Mark CR0 as pending — keep a stable copy in x19 so later scratch use cannot clobber it. */
static void lazy_update_cr0(int result_reg) {
	a64_mov_reg(RCR0, result_reg);
	lazy_cr0_reg = RCR0;
	lazy_cr0_valid = true;
}

/* ---- Integer arithmetic, logic, compares, rotates and shifts, and the condition register ---- */

/* 14 addi / li */
bool jit_op_addi(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	if (ra == 0) {
		int d = gpr_out(rd, RTMP0);
		emit_load_imm32(d, (int32_t)simm);          /* li: immediate straight into dest */
		gpr_out_commit(rd, d);
	} else {
		int s = gpr_in(ra, RTMP0);
		emit_load_imm32(RTMP1, (int32_t)simm);
		int d = gpr_out(rd, RTMP0);
		emit32(0x0B000000 | (RTMP1 << 16) | (s << 5) | d); /* ADD Wd,Wn,Wm */
		gpr_out_commit(rd, d);
	}
	return true;
}

/* 15 addis / lis */
bool jit_op_addis(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	int32_t shifted_simm = (int32_t)((uint32_t)(uint16_t)simm << 16);
	if (ra == 0) {
		int d = gpr_out(rd, RTMP0);
		emit_load_imm32(d, shifted_simm);
		gpr_out_commit(rd, d);
	} else {
		int s = gpr_in(ra, RTMP0);
		emit_load_imm32(RTMP1, shifted_simm);
		int d = gpr_out(rd, RTMP0);
		emit32(0x0B000000 | (RTMP1 << 16) | (s << 5) | d);
		gpr_out_commit(rd, d);
	}
	return true;
}

/* 23 rlwnm rA,rS,rB,MB,ME (rotate left word then AND mask) */
bool jit_op_rlwnm(uint32_t op, uint32_t pc) {
	uint32_t ra, rb;
	uint32_t rs = PPC_RS(op);
	ra = PPC_RA(op);
	rb = (op >> 11) & 0x1F;
	uint32_t mb = (op >> 6) & 0x1F;
	uint32_t me = (op >> 1) & 0x1F;
	int s = gpr_in(rs, RTMP0);
	int shc = gpr_in(rb, RTMP1);
	int d = gpr_out(ra, RTMP0);
	/* Rotate left by rB: NEG the count into SCRATCH (never the cached rB), then ROR */
	emit32(0x4B0003E0 | (shc << 16) | RTMP1); /* NEG RTMP1, shc (32-count) */
	emit32(0x1AC02C00 | (RTMP1 << 16) | (s << 5) | d); /* ROR d, s, RTMP1 */
	uint32_t mask = 0;
	if (mb <= me) { for (uint32_t i = mb; i <= me; i++) mask |= (0x80000000U >> i); }
	else { for (uint32_t i = 0; i <= me; i++) mask |= (0x80000000U >> i);
	       for (uint32_t i = mb; i <= 31; i++) mask |= (0x80000000U >> i); }
	if (mask != 0xFFFFFFFF) {
		emit_load_imm32(RTMP1, (int32_t)mask);
		emit32(0x0A000000 | (RTMP1 << 16) | (d << 5) | d); /* AND d, d, mask */
	}
	gpr_out_commit(ra, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 24 ori (and NOP = ori 0,0,0) */
bool jit_op_ori(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	uint16_t uimm;
	ra = PPC_RA(op); rd = PPC_RS(op); uimm = PPC_UIMM(op);
	if (rd == 0 && ra == 0 && uimm == 0) return true; /* NOP */
	int s = gpr_in(rd, RTMP0);
	int d = gpr_out(ra, RTMP0);
	if (uimm) {
		emit_load_imm32(RTMP1, (int32_t)(uint32_t)uimm);
		emit32(0x2A000000 | (RTMP1 << 16) | (s << 5) | d); /* ORR */
	} else if (d != s) {
		emit32(0x2A0003E0 | (s << 16) | d); /* MOV d, s */
	}
	gpr_out_commit(ra, d);
	return true;
}

/* 25 oris */
bool jit_op_oris(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	uint16_t uimm;
	ra = PPC_RA(op); rd = PPC_RS(op); uimm = PPC_UIMM(op);
	int s = gpr_in(rd, RTMP0);
	int d = gpr_out(ra, RTMP0);
	if (uimm) {
		emit_load_imm32(RTMP1, (int32_t)((uint32_t)uimm << 16));
		emit32(0x2A000000 | (RTMP1 << 16) | (s << 5) | d);
	} else if (d != s) {
		emit32(0x2A0003E0 | (s << 16) | d); /* MOV d, s */
	}
	gpr_out_commit(ra, d);
	return true;
}

/* 26 xori rA,rS,UIMM */
bool jit_op_xori(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	uint16_t uimm;
	ra = PPC_RA(op); rd = PPC_RS(op); uimm = PPC_UIMM(op);
	int s = gpr_in(rd, RTMP0);
	int d = gpr_out(ra, RTMP0);
	if (uimm) {
		emit_load_imm32(RTMP1, (int32_t)(uint32_t)uimm);
		emit32(0x4A000000 | (RTMP1 << 16) | (s << 5) | d); /* EOR */
	} else if (d != s) {
		emit32(0x2A0003E0 | (s << 16) | d); /* MOV d, s */
	}
	gpr_out_commit(ra, d);
	return true;
}

/* 27 xoris rA,rS,UIMM */
bool jit_op_xoris(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	uint16_t uimm;
	ra = PPC_RA(op); rd = PPC_RS(op); uimm = PPC_UIMM(op);
	int s = gpr_in(rd, RTMP0);
	int d = gpr_out(ra, RTMP0);
	if (uimm) {
		emit_load_imm32(RTMP1, (int32_t)((uint32_t)uimm << 16));
		emit32(0x4A000000 | (RTMP1 << 16) | (s << 5) | d);
	} else if (d != s) {
		emit32(0x2A0003E0 | (s << 16) | d); /* MOV d, s */
	}
	gpr_out_commit(ra, d);
	return true;
}

/* 28 andi. */
bool jit_op_andi_rc(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	uint16_t uimm;
	ra = PPC_RA(op); rd = PPC_RS(op); uimm = PPC_UIMM(op);
	int s = gpr_in(rd, RTMP0);
	int d = gpr_out(ra, RTMP0);
	emit_load_imm32(RTMP1, (int32_t)(uint32_t)uimm);
	emit32(0x0A000000 | (RTMP1 << 16) | (s << 5) | d); /* AND */
	gpr_out_commit(ra, d);
	lazy_update_cr0(d); /* andi. always updates CR0 */
	return true;
}

/* 29 andis. — rA = rS & (UIMM << 16), always updates CR0 */
bool jit_op_andis_rc(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	uint16_t uimm;
	ra = PPC_RA(op); rd = PPC_RS(op); uimm = PPC_UIMM(op);
	int s = gpr_in(rd, RTMP0);
	int d = gpr_out(ra, RTMP0);
	emit_load_imm32(RTMP1, (int32_t)((uint32_t)uimm << 16));
	emit32(0x0A000000 | (RTMP1 << 16) | (s << 5) | d); /* AND */
	gpr_out_commit(ra, d);
	lazy_update_cr0(d);
	return true;
}

/* 12 addic rD,rA,SIMM (sets XER[CA]) */
bool jit_op_addic(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	int s = gpr_in(ra, RTMP0);
	int d = gpr_out(rd, RTMP0);
	emit_load_imm32(RTMP1, (int32_t)simm);
	/* ADDS Wd, Wn, Wm (sets NZCV — we use C for carry-out) */
	emit32(0x2B000000 | (RTMP1 << 16) | (s << 5) | d);
	gpr_out_commit(rd, d);
	emit_write_xer_ca_from_carry();
	return true;
}

/* 21 rlwinm rA,rS,SH,MB,ME */
bool jit_op_rlwinm(uint32_t op, uint32_t pc) {
	uint32_t ra;
	uint32_t rs = PPC_RS(op);
	ra = PPC_RA(op);
	uint32_t sh = (op >> 11) & 0x1F;
	uint32_t mb = (op >> 6) & 0x1F;
	uint32_t me = (op >> 1) & 0x1F;
	int s = gpr_in(rs, RTMP0);
	int d = gpr_out(ra, RTMP0);
	int cur = s;
	/* Rotate left by SH: EXTR d,s,s,#(32-SH) (writes d, leaves cached rS intact) */
	if (sh) {
		uint32_t ror_amt = (32 - sh) & 0x1F;
		emit32(0x13800000 | (s << 16) | (ror_amt << 10) | (s << 5) | d);
		cur = d;
	}
	/* Apply mask MB..ME */
	uint32_t mask = 0;
	if (mb <= me) {
		for (uint32_t i = mb; i <= me; i++) mask |= (0x80000000U >> i);
	} else {
		for (uint32_t i = 0; i <= me; i++) mask |= (0x80000000U >> i);
		for (uint32_t i = mb; i <= 31; i++) mask |= (0x80000000U >> i);
	}
	if (mask != 0xFFFFFFFF) {
		emit_load_imm32(RTMP1, (int32_t)mask);
		emit32(0x0A000000 | (RTMP1 << 16) | (cur << 5) | d); /* AND d, cur, mask */
		cur = d;
	}
	if (cur != d) emit32(0x2A0003E0 | (cur << 16) | d); /* MOV d, cur (sh==0 && mask==FFFF copy) */
	gpr_out_commit(ra, d);
	if (op & 1) lazy_update_cr0(d); /* rlwinm. updates CR0 */
	return true;
}

/* 20 rlwimi rA,rS,SH,MB,ME (insert) */
bool jit_op_rlwimi(uint32_t op, uint32_t pc) {
	uint32_t ra;
	uint32_t rs = PPC_RS(op);
	ra = PPC_RA(op);
	uint32_t sh = (op >> 11) & 0x1F;
	uint32_t mb = (op >> 6) & 0x1F;
	uint32_t me = (op >> 1) & 0x1F;
	/* Rotate rS left by SH */
	emit_load_gpr(RTMP0, rs);
	if (sh) {
		uint32_t ror_amt = (32 - sh) & 0x1F;
		emit32(0x13800000 | (RTMP0 << 16) | (ror_amt << 10) | (RTMP0 << 5) | RTMP0);
	}
	/* Compute mask */
	uint32_t mask = 0;
	if (mb <= me) {
		for (uint32_t i = mb; i <= me; i++) mask |= (0x80000000U >> i);
	} else {
		for (uint32_t i = 0; i <= me; i++) mask |= (0x80000000U >> i);
		for (uint32_t i = mb; i <= 31; i++) mask |= (0x80000000U >> i);
	}
	/* rA = (rotated_rS & mask) | (rA & ~mask) */
	emit_load_imm32(RTMP1, (int32_t)mask);
	emit32(0x0A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* rotated & mask */
	emit_load_gpr(RTMP2, ra);
	emit_load_imm32(RTMP1, (int32_t)~mask);
	emit32(0x0A000000 | (RTMP1 << 16) | (RTMP2 << 5) | RTMP2); /* rA & ~mask */
	emit32(0x2A000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); /* OR */
	emit_store_gpr(RTMP0, ra);
	if (op & 1) lazy_update_cr0(RTMP0); /* rlwimi. updates CR0 */
	return true;
}

/* 8 subfic rD,rA,SIMM (rD = SIMM - rA, set CA) */
bool jit_op_subfic(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_imm32(RTMP0, (int32_t)simm);
	int s = gpr_in(ra, RTMP1);
	int d = gpr_out(rd, RTMP0);
	/* ARM64 SUBS: Wd = SIMM - rA, sets C = !borrow = (SIMM >= rA unsigned) = PPC CA */
	emit32(0x6B000000 | (s << 16) | (RTMP0 << 5) | d); /* SUBS Wd, SIMM, rA */
	gpr_out_commit(rd, d);
	emit_write_xer_ca_from_carry();
	return true;
}

/* 10 cmpli (cmplwi) crD,rA,UIMM */
bool jit_op_cmpli(uint32_t op, uint32_t pc) {
	uint32_t ra;
	uint16_t uimm;
	uint32_t crd = (op >> 23) & 0x7;
	ra = PPC_RA(op); uimm = PPC_UIMM(op);
	lazy_flush_cr0();
	int s = gpr_in(ra, RTMP0);
	emit_load_imm32(RTMP1, (int32_t)(uint32_t)uimm);
	/* Unsigned compare: CMP Wn, Wm */
	emit32(0x6B000000 | (RTMP1 << 16) | (s << 5) | 0x1F);
	/* Build CR field from unsigned comparison:
	   LT = unsigned less (ARM64 CC = carry clear)
	   GT = unsigned greater (ARM64 CC = carry set AND not zero)
	   EQ = equal */
	emit32(0xD53B4200 | RTMP2); /* MRS NZCV */
	a64_movz(RTMP0, 0, 0);
	emit_load_imm32(RTMP1, 8); /* LT */
	/* CSEL RTMP0, RTMP1, RTMP0, CC (unsigned less = carry clear) */
	emit32(0x1A800000 | (RTMP0 << 16) | (0x3 << 12) | (RTMP1 << 5) | RTMP0);
	emit_load_imm32(RTMP1, 4); /* GT */
	/* CSEL RTMP0, RTMP1, RTMP0, HI (unsigned greater) */
	emit32(0x1A800000 | (RTMP0 << 16) | (0x8 << 12) | (RTMP1 << 5) | RTMP0);
	emit_load_imm32(RTMP1, 2); /* EQ */
	/* CSEL RTMP0, RTMP1, RTMP0, EQ */
	emit32(0x1A800000 | (RTMP0 << 16) | (0x0 << 12) | (RTMP1 << 5) | RTMP0);
	/* OR in XER[SO] as bit 0 */
	emit_or_xer_so_into_cr_nibble(RTMP0);
	uint32_t shift = (7 - crd) * 4;
	if (shift) { emit_load_imm32(RTMP1, shift); emit32(0x1AC02000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	lazy_flush_cr0();
	a64_ldr_w_imm(RTMP1, RSTATE, PPCR_CR);
	emit_load_imm32(RTMP2, ~(0xF << shift));
	emit32(0x0A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1);
	emit32(0x2A000000 | (RTMP0 << 16) | (RTMP1 << 5) | RTMP1);
	a64_str_w_imm(RTMP1, RSTATE, PPCR_CR);
	return true;
}

/* 11 cmpi (cmpwi) crD,rA,SIMM */
bool jit_op_cmpi(uint32_t op, uint32_t pc) {
	uint32_t ra;
	int16_t simm;
	uint32_t crd = (op >> 23) & 0x7;
	ra = PPC_RA(op); simm = PPC_SIMM(op);
	lazy_flush_cr0();
	int s = gpr_in(ra, RTMP0);
	emit_load_imm32(RTMP1, (int32_t)simm);
	/* Signed compare: CMP Wn, Wm */
	emit32(0x6B000000 | (RTMP1 << 16) | (s << 5) | 0x1F); /* SUBS WZR,Wn,Wm */
	/* Build CR field using CSEL: LT/GT/EQ (signed conditions) */
	a64_movz(RTMP0, 0, 0);
	emit_load_imm32(RTMP1, 8); /* LT */
	/* CSEL RTMP0, RTMP1, RTMP0, LT (signed less than: N!=V) */
	emit32(0x1A800000 | (RTMP0 << 16) | (0xB << 12) | (RTMP1 << 5) | RTMP0);
	emit_load_imm32(RTMP1, 4); /* GT */
	/* CSEL RTMP0, RTMP1, RTMP0, GT (signed greater than: Z==0 && N==V) */
	emit32(0x1A800000 | (RTMP0 << 16) | (0xC << 12) | (RTMP1 << 5) | RTMP0);
	emit_load_imm32(RTMP1, 2); /* EQ */
	/* CSEL RTMP0, RTMP1, RTMP0, EQ */
	emit32(0x1A800000 | (RTMP0 << 16) | (0x0 << 12) | (RTMP1 << 5) | RTMP0);
	/* OR in XER[SO] as bit 0 */
	emit_or_xer_so_into_cr_nibble(RTMP0);
	uint32_t shift = (7 - crd) * 4;
	if (shift) { emit_load_imm32(RTMP1, shift); emit32(0x1AC02000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	/* Load current CR, clear target field, OR in new value */
	lazy_flush_cr0();
	a64_ldr_w_imm(RTMP1, RSTATE, PPCR_CR);
	emit_load_imm32(RTMP2, ~(0xF << shift));
	emit32(0x0A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* AND (clear) */
	emit32(0x2A000000 | (RTMP0 << 16) | (RTMP1 << 5) | RTMP1); /* ORR (merge) */
	a64_str_w_imm(RTMP1, RSTATE, PPCR_CR);
	return true;
}

/* 7 mulli rD,rA,SIMM */
bool jit_op_mulli(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	int s = gpr_in(ra, RTMP0);
	int d = gpr_out(rd, RTMP0);
	emit_load_imm32(RTMP1, (int32_t)simm);
	emit32(0x1B007C00 | (RTMP1 << 16) | (s << 5) | d); /* MUL Wd,Wn,Wm */
	gpr_out_commit(rd, d);
	return true;
}

/* 13 addic. rD,rA,SIMM (sets XER[CA] + CR0) */
bool jit_op_addic_rc(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	int s = gpr_in(ra, RTMP0);
	int d = gpr_out(rd, RTMP0);
	emit_load_imm32(RTMP1, (int32_t)simm);
	emit32(0x2B000000 | (RTMP1 << 16) | (s << 5) | d); /* ADDS */
	gpr_out_commit(rd, d);
	emit_write_xer_ca_from_carry();
	lazy_update_cr0(d);
	return true;
}

/* 31.0 cmp (cmpw crD,rA,rB) — signed compare */
bool jit_op_cmp(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	uint32_t crd = (op >> 23) & 0x7;
	lazy_flush_cr0();
	int s1 = gpr_in(ra, RTMP0);
	int s2 = gpr_in(rb, RTMP1);
	emit32(0x6B000000 | (s2 << 16) | (s1 << 5) | 0x1F); /* SUBS WZR,Wn,Wm */
	/* Build CR field with CSEL: signed LT/GT/EQ */
	a64_movz(RTMP0, 0, 0);
	emit_load_imm32(RTMP1, 8); /* LT */
	emit32(0x1A800000 | (RTMP0 << 16) | (0xB << 12) | (RTMP1 << 5) | RTMP0); /* CSEL LT */
	emit_load_imm32(RTMP1, 4); /* GT */
	emit32(0x1A800000 | (RTMP0 << 16) | (0xC << 12) | (RTMP1 << 5) | RTMP0); /* CSEL GT */
	emit_load_imm32(RTMP1, 2); /* EQ */
	emit32(0x1A800000 | (RTMP0 << 16) | (0x0 << 12) | (RTMP1 << 5) | RTMP0); /* CSEL EQ */
	emit_or_xer_so_into_cr_nibble(RTMP0);
	uint32_t shift = (7 - crd) * 4;
	if (shift) { emit_load_imm32(RTMP1, shift); emit32(0x1AC02000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	lazy_flush_cr0();
	a64_ldr_w_imm(RTMP1, RSTATE, PPCR_CR);
	emit_load_imm32(RTMP2, ~(0xF << shift));
	emit32(0x0A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1);
	emit32(0x2A000000 | (RTMP0 << 16) | (RTMP1 << 5) | RTMP1);
	a64_str_w_imm(RTMP1, RSTATE, PPCR_CR);
	return true;
}

/* 31.266 add / add.
 * 31.778 addo / addo. */
bool jit_op_add(uint32_t op, uint32_t pc) {
	uint32_t xo = PPC_XO(op);
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	int s1 = gpr_in(ra, RTMP0);
	int s2 = gpr_in(rb, RTMP1);
	int d  = gpr_out(rd, RTMP0);
	if (xo == 778) {
		emit32(0x2B000000 | (s2 << 16) | (s1 << 5) | d); /* ADDS */
		gpr_out_commit(rd, d);
		emit_write_xer_ov_so_from_overflow();
	} else {
		emit32(0x0B000000 | (s2 << 16) | (s1 << 5) | d); /* ADD */
		gpr_out_commit(rd, d);
	}
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.40 subf (rD = rB - rA)
 * 31.552 subfo / subfo. */
bool jit_op_subf(uint32_t op, uint32_t pc) {
	uint32_t xo = PPC_XO(op);
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	int s1 = gpr_in(rb, RTMP0); /* minuend */
	int s2 = gpr_in(ra, RTMP1); /* subtrahend */
	int d  = gpr_out(rd, RTMP0);
	if (xo == 552) {
		emit32(0x6B000000 | (s2 << 16) | (s1 << 5) | d); /* SUBS */
		gpr_out_commit(rd, d);
		emit_write_xer_ov_so_from_overflow();
	} else {
		emit32(0x4B000000 | (s2 << 16) | (s1 << 5) | d); /* SUB */
		gpr_out_commit(rd, d);
	}
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.28 and */
bool jit_op_and(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	int s1 = gpr_in(PPC_RS(op), RTMP0);
	int s2 = gpr_in(rb, RTMP1);
	int d  = gpr_out(ra, RTMP0);
	emit32(0x0A000000 | (s2 << 16) | (s1 << 5) | d); /* AND */
	gpr_out_commit(ra, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.444 or / or. (also mr) */
bool jit_op_or(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	int s1 = gpr_in(PPC_RS(op), RTMP0);
	int s2 = gpr_in(rb, RTMP1);
	int d  = gpr_out(ra, RTMP0);
	emit32(0x2A000000 | (s2 << 16) | (s1 << 5) | d); /* ORR */
	gpr_out_commit(ra, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.316 xor */
bool jit_op_xor(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	int s1 = gpr_in(PPC_RS(op), RTMP0);
	int s2 = gpr_in(rb, RTMP1);
	int d  = gpr_out(ra, RTMP0);
	emit32(0x4A000000 | (s2 << 16) | (s1 << 5) | d); /* EOR */
	gpr_out_commit(ra, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.104 neg / neg. */
bool jit_op_neg(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	int s = gpr_in(ra, RTMP0);
	int d = gpr_out(rd, RTMP0);
	emit32(0x4B0003E0 | (s << 16) | d); /* NEG d, s = SUB d, WZR, s */
	gpr_out_commit(rd, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.26 cntlzw */
bool jit_op_cntlzw(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	int s = gpr_in(PPC_RS(op), RTMP0);
	int d = gpr_out(ra, RTMP0);
	emit32(0x5AC01000 | (s << 5) | d); /* CLZ Wd, Wn */
	gpr_out_commit(ra, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.922 extsh */
bool jit_op_extsh(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	int s = gpr_in(PPC_RS(op), RTMP0);
	int d = gpr_out(ra, RTMP0);
	emit32(0x13003C00 | (s << 5) | d); /* SXTH Wd, Wn */
	gpr_out_commit(ra, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.954 extsb */
bool jit_op_extsb(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	int s = gpr_in(PPC_RS(op), RTMP0);
	int d = gpr_out(ra, RTMP0);
	emit32(0x13001C00 | (s << 5) | d); /* SXTB Wd, Wn */
	gpr_out_commit(ra, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.747 mullwo / mullwo. (OE bit set) */
bool jit_op_mullwo(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra);
	emit_load_gpr(RTMP1, rb);
	/* SMULL Xprod,Wra,Wrb; overflow if sign_extend(low32) != product. */
	emit32(0x9B200000 | (RTMP1 << 16) | (31 << 10) | (RTMP0 << 5) | RTMP3); /* SMULL */
	emit_store_gpr(RTMP3, rd);
	emit32(0x93407C00 | (RTMP3 << 5) | RTMP4); /* SXTW Xtmp,Wprod */
	emit32(0xEB00001F | (RTMP3 << 16) | (RTMP4 << 5)); /* CMP Xtmp,Xprod */
	emit32(0x1A9F07E0 | RTMP2); /* CSET Wov,NE */
	emit_write_xer_ov_so_from_reg(RTMP2);
	if (op & 1) lazy_update_cr0(RTMP3);
	return true;
}

/* 31.235 mullw */
bool jit_op_mullw(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra);
	emit_load_gpr(RTMP1, rb);
	emit32(0x1B007C00 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* MUL Wd,Wn,Wm */
	emit_store_gpr(RTMP0, rd);
	if (op & 1) lazy_update_cr0(RTMP0);
	return true;
}

/* 31.491 divw */
bool jit_op_divw(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	/* Match the interpreter on the architecturally-undefined cases
	 * (divisor==0, or dividend==INT_MIN && divisor==-1): a real PPC fills the
	 * result with the dividend's sign bit (dividend>>31). Plain AArch64 SDIV
	 * instead yields 0 / INT_MIN there, so select the sign-fill explicitly.
	 * Same predicate/result as divwo below, without the OV write. */
	emit_load_gpr(RTMP0, ra);
	emit_load_gpr(RTMP1, rb);
	emit_cmp_w_imm(RTMP1, 0);
	emit32(0x1A9F17E0 | RTMP2); /* CSET RTMP2, EQ (divisor==0) */
	emit_load_imm32(RTMP3, (int32_t)0x80000000u);
	emit32(0x6B000000 | (RTMP3 << 16) | (RTMP0 << 5) | 31); /* CMP dividend, INT_MIN */
	emit32(0x1A9F17E0 | RTMP3); /* CSET RTMP3, EQ */
	emit_load_imm32(RTMP4, -1);
	emit32(0x6B000000 | (RTMP4 << 16) | (RTMP1 << 5) | 31); /* CMP divisor, -1 */
	emit32(0x1A9F17E0 | RTMP4); /* CSET RTMP4, EQ */
	emit32(0x0A000000 | (RTMP4 << 16) | (RTMP3 << 5) | RTMP3); /* AND (INT_MIN && -1) */
	emit32(0x2A000000 | (RTMP3 << 16) | (RTMP2 << 5) | RTMP2); /* OR -> special predicate RTMP2 */
	emit32(0x1AC00C00 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP3); /* SDIV RTMP3 = a/b */
	emit_load_gpr(RTMP4, ra);
	emit32(0x131F7C00 | (RTMP4 << 5) | RTMP4); /* RTMP4 = (int32)dividend >> 31 (ASR #31) */
	emit_cmp_w_imm(RTMP2, 0);
	emit32(0x1A800000 | (RTMP3 << 16) | (0x1 << 12) | (RTMP4 << 5) | RTMP0); /* CSEL RTMP0 = NE ? signfill : sdiv */
	emit_store_gpr(RTMP0, rd);
	if (op & 1) lazy_update_cr0(RTMP0);
	return true;
}

/* 31.1003 divwo / divwo. */
bool jit_op_divwo(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra); /* dividend */
	emit_load_gpr(RTMP1, rb); /* divisor */
	/* overflow = divisor==0 || (dividend==INT_MIN && divisor==-1) */
	emit_cmp_w_imm(RTMP1, 0);
	emit32(0x1A9F17E0 | RTMP2); /* CSET RTMP2, EQ */
	emit_load_imm32(RTMP3, (int32_t)0x80000000u);
	emit32(0x6B000000 | (RTMP3 << 16) | (RTMP0 << 5) | 31); /* CMP dividend,INT_MIN */
	emit32(0x1A9F17E0 | RTMP3); /* CSET RTMP3, EQ */
	emit_load_imm32(RTMP4, -1);
	emit32(0x6B000000 | (RTMP4 << 16) | (RTMP1 << 5) | 31); /* CMP divisor,-1 */
	emit32(0x1A9F17E0 | RTMP4); /* CSET RTMP4, EQ */
	emit32(0x0A000000 | (RTMP4 << 16) | (RTMP3 << 5) | RTMP3); /* AND min && -1 */
	emit32(0x2A000000 | (RTMP3 << 16) | (RTMP2 << 5) | RTMP2); /* OR overflow */
	emit32(0x1AC00C00 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP3); /* normal SDIV */
	emit_load_gpr(RTMP4, ra);
	emit32(0x131F7C00 | (RTMP4 << 5) | RTMP4); /* special result = dividend >> 31 */
	emit_cmp_w_imm(RTMP2, 0);
	emit32(0x1A800000 | (RTMP3 << 16) | (0x1 << 12) | (RTMP4 << 5) | RTMP0); /* CSEL special:normal, NE */
	emit_store_gpr(RTMP0, rd);
	emit_write_xer_ov_so_from_reg(RTMP2);
	if (op & 1) lazy_update_cr0(RTMP0);
	return true;
}

/* 31.824 srawi rA,rS,SH (arithmetic shift right immediate, set CA) */
bool jit_op_srawi(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t sh = (op >> 11) & 0x1F;
	uint32_t rs = PPC_RS(op);
	emit_load_gpr(RTMP0, rs);
	if (sh == 0) {
		emit_store_gpr(RTMP0, ra);
		emit_set_xer_ca(0);
	} else {
		/* CA = (rS < 0) && ((rS & ((1<<sh)-1)) != 0) */
		/* Save original for CA computation */
		a64_mov_reg(RTMP1, RTMP0); /* RTMP1 = original rS */
		/* ASR Wd, Wn, #sh = SBFM Wd,Wn,#sh,#31 */
		emit32(0x13000000 | (sh << 16) | (0x1F << 10) | (RTMP0 << 5) | RTMP0);
		emit_store_gpr(RTMP0, ra);
		/* Compute CA: test if source negative AND shifted-out bits nonzero */
		/* RTMP1 = original rS. Mask = (1<<sh)-1 */
		uint32_t mask = (1u << sh) - 1;
		emit_load_imm32(RTMP2, (int32_t)mask);
		emit32(0x6A000000 | (RTMP2 << 16) | (RTMP1 << 5) | 0x1F); /* TST Wn, mask (= ANDS WZR) */
		/* If Z=0 (bits nonzero) and rS < 0: CA=1 */
		/* Use: shifted_out_nonzero = (TST result != 0) = !Z */
		/* negative = (rS >> 31) */
		/* CA = shifted_out_nonzero & negative */
		a64_movz(RTMP0, 0, 0);
		emit_load_imm32(RTMP2, 1);
		/* CSEL RTMP0, 1, 0, NE (if shifted-out bits nonzero) */
		emit32(0x1A800000 | (RTMP0 << 16) | (0x1 << 12) | (RTMP2 << 5) | RTMP0);
		/* AND with sign bit of original */
		emit32(0x13010000 | (31 << 10) | (RTMP1 << 5) | RTMP1 | (31 << 16)); /* UBFX Wd, Wn, #31, #1 */
		emit32(0x0A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* AND */
		/* RTMP0 = CA value (0 or 1). Write to XER.CA byte */
		emit32(0x39000000 | (PPCR_XER_CA << 10) | (RSTATE << 5) | RTMP0); /* STRB */
	}
	if (op & 1) { emit_load_gpr(RTMP0, ra); lazy_update_cr0(RTMP0); }
	return true;
}

/* 31.24 slw rA,rS,rB (shift left word) */
bool jit_op_slw(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, PPC_RS(op));
	emit_load_gpr(RTMP1, rb);
	/* PPC slw uses a 6-bit shift amount (rB&0x3f); shift>=32 yields 0. ARM 32-bit
	 * LSL masks to 5 bits (wrong for 32..63). Use a 64-bit shift of the zero-
	 * extended operand: shifts of 32..63 push all bits out of the low word -> 0. */
	emit32(0x9AC02000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* LSLV Xd,Xn,Xm (64-bit) */
	emit_store_gpr(RTMP0, ra);
	if (op & 1) lazy_update_cr0(RTMP0); /* slw. updates CR0 (32-bit result; materialize uses CMP Wn) */
	return true;
}

/* 31.536 srw rA,rS,rB (shift right word) */
bool jit_op_srw(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, PPC_RS(op));
	emit_load_gpr(RTMP1, rb);
	/* PPC srw: 6-bit shift amount; shift>=32 yields 0. emit_load_gpr zero-extends
	 * rS into the full X reg, so a 64-bit LSR of 32..63 produces 0 in the low word. */
	emit32(0x9AC02400 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* LSRV Xd,Xn,Xm (64-bit) */
	emit_store_gpr(RTMP0, ra);
	if (op & 1) lazy_update_cr0(RTMP0); /* srw. updates CR0 */
	return true;
}

/* 31.792 sraw rA,rS,rB (arithmetic shift right, set CA) */
bool jit_op_sraw(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	uint32_t rs = PPC_RS(op);
	emit_load_gpr(RTMP0, rs);
	emit_load_gpr(RTMP1, rb);
	/* PPC sraw uses a 6-bit shift (rB&0x3f); shift>=32 -> result = full sign-extend.
	 * 32-bit ARM ASR masks the amount to 5 bits (wrong for 32..63, e.g. returning
	 * 0xFFFFFFFF mis-shifted). Sign-extend rS to 64-bit and arithmetic-shift in 64-bit:
	 * 32..63 then naturally yields all-sign in the low word. */
	emit32(0x93407C00 | (RTMP0 << 5) | RTMP0); /* SXTW Xd,Wn: sign-extend rS to 64-bit */
	a64_mov_reg(RTMP2, RTMP0); /* RTMP2 = sign-extended rS (for CA) */
	emit32(0x9AC02800 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* ASRV Xd,Xn,Xm (64-bit) */
	emit_store_gpr(RTMP0, ra); /* low 32 bits = result */
	/* CA = (rS<0) && (any 1-bit shifted out) = sign(rS) && ((result<<sh) != sext(rS)),
	 * reconstructed+compared in 64-bit so shift>=32 is handled correctly. */
	emit32(0x9AC02000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* LSLV Xd,result,sh (64-bit) */
	emit32(0xEB000000 | (RTMP2 << 16) | (RTMP0 << 5) | 0x1F); /* CMP Xn(recon),Xm(sext rS) (64-bit) */
	a64_movz(RTMP0, 0, 0);
	emit_load_imm32(RTMP1, 1);
	emit32(0x1A800000 | (RTMP0 << 16) | (0x1 << 12) | (RTMP1 << 5) | RTMP0); /* CSEL RTMP0 = NE ? 1 : 0 */
	emit32(0x53010000 | (RTMP2 << 5) | RTMP2 | (31 << 10) | (31 << 16)); /* UBFX RTMP2,RTMP2,#31,#1 (sign bit) */
	emit32(0x0A000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); /* AND: CA &= sign(rS) */
	emit32(0x39000000 | (PPCR_XER_CA << 10) | (RSTATE << 5) | RTMP0); /* STRB CA */
	if (op & 1) { emit_load_gpr(RTMP0, ra); lazy_update_cr0(RTMP0); }
	return true;
}

/* 31.32 cmpl (cmplw crD,rA,rB) */
bool jit_op_cmpl(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	uint32_t crd = (op >> 23) & 0x7;
	lazy_flush_cr0();
	int s1 = gpr_in(ra, RTMP0);
	int s2 = gpr_in(rb, RTMP1);
	emit32(0x6B000000 | (s2 << 16) | (s1 << 5) | 0x1F);
	a64_movz(RTMP2, 0, 0);
	emit_load_imm32(RTMP0, 8);
	emit32(0x1A800000 | (RTMP2 << 16) | (0x3 << 12) | (RTMP0 << 5) | RTMP2); /* CC=LT */
	emit_load_imm32(RTMP0, 4);
	emit32(0x1A800000 | (RTMP2 << 16) | (0x8 << 12) | (RTMP0 << 5) | RTMP2); /* HI=GT */
	emit_load_imm32(RTMP0, 2);
	emit32(0x1A800000 | (RTMP2 << 16) | (0x0 << 12) | (RTMP0 << 5) | RTMP2); /* EQ */
	/* OR in XER[SO] as bit 0 */
	emit_or_xer_so_into_cr_nibble(RTMP2);
	uint32_t shift = (7 - crd) * 4;
	if (shift) { emit_load_imm32(RTMP0, shift); emit32(0x1AC02000 | (RTMP0 << 16) | (RTMP2 << 5) | RTMP2); }
	lazy_flush_cr0();
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_CR);
	emit_load_imm32(RTMP1, ~(0xF << shift));
	emit32(0x0A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
	emit32(0x2A000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0);
	a64_str_w_imm(RTMP0, RSTATE, PPCR_CR);
	return true;
}

/* 31.8 subfc rD,rA,rB (rD = rB - rA, set CA)
 * 31.520 subfco / subfco. */
bool jit_op_subfc(uint32_t op, uint32_t pc) {
	uint32_t xo = PPC_XO(op);
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	int s1 = gpr_in(rb, RTMP0); /* minuend */
	int s2 = gpr_in(ra, RTMP1); /* subtrahend */
	int d  = gpr_out(rd, RTMP0);
	emit32(0x6B000000 | (s2 << 16) | (s1 << 5) | d); /* SUBS */
	gpr_out_commit(rd, d);
	emit_write_xer_ca_from_carry();
	if (xo == 520) emit_write_xer_ov_so_from_overflow();
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.136 subfe rD,rA,rB (rD = ~rA + rB + CA)
 * 31.648 subfeo / subfeo. */
bool jit_op_subfe(uint32_t op, uint32_t pc) {
	uint32_t xo = PPC_XO(op);
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	int s_ra = gpr_in(ra, RTMP0);
	int s_rb = gpr_in(rb, RTMP1);
	int d    = gpr_out(rd, RTMP0);
	int inv  = (d == s_rb) ? RTMP4 : d; /* preserve rB if rd==rb */
	emit32(0x2A2003E0 | (s_ra << 16) | inv); /* MVN (NOT rA) */
	emit_read_xer_ca(RTMP2);
	emit32(0x7100001F | (1 << 10) | (RTMP2 << 5)); /* CMP Wca,#1: ARM C = XER.CA */
	emit32(0x3A000000 | (s_rb << 16) | (inv << 5) | d); /* ADCS ~rA+rB+CA */
	gpr_out_commit(rd, d);
	emit_write_xer_ca_from_carry();
	if (xo == 648) emit_write_xer_ov_so_from_overflow();
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.10 addc rD,rA,rB (set CA)
 * 31.522 addco / addco. */
bool jit_op_addc(uint32_t op, uint32_t pc) {
	uint32_t xo = PPC_XO(op);
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	int s1 = gpr_in(ra, RTMP0);
	int s2 = gpr_in(rb, RTMP1);
	int d  = gpr_out(rd, RTMP0);
	emit32(0x2B000000 | (s2 << 16) | (s1 << 5) | d); /* ADDS */
	gpr_out_commit(rd, d);
	emit_write_xer_ca_from_carry();
	if (xo == 522) emit_write_xer_ov_so_from_overflow();
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.138 adde rD,rA,rB (rD = rA + rB + CA)
 * 31.650 addeo / addeo. */
bool jit_op_adde(uint32_t op, uint32_t pc) {
	uint32_t xo = PPC_XO(op);
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	int s1 = gpr_in(ra, RTMP0);
	int s2 = gpr_in(rb, RTMP1);
	int d  = gpr_out(rd, RTMP0);
	emit_read_xer_ca(RTMP2);
	emit32(0x7100001F | (1 << 10) | (RTMP2 << 5)); /* CMP Wca,#1: ARM C = XER.CA */
	emit32(0x3A000000 | (s2 << 16) | (s1 << 5) | d); /* ADCS rA+rB+CA */
	gpr_out_commit(rd, d);
	emit_write_xer_ca_from_carry();
	if (xo == 650) emit_write_xer_ov_so_from_overflow();
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.234 addme rD,rA (rD = rA + CA - 1, set CA) */
bool jit_op_addme(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	/* rA + 0xFFFFFFFF + CA. Mirror adde: preset ARM C = XER.CA, then a SINGLE
	 * ADCS so the carry is counted exactly once (the old ADDS+ADCS chain
	 * double-counted the first add's carry -> wrong result and wrong CA). */
	int s = gpr_in(ra, RTMP0);
	int d = gpr_out(rd, RTMP0);
	emit_load_imm32(RTMP1, -1); /* 0xFFFFFFFF */
	emit_read_xer_ca(RTMP2);
	emit32(0x7100001F | (1 << 10) | (RTMP2 << 5)); /* CMP Wca,#1: ARM C = XER.CA */
	emit32(0x3A000000 | (RTMP1 << 16) | (s << 5) | d); /* ADCS Wd = rA + 0xFFFFFFFF + CA */
	gpr_out_commit(rd, d);
	emit_write_xer_ca_from_carry();
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.202 addze rD,rA (rD = rA + CA, set CA) */
bool jit_op_addze(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	int s = gpr_in(ra, RTMP0);
	int d = gpr_out(rd, RTMP0);
	emit_read_xer_ca(RTMP1); /* RTMP1 = CA (0 or 1) */
	emit32(0x2B000000 | (RTMP1 << 16) | (s << 5) | d); /* ADDS Wd, rA, CA */
	gpr_out_commit(rd, d);
	emit_write_xer_ca_from_carry();
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.232 subfme rD,rA (rD = ~rA + CA - 1, set CA) */
bool jit_op_subfme(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	/* ~rA + 0xFFFFFFFF + CA. Same single-ADCS pattern as addme. */
	int s = gpr_in(ra, RTMP0);
	int d = gpr_out(rd, RTMP0);
	emit32(0x2A2003E0 | (s << 16) | d); /* MVN Wd, Wn = ~rA */
	emit_load_imm32(RTMP1, -1); /* 0xFFFFFFFF */
	emit_read_xer_ca(RTMP2);
	emit32(0x7100001F | (1 << 10) | (RTMP2 << 5)); /* CMP Wca,#1: ARM C = XER.CA */
	emit32(0x3A000000 | (RTMP1 << 16) | (d << 5) | d); /* ADCS Wd = ~rA + 0xFFFFFFFF + CA */
	gpr_out_commit(rd, d);
	emit_write_xer_ca_from_carry();
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.200 subfze rD,rA (rD = ~rA + CA, set CA) */
bool jit_op_subfze(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	int s = gpr_in(ra, RTMP0);
	int d = gpr_out(rd, RTMP0);
	emit32(0x2A2003E0 | (s << 16) | d); /* MVN = ~rA */
	emit_read_xer_ca(RTMP1);
	emit32(0x2B000000 | (RTMP1 << 16) | (d << 5) | d); /* ADDS Wd, ~rA, CA */
	gpr_out_commit(rd, d);
	emit_write_xer_ca_from_carry();
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.476 nand rA,rS,rB  (rA = ~(rS & rB)) */
bool jit_op_nand(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	int s1 = gpr_in(PPC_RS(op), RTMP0);
	int s2 = gpr_in(rb, RTMP1);
	int d  = gpr_out(ra, RTMP0);
	emit32(0x0A000000 | (s2 << 16) | (s1 << 5) | d); /* AND d = rS & rB */
	emit32(0x2A2003E0 | (d << 16) | d); /* MVN d = ~(rS & rB) */
	gpr_out_commit(ra, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.124 nor rA,rS,rB */
bool jit_op_nor(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	int s1 = gpr_in(PPC_RS(op), RTMP0);
	int s2 = gpr_in(rb, RTMP1);
	int d  = gpr_out(ra, RTMP0);
	emit32(0x2A000000 | (s2 << 16) | (s1 << 5) | d); /* ORR */
	emit32(0x2A2003E0 | (d << 16) | d); /* MVN */
	gpr_out_commit(ra, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.284 eqv rA,rS,rB (XNOR) */
bool jit_op_eqv(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	int s1 = gpr_in(PPC_RS(op), RTMP0);
	int s2 = gpr_in(rb, RTMP1);
	int d  = gpr_out(ra, RTMP0);
	emit32(0x4A000000 | (s2 << 16) | (s1 << 5) | d); /* EOR */
	emit32(0x2A2003E0 | (d << 16) | d); /* MVN */
	gpr_out_commit(ra, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.60 andc rA,rS,rB */
bool jit_op_andc(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	int s1 = gpr_in(PPC_RS(op), RTMP0);
	int s2 = gpr_in(rb, RTMP1);
	int d  = gpr_out(ra, RTMP0);
	emit32(0x0A200000 | (s2 << 16) | (s1 << 5) | d); /* BIC d = rS & ~rB */
	gpr_out_commit(ra, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.412 orc rA,rS,rB */
bool jit_op_orc(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	int s1 = gpr_in(PPC_RS(op), RTMP0);
	int s2 = gpr_in(rb, RTMP1);
	int d  = gpr_out(ra, RTMP0);
	emit32(0x2A200000 | (s2 << 16) | (s1 << 5) | d); /* ORN d = rS | ~rB */
	gpr_out_commit(ra, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.459 divwu rD,rA,rB (unsigned divide)
 * 31.971 divwuo / divwuo. */
bool jit_op_divwu(uint32_t op, uint32_t pc) {
	uint32_t xo = PPC_XO(op);
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	int s1 = gpr_in(ra, RTMP0);
	int s2 = gpr_in(rb, RTMP1);
	int d  = gpr_out(rd, RTMP0);
	/* The ARM64 UDIV result for divisor zero is architecturally zero; PPC
	 * leaves the result undefined for divide overflow, so only XER.OV/SO
	 * need to be made architecturally visible for the OE form. */
	emit_cmp_w_imm(s2, 0);
	emit32(0x1A9F17E0 | RTMP2); /* CSET RTMP2, EQ (divisor zero) */
	emit32(0x1AC00800 | (s2 << 16) | (s1 << 5) | d); /* UDIV Wd,Wn,Wm */
	gpr_out_commit(rd, d);
	if (xo == 971) emit_write_xer_ov_so_from_reg(RTMP2);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.75 mulhw rD,rA,rB (high word of signed multiply) */
bool jit_op_mulhw(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	int s1 = gpr_in(ra, RTMP0);
	int s2 = gpr_in(rb, RTMP1);
	int d  = gpr_out(rd, RTMP0);
	/* SMULL Xd, Wn, Wm then LSR Xd, Xd, #32 (sign already encoded in 64-bit product) */
	emit32(0x9B207C00 | (s2 << 16) | (s1 << 5) | d); /* SMULL */
	emit32(0xD360FC00 | (d << 5) | d); /* LSR Xd, Xn, #32 */
	gpr_out_commit(rd, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.11 mulhwu rD,rA,rB (high word of unsigned multiply) */
bool jit_op_mulhwu(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	int s1 = gpr_in(ra, RTMP0);
	int s2 = gpr_in(rb, RTMP1);
	int d  = gpr_out(rd, RTMP0);
	emit32(0x9BA07C00 | (s2 << 16) | (s1 << 5) | d); /* UMULL */
	emit32(0xD360FC00 | (d << 5) | d); /* LSR Xd, Xn, #32 */
	gpr_out_commit(rd, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 19.0 mcrf crfD,crfS — copy CR field */
bool jit_op_mcrf(uint32_t op, uint32_t pc) {
	uint32_t crfD = (op >> 23) & 0x7;
	uint32_t crfS = (op >> 18) & 0x7;
	if (crfD == crfS) return true; /* NOP */
	lazy_flush_cr0();
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_CR);
	uint32_t src_sh = (7 - crfS) * 4;
	uint32_t dst_sh = (7 - crfD) * 4;
	/* Extract source field */
	a64_mov_reg(RTMP1, RTMP0);
	if (src_sh) { emit_load_imm32(RTMP2, src_sh); emit32(0x1AC02400 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* LSR */ }
	emit_load_imm32(RTMP2, 0xF);
	emit32(0x0A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* AND */
	/* Shift to destination position */
	if (dst_sh) { emit_load_imm32(RTMP2, dst_sh); emit32(0x1AC02000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* LSL */ }
	/* Clear destination field and OR in new value */
	emit_load_imm32(RTMP2, ~(0xFU << dst_sh));
	emit32(0x0A000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); /* AND clear dest */
	emit32(0x2A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* ORR merge */
	a64_str_w_imm(RTMP0, RSTATE, PPCR_CR);
	return true;
}

/* CR logical operations: crand, cror, crxor, crnor, crandc, creqv, crorc, crnand */
/* 19.257 crand  crbD,crbA,crbB
 * 19.449 cror   crbD,crbA,crbB
 * 19.193 crxor  crbD,crbA,crbB
 * 19.33 crnor  crbD,crbA,crbB
 * 19.129 crandc crbD,crbA,crbB
 * 19.289 creqv  crbD,crbA,crbB
 * 19.417 crorc  crbD,crbA,crbB
 * 19.225 crnand crbD,crbA,crbB */
bool jit_op_crlogic(uint32_t op, uint32_t pc) {
	uint32_t xo = (op >> 1) & 0x3FF;
	uint32_t crbD = (op >> 21) & 0x1F;
	uint32_t crbA = (op >> 16) & 0x1F;
	uint32_t crbB = (op >> 11) & 0x1F;
	lazy_flush_cr0();
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_CR);
	/* Extract bit A: (CR >> (31-crbA)) & 1 → RTMP1 */
	a64_mov_reg(RTMP1, RTMP0);
	if (31 - crbA) { emit_load_imm32(RTMP2, 31 - crbA); emit32(0x1AC02400 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); }
	emit_load_imm32(RTMP2, 1);
	emit32(0x0A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* AND #1 */
	/* Extract bit B: (CR >> (31-crbB)) & 1 → RTMP2 */
	a64_mov_reg(RTMP2, RTMP0);
	if (31 - crbB) { uint32_t sh = 31 - crbB; emit_load_imm32(RTMP0, sh); emit32(0x1AC02400 | (RTMP0 << 16) | (RTMP2 << 5) | RTMP2); }
	emit_load_imm32(RTMP0, 1);
	emit32(0x0A000000 | (RTMP0 << 16) | (RTMP2 << 5) | RTMP2); /* AND #1 */
	/* Compute result bit → RTMP1 */
	switch (xo) {
	case 257: /* crand:  a & b */
		emit32(0x0A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); break;
	case 449: /* cror:   a | b */
		emit32(0x2A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); break;
	case 193: /* crxor:  a ^ b */
		emit32(0x4A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); break;
	case 33:  /* crnor:  ~(a | b) = NOR */
		emit32(0x2A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* OR */
		emit32(0x2A2003E0 | (RTMP1 << 16) | RTMP1); /* MVN Wd,Wn = ORN Wd,WZR,Wn */
		emit_load_imm32(RTMP2, 1);
		emit32(0x0A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* AND #1 */
		break;
	case 129: /* crandc: a & ~b */
		emit32(0x0A200000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* BIC */ break;
	case 289: /* creqv:  ~(a ^ b) = XNOR */
		emit32(0x4A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* XOR */
		emit32(0x2A2003E0 | (RTMP1 << 16) | RTMP1); /* MVN */
		emit_load_imm32(RTMP2, 1);
		emit32(0x0A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* AND #1 */
		break;
	case 417: /* crorc:  a | ~b */
		emit32(0x2A200000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* ORN: a | ~b (full 32-bit) */
		emit_load_imm32(RTMP2, 1);
		emit32(0x0A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* AND #1: ~b sets bits 1..31, mask back to the single CR bit */
		break;
	case 225: /* crnand: ~(a & b) */
		emit32(0x0A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* AND */
		emit32(0x2A2003E0 | (RTMP1 << 16) | RTMP1); /* MVN */
		emit_load_imm32(RTMP2, 1);
		emit32(0x0A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* AND #1 */
		break;
	}
	/* Write result bit into CR at position (31-crbD) */
	lazy_flush_cr0();
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_CR); /* reload CR */
	uint32_t dst_bit = 31 - crbD;
	emit_load_imm32(RTMP2, ~(1u << dst_bit));
	emit32(0x0A000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); /* AND: clear dest bit */
	if (dst_bit) { emit_load_imm32(RTMP2, dst_bit); emit32(0x1AC02000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* LSL result */ }
	emit32(0x2A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* ORR: merge */
	a64_str_w_imm(RTMP0, RSTATE, PPCR_CR);
	return true;
}

#endif /* __aarch64__ */
