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

/* The two exits of a conditional branch, on the test in RTMP0: to taken_pc
 * when it is not zero (or, with taken_if_zero, when it is zero), else to
 * fall_pc. Both return to the dispatcher or chain: conditional edges,
 * including targets inside the block, leave it, so that pending interrupts
 * are seen between loop iterations as at the interpreter's block ends. */
static void emit_branch_exits(uint32_t taken_pc, uint32_t fall_pc, bool taken_if_zero) {
	uint32_t *skip_loc = jit_code_ptr;
	emit32(0); /* placeholder: CBZ or CBNZ to the not-taken exit */
	lazy_flush_cr0();
	emit_epilogue_with_pc(taken_pc);
	int32_t skip_off = (int32_t)((uint8_t *)jit_code_ptr - (uint8_t *)skip_loc);
	*skip_loc = (taken_if_zero ? 0x35000000 : 0x34000000) | (((skip_off >> 2) & 0x7FFFF) << 5) | RTMP0;
	lazy_flush_cr0();
	emit_epilogue_with_pc(fall_pc);
}

/* The two exits of a conditional branch whose tests are emitted already:
 * skips[0..n) are TBZ, TBNZ, CBZ or CBNZ words with no offset yet, each
 * going to the not-taken exit (fall_pc) when its test fails. The taken
 * exit between them is one epilogue (emit_epilogue_with_pc: the cached
 * registers, the PC, a chain site and the return, a few dozen words), far
 * inside TBZ's reach of 8191 words. */
static void emit_exits_after_skips(uint32_t taken_pc, uint32_t fall_pc, uint32_t **skips, int n) {
	lazy_flush_cr0();
	emit_epilogue_with_pc(taken_pc);
	for (int i = 0; i < n; i++) {
		const int32_t off = (int32_t)(jit_code_ptr - skips[i]);
		if ((*skips[i] & 0x7E000000) == 0x36000000) {	/* TBZ, TBNZ */
			if (off > 0x1FFF) {
				fprintf(stderr, "PPC-JIT-A64: a branch's exit is %d words away, past TBZ's reach\n", off);
				abort();
			}
			*skips[i] |= (uint32_t)(off & 0x3FFF) << 5;
		} else											/* CBZ, CBNZ */
			*skips[i] |= (uint32_t)(off & 0x7FFFF) << 5;
	}
	lazy_flush_cr0();
	emit_epilogue_with_pc(fall_pc);
}

/* The CR word in a register, for a bit test: where the compare just
 * before left it (jit_cr_word_reg), else loaded into rd. A pending CR0 is
 * built first. */
static int emit_cr_word(int rd) {
	lazy_flush_cr0();
	const int cr = jit_cr_word_reg();
	if (cr >= 0)
		return cr;
	a64_ldr_w_imm(rd, RSTATE, PPCR_CR);
	return rd;
}

/* A TBZ or TBNZ, offset to come, that leaves for the not-taken exit when
 * CR bit bi is not branch_if_set */
static uint32_t *emit_cr_bit_skip(int cr, uint32_t bi, bool branch_if_set) {
	uint32_t *at = jit_code_ptr;
	const int bit = 31 - bi;
	emit32(branch_if_set ? a64_enc_tbz_w(cr, bit, 0) : a64_enc_tbnz_w(cr, bit, 0));
	return at;
}

/* CTR = CTR - 1, left in RTMP0 */
static void emit_decrement_ctr(void) {
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_CTR);
	emit32(0x51000400 | (RTMP0 << 5) | RTMP0); /* SUB Wd, Wn, #1 */
	a64_str_w_imm(RTMP0, RSTATE, PPCR_CTR);
}

/* CR bit bi (0 is the most significant) into rd, as 0 or 1; scratch is used */
static void emit_cr_bit(int rd, int scratch, uint32_t bi) {
	uint32_t bit_pos = 31 - bi;
	lazy_flush_cr0();
	a64_ldr_w_imm(rd, RSTATE, PPCR_CR);
	if (bit_pos) {
		emit_load_imm32(scratch, bit_pos);
		a64_lsrv_w(rd, rd, scratch); /* LSR */
	}
	emit32(0x12000000 | (rd << 5) | rd); /* AND #1 */
}

