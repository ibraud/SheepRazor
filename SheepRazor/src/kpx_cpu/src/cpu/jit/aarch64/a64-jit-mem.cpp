/*
 *  a64-jit-mem.cpp — the AArch64 JIT: loads and stores
 *
 *  Part of SheepRazor's AArch64 JIT, which began as ppc-jit.cpp, written by
 *  Rui Carmo (https://github.com/rcarmo/macemu-jit, at ba4a541f), GNU GPL,
 *  version 2 or later. Changes for SheepRazor Copyright (C) 2026 Isaac
 *  Braud; a64-jit.cpp lists them.
 */

#ifdef __aarch64__

#include "a64-jit-internal.h"

/* Load effective address: if rA==0, use 0; otherwise load GPR[rA].
   Always puts result in RTMP0. */
static void emit_load_ea_base(int ra_num) {
	if (ra_num == 0) {
		a64_movz(RTMP0, 0, 0);
	} else {
		emit_load_gpr(RTMP0, ra_num);
	}
}

static void emit_guarded_load_zero_invalid(int ea_reg, int dst_reg, int load_kind, int ppc_dst_reg) {
	uint32_t *valid_locs[12] = {0};
	int valid_count = 0;
	uint32_t *done = NULL;
	uint32_t access_size = (load_kind == 1) ? 1 : (load_kind == 4 ? 4 : 2);
	emit_direct_access_valid_check(ea_reg, access_size, true, false, valid_locs, &valid_count);
	/* INVALID fast-path branch: EA is outside the statically-enumerated 1:1 regions.
	 * The stale destination value is arg1 (old_value) for the helper, but it is ONLY
	 * needed on this cold path: on the valid path the inline LDR below overwrites dst,
	 * so loading it up-front was dead work on the hot path. Load it here instead.
	 * Instead of silently leaving the stale destination (which skipped real loads of
	 * dynamically-mapped CFM arenas -> FATAL-0x39 stale-CTR bctrl), call the safe helper:
	 * it reads genuinely-mapped guest memory like the interpreter (mincore-probed) and
	 * leaves the old value only for truly-unmapped MMIO. RA-enabled memory blocks emit a
	 * flush+reset barrier before every guest-memory instruction, so the register struct is
	 * authoritative across this helper call; x21-x28 are callee-saved by the AArch64 ABI. */
	emit_load_gpr(dst_reg, ppc_dst_reg);                     /* x1 = old_value (helper arg1) */
	emit_load_imm32(RTMP2, (int32_t)load_kind);              /* x2 = load_kind */
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_safe_load);
	emit_blr(RTMP4);                       /* BLR x4 (ea=x0, old=x1, kind=x2) */
	if (dst_reg != RTMP0) a64_mov_reg(dst_reg, RTMP0);       /* result -> dst */
	done = jit_code_ptr; emit32(0); /* B done (skip the inline LDR) */
	for (int i = 0; i < valid_count; i++)
		patch_cond_to_here(valid_locs[i], 3);
	emit_membase();
	switch (load_kind) {
	case 1: emit_guest_ldr(1, ea_reg, dst_reg); break; /* LDRB */
	case 2: emit_guest_ldr(2, ea_reg, dst_reg); emit32(0x5AC00400 | (dst_reg << 5) | dst_reg); break; /* LDRH+REV16 */
	case 3: emit_guest_ldr(2, ea_reg, dst_reg); emit32(0x5AC00400 | (dst_reg << 5) | dst_reg); emit32(0x13003C00 | (dst_reg << 5) | dst_reg); break; /* LHA */
	case 4: emit_guest_ldr(4, ea_reg, dst_reg); emit32(0x5AC00800 | (dst_reg << 5) | dst_reg); break; /* LDR+REV */
	}
	patch_bcond(done, 14, jit_code_ptr); /* AL */
}

