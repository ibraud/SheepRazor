/*
 *  a64-jit-emit.cpp — the AArch64 JIT: emitters shared by the instructions: registers, immediates, CR0, XER, guest memory, exits
 *
 *  Part of SheepRazor's AArch64 JIT, which began as ppc-jit.cpp, written by
 *  Rui Carmo (https://github.com/rcarmo/macemu-jit, at ba4a541f), GNU GPL,
 *  version 2 or later. Changes for SheepRazor Copyright (C) 2026 Isaac
 *  Braud; a64-jit.cpp lists them.
 */

#ifdef __aarch64__

#include "a64-jit-internal.h"

/* Where the next instruction word goes (emit32) */
uint32_t *jit_code_ptr;

bool jit_vfp_saved;

/* Put the saved FPSR back on this path, which leaves the block or calls:
 * the state stays for the code after it */
static void emit_vfp_flags_put_back(void) {
	if (jit_vfp_saved)
		emit32(0xD51B4420 | RVFPSR);	/* MSR FPSR,X9 */
}
/* Put it back for the rest of the block */
void emit_vfp_flags_settle(void) {
	emit_vfp_flags_put_back();
	jit_vfp_saved = false;
}
/* BLR Xn. The callee may read or fold the FPSR, and need not keep x9:
 * the guest's FPSR goes in, and is saved again after. */
void emit_blr(int rn) {
	emit_vfp_flags_put_back();
	emit32(0xD63F0000 | (rn << 5));	/* BLR Xn */
	if (jit_vfp_saved)
		emit32(0xD53B4420 | RVFPSR);	/* MRS X9,FPSR */
}

/* STR Dt, [Xn, #imm] */
void emit_store_fpr(int fs, int fpr_num) {
	uint32_t off = PPCR_FPR(fpr_num);
	emit32(0xFD000000 | ((off / 8) << 10) | (RSTATE << 5) | fs);
}

/* ---- Register allocator ----
 * Maps PPC GPRs to ARM64 callee-saved registers x21–x28 (8 slots).
 * Eliminates redundant LDR/STR when the same GPR is used across
 * consecutive instructions within a block.
 */
#define RA_NUM_REGS  8
#define RA_FIRST_REG 21  /* x21 */

static int  ra_ppc_to_host[32];   /* PPC GPR → ARM64 reg, -1 = not cached */
static int  ra_host_to_ppc[RA_NUM_REGS]; /* ARM64 slot → PPC GPR, -1 = free */
static bool ra_dirty[RA_NUM_REGS];       /* true = cached value modified, needs writeback */
static int  ra_lru[RA_NUM_REGS];         /* access counter for LRU eviction */
static int  ra_clock = 0;                /* monotonic access counter */
bool ra_enabled = false;          /* enabled only for straight-line blocks */

/* SS_JIT_REGCACHE_BC=0, for bisecting: the register cache as it was
 * before 2026-12-25. A block with a bc in reach of the gate's scan
 * (block_allows_register_allocation()) gets no cache, and a guarded
 * load's slow path reads its old value through the cache
 * (emit_guarded_load_zero_invalid()). The emitted code is then that of
 * before, word for word. */
bool jit_regcache_bc_enabled(void) {
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("SS_JIT_REGCACHE_BC");
		on = !(e && e[0] == '0');
		if (!on) fprintf(stderr, "PPC-JIT-A64: SS_JIT_REGCACHE_BC off\n");
	}
	return on != 0;
}

void ra_reset(void) {
	for (int i = 0; i < 32; i++) ra_ppc_to_host[i] = -1;
	for (int i = 0; i < RA_NUM_REGS; i++) {
		ra_host_to_ppc[i] = -1;
		ra_dirty[i] = false;
		ra_lru[i] = 0;
	}
	ra_clock = 0;
}

/* Evict one slot: write back if dirty, mark free */
static void ra_evict(int slot) {
	int ppc = ra_host_to_ppc[slot];
	if (ppc >= 0) {
		if (ra_dirty[slot])
			a64_str_w_imm(RA_FIRST_REG + slot, RSTATE, PPCR_GPR(ppc));
		ra_ppc_to_host[ppc] = -1;
	}
	ra_host_to_ppc[slot] = -1;
	ra_dirty[slot] = false;
}

/* Find LRU slot to evict */
static int ra_find_lru(void) {
	int best = 0;
	for (int i = 1; i < RA_NUM_REGS; i++)
		if (ra_lru[i] < ra_lru[best]) best = i;
	return best;
}

