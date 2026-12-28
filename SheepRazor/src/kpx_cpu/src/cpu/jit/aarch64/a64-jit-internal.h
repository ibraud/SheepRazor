/*
 *  a64-jit-internal.h — what the AArch64 JIT's source files share
 *
 *  Only for the a64-jit*.cpp files. The CPU's interface is ppc-jit.h.
 *  The files, each using only those before it:
 *    a64-jit-stats.cpp   counts and reports (SS_JIT_STATS)
 *    a64-jit-blocks.cpp  the compiled blocks, their chains and caches
 *    a64-jit-emit.cpp    emitters the instructions share
 *    a64-jit-fpsupport.cpp  what the FP and AltiVec emitters share
 *    a64-jit-int.cpp, -mem, -branch, -fp, -vec, -sys
 *                        one emitter for each instruction, by family
 *    a64-jit.cpp         the tables of emitters, the compile of a block,
 *                        and the interface to the CPU
 *
 *  Part of SheepRazor's AArch64 JIT, which began as ppc-jit.cpp, written by
 *  Rui Carmo (https://github.com/rcarmo/macemu-jit, at ba4a541f), GNU GPL,
 *  version 2 or later. Changes for SheepRazor Copyright (C) 2026 Isaac
 *  Braud; a64-jit.cpp lists them.
 */

#ifndef A64_JIT_INTERNAL_H
#define A64_JIT_INTERNAL_H

#include "sysdeps.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <sys/mman.h>
#include <time.h>
#include <fenv.h>
#include "cpu/vm.hpp"
#include "cpu/ppc/ppc-registers.hpp"
#include "cpu/ppc/ppc-altivec-fp.hpp"
#include "cpu_emulation.h"	/* RAMBase, RAMSize, ROMBase */
#include "main.h"		/* PVR */
#include "thunks.h"
#include "ppc-jit.h"
#include "ppc-codegen-aarch64.h"
#include "a64-jit-regs.h"

/* ---- The emulator's helpers that compiled code calls (sheepshaver_glue.cpp) ---- */
#ifdef MEM_BULK
#error "the AArch64 JIT needs VMBaseDiff to be a constant"
#endif
extern "C" void sheepshaver_jit_execute_sheep(void *regs, uint32_t opcode, uint32_t pc);
extern "C" bool sheepshaver_jit_reserved_range(uint32_t *start, uint32_t *size);
extern "C" uint32_t sheepshaver_jit_safe_load(uint32_t ea, uint32_t old_value, uint32_t load_kind);
extern "C" void sheepshaver_jit_safe_store(uint32_t ea, uint32_t value, uint32_t store_kind);
extern "C" uint32_t sheepshaver_jit_safe_load_reversed(uint32_t ea, uint32_t old_value, uint32_t access_size);
extern "C" void sheepshaver_jit_safe_store_reversed(uint32_t ea, uint32_t value, uint32_t access_size);
extern "C" void sheepshaver_jit_fp_load(void *regs, uint32_t ea, uint32_t fpr, uint32_t is_double);
extern "C" void sheepshaver_jit_fp_store(void *regs, uint32_t ea, uint32_t fpr, uint32_t is_double);
/* An FP instruction the compiled code leaves to the interpreter as it runs:
 * the cases not handled in line, and mffs and mtfsf. pc is not changed. */
extern "C" void sheepshaver_jit_fp_interp(void *regs, uint32_t opcode);
/* Where the compiled FP operations write their record (the interpreter's
 * fp_last) from the registers, or -1 before the CPU is made */