static void emit_guarded_store_noop_invalid(int ea_reg, int val_reg, int store_kind) {
	uint32_t *valid_locs[12] = {0};
	int valid_count = 0;
	uint32_t *done = NULL;
	uint32_t access_size = (store_kind == 1) ? 1 : (store_kind == 4 ? 4 : 2);
	emit_direct_access_valid_check(ea_reg, access_size, false, true, valid_locs, &valid_count);
	/* INVALID fast-path branch: route to the safe helper (see load above) so stores into
	 * dynamically-mapped guest arenas are committed like the interpreter; truly-unmapped
	 * MMIO is still dropped. D-form store callers pass val_reg byte-swapped for the
	 * inline host STR/STRH path; the safe helper uses WriteMacInt* and therefore expects
	 * the original PPC-endian value. Undo the inline-path byte swap only on this slow
	 * path; valid-range branches below skip these instructions and keep val_reg swapped. */
	uint32_t *slow = jit_code_ptr;
	if (store_kind == 4)
		emit32(0x5AC00800 | (val_reg << 5) | val_reg); /* REV back to PPC value for helper */
	else if (store_kind == 2)
		emit32(0x5AC00400 | (val_reg << 5) | val_reg); /* REV16 back to PPC value for helper */
	emit_load_imm32(RTMP2, (int32_t)store_kind);            /* x2 = store_kind */
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_safe_store);
	emit_blr(RTMP4);                      /* BLR x4 */
	done = jit_code_ptr; emit32(0); /* B done (skip the inline STR) */
	for (int i = 0; i < valid_count; i++)
		patch_cond_to_here(valid_locs[i], 3);
	/* A store that crosses into a line of code from the one before is
	 * not seen */
	emit_code_line_check(ea_reg, slow, 0);
	emit_membase();
	switch (store_kind) {
	case 1: emit_guest_str(1, ea_reg, val_reg); break; /* STRB */
	case 2: emit_guest_str(2, ea_reg, val_reg); break; /* STRH */
	case 4: emit_guest_str(4, ea_reg, val_reg); break; /* STR */
	}
	patch_bcond(done, 14, jit_code_ptr);
}

static void emit_call_fp_mem_helper(int ea_reg, uint32_t fpr, bool is_double, void *helper) {
	if (ea_reg != RTMP1) a64_mov_reg(RTMP1, ea_reg); /* x1 = EA */
	a64_mov_reg(RTMP0, RSTATE);                      /* x0 = regs */
	emit_load_imm32(RTMP2, (int32_t)fpr);             /* x2 = FPR index */
	emit_load_imm32(RTMP3, is_double ? 1 : 0);        /* x3 = is_double */
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)helper);
	emit_blr(RTMP4);
}

static bool jit_add_load_single_fixup(uint32_t *branch, uint32_t *back);

/* lfs and lfd, all forms, EA in ea_reg: inline where lwz is (the regions
 * mapped one to one), else the C helper, which also reads memory mapped
 * since and leaves frD alone where nothing is mapped. lfs widens with FCVT,
 * except for a NaN, which goes to a fix-up after the block's
 * last exit (see jit_fp_stubs) and is widened by its bits there, so that
 * a signalling NaN stays one (32-bit PowerPC Programming Environments
 * Manual, section D.6). The test is FCMP S0,S0, which sets FPSR.IOC for a
 * signalling NaN; nothing reads IOC (FP_HOST_FLAGS leaves FE_INVALID out,
 * and the invalid-operation bits come from the operands' bits). Clobbers
 * x0-x4, x16 and D0. */
static void emit_fp_load(int ea_reg, uint32_t fpr, bool is_double) {
	uint32_t *valid_locs[12] = {0};
	int valid_count = 0;
	emit_direct_access_valid_check(ea_reg, is_double ? 8 : 4, true, false, valid_locs, &valid_count);
	emit_call_fp_mem_helper(ea_reg, fpr, is_double, (void *)sheepshaver_jit_fp_load);
	uint32_t *done = jit_code_ptr; emit32(0);                                   /* B done */
	for (int i = 0; i < valid_count; i++)
		patch_cond_to_here(valid_locs[i], 3);
	emit_membase();
	if (is_double) {
		emit_guest_ldr(8, ea_reg, RTMP1);
		emit32(0xDAC00C00 | (RTMP1 << 5) | RTMP1);                               /* REV X1,X1 */
		emit32(0xF9000000 | ((PPCR_FPR(fpr) / 8) << 10) | (RSTATE << 5) | RTMP1); /* STR X1,frD */
	} else {
		emit_guest_ldr(4, ea_reg, RTMP1);
		emit32(0x5AC00800 | (RTMP1 << 5) | RTMP1);                               /* REV W1,W1 */
		emit32(0x1E270000 | (RTMP1 << 5) | 0);                                   /* FMOV S0,W1 */
		emit32(0x1E202000 | (0 << 16) | (0 << 5));                                /* FCMP S0,S0 */
		uint32_t *special = jit_code_ptr; emit32(0);                             /* B.VS fix-up */
		emit32(0x1E22C000 | (0 << 5) | 0);                                        /* FCVT D0,S0 */
		if (!jit_add_load_single_fixup(special, jit_code_ptr)) {
			/* No room for a fix-up: the special case in line */
			uint32_t *store = jit_code_ptr; emit32(0);                           /* B store */
			patch_cond_to_here(special, 6);                                       /* B.VS here */
			emit_load_single_special();
			patch_bcond(store, 14, jit_code_ptr);
		}
		emit_store_fpr(0, fpr);
	}
	patch_bcond(done, 14, jit_code_ptr);
}