/* bdnz or bdz (CTR-only, no condition test) */
static bool emit_bc_ctr(uint32_t pc, uint32_t target_pc, bool lk, bool ctr_eq_zero) {
	/* Pending CR0 is built before the paths split: built on the taken
	 * path only, the not-taken exit would leave CR0 as it was before the
	 * block's record form. */
	lazy_flush_cr0();
	emit_save_lr_if_link(pc, lk);
	emit_decrement_ctr();
	emit_branch_exits(target_pc, pc + 4, ctr_eq_zero);
	return true;
}

/* Pure conditional branch: test CR[BI] only, no CTR */
static bool emit_bc_cond(uint32_t pc, uint32_t target_pc, bool lk, uint32_t bi, bool branch_if_set) {
	if (jit_cr_bit_test_enabled()) {
		/* [LDR W1, CR] then TBZ or TBNZ: the CR word is read before
		 * LR is written, which only uses W0 */
		const int cr = emit_cr_word(RTMP1);
		emit_save_lr_if_link(pc, lk);
		uint32_t *skip = emit_cr_bit_skip(cr, bi, branch_if_set);
		emit_exits_after_skips(target_pc, pc + 4, &skip, 1);
		return true;
	}
	emit_save_lr_if_link(pc, lk);
	emit_cr_bit(RTMP0, RTMP1, bi);
	emit_branch_exits(target_pc, pc + 4, !branch_if_set);
	return true;
}

/* Decrement CTR AND test condition — branch only if BOTH pass */
static bool emit_bc_ctr_and_cond(uint32_t pc, uint32_t target_pc, uint32_t bi, bool ctr_eq_zero, bool branch_if_set) {
	/* Pending CR0 first: building it uses RTMP0-2, and RTMP0 holds
	 * the CTR test from here on */
	if (jit_cr_bit_test_enabled()) {
		/* [LDR W1, CR]; CTR - 1 in W0; CBZ or CBNZ W0 and TBZ or TBNZ
		 * W1, each to the not-taken exit */
		const int cr = emit_cr_word(RTMP1);
		emit_decrement_ctr();
		uint32_t *skips[2];
		skips[0] = jit_code_ptr;
		emit32((ctr_eq_zero ? 0x35000000 : 0x34000000) | RTMP0);	/* CBNZ (bdz) or CBZ (bdnz) */
		skips[1] = emit_cr_bit_skip(cr, bi, branch_if_set);
		emit_exits_after_skips(target_pc, pc + 4, skips, 2);
		return true;
	}
	lazy_flush_cr0();
	emit_decrement_ctr();

	/* Compute ctr_ok: 1 if CTR passes test, 0 otherwise */
	a64_cmp_w_zero(RTMP0); /* CMP Wn, #0 */
	if (ctr_eq_zero)
		emit32(0x1A9F17E0 | RTMP0); /* CSET RTMP0, EQ */
	else
		emit32(0x1A9F07E0 | RTMP0); /* CSET RTMP0, NE */

	/* Compute cond_ok: extract CR[BI], match against BO[1] */
	emit_cr_bit(RTMP1, RTMP2, bi);
	if (!branch_if_set) {
		/* Invert: branch if CR[BI]=0 */
		emit_load_imm32(RTMP2, 1);
		a64_eor_w(RTMP1, RTMP1, RTMP2); /* EOR #1 */
	}

	/* Branch if ctr_ok AND cond_ok */
	a64_and_w(RTMP0, RTMP0, RTMP1); /* AND */
	emit_branch_exits(target_pc, pc + 4, false);
	return true;
}