extern "C" ptrdiff_t sheepshaver_jit_fp_last_offset(void);
extern "C" void sheepshaver_jit_vec_load(void *regs, uint32_t ea, uint32_t vr);
extern "C" void sheepshaver_jit_vec_store(void *regs, uint32_t ea, uint32_t vr);
extern "C" void sheepshaver_jit_vec_elem_load(void *regs, uint32_t ea, uint32_t vr, uint32_t size);
extern "C" void sheepshaver_jit_vec_elem_store(void *regs, uint32_t ea, uint32_t vr, uint32_t size);
extern "C" void sheepshaver_jit_lmw(void *regs, uint32_t ea, uint32_t rd);
extern "C" void sheepshaver_jit_stmw(void *regs, uint32_t ea, uint32_t rs);
extern "C" void sheepshaver_jit_lswi(void *regs, uint32_t ea, uint32_t rd, uint32_t nb);
extern "C" void sheepshaver_jit_stswi(void *regs, uint32_t ea, uint32_t rs, uint32_t nb);
extern "C" uint32_t sheepshaver_jit_lwarx(void *regs, uint32_t ea);
extern "C" uint32_t sheepshaver_jit_stwcx(void *regs, uint32_t ea, uint32_t value);
extern "C" uint64_t sheepshaver_jit_get_tb_ticks(void);
extern "C" void sheepshaver_jit_dcbz(uint32_t ea);
/* icbi: the CPU adds the line to the lines pending for isync, as the
 * interpreter's icbi does. A line that does not follow on from them
 * invalidates them first, through ppc_jit_aarch64_invalidate_range(). */
extern "C" void sheepshaver_jit_icbi(uint32_t ea);
/* isync: the pending icbi lines, two 64-bit words [start, end), and the
 * flush of them. */
extern "C" const void *sheepshaver_jit_pending_icbi(void);
extern "C" void sheepshaver_jit_isync(void);

/* ---- Constants and types ---- */

/* a64-jit-stats.cpp */
/* Counts printed every few seconds when SS_JIT_STATS is set */
struct jit_stats_counts {
	uint64_t compiles, failed, flush_full, flush_range, flush_other, ranges, range_bytes;
	uint64_t range_hits, dropped, links, unlinks, sites_full, checks;
	uint64_t store_lines, store_hits;
	uint64_t fp_records, fp_records_dead;
	uint64_t icache_past, icache_past_notes, icache_past_kb;   /* syncs of more writes than the ranges hold */
	uint32_t last_flush_start, last_flush_end;
};
/* SS_JIT_STATS: the returns to the dispatcher, by the kind of exit that
 * returned. With the counts on, compiled code stores its exit's kind in
 * jit_exit_now as it returns. The next lookup counts it, and puts back
 * JIT_EXIT_NONE, which is what a lookup finds when the interpreter ran
 * last. Counted by PC and kind too, in a small table like the misses'. */
enum {
	JIT_EXIT_NONE, JIT_EXIT_BACKWARD, JIT_EXIT_DIRECT, JIT_EXIT_FALLBACK,
	JIT_EXIT_INDIRECT, JIT_EXIT_ICBI, JIT_EXIT_ISYNC, JIT_EXIT_SHEEP,
	JIT_EXIT_RN, JIT_EXIT_OTHER, JIT_EXIT_KINDS
};
/* Lines for events that can come in floods: four in every five seconds,
 * and then how many were left out */
struct jit_log { const char *what; time_t start; int count, skipped; };

/* a64-jit-blocks.cpp */
/* ---- Block address cache (PC → compiled code) ----
 *
 * Compiled blocks are found by the guest PC they start at: a hash table
 * (bucket = (pc >> 2) & JIT_BC_MASK, entries chained through .next) over a
 * pool of entries with a free list. An entry is live when .code != NULL.
 *
 * Blocks branch straight into one another. Every exit that may chain is a
 * chain site: the first word of its standard epilogue, which is replaced by
 * B <chain_code of the target> once the target is compiled. Sites are kept,
 * linked or not, for as long as the block holding them, so that one block
 * can be dropped on its own when the guest code under it changes:
 *   - every site linked to it gets its epilogue word back, and stays to be
 *     linked again when that PC is compiled anew;
 *   - the sites it holds are unlinked too (it may be suspended in a helper
 *     and resume into one of them) and freed;
 *   - it leaves the hash table and the page index, and its entry is reused.
 * Its code stays where it is, as it may be running. The code cache is only
 * reset, and everything with it, when it or one of the pools fills up.
 *
 * Guest code changes arrive as address ranges (icbi lines, MakeExecutable,
 * the emulator's own patches). The page index lists the blocks on each 4 KB
 * guest page (a block of at most 512 instructions is on one or two), so a
 * range finds its blocks without walking the pool. */