/* stfs and stfd, all forms: inline where stw is, else the C helper. stfs
 * converts as the interpreter's fp_store_single_convert does: the double's
 * bits, except for values in the range of single denormals, which FCVT
 * rounds, with the host's flags saved around it. A store that runs into a line of compiled code takes the helper,
 * which drops that code. Clobbers x0-x4, x16 and D0. */
static void emit_fp_store(int ea_reg, uint32_t fpr, bool is_double) {
	const uint32_t size = is_double ? 8 : 4;
	uint32_t *valid_locs[12] = {0};
	int valid_count = 0;
	emit_direct_access_valid_check(ea_reg, size, false, true, valid_locs, &valid_count);
	uint32_t *slow = jit_code_ptr;
	emit_call_fp_mem_helper(ea_reg, fpr, is_double, (void *)sheepshaver_jit_fp_store);
	uint32_t *done = jit_code_ptr; emit32(0);                                   /* B done */
	for (int i = 0; i < valid_count; i++)
		patch_cond_to_here(valid_locs[i], 3);
	emit_code_line_check(ea_reg, slow, size);
	emit32(0xF9400000 | ((PPCR_FPR(fpr) / 8) << 10) | (RSTATE << 5) | RTMP1);     /* LDR X1,frS */
	if (is_double) {
		emit32(0xDAC00C00 | (RTMP1 << 5) | RTMP1);                               /* REV X1,X1 */
	} else {
		emit32(0xD3400000 | (52 << 16) | (62 << 10) | (RTMP1 << 5) | RTMP2);     /* UBFX X2,X1,#52,#11 */
		emit32(0x51000000 | (874 << 10) | (RTMP2 << 5) | RTMP2);                 /* SUB W2,W2,#874 */
		emit_cmp_w_imm(RTMP2, 896 - 874);
		uint32_t *denormal = jit_code_ptr; emit32(0);                            /* B.LS denormal */
		emit32(0xD3400000 | (62 << 16) | (63 << 10) | (RTMP1 << 5) | RTMP2);     /* LSR X2,X1,#62 */
		emit32(0xD3400000 | (29 << 16) | (58 << 10) | (RTMP1 << 5) | RTMP1);     /* UBFX X1,X1,#29,#30 */
		emit32(0x33000000 | (2 << 16) | (1 << 10) | (RTMP2 << 5) | RTMP1);       /* BFI W1,W2,#30,#2 */
		uint32_t *swap = jit_code_ptr; emit32(0);                                /* B swap */
		patch_cond_to_here(denormal, 9);
		/* A store raises no exception: the host's flags, which stand for
		 * the FPSCR's, are kept as they were (fp_store_single_quiet) */
		emit32(0xD53B4420 | RTMP2);                                              /* MRS X2,FPSR */
		emit32(0x9E670000 | (RTMP1 << 5) | 0);                                   /* FMOV D0,X1 */
		emit32(0x1E624000 | (0 << 5) | 0);                                        /* FCVT S0,D0 */
		emit32(0x1E260000 | (0 << 5) | RTMP1);                                   /* FMOV W1,S0 */
		emit32(0xD51B4420 | RTMP2);                                              /* MSR FPSR,X2 */
		patch_bcond(swap, 14, jit_code_ptr);
		emit32(0x5AC00800 | (RTMP1 << 5) | RTMP1);                               /* REV W1,W1 */
	}
	emit_membase();
	emit_guest_str(size, ea_reg, RTMP1);
	patch_bcond(done, 14, jit_code_ptr);
}

static bool jit_add_load_single_fixup(uint32_t *branch, uint32_t *back) {
	if (jit_fp_stubs_full())
		return false;
	const int n = jit_add_fp_stub(branch, 6, NULL, 0, 0);	/* B.VS */
	jit_fp_stubs[n].back = back;
	jit_fp_stubs[n].load_single = true;
	return true;
}

/* ---- Loads and stores ---- */

/* 32 lwz rD,d(rA) */
bool jit_op_lwz(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	if (ra == 0) {
		emit_load_imm32(RTMP0, (int32_t)simm);
	} else {
		emit_load_gpr(RTMP0, ra);
		if (simm) {
			emit_load_imm32(RTMP1, (int32_t)simm);
			emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
		}
	}
	emit_guarded_load_zero_invalid(RTMP0, RTMP1, 4, rd);
	emit_store_gpr(RTMP1, rd);
	return true;
}

