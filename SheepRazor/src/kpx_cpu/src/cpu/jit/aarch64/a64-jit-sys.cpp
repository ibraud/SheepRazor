/*
 *  a64-jit-sys.cpp — the AArch64 JIT: special registers, caches, traps and the emulator's own opcode
 *
 *  Part of SheepRazor's AArch64 JIT, which began as ppc-jit.cpp, written by
 *  Rui Carmo (https://github.com/rcarmo/macemu-jit, at ba4a541f), GNU GPL,
 *  version 2 or later. Changes for SheepRazor Copyright (C) 2026 Isaac
 *  Braud; a64-jit.cpp lists them.
 */

#ifdef __aarch64__

#include "a64-jit-internal.h"

/* ---- Special registers, caches, traps and the emulator's own opcode ---- */

/* 6 SheepShaver custom EMUL_OP / EXEC_NATIVE opcode */
bool jit_op_sheep(uint32_t op, uint32_t pc) {
	/* All four kinds go through the interpreter's own execute_sheep(),
	 * with pc() at this instruction, so EmulOps, native ops and the
	 * return ops see exactly what they see when interpreted. */
	lazy_flush_cr0();
	ra_flush_all();
	/* A tail call: the block's frame goes first, and execute_sheep()
	 * returns to the dispatcher. An EmulOp or a native op may run guest
	 * code (Execute68k, a callback), which compiles blocks of its own
	 * and may flush the code cache; no compiled code may then be
	 * waiting for the call to return. */
	jit_exit_tag = JIT_EXIT_SHEEP;
	emit_frame_pop_to_dispatch();
	a64_mov_reg(RTMP0, RSTATE); /* arg0: regs, before x20 is restored */
	emit_load_imm32(RTMP1, (int32_t)op);
	emit_load_imm32(RTMP2, (int32_t)pc);
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_execute_sheep);
	emit_frame_pop();
	a64_br(RTMP4);
	ra_reset();
	return true;
}

/* 31.19 mfcr rD */
bool jit_op_mfcr(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	lazy_flush_cr0();
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_CR);
	emit_store_gpr(RTMP0, rd);
	return true;
}