#define JIT_BC_BUCKETS  32768               /* must be power of 2 */
#define JIT_BC_MASK     (JIT_BC_BUCKETS - 1)
#define JIT_BC_POOL     65536               /* most blocks alive at once */
#define JIT_SITE_POOL   (2 * JIT_BC_POOL)   /* most chain sites alive at once */
#define JIT_PAGES       (1u << 20)          /* 4 KB pages of the guest's 32-bit space */
struct jit_chain_site {
	uint32_t  target_pc;  /* guest PC this exit goes to */
	uint32_t *patch_loc;  /* first word of its standard epilogue; NULL = free */
	uint32_t  orig;       /* that word as emitted */
	int       owner;      /* entry of the block holding it; -1 while that compiles */
	int       next;       /* next site whose target is in the same bucket; free list */
	int       owner_next; /* next site of the same block */
	bool      linked;     /* patch_loc holds B <chain_code of target_pc> */
};
struct jit_bc_entry {
	uint32_t  pc;           /* PPC address this block was compiled from */
	uint32_t *code;         /* normal ABI entry point (with prologue); NULL = free */
	uint32_t *chain_code;   /* chain entry point (after prologue, for direct chaining) */
	int       n_insns;      /* number of compiled PPC instructions */
	bool      complete;     /* true iff every instruction in block is native */
	bool      dying;        /* picked by the range being invalidated */
	int       next;         /* next entry in the bucket, -1 = end; free list when free */
	int       sites;        /* first chain site this block holds, -1 = none */
	int       page_next[2]; /* next entry + 1 on this block's first / second page, 0 = end */
};
/* Jump cache: where blr and bctr go. Their exit looks the target up here
 * and, on a hit, goes on in the target's chain entry instead of returning
 * to the dispatcher (see emit_indirect_exit()). Direct-mapped on the PC;
 * a free entry holds pc 1, which no target can be. An entry is set when a
 * block is inserted and when the dispatcher finds one, and cleared when
 * the block is dropped and on every flush, so it always names a live
 * block. SS_JIT_JUMP_CACHE=0 turns it off.
 * The slot is the word address with the bits above the table's size
 * folded in. Indexed by the low bits alone, the 68k emulator's opcode
 * handlers, 8 bytes apart in a 512 KB table, met in the same slots
 * whenever their opcodes differed only in the top bits, and nearly every
 * 68k instruction went back to the dispatcher. With 4096 slots, 94% of
 * the dispatcher's lookups at the Finder at rest were still blr or bctr
 * whose slot named another pc; 16384 slots (256 KB) cut the lookups to
 * about a quarter of that again. */
#define JIT_JC_BITS 14
#define JIT_JC_SIZE (1 << JIT_JC_BITS)
struct jit_jc_entry {
	uint32_t  pc;
	uint32_t  pad;
	uint32_t *chain_code;
};
/* PCs where not even the first instruction compiles, so that the
 * interpreter's every visit does not try again (and use up code space on a
 * prologue and epilogue). Cleared with the cache, and when code in their
 * span changes. Entries are pc | 1. */
#define JIT_NC_SIZE 4096

/* a64-jit-fpsupport.cpp */
/* NaN lanes of the AltiVec floating-point instructions, out of line. A
 * lane of the result that is a NaN goes first through a fix-up after the
 * block's last exit (see emit_vfp_store), which picks the NaN of the
 * sources as the interpreter's model does, and branches back. The test is
 * FMINV and FCMP, then B.VS: the branch is not taken on the common path.
 * The scalar instructions' NaNs go through jit_fp_stubs. */
enum { JIT_NAN_FIXUP_MAX_WORDS = 18 };	/* vmaddfp: three sources */
struct jit_nan_fixup {
	uint32_t *branch;	/* the B.VS */
	uint32_t *back;		/* where the fix-up returns */
	uint8_t reg[3];		/* D registers holding frA, frB, frC, 0 for none; or vA, vB, vC */
	bool single;
	uint8_t vsrc;		/* AltiVec: the number of sources in reg (2 or 3); 0 for scalar */
	uint8_t vres;		/* AltiVec: the Q register holding the result */
};
/* Stubs, after the block's last exit, for the cases the compiled code
 * leaves: a call to the interpreter's instruction, or for lfs
 * (load_single), a NaN word widened by its bits. Each is reached from one
 * to three conditional branches, and returns to back. lfs's comes from
 * emit_fp_load. An arithmetic instruction's or frsp's stub first takes a
 * zero result in X1 itself, when zero_join is set (jit_fp_stub_zero). */