/* 36 stw rS,d(rA) */
bool jit_op_stw(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_gpr(RTMP1, rd);                  /* value to store */
	emit32(0x5AC00800 | (RTMP1 << 5) | RTMP1); /* REV (byte-swap) */
	emit_load_ea_base(ra);                     /* base address (rA==0 means absolute) */
	if (simm) {
		emit_load_imm32(RTMP2, (int32_t)simm);
		emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0);
	}
	emit_guarded_store_noop_invalid(RTMP0, RTMP1, 4);
	return true;
}

/* 34 lbz rD,d(rA) */
bool jit_op_lbz(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_ea_base(ra);
	if (simm) { emit_load_imm32(RTMP1, (int32_t)simm); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_guarded_load_zero_invalid(RTMP0, RTMP1, 1, rd);
	emit_store_gpr(RTMP1, rd);
	return true;
}

/* 38 stb rS,d(rA) */
bool jit_op_stb(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_gpr(RTMP1, rd);
	emit_load_ea_base(ra);
	if (simm) { emit_load_imm32(RTMP2, (int32_t)simm); emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_guarded_store_noop_invalid(RTMP0, RTMP1, 1);
	return true;
}

/* 40 lhz rD,d(rA) */
bool jit_op_lhz(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_ea_base(ra);
	if (simm) { emit_load_imm32(RTMP1, (int32_t)simm); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_guarded_load_zero_invalid(RTMP0, RTMP1, 2, rd);
	emit_store_gpr(RTMP1, rd);
	return true;
}

/* 44 sth rS,d(rA) */
bool jit_op_sth(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_gpr(RTMP1, rd);
	emit32(0x5AC00400 | (RTMP1 << 5) | RTMP1); /* REV16 */
	emit_load_ea_base(ra);
	if (simm) { emit_load_imm32(RTMP2, (int32_t)simm); emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_guarded_store_noop_invalid(RTMP0, RTMP1, 2);
	return true;
}

/* 33 lwzu rD,d(rA) — load word and update rA */
bool jit_op_lwzu(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	/* ra==0: use 0 as base; ra==rd: update gets overwritten by load (PPC undefined but harmless) */
	emit_load_gpr(RTMP0, ra);
	emit_load_imm32(RTMP1, (int32_t)simm);
	emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* effective addr */
	a64_mov_reg(A64_FP, RTMP0); /* preserve EA across helper; x29 is callee-saved */
	emit_guarded_load_zero_invalid(RTMP0, RTMP1, 4, rd);
	emit_store_gpr(A64_FP, ra); /* update rA after memory access */
	emit_store_gpr(RTMP1, rd);
	return true;
}

/* 37 stwu rS,d(rA) — store word and update rA */
bool jit_op_stwu(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_gpr(RTMP1, rd);
	emit32(0x5AC00800 | (RTMP1 << 5) | RTMP1); /* REV */
	emit_load_gpr(RTMP0, ra);
	emit_load_imm32(RTMP2, (int32_t)simm);
	emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); /* effective addr */
	a64_mov_reg(A64_FP, RTMP0); /* preserve EA across helper; x29 is callee-saved */
	emit_guarded_store_noop_invalid(RTMP0, RTMP1, 4);
	emit_store_gpr(A64_FP, ra); /* update rA after memory access */
	return true;
}

/* 42 lha rD,d(rA) — load halfword algebraic (sign-extended) */
bool jit_op_lha(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_ea_base(ra);
	if (simm) { emit_load_imm32(RTMP1, (int32_t)simm); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_guarded_load_zero_invalid(RTMP0, RTMP1, 3, rd);
	emit_store_gpr(RTMP1, rd);
	return true;
}

/* 35 lbzu rD,d(rA) */
bool jit_op_lbzu(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	/* ra==0: use 0 as base; ra==rd: update gets overwritten by load (PPC undefined but harmless) */
	emit_load_gpr(RTMP0, ra);
	emit_load_imm32(RTMP1, (int32_t)simm);
	emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
	emit_store_gpr(RTMP0, ra);
	emit_guarded_load_zero_invalid(RTMP0, RTMP1, 1, rd);
	emit_store_gpr(RTMP1, rd);
	return true;
}

/* 39 stbu rS,d(rA) */
bool jit_op_stbu(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_gpr(RTMP1, rd);
	emit_load_gpr(RTMP0, ra);
	emit_load_imm32(RTMP2, (int32_t)simm);
	emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0);
	emit_store_gpr(RTMP0, ra);
	emit_guarded_store_noop_invalid(RTMP0, RTMP1, 1);
	return true;
}

/* 41 lhzu rD,d(rA) */
bool jit_op_lhzu(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	/* ra==0: use 0 as base; ra==rd: update gets overwritten by load (PPC undefined but harmless) */
	emit_load_gpr(RTMP0, ra);
	emit_load_imm32(RTMP1, (int32_t)simm);
	emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
	emit_store_gpr(RTMP0, ra);
	emit_guarded_load_zero_invalid(RTMP0, RTMP1, 2, rd);
	emit_store_gpr(RTMP1, rd);
	return true;
}

/* 43 lhau rD,d(rA) */
bool jit_op_lhau(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	/* ra==0: use 0 as base; ra==rd: update gets overwritten by load (PPC undefined but harmless) */
	emit_load_gpr(RTMP0, ra);
	emit_load_imm32(RTMP1, (int32_t)simm);
	emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
	emit_store_gpr(RTMP0, ra);
	emit_guarded_load_zero_invalid(RTMP0, RTMP1, 3, rd);
	emit_store_gpr(RTMP1, rd);
	return true;
}

/* 45 sthu rS,d(rA) */
bool jit_op_sthu(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_gpr(RTMP1, rd);
	emit32(0x5AC00400 | (RTMP1 << 5) | RTMP1);
	emit_load_gpr(RTMP0, ra);
	emit_load_imm32(RTMP2, (int32_t)simm);
	emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0);
	emit_store_gpr(RTMP0, ra);
	emit_guarded_store_noop_invalid(RTMP0, RTMP1, 2);
	return true;
}

/* 49 lfsu frD,d(rA) */
bool jit_op_lfsu(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_ea_base(ra);
	emit_load_imm32(RTMP1, (int32_t)simm);
	emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
	a64_mov_reg(A64_FP, RTMP0);
	emit_fp_load(RTMP0, rd, false);
	emit_store_gpr(A64_FP, ra);
	return true;
}

/* 51 lfdu frD,d(rA) */
bool jit_op_lfdu(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_ea_base(ra);
	emit_load_imm32(RTMP1, (int32_t)simm);
	emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
	a64_mov_reg(A64_FP, RTMP0);
	emit_fp_load(RTMP0, rd, true);
	emit_store_gpr(A64_FP, ra);
	return true;
}

/* 53 stfsu frS,d(rA) */
bool jit_op_stfsu(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_gpr(RTMP0, ra);
	emit_load_imm32(RTMP2, (int32_t)simm);
	emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0);
	a64_mov_reg(A64_FP, RTMP0);
	emit_fp_store(RTMP0, rd, false);
	emit_store_gpr(A64_FP, ra);
	return true;
}

/* 55 stfdu frS,d(rA) */
bool jit_op_stfdu(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_gpr(RTMP0, ra);
	emit_load_imm32(RTMP2, (int32_t)simm);
	emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0);
	a64_mov_reg(A64_FP, RTMP0);
	emit_fp_store(RTMP0, rd, true);
	emit_store_gpr(A64_FP, ra);
	return true;
}