/* Get ARM64 reg for reading PPC GPR n (loads from struct if not cached) */
int ra_load(int n) {
	int host = ra_ppc_to_host[n];
	if (host >= 0) {
		ra_lru[host - RA_FIRST_REG] = ++ra_clock;
		return host;
	}
	/* Not cached — load from struct and cache it */
	int slot = -1;
	for (int i = 0; i < RA_NUM_REGS; i++) {
		if (ra_host_to_ppc[i] < 0) { slot = i; break; }
	}
	if (slot < 0) {
		slot = ra_find_lru();
		ra_evict(slot);
	}
	host = RA_FIRST_REG + slot;
	a64_ldr_w_imm(host, RSTATE, PPCR_GPR(n));
	ra_ppc_to_host[n] = host;
	ra_host_to_ppc[slot] = n;
	ra_dirty[slot] = false;
	ra_lru[slot] = ++ra_clock;
	return host;
}

/* Get ARM64 reg for writing PPC GPR n (marks dirty, allocates if needed) */
int ra_store(int n) {
	int host = ra_ppc_to_host[n];
	if (host >= 0) {
		int slot = host - RA_FIRST_REG;
		ra_dirty[slot] = true;
		ra_lru[slot] = ++ra_clock;
		return host;
	}
	/* Allocate — same as load but don't bother loading old value */
	int slot = -1;
	for (int i = 0; i < RA_NUM_REGS; i++) {
		if (ra_host_to_ppc[i] < 0) { slot = i; break; }
	}
	if (slot < 0) {
		slot = ra_find_lru();
		ra_evict(slot);
	}
	host = RA_FIRST_REG + slot;
	ra_ppc_to_host[n] = host;
	ra_host_to_ppc[slot] = n;
	ra_dirty[slot] = true;
	ra_lru[slot] = ++ra_clock;
	return host;
}

/* Flush all dirty cached regs back to struct (call at block exit) */
void ra_flush_all(void) {
	for (int i = 0; i < RA_NUM_REGS; i++) {
		if (ra_host_to_ppc[i] >= 0 && ra_dirty[i])
			a64_str_w_imm(RA_FIRST_REG + i, RSTATE, PPCR_GPR(ra_host_to_ppc[i]));
	}
}

void emit_load_gpr(int rd, int n) {
	if (ra_enabled) {
		int host = ra_load(n);
		if (rd != host) a64_mov_w_reg(rd, host);
		return;
	}
	a64_ldr_w_imm(rd, RSTATE, PPCR_GPR(n));
}

void emit_store_gpr(int rs, int n) {
	if (ra_enabled) {
		int host = ra_store(n);
		if (rs != host) a64_mov_w_reg(host, rs);
		return;
	}
	a64_str_w_imm(rs, RSTATE, PPCR_GPR(n));
}

/* Load a 64-bit immediate into a 64-bit register (MOVZ + up to 3 MOVK) */
void emit_load_imm64(int rd, uint64_t imm) {
	uint16_t p[4];
	for (int i = 0; i < 4; i++) p[i] = (imm >> (i * 16)) & 0xFFFF;
	int first = 0;
	for (int i = 0; i < 4; i++) { if (p[i]) { first = i; break; } }
	a64_movz(rd, p[first], first);
	for (int i = 0; i < 4; i++)
		if (i != first && p[i]) a64_movk(rd, p[i], i);
}

void emit_load_imm32(int rd, int32_t imm) {
	uint32_t u = (uint32_t)imm;
	uint16_t lo = u & 0xFFFF;
	uint16_t hi = (u >> 16) & 0xFFFF;
	if (imm >= 0 && imm < 65536) {
		a64_movz(rd, lo, 0);
	} else if (imm < 0 && imm >= -65536) {
		emit32(0x12800000 | ((uint32_t)(uint16_t)(~u) << 5) | rd); /* MOVN Wd, #~u */
	} else {
		a64_movz(rd, lo, 0);
		if (hi) a64_movk(rd, hi, 1);
	}
}

/* Update CR0 based on a 32-bit result in ARM64 register 'rd'.
   CR0: bit31=LT(negative), bit30=GT(positive nonzero), bit29=EQ(zero), bit28=SO(from XER) */
/* Read XER[SO] (byte at offset PPCR_XER_SO) into register rd as 0 or 1 */
static void emit_read_xer_so(int rd) {
	emit32(0x39400000 | (PPCR_XER_SO << 10) | (RSTATE << 5) | rd); /* LDRB Wt, [Xn, #off] */
}

/* Merge XER[SO] into a CR field nibble in reg (at bit 0 position) */
void emit_or_xer_so_into_cr_nibble(int reg) {
	int tmp = (reg == RTMP0) ? RTMP1 : RTMP0;
	emit_read_xer_so(tmp);
	a64_orr_w(reg, reg, tmp); /* ORR Wd, Wreg, Wtmp */
}