enum { JIT_FP_STUB_MAX_WORDS = 22 };	/* the zero's 10; MOV, two MOVs, four MOVs, MSR, BLR, MRS, LDR, B */
struct jit_fp_stub {
	uint32_t *branch[3];	/* NULL for none */
	uint8_t cond[3];
	uint32_t *back;
	uint32_t opcode;
	bool load_single;	/* lfs: the word, in W1, is a NaN */
	bool vfp_saved;		/* jit_vfp_saved where it branches from */
	bool zero_negate;	/* the result is X1's zero negated */
	uint32_t *zero_join;	/* where a zero result goes on (its record); NULL: to the interpreter */
	int8_t fp_reload;	/* the FPR loaded into D0 before back, as the code after it keeps it; -1 none */
};

/* ---- State ---- */

/* a64-jit-stats.cpp */
extern struct jit_stats_counts jit_stats;
extern int jit_stats_on;
extern uint32_t jit_exit_now;
extern int jit_exit_tag;
extern uint64_t jit_jc_why[3];
extern uint64_t jit_miss_total;
#ifdef SS_JIT_BENCH_CENSUS
extern ppc_jit_bench_stats jit_bench_stats;
#endif
extern uint32_t jit_miss_count[64];
extern uint32_t jit_xo_miss[1024];
extern uint32_t jit_total_miss;
extern uint32_t jit_total_hit;
extern uint32_t jit_blocks_attempted;
extern uint32_t jit_blocks_complete;
extern uint32_t jit_cum_fail_opc[64];
extern uint32_t jit_cum_fail_xo31[1024];
extern uint32_t jit_cum_fail_total;

/* a64-jit-blocks.cpp */
extern uint8_t *jit_cache_base;
extern size_t jit_cache_size;
extern uint32_t *jit_cache_wp;
extern uint32_t *jit_cache_end;
extern uint32_t *jit_cache_high;
extern struct jit_chain_site chain_site_pool[JIT_SITE_POOL];
extern int jit_compile_sites;
extern struct jit_bc_entry jit_bc_pool[JIT_BC_POOL];
extern int jit_bc_heads[JIT_BC_BUCKETS];
extern struct jit_jc_entry jit_jc[JIT_JC_SIZE];
extern uint32_t ppc_jit_code_lines[JIT_PAGES];
extern uint32_t jit_nc_pc[JIT_NC_SIZE];
extern uint64_t jit_nc_min;
extern uint64_t jit_nc_max;
extern bool jit_writing;

/* a64-jit-emit.cpp */
extern bool jit_vfp_saved;
extern bool ra_enabled;
extern uint32_t jit_vr_flushed;
extern uint32_t jit_compiling_block_pc;
extern bool lazy_cr0_valid;
extern int lazy_cr0_reg;

/* a64-jit-fpsupport.cpp */
extern uint32_t *jit_rec_start;
extern struct jit_nan_fixup jit_nan_fixups[512];
extern int jit_n_nan_fixups;
extern struct jit_fp_stub jit_fp_stubs[512];
extern int jit_n_fp_stubs;
extern bool jit_rn_tested;
extern uint32_t jit_rn_interp_pc;

/* ---- Functions ---- */

/* a64-jit-stats.cpp */
bool jit_stats_enabled(void);
void jit_exit_note(uint32_t pc, bool found);
void jit_exit_report(void);
bool jit_log_ok(struct jit_log *l);
void jit_miss_note(uint32_t pc, const uint8_t *at);
void jit_miss_report(void);
void jit_report_misses(void);
void jit_cum_report(void);