/* 46 lmw rD,d(rA) — load multiple words */
bool jit_op_lmw(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_ea_base(ra);
	if (simm) { emit_load_imm32(RTMP1, (int32_t)simm); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP1); }
	else a64_mov_reg(RTMP1, RTMP0);
	a64_mov_reg(RTMP0, RSTATE);
	emit_load_imm32(RTMP2, rd);
	ra_flush_all();
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_lmw);
	emit_blr(RTMP4);
	ra_reset();
	return true;
}

/* 47 stmw rS,d(rA) — store multiple words */
bool jit_op_stmw(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_ea_base(ra);
	if (simm) { emit_load_imm32(RTMP1, (int32_t)simm); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP1); }
	else a64_mov_reg(RTMP1, RTMP0);
	a64_mov_reg(RTMP0, RSTATE);
	emit_load_imm32(RTMP2, rd);
	ra_flush_all();
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_stmw);
	emit_blr(RTMP4);
	ra_reset();
	return true;
}

/* 48 lfs frD,d(rA) — load float single */
bool jit_op_lfs(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_ea_base(ra);
	if (simm) { emit_load_imm32(RTMP1, (int32_t)simm); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_fp_load(RTMP0, rd, false);
	return true;
}

/* 50 lfd frD,d(rA) — load float double */
bool jit_op_lfd(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_ea_base(ra);
	if (simm) { emit_load_imm32(RTMP1, (int32_t)simm); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_fp_load(RTMP0, rd, true);
	return true;
}

/* 52 stfs frS,d(rA) — store float single */
bool jit_op_stfs(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_ea_base(ra);
	if (simm) { emit_load_imm32(RTMP2, (int32_t)simm); emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_fp_store(RTMP0, rd, false);
	return true;
}

/* 54 stfd frS,d(rA) — store float double */
bool jit_op_stfd(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_ea_base(ra);
	if (simm) { emit_load_imm32(RTMP2, (int32_t)simm); emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_fp_store(RTMP0, rd, true);
	return true;
}

/* 31.23 lwzx rD,rA,rB */
bool jit_op_lwzx(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	/* Inline where the regions are mapped one to one, else the
	 * helper, as lwzux and the other indexed forms. A pending CR0
	 * stays pending: it is kept in x19, which the helper keeps. */
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_guarded_load_zero_invalid(RTMP0, RTMP1, 4, rd);
	emit_store_gpr(RTMP1, rd);
	return true;
}

/* 31.151 stwx rS,rA,rB */
bool jit_op_stwx(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP1, PPC_RS(op));
	emit32(0x5AC00800 | (RTMP1 << 5) | RTMP1); /* REV */
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP2, rb); emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_guarded_store_noop_invalid(RTMP0, RTMP1, 4);
	return true;
}

/* 31.87 lbzx rD,rA,rB */
bool jit_op_lbzx(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_guarded_load_zero_invalid(RTMP0, RTMP1, 1, rd);
	emit_store_gpr(RTMP1, rd);
	return true;
}

/* 31.215 stbx rS,rA,rB */
bool jit_op_stbx(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP1, PPC_RS(op));
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP2, rb); emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_guarded_store_noop_invalid(RTMP0, RTMP1, 1);
	return true;
}