static int cr_word_reg = -1;	/* see jit_cr_word_reg */
static uint32_t *cr_word_end;

/* SS_JIT_SHORT_CR=0 builds a compare's CR field, and a pending CR0, as
 * before 2026-12-25, word for word: for bisecting. */
bool jit_short_cr_enabled(void) {
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("SS_JIT_SHORT_CR");
		on = !(e && e[0] == '0');
		if (!on) fprintf(stderr, "PPC-JIT-A64: SS_JIT_SHORT_CR off\n");
	}
	return on != 0;
}

/* CR field crf (0 to 7) from the flags of a compare just made: LT, GT and
 * EQ from the flags, signed or unsigned, SO from XER. 9 words, and only
 * RTMP0 to RTMP2, as lazy_flush_cr0's callers expect.
 *   CSET   w0, NE           w0 = 0 equal, 1 not
 *   CSINC  w0, w0, w0, GE   (HS unsigned) 0 equal, 1 greater, 2 less
 *   LDR    w1, CR
 *   LDRB   w2, XER.SO
 *   BFI    w1, w2, #s, #4   the field is 000 SO
 *   MOVZ   w2, #(2 << s)    EQ's bit; GT's is the next up, LT's the one after
 *   LSLV   w2, w2, w0
 *   ORR    w1, w1, w2
 *   STR    w1, CR */
void emit_cr_field_from_flags(int crf, bool is_signed) {
	unsigned shift = (7 - crf) * 4;
	uint32_t eq = 2u << shift;
	a64_cset_w(RTMP0, A64_CC_NE);
	a64_csinc_w(RTMP0, RTMP0, RTMP0, is_signed ? A64_CC_GE : A64_CC_CS);
	a64_ldr_w_imm(RTMP1, RSTATE, PPCR_CR);
	emit_read_xer_so(RTMP2);
	a64_bfi_w(RTMP1, RTMP2, shift, 4);
	if (eq >> 16)
		a64_movz(RTMP2, eq >> 16, 1);
	else
		a64_movz(RTMP2, eq, 0);
	a64_lslv_w(RTMP2, RTMP2, RTMP0);
	a64_orr_w(RTMP1, RTMP1, RTMP2);
	a64_str_w_imm(RTMP1, RSTATE, PPCR_CR);
	cr_word_reg = RTMP1;
	cr_word_end = jit_code_ptr;
}

/* SS_JIT_CR_BIT_TEST=0 tests a conditional branch's CR bit as before
 * 2026-12-26, word for word: for bisecting. */
bool jit_cr_bit_test_enabled(void) {
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("SS_JIT_CR_BIT_TEST");
		on = !(e && e[0] == '0');
		if (!on) fprintf(stderr, "PPC-JIT-A64: SS_JIT_CR_BIT_TEST off\n");
	}
	return on != 0;
}

/* The register that holds the whole CR word, as stored, when the code
 * emitted last was emit_cr_field_from_flags; else -1. A branch straight
 * after a compare tests its bit there and need not load the word again.
 * Only a path through the build can reach that point: the build has no
 * branches, nothing is emitted between it and the test, and a block's
 * state is forgotten at its start. Other ways into the middle of a block
 * are forward branches resolved to the current point, which forget it
 * (patch_bcond, and the vector unit's CBZ and TBZ patches), and a stub's
 * or fix-up's way back (jit_fp_stubs, jit_nan_fixups, and a stub's zero
 * join): a point some such way returns to is refused. */
int jit_cr_word_reg(void) {
	if (cr_word_reg < 0 || cr_word_end != jit_code_ptr)
		return -1;
	for (int i = 0; i < jit_n_fp_stubs; i++)
		if (jit_fp_stubs[i].back == jit_code_ptr || jit_fp_stubs[i].zero_join == jit_code_ptr)
			return -1;
	for (int i = 0; i < jit_n_nan_fixups; i++)
		if (jit_nan_fixups[i].back == jit_code_ptr)
			return -1;
	return cr_word_reg;
}

void jit_cr_word_forget(void) {
	cr_word_reg = -1;
	cr_word_end = NULL;
}

void patch_bcond(uint32_t *loc, uint8_t cond, uint32_t *target) {
	int32_t off = (int32_t)((uint8_t *)target - (uint8_t *)loc);
	*loc = 0x54000000 | (((off >> 2) & 0x7FFFF) << 5) | (cond & 0xF);
	if (target == jit_code_ptr)	/* a way in that skips a CR build just made */
		jit_cr_word_forget();
}

void emit_cmp_w_imm(int rn, uint32_t imm) {
	emit32(0x7100001F | ((imm & 0xFFF) << 10) | (rn << 5)); /* CMP Wn,#imm */
}