/* a64-jit-blocks.cpp */
void jit_stats_report(void);
void jit_written_setup(void);
void jit_note_written(void *p, size_t n);
void jit_sync_written(void);
bool jit_store_check_enabled(void);
void jit_bc_flush(void);
bool jit_chain_enabled(void);
bool jit_chain_back_enabled(void);
bool jit_jump_cache_enabled(void);
bool jit_site_link(struct jit_chain_site *site, uint32_t *chain_code, bool note);
int jit_site_new(uint32_t target_pc, uint32_t *patch_loc);
void jit_sites_release(int s);
bool jit_bc_full(void);
void jit_bc_insert(uint32_t pc, uint32_t *code, uint32_t *chain_code, bool complete, int n_insns);
bool jit_check_enabled(void);
void jit_check_tables(uint32_t start, uint32_t end);
void ppc_jit_aarch64_flush(void);

/* a64-jit-emit.cpp */
void emit_vfp_flags_settle(void);
void emit_blr(int rn);
void emit_store_fpr(int fs, int fpr_num);
void ra_reset(void);
int ra_load(int n);
int ra_store(int n);
void ra_flush_all(void);
bool jit_regcache_bc_enabled(void);
void emit_load_gpr(int rd, int n);
void emit_store_gpr(int rs, int n);
void emit_load_imm64(int rd, uint64_t imm);
void emit_load_imm32(int rd, int32_t imm);
void emit_or_xer_so_into_cr_nibble(int reg);
bool jit_short_cr_enabled(void);
void emit_cr_field_from_flags(int crf, bool is_signed);
bool jit_cr_bit_test_enabled(void);
int jit_cr_word_reg(void);
void jit_cr_word_forget(void);
void patch_bcond(uint32_t *loc, uint8_t cond, uint32_t *target);
void emit_cmp_w_imm(int rn, uint32_t imm);
void emit_membase(void);
void emit_guest_ldr(int size, int ea_reg, int rt);
void emit_guest_str(int size, int ea_reg, int rt);
void patch_cond_to_here(uint32_t *loc, uint8_t cond);
void emit_direct_access_valid_check(int ea_reg, uint32_t access_size, bool allow_rom, bool store, uint32_t **valid_locs, int *valid_count);
void emit_code_line_check(int ea_reg, uint32_t *slow, uint32_t cross_size);
void emit_load_single_special(void);
void emit_load_vr(int qd, int vr_num);
void emit_frame_pop_to_dispatch(void);
void emit_frame_pop(void);
void emit_return_to_dispatch(void);
void emit_indirect_exit(void);
void emit_epilogue_with_pc(uint32_t next_pc);
void emit_clear_branch_target_low_bits(int reg);
void lazy_flush_cr0(void);

/* a64-jit-fpsupport.cpp */
bool jit_fp_record_keeps_pending(uint32_t op);
void emit_nan_fixups(void);
bool jit_fp_stubs_full(void);
int jit_add_fp_stub(uint32_t *b0, uint8_t c0, uint32_t *b1, uint8_t c1, uint32_t opcode);
void jit_fp_stub_also(int n, uint32_t *b, uint8_t c);
void jit_fp_stub_zero(int n, uint32_t *join, bool negate);
void emit_fp_interp_call(uint32_t op);
void emit_fp_stubs(void);
/* a64-jit-fp.cpp: the last arithmetic result in D0 */
void jit_fp_forward_forget(void);
void jit_fp_forward_op(uint32_t op);

/* ---- Small functions, inline ---- */

/* a64-jit-blocks.cpp */
static inline uint32_t jit_jc_index(uint32_t pc) {
	return ((pc ^ (pc >> JIT_JC_BITS)) >> 2) & (JIT_JC_SIZE - 1);
}
static inline void jit_jc_set(uint32_t pc, uint32_t *chain_code) {
	struct jit_jc_entry *j = &jit_jc[jit_jc_index(pc)];
	j->pc = pc;
	j->chain_code = chain_code;
}
static inline const struct jit_bc_entry *jit_bc_lookup(uint32_t pc) {
	int idx = jit_bc_heads[(pc >> 2) & JIT_BC_MASK];
	while (idx >= 0) {
		if (jit_bc_pool[idx].pc == pc && jit_bc_pool[idx].code)
			return &jit_bc_pool[idx];
		idx = jit_bc_pool[idx].next;
	}
	return NULL;
}

/* a64-jit-fpsupport.cpp */
/* Something about to read or write the FPSCR other than through a record */
static inline void jit_fp_record_barrier(void) {
	jit_rec_start = NULL;
}

/* ---- One emitter for each instruction (a64-jit.cpp has the tables) ---- */

