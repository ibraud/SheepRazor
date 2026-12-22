/*
 *  a64-jit-branch.cpp — the AArch64 JIT: branches
 *
 *  Part of SheepRazor's AArch64 JIT, which began as ppc-jit.cpp, written by
 *  Rui Carmo (https://github.com/rcarmo/macemu-jit, at ba4a541f), GNU GPL,
 *  version 2 or later. Changes for SheepRazor Copyright (C) 2026 Isaac
 *  Braud; a64-jit.cpp lists them.
 */

#ifdef __aarch64__

#include "a64-jit-internal.h"

/* Emit: if lk=1, save pc+4 to PPCR_LR (bcl / bctrl / blrl semantics) */
static void emit_save_lr_if_link(uint32_t cur_pc, bool lk) {
	if (!lk) return;
	emit_load_imm32(RTMP0, (int32_t)(cur_pc + 4));
	a64_str_w_imm(RTMP0, RSTATE, PPCR_LR);
}

/* ---- Branches ---- */

/* 16 bc/bdnz/bdz/beq/bne family */
bool jit_op_bc(uint32_t op, uint32_t pc) {
	uint32_t bo = (op >> 21) & 0x1F;
	uint32_t bi = (op >> 16) & 0x1F;
	int16_t bd = ((op & 0xFFFC) ^ 0x8000) - 0x8000;
	bool aa = (op >> 1) & 1;
	bool lk = op & 1;
	uint32_t target_pc = aa ? (uint32_t)(int32_t)bd : (pc + bd);

	/* PPC ISA BO field (5 bits, MSB-first):
	   BO[0] (0x10): 1=don't test condition
	   BO[1] (0x08): condition sense (branch if CR[BI]=BO[1])
	   BO[2] (0x04): 1=don't decrement/test CTR
	   BO[3] (0x02): CTR sense (0=CTR≠0, 1=CTR==0)
	   BO[4] (0x01): prediction hint */
	bool no_ctr_test = (bo & 0x04); /* BO[2]=1: skip CTR decrement+test */
	bool ctr_eq_zero = (bo & 0x02); /* BO[3]=1: branch if CTR==0 (bdz) */
	bool no_cond_test = (bo & 0x10); /* BO[0]=1: skip condition test */
	bool cond_bit_val = (bo & 0x08); /* BO[1]=1: branch if CR[BI]=1 */

	/* bcl supported: lk=1 saves pc+4 to LR before branching */

	if (!no_ctr_test && no_cond_test) {
		/* bdnz or bdz (CTR-only, no condition test). Pending CR0 is
		 * built before the paths split: built on the taken path only,
		 * the not-taken exit would leave CR0 as it was before the block's
		 * record form. */
		lazy_flush_cr0();
		emit_save_lr_if_link(pc, lk);
		a64_ldr_w_imm(RTMP0, RSTATE, PPCR_CTR);
		emit32(0x51000400 | (RTMP0 << 5) | RTMP0); /* SUB Wd, Wn, #1 */
		a64_str_w_imm(RTMP0, RSTATE, PPCR_CTR);

		if (!ctr_eq_zero) {
			/* bdnz: branch if CTR != 0. Always return to dispatcher for
			 * conditional edges so pending interrupts are observed between
			 * loop iterations, matching interpreter block boundaries. */
			/* Not taken: CBZ skips to after epilogue */
			uint32_t *skip_loc = jit_code_ptr;
			emit32(0); /* placeholder CBZ */
			lazy_flush_cr0();
			emit_epilogue_with_pc(target_pc); /* taken path */
			/* Patch skip to the explicit not-taken epilogue. */
			int32_t skip_off = (int32_t)((uint8_t *)jit_code_ptr - (uint8_t *)skip_loc);
			*skip_loc = 0x34000000 | (((skip_off >> 2) & 0x7FFFF) << 5) | RTMP0;
			lazy_flush_cr0();
			emit_epilogue_with_pc(pc + 4); /* not-taken path */
			return true;
		} else {
			/* bdz: branch if CTR == 0. Return to dispatcher for both paths. */
			/* Not taken: CBNZ skips to the explicit fall-through epilogue. */
			uint32_t *skip_loc = jit_code_ptr;
			emit32(0); /* placeholder CBNZ */
			lazy_flush_cr0();
			emit_epilogue_with_pc(target_pc); /* taken path */
			int32_t skip_off = (int32_t)((uint8_t *)jit_code_ptr - (uint8_t *)skip_loc);
			*skip_loc = 0x35000000 | (((skip_off >> 2) & 0x7FFFF) << 5) | RTMP0;
			lazy_flush_cr0();
			emit_epilogue_with_pc(pc + 4); /* not-taken path */
			return true;
		}
	}

	if (no_ctr_test && !no_cond_test) {
		/* Pure conditional branch: test CR[BI] only, no CTR */
		uint32_t bit_pos = 31 - bi;
		emit_save_lr_if_link(pc, lk);
		lazy_flush_cr0();
		a64_ldr_w_imm(RTMP0, RSTATE, PPCR_CR);
		if (bit_pos) {
			emit_load_imm32(RTMP1, bit_pos);
			emit32(0x1AC02400 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* LSR */
		}
		emit32(0x12000000 | (RTMP0 << 5) | RTMP0); /* AND #1 */
		/* BO[3] (bit 1 of BO): 1=branch if set, 0=branch if clear */
		bool branch_if_set = cond_bit_val;
		/* Return to dispatcher for conditional branch targets, including
		 * intra-block targets, so interrupt/special-flag timing matches
		 * interpreter block execution. */
		if (branch_if_set) {
			uint32_t *skip_loc = jit_code_ptr;
			emit32(0); /* placeholder CBZ */
			lazy_flush_cr0();
			emit_epilogue_with_pc(target_pc); /* taken path */
			/* Not-taken path: PC = pc + 4 */
			int32_t skip_off = (int32_t)((uint8_t *)jit_code_ptr - (uint8_t *)skip_loc);
			*skip_loc = 0x34000000 | (((skip_off >> 2) & 0x7FFFF) << 5) | RTMP0;
			lazy_flush_cr0();
			emit_epilogue_with_pc(pc + 4); /* not-taken path */
		} else {
			uint32_t *skip_loc = jit_code_ptr;
			emit32(0); /* placeholder CBNZ */
			lazy_flush_cr0();
			emit_epilogue_with_pc(target_pc); /* taken path */
			/* Not-taken path: PC = pc + 4 */
			int32_t skip_off = (int32_t)((uint8_t *)jit_code_ptr - (uint8_t *)skip_loc);
			*skip_loc = 0x35000000 | (((skip_off >> 2) & 0x7FFFF) << 5) | RTMP0;
			lazy_flush_cr0();
			emit_epilogue_with_pc(pc + 4); /* not-taken path */
		}
		return true;
	}

	if (no_ctr_test && no_cond_test) {
		/* Unconditional: BO=1x1xx → always branch */
		emit_save_lr_if_link(pc, lk);
		lazy_flush_cr0();
		emit_epilogue_with_pc(target_pc);
		return true;
	}

	if (!no_ctr_test && !no_cond_test) {
		/* Decrement CTR AND test condition — branch only if BOTH pass */
		/* bcl not yet implemented for this BO combo — fall to interpreter */
		if (lk) return false;

		/* Pending CR0 first: building it uses RTMP0-2, and RTMP0 holds
		 * the CTR test from here on */
		lazy_flush_cr0();

		/* Decrement CTR */
		a64_ldr_w_imm(RTMP0, RSTATE, PPCR_CTR);
		emit32(0x51000400 | (RTMP0 << 5) | RTMP0); /* SUB Wd, Wn, #1 */
		a64_str_w_imm(RTMP0, RSTATE, PPCR_CTR);

		/* Compute ctr_ok: 1 if CTR passes test, 0 otherwise */
		emit32(0x7100001F | (RTMP0 << 5)); /* CMP Wn, #0 */
		if (ctr_eq_zero)
			emit32(0x1A9F17E0 | RTMP0); /* CSET RTMP0, EQ */
		else
			emit32(0x1A9F07E0 | RTMP0); /* CSET RTMP0, NE */

		/* Compute cond_ok: extract CR[BI], match against BO[1] */
		uint32_t bit_pos = 31 - bi;
		lazy_flush_cr0();
		a64_ldr_w_imm(RTMP1, RSTATE, PPCR_CR);
		if (bit_pos) { emit_load_imm32(RTMP2, bit_pos); emit32(0x1AC02400 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); }
		emit32(0x12000000 | (RTMP1 << 5) | RTMP1); /* AND #1 */
		if (!cond_bit_val) {
			/* Invert: branch if CR[BI]=0 */
			emit_load_imm32(RTMP2, 1);
			emit32(0x4A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* EOR #1 */
		}

		/* Branch if ctr_ok AND cond_ok */
		emit32(0x0A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* AND */
		uint32_t *skip_loc = jit_code_ptr;
		emit32(0); /* placeholder CBZ */
		lazy_flush_cr0();
		emit_epilogue_with_pc(target_pc); /* taken */
		int32_t skip_off = (int32_t)((uint8_t *)jit_code_ptr - (uint8_t *)skip_loc);
		*skip_loc = 0x34000000 | (((skip_off >> 2) & 0x7FFFF) << 5) | RTMP0;
		lazy_flush_cr0();
		emit_epilogue_with_pc(pc + 4); /* not taken */
		return true;
	}

	return false; /* unhandled BO pattern */
}

/* 18 b/bl (unconditional branch) */
bool jit_op_b(uint32_t op, uint32_t pc) {
	int32_t li = ((op & 0x03FFFFFC) ^ 0x02000000) - 0x02000000;
	bool lk = op & 1;
	bool aa = op & 2;
	uint32_t target = aa ? (uint32_t)li : (pc + li);
	/* Branch target is an address, not an opcode. Do not reject addresses
	 * based on their high bits; if the target contains a SheepShaver opcode-6
	 * instruction, the direct JIT handles it explicitly. */
	if (lk) {
		emit_load_imm32(RTMP0, (int32_t)(pc + 4));
		a64_str_w_imm(RTMP0, RSTATE, PPCR_LR);
	}
	lazy_flush_cr0();
	emit_epilogue_with_pc(target);
	return true;
}

/* 19.16 bclr — branch conditional to LR */
bool jit_op_bclr(uint32_t op, uint32_t pc) {
	uint32_t bo = (op >> 21) & 0x1F;
	uint32_t bi = (op >> 16) & 0x1F;
	bool lk = op & 1;
	bool no_ctr_test = (bo & 0x04);   /* BO[2]=1: skip CTR decrement+test */
	bool ctr_eq_zero = (bo & 0x02);   /* BO[3]=1: branch if CTR==0 */
	bool no_cond_test = (bo & 0x10);  /* BO[0]=1: skip condition test */
	bool cond_bit_val = (bo & 0x08);  /* BO[1]=1: branch if CR[BI]=1 */

	/* Materialize pending CR0 before reading LR; CR materialization uses
	 * temporary registers and must not corrupt the saved branch target. */
	lazy_flush_cr0();

	/* bclrl/bdnzlr branches to the old LR, then optional LK writes LR=pc+4. */
	a64_ldr_w_imm(RTMP2, RSTATE, PPCR_LR); /* taken target = old LR */
	emit_clear_branch_target_low_bits(RTMP2);
	if (lk) { emit_load_imm32(RTMP1, (int32_t)(pc + 4)); a64_str_w_imm(RTMP1, RSTATE, PPCR_LR); }

	/* RTMP0 = branch decision (1=taken, 0=fall through). */
	a64_movz(RTMP0, 1, 0);

	if (!no_ctr_test) {
		a64_ldr_w_imm(RTMP0, RSTATE, PPCR_CTR);
		emit32(0x51000400 | (RTMP0 << 5) | RTMP0); /* SUB Wd, Wn, #1 */
		a64_str_w_imm(RTMP0, RSTATE, PPCR_CTR);
		emit32(0x7100001F | (RTMP0 << 5)); /* CMP Wn, #0 */
		if (ctr_eq_zero)
			emit32(0x1A9F17E0 | RTMP0); /* CSET RTMP0, EQ */
		else
			emit32(0x1A9F07E0 | RTMP0); /* CSET RTMP0, NE */
	}

	if (!no_cond_test) {
		uint32_t bit_pos = 31 - bi;
		lazy_flush_cr0();
		a64_ldr_w_imm(RTMP1, RSTATE, PPCR_CR);
		if (bit_pos) {
			emit_load_imm32(RTMP3, bit_pos);
			emit32(0x1AC02400 | (RTMP3 << 16) | (RTMP1 << 5) | RTMP1); /* LSR */
		}
		emit32(0x12000000 | (RTMP1 << 5) | RTMP1); /* AND #1 */
		if (!cond_bit_val) {
			emit_load_imm32(RTMP3, 1);
			emit32(0x4A000000 | (RTMP3 << 16) | (RTMP1 << 5) | RTMP1); /* EOR #1 */
		}
		if (!no_ctr_test)
			emit32(0x0A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* AND ctr_ok & cond_ok */
		else
			a64_mov_reg(RTMP0, RTMP1);
	}

	emit_load_imm32(RTMP1, (int32_t)(pc + 4)); /* not-taken target */
	emit32(0x7100001F | (RTMP0 << 5)); /* CMP branch decision, #0 */
	/* RTMP1 = decision ? old_LR : pc+4 */
	emit32(0x1A800000 | (RTMP1 << 16) | (0x1 << 12) | (RTMP2 << 5) | RTMP1); /* CSEL NE */
	/* In SheepShaver ignore-invalid-access mode, a null indirect branch target
	 * from threaded ROM glue acts like an ignored helper call. Continue with
	 * the not-taken target instead of returning an unmapped PC to GATE3. */
	emit_load_imm32(RTMP3, (int32_t)(pc + 4));
	emit_cmp_w_imm(RTMP1, 0);
	emit32(0x1A800000 | (RTMP1 << 16) | (0x0 << 12) | (RTMP3 << 5) | RTMP1); /* CSEL EQ fallback */
	a64_str_w_imm(RTMP1, RSTATE, PPCR_PC);
	lazy_flush_cr0();
	ra_flush_all();
	emit_indirect_exit();
	return true;
}

/* 19.528 bcctr — branch conditional to CTR */
bool jit_op_bcctr(uint32_t op, uint32_t pc) {
	uint32_t bo = (op >> 21) & 0x1F;
	uint32_t bi = (op >> 16) & 0x1F;
	bool lk = op & 1;
	if (!(bo & 0x04))
		return false; /* interpreter decrements/tests CTR for these BO forms; target is CTR too */
	if ((bo & 0x14) == 0x14) { /* unconditional bctr */
		if (lk) { emit_load_imm32(RTMP0, (int32_t)(pc + 4)); a64_str_w_imm(RTMP0, RSTATE, PPCR_LR); }
		a64_ldr_w_imm(RTMP0, RSTATE, PPCR_CTR);
		emit_clear_branch_target_low_bits(RTMP0);
		emit_load_imm32(RTMP1, (int32_t)(pc + 4));
		emit_cmp_w_imm(RTMP0, 0);
		emit32(0x1A800000 | (RTMP0 << 16) | (0x0 << 12) | (RTMP1 << 5) | RTMP0); /* CSEL EQ fallback */
		a64_str_w_imm(RTMP0, RSTATE, PPCR_PC);
		lazy_flush_cr0();
		ra_flush_all();
		emit_indirect_exit();
		return true;
	}
	/* Conditional bcctr: test CR[BI] */
	{
		uint32_t bit_pos = 31 - bi;
		lazy_flush_cr0();
		a64_ldr_w_imm(RTMP0, RSTATE, PPCR_CR);
		if (bit_pos) { emit_load_imm32(RTMP1, bit_pos); emit32(0x1AC02400 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
		emit32(0x12000000 | (RTMP0 << 5) | RTMP0);
		bool branch_if_true = (bo >> 3) & 1;
		if (lk) { emit_load_imm32(RTMP1, (int32_t)(pc + 4)); a64_str_w_imm(RTMP1, RSTATE, PPCR_LR); }
		a64_ldr_w_imm(RTMP1, RSTATE, PPCR_CTR);
		emit_clear_branch_target_low_bits(RTMP1);
		emit_load_imm32(RTMP2, (int32_t)(pc + 4));
		if (branch_if_true) {
			emit32(0x35000000 | (2 << 5) | RTMP0);
			a64_mov_reg(RTMP1, RTMP2);
		} else {
			emit32(0x34000000 | (2 << 5) | RTMP0);
			a64_mov_reg(RTMP1, RTMP2);
		}
		emit_cmp_w_imm(RTMP1, 0);
		emit32(0x1A800000 | (RTMP1 << 16) | (0x0 << 12) | (RTMP2 << 5) | RTMP1); /* CSEL EQ fallback */
		a64_str_w_imm(RTMP1, RSTATE, PPCR_PC);
		lazy_flush_cr0();
		ra_flush_all();
		emit_indirect_exit();
		return true;
	}
}

#endif /* __aarch64__ */