/* X16 = host address of guest address 0 (MOVZ X16,#0x4000,LSL #32 for the
 * usual NATMEM_OFFSET). Nothing when guest and host addresses are the same. */
void emit_membase(void) {
	if (jit_membase)
		emit_load_imm64(RMEMBASE, jit_membase);
}

/* Register-offset load/store of guest address Wea: [X16, Wea, UXTW], or
 * [Xea] when guest and host addresses are the same. size: 1, 2, 4 or 8. */
void emit_guest_ldr(int size, int ea_reg, int rt) {
	if (!jit_membase) {
		emit32((size == 1 ? 0x39400000 : size == 2 ? 0x79400000 : size == 4 ? 0xB9400000 : 0xF9400000) | (ea_reg << 5) | rt);
		return;
	}
	emit32((size == 1 ? 0x38604800 : size == 2 ? 0x78604800 : size == 4 ? 0xB8604800 : 0xF8604800) | (ea_reg << 16) | (RMEMBASE << 5) | rt);
}

void emit_guest_str(int size, int ea_reg, int rt) {
	if (!jit_membase) {
		emit32((size == 1 ? 0x39000000 : size == 2 ? 0x79000000 : size == 4 ? 0xB9000000 : 0xF9000000) | (ea_reg << 5) | rt);
		return;
	}
	emit32((size == 1 ? 0x38204800 : size == 2 ? 0x78204800 : size == 4 ? 0xB8204800 : 0xF8204800) | (ea_reg << 16) | (RMEMBASE << 5) | rt);
}

void patch_cond_to_here(uint32_t *loc, uint8_t cond) {
	patch_bcond(loc, cond, jit_code_ptr);
}

static void emit_branch_if_ea_in_range_size(int ea_reg, uint32_t start, uint32_t size, uint32_t **valid_locs, int *valid_count) {
	if (size == 0)
		return;
	/* Unsigned range membership in a single compare:
	 *     (ea - start) <u size   <=>   ea in [start, start+size)
	 * If ea < start the subtraction wraps to a large unsigned value >= size, so the
	 * branch is not taken (correctly out of range). This replaces the previous
	 * two-compare/two-branch form (CMP ea,start / B.LO skip / CMP ea,end / B.LO valid),
	 * shrinking every guarded load/store's valid-check by ~2 insns and one branch per
	 * range with identical semantics. RTMP3/RTMP4 are free scratch here (callers pass
	 * ea in RTMP0 and the loaded/stored value in RTMP1). */
	int cmp_reg;
	if (start != 0) {
		emit_load_imm32(RTMP3, (int32_t)start);
		a64_sub_w(RTMP3, ea_reg, RTMP3); /* SUB W3,Wea,W3 = ea-start */
		cmp_reg = RTMP3;
	} else {
		cmp_reg = ea_reg; /* ea - 0 == ea */
	}
	emit_load_imm32(RTMP4, (int32_t)size);
	a64_subs_w(31, cmp_reg, RTMP4); /* CMP Wcmp,Wsize */
	valid_locs[(*valid_count)++] = jit_code_ptr; emit32(0); /* B.LO valid */
}

static void emit_branch_if_ea_in_range(int ea_reg, uint32_t start, uint32_t end_exclusive, uint32_t **valid_locs, int *valid_count) {
	if (end_exclusive <= start)
		return;
	emit_branch_if_ea_in_range_size(ea_reg, start, end_exclusive - start, valid_locs, valid_count);
}