/* 31.279 lhzx rD,rA,rB */
bool jit_op_lhzx(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_guarded_load_zero_invalid(RTMP0, RTMP1, 2, rd);
	emit_store_gpr(RTMP1, rd);
	return true;
}

/* 31.407 sthx rS,rA,rB */
bool jit_op_sthx(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP1, PPC_RS(op));
	emit32(0x5AC00400 | (RTMP1 << 5) | RTMP1); /* REV16 */
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP2, rb); emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_guarded_store_noop_invalid(RTMP0, RTMP1, 2);
	return true;
}

/* 31.343 lhax rD,rA,rB (load halfword algebraic indexed) */
bool jit_op_lhax(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_guarded_load_zero_invalid(RTMP0, RTMP1, 3, rd);
	emit_store_gpr(RTMP1, rd);
	return true;
}

/* 31.119 lbzux rD,rA,rB */
bool jit_op_lbzux(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	/* ra==0: use 0 as base; ra==rd: update gets overwritten by load (PPC undefined but harmless) */
	emit_load_gpr(RTMP0, ra); emit_load_gpr(RTMP1, rb);
	emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
	a64_mov_reg(A64_FP, RTMP0); /* preserve EA across helper; x29 is callee-saved */
	emit_guarded_load_zero_invalid(RTMP0, RTMP1, 1, rd);
	emit_store_gpr(A64_FP, ra); /* update rA after memory access */
	emit_store_gpr(RTMP1, rd);
	return true;
}

/* 31.247 stbux rS,rA,rB */
bool jit_op_stbux(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP1, PPC_RS(op));
	emit_load_gpr(RTMP0, ra); emit_load_gpr(RTMP2, rb);
	emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0);
	a64_mov_reg(A64_FP, RTMP0);
	emit_guarded_store_noop_invalid(RTMP0, RTMP1, 1);
	emit_store_gpr(A64_FP, ra); /* update rA after memory access */
	return true;
}

/* 31.311 lhzux rD,rA,rB */
bool jit_op_lhzux(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	/* ra==0: use 0 as base; ra==rd: update gets overwritten by load (PPC undefined but harmless) */
	emit_load_gpr(RTMP0, ra); emit_load_gpr(RTMP1, rb);
	emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
	a64_mov_reg(A64_FP, RTMP0);
	emit_guarded_load_zero_invalid(RTMP0, RTMP1, 2, rd);
	emit_store_gpr(A64_FP, ra); /* update rA after memory access */
	emit_store_gpr(RTMP1, rd);
	return true;
}

/* 31.439 sthux rS,rA,rB */
bool jit_op_sthux(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP1, PPC_RS(op));
	emit32(0x5AC00400 | (RTMP1 << 5) | RTMP1);
	emit_load_gpr(RTMP0, ra); emit_load_gpr(RTMP2, rb);
	emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0);
	a64_mov_reg(A64_FP, RTMP0);
	emit_guarded_store_noop_invalid(RTMP0, RTMP1, 2);
	emit_store_gpr(A64_FP, ra); /* update rA after memory access */
	return true;
}