/* 16 bc/bdnz/bdz/beq/bne family */
bool jit_op_bc(uint32_t op, uint32_t pc) {
	uint32_t bo = (op >> 21) & 0x1F;
	uint32_t bi = (op >> 16) & 0x1F;
	int16_t bd = ((op & 0xFFFC) ^ 0x8000) - 0x8000;
	bool aa = (op >> 1) & 1;
	bool lk = op & 1;	/* bcl: pc + 4 goes to LR before branching */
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

	if (!no_ctr_test && no_cond_test)
		return emit_bc_ctr(pc, target_pc, lk, ctr_eq_zero);
	if (no_ctr_test && !no_cond_test)
		return emit_bc_cond(pc, target_pc, lk, bi, cond_bit_val);
	if (no_ctr_test && no_cond_test) {
		/* Unconditional: BO=1x1xx → always branch */
		emit_save_lr_if_link(pc, lk);
		lazy_flush_cr0();
		emit_epilogue_with_pc(target_pc);
		return true;
	}
	/* bcl not yet implemented for CTR with a condition — fall to interpreter */
	if (lk) return false;
	return emit_bc_ctr_and_cond(pc, target_pc, bi, ctr_eq_zero, cond_bit_val);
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

/* bclr's exit to the target in RTMP1 */
static bool emit_bclr_exit(uint32_t pc) {
	/* In SheepShaver ignore-invalid-access mode, a null indirect branch target
	 * from threaded ROM glue acts like an ignored helper call. Continue with
	 * the not-taken target instead of returning an unmapped PC to GATE3. */
	emit_load_imm32(RTMP3, (int32_t)(pc + 4));
	emit_cmp_w_imm(RTMP1, 0);
	a64_csel_w(RTMP1, RTMP3, RTMP1, 0x0); /* CSEL EQ fallback */
	a64_str_w_imm(RTMP1, RSTATE, PPCR_PC);
	lazy_flush_cr0();
	ra_flush_all();
	emit_indirect_exit();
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

	if (jit_cr_bit_test_enabled() && !no_cond_test && no_ctr_test) {
		/* beqlr and its kin: [LDR W1, CR]; TST W1, #bit; then LR and
		 * pc + 4, and CSEL on the TST's flags. Nothing between sets the
		 * flags: LDR, STR, MOVZ, MOVK and AND (not ANDS) */
		const int cr = emit_cr_word(RTMP1);
		a64_tst_w_bit(cr, 31 - bi);
		a64_ldr_w_imm(RTMP2, RSTATE, PPCR_LR); /* taken target = old LR */
		emit_clear_branch_target_low_bits(RTMP2);
		if (lk) { emit_load_imm32(RTMP1, (int32_t)(pc + 4)); a64_str_w_imm(RTMP1, RSTATE, PPCR_LR); }
		emit_load_imm32(RTMP1, (int32_t)(pc + 4)); /* not-taken target */
		/* RTMP1 = CR[bi] == BO[1] ? old_LR : pc+4 */
		a64_csel_w(RTMP1, RTMP2, RTMP1, cond_bit_val ? A64_CC_NE : A64_CC_EQ);
		return emit_bclr_exit(pc);
	}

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
		a64_cmp_w_zero(RTMP0); /* CMP Wn, #0 */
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
			a64_lsrv_w(RTMP1, RTMP1, RTMP3); /* LSR */
		}
		emit32(0x12000000 | (RTMP1 << 5) | RTMP1); /* AND #1 */
		if (!cond_bit_val) {
			emit_load_imm32(RTMP3, 1);
			a64_eor_w(RTMP1, RTMP1, RTMP3); /* EOR #1 */
		}
		if (!no_ctr_test)
			a64_and_w(RTMP0, RTMP0, RTMP1); /* AND ctr_ok & cond_ok */
		else
			a64_mov_reg(RTMP0, RTMP1);
	}

	emit_load_imm32(RTMP1, (int32_t)(pc + 4)); /* not-taken target */
	a64_cmp_w_zero(RTMP0); /* CMP branch decision, #0 */
	/* RTMP1 = decision ? old_LR : pc+4 */
	a64_csel_w(RTMP1, RTMP2, RTMP1, 0x1); /* CSEL NE */
	return emit_bclr_exit(pc);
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
		a64_csel_w(RTMP0, RTMP1, RTMP0, 0x0); /* CSEL EQ fallback */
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
		if (bit_pos) { emit_load_imm32(RTMP1, bit_pos); a64_lsrv_w(RTMP0, RTMP0, RTMP1); }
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
		a64_csel_w(RTMP1, RTMP2, RTMP1, 0x0); /* CSEL EQ fallback */
		a64_str_w_imm(RTMP1, RSTATE, PPCR_PC);
		lazy_flush_cr0();
		ra_flush_all();
		emit_indirect_exit();
		return true;
	}
}

#endif /* __aarch64__ */