void emit_direct_access_valid_check(int ea_reg, uint32_t access_size, bool allow_rom, bool store, uint32_t **valid_locs, int *valid_count) {
	/* RAM is by far the most frequently accessed region, so test it FIRST: the hot
	 * path then matches on the first comparison. Region order does not affect the
	 * valid/invalid outcome (membership is the union of all ranges), only how many
	 * comparisons execute before a hit, so this reordering is purely a speed win. */
	const uint32_t ram_start = RAMBase;
	if (RAMSize >= access_size)
		emit_branch_if_ea_in_range_size(ea_reg, ram_start, RAMSize - access_size + 1, valid_locs, valid_count);

	const uint32_t lowmem_end = 0x3000U >= access_size ? (0x3000U - access_size + 1) : 0;
	if (lowmem_end)
		emit_branch_if_ea_in_range(ea_reg, 0, lowmem_end, valid_locs, valid_count);

	/* The frame buffers. screen_base and the mode's size change as modes
	 * change, and compiled blocks keep their constants, so the frame buffer
	 * itself cannot be a range here. But every frame buffer lies in the
	 * reserved area after SheepMem, which is mapped read and write once for
	 * the emulator's life: that area is one fixed range, and the helper
	 * would write there too, since its pages are mapped. Tested third:
	 * a copy to the screen stores there for every word, and behind the
	 * six ranges below each such store ran some 30 instructions more. */
	{
		uint32_t rsv_start, rsv_size;
		if (sheepshaver_jit_reserved_range(&rsv_start, &rsv_size) && rsv_size >= access_size)
			emit_branch_if_ea_in_range_size(ea_reg, rsv_start, rsv_size - access_size + 1, valid_locs, valid_count);
	}

	if (allow_rom) {
		const uint32_t rom_start = ROMBase;
		const uint32_t rom_size = 0x500000U;
		if (rom_size >= access_size)
			emit_branch_if_ea_in_range_size(ea_reg, rom_start, rom_size - access_size + 1, valid_locs, valid_count);
		}

	const uint32_t sheep_base = SheepMem::Base();
	const uint32_t sheep_end = SheepMem::Data();
	if (sheep_end > sheep_base && sheep_end >= access_size) {
		if (store) {
			const uint32_t zp_start = SheepMem::ZeroPage();
			const uint32_t zp_end = zp_start + SheepMem::PageSize();
			if (zp_start > sheep_base && zp_start >= access_size)
				emit_branch_if_ea_in_range(ea_reg, sheep_base, zp_start - access_size + 1, valid_locs, valid_count);
			if (zp_end < sheep_end)
				emit_branch_if_ea_in_range(ea_reg, zp_end, sheep_end - access_size + 1, valid_locs, valid_count);
		} else {
			emit_branch_if_ea_in_range(ea_reg, sheep_base, sheep_end - access_size + 1, valid_locs, valid_count);
		}
	}

	/* KERNEL_DATA areas: KERNEL_DATA_BASE=0x68ffe000 and its alias
	 * KERNEL_DATA2_BASE=0x5fffe000, KERNEL_AREA_SIZE=0x2000 each.  These are
	 * shm-mapped 1:1 into the host address space (VMBaseDiff==0), exactly like
	 * RAM/ROM/SheepMem, so the inline LDR/STR using the guest EA as a host
	 * pointer is valid here too.  The nanokernel performs heavy D-form
	 * stw/lwz into this region during early kernel-data init (e.g.
	 * stw r13,1668(r1) at 0x18310278 with r1=0x68ffe000).  Without these
	 * ranges those stores were silently dropped (no-op) and the matching
	 * loads returned 0, so kernel-data-ready was never latched and boot
	 * stalled.  Indexed forms (stwx/lwzx) already went through the safe
	 * helper and handled this correctly; the D-form fast path did not. */
	{
		const uint32_t kd1_start = 0x68ffe000U;
		const uint32_t kd1_end   = 0x68ffe000U + 0x2000U;
		const uint32_t kd2_start = 0x5fffe000U;
		const uint32_t kd2_end   = 0x5fffe000U + 0x2000U;
		if (kd1_end >= access_size)
			emit_branch_if_ea_in_range(ea_reg, kd1_start, kd1_end - access_size + 1, valid_locs, valid_count);
		if (kd2_end >= access_size)
			emit_branch_if_ea_in_range(ea_reg, kd2_start, kd2_end - access_size + 1, valid_locs, valid_count);
	}

	const uint32_t highmem_valid_starts = (0x10000U >= access_size) ? (0x10000U - access_size + 1) : 0;
	if (highmem_valid_starts)
		emit_branch_if_ea_in_range_size(ea_reg, 0xFFFF0000U, highmem_valid_starts, valid_locs, valid_count);
}

/* A store into a line that holds compiled code branches to slow, whose
 * helper drops the blocks it overlaps (see ppc_jit_code_lines). Only the
 * line of the first byte is looked at, unless cross_size is given: then a
 * store of that many bytes that runs into the next line branches to slow
 * too. W3/W4 are free here, as in the range checks. */