/* 31.375 lhaux rD,rA,rB */
bool jit_op_lhaux(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	/* ra==0: use 0 as base; ra==rd: update gets overwritten by load (PPC undefined but harmless) */
	emit_load_gpr(RTMP0, ra); emit_load_gpr(RTMP1, rb);
	emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
	a64_mov_reg(A64_FP, RTMP0);
	emit_guarded_load_zero_invalid(RTMP0, RTMP1, 3, rd);
	emit_store_gpr(A64_FP, ra); /* update rA after memory access */
	emit_store_gpr(RTMP1, rd);
	return true;
}

/* 31.55 lwzux rD,rA,rB */
bool jit_op_lwzux(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	/* ra==0: use 0 as base; ra==rd: update gets overwritten by load (PPC undefined but harmless) */
	emit_load_gpr(RTMP0, ra); emit_load_gpr(RTMP1, rb);
	emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
	a64_mov_reg(A64_FP, RTMP0);
	emit_guarded_load_zero_invalid(RTMP0, RTMP1, 4, rd);
	emit_store_gpr(A64_FP, ra); /* update rA after memory access */
	emit_store_gpr(RTMP1, rd);
	return true;
}

/* 31.183 stwux rS,rA,rB */
bool jit_op_stwux(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP1, PPC_RS(op));
	emit32(0x5AC00800 | (RTMP1 << 5) | RTMP1);
	emit_load_gpr(RTMP0, ra); emit_load_gpr(RTMP2, rb);
	emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0);
	a64_mov_reg(A64_FP, RTMP0);
	emit_guarded_store_noop_invalid(RTMP0, RTMP1, 4);
	emit_store_gpr(A64_FP, ra); /* update rA after memory access */
	return true;
}

/* 31.790 lhbrx rD,rA,rB */
bool jit_op_lhbrx(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_load_gpr(RTMP1, rd);
	emit_load_imm32(RTMP2, 2);
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_safe_load_reversed);
	emit_blr(RTMP4);
	emit_store_gpr(RTMP0, rd);
	return true;
}

/* 31.918 sthbrx rS,rA,rB */
bool jit_op_sthbrx(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP1, PPC_RS(op));
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP2, rb); emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_load_imm32(RTMP2, 2);
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_safe_store_reversed);
	emit_blr(RTMP4);
	return true;
}

/* 31.534 lwbrx rD,rA,rB */
bool jit_op_lwbrx(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_load_gpr(RTMP1, rd);
	emit_load_imm32(RTMP2, 4);
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_safe_load_reversed);
	emit_blr(RTMP4);
	emit_store_gpr(RTMP0, rd);
	return true;
}

/* 31.662 stwbrx rS,rA,rB */
bool jit_op_stwbrx(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP1, PPC_RS(op));
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP2, rb); emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_load_imm32(RTMP2, 4);
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_safe_store_reversed);
	emit_blr(RTMP4);
	return true;
}

/* 31.535 lfsx frD,rA,rB */
bool jit_op_lfsx(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_fp_load(RTMP0, rd, false);
	return true;
}

/* 31.567 lfsux frD,rA,rB */
bool jit_op_lfsux(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_ea_base(ra); emit_load_gpr(RTMP1, rb);
	emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
	a64_mov_reg(A64_FP, RTMP0);
	emit_fp_load(RTMP0, rd, false);
	emit_store_gpr(A64_FP, ra);
	return true;
}

/* 31.599 lfdx frD,rA,rB */
bool jit_op_lfdx(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_fp_load(RTMP0, rd, true);
	return true;
}

/* 31.631 lfdux frD,rA,rB */
bool jit_op_lfdux(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_ea_base(ra); emit_load_gpr(RTMP1, rb);
	emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
	a64_mov_reg(A64_FP, RTMP0);
	emit_fp_load(RTMP0, rd, true);
	emit_store_gpr(A64_FP, ra);
	return true;
}

/* 31.663 stfsx frS,rA,rB */
bool jit_op_stfsx(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP2, rb); emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_fp_store(RTMP0, PPC_RS(op), false);
	return true;
}

/* 31.695 stfsux frS,rA,rB */
bool jit_op_stfsux(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra); emit_load_gpr(RTMP2, rb);
	emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0);
	a64_mov_reg(A64_FP, RTMP0);
	emit_fp_store(RTMP0, PPC_RS(op), false);
	emit_store_gpr(A64_FP, ra);
	return true;
}

/* 31.727 stfdx frS,rA,rB */
bool jit_op_stfdx(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP2, rb); emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_fp_store(RTMP0, PPC_RS(op), true);
	return true;
}