/* a64-jit-int.cpp */
bool jit_op_addi(uint32_t op, uint32_t pc);
bool jit_op_addis(uint32_t op, uint32_t pc);
bool jit_op_rlwnm(uint32_t op, uint32_t pc);
bool jit_op_ori(uint32_t op, uint32_t pc);
bool jit_op_oris(uint32_t op, uint32_t pc);
bool jit_op_xori(uint32_t op, uint32_t pc);
bool jit_op_xoris(uint32_t op, uint32_t pc);
bool jit_op_andi_rc(uint32_t op, uint32_t pc);
bool jit_op_andis_rc(uint32_t op, uint32_t pc);
bool jit_op_addic(uint32_t op, uint32_t pc);
bool jit_op_rlwinm(uint32_t op, uint32_t pc);
bool jit_op_rlwimi(uint32_t op, uint32_t pc);
bool jit_op_subfic(uint32_t op, uint32_t pc);
bool jit_op_cmpli(uint32_t op, uint32_t pc);
bool jit_op_cmpi(uint32_t op, uint32_t pc);
bool jit_op_mulli(uint32_t op, uint32_t pc);
bool jit_op_addic_rc(uint32_t op, uint32_t pc);
bool jit_op_cmp(uint32_t op, uint32_t pc);
bool jit_op_add(uint32_t op, uint32_t pc);
bool jit_op_subf(uint32_t op, uint32_t pc);
bool jit_op_and(uint32_t op, uint32_t pc);
bool jit_op_or(uint32_t op, uint32_t pc);
bool jit_op_xor(uint32_t op, uint32_t pc);
bool jit_op_neg(uint32_t op, uint32_t pc);
bool jit_op_cntlzw(uint32_t op, uint32_t pc);
bool jit_op_extsh(uint32_t op, uint32_t pc);
bool jit_op_extsb(uint32_t op, uint32_t pc);
bool jit_op_mullwo(uint32_t op, uint32_t pc);
bool jit_op_mullw(uint32_t op, uint32_t pc);
bool jit_op_divw(uint32_t op, uint32_t pc);
bool jit_op_divwo(uint32_t op, uint32_t pc);
bool jit_op_srawi(uint32_t op, uint32_t pc);
bool jit_op_slw(uint32_t op, uint32_t pc);
bool jit_op_srw(uint32_t op, uint32_t pc);
bool jit_op_sraw(uint32_t op, uint32_t pc);
bool jit_op_cmpl(uint32_t op, uint32_t pc);
bool jit_op_subfc(uint32_t op, uint32_t pc);
bool jit_op_subfe(uint32_t op, uint32_t pc);
bool jit_op_addc(uint32_t op, uint32_t pc);
bool jit_op_adde(uint32_t op, uint32_t pc);
bool jit_op_addme(uint32_t op, uint32_t pc);
bool jit_op_addze(uint32_t op, uint32_t pc);
bool jit_op_subfme(uint32_t op, uint32_t pc);
bool jit_op_subfze(uint32_t op, uint32_t pc);
bool jit_op_nand(uint32_t op, uint32_t pc);
bool jit_op_nor(uint32_t op, uint32_t pc);
bool jit_op_eqv(uint32_t op, uint32_t pc);
bool jit_op_andc(uint32_t op, uint32_t pc);
bool jit_op_orc(uint32_t op, uint32_t pc);
bool jit_op_divwu(uint32_t op, uint32_t pc);
bool jit_op_mulhw(uint32_t op, uint32_t pc);
bool jit_op_mulhwu(uint32_t op, uint32_t pc);
bool jit_op_mcrf(uint32_t op, uint32_t pc);
bool jit_op_crlogic(uint32_t op, uint32_t pc);