void emit_code_line_check(int ea_reg, uint32_t *slow, uint32_t cross_size) {
	if (!jit_store_check_enabled())
		return;
	if (cross_size) {
		emit32(0x12001800 | (ea_reg << 5) | RTMP3);                          /* AND W3,Wea,#0x7F */
		emit_cmp_w_imm(RTMP3, 128 - cross_size);
		const int32_t back = (int32_t)(slow - jit_code_ptr);
		emit32(0x54000008 | (((uint32_t)back & 0x7FFFF) << 5));               /* B.HI slow */
	}
	emit32(0x53007C00 | (12 << 16) | (ea_reg << 5) | RTMP3);            /* LSR W3,Wea,#12 */
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)ppc_jit_code_lines);
	emit32(0xB8607800 | (RTMP3 << 16) | (RTMP4 << 5) | RTMP3);          /* LDR W3,[X4,X3,LSL #2] */
	emit32(0x34000000 | (4 << 5) | RTMP3);                               /* CBZ W3,.+16 */
	emit32(0x53007C00 | (7 << 16) | (ea_reg << 5) | RTMP4);             /* LSR W4,Wea,#7 */
	a64_lsrv_w(RTMP3, RTMP3, RTMP4);          /* LSR W3,W3,W4 (by bits 7-11 of ea) */
	const int32_t back = (int32_t)(slow - jit_code_ptr);
	emit32(0x37000000 | (((uint32_t)back & 0x3FFF) << 5) | RTMP3);      /* TBNZ W3,#0,slow */
}

/* lfs's result for a word in W1 that is a NaN, into D0: the word's bits, widened, as the interpreter's
 * fp_load_single_convert does (FCVT would quiet a signalling NaN, and set
 * FPSR.IOC). Clobbers x2 and x3. */
void emit_load_single_special(void) {
	emit32(0xD3400000 | (35 << 16) | (22 << 10) | (RTMP1 << 5) | RTMP2);     /* UBFIZ X2,X1,#29,#23 */
	emit32(0xB2400000 | (12 << 16) | (10 << 10) | (RTMP2 << 5) | RTMP2);     /* ORR X2,X2,#0x7FF0000000000000 */
	emit32(0x53007C00 | (31 << 16) | (RTMP1 << 5) | RTMP3);                  /* LSR W3,W1,#31 */
	emit32(0xAA000000 | (RTMP3 << 16) | (63 << 10) | (RTMP2 << 5) | RTMP2);  /* ORR X2,X2,X3,LSL #63 */
	emit32(0x9E670000 | (RTMP2 << 5) | 0);                                   /* FMOV D0,X2 */
}

/* Load 128-bit vector register into ARM64 Q register (NEON) */
void emit_load_vr(int qd, int vr_num) {
	uint32_t off = PPCR_VR(vr_num);
	/* LDR Qt, [Xn, #imm] — 128-bit vector load, unsigned offset scaled by 16 */
	emit32(0x3DC00000 | ((off / 16) << 10) | (RSTATE << 5) | qd);
}

/* The VRs last written in this block by a vector floating-point
 * instruction, which leaves no denormal in them when VSCR[NJ] is set: they
 * need no flush as sources. Within a block NJ changes only at mtvscr,
 * which clears this, since every instruction not compiled ends the block
 * and a block runs straight from its entry. Cleared at the block's start
 * too, and a VR's bit by every store of it. */
uint32_t jit_vr_flushed;

/* Emit: store next_pc to regs->pc, epilogue, ret. With SS_JIT_STATS on,
 * first store jit_exit_tag's kind in jit_exit_now, with x15 and x17,
 * which nothing holds here. A chained exit's first word becomes a branch
 * to its target, so the store is made only when the exit returns; and
 * the saved FPSR goes back before that word (emit_exit_put_back). */
void emit_frame_pop_to_dispatch(void) {
	emit_vfp_flags_put_back();
	if (jit_stats_enabled()) {
		emit_load_imm64(17, (uint64_t)(uintptr_t)&jit_exit_now);
		emit32(0x52800000 | ((uint32_t)jit_exit_tag << 5) | 15); /* MOVZ W15, #tag */
		emit32(0xB9000000 | (17 << 5) | 15);                    /* STR W15, [X17] */
	}
	jit_exit_tag = JIT_EXIT_OTHER;
}
void emit_frame_pop(void) {
	a64_ldp_post(27, 28, A64_SP, 16);
	a64_ldp_post(25, 26, A64_SP, 16);
	a64_ldp_post(23, 24, A64_SP, 16);
	a64_ldp_post(21, 22, A64_SP, 16);
	a64_ldp_post(19, RSTATE, A64_SP, 16);
	a64_ldp_post(A64_FP, A64_LR, A64_SP, 16);
}
void emit_return_to_dispatch(void) {
	emit_frame_pop_to_dispatch();
	emit_frame_pop();
	a64_ret();
}

/* The exit of blr and bctr, once the target is in regs->pc and everything
 * is flushed. If the jump cache holds a block for the target and no flag
 * is up, go on in that block's chain entry, as a chained exit would:
 * the frame and RSTATE stay. Otherwise return to the dispatcher. The flags
 * are tested here as the dispatcher would test them, so code that loops
 * through indirect branches still takes interrupts. The target is read
 * back from regs->pc because the flushes may use the temporaries. */