/* 31.759 stfdux frS,rA,rB */
bool jit_op_stfdux(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra); emit_load_gpr(RTMP2, rb);
	emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0);
	a64_mov_reg(A64_FP, RTMP0);
	emit_fp_store(RTMP0, PPC_RS(op), true);
	emit_store_gpr(A64_FP, ra);
	return true;
}

/* 31.20 lwarx rD,rA,rB — load word and reserve */
bool jit_op_lwarx(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	/* CR0 first: emit_materialize_cr0 clobbers RTMP0/1/2 (see lwzx). */
	lazy_flush_cr0();
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	ra_flush_all();
	/* RTMP0 = EA; call sheepshaver_jit_lwarx(regs, ea) -> loads value AND sets the
	 * reservation (reserve_valid/addr) like the interpreter. Args: x0=regs, x1=ea. */
	a64_mov_reg(RTMP1, RTMP0);  /* x1 = ea */
	a64_mov_reg(RTMP0, RSTATE); /* x0 = regs */
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_lwarx);
	emit_blr(RTMP4);
	ra_reset();
	emit_store_gpr(RTMP0, rd);
	return true;
}

/* 31.150 stwcx. rS,rA,rB — store word conditional (honors reservation) */
bool jit_op_stwcx_rc(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	/* CR0 first: emit_materialize_cr0 clobbers RTMP0/1/2 (see lwzx). */
	lazy_flush_cr0();
	emit_load_gpr(RTMP1, PPC_RS(op)); /* arg1 = value (W1) */
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP2, rb); emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); }
	ra_flush_all();
	/* RTMP0 = EA, RTMP1 = value; call sheepshaver_jit_stwcx(regs, ea, value) ->
	 * returns 1 if the reservation held (store done), 0 if it failed.
	 * Args: x0=regs, x1=ea, x2=value. */
	a64_mov_reg(RTMP2, RTMP1);  /* x2 = value */
	a64_mov_reg(RTMP1, RTMP0);  /* x1 = ea */
	a64_mov_reg(RTMP0, RSTATE); /* x0 = regs */
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_stwcx);
	emit_blr(RTMP4); /* RTMP0 = ok (0/1) */
	ra_reset();
	/* CR0 = clear; EQ = ok; SO = XER.SO (mirrors execute_stwcx). Build the
	 * 4-bit field (ok<<1)|SO then shift into CR0 position and merge — same
	 * pattern as cmp/cmpi codegen. */
	emit_load_imm32(RTMP1, 1); emit32(0x1AC02000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* LSLV RTMP0, RTMP0, #1 -> EQ position */
	emit_or_xer_so_into_cr_nibble(RTMP0); /* | XER.SO into bit 0 */
	emit_load_imm32(RTMP1, 28); emit32(0x1AC02000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* LSLV RTMP0, RTMP0, #28 -> CR0 field */
	lazy_flush_cr0();
	a64_ldr_w_imm(RTMP1, RSTATE, PPCR_CR);
	emit_load_imm32(RTMP2, 0x0FFFFFFF);
	emit32(0x0A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* AND: clear CR0 field */
	emit32(0x2A000000 | (RTMP0 << 16) | (RTMP1 << 5) | RTMP1); /* ORR: merge new CR0 */
	a64_str_w_imm(RTMP1, RSTATE, PPCR_CR);
	return true;
}

/* 31.597 lswi rD,rA,NB */
bool jit_op_lswi(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	uint32_t nb_field = rb;
	uint32_t nb = nb_field == 0 ? 32 : nb_field;
	if (ra == 0) a64_movz(RTMP1, 0, 0);
	else emit_load_gpr(RTMP1, ra);
	a64_mov_reg(RTMP0, RSTATE);
	emit_load_imm32(RTMP2, rd);
	emit_load_imm32(RTMP3, nb);
	ra_flush_all();
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_lswi);
	emit_blr(RTMP4);
	ra_reset();
	return true;
}

/* 31.725 stswi rS,rA,NB */
bool jit_op_stswi(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	uint32_t nb_field = rb;
	uint32_t nb = nb_field == 0 ? 32 : nb_field;
	if (ra == 0) a64_movz(RTMP1, 0, 0);
	else emit_load_gpr(RTMP1, ra);
	a64_mov_reg(RTMP0, RSTATE);
	emit_load_imm32(RTMP2, PPC_RS(op));
	emit_load_imm32(RTMP3, nb);
	ra_flush_all();
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_stswi);
	emit_blr(RTMP4);
	ra_reset();
	return true;
}

#endif /* __aarch64__ */