/* 31.144 mtcrf CRM,rS */
bool jit_op_mtcrf(uint32_t op, uint32_t pc) {
	uint32_t crm = (op >> 12) & 0xFF;
	lazy_flush_cr0();
	emit_load_gpr(RTMP0, PPC_RS(op));
	if (crm == 0xFF) {
		/* Move entire CR */
		a64_str_w_imm(RTMP0, RSTATE, PPCR_CR);
	} else {
		/* Selective CR field update */
		uint32_t mask = 0;
		for (int i = 0; i < 8; i++)
			if (crm & (0x80 >> i)) mask |= (0xF0000000U >> (i * 4));
		lazy_flush_cr0();
		a64_ldr_w_imm(RTMP1, RSTATE, PPCR_CR);
		emit_load_imm32(RTMP2, (int32_t)~mask);
		emit32(0x0A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* AND clear */
		emit_load_imm32(RTMP2, (int32_t)mask);
		emit32(0x0A000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); /* AND source */
		emit32(0x2A000000 | (RTMP0 << 16) | (RTMP1 << 5) | RTMP1); /* ORR */
		a64_str_w_imm(RTMP1, RSTATE, PPCR_CR);
	}
	return true;
}

/* 31.339 mfspr */
bool jit_op_mfspr(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t spr = ((op >> 16) & 0x1F) | ((op >> 6) & 0x3E0);
	if (spr == 8) { /* LR */
		a64_ldr_w_imm(RTMP0, RSTATE, PPCR_LR);
		emit_store_gpr(RTMP0, rd);
		return true;
	}
	if (spr == 9) { /* CTR */
		a64_ldr_w_imm(RTMP0, RSTATE, PPCR_CTR);
		emit_store_gpr(RTMP0, rd);
		return true;
	}
	if (spr == 1) { /* XER — pack {so,ov,ca,byte_count} into PPC format */
		emit32(0x39400000 | (PPCR_XER_SO << 10) | (RSTATE << 5) | RTMP0); /* LDRB so */
		emit_load_imm32(RTMP1, 31);
		emit32(0x1AC02000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* LSL #31 */
		emit32(0x39400000 | (PPCR_XER_OV << 10) | (RSTATE << 5) | RTMP1); /* LDRB ov */
		emit32(0x2A01781E | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* ORR Wd, Wd, Wm LSL #30... */
		/* Actually: build it step by step */
		a64_movz(RTMP0, 0, 0);
		emit32(0x39400000 | (PPCR_XER_SO << 10) | (RSTATE << 5) | RTMP1);
		emit_load_imm32(RTMP2, 31); emit32(0x1AC02000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1);
		emit32(0x2A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
		emit32(0x39400000 | (PPCR_XER_OV << 10) | (RSTATE << 5) | RTMP1);
		emit_load_imm32(RTMP2, 30); emit32(0x1AC02000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1);
		emit32(0x2A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
		emit32(0x39400000 | (PPCR_XER_CA << 10) | (RSTATE << 5) | RTMP1);
		emit_load_imm32(RTMP2, 29); emit32(0x1AC02000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1);
		emit32(0x2A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
		emit32(0x39400000 | (PPCR_XER_CNT << 10) | (RSTATE << 5) | RTMP1);
		emit32(0x2A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
		emit_store_gpr(RTMP0, rd);
		return true;
	}
	if (spr == 25) { /* SDR1 — SheepShaver interpreter returns a sentinel */
		emit_load_imm32(RTMP0, (int32_t)0xdead001fU);
		emit_store_gpr(RTMP0, rd);
		return true;
	}
	if (spr == 256) { /* VRSAVE */
		a64_ldr_w_imm(RTMP0, RSTATE, PPCR_VRSAVE);
		emit_store_gpr(RTMP0, rd);
		return true;
	}
	if (spr == 287) { /* PVR — must match interpreter's PVR value */
		extern uint32_t PVR;
		emit_load_imm32(RTMP0, (int32_t)PVR);
		emit_store_gpr(RTMP0, rd);
		return true;
	}
	/* SheepShaver interpreter returns zero for unsupported SPR reads. */
	a64_movz(RTMP0, 0, 0);
	emit_store_gpr(RTMP0, rd);
	return true;
}

/* 31.467 mtspr */
bool jit_op_mtspr(uint32_t op, uint32_t pc) {
	uint32_t spr = ((op >> 16) & 0x1F) | ((op >> 6) & 0x3E0);
	if (spr == 8) { /* LR */
		emit_load_gpr(RTMP0, PPC_RS(op));
		a64_str_w_imm(RTMP0, RSTATE, PPCR_LR);
		return true;
	}
	if (spr == 9) { /* CTR */
		emit_load_gpr(RTMP0, PPC_RS(op));
		a64_str_w_imm(RTMP0, RSTATE, PPCR_CTR);
		return true;
	}
	if (spr == 256) { /* VRSAVE */
		emit_load_gpr(RTMP0, PPC_RS(op));
		a64_str_w_imm(RTMP0, RSTATE, PPCR_VRSAVE);
		return true;
	}
	if (spr == 1) { /* XER — unpack PPC format into {so,ov,ca,byte_count} */
		emit_load_gpr(RTMP0, PPC_RS(op));
		/* SO = bit 31 */
		a64_mov_reg(RTMP1, RTMP0);
		emit_load_imm32(RTMP2, 31); emit32(0x1AC02400 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1);
		emit32(0x39000000 | (PPCR_XER_SO << 10) | (RSTATE << 5) | RTMP1);
		/* OV = bit 30 */
		a64_mov_reg(RTMP1, RTMP0);
		emit_load_imm32(RTMP2, 30); emit32(0x1AC02400 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1);
		emit32(0x12000000 | (RTMP1 << 5) | RTMP1); /* AND #1 */
		emit32(0x39000000 | (PPCR_XER_OV << 10) | (RSTATE << 5) | RTMP1);
		/* CA = bit 29 */
		a64_mov_reg(RTMP1, RTMP0);
		emit_load_imm32(RTMP2, 29); emit32(0x1AC02400 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1);
		emit32(0x12000000 | (RTMP1 << 5) | RTMP1); /* AND #1 */
		emit32(0x39000000 | (PPCR_XER_CA << 10) | (RSTATE << 5) | RTMP1);
		/* byte_count = bits 6:0 */
		a64_mov_reg(RTMP1, RTMP0);
		emit_load_imm32(RTMP2, 0x7F); emit32(0x0A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1);
		emit32(0x39000000 | (PPCR_XER_CNT << 10) | (RSTATE << 5) | RTMP1);
		return true;
	}
	/* SheepShaver interpreter ignores unsupported SPR writes. */
	return true;
}

/* 31.371 mftb/mftbu rD — move from time base */
bool jit_op_mftb(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t tbr = ((op >> 16) & 0x1F) | ((op >> 6) & 0x3E0);
	if (tbr != 268 && tbr != 269) return false;
	/* Match interpreter get_tb_ticks(): GuestTimebase(), ticks of TimebaseSpeed since start.
	 * Raw CNTVCT_EL0 has host-specific frequency/epoch and diverges from the
	 * emulated PPC timebase. TBR 268 is TBL (low 32), TBR 269 is TBU (high 32). */
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_get_tb_ticks);
	emit_blr(RTMP4); /* BLR x4 -> X0 ticks */
	if (tbr == 269)
		emit32(0xD360FC00 | (RTMP0 << 5) | RTMP0); /* LSR Xd,Xn,#32 */
	emit_store_gpr(RTMP0, rd);
	return true;
}

/* 31.1014 dcbz rA,rB — zero cache line (32 bytes) */
bool jit_op_dcbz(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	/* Use the same memory-layer primitive as the interpreter instead of raw host stores. */
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_dcbz);
	emit_blr(RTMP4); /* BLR dcbz(ea=w0) */
	return true;
}

/* Cache management — mostly NOPs (no emulated data-cache hierarchy). */
/* 31.54 dcbst — data cache block store
 * 31.86 dcbf  — data cache block flush
 * 31.246 dcbt  — data cache block touch (prefetch hint)
 * 31.278 dcbtst — data cache block touch for store */
bool jit_op_dcb_hint(uint32_t op, uint32_t pc) {
	return true;
}

/* 31.982 icbi rA,rB — instruction cache block invalidate */
bool jit_op_icbi(uint32_t op, uint32_t pc) {
	lazy_flush_cr0();
	ra_flush_all();
	/* Compute EA = (rA?GPR[rA]:0) + GPR[rB] into w0 and hand the
	 * line to the helper. It adds the line to the pending run, or
	 * invalidates the run first when the line does not follow on;
	 * that may drop this block, so the block ends here. */
	emit_load_gpr(RTMP0, PPC_RB(op));
	if (PPC_RA(op) != 0) {
		emit_load_gpr(RTMP1, PPC_RA(op));
		emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* ADD W0,W0,W1 */
	}
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_icbi);
	emit_blr(RTMP4); /* BLR icbi(ea=w0) */
	emit_load_imm32(RTMP0, (int32_t)(pc + 4));
	a64_str_w_imm(RTMP0, RSTATE, PPCR_PC);
	jit_exit_tag = JIT_EXIT_ICBI;
	emit_return_to_dispatch();
	return true;
}

/* Memory barriers — NOPs (single-threaded emulator) */
/* 31.598 sync  — synchronize
 * 31.854 eieio — enforce in-order execution of I/O */
bool jit_op_sync(uint32_t op, uint32_t pc) {
	return true;
}

/* 31.512 mcrxr crD — move XER[SO,OV,CA] to CR field, clear XER flags */
bool jit_op_mcrxr(uint32_t op, uint32_t pc) {
	uint32_t crd_f = (op >> 23) & 0x7;
	lazy_flush_cr0();
	/* Build nibble: bit3=SO, bit2=OV, bit1=CA, bit0=0 */
	emit32(0x39400000 | (PPCR_XER_SO << 10) | (RSTATE << 5) | RTMP0); /* LDRB so */
	emit_load_imm32(RTMP1, 3); emit32(0x1AC02000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* LSL #3 */
	emit32(0x39400000 | (PPCR_XER_OV << 10) | (RSTATE << 5) | RTMP1); /* LDRB ov */
	emit_load_imm32(RTMP2, 2); emit32(0x1AC02000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* LSL #2 */
	emit32(0x2A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* OR */
	emit32(0x39400000 | (PPCR_XER_CA << 10) | (RSTATE << 5) | RTMP1); /* LDRB ca */
	emit_load_imm32(RTMP2, 1); emit32(0x1AC02000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* LSL #1 */
	emit32(0x2A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* OR */
	/* RTMP0 = {SO,OV,CA,0} nibble. Insert into CR field */
	uint32_t dst_sh = (7 - crd_f) * 4;
	if (dst_sh) { emit_load_imm32(RTMP1, dst_sh); emit32(0x1AC02000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	lazy_flush_cr0();
	a64_ldr_w_imm(RTMP1, RSTATE, PPCR_CR);
	emit_load_imm32(RTMP2, ~(0xFU << dst_sh));
	emit32(0x0A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1);
	emit32(0x2A000000 | (RTMP0 << 16) | (RTMP1 << 5) | RTMP1);
	a64_str_w_imm(RTMP1, RSTATE, PPCR_CR);
	/* Clear XER SO/OV/CA */
	a64_movz(RTMP0, 0, 0);
	emit32(0x39000000 | (PPCR_XER_SO << 10) | (RSTATE << 5) | RTMP0);
	emit32(0x39000000 | (PPCR_XER_OV << 10) | (RSTATE << 5) | RTMP0);
	emit32(0x39000000 | (PPCR_XER_CA << 10) | (RSTATE << 5) | RTMP0);
	return true;
}

/* 31.83 mfmsr rD — match interpreter's simplified MSR value */
bool jit_op_mfmsr(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	emit_load_imm32(RTMP0, 0xf072);
	emit_store_gpr(RTMP0, rd);
	return true;
}

/* 31.310 eciwx rD,rA,rB — external control in word: NOP */
bool jit_op_eciwx(uint32_t op, uint32_t pc) {
	return true;
}

/* 31.438 ecowx rS,rA,rB — external control out word: NOP */
bool jit_op_ecowx(uint32_t op, uint32_t pc) {
	return true;
}

/* 31.822 dss — data stream stop: NOP */
bool jit_op_dss(uint32_t op, uint32_t pc) {
	return true;
}

/* 31.342 dst — data stream touch: NOP */
bool jit_op_dst(uint32_t op, uint32_t pc) {
	return true;
}

/* 31.374 dstst — data stream touch for store: NOP */
bool jit_op_dstst(uint32_t op, uint32_t pc) {
	return true;
}

/* 19.150 isync */
bool jit_op_isync(uint32_t op, uint32_t pc) {
	/* icbi, compiled or not, gathers its lines, and isync
	 * invalidates them.
	 * None pending: isync does nothing and the block goes on.
	 * Some: flush them and return to the dispatcher, as icbi
	 * does, since the flush may drop this block or its chains.
	 * That exit leaves the block before its end, so an FPRF
	 * update before the isync must stay. */
	jit_fp_record_barrier();
	lazy_flush_cr0();
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_pending_icbi());
	emit32(0xA9400000 | (RTMP1 << 10) | (RTMP4 << 5) | RTMP0); /* LDP X0, X1, [X4] */
	emit32(0xEB00001F | (RTMP1 << 16) | (RTMP0 << 5));         /* CMP X0, X1 */
	uint32_t *none_pending = jit_code_ptr;
	emit32(0);                                                 /* B.EQ none_pending */
	ra_flush_all();
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_isync);
	emit_blr(RTMP4);                         /* BLR isync() */
	emit_load_imm32(RTMP0, (int32_t)(pc + 4));
	a64_str_w_imm(RTMP0, RSTATE, PPCR_PC);
	jit_exit_tag = JIT_EXIT_ISYNC;
	emit_return_to_dispatch();
	patch_cond_to_here(none_pending, 0x0);                     /* EQ */
	return true;
}

#endif /* __aarch64__ */