static bool emit_exit_put_back(void);
void emit_indirect_exit(void) {
	const bool vfp_saved = emit_exit_put_back();
	if (jit_jump_cache_enabled()) {
		a64_ldr_w_imm(RTMP3, RSTATE, PPCR_SPCFLAGS);
		uint32_t *flags_up = jit_code_ptr;
		emit32(0);                                         /* CBNZ W3, miss */
		a64_ldr_w_imm(RTMP1, RSTATE, PPCR_PC);
		emit_load_imm64(RTMP2, (uint64_t)(uintptr_t)jit_jc);
		emit32(0x4A400000 | (RTMP1 << 16) | (JIT_JC_BITS << 10) | (RTMP1 << 5) | RTMP3);       /* EOR W3, W1, W1, LSR #JIT_JC_BITS */
		emit32(0x53000000 | (2 << 16) | ((2 + JIT_JC_BITS - 1) << 10) | (RTMP3 << 5) | RTMP3); /* UBFX W3, W3, #2, #JIT_JC_BITS: jit_jc_index() */
		emit32(0x8B000000 | (RTMP3 << 16) | (4 << 10) | (RTMP2 << 5) | RTMP2);                  /* ADD X2, X2, X3, LSL #4 */
		a64_ldr_w_imm(RTMP3, RTMP2, 0);                    /* LDR W3, [X2] (entry pc) */
		emit32(0x6B00001F | (RTMP1 << 16) | (RTMP3 << 5)); /* CMP W3, W1 */
		uint32_t *other_pc = jit_code_ptr;
		emit32(0);                                         /* B.NE miss */
		emit32(0xF9400000 | (1 << 10) | (RTMP2 << 5) | RTMP2); /* LDR X2, [X2, #8] (chain_code) */
		emit32(0xD61F0000 | (RTMP2 << 5));                 /* BR X2 */
		const int32_t off1 = (int32_t)((uint8_t *)jit_code_ptr - (uint8_t *)flags_up);
		const int32_t off2 = (int32_t)((uint8_t *)jit_code_ptr - (uint8_t *)other_pc);
		*flags_up = 0x35000000 | (((off1 >> 2) & 0x7FFFF) << 5) | RTMP3;
		*other_pc = 0x54000000 | (((off2 >> 2) & 0x7FFFF) << 5) | 0x1; /* NE */
	}
	jit_exit_tag = JIT_EXIT_INDIRECT;
	emit_return_to_dispatch();
	jit_vfp_saved = vfp_saved;
}

/* For an exit that may go on in another block without returning: the
 * saved FPSR goes back here, before the branch. The state is cleared
 * while the exit is emitted, so that it is not put back twice, and
 * returned, for the caller to set again: the path that does not take
 * the exit still has it. */
static bool emit_exit_put_back(void) {
	const bool vfp_saved = jit_vfp_saved;
	emit_vfp_flags_settle();
	return vfp_saved;
}

uint32_t jit_compiling_block_pc = 0; /* set at block compile start */

void emit_epilogue_with_pc(uint32_t next_pc) {
	const bool vfp_saved = emit_exit_put_back();
	/* Flush register allocator: write all dirty cached GPRs back to struct */
	ra_flush_all();
	emit_load_imm32(RTMP0, (int32_t)next_pc);
	a64_str_w_imm(RTMP0, RSTATE, PPCR_PC);
	/* A branch back (to this block's start or before it) closes a loop,
	 * and a loop chained through it would never come back to the
	 * dispatcher, which takes interrupts: a polling loop such as the
	 * nanokernel's idle loop (lwz/addi/stw/b .-) would spin for ever. So
	 * it first tests the flags as the dispatcher would, as blr and bctr do
	 * (emit_indirect_exit()), and returns while one is up. That test costs
	 * a load and a branch; returning costs a lookup in the dispatcher. */
	const bool backward = next_pc <= jit_compiling_block_pc;
	const bool allow_chain = backward ? jit_chain_back_enabled() : jit_chain_enabled();
	if (jit_exit_tag == JIT_EXIT_OTHER)
		jit_exit_tag = backward ? JIT_EXIT_BACKWARD : JIT_EXIT_DIRECT;
	/* The standard epilogue is always emitted. An exit that may chain is
	 * recorded as a site, and linked by replacing its first word with
	 * B <chain_code> of the target: now if the target is compiled (the
	 * chained block re-uses this block's frame and callee-saved registers),
	 * or when it is. Dropping the target puts the word back. A branch
	 * back's site is a NOP after the flag test, so the epilogue after it
	 * serves both the flag and the site. */
	uint32_t *site_loc;
	if (backward && allow_chain) {
		a64_ldr_w_imm(RTMP3, RSTATE, PPCR_SPCFLAGS);
		uint32_t *flags_up = jit_code_ptr;
		emit32(0);                                         /* CBNZ W3, epilogue */
		site_loc = jit_code_ptr;
		emit32(0xD503201F);                                /* NOP, or B chain_code */
		*flags_up = 0x35000000 | (2 << 5) | RTMP3;         /* CBNZ W3, .+8 */
	} else
		site_loc = jit_code_ptr;
	emit_return_to_dispatch();
	if (allow_chain) {
		const int s = jit_site_new(next_pc, site_loc);
		const struct jit_bc_entry *target = s >= 0 ? jit_bc_lookup(next_pc) : NULL;
		if (target)
			jit_site_link(&chain_site_pool[s], target->chain_code, false);
	}
	jit_vfp_saved = vfp_saved;
}