/* a64-jit-mem.cpp */
bool jit_op_lwz(uint32_t op, uint32_t pc);
bool jit_op_stw(uint32_t op, uint32_t pc);
bool jit_op_lbz(uint32_t op, uint32_t pc);
bool jit_op_stb(uint32_t op, uint32_t pc);
bool jit_op_lhz(uint32_t op, uint32_t pc);
bool jit_op_sth(uint32_t op, uint32_t pc);
bool jit_op_lwzu(uint32_t op, uint32_t pc);
bool jit_op_stwu(uint32_t op, uint32_t pc);
bool jit_op_lha(uint32_t op, uint32_t pc);
bool jit_op_lbzu(uint32_t op, uint32_t pc);
bool jit_op_stbu(uint32_t op, uint32_t pc);
bool jit_op_lhzu(uint32_t op, uint32_t pc);
bool jit_op_lhau(uint32_t op, uint32_t pc);
bool jit_op_sthu(uint32_t op, uint32_t pc);
bool jit_op_lfsu(uint32_t op, uint32_t pc);
bool jit_op_lfdu(uint32_t op, uint32_t pc);
bool jit_op_stfsu(uint32_t op, uint32_t pc);
bool jit_op_stfdu(uint32_t op, uint32_t pc);
bool jit_op_lmw(uint32_t op, uint32_t pc);
bool jit_op_stmw(uint32_t op, uint32_t pc);
bool jit_op_lfs(uint32_t op, uint32_t pc);
bool jit_op_lfd(uint32_t op, uint32_t pc);
bool jit_op_stfs(uint32_t op, uint32_t pc);
bool jit_op_stfd(uint32_t op, uint32_t pc);
bool jit_op_lwzx(uint32_t op, uint32_t pc);
bool jit_op_stwx(uint32_t op, uint32_t pc);
bool jit_op_lbzx(uint32_t op, uint32_t pc);
bool jit_op_stbx(uint32_t op, uint32_t pc);
bool jit_op_lhzx(uint32_t op, uint32_t pc);
bool jit_op_sthx(uint32_t op, uint32_t pc);
bool jit_op_lhax(uint32_t op, uint32_t pc);
bool jit_op_lbzux(uint32_t op, uint32_t pc);
bool jit_op_stbux(uint32_t op, uint32_t pc);
bool jit_op_lhzux(uint32_t op, uint32_t pc);
bool jit_op_sthux(uint32_t op, uint32_t pc);
bool jit_op_lhaux(uint32_t op, uint32_t pc);
bool jit_op_lwzux(uint32_t op, uint32_t pc);
bool jit_op_stwux(uint32_t op, uint32_t pc);
bool jit_op_lhbrx(uint32_t op, uint32_t pc);
bool jit_op_sthbrx(uint32_t op, uint32_t pc);
bool jit_op_lwbrx(uint32_t op, uint32_t pc);
bool jit_op_stwbrx(uint32_t op, uint32_t pc);
bool jit_op_lfsx(uint32_t op, uint32_t pc);
bool jit_op_lfsux(uint32_t op, uint32_t pc);
bool jit_op_lfdx(uint32_t op, uint32_t pc);
bool jit_op_lfdux(uint32_t op, uint32_t pc);
bool jit_op_stfsx(uint32_t op, uint32_t pc);
bool jit_op_stfsux(uint32_t op, uint32_t pc);
bool jit_op_stfdx(uint32_t op, uint32_t pc);
bool jit_op_stfdux(uint32_t op, uint32_t pc);
bool jit_op_lwarx(uint32_t op, uint32_t pc);
bool jit_op_stwcx_rc(uint32_t op, uint32_t pc);
bool jit_op_lswi(uint32_t op, uint32_t pc);
bool jit_op_stswi(uint32_t op, uint32_t pc);

/* a64-jit-branch.cpp */
bool jit_op_bc(uint32_t op, uint32_t pc);
bool jit_op_b(uint32_t op, uint32_t pc);
bool jit_op_bclr(uint32_t op, uint32_t pc);
bool jit_op_bcctr(uint32_t op, uint32_t pc);

/* a64-jit-fp.cpp */
bool jit_op_fp_double(uint32_t op, uint32_t pc);
bool jit_op_fp_single(uint32_t op, uint32_t pc);

/* a64-jit-vec.cpp */
bool jit_op_vx_binary(uint32_t op, uint32_t pc);
bool jit_op_lvx(uint32_t op, uint32_t pc);
bool jit_op_stvx(uint32_t op, uint32_t pc);
bool jit_op_lvex(uint32_t op, uint32_t pc);
bool jit_op_stvex(uint32_t op, uint32_t pc);
bool jit_op_lvs(uint32_t op, uint32_t pc);
bool jit_op_vfp_arith(uint32_t op, uint32_t pc);
bool jit_op_vcmpfp(uint32_t op, uint32_t pc);
bool jit_op_vcmp_int(uint32_t op, uint32_t pc);
bool jit_op_vnor(uint32_t op, uint32_t pc);
bool jit_op_vrefp(uint32_t op, uint32_t pc);
bool jit_op_vexptefp(uint32_t op, uint32_t pc);
bool jit_op_vrfi(uint32_t op, uint32_t pc);
bool jit_op_vspltisw(uint32_t op, uint32_t pc);
bool jit_op_vspltish(uint32_t op, uint32_t pc);
bool jit_op_vspltisb(uint32_t op, uint32_t pc);
bool jit_op_vshift(uint32_t op, uint32_t pc);
bool jit_op_vspltb(uint32_t op, uint32_t pc);
bool jit_op_vsplth(uint32_t op, uint32_t pc);
bool jit_op_vspltw(uint32_t op, uint32_t pc);
bool jit_op_vcmpbfp(uint32_t op, uint32_t pc);
bool jit_op_vaddsub_sat(uint32_t op, uint32_t pc);
bool jit_op_vmrg(uint32_t op, uint32_t pc);
bool jit_op_vcfx(uint32_t op, uint32_t pc);
bool jit_op_vupkpx(uint32_t op, uint32_t pc);
bool jit_op_vctxs(uint32_t op, uint32_t pc);
bool jit_op_vmul(uint32_t op, uint32_t pc);
bool jit_op_vpk(uint32_t op, uint32_t pc);
bool jit_op_vupk(uint32_t op, uint32_t pc);
bool jit_op_vsl_vsr(uint32_t op, uint32_t pc);
bool jit_op_vslo_vsro(uint32_t op, uint32_t pc);
bool jit_op_mfvscr(uint32_t op, uint32_t pc);
bool jit_op_mtvscr(uint32_t op, uint32_t pc);
bool jit_op_vpkpx(uint32_t op, uint32_t pc);
bool jit_op_vsum4(uint32_t op, uint32_t pc);
bool jit_op_vsum2sws(uint32_t op, uint32_t pc);
bool jit_op_vsumsws(uint32_t op, uint32_t pc);
bool jit_op_vmaddfp(uint32_t op, uint32_t pc);
bool jit_op_vsldoi(uint32_t op, uint32_t pc);
bool jit_op_vperm(uint32_t op, uint32_t pc);
bool jit_op_vsel(uint32_t op, uint32_t pc);
bool jit_op_vmhaddshs(uint32_t op, uint32_t pc);
bool jit_op_vmladduhm(uint32_t op, uint32_t pc);
bool jit_op_vmsum(uint32_t op, uint32_t pc);
bool jit_op_vmsum_sat(uint32_t op, uint32_t pc);

/* a64-jit-sys.cpp */
bool jit_op_sheep(uint32_t op, uint32_t pc);
bool jit_op_mfcr(uint32_t op, uint32_t pc);
bool jit_op_mtcrf(uint32_t op, uint32_t pc);
bool jit_op_mfspr(uint32_t op, uint32_t pc);
bool jit_op_mtspr(uint32_t op, uint32_t pc);
bool jit_op_mftb(uint32_t op, uint32_t pc);
bool jit_op_dcbz(uint32_t op, uint32_t pc);
bool jit_op_dcb_hint(uint32_t op, uint32_t pc);
bool jit_op_icbi(uint32_t op, uint32_t pc);
bool jit_op_sync(uint32_t op, uint32_t pc);
bool jit_op_mcrxr(uint32_t op, uint32_t pc);
bool jit_op_mfmsr(uint32_t op, uint32_t pc);
bool jit_op_eciwx(uint32_t op, uint32_t pc);
bool jit_op_ecowx(uint32_t op, uint32_t pc);
bool jit_op_dss(uint32_t op, uint32_t pc);
bool jit_op_dst(uint32_t op, uint32_t pc);
bool jit_op_dstst(uint32_t op, uint32_t pc);
bool jit_op_isync(uint32_t op, uint32_t pc);

#endif /* A64_JIT_INTERNAL_H */