/* PPC indirect branch targets use the target address with the low two bits
 * ignored. Masking here keeps bclr/bcctr/blr in ISA-defined 4-byte alignment
 * without relying on any ROM- or address-specific rejection. */
void emit_clear_branch_target_low_bits(int reg) {
	emit_load_imm32(RTMP3, (int32_t)~3u);
	a64_and_w(reg, reg, RTMP3); /* AND Wreg,Wreg,Wmask */
}

/* ---- Lazy CR0 flags ----
 * Instead of materializing CR0 on every Rc=1 instruction (~15 ARM64 insns),
 * we defer the computation until CR0 is actually read (branch, mfcr) or
 * the block exits. The last Rc=1 result is kept as a CMP against zero in
 * the ARM64 NZCV flags register — we just remember that NZCV is valid.
 *
 * lazy_cr0_valid: true if ARM64 NZCV currently reflects the last Rc=1 result
 * lazy_cr0_reg: the ARM64 register that was CMP'd (needed for re-CMP after
 *               any instruction that clobbers NZCV)
 */
bool lazy_cr0_valid = false;
int  lazy_cr0_reg = -1;  /* ARM64 reg holding last Rc=1 result, -1 = none */

/* Materialize CR0 from current NZCV state (call only when lazy_cr0_valid) */
static void emit_materialize_cr0(void) {
	if (!lazy_cr0_valid) return;
	/* Re-CMP if needed — NZCV may have been clobbered by intervening insns.
	 * For safety, always re-CMP the saved register. */
	if (lazy_cr0_reg >= 0)
		a64_cmp_w_zero(lazy_cr0_reg); /* CMP Wn, #0 */

	/* After the CMP with 0, V is clear, so GE is !N as CR0.GT/LT want.
	 * Without that CMP the flags could carry an overflow: keep the long
	 * form, which reads N itself (no caller does that today). */
	if (jit_short_cr_enabled() && lazy_cr0_reg >= 0) {
		emit_cr_field_from_flags(0, true);
		lazy_cr0_valid = false;
		lazy_cr0_reg = -1;
		return;
	}

	/* Build CR0 nibble from ARM64 condition codes:
	 * CR0.LT = N, CR0.GT = !N && !Z, CR0.EQ = Z, CR0.SO = XER.SO */
	a64_movz(RTMP2, 0, 0);
	emit_load_imm32(RTMP0, 8); /* LT */
	emit_load_imm32(RTMP1, 4); /* GT */
	a64_csel_w(RTMP2, RTMP0, RTMP2, 0xB); /* CSEL RTMP2,RTMP0,RTMP2,LT */
	a64_csel_w(RTMP2, RTMP1, RTMP2, 0xC); /* CSEL RTMP2,RTMP1,RTMP2,GT */
	emit_load_imm32(RTMP0, 2); /* EQ */
	a64_csel_w(RTMP2, RTMP0, RTMP2, 0x0); /* CSEL RTMP2,RTMP0,RTMP2,EQ */
	emit_or_xer_so_into_cr_nibble(RTMP2);
	emit_load_imm32(RTMP0, 28);
	a64_lslv_w(RTMP2, RTMP2, RTMP0); /* LSL */
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_CR);
	emit_load_imm32(RTMP1, 0x0FFFFFFF);
	a64_and_w(RTMP0, RTMP0, RTMP1); /* AND clear CR0 */
	a64_orr_w(RTMP0, RTMP0, RTMP2); /* ORR merge */
	a64_str_w_imm(RTMP0, RSTATE, PPCR_CR);
	lazy_cr0_valid = false;
	lazy_cr0_reg = -1;
}

/* Ensure CR0 is materialized — call before branches testing CR0, mfcr, block exits */
void lazy_flush_cr0(void) {
	if (lazy_cr0_valid)
		emit_materialize_cr0();
}

#endif /* __aarch64__ */
