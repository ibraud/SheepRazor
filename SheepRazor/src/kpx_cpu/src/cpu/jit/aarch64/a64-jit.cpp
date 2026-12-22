/*
 *  a64-jit.cpp — PPC → AArch64 direct codegen JIT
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
 *  interpreter does and flushes the decode cache as well; lswx and stswx are left to the interpreter. Fixed here: a
 *  CR0 left pending by a record form was built with XER[SO] as mtxer
 *  had since left it, and not built at all on the not-taken exit of
 *  bdnz and bdz; a full block table was flushed in the middle of a
 *  compile, leaving the new block pointing at code that later compiles
 *  overwrote. Also changed here: when guest code changes, only the
 *  blocks over it are dropped, where any change over compiled code
 *  used to drop them all; every chainable exit is recorded so that it
 *  can be unlinked (see the block address cache). Guest stores over
 *  compiled code drop it (see ppc_jit_code_lines).
 *  ppc_jit_aarch64_invalidate_range() has the name and purpose of a function
 *  in Ken Hawkins' SheepStation; the code here is written for this tree.
 */

#ifdef __aarch64__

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
#include "thunks.h"
#include "ppc-jit.h"
#include "ppc-codegen-aarch64.h"
#include "jit-target-cache.hpp"

#ifdef MEM_BULK
#error "the AArch64 JIT needs VMBaseDiff to be a constant"
#endif

/* Host address of guest address 0. Guest memory is reached with
 * LDR Wt,[X16,Wea,UXTW] after X16 is loaded with this. */
static const uint64_t jit_membase = (uint64_t)VMBaseDiff;
#define RMEMBASE 16	/* x16: scratch, never live across a helper call */

/* The host's FPSR flags stand for the FPSCR's sticky bits (fpscr_sync).
 * AltiVec arithmetic changes no FPSCR bit, so what the NEON instructions
 * raise must go. The first vector floating-point instruction of a block
 * saves the FPSR in x9. What the vector instructions raise after that is
 * dropped once, by putting x9 back, at the next point that reads or
 * raises the FPSCR's flags: before a scalar FP instruction (opcode 59 or
 * 63), around each helper call, and at each exit, before a chained
 * branch can be taken. While a block is compiled, jit_vfp_saved says
 * that x9 holds the FPSR as the guest's flags have it at that point. A
 * block is entered only at its start, with nothing saved. */
#define RVFPSR 9
static bool jit_vfp_saved;
static void emit_vfp_flags_save(void) {
	if (jit_vfp_saved)
		return;
	emit32(0xD53B4420 | RVFPSR);	/* MRS X9,FPSR */
	jit_vfp_saved = true;
}
/* Put the saved FPSR back on this path, which leaves the block or calls:
 * the state stays for the code after it */
static void emit_vfp_flags_put_back(void) {
	if (jit_vfp_saved)
		emit32(0xD51B4420 | RVFPSR);	/* MSR FPSR,X9 */
}
/* Put it back for the rest of the block */
static void emit_vfp_flags_settle(void) {
	emit_vfp_flags_put_back();
	jit_vfp_saved = false;
}
/* BLR Xn. The callee may read or fold the FPSR, and need not keep x9:
 * the guest's FPSR goes in, and is saved again after. */
static void emit_blr(int rn) {
	emit_vfp_flags_put_back();
	emit32(0xD63F0000 | (rn << 5));	/* BLR Xn */
	if (jit_vfp_saved)
		emit32(0xD53B4420 | RVFPSR);	/* MRS X9,FPSR */
}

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

/* ---- Code cache ---- */
static uint8_t  *jit_cache_base = NULL;
static size_t    jit_cache_size = 0;
static uint32_t *jit_cache_wp   = NULL;
static uint32_t *jit_cache_end  = NULL;
static uint32_t *jit_cache_high = NULL;   /* the most of the cache ever written */

static int jit_bc_live = 0;  /* blocks in the block address cache */

/* Counts printed every few seconds when SS_JIT_STATS is set */
static struct {
	uint64_t compiles, failed, flush_full, flush_range, flush_other, ranges, range_bytes;
	uint64_t range_hits, dropped, links, unlinks, sites_full, checks;
	uint64_t store_lines, store_hits;
	uint64_t fp_records, fp_records_dead;
	uint32_t last_flush_start, last_flush_end;
} jit_stats;
static int jit_stats_on = -1;

static bool jit_stats_enabled(void) {
	if (jit_stats_on < 0) {
		const char *e = getenv("SS_JIT_STATS");
		jit_stats_on = e && e[0] && e[0] != '0';
	}
	return jit_stats_on > 0;
}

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
static const char *const jit_exit_name[JIT_EXIT_KINDS] = {
	"after the interpreter", "branch back", "direct, unchained", "to code not compiled",
	"blr/bctr", "icbi", "isync", "emulator op", "FPSCR[RN] not nearest", "other"
};
static uint32_t jit_exit_now;
static int jit_exit_tag = JIT_EXIT_OTHER;	/* what the next emit_return_to_dispatch() stores */
static uint64_t jit_exits[JIT_EXIT_KINDS], jit_exits_found[JIT_EXIT_KINDS], jit_exits_last;
/* blr/bctr exits that found their target compiled: its jump cache entry
 * named it (a flag was up), was empty, or named another PC */
static uint64_t jit_jc_why[3];
#define JIT_EXIT_SLOTS 4096
static struct jit_exit_slot { uint32_t pc, kind; uint64_t n, found; } jit_exit_tab[JIT_EXIT_SLOTS];

/* A lookup at pc, which found a block or compiled one if found */
static void jit_exit_note(uint32_t pc, bool found)
{
	const uint32_t k = jit_exit_now < JIT_EXIT_KINDS ? jit_exit_now : JIT_EXIT_OTHER;
	jit_exit_now = JIT_EXIT_NONE;
	jit_exits[k]++;
	if (found)
		jit_exits_found[k]++;
	uint32_t h = (((pc >> 2) ^ (k << 13)) * 2654435761u) >> 20;
	for (int i = 0; i < 8; i++, h = (h + 1) & (JIT_EXIT_SLOTS - 1)) {
		struct jit_exit_slot *s = &jit_exit_tab[h];
		if (s->n == 0) {
			s->pc = pc;
			s->kind = k;
		}
		if (s->pc == pc && s->kind == k) {
			s->n++;
			if (found)
				s->found++;
			return;
		}
	}
}

static void jit_exit_report(void)
{
	static time_t last_time;
	uint64_t total = 0;
	for (int k = 0; k < JIT_EXIT_KINDS; k++)
		total += jit_exits[k];
	const time_t now = time(NULL);
	const double secs = last_time ? (double)(now - last_time) : 0;
	const uint64_t delta = total - jit_exits_last;
	jit_exits_last = total;
	last_time = now;
	if (total == 0)
		return;
	char line[1024];
	int len = snprintf(line, sizeof(line), "PPC-JIT-A64-EXITS: lookups %llu (%.0f a second):",
	                   (unsigned long long)total, secs > 0 ? delta / secs : 0.0);
	for (int k = 0; k < JIT_EXIT_KINDS && len < (int)sizeof(line) - 100; k++)
		if (jit_exits[k])
			len += snprintf(line + len, sizeof(line) - len, " %s %.1f%% (%.0f%% found)", jit_exit_name[k],
			                jit_exits[k] * 100.0 / total, jit_exits_found[k] * 100.0 / jit_exits[k]);
	fprintf(stderr, "%s\n", line);
	if (jit_jc_why[0] + jit_jc_why[1] + jit_jc_why[2])
		fprintf(stderr, "PPC-JIT-A64-EXITS: blr/bctr to a compiled target: entry right %llu, empty %llu, another pc %llu\n",
		        (unsigned long long)jit_jc_why[0], (unsigned long long)jit_jc_why[1], (unsigned long long)jit_jc_why[2]);
	/* The twelve PCs and kinds counted most */
	int top[12];
	int ntop = 0;
	for (int i = 0; i < JIT_EXIT_SLOTS; i++) {
		if (jit_exit_tab[i].n == 0)
			continue;
		int j;
		if (ntop < 12)
			j = ntop++;
		else if (jit_exit_tab[top[11]].n >= jit_exit_tab[i].n)
			continue;
		else
			j = 11;
		top[j] = i;
		for (; j > 0 && jit_exit_tab[top[j - 1]].n < jit_exit_tab[top[j]].n; j--) {
			const int t = top[j]; top[j] = top[j - 1]; top[j - 1] = t;
		}
	}
	for (int j = 0; j < ntop; j++) {
		const struct jit_exit_slot *s = &jit_exit_tab[top[j]];
		fprintf(stderr, "PPC-JIT-A64-EXITS:   to %08x, %s, %5.1f%%, %.0f%% found\n",
		        s->pc, jit_exit_name[s->kind], s->n * 100.0 / total, s->found * 100.0 / s->n);
	}
}

/* Lines for events that can come in floods: four in every five seconds,
 * and then how many were left out */
struct jit_log { const char *what; time_t start; int count, skipped; };
static bool jit_log_ok(struct jit_log *l)
{
	const time_t now = time(NULL);
	if (now - l->start >= 5) {
		if (l->skipped)
			fprintf(stderr, "PPC-JIT-A64: %d more %s left out\n", l->skipped, l->what);
		l->start = now;
		l->count = l->skipped = 0;
	}
	if (l->count < 4) {
		l->count++;
		return true;
	}
	l->skipped++;
	return false;
}

/* SS_JIT_STATS: lookups that found no block and nothing to compile, so
 * that the interpreter ran the code at that PC. Counted by PC, with the
 * instruction there, in a small table: a PC that finds no free slot near
 * its own is counted only in the total. */
#define JIT_MISS_SLOTS 4096
static struct jit_miss { uint32_t pc, op; uint64_t n; const uint8_t *at; } jit_miss_tab[JIT_MISS_SLOTS];
static uint64_t jit_miss_total, jit_miss_untabled, jit_miss_last;

static void jit_miss_note(uint32_t pc, const uint8_t *at)
{
	jit_miss_total++;
	uint32_t h = ((pc >> 2) * 2654435761u) >> 20;
	for (int k = 0; k < 8; k++, h = (h + 1) & (JIT_MISS_SLOTS - 1)) {
		struct jit_miss *m = &jit_miss_tab[h];
		if (m->n == 0) {
			m->pc = pc;
			m->op = ((uint32_t)at[0] << 24) | ((uint32_t)at[1] << 16) | ((uint32_t)at[2] << 8) | at[3];
			m->at = at;
		}
		if (m->pc == pc) {
			m->n++;
			return;
		}
	}
	jit_miss_untabled++;
}

/* The instruction's opcode, with its extended opcode for 19, 31, 59 and 63 */
static uint32_t jit_miss_class(uint32_t op)
{
	const uint32_t opc = op >> 26;
	if (opc == 19 || opc == 31)
		return opc * 10000 + ((op >> 1) & 0x3FF);
	if (opc == 59 || opc == 63)
		return opc * 10000 + (((op >> 1) & 0x1F) >= 16 ? (op >> 1) & 0x1F : (op >> 1) & 0x3FF);
	if (opc == 4)	/* AltiVec: the VA forms' 6 bits, or the VX forms' 11 (with Rc) */
		return opc * 10000 + ((op & 0x30) ? op & 0x3F : op & 0x7FF);
	return opc * 10000 + 9999;
}

/* Instructions from at to the end of the interpreter's block: up to and
 * including a branch or an emulator op (opcode 6), the instructions that
 * end a block in ppc-decode.cpp. isync and sc do not. */
static int jit_miss_run(const uint8_t *at)
{
	for (int n = 1; n <= 64; n++, at += 4) {
		const uint32_t op = ((uint32_t)at[0] << 24) | ((uint32_t)at[1] << 16) | ((uint32_t)at[2] << 8) | at[3];
		const uint32_t opc = op >> 26, xo = (op >> 1) & 0x3FF;
		if (opc == 16 || opc == 18 || opc == 6
		    || (opc == 19 && (xo == 16 || xo == 528)))
			return n;
	}
	return 65;
}

static void jit_miss_report(void)
{
	static time_t last_time;
	const time_t now = time(NULL);
	const uint64_t delta = jit_miss_total - jit_miss_last;
	const double secs = last_time ? (double)(now - last_time) : 0;
	jit_miss_last = jit_miss_total;
	last_time = now;
	fprintf(stderr, "PPC-JIT-A64-MISS: lookups with no block %llu (%.0f a second), %llu of them at PCs not in the table\n",
	        (unsigned long long)jit_miss_total, secs > 0 ? delta / secs : 0.0,
	        (unsigned long long)jit_miss_untabled);
	if (jit_miss_total == 0)
		return;
	/* The ten PCs missed most, and the ten instructions */
	int top[10];
	int ntop = 0;
	for (int i = 0; i < JIT_MISS_SLOTS; i++) {
		if (jit_miss_tab[i].n == 0)
			continue;
		int j;
		if (ntop < 10)
			j = ntop++;
		else if (jit_miss_tab[top[9]].n >= jit_miss_tab[i].n)
			continue;
		else
			j = 9;
		top[j] = i;
		for (; j > 0 && jit_miss_tab[top[j - 1]].n < jit_miss_tab[top[j]].n; j--) {
			const int t = top[j]; top[j] = top[j - 1]; top[j - 1] = t;
		}
	}
	for (int j = 0; j < ntop; j++) {
		const struct jit_miss *m = &jit_miss_tab[top[j]];
		fprintf(stderr, "PPC-JIT-A64-MISS:   pc %08x op %08x (%u.%u) %5.1f%%, then %d instructions interpreted\n",
		        m->pc, m->op, jit_miss_class(m->op) / 10000, jit_miss_class(m->op) % 10000,
		        m->n * 100.0 / jit_miss_total, jit_miss_run(m->at));
	}
	enum { NCLASS = 64 };
	uint32_t cls[NCLASS];
	uint64_t cnt[NCLASS];
	int nc = 0;
	for (int i = 0; i < JIT_MISS_SLOTS; i++) {
		if (jit_miss_tab[i].n == 0)
			continue;
		const uint32_t c = jit_miss_class(jit_miss_tab[i].op);
		int k = 0;
		while (k < nc && cls[k] != c)
			k++;
		if (k == nc) {
			if (nc == NCLASS)
				continue;
			cls[nc] = c;
			cnt[nc++] = 0;
		}
		cnt[k] += jit_miss_tab[i].n;
	}
	for (int r = 0; r < 10 && r < nc; r++) {
		int b = r;
		for (int k = r + 1; k < nc; k++)
			if (cnt[k] > cnt[b])
				b = k;
		const uint32_t tc = cls[b]; cls[b] = cls[r]; cls[r] = tc;
		const uint64_t tn = cnt[b]; cnt[b] = cnt[r]; cnt[r] = tn;
		fprintf(stderr, "PPC-JIT-A64-MISS:   instruction %u.%u %5.1f%%\n",
		        cls[r] / 10000, cls[r] % 10000, cnt[r] * 100.0 / jit_miss_total);
	}
}

static void jit_stats_report_now(void);

/* The report's own FP arithmetic raises host flags, which are the guest's
 * FPSCR bits until fpscr_sync() reads them: they are put back as they were */
static void jit_stats_report(void) {
	if (!jit_stats_enabled()) return;
	static time_t last = 0;
	time_t now = time(NULL);
	if (now - last < 5) return;
	last = now;
	fexcept_t flags;
	fegetexceptflag(&flags, FE_ALL_EXCEPT);
	jit_stats_report_now();
	fesetexceptflag(&flags, FE_ALL_EXCEPT);
}

static void jit_stats_report_now(void) {
	fprintf(stderr, "PPC-JIT-A64-STATS: compiles %llu failed %llu flushes: full %llu range %llu other %llu; ranges %llu (%llu bytes), last range flush %08x-%08x\n",
	        (unsigned long long)jit_stats.compiles, (unsigned long long)jit_stats.failed,
	        (unsigned long long)jit_stats.flush_full, (unsigned long long)jit_stats.flush_range,
	        (unsigned long long)jit_stats.flush_other, (unsigned long long)jit_stats.ranges,
	        (unsigned long long)jit_stats.range_bytes, jit_stats.last_flush_start, jit_stats.last_flush_end);
	fprintf(stderr, "PPC-JIT-A64-STATS: live blocks %d, code cache used %zu KB; ranges over code %llu, blocks dropped %llu, links %llu unlinks %llu, exits left unchained (site pool full) %llu, checks %llu\n",
	        jit_bc_live, (size_t)((uint8_t *)jit_cache_wp - jit_cache_base) / 1024,
	        (unsigned long long)jit_stats.range_hits, (unsigned long long)jit_stats.dropped,
	        (unsigned long long)jit_stats.links, (unsigned long long)jit_stats.unlinks,
	        (unsigned long long)jit_stats.sites_full, (unsigned long long)jit_stats.checks);
	fprintf(stderr, "PPC-JIT-A64-STATS: stores into lines with code %llu, over code %llu; FP records compiled %llu, of them jumped over %llu\n",
	        (unsigned long long)jit_stats.store_lines, (unsigned long long)jit_stats.store_hits,
	        (unsigned long long)jit_stats.fp_records, (unsigned long long)jit_stats.fp_records_dead);
	jit_miss_report();
	jit_exit_report();
}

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

/* Code written during one compile, made visible to instruction fetch once the
 * write window is closed (macOS wants the region executable again before
 * sys_icache_invalidate). */
#define JIT_WRITTEN_MAX 256
static void   *jit_written_at[JIT_WRITTEN_MAX];
static size_t  jit_written_len[JIT_WRITTEN_MAX];
static int     jit_written_count = 0;
static bool    jit_written_overflow = false;

static void jit_note_written(void *p, size_t n) {
	if (jit_written_count < JIT_WRITTEN_MAX) {
		jit_written_at[jit_written_count] = p;
		jit_written_len[jit_written_count] = n;
		jit_written_count++;
	} else
		jit_written_overflow = true;
}

static void jit_sync_written(void) {
	if (jit_written_overflow)
		jit_cache_icache_invalidate(jit_cache_base, (uint8_t *)jit_cache_high - jit_cache_base);
	else
		for (int i = 0; i < jit_written_count; i++)
			jit_cache_icache_invalidate(jit_written_at[i], jit_written_len[i]);
	jit_written_count = 0;
	jit_written_overflow = false;
}

#ifdef SS_JIT_BENCH_CENSUS
static ppc_jit_bench_stats jit_bench_stats = {};
#endif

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
static_assert(512 * 4 <= 4096, "a block is on at most two pages");

struct jit_chain_site {
	uint32_t  target_pc;  /* guest PC this exit goes to */
	uint32_t *patch_loc;  /* first word of its standard epilogue; NULL = free */
	uint32_t  orig;       /* that word as emitted */
	int       owner;      /* entry of the block holding it; -1 while that compiles */
	int       next;       /* next site whose target is in the same bucket; free list */
	int       owner_next; /* next site of the same block */
	bool      linked;     /* patch_loc holds B <chain_code of target_pc> */
};
static struct jit_chain_site chain_site_pool[JIT_SITE_POOL];
static int chain_site_heads[JIT_BC_BUCKETS]; /* -1=empty; initialised by jit_bc_flush() before first use */
static int chain_site_pool_next = 0;
static int chain_site_free = -1;
static int jit_compile_sites = -1;           /* sites of the block being compiled */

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

static struct jit_bc_entry jit_bc_pool[JIT_BC_POOL];
static int jit_bc_heads[JIT_BC_BUCKETS];  /* -1=empty; initialised by jit_bc_flush() before first use */
static int jit_bc_pool_next = 0;          /* entries ever used since the last flush */
static int jit_bc_free = -1;              /* dropped entries, for reuse */
static int jit_page_head[JIT_PAGES];      /* entry + 1 of the first block on the page, 0 = none */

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
static_assert(sizeof(struct jit_jc_entry) == 16 && offsetof(struct jit_jc_entry, chain_code) == 8,
              "emit_indirect_exit() reads entries as 16 bytes, chain_code at 8");
static struct jit_jc_entry jit_jc[JIT_JC_SIZE];

static inline uint32_t jit_jc_index(uint32_t pc) {
	return ((pc ^ (pc >> JIT_JC_BITS)) >> 2) & (JIT_JC_SIZE - 1);
}

static inline void jit_jc_set(uint32_t pc, uint32_t *chain_code) {
	struct jit_jc_entry *j = &jit_jc[jit_jc_index(pc)];
	j->pc = pc;
	j->chain_code = chain_code;
}

static inline void jit_jc_forget(uint32_t pc) {
	struct jit_jc_entry *j = &jit_jc[jit_jc_index(pc)];
	if (j->pc == pc) {
		j->pc = 1;
		j->chain_code = NULL;
	}
}

static void jit_jc_clear(void) {
	for (int i = 0; i < JIT_JC_SIZE; i++) {
		jit_jc[i].pc = 1;
		jit_jc[i].chain_code = NULL;
	}
}

/* Stores over compiled code. Code that writes code and runs it without
 * telling the CPU (no icbi, no MakeDataExecutable), as Quake III's
 * compiler for its game modules does, worked on a real Mac because the
 * caches had long let go of what was there before; a translation cache
 * never lets go. So guest stores look here: bit n of a page's word is set
 * while some compiled block covers the 128-byte line n of that 4 KB page.
 * A store into such a line takes the helper path, which drops the blocks
 * the store really overlaps (ppc_jit_aarch64_store_hits_code()).
 * SS_JIT_STORE_CHECK=0 turns this off, for comparing. */
uint32_t ppc_jit_code_lines[JIT_PAGES];

static bool jit_store_check_enabled(void) {
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("SS_JIT_STORE_CHECK");
		on = !(e && e[0] == '0');
		if (!on) fprintf(stderr, "PPC-JIT-A64: SS_JIT_STORE_CHECK off\n");
	}
	return on != 0;
}

/* SS_JIT_FULL_FLUSH=1: drop everything when a range touches any block, as
 * before blocks could be dropped one by one. For bisecting. */
static bool jit_full_flush_mode(void) {
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("SS_JIT_FULL_FLUSH");
		on = e && e[0] && e[0] != '0';
	}
	return on != 0;
}

static inline uint32_t jit_bc_first_page(const struct jit_bc_entry *e) {
	return e->pc >> 12;
}

static inline uint32_t jit_bc_last_page(const struct jit_bc_entry *e) {
	const uint64_t last = (uint64_t)e->pc + (uint64_t)(e->n_insns > 0 ? e->n_insns : 1) * 4u - 1;
	return last > 0xffffffffu ? JIT_PAGES - 1 : (uint32_t)(last >> 12);
}

/* The link that follows entry idx in the list of the given page */
static inline int *jit_page_link(int idx, uint32_t page) {
	struct jit_bc_entry *e = &jit_bc_pool[idx];
	return &e->page_next[page == jit_bc_first_page(e) ? 0 : 1];
}

/* The 128-byte lines of the page that the block covers */
static uint32_t jit_block_lines(const struct jit_bc_entry *e, uint32_t page) {
	const uint64_t pstart = (uint64_t)page << 12;
	const uint64_t bstart = e->pc;
	const uint64_t bend = bstart + (uint64_t)(e->n_insns > 0 ? e->n_insns : 1) * 4u;
	const uint64_t s = bstart > pstart ? bstart : pstart;
	const uint64_t t = bend < pstart + 4096 ? bend : pstart + 4096;
	if (s >= t)
		return 0;
	const uint32_t l0 = (uint32_t)(s - pstart) >> 7, l1 = (uint32_t)(t - 1 - pstart) >> 7;
	return (l1 == 31 ? 0xffffffffu : (2u << l1) - 1) & ~((1u << l0) - 1);
}

/* Recompute a page's lines from the blocks still on it */
static void jit_page_lines_update(uint32_t page) {
	uint32_t lines = 0;
	if (jit_store_check_enabled())
		for (int k = jit_page_head[page]; k; k = *jit_page_link(k - 1, page))
			lines |= jit_block_lines(&jit_bc_pool[k - 1], page);
	ppc_jit_code_lines[page] = lines;
}

static void jit_page_add(int idx) {
	struct jit_bc_entry *e = &jit_bc_pool[idx];
	const uint32_t p0 = jit_bc_first_page(e), p1 = jit_bc_last_page(e);
	e->page_next[0] = jit_page_head[p0];
	jit_page_head[p0] = idx + 1;
	e->page_next[1] = 0;
	if (p1 != p0) {
		e->page_next[1] = jit_page_head[p1];
		jit_page_head[p1] = idx + 1;
	}
	if (jit_store_check_enabled()) {
		ppc_jit_code_lines[p0] |= jit_block_lines(e, p0);
		if (p1 != p0)
			ppc_jit_code_lines[p1] |= jit_block_lines(e, p1);
	}
}

static void jit_page_unlink(int idx, uint32_t page) {
	int *link = &jit_page_head[page];
	while (*link) {
		if (*link - 1 == idx) {
			*link = *jit_page_link(idx, page);
			return;
		}
		link = jit_page_link(*link - 1, page);
	}
}

static void jit_page_remove(int idx) {
	const uint32_t p0 = jit_bc_first_page(&jit_bc_pool[idx]), p1 = jit_bc_last_page(&jit_bc_pool[idx]);
	jit_page_unlink(idx, p0);
	jit_page_lines_update(p0);
	if (p1 != p0) {
		jit_page_unlink(idx, p1);
		jit_page_lines_update(p1);
	}
}

/* PCs where not even the first instruction compiles, so that the
 * interpreter's every visit does not try again (and use up code space on a
 * prologue and epilogue). Cleared with the cache, and when code in their
 * span changes. Entries are pc | 1. */
#define JIT_NC_SIZE 4096
static uint32_t jit_nc_pc[JIT_NC_SIZE];
static uint64_t jit_nc_min = UINT64_MAX;
static uint64_t jit_nc_max = 0;

static void jit_nc_clear(void) {
	if (jit_nc_max == 0) return;
	memset(jit_nc_pc, 0, sizeof(jit_nc_pc));
	jit_nc_min = UINT64_MAX;
	jit_nc_max = 0;
}

/* Code in [start, end) changed: forget the failures there. A compile fails
 * on its first instruction alone, so only entries at those words matter. */
static void jit_nc_clear_range(uint32_t start, uint32_t end) {
	if ((uint64_t)end <= jit_nc_min || (uint64_t)start >= jit_nc_max)
		return;
	if (end - start >= JIT_NC_SIZE * 4u) {
		jit_nc_clear();
		return;
	}
	for (uint32_t pc = start & ~3u; pc < end && pc >= (start & ~3u); pc += 4) {
		uint32_t *slot = &jit_nc_pc[(pc >> 2) & (JIT_NC_SIZE - 1)];
		if (*slot == (pc | 1))
			*slot = 0;
	}
}

static void jit_bc_flush(void) {
	jit_nc_clear();
	jit_jc_clear();
	for (int i = 0; i < jit_bc_pool_next; i++)
		if (jit_bc_pool[i].code) {
			jit_page_head[jit_bc_first_page(&jit_bc_pool[i])] = 0;
			jit_page_head[jit_bc_last_page(&jit_bc_pool[i])] = 0;
			ppc_jit_code_lines[jit_bc_first_page(&jit_bc_pool[i])] = 0;
			ppc_jit_code_lines[jit_bc_last_page(&jit_bc_pool[i])] = 0;
		}
	for (int i = 0; i < JIT_BC_BUCKETS; i++) jit_bc_heads[i] = -1;
	jit_bc_pool_next = 0;
	jit_bc_free = -1;
	jit_bc_live = 0;
	/* Also clear chain patch sites — all recorded epilogues are now invalid */
	for (int i = 0; i < JIT_BC_BUCKETS; i++) chain_site_heads[i] = -1;
	chain_site_pool_next = 0;
	chain_site_free = -1;
	jit_compile_sites = -1;
}

static bool jit_chain_enabled(void) {
#if PPC_A64_JIT_VERIFY
	return false;	/* the checker runs one block at a time */
#endif
	static int enabled = -1;
	if (enabled < 0) {
		const char *disable = getenv("SS_DISABLE_JIT_CHAIN");
		enabled = !(disable && disable[0] && disable[0] != '0');
	}
	return enabled != 0;
}

/* SS_JIT_CHAIN_BACK=0: branches back always return to the dispatcher */
static bool jit_chain_back_enabled(void) {
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("SS_JIT_CHAIN_BACK");
		on = !(e && e[0] == '0');
	}
	return on && jit_chain_enabled();
}

/* SS_JIT_JUMP_CACHE=0: blr and bctr always return to the dispatcher */
static bool jit_jump_cache_enabled(void) {
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("SS_JIT_JUMP_CACHE");
		on = !(e && e[0] == '0');
	}
	return on && jit_chain_enabled();
}

/* Point a site at chain_code. Writes inside the block being compiled are
 * made visible with the rest of it; other writes are noted. */
static bool jit_site_link(struct jit_chain_site *site, uint32_t *chain_code, bool note) {
	uint8_t *cc = (uint8_t *)chain_code;
	uint8_t *pl = (uint8_t *)site->patch_loc;
	const int64_t off = (int64_t)(cc - pl);
	/* Both ends in the cache, and within the reach of B (128 MB) */
	if (!cc || cc < jit_cache_base || cc >= jit_cache_base + jit_cache_size ||
	    pl < jit_cache_base || pl >= jit_cache_base + jit_cache_size ||
	    off < -(1 << 27) || off >= (1 << 27))
		return false;
	*site->patch_loc = 0x14000000 | ((uint32_t)(off >> 2) & 0x3FFFFFF); /* B offset */
	if (note)
		jit_note_written(site->patch_loc, sizeof(uint32_t));
	site->linked = true;
	jit_stats.links++;
	return true;
}

/* Give a linked site its epilogue word back: it returns to the dispatcher */
static void jit_site_unlink(struct jit_chain_site *site) {
	if (!site->linked) return;
	*site->patch_loc = site->orig;
	jit_note_written(site->patch_loc, sizeof(uint32_t));
	site->linked = false;
	jit_stats.unlinks++;
}

/* Record the epilogue just emitted at patch_loc as an exit to target_pc of
 * the block being compiled. -1 when the pool is full: the exit then never
 * chains, which is slower but correct. */
static int jit_site_new(uint32_t target_pc, uint32_t *patch_loc) {
	int s;
	if (chain_site_free >= 0) {
		s = chain_site_free;
		chain_site_free = chain_site_pool[s].next;
	} else if (chain_site_pool_next < JIT_SITE_POOL)
		s = chain_site_pool_next++;
	else {
		jit_stats.sites_full++;
		return -1;
	}
	struct jit_chain_site *site = &chain_site_pool[s];
	const int bucket = (target_pc >> 2) & JIT_BC_MASK;
	site->target_pc  = target_pc;
	site->patch_loc  = patch_loc;
	site->orig       = *patch_loc;
	site->owner      = -1;
	site->linked     = false;
	site->owner_next = jit_compile_sites;
	jit_compile_sites = s;
	site->next = chain_site_heads[bucket];
	chain_site_heads[bucket] = s;
	return s;
}

/* Take site s out of its target's bucket and put it on the free list */
static void jit_site_free(int s) {
	int *link = &chain_site_heads[(chain_site_pool[s].target_pc >> 2) & JIT_BC_MASK];
	while (*link >= 0) {
		if (*link == s) {
			*link = chain_site_pool[s].next;
			break;
		}
		link = &chain_site_pool[*link].next;
	}
	chain_site_pool[s].patch_loc = NULL;
	chain_site_pool[s].linked = false;
	chain_site_pool[s].next = chain_site_free;
	chain_site_free = s;
}

/* Free a list of sites linked through owner_next, unlinking them first */
static void jit_sites_release(int s) {
	while (s >= 0) {
		const int n = chain_site_pool[s].owner_next;
		jit_site_unlink(&chain_site_pool[s]);
		jit_site_free(s);
		s = n;
	}
}

/* When a new block is inserted at pc with chain_code, link every exit of
 * other blocks that goes to pc and is not linked yet. */
static void patch_chain_sites(uint32_t pc, uint32_t *chain_code) {
	if (!chain_code) return;
	for (int s = chain_site_heads[(pc >> 2) & JIT_BC_MASK]; s >= 0; s = chain_site_pool[s].next) {
		struct jit_chain_site *site = &chain_site_pool[s];
		if (site->target_pc == pc && !site->linked)
			jit_site_link(site, chain_code, true);
	}
}

/* Drop one block: see the top of this section. The caller has the code
 * cache open for writing and syncs what was written. */
static void jit_bc_drop(int idx) {
	struct jit_bc_entry *e = &jit_bc_pool[idx];
	const uint32_t pc = e->pc;
	const int bucket = (pc >> 2) & JIT_BC_MASK;
	jit_jc_forget(pc);
	for (int s = chain_site_heads[bucket]; s >= 0; s = chain_site_pool[s].next)
		if (chain_site_pool[s].target_pc == pc)
			jit_site_unlink(&chain_site_pool[s]);
	jit_sites_release(e->sites);
	e->sites = -1;
	for (int *link = &jit_bc_heads[bucket]; *link >= 0; link = &jit_bc_pool[*link].next)
		if (*link == idx) {
			*link = e->next;
			break;
		}
	jit_page_remove(idx);
	e->code = NULL;
	e->chain_code = NULL;
	e->dying = false;
	e->next = jit_bc_free;
	jit_bc_free = idx;
	jit_bc_live--;
	jit_stats.dropped++;
}

static const struct jit_bc_entry *jit_bc_lookup(uint32_t pc) {
	int idx = jit_bc_heads[(pc >> 2) & JIT_BC_MASK];
	while (idx >= 0) {
		if (jit_bc_pool[idx].pc == pc && jit_bc_pool[idx].code)
			return &jit_bc_pool[idx];
		idx = jit_bc_pool[idx].next;
	}
	return NULL;
}

static bool jit_bc_full(void) {
	return jit_bc_free < 0 && jit_bc_pool_next >= JIT_BC_POOL;
}

/* Called inside the compile's write window. The sites recorded during the
 * compile become the block's. */
static void jit_bc_insert(uint32_t pc, uint32_t *code, uint32_t *chain_code, bool complete, int n_insns) {
	const int bucket = (pc >> 2) & JIT_BC_MASK;
	/* A block already compiled at pc would have been returned instead of
	 * compiling this one; drop it if there is one all the same. */
	for (int idx = jit_bc_heads[bucket]; idx >= 0; idx = jit_bc_pool[idx].next)
		if (jit_bc_pool[idx].pc == pc) {
			jit_bc_drop(idx);
			break;
		}
	/* jit_compile_block() flushes before it compiles when the pool is full,
	 * so there is always room here. Flushing here instead, as this once did,
	 * reset the write pointer while the block being inserted still pointed
	 * at its code further on (and could branch straight into older blocks):
	 * later compiles overwrote both, and running the block ran whatever was
	 * compiled there since. */
	int idx;
	if (jit_bc_free >= 0) {
		idx = jit_bc_free;
		jit_bc_free = jit_bc_pool[idx].next;
	} else if (jit_bc_pool_next < JIT_BC_POOL)
		idx = jit_bc_pool_next++;
	else {
		jit_sites_release(jit_compile_sites);
		jit_compile_sites = -1;
		return;
	}
	struct jit_bc_entry *e = &jit_bc_pool[idx];
	e->pc         = pc;
	e->code       = code;
	e->chain_code = chain_code;
	e->complete   = complete;
	e->n_insns    = n_insns;
	e->dying      = false;
	e->sites      = jit_compile_sites;
	for (int s = jit_compile_sites; s >= 0; s = chain_site_pool[s].owner_next)
		chain_site_pool[s].owner = idx;
	jit_compile_sites = -1;
	e->next = jit_bc_heads[bucket];
	jit_bc_heads[bucket] = idx;
	jit_page_add(idx);
	jit_bc_live++;
	jit_jc_set(pc, chain_code);
	/* Link the exits of older blocks that were waiting for this PC */
	patch_chain_sites(pc, chain_code);
}

/* SS_JIT_CHECK=1: after every range that drops blocks, check that no live
 * block overlaps it and that no exit is still linked to a dropped PC; every
 * 128th such range, and every 1024th insert, check all of it: every live
 * block is in the hash table and on its pages, and every site is held by a
 * live block and holds what it should, B to its target's chain entry when
 * linked, its epilogue word when not. Stops the emulator on the first failure. */
static bool jit_check_enabled(void) {
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("SS_JIT_CHECK");
		on = e && e[0] && e[0] != '0';
		if (on) fprintf(stderr, "PPC-JIT-A64: SS_JIT_CHECK on\n");
	}
	return on != 0;
}

static void jit_check_fail(const char *what, uint32_t a, uint32_t b) {
	fprintf(stderr, "PPC-JIT-A64-CHECK: %s (%08x %08x)\n", what, a, b);
	abort();
}

static void jit_check_range(uint32_t start, uint32_t end, const int *dropped, int n) {
	const uint32_t p0 = start >> 12, p1 = (end - 1) >> 12;
	if (p1 - p0 < 256)
		for (uint32_t p = p0; p <= p1; p++)
			for (int k = jit_page_head[p]; k; k = *jit_page_link(k - 1, p)) {
				const struct jit_bc_entry *e = &jit_bc_pool[k - 1];
				if (!e->code)
					jit_check_fail("dropped block still on a page", e->pc, p << 12);
				if (e->pc < end && (uint64_t)e->pc + (uint64_t)e->n_insns * 4u > start)
					jit_check_fail("live block overlaps the invalidated range", e->pc, start);
			}
	for (int i = 0; i < n; i++) {
		const uint32_t pc = jit_bc_pool[dropped[i]].pc;
		if (jit_bc_lookup(pc))
			continue;	/* compiled again at once: cannot happen here, but not wrong */
		for (int s = chain_site_heads[(pc >> 2) & JIT_BC_MASK]; s >= 0; s = chain_site_pool[s].next) {
			const struct jit_chain_site *site = &chain_site_pool[s];
			if (site->target_pc == pc && (site->linked || *site->patch_loc != site->orig))
				jit_check_fail("exit still linked to a dropped pc", pc, *site->patch_loc);
		}
	}
}

static void jit_check_tables(uint32_t start, uint32_t end) {
	jit_stats.checks++;
	int live = 0;
	for (int i = 0; i < jit_bc_pool_next; i++) {
		const struct jit_bc_entry *e = &jit_bc_pool[i];
		if (!e->code) continue;
		live++;
		if (jit_bc_lookup(e->pc) != e)
			jit_check_fail("live block not found by its pc", e->pc, i);
		if (e->dying)
			jit_check_fail("live block still marked dying", e->pc, i);
		const uint64_t bend = (uint64_t)e->pc + (uint64_t)e->n_insns * 4u;
		if (start < end && e->pc < end && bend > start)
			jit_check_fail("live block overlaps the invalidated range", e->pc, start);
		for (uint32_t p = jit_bc_first_page(e); p <= jit_bc_last_page(e); p++) {
			int k = jit_page_head[p];
			while (k && k - 1 != i) k = *jit_page_link(k - 1, p);
			if (!k) jit_check_fail("live block missing from its page", e->pc, p << 12);
		}
		for (int s = e->sites; s >= 0; s = chain_site_pool[s].owner_next)
			if (chain_site_pool[s].owner != i || !chain_site_pool[s].patch_loc)
				jit_check_fail("site in a block's list not held by it", e->pc, s);
	}
	if (live != jit_bc_live)
		jit_check_fail("live block count", live, jit_bc_live);
	for (int s = 0; s < chain_site_pool_next; s++) {
		const struct jit_chain_site *site = &chain_site_pool[s];
		if (!site->patch_loc) continue;
		if (site->owner < 0 || !jit_bc_pool[site->owner].code)
			jit_check_fail("site held by no live block", site->target_pc, s);
		int k = chain_site_heads[(site->target_pc >> 2) & JIT_BC_MASK];
		while (k >= 0 && k != s) k = chain_site_pool[k].next;
		if (k < 0)
			jit_check_fail("site missing from its target's bucket", site->target_pc, s);
		if (site->linked) {
			const struct jit_bc_entry *t = jit_bc_lookup(site->target_pc);
			if (!t)
				jit_check_fail("linked site to a pc with no block", site->target_pc, s);
			const int64_t off = (int64_t)((uint8_t *)t->chain_code - (uint8_t *)site->patch_loc);
			if (*site->patch_loc != (0x14000000 | ((uint32_t)(off >> 2) & 0x3FFFFFF)))
				jit_check_fail("linked site does not branch to its target", site->target_pc, *site->patch_loc);
		} else if (*site->patch_loc != site->orig)
			jit_check_fail("unlinked site lost its epilogue word", site->target_pc, *site->patch_loc);
	}
	for (int j = 0; j < JIT_JC_SIZE; j++) {
		const struct jit_jc_entry *jc = &jit_jc[j];
		if (jc->pc == 1) continue;
		if (jit_jc_index(jc->pc) != (uint32_t)j)
			jit_check_fail("jump cache entry in the wrong slot", jc->pc, j);
		const struct jit_bc_entry *t = jit_bc_lookup(jc->pc);
		if (!t || t->chain_code != jc->chain_code)
			jit_check_fail("jump cache entry names no live block", jc->pc, j);
	}
}

/* ---- Register offsets in powerpc_registers ----
   Taken from this tree's structure. The fields are used with LDR/STR
   unsigned-offset forms, which need the offset to be a multiple of the
   access size and small enough to encode: checked below. */
#define PPCR_OFF(f) ((uint32_t)offsetof(powerpc_registers, f))
#define PPCR_GPR(n) (PPCR_OFF(gpr) + (uint32_t)(n) * 4)
#define PPCR_CR     PPCR_OFF(cr)
#define PPCR_XER    PPCR_OFF(xer)
/* XER is a class {uint8 so, ov, ca, byte_count} — use byte offsets */
#define PPCR_XER_SO   (PPCR_XER + 0)
#define PPCR_XER_OV   (PPCR_XER + 1)
#define PPCR_XER_CA   (PPCR_XER + 2)
#define PPCR_XER_CNT  (PPCR_XER + 3)
#define PPCR_VRSAVE PPCR_OFF(vrsave)
#define PPCR_FPSCR  PPCR_OFF(fpscr)
#define PPCR_LR     PPCR_OFF(lr)
#define PPCR_CTR    PPCR_OFF(ctr)
#define PPCR_PC     PPCR_OFF(pc)
/* The flags word: basic_spcflags's first member is its uint32 mask */
#define PPCR_SPCFLAGS PPCR_OFF(spcflags)
static_assert(offsetof(powerpc_registers, spcflags) % 4 == 0 && offsetof(powerpc_registers, spcflags) < 4096 * 4, "spcflags in LDR range");
static_assert(sizeof(powerpc_cr_register) == 4, "CR is read as one word");
static_assert(sizeof(powerpc_xer_register) == 4, "XER fields are read as bytes so, ov, ca, byte_count");
static_assert(offsetof(powerpc_registers, gpr) == 0, "GPRs first");
static_assert(offsetof(powerpc_registers, cr) % 4 == 0 && offsetof(powerpc_registers, pc) < 4096 * 4, "word fields in LDR range");
static_assert(offsetof(powerpc_registers, fpr) % 8 == 0 && offsetof(powerpc_registers, fpr) + 32 * 8 < 4096 * 8, "FPRs in LDR D range");
static_assert(offsetof(powerpc_registers, vr) % 16 == 0 && offsetof(powerpc_registers, vr) + 32 * 16 < 4096 * 16, "VRs in LDR Q range");



/* Host register assignments */
#define RCR0    19   /* x19 = pending CR0 result (callee-saved) */
#define RSTATE  20   /* x20 = regs pointer (callee-saved) */
#define RTMP0    0
#define RTMP1    1
#define RTMP2    2
#define RTMP3    3
#define RTMP4    4

/* FPR[n] is a 64-bit double */
#define PPCR_FPR(n) (PPCR_OFF(fpr) + (uint32_t)(n) * 8)

/* ARM64 FP register helpers */
/* LDR Dt, [Xn, #imm] (64-bit FP load, unsigned offset scaled by 8) */
static void emit_load_fpr(int fd, int fpr_num) {
	/* LDR Dt, [RSTATE, #offset] */
	uint32_t off = PPCR_FPR(fpr_num);
	emit32(0xFD400000 | ((off / 8) << 10) | (RSTATE << 5) | fd);
}

/* STR Dt, [Xn, #imm] */
static void emit_store_fpr(int fs, int fpr_num) {
	uint32_t off = PPCR_FPR(fpr_num);
	emit32(0xFD000000 | ((off / 8) << 10) | (RSTATE << 5) | fs);
}

/* ---- PPC instruction field extraction ---- */
static inline uint32_t PPC_OPC(uint32_t op)  { return op >> 26; }
static inline uint32_t PPC_RD(uint32_t op)   { return (op >> 21) & 0x1F; }
static inline uint32_t PPC_RS(uint32_t op)   { return (op >> 21) & 0x1F; }
static inline uint32_t PPC_RA(uint32_t op)   { return (op >> 16) & 0x1F; }
static inline uint32_t PPC_RB(uint32_t op)   { return (op >> 11) & 0x1F; }
static inline int16_t  PPC_SIMM(uint32_t op) { return (int16_t)(op & 0xFFFF); }
static inline uint16_t PPC_UIMM(uint32_t op) { return (uint16_t)(op & 0xFFFF); }
static inline uint32_t PPC_XO(uint32_t op)   { return (op >> 1) & 0x3FF; }

/* ---- Emit helpers ---- */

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
static bool ra_enabled = false;          /* enabled only for straight-line blocks */

static void ra_reset(void) {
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
static int ra_load(int n) {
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
static int ra_store(int n) {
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
static void ra_flush_all(void) {
	for (int i = 0; i < RA_NUM_REGS; i++) {
		if (ra_host_to_ppc[i] >= 0 && ra_dirty[i])
			a64_str_w_imm(RA_FIRST_REG + i, RSTATE, PPCR_GPR(ra_host_to_ppc[i]));
	}
}

static void emit_load_gpr(int rd, int n) {
	if (ra_enabled) {
		int host = ra_load(n);
		if (rd != host) a64_mov_w_reg(rd, host);
		return;
	}
	a64_ldr_w_imm(rd, RSTATE, PPCR_GPR(n));
}

static void emit_store_gpr(int rs, int n) {
	if (ra_enabled) {
		int host = ra_store(n);
		if (rs != host) a64_mov_w_reg(host, rs);
		return;
	}
	a64_str_w_imm(rs, RSTATE, PPCR_GPR(n));
}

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

/* Emit LSR Xd,Xn,#imm (64-bit logical shift right, 1 <= imm <= 63) */
static void emit_lsr64_imm(int rd, int rn, int imm) {
	if (imm <= 0 || imm >= 64) return;
	emit32(0xD3400000 | (imm << 16) | (63 << 10) | (rn << 5) | rd);
}

/* Load a 64-bit immediate into a 64-bit register (MOVZ + up to 3 MOVK) */
static void emit_load_imm64(int rd, uint64_t imm) {
	uint16_t p[4];
	for (int i = 0; i < 4; i++) p[i] = (imm >> (i * 16)) & 0xFFFF;
	int first = 0;
	for (int i = 0; i < 4; i++) { if (p[i]) { first = i; break; } }
	a64_movz(rd, p[first], first);
	for (int i = 0; i < 4; i++)
		if (i != first && p[i]) a64_movk(rd, p[i], i);
}

static void emit_load_imm32(int rd, int32_t imm) {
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
static void emit_or_xer_so_into_cr_nibble(int reg) {
	int tmp = (reg == RTMP0) ? RTMP1 : RTMP0;
	emit_read_xer_so(tmp);
	emit32(0x2A000000 | (tmp << 16) | (reg << 5) | reg); /* ORR Wd, Wreg, Wtmp */
}

static void emit_update_cr0(int result_reg) {
	/* Simple approach: compute CR0 nibble with conditional instructions */
	/* Compare result with 0 */
	emit32(0x7100001F | (result_reg << 5)); /* CMP Wn, #0 */
	/* CR0 = 0 by default */
	a64_movz(RTMP2, 0, 0);
	/* MOV W(RTMP0), #8; MOV W(RTMP1), #4; MOV W(RTMP2), #2 */
	/* CSEL based on condition */
	/* Simplest: use three conditional moves */
	a64_movz(RTMP2, 0, 0);
	emit_load_imm32(RTMP0, 8); /* LT value */
	emit_load_imm32(RTMP1, 4); /* GT value */
	/* CSEL RTMP2, RTMP0, RTMP2, LT (if signed less than) */
	emit32(0x1A800000 | (RTMP2 << 16) | (0xB << 12) | (RTMP0 << 5) | RTMP2); /* CSEL Wd,Wn,Wm,LT */
	/* CSEL RTMP2, RTMP1, RTMP2, GT (if signed greater than) */
	emit32(0x1A800000 | (RTMP2 << 16) | (0xC << 12) | (RTMP1 << 5) | RTMP2); /* CSEL Wd,Wn,Wm,GT */
	/* If EQ, set to 2 */
	emit_load_imm32(RTMP0, 2);
	emit32(0x1A800000 | (RTMP2 << 16) | (0x0 << 12) | (RTMP0 << 5) | RTMP2); /* CSEL Wd,Wn,Wm,EQ */
	/* OR in XER[SO] as bit 0 */
	emit_or_xer_so_into_cr_nibble(RTMP2);
	/* Shift nibble into CR0 position (bits 31:28) */
	emit_load_imm32(RTMP0, 28);
	emit32(0x1AC02000 | (RTMP0 << 16) | (RTMP2 << 5) | RTMP2); /* LSL Wd,Wn,Wm */
	/* Load CR, clear CR0 field, OR in new value */
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_CR);
	emit_load_imm32(RTMP1, 0x0FFFFFFF);
	emit32(0x0A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* AND */
	emit32(0x2A000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); /* ORR */
	a64_str_w_imm(RTMP0, RSTATE, PPCR_CR);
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

/* Sync PPC FPSCR rounding mode (bits 30-31) to ARM64 FPCR (bits 22-23).
   PPC RN: 0=nearest, 1=toward zero, 2=+inf, 3=-inf
   ARM64 RMode: 0=nearest, 3=toward zero, 1=+inf, 2=-inf
   Called after any FPSCR write that might change the RN field. */
static void emit_sync_fpscr_rounding(void) {
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_FPSCR);
	/* Extract PPC RN field: bits 30-31 (least significant 2 bits of FPSCR) */
	emit32(0x12000400 | (RTMP0 << 5) | RTMP0); /* AND Wd, Wn, #3 */
	/* Map PPC RN to ARM64 RMode via conditional moves */
	a64_mov_reg(RTMP1, RTMP0); /* save PPC RN */
	a64_movz(RTMP0, 0, 0); /* default: ARM nearest (PPC 0 → ARM 0) */
	emit_load_imm32(RTMP2, 3);
	emit32(0x7100043F | (RTMP1 << 5)); /* CMP Wn, #1 */
	emit32(0x1A800000 | (RTMP0 << 16) | (0x0 << 12) | (RTMP2 << 5) | RTMP0); /* CSEL 3 if EQ (PPC zero→ARM 3) */
	emit_load_imm32(RTMP2, 1);
	emit32(0x7100083F | (RTMP1 << 5)); /* CMP Wn, #2 */
	emit32(0x1A800000 | (RTMP0 << 16) | (0x0 << 12) | (RTMP2 << 5) | RTMP0); /* CSEL 1 if EQ (PPC +inf→ARM 1) */
	emit_load_imm32(RTMP2, 2);
	emit32(0x71000C3F | (RTMP1 << 5)); /* CMP Wn, #3 */
	emit32(0x1A800000 | (RTMP0 << 16) | (0x0 << 12) | (RTMP2 << 5) | RTMP0); /* CSEL 2 if EQ (PPC -inf→ARM 2) */
	/* Shift to FPCR RMode position (bits 22-23) */
	emit_load_imm32(RTMP1, 22);
	emit32(0x1AC02000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* LSL */
	/* Read FPCR, clear RMode bits, set new value */
	emit32(0xD53B4400 | RTMP1); /* MRS Xt, FPCR */
	emit_load_imm32(RTMP2, ~(3 << 22));
	emit32(0x0A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* AND: clear RMode */
	emit32(0x2A000000 | (RTMP0 << 16) | (RTMP1 << 5) | RTMP1); /* ORR: set new RMode */
	emit32(0xD51B4400 | RTMP1); /* MSR FPCR, Xt */
}


/* Load effective address: if rA==0, use 0; otherwise load GPR[rA].
   Always puts result in RTMP0. */
static void emit_load_ea_base(int ra_num) {
	if (ra_num == 0) {
		a64_movz(RTMP0, 0, 0);
	} else {
		emit_load_gpr(RTMP0, ra_num);
	}
}

static void patch_bcond(uint32_t *loc, uint8_t cond, uint32_t *target) {
	int32_t off = (int32_t)((uint8_t *)target - (uint8_t *)loc);
	*loc = 0x54000000 | (((off >> 2) & 0x7FFFF) << 5) | (cond & 0xF);
}

static void emit_cmp_w_imm(int rn, uint32_t imm) {
	emit32(0x7100001F | ((imm & 0xFFF) << 10) | (rn << 5)); /* CMP Wn,#imm */
}

static void emit_add_w_imm(int rd, int rn, uint32_t imm) {
	emit32(0x11000000 | ((imm & 0xFFF) << 10) | (rn << 5) | rd); /* ADD Wd,Wn,#imm */
}

extern uint32_t RAMBase;
extern uint32_t RAMSize;
extern uint32_t ROMBase;

/* X16 = host address of guest address 0 (MOVZ X16,#0x4000,LSL #32 for the
 * usual NATMEM_OFFSET). Nothing when guest and host addresses are the same. */
static void emit_membase(void) {
	if (jit_membase)
		emit_load_imm64(RMEMBASE, jit_membase);
}

/* Register-offset load/store of guest address Wea: [X16, Wea, UXTW], or
 * [Xea] when guest and host addresses are the same. size: 1, 2, 4 or 8. */
static void emit_guest_ldr(int size, int ea_reg, int rt) {
	if (!jit_membase) {
		emit32((size == 1 ? 0x39400000 : size == 2 ? 0x79400000 : size == 4 ? 0xB9400000 : 0xF9400000) | (ea_reg << 5) | rt);
		return;
	}
	emit32((size == 1 ? 0x38604800 : size == 2 ? 0x78604800 : size == 4 ? 0xB8604800 : 0xF8604800) | (ea_reg << 16) | (RMEMBASE << 5) | rt);
}

static void emit_guest_str(int size, int ea_reg, int rt) {
	if (!jit_membase) {
		emit32((size == 1 ? 0x39000000 : size == 2 ? 0x79000000 : size == 4 ? 0xB9000000 : 0xF9000000) | (ea_reg << 5) | rt);
		return;
	}
	emit32((size == 1 ? 0x38204800 : size == 2 ? 0x78204800 : size == 4 ? 0xB8204800 : 0xF8204800) | (ea_reg << 16) | (RMEMBASE << 5) | rt);
}

static void patch_cond_to_here(uint32_t *loc, uint8_t cond) {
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
		emit32(0x4B000000 | (RTMP3 << 16) | (ea_reg << 5) | RTMP3); /* SUB W3,Wea,W3 = ea-start */
		cmp_reg = RTMP3;
	} else {
		cmp_reg = ea_reg; /* ea - 0 == ea */
	}
	emit_load_imm32(RTMP4, (int32_t)size);
	emit32(0x6B000000 | (RTMP4 << 16) | (cmp_reg << 5) | 31); /* CMP Wcmp,Wsize */
	valid_locs[(*valid_count)++] = jit_code_ptr; emit32(0); /* B.LO valid */
}

static void emit_branch_if_ea_in_range(int ea_reg, uint32_t start, uint32_t end_exclusive, uint32_t **valid_locs, int *valid_count) {
	if (end_exclusive <= start)
		return;
	emit_branch_if_ea_in_range_size(ea_reg, start, end_exclusive - start, valid_locs, valid_count);
}

static void emit_direct_access_valid_check(int ea_reg, uint32_t access_size, bool allow_rom, bool store, uint32_t **valid_locs, int *valid_count) {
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

/* A store into a line that holds compiled code branches to slow, whose
 * helper drops the blocks it overlaps (see ppc_jit_code_lines). Only the
 * line of the first byte is looked at, unless cross_size is given: then a
 * store of that many bytes that runs into the next line branches to slow
 * too. W3/W4 are free here, as in the range checks. */
static void emit_code_line_check(int ea_reg, uint32_t *slow, uint32_t cross_size) {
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
	emit32(0x1AC02400 | (RTMP4 << 16) | (RTMP3 << 5) | RTMP3);          /* LSR W3,W3,W4 (by bits 7-11 of ea) */
	const int32_t back = (int32_t)(slow - jit_code_ptr);
	emit32(0x37000000 | (((uint32_t)back & 0x3FFF) << 5) | RTMP3);      /* TBNZ W3,#0,slow */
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

/* lfs's result for a word in W1 that is a NaN, into D0: the word's bits, widened, as the interpreter's
 * fp_load_single_convert does (FCVT would quiet a signalling NaN, and set
 * FPSR.IOC). Clobbers x2 and x3. */
static void emit_load_single_special(void) {
	emit32(0xD3400000 | (35 << 16) | (22 << 10) | (RTMP1 << 5) | RTMP2);     /* UBFIZ X2,X1,#29,#23 */
	emit32(0xB2400000 | (12 << 16) | (10 << 10) | (RTMP2 << 5) | RTMP2);     /* ORR X2,X2,#0x7FF0000000000000 */
	emit32(0x53007C00 | (31 << 16) | (RTMP1 << 5) | RTMP3);                  /* LSR W3,W1,#31 */
	emit32(0xAA000000 | (RTMP3 << 16) | (63 << 10) | (RTMP2 << 5) | RTMP2);  /* ORR X2,X2,X3,LSL #63 */
	emit32(0x9E670000 | (RTMP2 << 5) | 0);                                   /* FMOV D0,X2 */
}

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
 * guest's rounding mode. It tests the result only: whenever an operand is a
 * NaN or an infinity, or fdiv's divisor a zero, the result is out of the
 * usual range too. Every other case, and mffs and mtfsf, which read or
 * write the FPSCR whole, call the interpreter's own instruction
 * (sheepshaver_jit_fp_interp), the other cases from a stub after the
 * block's last exit (see jit_fp_stubs). Nothing reads the host's invalid
 * flag (FPSR.IOC): the invalid-operation bits come from the operands. */

static void patch_cbz_to_here(uint32_t *loc, uint32_t insn) {	/* CBZ/CBNZ, imm19 */
	int32_t off = (int32_t)((uint8_t *)jit_code_ptr - (uint8_t *)loc) >> 2;
	*loc = insn | (((uint32_t)off & 0x7FFFF) << 5);
}
static void patch_tbz_to_here(uint32_t *loc, uint32_t insn) {	/* TBZ/TBNZ, imm14 */
	int32_t off = (int32_t)((uint8_t *)jit_code_ptr - (uint8_t *)loc) >> 2;
	*loc = insn | (((uint32_t)off & 0x3FFF) << 5);
}
static void patch_b_to_here(uint32_t *loc) {
	int32_t off = (int32_t)((uint8_t *)jit_code_ptr - (uint8_t *)loc) >> 2;
	*loc = 0x14000000 | ((uint32_t)off & 0x3FFFFFF);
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
static uint32_t *jit_rec_start, *jit_rec_end;

/* Something about to read or write the FPSCR other than through a record */
static inline void jit_fp_record_barrier(void) {
	jit_rec_start = NULL;
}

/* Whether op, compiled, leaves a pending record dead-able: it reads no
 * FPSCR status bit, as non-FP instructions, fsel and the moves, and fcmpu
 * and fcmpo, whose stubs raise VXSNAN and VXVC but read no record; or it
 * writes a record itself. Every other opcode 59 or 63 form is a barrier
 * (mffs and mtfsf, and those left to the interpreter), so that one
 * compiled later is safe until it is added here. Mirrors the case 59 and
 * 63 decoding. */
static bool jit_fp_record_keeps_pending(uint32_t op) {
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
 * x2-x4. */
static void emit_fprf_normal(bool negate) {
	emit_lsr64_imm(RTMP3, RTMP1, 63);
	a64_movz(RTMP4, negate ? 0x08 : 0x04, 0);
	emit32((negate ? 0x1AC02400 : 0x1AC02000) | (RTMP3 << 16) | (RTMP4 << 5) | RTMP4);	/* LSRV/LSLV W4,W4,W3 */
	a64_ldr_w_imm(RTMP2, RSTATE, PPCR_FPSCR);
	emit32(0x33000000 | (20 << 16) | (4 << 10) | (RTMP4 << 5) | RTMP2);	/* BFI W2,W4,#12,#5 */
	a64_str_w_imm(RTMP2, RSTATE, PPCR_FPSCR);
}

/* NaN lanes of the AltiVec floating-point instructions, out of line. A
 * lane of the result that is a NaN goes first through a fix-up after the
 * block's last exit (see emit_vfp_store), which picks the NaN of the
 * sources as the interpreter's model does, and branches back. The test is
 * FMINV and FCMP, then B.VS: the branch is not taken on the common path.
 * The scalar instructions' NaNs go through jit_fp_stubs. */
enum { JIT_NAN_FIXUP_MAX_WORDS = 18 };	/* vmaddfp: three sources */
static struct {
	uint32_t *branch;	/* the B.VS */
	uint32_t *back;		/* where the fix-up returns */
	uint8_t reg[3];		/* D registers holding frA, frB, frC, 0 for none; or vA, vB, vC */
	bool single;
	uint8_t vsrc;		/* AltiVec: the number of sources in reg (2 or 3); 0 for scalar */
	uint8_t vres;		/* AltiVec: the Q register holding the result */
} jit_nan_fixups[512];
static int jit_n_nan_fixups;	/* pending in the block being compiled */

/* The pending fix-ups, here: after the block's last exit */
static void emit_vfp_nan_fixup(int i);
static void emit_nan_fixups(void) {
	for (int i = 0; i < jit_n_nan_fixups; i++) {
		patch_cond_to_here(jit_nan_fixups[i].branch, 6);			/* B.VS here */
		emit_vfp_nan_fixup(i);
	}
	jit_n_nan_fixups = 0;
}

/* Stubs, after the block's last exit, for the cases the compiled code
 * leaves: a call to the interpreter's instruction, or for lfs
 * (load_single), a NaN word widened by its bits. Each is reached from one
 * or two conditional branches, and returns to back. lfs's comes from
 * emit_fp_load. */
enum { JIT_FP_STUB_MAX_WORDS = 12 };	/* MOV, two MOVs, four MOVs, BLR, B */
static struct {
	uint32_t *branch[2];	/* NULL for none */
	uint8_t cond[2];
	uint32_t *back;
	uint32_t opcode;
	bool load_single;	/* lfs: the word, in W1, is a NaN */
	bool vfp_saved;		/* jit_vfp_saved where it branches from */
} jit_fp_stubs[512];
static int jit_n_fp_stubs;	/* pending in the block being compiled */

static bool jit_fp_stubs_full(void) {
	return jit_n_fp_stubs >= (int)(sizeof(jit_fp_stubs) / sizeof(jit_fp_stubs[0]));
}

/* A stub for opcode, reached from b0 (and b1) on c0 (and c1); its back is
 * set when the instruction's code is done. The table must have room. */
static int jit_add_fp_stub(uint32_t *b0, uint8_t c0, uint32_t *b1, uint8_t c1, uint32_t opcode) {
	const int n = jit_n_fp_stubs++;
	jit_fp_stubs[n].branch[0] = b0;
	jit_fp_stubs[n].cond[0] = c0;
	jit_fp_stubs[n].branch[1] = b1;
	jit_fp_stubs[n].cond[1] = c1;
	jit_fp_stubs[n].back = NULL;
	jit_fp_stubs[n].opcode = opcode;
	jit_fp_stubs[n].load_single = false;
	jit_fp_stubs[n].vfp_saved = jit_vfp_saved;
	return n;
}

static bool jit_add_load_single_fixup(uint32_t *branch, uint32_t *back) {
	if (jit_fp_stubs_full())
		return false;
	const int n = jit_add_fp_stub(branch, 6, NULL, 0, 0);	/* B.VS */
	jit_fp_stubs[n].back = back;
	jit_fp_stubs[n].load_single = true;
	return true;
}

/* The interpreter's instruction op, here. Clobbers what a call does. */
static void emit_fp_interp_call(uint32_t op) {
	a64_mov_reg(RTMP0, RSTATE);
	emit_load_imm32(RTMP1, (int32_t)op);
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)sheepshaver_jit_fp_interp);
	emit_blr(RTMP4);	/* BLR x4 */
}

/* The pending stubs, here: after the block's last exit */
static void emit_fp_stubs(void) {
	const bool vfp_saved = jit_vfp_saved;
	for (int i = 0; i < jit_n_fp_stubs; i++) {
		jit_vfp_saved = jit_fp_stubs[i].vfp_saved;
		for (int k = 0; k < 2; k++)
			if (jit_fp_stubs[i].branch[k])
				patch_cond_to_here(jit_fp_stubs[i].branch[k], jit_fp_stubs[i].cond[k]);
		if (jit_fp_stubs[i].load_single)
			emit_load_single_special();
		else
			emit_fp_interp_call(jit_fp_stubs[i].opcode);
		emit32(0x14000000 | ((uint32_t)(jit_fp_stubs[i].back - jit_code_ptr) & 0x3FFFFFF));	/* B back */
	}
	jit_vfp_saved = vfp_saved;
	jit_n_fp_stubs = 0;
}

/* fadd, fsub, fmul, fdiv, fmadd, fmsub, fnmadd and fnmsub, and their
 * single-precision forms (opcode 59), without Rc. The usual case, as the
 * interpreter has it: a double result with a biased exponent from 2 to
 * 0x7fe; for the single forms, from 898 to 1149 (2^-125 up to 2^127) and
 * not halfway between two singles (its low 29 bits not 0x10000000), so
 * that rounding it to single gives the result of one rounding, normal and
 * tiny in no way. The record's operands are in decode order: frA, then
 * frB (frC for fmul); for the multiply-adds frA, frC, frB. */
static bool emit_fp_arith(uint32_t op, bool single) {
	const uint32_t frd = (op >> 21) & 0x1F, fra = (op >> 16) & 0x1F;
	const uint32_t frb = (op >> 11) & 0x1F, frc = (op >> 6) & 0x1F;
	const uint32_t xo5 = (op >> 1) & 0x1F;
	if (jit_fp_stubs_full() || !jit_fp_record_ready())
		return false;
	uint32_t kind;
	int operands = 2;
	bool negate = false;	/* fnmadd, fnmsub: after rounding to single */
	switch (xo5) {
	case 21: case 20: case 18: /* fadd, fsub, fdiv: D0 = A op B */
		emit_load_fpr(1, fra);
		emit_load_fpr(2, frb);
		emit32((xo5 == 21 ? 0x1E602800 : xo5 == 20 ? 0x1E603800 : 0x1E601800) | (2 << 16) | (1 << 5) | 0);
		kind = xo5 == 21 ? JIT_FP_ADD : xo5 == 20 ? JIT_FP_SUB : JIT_FP_DIV;
		break;
	case 25: /* fmul: D0 = A * C */
		emit_load_fpr(1, fra);
		emit_load_fpr(2, frc);
		emit32(0x1E600800 | (2 << 16) | (1 << 5) | 0);
		kind = JIT_FP_MUL;
		break;
	case 29: case 28: case 31: case 30:
		emit_load_fpr(1, fra);
		emit_load_fpr(2, frc);
		emit_load_fpr(3, frb);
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
	emit_fprf_normal(negate);
	emit_fp_record(kind, operands);
	if (single)
		emit32(0x1E624000 | (0 << 5) | 0);							/* FCVT S0,D0 */
	if (negate)
		emit32(0x1E214000 | (single ? 0 : 1 << 22) | (0 << 5) | 0);	/* FNEG S0/D0 */
	if (single)
		emit32(0x1E22C000 | (0 << 5) | 0);							/* FCVT D0,S0 */
	emit_store_fpr(0, frd);
	jit_fp_stubs[n].back = jit_code_ptr;
	return true;
}

/* frsp: in line for frB from 2^-126 up to 2^127 (biased exponent 897 to
 * 1149), whose single is normal and no overflow; the interpreter's
 * otherwise (zeros, denormals, overflow, NaNs, infinities). */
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
	emit32(0x1A800000 | (RTMP4 << 16) | (0xC << 12) | (RTMP3 << 5) | RTMP4);	/* CSEL W4,W3,W4,GT */
	a64_movz(RTMP3, 8, 0);
	emit32(0x1A800000 | (RTMP4 << 16) | (0x4 << 12) | (RTMP3 << 5) | RTMP4);	/* CSEL W4,W3,W4,MI */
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

static void emit_lsl_w_imm(int rd, int rn, uint32_t sh) {
	if (sh == 0) { a64_mov_w_reg(rd, rn); return; }
	emit_load_imm32(RTMP4, sh);
	emit32(0x1AC02000 | (RTMP4 << 16) | (rn << 5) | rd); /* LSL Wd,Wn,Wm */
}

static void emit_lsr_w_imm(int rd, int rn, uint32_t sh) {
	if (sh == 0) { a64_mov_w_reg(rd, rn); return; }
	emit_load_imm32(RTMP4, sh);
	emit32(0x1AC02400 | (RTMP4 << 16) | (rn << 5) | rd); /* LSR Wd,Wn,Wm */
}

static void emit_string_count_guard(uint32_t **guards, int *guard_count, uint32_t byte_index) {
	emit_cmp_w_imm(RTMP3, byte_index + 1);
	guards[(*guard_count)++] = jit_code_ptr;
	emit32(0); /* B.LO done: patched after unrolled transfer */
}

static void emit_lswx_runtime_count(uint32_t rd) {
	uint32_t *guards[127];
	int guard_count = 0;
	emit32(0x39400000 | (PPCR_XER_CNT << 10) | (RSTATE << 5) | RTMP3); /* LDRB count */
	for (uint32_t i = 0; i < 127; i++) {
		emit_string_count_guard(guards, &guard_count, i);
		uint32_t r = (rd + (i >> 2)) & 31;
		uint32_t b = i & 3;
		uint32_t sh = (3 - b) * 8;
		emit32(0x39400000 | (RTMP0 << 5) | RTMP1); /* LDRB byte,[EA] */
		emit_lsl_w_imm(RTMP1, RTMP1, sh);
		if (b == 0) {
			a64_str_w_imm(RTMP1, RSTATE, PPCR_GPR(r));
		} else {
			a64_ldr_w_imm(RTMP2, RSTATE, PPCR_GPR(r));
			emit_load_imm32(RTMP4, (int32_t)~(0xFFu << sh));
			emit32(0x0A000000 | (RTMP4 << 16) | (RTMP2 << 5) | RTMP2); /* clear byte */
			emit32(0x2A000000 | (RTMP1 << 16) | (RTMP2 << 5) | RTMP2); /* merge */
			a64_str_w_imm(RTMP2, RSTATE, PPCR_GPR(r));
		}
		emit_add_w_imm(RTMP0, RTMP0, 1);
	}
	uint32_t *done = jit_code_ptr;
	for (int i = 0; i < guard_count; i++) patch_bcond(guards[i], 3, done); /* LO/CC */
}

static void emit_stswx_runtime_count(uint32_t rs) {
	uint32_t *guards[127];
	int guard_count = 0;
	emit32(0x39400000 | (PPCR_XER_CNT << 10) | (RSTATE << 5) | RTMP3); /* LDRB count */
	for (uint32_t i = 0; i < 127; i++) {
		emit_string_count_guard(guards, &guard_count, i);
		uint32_t r = (rs + (i >> 2)) & 31;
		uint32_t b = i & 3;
		uint32_t sh = (3 - b) * 8;
		a64_ldr_w_imm(RTMP1, RSTATE, PPCR_GPR(r));
		emit_lsr_w_imm(RTMP1, RTMP1, sh);
		emit32(0x39000000 | (RTMP0 << 5) | RTMP1); /* STRB byte,[EA] */
		emit_add_w_imm(RTMP0, RTMP0, 1);
	}
	uint32_t *done = jit_code_ptr;
	for (int i = 0; i < guard_count; i++) patch_bcond(guards[i], 3, done); /* LO/CC */
}

/* ---- AltiVec Vector Register helpers ---- */
/* VR[n] is 128 bits */
#define PPCR_VR(n) (PPCR_OFF(vr) + (uint32_t)(n) * 16)

/* Load 128-bit vector register into ARM64 Q register (NEON) */
static void emit_load_vr(int qd, int vr_num) {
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
static uint32_t jit_vr_flushed;

/* Store ARM64 Q register into VR[n] */
static void emit_store_vr(int qs, int vr_num) {
	uint32_t off = PPCR_VR(vr_num);
	jit_vr_flushed &= ~(1u << vr_num);
	emit32(0x3D800000 | ((off / 16) << 10) | (RSTATE << 5) | qs);
}

/* lvx, lvxl, stvx and stvxl: EA is (rA|0) + rB with the low four bits
 * cleared (AltiVec PEM, the lvx and stvx pages of chapter 6), so the 16
 * bytes stay within one page and one 128-byte line. Inline where lwz is
 * (the regions mapped one to one), else the C helper, which also reaches
 * memory mapped since and otherwise leaves vD alone or drops the store, as
 * the scalar forms do. A VR in regs is four host-endian words, so the bytes
 * are swapped within each word (REV32). Clobbers x0-x4, x16 and v0. */
static void emit_vec_ldst(uint32_t op, bool store) {
	const uint32_t ra = PPC_RA(op), rb = PPC_RB(op), vr = PPC_RD(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit32(0x121C6C00 | (RTMP0 << 5) | RTMP0);                    /* AND W0,W0,#0xFFFFFFF0 */
	uint32_t *valid_locs[12] = {0};
	int valid_count = 0;
	emit_direct_access_valid_check(RTMP0, 16, !store, store, valid_locs, &valid_count);
	uint32_t *slow = jit_code_ptr;
	a64_mov_reg(RTMP1, RTMP0);                                    /* x1 = EA */
	a64_mov_reg(RTMP0, RSTATE);                                   /* x0 = regs */
	emit_load_imm32(RTMP2, (int32_t)vr);                          /* x2 = VR */
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)(store ? (void *)sheepshaver_jit_vec_store : (void *)sheepshaver_jit_vec_load));
	emit_blr(RTMP4);                            /* BLR x4 */
	uint32_t *done = jit_code_ptr; emit32(0);                     /* B done */
	for (int i = 0; i < valid_count; i++)
		patch_cond_to_here(valid_locs[i], 3);
	if (store) {
		emit_code_line_check(RTMP0, slow, 0);
		emit_load_vr(0, vr);
		emit32(0x6E200800);                                       /* REV32 V0.16B,V0.16B */
		emit_membase();
		emit32(jit_membase ? 0x3CA04800 | (RTMP0 << 16) | (RMEMBASE << 5) : 0x3D800000 | (RTMP0 << 5)); /* STR Q0,[X16,W0,UXTW] */
	} else {
		emit_membase();
		emit32(jit_membase ? 0x3CE04800 | (RTMP0 << 16) | (RMEMBASE << 5) : 0x3DC00000 | (RTMP0 << 5)); /* LDR Q0,[X16,W0,UXTW] */
		emit32(0x6E200800);                                       /* REV32 V0.16B,V0.16B */
		emit_store_vr(0, vr);
	}
	patch_bcond(done, 14, jit_code_ptr);
}

static_assert(offsetof(powerpc_registers, vr) + 32 * 16 <= 4096, "VR elements in ADD #imm12 range");

/* lvebx, lvehx and lvewx, and stvebx, stvehx and stvewx: one element of
 * size bytes, at EA = (rA|0) + rB with its low bits cleared to the
 * element's size; the element is the one at EA's offset within its 16
 * bytes (AltiVec PEM, the lvebx, lvehx and lvewx pages, 6-14 to 6-17, and
 * stvebx, stvehx and stvewx, 6-25 to 6-27). The other elements of vD are
 * left as they were, as the interpreter does; the manual leaves them
 * undefined. A VR in regs is four host-endian words, so the element at
 * byte offset e of the 16 lies at e ^ 3 for a byte, e ^ 2 for a halfword
 * and e for a word. Inline where lwz is, else the C helper, as lvx.
 * Clobbers x0-x4 and x16. */
static void emit_vec_elem_ldst(uint32_t op, uint32_t size, bool store) {
	const uint32_t ra = PPC_RA(op), rb = PPC_RB(op), vr = PPC_RD(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	if (size == 2)
		emit32(0x121F7800 | (RTMP0 << 5) | RTMP0);                /* AND W0,W0,#0xFFFFFFFE */
	else if (size == 4)
		emit32(0x121E7400 | (RTMP0 << 5) | RTMP0);                /* AND W0,W0,#0xFFFFFFFC */
	uint32_t *valid_locs[12] = {0};
	int valid_count = 0;
	emit_direct_access_valid_check(RTMP0, size, !store, store, valid_locs, &valid_count);
	uint32_t *slow = jit_code_ptr;
	a64_mov_reg(RTMP1, RTMP0);                                    /* x1 = EA */
	a64_mov_reg(RTMP0, RSTATE);                                   /* x0 = regs */
	emit_load_imm32(RTMP2, (int32_t)vr);                          /* x2 = VR */
	emit_load_imm32(RTMP3, (int32_t)size);                        /* x3 = size */
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)(store ? (void *)sheepshaver_jit_vec_elem_store : (void *)sheepshaver_jit_vec_elem_load));
	emit_blr(RTMP4);                            /* BLR x4 */
	uint32_t *done = jit_code_ptr; emit32(0);                     /* B done */
	for (int i = 0; i < valid_count; i++)
		patch_cond_to_here(valid_locs[i], 3);
	if (store)
		emit_code_line_check(RTMP0, slow, 0);
	/* x2 = the element's offset in regs */
	emit32(0x12000C00 | (RTMP0 << 5) | RTMP2);                    /* AND W2,W0,#15 */
	if (size == 1)
		emit32(0x52000400 | (RTMP2 << 5) | RTMP2);                /* EOR W2,W2,#3 */
	else if (size == 2)
		emit32(0x521F0000 | (RTMP2 << 5) | RTMP2);                /* EOR W2,W2,#2 */
	emit_add_w_imm(RTMP2, RTMP2, PPCR_VR(vr));
	/* STRB/STRH/STR W1,[X20,X2]; with bit 22, the load */
	const uint32_t regs_str = (size == 1 ? 0x38206800 : size == 2 ? 0x78206800 : 0xB8206800) | (RTMP2 << 16) | (RSTATE << 5) | RTMP1;
	const uint32_t rev = size == 2 ? 0x5AC00400 | (RTMP1 << 5) | RTMP1 /* REV16 W1,W1 */
	                   : size == 4 ? 0x5AC00800 | (RTMP1 << 5) | RTMP1 /* REV W1,W1 */ : 0;
	emit_membase();
	if (store) {
		emit32(regs_str | 0x00400000);                            /* LDR* W1,[X20,X2] */
		if (rev) emit32(rev);
		emit_guest_str(size, RTMP0, RTMP1);
	} else {
		emit_guest_ldr(size, RTMP0, RTMP1);
		if (rev) emit32(rev);
		emit32(regs_str);
	}
	patch_bcond(done, 14, jit_code_ptr);
	if (!store)
		jit_vr_flushed &= ~(1u << vr);
}

/* Each byte lane L of vq gets the number of the byte element it holds in
 * regs, L ^ 3: from the first, 3, 2, 1, 0, 7, 6, 5, 4, then those 8 more.
 * Clobbers x1 and x2. */
static void emit_byte_lanes(int q) {
	emit_load_imm64(RTMP1, 0x0405060700010203ULL);
	emit32(0xB205C000 | (RTMP1 << 5) | RTMP2);                    /* ORR X2,X1,#0x0808080808080808 */
	emit32(0x9E670000 | (RTMP1 << 5) | q);                        /* FMOV Dq,X1 */
	emit32(0x4E181C00 | (RTMP2 << 5) | q);                        /* INS Vq.D[1],X2 */
}

/* lvsl and lvsr: byte element i of vD is sh + i, where sh is EA & 15 for
 * lvsl and 16 - (EA & 15) for lvsr, EA = (rA|0) + rB (AltiVec PEM, 6-18
 * and 6-20); nothing is read. In regs byte element i lies at i ^ 3, so
 * lane L gets (L ^ 3) + sh. Clobbers x0-x2, v0 and v1. */
static void emit_vec_lvs(uint32_t op, bool left) {
	const uint32_t ra = PPC_RA(op), rb = PPC_RB(op), vd = PPC_RD(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit32(0x12000C00 | (RTMP0 << 5) | RTMP0);                    /* AND W0,W0,#15 */
	if (!left) {
		emit_load_imm32(RTMP1, 16);
		emit32(0x4B000000 | (RTMP0 << 16) | (RTMP1 << 5) | RTMP0); /* SUB W0,W1,W0 */
	}
	emit_byte_lanes(0);
	emit32(0x4E010C00 | (RTMP0 << 5) | 1);                        /* DUP V1.16B,W0 */
	emit32(0x4E218400);                                           /* ADD V0.16B,V0.16B,V1.16B */
	emit_store_vr(0, vd);
}

/* AltiVec field extraction */
static inline uint32_t VR_VD(uint32_t op) { return (op >> 21) & 0x1F; }
static inline uint32_t VR_VA(uint32_t op) { return (op >> 16) & 0x1F; }
static inline uint32_t VR_VB(uint32_t op) { return (op >> 11) & 0x1F; }
static inline uint32_t VR_VC(uint32_t op) { return (op >> 6) & 0x1F; }

/* AltiVec floating point (AltiVec PEM, chapter 3.2; see ppc-altivec-fp.hpp).
 * With VSCR[NJ] set, a denormal source or result counts as a zero of the
 * same sign. A NaN result follows the AltiVec rules (the first NaN source,
 * quieted, or the default NaN), which NEON does not. So the native op runs
 * on sources flushed when NJ is set; when a lane of the result is a NaN,
 * an out-of-line fix-up after the block's exit (emit_vfp_nan_fixup) puts
 * the AltiVec NaN in that lane, from the sources, which are still those of
 * the instruction since vD is not yet stored. W0 holds VSCR throughout,
 * when something is to be flushed; v28 to v31 are scratch. */
#define VSCR_NJ_BIT 16
static void emit_vfp_load_vscr(void) {
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_OFF(vscr));
}
/* When NJ is set, each lane of the registers in mask (bit n for vn) that
 * is a zero or a denormal becomes a zero of its sign: one whose magnitude
 * is below the smallest normal, 0x00800000. A NaN compares false and stays. */
static void emit_vfp_flush(uint32_t mask) {
	if (!mask)
		return;
	uint32_t *skip = jit_code_ptr; emit32(0);
	emit32(0x4F04441E);	/* MOVI v30.4s, #0x80, LSL #16 */
	for (uint32_t n = 0; n < 4; n++) {
		if (!(mask & (1u << n))) continue;
		emit32(0x6EA0EC00 | (n << 16) | (30 << 5) | 31);	/* FACGT v31.4s, v30.4s, vn.4s */
		emit32(0x6F3F07FF);					/* USHR v31.4s, v31.4s, #1 */
		emit32(0x4E601C00 | (31 << 16) | (n << 5) | n);	/* BIC vn.16b, vn.16b, v31.16b */
	}
	patch_tbz_to_here(skip, 0x36000000 | (VSCR_NJ_BIT << 19) | RTMP0);	/* TBZ w0, #NJ */
}
/* Bit q, for host register vq, when VR vr may hold a denormal */
static uint32_t vfp_to_flush(uint32_t vr, uint32_t q) {
	return (jit_vr_flushed >> vr) & 1 ? 0 : 1u << q;
}
/* Room for one more NaN fix-up in the block */
static bool jit_nan_fixup_room(void) {
	return jit_n_nan_fixups < (int)(sizeof(jit_nan_fixups) / sizeof(jit_nan_fixups[0]));
}
/* Stores the result in vr into vD. A lane of it that is a NaN goes first
 * through the fix-up, which returns here. src: vA, vB and vC, in the
 * order of precedence of their NaNs, nsrc of them. flush_out: flush the
 * result when NJ is set. The caller has checked jit_nan_fixup_room. */
static void emit_vfp_store(uint32_t vr, uint32_t vd, bool flush_out, const uint32_t *src, int nsrc) {
	emit32(0x6EB0F800 | (vr << 5) | 31);	/* FMINV s31, vr.4s: a NaN if any lane is */
	emit32(0x1E3F23E0);						/* FCMP s31, s31 */
	const int n = jit_n_nan_fixups++;
	jit_nan_fixups[n].branch = jit_code_ptr; emit32(0);	/* B.VS fix-up */
	jit_nan_fixups[n].back = jit_code_ptr;
	for (int k = 0; k < 3; k++)
		jit_nan_fixups[n].reg[k] = k < nsrc ? (uint8_t)src[k] : 0;
	jit_nan_fixups[n].single = false;
	jit_nan_fixups[n].vsrc = (uint8_t)nsrc;
	jit_nan_fixups[n].vres = (uint8_t)vr;
	if (flush_out)
		emit_vfp_flush(1u << vr);
	emit_store_vr(vr, vd);
	jit_vr_flushed |= 1u << vd;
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

/* The vector FP instructions that compiled code leaves to the
 * interpreter's model (ppc-altivec-fp.hpp), lane by lane, as the
 * interpreter runs it: the same flush, NaNs and host rounding. */
static void jit_vfp_model(powerpc_registers *r, uint32_t op)
{
	/* The vector instructions change no FPSCR bit: the host flags that the
	 * model raises go, those raised before stay (as execute_vector_fp) */
	const int before = fetestexcept(FE_ALL_EXCEPT);
	altivec_fp::compute(altivec_fp::kind_of(op), r->vr[VR_VA(op)].w, r->vr[VR_VB(op)].w,
						r->vr[VR_VC(op)].w, r->vr[VR_VD(op)].w, r->vscr.get_nj() != 0);
	__asm__ __volatile__ ("");
	const int raised = fetestexcept(FE_ALL_EXCEPT) & ~before;
	if (raised)
		feclearexcept(raised);
}
/* The call, for an instruction writing VR vd. It reads and writes only
 * the VRs and VSCR in regs; x19 to x28, with the cached GPRs, survive it.
 * Under NJ the model leaves no denormal in vD. */
static void emit_vfp_model_call(uint32_t op, uint32_t vd) {
	a64_mov_reg(RTMP0, RSTATE);					/* x0 = regs */
	emit_load_imm32(RTMP1, (int32_t)op);			/* w1 = the instruction */
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)jit_vfp_model);
	emit_blr(RTMP4);			/* BLR x4 */
	jit_vr_flushed |= 1u << vd;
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
static bool jit_rn_tested;				/* the block being compiled has tested RN */
static uint32_t jit_rn_interp_pc = 1;	/* the PC the last such return left at; 1 is no PC */
static void emit_return_to_dispatch(void);
static void lazy_flush_cr0(void);
/* Before an instruction at pc that rounds, once its checks have passed.
 * It uses W0 and X1. */
static void emit_vfp_rn_test(uint32_t pc) {
	if (jit_rn_tested)
		return;
	jit_rn_tested = true;
	/* As isync's return: the block's lazy state, here on both paths */
	jit_fp_record_barrier();
	lazy_flush_cr0();
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_FPSCR);
	emit32(0x7200041F | (RTMP0 << 5));			/* TST w0, #3: FPSCR[RN] */
	uint32_t *nearest = jit_code_ptr;
	emit32(0);									/* B.EQ nearest */
	ra_flush_all();
	emit_load_imm32(RTMP0, (int32_t)pc);
	a64_str_w_imm(RTMP0, RSTATE, PPCR_PC);
	emit_load_imm64(RTMP1, (uint64_t)(uintptr_t)&jit_rn_interp_pc);
	a64_str_w_imm(RTMP0, RTMP1, 0);
	/* Never chained: a block starting at pc would come back here */
	jit_exit_tag = JIT_EXIT_RN;
	emit_return_to_dispatch();
	patch_cond_to_here(nearest, 0x0);			/* EQ */
}

/* The record forms of the vector compares (Rc, 0x400 in the extended
 * opcode) set CR6 from the result in vq, whose lanes are all ones or all
 * zeros: 8 when every lane is true, 2 when none is, 0 otherwise (AltiVec
 * PEM, 2.4.1, Table 2-3, p. 2-7). vcmpbfp. sets only the 2, when every
 * lane is zero (ones false). Uses w1 to w3. */
static void emit_vcmp_cr6(int q, bool ones = true) {
	emit32(0x4E083C00 | (q << 5) | RTMP1);	/* UMOV x1, vq.d[0] */
	emit32(0x4E183C00 | (q << 5) | RTMP2);	/* UMOV x2, vq.d[1] */
	if (ones) emit32(0x8A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP3);	/* AND x3, x1, x2 */
	emit32(0xAA000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1);	/* ORR x1, x1, x2 */
	if (ones) {
		emit32(0xB100047F | (RTMP3 << 5));	/* CMN x3, #1: all ones */
		emit32(0x1A9F17E0 | RTMP3);			/* CSET w3, EQ */
	}
	emit32(0xF100001F | (RTMP1 << 5));		/* CMP x1, #0: all zeros */
	emit32(0x1A9F17E0 | RTMP1);				/* CSET w1, EQ */
	if (ones) {
		emit32(0x0B000800 | (RTMP3 << 16) | (RTMP1 << 5) | RTMP3);	/* ADD w3, w1, w3, LSL #2 */
		emit32(0x531F7800 | (RTMP3 << 5) | RTMP3);	/* LSL w3, w3, #1 */
	} else
		emit32(0x531F7800 | (RTMP1 << 5) | RTMP3);	/* LSL w3, w1, #1 */
	a64_ldr_w_imm(RTMP2, RSTATE, PPCR_CR);
	emit32(0x331C0C00 | (RTMP3 << 5) | RTMP2);	/* BFI w2, w3, #4, #4 */
	a64_str_w_imm(RTMP2, RSTATE, PPCR_CR);
}

/* Sets VSCR[SAT] when a lane of vq is not zero, and otherwise leaves it
 * (AltiVec PEM, 2.3.2, p. 2-6: only an instruction that saturates sets it;
 * none clears it). Clobbers vq, w1 and w2. */
static void emit_vsat(int q) {
	emit32(0x6EB0A800 | (q << 5) | q);					/* UMAXV sq, vq.4s */
	emit32(0x1E260000 | (q << 5) | RTMP1);				/* FMOV w1, sq */
	uint32_t *skip = jit_code_ptr; emit32(0);
	a64_ldr_w_imm(RTMP2, RSTATE, PPCR_OFF(vscr));
	emit32(0x32000000 | (RTMP2 << 5) | RTMP2);			/* ORR w2, w2, #1: SAT */
	a64_str_w_imm(RTMP2, RSTATE, PPCR_OFF(vscr));
	patch_cbz_to_here(skip, 0x34000000 | RTMP1);		/* CBZ w1 */
}

/* Emit: store next_pc to regs->pc, epilogue, ret. With SS_JIT_STATS on,
 * first store jit_exit_tag's kind in jit_exit_now, with x15 and x17,
 * which nothing holds here. A chained exit's first word becomes a branch
 * to its target, so the store is made only when the exit returns; and
 * the saved FPSR goes back before that word (emit_exit_put_back). */
static void emit_frame_pop_to_dispatch(void) {
	emit_vfp_flags_put_back();
	if (jit_stats_enabled()) {
		emit_load_imm64(17, (uint64_t)(uintptr_t)&jit_exit_now);
		emit32(0x52800000 | ((uint32_t)jit_exit_tag << 5) | 15); /* MOVZ W15, #tag */
		emit32(0xB9000000 | (17 << 5) | 15);                    /* STR W15, [X17] */
	}
	jit_exit_tag = JIT_EXIT_OTHER;
}
static void emit_frame_pop(void) {
	a64_ldp_post(27, 28, A64_SP, 16);
	a64_ldp_post(25, 26, A64_SP, 16);
	a64_ldp_post(23, 24, A64_SP, 16);
	a64_ldp_post(21, 22, A64_SP, 16);
	a64_ldp_post(19, RSTATE, A64_SP, 16);
	a64_ldp_post(A64_FP, A64_LR, A64_SP, 16);
}
static void emit_return_to_dispatch(void) {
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
static void emit_indirect_exit(void) {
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

static uint32_t jit_compiling_block_pc = 0; /* set at block compile start */

static void emit_epilogue_with_pc(uint32_t next_pc) {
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

/* Emit: if lk=1, save pc+4 to PPCR_LR (bcl / bctrl / blrl semantics) */
static void emit_save_lr_if_link(uint32_t cur_pc, bool lk) {
	if (!lk) return;
	emit_load_imm32(RTMP0, (int32_t)(cur_pc + 4));
	a64_str_w_imm(RTMP0, RSTATE, PPCR_LR);
}

/* PPC indirect branch targets use the target address with the low two bits
 * ignored. Masking here keeps bclr/bcctr/blr in ISA-defined 4-byte alignment
 * without relying on any ROM- or address-specific rejection. */
static void emit_clear_branch_target_low_bits(int reg) {
	emit_load_imm32(RTMP3, (int32_t)~3u);
	emit32(0x0A000000 | (RTMP3 << 16) | (reg << 5) | reg); /* AND Wreg,Wreg,Wmask */
}

/* ---- Instruction offset map for intra-block branches ---- */
static uint32_t *insn_code_offset[512];  /* ARM64 code ptr at start of each PPC insn */
static uint32_t  insn_ppc_pc[512];       /* PPC PC of each compiled instruction */
static int       insn_count = 0;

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
static bool lazy_cr0_valid = false;
static int  lazy_cr0_reg = -1;  /* ARM64 reg holding last Rc=1 result, -1 = none */

/* Materialize CR0 from current NZCV state (call only when lazy_cr0_valid) */
static void emit_materialize_cr0(void) {
	if (!lazy_cr0_valid) return;
	/* Re-CMP if needed — NZCV may have been clobbered by intervening insns.
	 * For safety, always re-CMP the saved register. */
	if (lazy_cr0_reg >= 0)
		emit32(0x7100001F | (lazy_cr0_reg << 5)); /* CMP Wn, #0 */

	/* Build CR0 nibble from ARM64 condition codes:
	 * CR0.LT = N, CR0.GT = !N && !Z, CR0.EQ = Z, CR0.SO = XER.SO */
	a64_movz(RTMP2, 0, 0);
	emit_load_imm32(RTMP0, 8); /* LT */
	emit_load_imm32(RTMP1, 4); /* GT */
	emit32(0x1A800000 | (RTMP2 << 16) | (0xB << 12) | (RTMP0 << 5) | RTMP2); /* CSEL RTMP2,RTMP0,RTMP2,LT */
	emit32(0x1A800000 | (RTMP2 << 16) | (0xC << 12) | (RTMP1 << 5) | RTMP2); /* CSEL RTMP2,RTMP1,RTMP2,GT */
	emit_load_imm32(RTMP0, 2); /* EQ */
	emit32(0x1A800000 | (RTMP2 << 16) | (0x0 << 12) | (RTMP0 << 5) | RTMP2); /* CSEL RTMP2,RTMP0,RTMP2,EQ */
	emit_or_xer_so_into_cr_nibble(RTMP2);
	emit_load_imm32(RTMP0, 28);
	emit32(0x1AC02000 | (RTMP0 << 16) | (RTMP2 << 5) | RTMP2); /* LSL */
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_CR);
	emit_load_imm32(RTMP1, 0x0FFFFFFF);
	emit32(0x0A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* AND clear CR0 */
	emit32(0x2A000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); /* ORR merge */
	a64_str_w_imm(RTMP0, RSTATE, PPCR_CR);
	lazy_cr0_valid = false;
	lazy_cr0_reg = -1;
}

/* Mark CR0 as pending — keep a stable copy in x19 so later scratch use cannot clobber it. */
static void lazy_update_cr0(int result_reg) {
	a64_mov_reg(RCR0, result_reg);
	lazy_cr0_reg = RCR0;
	lazy_cr0_valid = true;
}

/* Ensure CR0 is materialized — call before branches testing CR0, mfcr, block exits */
static void lazy_flush_cr0(void) {
	if (lazy_cr0_valid)
		emit_materialize_cr0();
}

/* Get ARM64 reg for writing PPC GPR n (marks dirty, allocates if needed) */

/* Find the ARM64 code offset for a PPC PC within the current block */
static uint32_t *find_code_for_pc(uint32_t target_pc) {
	for (int i = 0; i < insn_count; i++) {
		if (insn_ppc_pc[i] == target_pc)
			return insn_code_offset[i];
	}
	return NULL;
}


/* ---- Opcode miss tracking ---- */
static uint32_t jit_miss_count[64] = {0};  /* primary opcode histogram */
static uint32_t jit_xo_miss[1024] = {0};   /* XO opcode histogram for opc=31 */
static uint32_t jit_total_miss = 0;
static uint32_t jit_total_hit = 0;
static uint32_t jit_blocks_attempted = 0;
static uint32_t jit_blocks_complete = 0;
static uint32_t jit_last_fail_op = 0;
static uint32_t jit_cum_fail_opc[64] = {0};
static uint32_t jit_cum_fail_xo31[1024] = {0};
static uint32_t jit_cum_fail_total = 0;

static void jit_report_misses(void) {
	if (jit_total_miss == 0 && jit_total_hit == 0) return;
	fprintf(stderr, "PPC-JIT-A64: blocks=%u complete=%u (%.1f%%)\n",
		jit_blocks_attempted, jit_blocks_complete,
		jit_blocks_attempted ? jit_blocks_complete * 100.0 / jit_blocks_attempted : 0.0);
	fprintf(stderr, "PPC-JIT-A64: hit=%u miss=%u (%.1f%% coverage)\n",
		jit_total_hit, jit_total_miss,
		jit_total_hit * 100.0 / (jit_total_hit + jit_total_miss));
	fprintf(stderr, "PPC-JIT-A64: top missed primary opcodes:\n");
	/* Sort and print top 10 */
	for (int pass = 0; pass < 10; pass++) {
		uint32_t max_v = 0; int max_i = -1;
		for (int i = 0; i < 64; i++) {
			if (jit_miss_count[i] > max_v) { max_v = jit_miss_count[i]; max_i = i; }
		}
		if (max_i < 0 || max_v == 0) break;
		fprintf(stderr, "  opc=%d: %u misses\n", max_i, max_v);
		jit_miss_count[max_i] = 0; /* clear for next pass */
	}
	fprintf(stderr, "PPC-JIT-A64: top missed XO opcodes (opc=31):\n");
	for (int pass = 0; pass < 10; pass++) {
		uint32_t max_v = 0; int max_i = -1;
		for (int i = 0; i < 1024; i++) {
			if (jit_xo_miss[i] > max_v) { max_v = jit_xo_miss[i]; max_i = i; }
		}
		if (max_i < 0 || max_v == 0) break;
		fprintf(stderr, "  XO=%d: %u misses\n", max_i, max_v);
		jit_xo_miss[max_i] = 0;
	}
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

/* ---- Integer arithmetic, logic, compares, rotates and shifts, and the condition register ---- */

/* 14 addi / li */
static bool jit_op_addi(uint32_t op, uint32_t pc) {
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
static bool jit_op_addis(uint32_t op, uint32_t pc) {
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
static bool jit_op_rlwnm(uint32_t op, uint32_t pc) {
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
static bool jit_op_ori(uint32_t op, uint32_t pc) {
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
static bool jit_op_oris(uint32_t op, uint32_t pc) {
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
static bool jit_op_xori(uint32_t op, uint32_t pc) {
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
static bool jit_op_xoris(uint32_t op, uint32_t pc) {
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
static bool jit_op_andi_rc(uint32_t op, uint32_t pc) {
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
static bool jit_op_andis_rc(uint32_t op, uint32_t pc) {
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
static bool jit_op_addic(uint32_t op, uint32_t pc) {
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
static bool jit_op_rlwinm(uint32_t op, uint32_t pc) {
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
static bool jit_op_rlwimi(uint32_t op, uint32_t pc) {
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
static bool jit_op_subfic(uint32_t op, uint32_t pc) {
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
static bool jit_op_cmpli(uint32_t op, uint32_t pc) {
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
static bool jit_op_cmpi(uint32_t op, uint32_t pc) {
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
static bool jit_op_mulli(uint32_t op, uint32_t pc) {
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
static bool jit_op_addic_rc(uint32_t op, uint32_t pc) {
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
static bool jit_op_cmp(uint32_t op, uint32_t pc) {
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
static bool jit_op_add(uint32_t op, uint32_t pc) {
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
static bool jit_op_subf(uint32_t op, uint32_t pc) {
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
static bool jit_op_and(uint32_t op, uint32_t pc) {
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
static bool jit_op_or(uint32_t op, uint32_t pc) {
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
static bool jit_op_xor(uint32_t op, uint32_t pc) {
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
static bool jit_op_neg(uint32_t op, uint32_t pc) {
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
static bool jit_op_cntlzw(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	int s = gpr_in(PPC_RS(op), RTMP0);
	int d = gpr_out(ra, RTMP0);
	emit32(0x5AC01000 | (s << 5) | d); /* CLZ Wd, Wn */
	gpr_out_commit(ra, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.922 extsh */
static bool jit_op_extsh(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	int s = gpr_in(PPC_RS(op), RTMP0);
	int d = gpr_out(ra, RTMP0);
	emit32(0x13003C00 | (s << 5) | d); /* SXTH Wd, Wn */
	gpr_out_commit(ra, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.954 extsb */
static bool jit_op_extsb(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	int s = gpr_in(PPC_RS(op), RTMP0);
	int d = gpr_out(ra, RTMP0);
	emit32(0x13001C00 | (s << 5) | d); /* SXTB Wd, Wn */
	gpr_out_commit(ra, d);
	if (op & 1) lazy_update_cr0(d);
	return true;
}

/* 31.747 mullwo / mullwo. (OE bit set) */
static bool jit_op_mullwo(uint32_t op, uint32_t pc) {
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
static bool jit_op_mullw(uint32_t op, uint32_t pc) {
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
static bool jit_op_divw(uint32_t op, uint32_t pc) {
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
static bool jit_op_divwo(uint32_t op, uint32_t pc) {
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
static bool jit_op_srawi(uint32_t op, uint32_t pc) {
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
static bool jit_op_slw(uint32_t op, uint32_t pc) {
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
static bool jit_op_srw(uint32_t op, uint32_t pc) {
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
static bool jit_op_sraw(uint32_t op, uint32_t pc) {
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
static bool jit_op_cmpl(uint32_t op, uint32_t pc) {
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
static bool jit_op_subfc(uint32_t op, uint32_t pc) {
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
static bool jit_op_subfe(uint32_t op, uint32_t pc) {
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
static bool jit_op_addc(uint32_t op, uint32_t pc) {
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
static bool jit_op_adde(uint32_t op, uint32_t pc) {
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
static bool jit_op_addme(uint32_t op, uint32_t pc) {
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
static bool jit_op_addze(uint32_t op, uint32_t pc) {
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
static bool jit_op_subfme(uint32_t op, uint32_t pc) {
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
static bool jit_op_subfze(uint32_t op, uint32_t pc) {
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
static bool jit_op_nand(uint32_t op, uint32_t pc) {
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
static bool jit_op_nor(uint32_t op, uint32_t pc) {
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
static bool jit_op_eqv(uint32_t op, uint32_t pc) {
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
static bool jit_op_andc(uint32_t op, uint32_t pc) {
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
static bool jit_op_orc(uint32_t op, uint32_t pc) {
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
static bool jit_op_divwu(uint32_t op, uint32_t pc) {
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
static bool jit_op_mulhw(uint32_t op, uint32_t pc) {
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
static bool jit_op_mulhwu(uint32_t op, uint32_t pc) {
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
static bool jit_op_mcrf(uint32_t op, uint32_t pc) {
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
static bool jit_op_crlogic(uint32_t op, uint32_t pc) {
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

/* ---- Loads and stores ---- */

/* 32 lwz rD,d(rA) */
static bool jit_op_lwz(uint32_t op, uint32_t pc) {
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
static bool jit_op_stw(uint32_t op, uint32_t pc) {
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
static bool jit_op_lbz(uint32_t op, uint32_t pc) {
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
static bool jit_op_stb(uint32_t op, uint32_t pc) {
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
static bool jit_op_lhz(uint32_t op, uint32_t pc) {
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
static bool jit_op_sth(uint32_t op, uint32_t pc) {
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
static bool jit_op_lwzu(uint32_t op, uint32_t pc) {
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
static bool jit_op_stwu(uint32_t op, uint32_t pc) {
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
static bool jit_op_lha(uint32_t op, uint32_t pc) {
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
static bool jit_op_lbzu(uint32_t op, uint32_t pc) {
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
static bool jit_op_stbu(uint32_t op, uint32_t pc) {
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
static bool jit_op_lhzu(uint32_t op, uint32_t pc) {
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
static bool jit_op_lhau(uint32_t op, uint32_t pc) {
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
static bool jit_op_sthu(uint32_t op, uint32_t pc) {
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
static bool jit_op_lfsu(uint32_t op, uint32_t pc) {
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
static bool jit_op_lfdu(uint32_t op, uint32_t pc) {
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
static bool jit_op_stfsu(uint32_t op, uint32_t pc) {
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
static bool jit_op_stfdu(uint32_t op, uint32_t pc) {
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
static bool jit_op_lmw(uint32_t op, uint32_t pc) {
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
static bool jit_op_stmw(uint32_t op, uint32_t pc) {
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
static bool jit_op_lfs(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_ea_base(ra);
	if (simm) { emit_load_imm32(RTMP1, (int32_t)simm); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_fp_load(RTMP0, rd, false);
	return true;
}

/* 50 lfd frD,d(rA) — load float double */
static bool jit_op_lfd(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_ea_base(ra);
	if (simm) { emit_load_imm32(RTMP1, (int32_t)simm); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_fp_load(RTMP0, rd, true);
	return true;
}

/* 52 stfs frS,d(rA) — store float single */
static bool jit_op_stfs(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_ea_base(ra);
	if (simm) { emit_load_imm32(RTMP2, (int32_t)simm); emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_fp_store(RTMP0, rd, false);
	return true;
}

/* 54 stfd frS,d(rA) — store float double */
static bool jit_op_stfd(uint32_t op, uint32_t pc) {
	uint32_t rd, ra;
	int16_t simm;
	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
	emit_load_ea_base(ra);
	if (simm) { emit_load_imm32(RTMP2, (int32_t)simm); emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_fp_store(RTMP0, rd, true);
	return true;
}

/* 31.23 lwzx rD,rA,rB */
static bool jit_op_lwzx(uint32_t op, uint32_t pc) {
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
static bool jit_op_stwx(uint32_t op, uint32_t pc) {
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
static bool jit_op_lbzx(uint32_t op, uint32_t pc) {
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
static bool jit_op_stbx(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP1, PPC_RS(op));
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP2, rb); emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_guarded_store_noop_invalid(RTMP0, RTMP1, 1);
	return true;
}

/* 31.279 lhzx rD,rA,rB */
static bool jit_op_lhzx(uint32_t op, uint32_t pc) {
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
static bool jit_op_sthx(uint32_t op, uint32_t pc) {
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
static bool jit_op_lhax(uint32_t op, uint32_t pc) {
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
static bool jit_op_lbzux(uint32_t op, uint32_t pc) {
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
static bool jit_op_stbux(uint32_t op, uint32_t pc) {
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
static bool jit_op_lhzux(uint32_t op, uint32_t pc) {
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
static bool jit_op_sthux(uint32_t op, uint32_t pc) {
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
static bool jit_op_lhaux(uint32_t op, uint32_t pc) {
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
static bool jit_op_lwzux(uint32_t op, uint32_t pc) {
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
static bool jit_op_stwux(uint32_t op, uint32_t pc) {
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
static bool jit_op_lhbrx(uint32_t op, uint32_t pc) {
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
static bool jit_op_sthbrx(uint32_t op, uint32_t pc) {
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
static bool jit_op_lwbrx(uint32_t op, uint32_t pc) {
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
static bool jit_op_stwbrx(uint32_t op, uint32_t pc) {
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
static bool jit_op_lfsx(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_fp_load(RTMP0, rd, false);
	return true;
}

/* 31.567 lfsux frD,rA,rB */
static bool jit_op_lfsux(uint32_t op, uint32_t pc) {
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
static bool jit_op_lfdx(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_fp_load(RTMP0, rd, true);
	return true;
}

/* 31.631 lfdux frD,rA,rB */
static bool jit_op_lfdux(uint32_t op, uint32_t pc) {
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
static bool jit_op_stfsx(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP2, rb); emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_fp_store(RTMP0, PPC_RS(op), false);
	return true;
}

/* 31.695 stfsux frS,rA,rB */
static bool jit_op_stfsux(uint32_t op, uint32_t pc) {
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
static bool jit_op_stfdx(uint32_t op, uint32_t pc) {
	uint32_t ra = PPC_RA(op);
	uint32_t rb = PPC_RB(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP2, rb); emit32(0x0B000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); }
	emit_fp_store(RTMP0, PPC_RS(op), true);
	return true;
}

/* 31.759 stfdux frS,rA,rB */
static bool jit_op_stfdux(uint32_t op, uint32_t pc) {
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
static bool jit_op_lwarx(uint32_t op, uint32_t pc) {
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
static bool jit_op_stwcx_rc(uint32_t op, uint32_t pc) {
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
static bool jit_op_lswi(uint32_t op, uint32_t pc) {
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
static bool jit_op_stswi(uint32_t op, uint32_t pc) {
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

/* ---- Branches ---- */

/* 16 bc/bdnz/bdz/beq/bne family */
static bool jit_op_bc(uint32_t op, uint32_t pc) {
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
static bool jit_op_b(uint32_t op, uint32_t pc) {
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
static bool jit_op_bclr(uint32_t op, uint32_t pc) {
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
static bool jit_op_bcctr(uint32_t op, uint32_t pc) {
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

/* ---- Floating point ---- */

/* 63: double-precision FP ops */
static bool jit_op_fp_double(uint32_t op, uint32_t pc) {
	if (op & 1)
		return false; /* Rc/dot forms must update CR1 exactly */
	uint32_t xo10 = (op >> 1) & 0x3FF;
	uint32_t xo5 = (op >> 1) & 0x1F;
	/* A-form, decoded on the 5-bit XO whatever frC holds */
	switch (xo5) {
	case 18: case 20: case 21: case 25: case 28: case 29: case 30: case 31:
		return emit_fp_arith(op, false);
	case 22: /* fsqrt, frsqrte: kept with the interpreter (rare; not checked yet) */
	case 26:
		return false;
	case 23: /* fsel frD,frA,frC,frB: frA >= 0 ? frC : frB; FPSCR unchanged */
		emit_load_fpr(0, PPC_RA(op));
		emit_load_fpr(1, (op >> 6) & 0x1F);
		emit_load_fpr(2, (op >> 11) & 0x1F);
		emit32(0x1E602008 | (0 << 5));	/* FCMP D0,#0.0 */
		emit32(0x1E600C00 | (2 << 16) | (0xA << 12) | (1 << 5) | 0);	/* FCSEL D0,D1,D2,GE (false if unordered) */
		emit_store_fpr(0, PPC_RD(op));
		return true;
	}
	uint32_t frd = PPC_RD(op);
	uint32_t frb = (op >> 11) & 0x1F;

	/* X-form FP ops (10-bit XO) */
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
static bool jit_op_fp_single(uint32_t op, uint32_t pc) {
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

/* ---- AltiVec ---- */

/* The AltiVec operations that are one NEON instruction of vA and vB */
static const struct { uint16_t code; uint32_t neon; } jit_vx_binary[] = {
	{ 0, 0x4E208400 },	/* vaddubm */
	{ 64, 0x4E608400 },	/* vadduhm */
	{ 128, 0x4EA08400 },	/* vadduwm */
	{ 1024, 0x6E208400 },	/* vsububm */
	{ 1088, 0x6E608400 },	/* vsubuhm */
	{ 1152, 0x6EA08400 },	/* vsubuwm */
	{ 1028, 0x4E201C00 },	/* vand */
	{ 1092, 0x4E601C00 },	/* vandc */
	{ 1156, 0x4EA01C00 },	/* vor */
	{ 1220, 0x6E201C00 },	/* vxor */
	{ 258, 0x4E206400 },	/* vmaxsb: SMAX.16B */
	{ 322, 0x4E606400 },	/* vmaxsh: SMAX.8H */
	{ 386, 0x4EA06400 },	/* vmaxsw: SMAX.4S */
	{ 2, 0x6E206400 },	/* vmaxub: UMAX.16B */
	{ 66, 0x6E606400 },	/* vmaxuh: UMAX.8H */
	{ 130, 0x6EA06400 },	/* vmaxuw: UMAX.4S */
	{ 770, 0x4E206C00 },	/* vminsb: SMIN.16B */
	{ 834, 0x4E606C00 },	/* vminsh: SMIN.8H */
	{ 898, 0x4EA06C00 },	/* vminsw: SMIN.4S */
	{ 514, 0x6E206C00 },	/* vminub: UMIN.16B */
	{ 578, 0x6E606C00 },	/* vminuh: UMIN.8H */
	{ 642, 0x6EA06C00 },	/* vminuw: UMIN.4S */
};

static bool jit_op_vx_binary(uint32_t op, uint32_t pc) {
	(void)pc;
	const uint32_t vxo = op & 0x7FF;
	for (size_t i = 0; i < sizeof(jit_vx_binary) / sizeof(jit_vx_binary[0]); i++) {
		if (jit_vx_binary[i].code != vxo)
			continue;
		emit_load_vr(0, VR_VA(op)); emit_load_vr(1, VR_VB(op));
		emit32(jit_vx_binary[i].neon|(1<<16)|(0<<5)|0);
		emit_store_vr(0, VR_VD(op));
		return true;
	}
	return false;
}

/* 31.103 lvx vD,rA,rB
 * 31.359 lvxl: as lvx; the LRU hint means nothing here */
static bool jit_op_lvx(uint32_t op, uint32_t pc) {
	emit_vec_ldst(op, false);
	return true;
}

/* 31.231 stvx vS,rA,rB
 * 31.487 stvxl */
static bool jit_op_stvx(uint32_t op, uint32_t pc) {
	emit_vec_ldst(op, true);
	return true;
}

/* 31.7 lvebx vD,rA,rB
 * 31.39 lvehx
 * 31.71 lvewx */
static bool jit_op_lvex(uint32_t op, uint32_t pc) {
	uint32_t xo = PPC_XO(op);
	emit_vec_elem_ldst(op, xo == 7 ? 1 : xo == 39 ? 2 : 4, false);
	return true;
}

/* 31.135 stvebx vS,rA,rB
 * 31.167 stvehx
 * 31.199 stvewx */
static bool jit_op_stvex(uint32_t op, uint32_t pc) {
	uint32_t xo = PPC_XO(op);
	emit_vec_elem_ldst(op, xo == 135 ? 1 : xo == 167 ? 2 : 4, true);
	return true;
}

/* 31.6 lvsl vD,rA,rB
 * 31.38 lvsr */
static bool jit_op_lvs(uint32_t op, uint32_t pc) {
	uint32_t xo = PPC_XO(op);
	emit_vec_lvs(op, xo == 6);
	return true;
}

/* The floating-point ones: see emit_vfp_flush and emit_vfp_store */
/* 4.10 vaddfp FADD
 * 4.74 vsubfp FSUB
 * 4.1034 vmaxfp FMAX
 * 4.1098 vminfp FMIN */
static bool jit_op_vfp_arith(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t insn = vxo == 10 ? 0x4E20D400 : vxo == 74 ? 0x4EA0D400 : vxo == 1034 ? 0x4E20F400 : 0x4EA0F400;
	/* The larger or smaller of two flushed sources needs no flush,
	 * and no rounding */
	const bool out = vxo == 10 || vxo == 74;
	if (!jit_nan_fixup_room()) return false;
	if (out) emit_vfp_rn_test(pc);
	const uint32_t src[2] = { va, vb };
	const uint32_t fl = vfp_to_flush(va, 0) | vfp_to_flush(vb, 1);
	if (fl || out) emit_vfp_load_vscr();
	emit_load_vr(0,va); emit_load_vr(1,vb);
	emit_vfp_flush(fl);
	emit_vfp_flags_save();
	emit32(insn|(1<<16)|(0<<5)|0);
	emit_vfp_store(0, vd, out, src, 2);
	return true;
}

/* 4.198
 * 4.198 | 0x400 vcmpeqfp[.] FCMEQ
 * 4.454
 * 4.454 | 0x400 vcmpgefp[.] FCMGE
 * 4.710
 * 4.710 | 0x400 vcmpgtfp[.] FCMGT */
static bool jit_op_vcmpfp(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* A NaN compares false, as AltiVec has it; only NJ to honour */
	const uint32_t xo = vxo & 0x3FF;
	uint32_t insn = xo == 198 ? 0x4E20E400 : xo == 454 ? 0x6E20E400 : 0x6EA0E400;
	const uint32_t fl = vfp_to_flush(va, 0) | vfp_to_flush(vb, 1);
	if (fl) emit_vfp_load_vscr();
	emit_load_vr(0,va); emit_load_vr(1,vb);
	emit_vfp_flush(fl);
	emit32(insn|(1<<16)|(0<<5)|0);
	emit_store_vr(0,vd);
	jit_vr_flushed |= 1u << vd;	/* all ones or zeros */
	if (vxo & 0x400) emit_vcmp_cr6(0);
	return true;
}

/* The integer compares, and their record forms */
/* 4.6
 * 4.6 | 0x400 vcmpequb[.] CMEQ.16B
 * 4.70
 * 4.70 | 0x400 vcmpequh[.] CMEQ.8H
 * 4.134
 * 4.134 | 0x400 vcmpequw[.] CMEQ.4S
 * 4.518
 * 4.518 | 0x400 vcmpgtub[.] CMHI.16B
 * 4.582
 * 4.582 | 0x400 vcmpgtuh[.] CMHI.8H
 * 4.646
 * 4.646 | 0x400 vcmpgtuw[.] CMHI.4S
 * 4.774
 * 4.774 | 0x400 vcmpgtsb[.] CMGT.16B
 * 4.838
 * 4.838 | 0x400 vcmpgtsh[.] CMGT.8H
 * 4.902
 * 4.902 | 0x400 vcmpgtsw[.] CMGT.4S */
static bool jit_op_vcmp_int(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	const uint32_t xo = vxo & 0x3FF;
	const uint32_t size = (xo >> 6) & 3;	/* 0, 1, 2: bytes, halfwords, words */
	const uint32_t insn = (xo < 512 ? 0x6E208C00 : xo < 768 ? 0x6E203400 : 0x4E203400) | (size << 22);
	emit_load_vr(0,va); emit_load_vr(1,vb);
	emit32(insn|(1<<16)|(0<<5)|0);
	emit_store_vr(0,vd);
	if (vxo & 0x400) emit_vcmp_cr6(0);
	return true;
}

/* 4.1284 */
static bool jit_op_vnor(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	emit_load_vr(0,va); emit_load_vr(1,vb); emit32(0x4EA01C00|(1<<16)|(0<<5)|0); emit32(0x6E205800|(0<<5)|0); emit_store_vr(0,vd); return true;
}

/* The estimates (AltiVec PEM, pp. 6-124, 6-132, 6-68, 6-70): the
 * manual leaves their precision open, and the interpreter's model
 * gives the single-precision function, rounded to nearest in any
 * mode. FRECPE and FRSQRTE are other functions. vrefp is 1 / x, one
 * FDIV; vrsqrtefp is 1 / sqrt(x), FSQRT then FDIV, rounded twice as
 * the model rounds it. Both round by FPCR, so they run behind the
 * test of RN. A NaN source gives itself, made quiet; a negative
 * number under vrsqrtefp gives the default NaN (emit_vfp_store). */
/* 4.266 vrefp
 * 4.330 vrsqrtefp */
static bool jit_op_vrefp(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t vb = VR_VB(op);
	if (!jit_nan_fixup_room()) return false;
	emit_vfp_rn_test(pc);
	const uint32_t src[1] = { vb };
	emit_vfp_load_vscr();
	emit_load_vr(0, vb);
	emit_vfp_flush(vfp_to_flush(vb, 0));
	emit_vfp_flags_save();
	if (vxo == 330) emit32(0x6EA1F800);	/* FSQRT v0.4s, v0.4s */
	emit32(0x4F03F601);					/* FMOV v1.4s, #1.0 */
	emit32(0x6E20FC20);					/* FDIV v0.4s, v1.4s, v0.4s */
	emit_vfp_store(0, vd, true, src, 1);
	return true;
}

/* vexptefp and vlogefp: exp2f and log2f have no NEON form, so
 * these call the model, as the interpreter runs it. */
/* 4.394, 4.458 */
static bool jit_op_vexptefp(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	emit_vfp_model_call(op, vd);
	return true;
}

/* The roundings to an integer (pp. 6-125 to 6-128) each name their
 * own rounding: vrfin to nearest, ties to even (Table 6-2, p. 6-4),
 * vrfiz toward zero, vrfip toward +infinity and vrfim toward
 * -infinity. FRINTN, FRINTZ, FRINTP and FRINTM round so whatever
 * FPCR says, so these need no test of RN. The result is an integer,
 * a zero of the source's sign, an infinity or a NaN: never a
 * denormal, so there is nothing to flush after. */
/* 4.522 vrfin FRINTN
 * 4.586 vrfiz FRINTZ
 * 4.650 vrfip FRINTP
 * 4.714 vrfim FRINTM */
static bool jit_op_vrfi(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t vb = VR_VB(op);
	const uint32_t insn = vxo == 522 ? 0x4E218800 : vxo == 586 ? 0x4EA19800
						: vxo == 650 ? 0x4EA18800 : 0x4E219800;
	if (!jit_nan_fixup_room()) return false;
	const uint32_t src[1] = { vb };
	const uint32_t fl = vfp_to_flush(vb, 0);
	if (fl) emit_vfp_load_vscr();
	emit_load_vr(0, vb);
	emit_vfp_flush(fl);
	emit32(insn);						/* FRINTx v0.4s, v0.4s */
	emit_vfp_store(0, vd, false, src, 1);
	return true;
}

/* 4.908 */
static bool jit_op_vspltisw(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	int32_t s=((va&0x1F)|(va&0x10?0xFFFFFFE0:0)); emit_load_imm32(RTMP0,s); emit32(0x4E040C00|(RTMP0<<5)|0); emit_store_vr(0,vd); return true;
}

/* 4.844 */
static bool jit_op_vspltish(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	int32_t s=((va&0x1F)|(va&0x10?0xFFFFFFE0:0)); emit_load_imm32(RTMP0,s&0xFFFF); emit32(0x4E020C00|(RTMP0<<5)|0); emit_store_vr(0,vd); return true;
}

/* 4.780 */
static bool jit_op_vspltisb(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	int32_t s=((va&0x1F)|(va&0x10?0xFFFFFFE0:0)); emit_load_imm32(RTMP0,s&0xFF); emit32(0x4E010C00|(RTMP0<<5)|0); emit_store_vr(0,vd); return true;
}

/* The element shifts and rotates: vslb, vslh, vslw (AltiVec PEM,
 * pp. 6-135, 6-137, 6-139), vsrb, vsrh, vsrw (pp. 6-151, 6-152,
 * 6-154), vsrab, vsrah, vsraw (pp. 6-148 to 6-150), vrlb, vrlh, vrlw
 * (pp. 6-129 to 6-131). Each element of vA moves by the low 3, 4 or
 * 5 bits of the same element of vB. USHL and SSHL shift each element
 * by the low byte of the same element of the second source, read as
 * signed: left when positive, right when negative, and USHL gives 0
 * for a shift of the element's size or more either way. So the count
 * is masked in every byte, then negated for a right shift. A rotate
 * is v << n | v >> (size - n): ORN of n with the mask gives n - size
 * in the low byte, and for n = 0 that right shift gives 0. */
/* 4.260, 4.324, 4.388, 4.516, 4.580, 4.644, 4.772, 4.836, 4.900, 4.4, 4.68, 4.132 */
static bool jit_op_vshift(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	const uint32_t size = (vxo >> 6) & 3;			/* 0 bytes, 1 halfwords, 2 words */
	const uint32_t kind = vxo >> 8;				/* 0 rotate, 1 left, 2 right, 3 algebraic right */
	const uint32_t mask = (8u << size) - 1;
	emit_load_vr(0, va); emit_load_vr(1, vb);
	emit32(0x4F00E400 | (mask << 5) | 2);					/* MOVI v2.16b, #mask */
	emit32(0x4E201C00 | (2 << 16) | (1 << 5) | 1);			/* AND v1.16b, v1.16b, v2.16b */
	if (kind == 0) {
		emit32(0x4EE01C00 | (2 << 16) | (1 << 5) | 3);		/* ORN v3.16b, v1.16b, v2.16b */
		emit32(0x6E204400 | (size << 22) | (1 << 16) | (0 << 5) | 4);	/* USHL v4, v0, v1 */
		emit32(0x6E204400 | (size << 22) | (3 << 16) | (0 << 5) | 0);	/* USHL v0, v0, v3 */
		emit32(0x4EA01C00 | (4 << 16) | (0 << 5) | 0);		/* ORR v0.16b, v0.16b, v4.16b */
	} else {
		if (kind >= 2)
			emit32(0x6E20B800 | (1 << 5) | 1);				/* NEG v1.16b, v1.16b */
		emit32((kind == 3 ? 0x4E204400 : 0x6E204400) | (size << 22) | (1 << 16) | (0 << 5) | 0);	/* SSHL or USHL v0, v0, v1 */
	}
	emit_store_vr(0, vd);
	return true;
}

/* 4.524 vspltb DUP.16B */
static bool jit_op_vspltb(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	static const uint8_t lane_map[16] = { 3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12 };
	uint32_t idx = lane_map[va & 15]; /* source is V16QIm/ev_mixed */
	emit_load_vr(0,vb); emit32(0x4E010400|((idx*2+1)<<16)|(0<<5)|0); emit_store_vr(0,vd); return true;
}

/* 4.588 vsplth DUP.8H */
static bool jit_op_vsplth(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	static const uint8_t lane_map[8] = { 1,0,3,2,5,4,7,6 };
	uint32_t idx = lane_map[va & 7]; /* source is V8HIm/ev_mixed */
	emit_load_vr(0,vb); emit32(0x4E020400|((idx*4+2)<<16)|(0<<5)|0); emit_store_vr(0,vd); return true;
}

/* 4.652 vspltw DUP.4S */
static bool jit_op_vspltw(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t idx=va & 3; emit_load_vr(0,vb); emit32(0x4E040400|((idx*8+4)<<16)|(0<<5)|0); emit_store_vr(0,vd); return true;
}

/* 4.966, 4.966 | 0x400 */
static bool jit_op_vcmpbfp(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* vcmpbfp[.] (AltiVec PEM, p. 6-52): bit 0 of a word is set when
	 * not vA <= vB, bit 1 when not vA >= -vB; a NaN sets both (3.2.4.1,
	 * p. 3-13), as a compare with it is false. NJ as the others. */
	const uint32_t fl = vfp_to_flush(va, 0) | vfp_to_flush(vb, 1);
	if (fl) emit_vfp_load_vscr();
	emit_load_vr(0, va); emit_load_vr(1, vb);
	emit_vfp_flush(fl);
	emit32(0x6E20E400 | (0 << 16) | (1 << 5) | 2);		/* FCMGE v2.4s, v1.4s, v0.4s: vB >= vA */
	emit32(0x6EA0F800 | (1 << 5) | 3);					/* FNEG v3.4s, v1.4s */
	emit32(0x6E20E400 | (3 << 16) | (0 << 5) | 3);		/* FCMGE v3.4s, v0.4s, v3.4s: vA >= -vB */
	emit32(0x4F046404);									/* MOVI v4.4s, #0x80, LSL #24 */
	emit32(0x4F026405);									/* MOVI v5.4s, #0x40, LSL #24 */
	emit32(0x4E601C00 | (2 << 16) | (4 << 5) | 4);		/* BIC v4.16b, v4.16b, v2.16b */
	emit32(0x4E601C00 | (3 << 16) | (5 << 5) | 5);		/* BIC v5.16b, v5.16b, v3.16b */
	emit32(0x4EA01C00 | (5 << 16) | (4 << 5) | 4);		/* ORR v4.16b, v4.16b, v5.16b */
	emit_store_vr(4, vd);
	jit_vr_flushed |= 1u << vd;	/* 0, -0, 2 or -2 */
	if (vxo & 0x400) emit_vcmp_cr6(4, false);
	return true;
}

/* The saturating adds and subtracts: vaddsbs, vaddshs, vaddsws,
 * vaddubs, vadduhs, vadduws (AltiVec PEM, pp. 6-32 to 6-34, 6-36,
 * 6-38, 6-40), vsubsbs, vsubshs, vsubsws, vsububs, vsubuhs, vsubuws
 * (pp. 6-157 to 6-159, 6-161, 6-163, 6-165): the result clamped to
 * the element's range, and SAT set when a lane is clamped. SQADD,
 * UQADD, SQSUB and UQSUB clamp the same way; a lane's clamped result
 * differs from the wrapped one exactly when it was clamped, since the
 * true result is then out of range by less than the range's size. */
/* 4.512, 4.576, 4.640, 4.768, 4.832, 4.896, 4.1536, 4.1600, 4.1664, 4.1792, 4.1856, 4.1920 */
static bool jit_op_vaddsub_sat(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	const uint32_t size = (vxo >> 6) & 3;			/* 0 bytes, 1 halfwords, 2 words */
	const bool sgn = vxo & 256, sub = vxo & 1024;
	emit_load_vr(0, va); emit_load_vr(1, vb);
	emit32((sgn ? 0x4E200C00 : 0x6E200C00) | (sub ? 0x2000 : 0) | (size << 22) | (1 << 16) | (0 << 5) | 2);	/* SQADD, UQADD, SQSUB or UQSUB v2, v0, v1 */
	emit32((sub ? 0x6E208400 : 0x4E208400) | (size << 22) | (1 << 16) | (0 << 5) | 3);	/* SUB or ADD v3, v0, v1 */
	emit32(0x6E201C00 | (2 << 16) | (3 << 5) | 3);			/* EOR v3.16b, v3.16b, v2.16b */
	emit_vsat(3);
	emit_store_vr(2, vd);
	return true;
}

/* vmrghb, vmrghh, vmrghw, vmrglb, vmrglh, vmrglw (AltiVec PEM,
 * pp. 6-89 to 6-94): vD takes elements of vA and vB in turn, from
 * the high (first) or the low half. In a VR in regs, word element e
 * is lane e, halfword element e lane e^1, byte element e lane e^3.
 * Words are ZIP1/ZIP2 of vA, vB. Halfwords and bytes are ZIP1/ZIP2
 * of vB, vA, which puts each pair of elements in the right word but
 * swaps the words of each doubleword: REV64 .4S puts them back. */
/* 4.12, 4.76, 4.140, 4.268, 4.332, 4.396 */
static bool jit_op_vmrg(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	const uint32_t size = (vxo >> 6) & 3;						/* 0 bytes, 1 halfwords, 2 words */
	const uint32_t zip = ((vxo & 256) ? 0x4E007800 : 0x4E003800) | (size << 22);	/* ZIP2 : ZIP1 */
	emit_load_vr(0, va); emit_load_vr(1, vb);
	if (size == 2)
		emit32(zip | (1 << 16) | (0 << 5) | 2);				/* ZIP v2.4s, v0.4s, v1.4s */
	else {
		emit32(zip | (0 << 16) | (1 << 5) | 2);				/* ZIP v2, v1, v0 */
		emit32(0x4EA00800 | (2 << 5) | 2);					/* REV64 v2.4s, v2.4s */
	}
	emit_store_vr(2, vd);
	return true;
}

/* 4.778, 4.842 */
static bool jit_op_vcfx(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* vcfux, vcfsx (AltiVec PEM, pp. 6-50, 6-49): vB's words as
	 * fixed-point numbers with UIMM fraction bits, rounded to
	 * nearest. SCVTF and UCVTF round once, by FPCR, so they run
	 * behind the test of RN (emit_vfp_rn_test); the result is never
	 * a NaN or a denormal. */
	const uint32_t uimm = va;
	const bool u = vxo == 778;
	emit_vfp_rn_test(pc);
	emit_load_vr(0, vb);
	emit_vfp_flags_save();
	if (uimm)
		emit32((u ? 0x6F00E400 : 0x4F00E400) | ((64 - uimm) << 16));	/* UCVTF/SCVTF v0.4s, v0.4s, #UIMM */
	else
		emit32(u ? 0x6E21D800 : 0x4E21D800);						/* UCVTF/SCVTF v0.4s, v0.4s */
	emit_store_vr(0, vd);
	jit_vr_flushed |= 1u << vd;
	return true;
}

/* 4.846, 4.974 */
static bool jit_op_vupkpx(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t vb = VR_VB(op);
	/* vupkhpx, vupklpx (AltiVec PEM, pp. 6-171, 6-174): each of
	 * halfword elements 0-3 (4-7) of vB, a 1/5/5/5 pixel, becomes a
	 * word: its first bit spread over the first byte, each 5-bit
	 * field zero-extended to a byte. Halfword element e is at lane
	 * e ^ 1, so SXTL gives word lane w element w ^ 1 sign-extended,
	 * and REV64 puts each in its place; the sign extension is the
	 * first byte, and the fields go to bits 16, 8 and 0. */
	emit_load_vr(0, vb);
	emit32(0x0F10A400 | (vxo == 974 ? 0x40000000 : 0) | (0 << 5) | 1);	/* SXTL or SXTL2 v1.4s, v0 */
	emit32(0x4EA00800 | (1 << 5) | 1);						/* REV64 v1.4s, v1.4s */
	emit32(0x4F0767E0 | 4);									/* MOVI v4.4s, #0xff, LSL #24 */
	emit32(0x4E201C00 | (4 << 16) | (1 << 5) | 3);			/* AND v3.16b, v1.16b, v4.16b */
	emit32(0x4F0007E0 | 4);									/* MOVI v4.4s, #0x1f */
	emit32(0x4E201C00 | (4 << 16) | (1 << 5) | 2);			/* AND v2.16b, v1.16b, v4.16b */
	emit32(0x4EA01C00 | (2 << 16) | (3 << 5) | 3);			/* ORR v3.16b, v3.16b, v2.16b */
	emit32(0x4F005400 | ((32 + 3) << 16) | (1 << 5) | 2);	/* SHL v2.4s, v1.4s, #3 */
	emit32(0x4F0027E0 | 4);									/* MOVI v4.4s, #0x1f, LSL #8 */
	emit32(0x4E201C00 | (4 << 16) | (2 << 5) | 2);			/* AND v2.16b, v2.16b, v4.16b */
	emit32(0x4EA01C00 | (2 << 16) | (3 << 5) | 3);			/* ORR v3.16b, v3.16b, v2.16b */
	emit32(0x4F005400 | ((32 + 6) << 16) | (1 << 5) | 2);	/* SHL v2.4s, v1.4s, #6 */
	emit32(0x4F0047E0 | 4);									/* MOVI v4.4s, #0x1f, LSL #16 */
	emit32(0x4E201C00 | (4 << 16) | (2 << 5) | 2);			/* AND v2.16b, v2.16b, v4.16b */
	emit32(0x4EA01C00 | (2 << 16) | (3 << 5) | 3);			/* ORR v3.16b, v3.16b, v2.16b */
	emit_store_vr(3, vd);
	return true;
}

/* 4.906, 4.970 */
static bool jit_op_vctxs(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* vctuxs, vctsxs (AltiVec PEM, pp. 6-66, 6-65): vB times 2^UIMM,
	 * rounded toward zero and saturated, as FCVTZU and FCVTZS do; a
	 * NaN gives 0 and leaves SAT (3.2.4.1, p. 3-13). SAT is set for a
	 * lane at least 2^31 (2^32) or, rounded, below -2^31 (0): vB at
	 * least 2^(31-UIMM) (2^(32-UIMM)) or below -2^(31-UIMM) (at most
	 * -2^-UIMM), compares that a NaN fails. */
	const uint32_t uimm = va;
	const bool u = vxo == 906;
	emit_load_vr(0, vb);
	emit_vfp_flags_save();
	if (uimm)
		emit32((u ? 0x6F00FC00 : 0x4F00FC00) | ((64 - uimm) << 16) | (0 << 5) | 1);	/* FCVTZU/FCVTZS v1.4s, v0.4s, #UIMM */
	else
		emit32((u ? 0x6EA1B800 : 0x4EA1B800) | (0 << 5) | 1);						/* FCVTZU/FCVTZS v1.4s, v0.4s */
	emit_load_imm32(RTMP0, (int32_t)(((u ? 159u : 158u) - uimm) << 23));
	emit32(0x4E040C00 | (RTMP0 << 5) | 2);						/* DUP v2.4s, w0: the upper bound */
	emit_load_imm32(RTMP0, (int32_t)(0x80000000u | (((u ? 127u : 158u) - uimm) << 23)));
	emit32(0x4E040C00 | (RTMP0 << 5) | 3);						/* DUP v3.4s, w0: the lower bound */
	emit32(0x6E20E400 | (2 << 16) | (0 << 5) | 2);				/* FCMGE v2.4s, v0.4s, v2.4s */
	emit32((u ? 0x6E20E400 : 0x6EA0E400) | (0 << 16) | (3 << 5) | 3);	/* FCMGE (u) or FCMGT v3.4s, v3.4s, v0.4s */
	emit32(0x4EA01C00 | (3 << 16) | (2 << 5) | 2);				/* ORR v2.16b, v2.16b, v3.16b */
	emit_vsat(2);
	emit_store_vr(1, vd);
	return true;
}

/* The even and odd multiplies: vmulesb, vmulesh, vmuleub, vmuleuh,
 * vmulosb, vmulosh, vmuloub, vmulouh (AltiVec PEM, pp. 6-101 to
 * 6-108): the full product of each even (or odd) element pair, in
 * the element twice as wide. An odd element is the low half of a
 * host lane twice as wide (byte element e is lane e^3, halfword
 * element e lane e^1, word element e lane e), and an even one its
 * high half: XTN or SHRN puts them in order, and UMULL or SMULL
 * multiplies them into the wide lanes, in that order too. */
/* 4.8, 4.72, 4.264, 4.328, 4.520, 4.584, 4.776, 4.840 */
static bool jit_op_vmul(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	const bool even = vxo & 512, sgn = vxo & 256, half = vxo & 64;
	emit_load_vr(0, va); emit_load_vr(1, vb);
	const uint32_t narrow = even ? (half ? 0x0F108400 : 0x0F088400) : (half ? 0x0E612800 : 0x0E212800);
	emit32(narrow | (0 << 5) | 0);				/* SHRN #16, SHRN #8 or XTN v0, v0 */
	emit32(narrow | (1 << 5) | 1);				/* the same of v1 */
	emit32((sgn ? 0x0E20C000 : 0x2E20C000) | (half ? 0x400000 : 0) | (1 << 16) | (0 << 5) | 2);	/* SMULL or UMULL v2, v0, v1 */
	emit_store_vr(2, vd);
	return true;
}

/* 4.14, 4.78, 4.142, 4.206, 4.270, 4.334, 4.398, 4.462 */
static bool jit_op_vpk(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* The packs: vpkuhum, vpkuwum (AltiVec PEM, pp. 6-119, 6-121)
	 * keep the low half of each element; vpkuhus, vpkuwus (pp. 6-120,
	 * 6-122), vpkshus, vpkswus (pp. 6-116, 6-118) and vpkshss, vpkswss
	 * (pp. 6-115, 6-117) saturate it, as UQXTN, SQXTUN and SQXTN do,
	 * and set SAT when an element saturates: when the narrowed
	 * element, widened again, differs from the source. vA's elements
	 * make the first half of vD, vB's the second. XTN puts the
	 * narrowed lane L at lane L; the source held element L ^ 1 (bytes)
	 * or L (halfwords) there, and vD wants element E at L ^ 3 (bytes)
	 * or L ^ 1 (halfwords): REV32 on halfwords moves each one so. */
	const uint32_t size = (vxo >> 6) & 1;	/* 0 halfwords to bytes, 1 words to halfwords */
	const uint32_t kind = vxo >> 7;			/* 0 modulo, 1 unsigned, 2 signed to unsigned, 3 signed */
	static const uint32_t narrow[4] = { 0x0E212800, 0x2E214800, 0x2E212800, 0x0E214800 };	/* XTN, UQXTN, SQXTUN, SQXTN */
	emit_load_vr(0, va); emit_load_vr(1, vb);
	emit32(narrow[kind] | (size << 22) | (0 << 5) | 2);				/* v2's low half from vA */
	emit32(narrow[kind] | 0x40000000 | (size << 22) | (1 << 5) | 2);	/* the "2" form: v2's high half from vB */
	if (kind) {
		const uint32_t xtl = (kind == 3 ? 0x0F00A400 : 0x2F00A400) | ((8u << size) << 16);	/* SXTL or UXTL */
		emit32(xtl | (2 << 5) | 3);								/* v3: v2's low half widened */
		emit32(xtl | 0x40000000 | (2 << 5) | 4);				/* v4: its high half */
		emit32(0x6E201C00 | (0 << 16) | (3 << 5) | 3);			/* EOR v3.16b, v3.16b, v0.16b */
		emit32(0x6E201C00 | (1 << 16) | (4 << 5) | 4);			/* EOR v4.16b, v4.16b, v1.16b */
		emit32(0x4EA01C00 | (4 << 16) | (3 << 5) | 3);			/* ORR v3.16b, v3.16b, v4.16b */
		emit_vsat(3);
	}
	emit32(0x6E600800 | (2 << 5) | 2);						/* REV32 v2.8h, v2.8h */
	emit_store_vr(2, vd);
	return true;
}

/* 4.526, 4.590, 4.654, 4.718 */
static bool jit_op_vupk(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t vb = VR_VB(op);
	/* vupkhsb, vupkhsh, vupklsb, vupklsh (AltiVec PEM, pp. 6-172,
	 * 6-173, 6-175, 6-176): the first (vupkh*) or last half of vB's
	 * elements, sign-extended to twice their size. The first half
	 * sits in the low 8 bytes of regs, the last in the high 8: SXTL or
	 * SXTL2 widens lane L to lane L, which held element L ^ 3 (bytes)
	 * or L ^ 1 (halfwords), and vD wants element E at L ^ 1 (halfwords)
	 * or L (words): REV64 on words moves each one so. */
	const uint32_t size = (vxo >> 6) & 1;	/* 0 bytes to halfwords, 1 halfwords to words */
	emit_load_vr(0, vb);
	emit32(0x0F00A400 | ((vxo & 128) ? 0x40000000 : 0) | ((8u << size) << 16) | (0 << 5) | 1);	/* SXTL or SXTL2 v1, v0 */
	emit32(0x4EA00800 | (1 << 5) | 1);						/* REV64 v1.4s, v1.4s */
	emit_store_vr(1, vd);
	return true;
}

/* 4.452, 4.708 */
static bool jit_op_vsl_vsr(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* vsl, vsr (AltiVec PEM, pp. 6-134, 6-147): vA, all 128 bits,
	 * shifted left or right by sh, the low 3 bits of vB's last byte
	 * (byte element 15, at +12 in regs; the manual leaves vD undefined
	 * when the other bytes differ, and the interpreter reads only that
	 * one). Word w of vD is word w of vA shifted by sh, ORed with the
	 * next word (vsl) or the one before (vsr) shifted by 32 - sh the
	 * other way; EXT with zero gives that neighbour in lane w, and for
	 * sh = 0 its shift by 32 gives 0. */
	const bool left = vxo == 452;
	emit32(0x39400000 | ((PPCR_VR(vb) + 12) << 10) | (RSTATE << 5) | RTMP1);	/* LDRB w1, vB's byte element 15 */
	emit32(0x12000800 | (RTMP1 << 5) | RTMP1);				/* AND w1, w1, #7 */
	emit32(0x51008000 | (RTMP1 << 5) | RTMP2);				/* SUB w2, w1, #32 */
	if (!left) {
		emit32(0x4B0003E0 | (RTMP1 << 16) | RTMP1);			/* NEG w1, w1 */
		emit32(0x4B0003E0 | (RTMP2 << 16) | RTMP2);			/* NEG w2, w2 */
	}
	emit32(0x4E040C00 | (RTMP1 << 5) | 1);					/* DUP v1.4s, w1 */
	emit32(0x4E040C00 | (RTMP2 << 5) | 2);					/* DUP v2.4s, w2 */
	emit_load_vr(0, va);
	emit32(0x6F00E404);										/* MOVI v4.2d, #0 */
	if (left)
		emit32(0x6E000000 | (4 << 16) | (4 << 11) | (0 << 5) | 3);	/* EXT v3, v0, v4, #4: lane w = word w + 1 */
	else
		emit32(0x6E000000 | (0 << 16) | (12 << 11) | (4 << 5) | 3);	/* EXT v3, v4, v0, #12: lane w = word w - 1 */
	emit32(0x6EA04400 | (1 << 16) | (0 << 5) | 0);			/* USHL v0.4s, v0.4s, v1.4s */
	emit32(0x6EA04400 | (2 << 16) | (3 << 5) | 3);			/* USHL v3.4s, v3.4s, v2.4s */
	emit32(0x4EA01C00 | (3 << 16) | (0 << 5) | 0);			/* ORR v0.16b, v0.16b, v3.16b */
	emit_store_vr(0, vd);
	return true;
}

/* 4.1036, 4.1100 */
static bool jit_op_vslo_vsro(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* vslo, vsro (AltiVec PEM, pp. 6-138, 6-153): vA shifted left or
	 * right by sh bytes, bits 1-4 of vB's last byte, with zeros in.
	 * Byte element i of vD is element i + sh (i - sh) of vA. Lane L
	 * of vD holds element L ^ 3, so its TBL index is ((L ^ 3) + sh) ^ 3
	 * (or - sh); one out of range, 16 or more, gives 0, and ^ 3 keeps
	 * it so. */
	emit32(0x39400000 | ((PPCR_VR(vb) + 12) << 10) | (RSTATE << 5) | RTMP0);	/* LDRB w0, vB's byte element 15 */
	emit32(0x53031800 | (RTMP0 << 5) | RTMP0);				/* UBFX w0, w0, #3, #4 */
	emit_byte_lanes(1);
	emit32(0x4E010C00 | (RTMP0 << 5) | 2);					/* DUP v2.16b, w0 */
	emit32((vxo == 1036 ? 0x4E208400 : 0x6E208400) | (2 << 16) | (1 << 5) | 1);	/* ADD or SUB v1.16b, v1.16b, v2.16b */
	emit32(0x4F00E462);										/* MOVI v2.16b, #3 */
	emit32(0x6E201C00 | (2 << 16) | (1 << 5) | 1);			/* EOR v1.16b, v1.16b, v2.16b */
	emit_load_vr(0, va);
	emit32(0x4E000000 | (1 << 16) | (0 << 5) | 0);			/* TBL v0.16b, {v0.16b}, v1.16b */
	emit_store_vr(0, vd);
	return true;
}

/* 4.1540 mfvscr (AltiVec PEM, p. 6-23): vD = 96 zero bits || VSCR */
static bool jit_op_mfvscr(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_OFF(vscr));
	emit32(0x6F00E400);										/* MOVI v0.2d, #0 */
	emit32(0x4E1C1C00 | (RTMP0 << 5) | 0);					/* INS v0.s[3], w0 */
	emit_store_vr(0, vd);
	return true;
}

/* 4.1604 mtvscr (AltiVec PEM, p. 6-24): VSCR = the last word of vB */
static bool jit_op_mtvscr(uint32_t op, uint32_t pc) {
	uint32_t vb = VR_VB(op);
	emit_load_vr(0, vb);
	emit32(0x0E1C3C00 | (0 << 5) | RTMP0);					/* UMOV w0, v0.s[3] */
	a64_str_w_imm(RTMP0, RSTATE, PPCR_OFF(vscr));
	/* The instructions after it run in the new NJ mode (AltiVec PEM,
	 * 2.3.2, p. 2-6): no VR is known to be flushed for that mode */
	jit_vr_flushed = 0;
	return true;
}

/* 4.782 */
static bool jit_op_vpkpx(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* vpkpx (AltiVec PEM, pp. 6-113, 6-114): each word of vA, then of
	 * vB, becomes a 1/5/5/5 halfword: the last bit of the word's first
	 * byte, then the top 5 bits of each of its other three bytes.
	 * Counting from the least significant bit: word >> 3 gives bits
	 * 0-4, and SLI puts word >> 11 at bit 5 and word >> 19 (the first
	 * byte's last bit included) at bit 10, keeping the bits below.
	 * XTN keeps the low 16 bits; REV32 puts halfword E at lane E ^ 1. */
	emit_load_vr(0, va); emit_load_vr(1, vb);
	for (uint32_t src = 0; src < 2; src++) {
		const uint32_t dst = src ? 4 : 2;
		emit32(0x6F000400 | ((64 - 3) << 16) | (src << 5) | dst);	/* USHR vdst.4s, vsrc.4s, #3 */
		emit32(0x6F000400 | ((64 - 11) << 16) | (src << 5) | 3);	/* USHR v3.4s, vsrc.4s, #11 */
		emit32(0x6F005400 | ((32 + 5) << 16) | (3 << 5) | dst);	/* SLI vdst.4s, v3.4s, #5 */
		emit32(0x6F000400 | ((64 - 19) << 16) | (src << 5) | 3);	/* USHR v3.4s, vsrc.4s, #19 */
		emit32(0x6F005400 | ((32 + 10) << 16) | (3 << 5) | dst);	/* SLI vdst.4s, v3.4s, #10 */
	}
	emit32(0x0E612800 | (2 << 5) | 5);						/* XTN v5.4h, v2.4s */
	emit32(0x4E612800 | (4 << 5) | 5);						/* XTN2 v5.8h, v4.4s */
	emit32(0x6E600800 | (5 << 5) | 5);						/* REV32 v5.8h, v5.8h */
	emit_store_vr(5, vd);
	return true;
}

/* vsum4ubs, vsum4sbs, vsum4shs (AltiVec PEM, pp. 6-170, 6-168,
 * 6-169): each word of vB plus the elements of vA's word, clamped,
 * with SAT. A word's elements are the lanes of that host word, so
 * pairwise adds (UADDLP, SADDLP) sum them; then UQADD or SQADD. As
 * in the saturating adds, the clamped sum differs from the wrapped
 * one exactly when it was clamped: vA's part is at most 1,020, or
 * 65,536 in size, far less than the range. */
/* 4.1544, 4.1800, 4.1608 */
static bool jit_op_vsum4(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	const bool sgn = vxo != 1544;
	emit_load_vr(0, va); emit_load_vr(1, vb);
	if (vxo != 1608)
		emit32((sgn ? 0x4E202800 : 0x6E202800) | (0 << 5) | 3);	/* SADDLP or UADDLP v3.8h, v0.16b */
	emit32((sgn ? 0x4E602800 : 0x6E602800) | ((vxo != 1608 ? 3 : 0) << 5) | 3);	/* SADDLP or UADDLP v3.4s, v3 or v0.8h */
	emit32((sgn ? 0x4EA00C00 : 0x6EA00C00) | (1 << 16) | (3 << 5) | 4);	/* SQADD or UQADD v4.4s, v3.4s, v1.4s */
	emit32(0x4EA08400 | (1 << 16) | (3 << 5) | 5);			/* ADD v5.4s, v3.4s, v1.4s */
	emit32(0x6E201C00 | (4 << 16) | (5 << 5) | 5);			/* EOR v5.16b, v5.16b, v4.16b */
	emit_vsat(5);
	emit_store_vr(4, vd);
	return true;
}

/* vsum2sws (p. 6-167): words 1 and 3 are words 0 and 1 (2 and 3)
 * of vA plus word 1 (3) of vB, clamped, with SAT; words 0 and 2 are
 * 0. Word element e is lane e, so each doubleword holds one sum's
 * words, vB's in its high half. The sums take 34 bits: SAT is the
 * clamped sum, sign-extended, differing from the sum. */
/* 4.1672 */
static bool jit_op_vsum2sws(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	emit_load_vr(0, va); emit_load_vr(1, vb);
	emit32(0x4EA02800 | (0 << 5) | 3);					/* SADDLP v3.2d, v0.4s */
	emit32(0x4F600400 | (1 << 5) | 4);					/* SSHR v4.2d, v1.2d, #32 */
	emit32(0x4EE08400 | (4 << 16) | (3 << 5) | 3);		/* ADD v3.2d, v3.2d, v4.2d */
	emit32(0x0EA14800 | (3 << 5) | 5);					/* SQXTN v5.2s, v3.2d */
	emit32(0x6F00E400 | 6);								/* MOVI v6.2d, #0 */
	emit32(0x4E803800 | (5 << 16) | (6 << 5) | 7);		/* ZIP1 v7.4s, v6.4s, v5.4s */
	emit32(0x0F20A400 | (5 << 5) | 6);					/* SXTL v6.2d, v5.2s */
	emit32(0x6E201C00 | (3 << 16) | (6 << 5) | 6);		/* EOR v6.16b, v6.16b, v3.16b */
	emit_vsat(6);
	emit_store_vr(7, vd);
	return true;
}

/* vsumsws (p. 6-166): word 3 is the four words of vA plus word 3
 * of vB, clamped, with SAT; the others are 0. In scalar registers,
 * whose writes clear the rest of the vector; then EXT moves the
 * result from word 0 to word 3. */
/* 4.1928 */
static bool jit_op_vsumsws(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	emit_load_vr(0, va); emit_load_vr(1, vb);
	emit32(0x4EB03800 | (0 << 5) | 3);					/* SADDLV d3, v0.4s */
	emit32(0x4F20A400 | (1 << 5) | 4);					/* SXTL2 v4.2d, v1.4s */
	emit32(0x5E180400 | (4 << 5) | 4);					/* DUP d4, v4.d[1] */
	emit32(0x5EE08400 | (4 << 16) | (3 << 5) | 3);		/* ADD d3, d3, d4 */
	emit32(0x5EA14800 | (3 << 5) | 5);					/* SQXTN s5, d3 */
	emit32(0x6E002000 | (5 << 16) | (5 << 5) | 6);		/* EXT v6.16b, v5.16b, v5.16b, #4 */
	emit32(0x0F20A400 | (5 << 5) | 7);					/* SXTL v7.2d, v5.2s */
	emit32(0x6E201C00 | (3 << 16) | (7 << 5) | 7);		/* EOR v7.16b, v7.16b, v3.16b */
	emit_vsat(7);
	emit_store_vr(6, vd);
	return true;
}

/* 4.46 vmaddfp: vA*vC + vB, fused (FMLA)
 * 4.47 vnmsubfp: -(vA*vC - vB), fused, so an exact zero comes out -0 */
static bool jit_op_vmaddfp(uint32_t op, uint32_t pc) {
	uint32_t vao = op & 0x3F;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t vc = VR_VC(op);
	if (!jit_nan_fixup_room()) return false;
	emit_vfp_rn_test(pc);
	const uint32_t src[3] = { va, vb, vc };	/* the order of the fields */
	emit_vfp_load_vscr();
	emit_load_vr(0,va); emit_load_vr(1,vc); emit_load_vr(2,vb);
	emit_vfp_flush(vfp_to_flush(va, 0) | vfp_to_flush(vc, 1) | vfp_to_flush(vb, 2));
	if (vao == 47) emit32(0x6EA0F800|(2<<5)|2);	/* FNEG v2.4s, v2.4s */
	emit_vfp_flags_save();
	emit32(0x4E20CC00|(1<<16)|(0<<5)|2);			/* FMLA v2.4s, v0.4s, v1.4s */
	if (vao == 47) emit32(0x6EA0F800|(2<<5)|2);	/* FNEG v2.4s, v2.4s */
	emit_vfp_store(2, vd, true, src, 3);
	return true;
}

/* 4.44 vsldoi (AltiVec PEM, p. 6-136): bytes SH to SH+15 of vA || vB */
static bool jit_op_vsldoi(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* REV32 gives the architectural byte order (byte element e of a
	 * VR in regs is lane e^3), in which this is EXT; then back. */
	const uint32_t sh = (op >> 6) & 15;
	emit_load_vr(0, va); emit_load_vr(1, vb);
	emit32(0x6E200800 | (0 << 5) | 0);						/* REV32 v0.16b, v0.16b */
	emit32(0x6E200800 | (1 << 5) | 1);						/* REV32 v1.16b, v1.16b */
	emit32(0x6E000000 | (1 << 16) | (sh << 11) | (0 << 5) | 0);	/* EXT v0.16b, v0.16b, v1.16b, #sh */
	emit32(0x6E200800 | (0 << 5) | 0);						/* REV32 v0.16b, v0.16b */
	emit_store_vr(0, vd);
	return true;
}

/* 4.43 vperm — mask control bytes and map PPC architectural lanes to internal lanes before TBL */
static bool jit_op_vperm(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t vc = VR_VC(op);
	emit_load_vr(0,va); emit_load_vr(1,vb); emit_load_vr(2,vc);
	emit32(0x4F00E7E3); /* MOVI v3.16b,#0x1f */
	emit32(0x4E231C42); /* AND v2.16b,v2.16b,v3.16b */
	emit32(0x4F00E463); /* MOVI v3.16b,#0x03 */
	emit32(0x6E231C42); /* EOR v2.16b,v2.16b,v3.16b (ev_mixed byte map: n -> n^3) */
	emit32(0x4E002000|(2<<16)|(0<<5)|0); /* TBL v0.16b,{v0-v1},v2 */
	emit_store_vr(0,vd); return true;
}

/* 4.42 vsel: BSL mask=vc, true=vb, false=va */
static bool jit_op_vsel(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t vc = VR_VC(op);
	emit_load_vr(0,va); emit_load_vr(1,vb); emit_load_vr(2,vc); emit32(0x6E601C00|(0<<16)|(1<<5)|2); emit_store_vr(2,vd); return true;
}

/* vmhaddshs, vmhraddshs (AltiVec PEM, pp. 6-79, 6-80): bits 0-16
 * of each halfword product (with 0x4000 added first, in the second),
 * plus vC's halfword, clamped, with SAT. SMULL, SSHR #15 (SRSHR #15
 * adds the 0x4000), SADDW, SQXTN. The sum is within +-65,535, so
 * its low half differs from the clamped one exactly when clamped. */
/* 4.32, 4.33 */
static bool jit_op_vmhaddshs(uint32_t op, uint32_t pc) {
	uint32_t vao = op & 0x3F;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t vc = VR_VC(op);
	emit_load_vr(0, va); emit_load_vr(1, vb); emit_load_vr(2, vc);
	emit32(0x0E60C000 | (1 << 16) | (0 << 5) | 3);		/* SMULL v3.4s, v0.4h, v1.4h */
	emit32(0x4E60C000 | (1 << 16) | (0 << 5) | 4);		/* SMULL2 v4.4s, v0.8h, v1.8h */
	emit32((vao == 33 ? 0x4F312400 : 0x4F310400) | (3 << 5) | 3);	/* SRSHR or SSHR v3.4s, v3.4s, #15 */
	emit32((vao == 33 ? 0x4F312400 : 0x4F310400) | (4 << 5) | 4);	/* the same of v4 */
	emit32(0x0E601000 | (2 << 16) | (3 << 5) | 3);		/* SADDW v3.4s, v3.4s, v2.4h */
	emit32(0x4E601000 | (2 << 16) | (4 << 5) | 4);		/* SADDW2 v4.4s, v4.4s, v2.8h */
	emit32(0x0E614800 | (3 << 5) | 5);					/* SQXTN v5.4h, v3.4s */
	emit32(0x4E614800 | (4 << 5) | 5);					/* SQXTN2 v5.8h, v4.4s */
	emit32(0x4E401800 | (4 << 16) | (3 << 5) | 6);		/* UZP1 v6.8h, v3.8h, v4.8h: the low halves */
	emit32(0x6E201C00 | (5 << 16) | (6 << 5) | 6);		/* EOR v6.16b, v6.16b, v5.16b */
	emit_vsat(6);
	emit_store_vr(5, vd);
	return true;
}

/* 4.34 vmladduhm (p. 6-88): the low half of vA * vB + vC */
static bool jit_op_vmladduhm(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t vc = VR_VC(op);
	emit_load_vr(0, va); emit_load_vr(1, vb); emit_load_vr(2, vc);
	emit32(0x4E609400 | (1 << 16) | (0 << 5) | 2);		/* MLA v2.8h, v0.8h, v1.8h */
	emit_store_vr(2, vd);
	return true;
}

/* The multiply-sums: vmsumubm, vmsummbm, vmsumuhm, vmsumshm
 * (pp. 6-98, 6-95, 6-99, 6-96), modulo 2^32; vmsumuhs, vmsumshs
 * (pp. 6-100, 6-97) clamped, with SAT. A word element's halfwords
 * or bytes are the lanes of that host word, so the widening
 * multiplies and pairwise adds keep each word's products together.
 * vmsummbm multiplies signed bytes of vA by unsigned bytes of vB:
 * each product fits a signed halfword. */
/* 4.36, 4.37, 4.38, 4.40 */
static bool jit_op_vmsum(uint32_t op, uint32_t pc) {
	uint32_t vao = op & 0x3F;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t vc = VR_VC(op);
	emit_load_vr(0, va); emit_load_vr(1, vb); emit_load_vr(2, vc);
	if (vao == 36) {
		emit32(0x2E20C000 | (1 << 16) | (0 << 5) | 3);	/* UMULL v3.8h, v0.8b, v1.8b */
		emit32(0x6E20C000 | (1 << 16) | (0 << 5) | 4);	/* UMULL2 v4.8h, v0.16b, v1.16b */
	} else if (vao == 37) {
		emit32(0x0F08A400 | (0 << 5) | 3);				/* SXTL v3.8h, v0.8b */
		emit32(0x4F08A400 | (0 << 5) | 4);				/* SXTL2 v4.8h, v0.16b */
		emit32(0x2F08A400 | (1 << 5) | 5);				/* UXTL v5.8h, v1.8b */
		emit32(0x6F08A400 | (1 << 5) | 6);				/* UXTL2 v6.8h, v1.16b */
		emit32(0x4E609C00 | (5 << 16) | (3 << 5) | 3);	/* MUL v3.8h, v3.8h, v5.8h */
		emit32(0x4E609C00 | (6 << 16) | (4 << 5) | 4);	/* MUL v4.8h, v4.8h, v6.8h */
	} else {
		emit32((vao == 38 ? 0x2E60C000 : 0x0E60C000) | (1 << 16) | (0 << 5) | 3);	/* UMULL or SMULL v3.4s, v0.4h, v1.4h */
		emit32((vao == 38 ? 0x6E60C000 : 0x4E60C000) | (1 << 16) | (0 << 5) | 4);	/* UMULL2 or SMULL2 v4.4s, v0.8h, v1.8h */
	}
	if (vao == 36 || vao == 37) {
		emit32((vao == 36 ? 0x6E602800 : 0x4E602800) | (3 << 5) | 3);	/* UADDLP or SADDLP v3.4s, v3.8h */
		emit32((vao == 36 ? 0x6E602800 : 0x4E602800) | (4 << 5) | 4);	/* the same of v4 */
	}
	emit32(0x4EA0BC00 | (4 << 16) | (3 << 5) | 3);		/* ADDP v3.4s, v3.4s, v4.4s */
	emit32(0x4EA08400 | (3 << 16) | (2 << 5) | 2);		/* ADD v2.4s, v2.4s, v3.4s */
	emit_store_vr(2, vd);
	return true;
}

/* vmsumuhs and vmsumshs take the sums in doublewords. Unsigned,
 * SAT is a high word not zero; signed, the sum is within 2^32 of
 * zero, so its low word differs from the clamped one exactly when
 * clamped. */
/* 4.39, 4.41 */
static bool jit_op_vmsum_sat(uint32_t op, uint32_t pc) {
	uint32_t vao = op & 0x3F;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t vc = VR_VC(op);
	const bool u = vao == 39;
	emit_load_vr(0, va); emit_load_vr(1, vb); emit_load_vr(2, vc);
	emit32((u ? 0x2E60C000 : 0x0E60C000) | (1 << 16) | (0 << 5) | 3);	/* UMULL or SMULL v3.4s, v0.4h, v1.4h */
	emit32((u ? 0x6E60C000 : 0x4E60C000) | (1 << 16) | (0 << 5) | 4);	/* UMULL2 or SMULL2 v4.4s, v0.8h, v1.8h */
	emit32((u ? 0x6EA02800 : 0x4EA02800) | (3 << 5) | 3);				/* UADDLP or SADDLP v3.2d, v3.4s */
	emit32((u ? 0x6EA02800 : 0x4EA02800) | (4 << 5) | 4);				/* the same of v4 */
	emit32((u ? 0x2EA01000 : 0x0EA01000) | (2 << 16) | (3 << 5) | 3);	/* UADDW or SADDW v3.2d, v3.2d, v2.2s */
	emit32((u ? 0x6EA01000 : 0x4EA01000) | (2 << 16) | (4 << 5) | 4);	/* UADDW2 or SADDW2 v4.2d, v4.2d, v2.4s */
	emit32((u ? 0x2EA14800 : 0x0EA14800) | (3 << 5) | 5);				/* UQXTN or SQXTN v5.2s, v3.2d */
	emit32((u ? 0x6EA14800 : 0x4EA14800) | (4 << 5) | 5);				/* UQXTN2 or SQXTN2 v5.4s, v4.2d */
	if (u)
		emit32(0x4E805800 | (4 << 16) | (3 << 5) | 6);	/* UZP2 v6.4s, v3.4s, v4.4s: the high words */
	else {
		emit32(0x4E801800 | (4 << 16) | (3 << 5) | 6);	/* UZP1 v6.4s, v3.4s, v4.4s: the low words */
		emit32(0x6E201C00 | (5 << 16) | (6 << 5) | 6);	/* EOR v6.16b, v6.16b, v5.16b */
	}
	emit_vsat(6);
	emit_store_vr(5, vd);
	return true;
}

/* ---- Special registers, caches, traps and the emulator's own opcode ---- */

/* 6 SheepShaver custom EMUL_OP / EXEC_NATIVE opcode */
static bool jit_op_sheep(uint32_t op, uint32_t pc) {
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
static bool jit_op_mfcr(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	lazy_flush_cr0();
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_CR);
	emit_store_gpr(RTMP0, rd);
	return true;
}

/* 31.144 mtcrf CRM,rS */
static bool jit_op_mtcrf(uint32_t op, uint32_t pc) {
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
static bool jit_op_mfspr(uint32_t op, uint32_t pc) {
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
static bool jit_op_mtspr(uint32_t op, uint32_t pc) {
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
static bool jit_op_mftb(uint32_t op, uint32_t pc) {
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
static bool jit_op_dcbz(uint32_t op, uint32_t pc) {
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
static bool jit_op_dcb_hint(uint32_t op, uint32_t pc) {
	return true;
}

/* 31.982 icbi rA,rB — instruction cache block invalidate */
static bool jit_op_icbi(uint32_t op, uint32_t pc) {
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
static bool jit_op_sync(uint32_t op, uint32_t pc) {
	return true;
}

/* 31.512 mcrxr crD — move XER[SO,OV,CA] to CR field, clear XER flags */
static bool jit_op_mcrxr(uint32_t op, uint32_t pc) {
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
static bool jit_op_mfmsr(uint32_t op, uint32_t pc) {
	uint32_t rd = PPC_RD(op);
	emit_load_imm32(RTMP0, 0xf072);
	emit_store_gpr(RTMP0, rd);
	return true;
}

/* 31.310 eciwx rD,rA,rB — external control in word: NOP */
static bool jit_op_eciwx(uint32_t op, uint32_t pc) {
	return true;
}

/* 31.438 ecowx rS,rA,rB — external control out word: NOP */
static bool jit_op_ecowx(uint32_t op, uint32_t pc) {
	return true;
}

/* 31.822 dss — data stream stop: NOP */
static bool jit_op_dss(uint32_t op, uint32_t pc) {
	return true;
}

/* 31.342 dst — data stream touch: NOP */
static bool jit_op_dst(uint32_t op, uint32_t pc) {
	return true;
}

/* 31.374 dstst — data stream touch for store: NOP */
static bool jit_op_dstst(uint32_t op, uint32_t pc) {
	return true;
}

/* 19.150 isync */
static bool jit_op_isync(uint32_t op, uint32_t pc) {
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

/* True while a compile has the code cache open for writing */
static bool jit_writing = false;

void ppc_jit_aarch64_flush(void)
{
	/* Reset the code cache write pointer and every table. Called when the
	 * code cache or a pool is full, when the CPU drops all its caches, and
	 * for SS_JIT_FULL_FLUSH. Linked exits are unlinked first: a flush may
	 * come while a block is suspended in a helper, and its exit must not
	 * then branch into code that is about to be overwritten. */
#ifdef SS_JIT_BENCH_CENSUS
	jit_bench_stats.full_flushes++;
	jit_bench_stats.generation_current++;
#endif
	if (!jit_writing)
		jit_cache_begin_write();
	for (int s = 0; s < chain_site_pool_next; s++)
		if (chain_site_pool[s].patch_loc)
			jit_site_unlink(&chain_site_pool[s]);
	if (!jit_writing) {
		jit_cache_end_write_only();
		jit_sync_written();
	}
	jit_cache_wp = (uint32_t *)jit_cache_base;
	jit_bc_flush();
	jit_stats.flush_other++;
}

#ifdef SS_JIT_BENCH_CENSUS
void ppc_jit_aarch64_bench_stats_reset(void)
{
	memset(&jit_bench_stats, 0, sizeof(jit_bench_stats));
	jit_bench_stats.generation_start = jit_bench_stats.generation_current;
}

void ppc_jit_aarch64_bench_stats_snapshot(ppc_jit_bench_stats *out)
{
	if (out) *out = jit_bench_stats;
}
#endif

/* Drop the block compiled at pc, if there is one */
void ppc_jit_aarch64_invalidate_pc(uint32_t pc)
{
	const struct jit_bc_entry *e = jit_bc_lookup(pc);
	if (!e) return;
	if (!jit_writing)
		jit_cache_begin_write();
	jit_bc_drop((int)(e - jit_bc_pool));
	if (!jit_writing) {
		jit_cache_end_write_only();
		jit_sync_written();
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

/* Conservative RA gate: the current register-cache scaffold is path-insensitive.
 * Enable it for straight-line blocks (no internal conditional branches). Guest-memory
 * accesses ARE now allowed: a flush+reset RA barrier is emitted before each one so the
 * register struct is authoritative across the access (helper/MMIO/fault paths read and
 * may modify guest state via RSTATE). Internal conditional branches remain disqualifying
 * until per-label/per-fault RA state is implemented. */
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
		/* Guest-memory opcodes no longer disqualify the block: a flush+reset RA
		 * barrier is emitted before each such access in the compile loop, keeping
		 * the struct authoritative across the access. Internal conditional branches
		 * still do (the cache scaffold is path-insensitive: a branch target reached
		 * with a different mapping than the fall-through would read wrong regs). */
		if (opc == 16) return false; /* bc/bdnz/bdz can branch within the block */
		if (opc == 18) break;        /* b/bl terminates the block */
		if (opc == 19) {
			uint32_t xo = (op >> 1) & 0x3FF;
			if (xo == 16 || xo == 528) break; /* bclr/bcctr terminate */
		}
	}
	return true;
}

/* Kept out of line: its frame is large enough to need a stack probe, which
 * the cache-hit path in ppc_jit_aarch64_compile() should not pay */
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
	/* Block address cache lookup — return cached block without recompiling. */
	const struct jit_bc_entry *cached = jit_bc_lookup(pc);
	if (cached) {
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
		/* Stale/corrupt cache invariant: a direct predecessor may already have been
		 * patched to this entry's chain_code, so a per-PC unlink would not be enough. */
		ppc_jit_aarch64_flush();
		/* stale/corrupt entry: drop it and recompile fresh from a clean cache */
	}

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

#ifdef SS_JIT_BENCH_CENSUS
	jit_bench_stats.fresh_attempts++;
#endif
	uint32_t *code_start = jit_cache_wp;
	jit_code_ptr = jit_cache_wp;
	jit_compiling_block_pc = pc;
	jit_exit_tag = JIT_EXIT_OTHER;
	jit_compile_sites = -1;
	jit_fp_record_barrier();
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

	/* Chain entry: code position after prologue.
	 * Other blocks chain here via B <chain_code> — RSTATE (x20) must
	 * already be valid and callee-saved regs remain on the outer frame. */
	uint32_t *chain_entry_start = jit_code_ptr;

	jit_blocks_attempted++;
	uint32_t cur_pc = pc;
	int n_compiled = 0;
	bool complete = true;
	bool emitted_exit = false;
	insn_count = 0;
	lazy_cr0_valid = false;
	lazy_cr0_reg = -1;
	jit_vr_flushed = 0;
	ra_reset();
	ra_enabled = block_allows_register_allocation(pc, host_base, guest_base, region_size);
	const uint64_t guest_end = (uint64_t)guest_base + region_size;

	for (int i = 0; i < 512; i++) {
		if (cur_pc < guest_base || (uint64_t)cur_pc + 4 > guest_end)
			break;

		/* Per-instruction overflow guard: never let a block's emitted code cross
		 * jit_cache_end. A single PPC instruction can expand to several KB: the
		 * runtime-count lswx generator emits >1024 words in the worst case, so use
		 * the same 2048-word (8KB) margin as the fresh-block cache-full pre-check.
		 * The NaN fix-ups still to come after the block's exit count too, and
		 * the first must stay in reach of its B.VS (2^18 words). */
		if (n_compiled > 0 && (jit_code_ptr + jit_n_fp_stubs * JIT_FP_STUB_MAX_WORDS
		                       + jit_n_nan_fixups * JIT_NAN_FIXUP_MAX_WORDS >= jit_cache_end - 2048
		    || (jit_n_fp_stubs > 0 && jit_code_ptr - jit_fp_stubs[0].branch[0] >= (1 << 18) - 16384)
		    || (jit_n_nan_fixups > 0 && jit_code_ptr - jit_nan_fixups[0].branch >= (1 << 18) - 16384))) {
			lazy_flush_cr0();
			emit_epilogue_with_pc(cur_pc);
			emitted_exit = true;
			complete = false;
			break;
		}

		const uint8_t *p = host_base + (cur_pc - guest_base);
		uint32_t op = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
		              ((uint32_t)p[2] << 8) | p[3];

		if (op == 0x4E800020 && !jit_denied(op)) { /* blr — block terminator */
			lazy_flush_cr0();
			ra_flush_all();
			a64_ldr_w_imm(RTMP0, RSTATE, PPCR_LR);
			emit_clear_branch_target_low_bits(RTMP0);
			a64_str_w_imm(RTMP0, RSTATE, PPCR_PC);
			emit_indirect_exit();
			emitted_exit = true;
			n_compiled++;
			cur_pc += 4;
			break;
		}

		/* Check if this is a block-terminating opcode. Conditional branches emit
		 * both taken and fall-through return epilogues in compile_one(), so no
		 * later instruction belongs to this compiled block. Keeping the dead
		 * fall-through bytes in n_insns also makes retirement accounting wrong. */
		uint32_t term_opc = op >> 26;
		bool is_terminator = (term_opc == 16 || term_opc == 18 || term_opc == 6); /* bc, b/bl, or SheepShaver helper */
		if (term_opc == 19) {
			uint32_t term_xo = (op >> 1) & 0x3FF;
			if (term_xo == 16 || term_xo == 528) is_terminator = true; /* bclr/bcctr */
			/* isync does not end the block: it leaves it only when icbi
			 * lines are pending, and goes on past it otherwise */
		}
		if (term_opc == 31 && ((op >> 1) & 0x3FF) == 982) is_terminator = true; /* icbi: may invalidate code (the pending lines) + returns to dispatch; MUST end the block so the loop never emits live code (or compile-time chains) past the cache-reset point */

		if (op == 0x00000000) { /* illegal — end of test code / zero-filled memory */
			if (n_compiled == 0) {
#ifdef SS_JIT_BENCH_CENSUS
				jit_bench_stats.compile_failures++;
#endif
				return false; /* don't compile empty blocks */
			}
			lazy_flush_cr0();
			jit_exit_tag = JIT_EXIT_FALLBACK;
			emit_epilogue_with_pc(cur_pc);
			emitted_exit = true;
			n_compiled++;
			cur_pc += 4;
			break;
		}

		/* Record instruction offset for intra-block branches */
		if (insn_count < 512) {
			insn_code_offset[insn_count] = jit_code_ptr;
			insn_ppc_pc[insn_count] = cur_pc;
			insn_count++;
		}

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

		if (jit_denied(op) || !compile_one(op, cur_pc)) {
			jit_total_miss++;
			jit_miss_count[op >> 26]++;
			jit_cum_fail_opc[op >> 26]++;
			if ((op >> 26) == 31) jit_cum_fail_xo31[(op >> 1) & 0x3FF]++;
			jit_cum_fail_total++;
			lazy_flush_cr0();
			jit_exit_tag = JIT_EXIT_FALLBACK;
			emit_epilogue_with_pc(cur_pc);
			emitted_exit = true;
			complete = false;
			break;
		}

		jit_total_hit++;
		n_compiled++;
		cur_pc += 4;

		/* Block-terminating opcodes: compile_one() already emitted the terminal
		 * epilogue/return, even when it ended in a direct chain branch instead of
		 * a RET. Mark that so the outer post-pass doesn't append a spurious
		 * fallthrough epilogue at cur_pc. */
		if (is_terminator) {
			emitted_exit = true;
			break;
		}
	}

	/* Track why blocks are incomplete */
	if (!complete && 0) {
	}

	/* Periodic report */
	if ((jit_blocks_attempted) % 100000 == 0 && jit_blocks_attempted > 0)
		jit_report_misses();

	/* If the block ran off the end of our straight-line window without any
	 * explicit terminator/failure epilogue, end it at the next PPC PC. */
	if (!emitted_exit && n_compiled > 0 && jit_code_ptr > code_start) {
		lazy_flush_cr0();
		emit_epilogue_with_pc(cur_pc);
		complete = false;
	}
	emit_nan_fixups();	/* After the last exit: reached only through their B.VS */
	emit_fp_stubs();	/* Likewise, through their conditional branches */

	size_t code_bytes = (uint8_t *)jit_code_ptr - (uint8_t *)code_start;
	jit_note_written(code_start, code_bytes);
	{
		/* SS_JIT_DUMP=FILE: append each block as guest pc, byte count, host
		 * address and the code, for checking the generated code offline */
		static FILE *dump = NULL;
		static int dump_on = -1;
		if (dump_on < 0) {
			const char *e = getenv("SS_JIT_DUMP");
			dump = e && *e ? fopen(e, "wb") : NULL;
			dump_on = dump != NULL;
		}
		if (dump_on && n_compiled > 0) {
			uint32_t hdr[2] = { pc, (uint32_t)code_bytes };
			uint64_t at = (uint64_t)(uintptr_t)code_start;
			fwrite(hdr, sizeof(hdr), 1, dump);
			fwrite(&at, sizeof(at), 1, dump);
			fwrite(code_start, 1, code_bytes, dump);
			fflush(dump);	/* the tests leave through _exit */
		}
	}
	jit_cache_wp = jit_code_ptr;
	if (jit_cache_wp > jit_cache_high)
		jit_cache_high = jit_cache_wp;

	out->code = code_start;
	out->code_size = code_bytes;
	out->ppc_start_pc = pc;
	out->ppc_end_pc = cur_pc;
	out->n_insns = n_compiled;

	/* Cumulative miss report — doesn't clear counters */
	{
		static uint32_t cum_opc[64] = {0};
		static uint32_t cum_xo31[1024] = {0};
		static uint32_t cum_total = 0;
		static uint32_t cum_report_at = 100000;
		
		if (!complete) {
			/* Record the opcode that caused the failure */
			if (cur_pc >= guest_base && (uint64_t)cur_pc + 4 <= (uint64_t)guest_base + region_size) {
				const uint8_t *fail_p = host_base + (cur_pc - guest_base);
				uint32_t fail_op = ((uint32_t)fail_p[0] << 24) | ((uint32_t)fail_p[1] << 16) |
				                   ((uint32_t)fail_p[2] << 8) | fail_p[3];
				uint32_t fail_opc = fail_op >> 26;
				cum_opc[fail_opc]++;
				if (fail_opc == 31) cum_xo31[(fail_op >> 1) & 0x3FF]++;
				cum_total++;
			}
		}
		
		if (jit_blocks_attempted >= cum_report_at) {
			cum_report_at += 100000;
			if (jit_cum_fail_total == 0)
				goto skip_cum_report;
			fprintf(stderr, "PPC-JIT-A64-CUM: %u fail opcodes in %u blocks (%u attempted), top blockers:\n", jit_cum_fail_total, jit_blocks_attempted - jit_blocks_complete, jit_blocks_attempted);
			/* Copy arrays for sorted output without destroying data */
			uint32_t tmp_opc[64]; memcpy(tmp_opc, jit_cum_fail_opc, sizeof(tmp_opc));
			for (int pass = 0; pass < 15; pass++) {
				uint32_t max_v = 0; int max_i = -1;
				for (int i = 0; i < 64; i++) if (tmp_opc[i] > max_v) { max_v = tmp_opc[i]; max_i = i; }
				if (max_i < 0 || max_v == 0) break;
				fprintf(stderr, "  opc=%d: %u blocks\n", max_i, max_v);
				tmp_opc[max_i] = 0;
			}
			uint32_t tmp_xo[1024]; memcpy(tmp_xo, jit_cum_fail_xo31, sizeof(tmp_xo));
			fprintf(stderr, "PPC-JIT-A64-CUM: top XO31 blockers:\n");
			for (int pass = 0; pass < 10; pass++) {
				uint32_t max_v = 0; int max_i = -1;
				for (int i = 0; i < 1024; i++) if (tmp_xo[i] > max_v) { max_v = tmp_xo[i]; max_i = i; }
				if (max_i < 0 || max_v == 0) break;
				fprintf(stderr, "  XO=%d: %u blocks\n", max_i, max_v);
				tmp_xo[max_i] = 0;
			}
		}
	skip_cum_report: ;
	}

	out->complete = complete;
	if (complete && n_compiled > 0) jit_blocks_complete++;
#ifdef SS_JIT_BENCH_CENSUS
	if (n_compiled > 0) {
		jit_bench_stats.fresh_success++;
		if (complete) jit_bench_stats.fresh_complete++;
		else jit_bench_stats.fresh_partial++;
	} else {
		jit_bench_stats.compile_failures++;
	}
#endif

	/* Insert into block address cache so future executions skip recompilation.
	 * chain_entry_start is the code position immediately after the prologue;
	 * other blocks can branch directly there to skip the callee-save overhead. */
	if (n_compiled > 0) {
		jit_bc_insert(pc, code_start, chain_entry_start, complete, n_compiled);
		static unsigned inserts = 0;
		if (jit_check_enabled() && (++inserts & 1023) == 0)
			jit_check_tables(0, 0);
	} else {
		/* Not kept: its exits are not exits of any block */
		jit_sites_release(jit_compile_sites);
		jit_compile_sites = -1;
	}

	out->chain_code = chain_entry_start;

	return n_compiled > 0;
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
		jit_nc_pc[nc] = pc | 1;
		if (pc < jit_nc_min) jit_nc_min = pc;
		if ((uint64_t)pc + 4 > jit_nc_max) jit_nc_max = (uint64_t)pc + 4;
	}
	return ok;
}

/* A store to [ea, ea + size) went into a line with compiled code (see
 * ppc_jit_code_lines): does it overlap a block? Then the caller has the
 * CPU invalidate the range, and so the blocks. size is at most 128. */
bool ppc_jit_aarch64_store_hits_code(uint32_t ea, uint32_t size)
{
	jit_stats.store_lines++;
	const uint64_t end = (uint64_t)ea + size;
	const uint32_t p0 = ea >> 12, p1 = (uint32_t)((end - 1) >> 12) & (JIT_PAGES - 1);
	for (uint32_t p = p0;; p = (p + 1) & (JIT_PAGES - 1)) {
		for (int k = jit_page_head[p]; k; k = *jit_page_link(k - 1, p)) {
			const struct jit_bc_entry *e = &jit_bc_pool[k - 1];
			if (e->pc < end && (uint64_t)e->pc + (uint64_t)e->n_insns * 4u > ea) {
				static struct jit_log log = { "stores over code" };
				if (jit_log_ok(&log))
					fprintf(stderr, "PPC-JIT-A64: store to %08x (%u bytes) over the block at %08x (%d instructions)\n",
					        ea, size, e->pc, e->n_insns);
				jit_stats.store_hits++;
				return true;
			}
		}
		if (p == p1)
			break;
	}
	jit_stats_report();
	return false;
}

/* Guest code in [start, end) changed: drop the compiled blocks that cover
 * any of it, and only those (see the block address cache). */
void ppc_jit_aarch64_invalidate_range(uint32_t start, uint32_t end)
{
	if (end <= start || !jit_cache_base)
		return;
	jit_stats.ranges++;
	jit_stats.range_bytes += end - start;
	jit_nc_clear_range(start, end);
	if (jit_bc_live == 0)
		return;
	static int victims[JIT_BC_POOL];
	int n = 0;
	const uint32_t p0 = start >> 12, p1 = (end - 1) >> 12;
	if (p1 - p0 < 256) {
		for (uint32_t p = p0; p <= p1; p++)
			for (int k = jit_page_head[p]; k; k = *jit_page_link(k - 1, p)) {
				struct jit_bc_entry *e = &jit_bc_pool[k - 1];
				const uint64_t bend = (uint64_t)e->pc + (uint64_t)e->n_insns * 4u;
				if (!e->dying && e->pc < end && bend > start) {
					e->dying = true;
					victims[n++] = k - 1;
				}
			}
	} else {
		/* A large range: walking the pool is cheaper than its pages */
		for (int i = 0; i < jit_bc_pool_next; i++) {
			struct jit_bc_entry *e = &jit_bc_pool[i];
			const uint64_t bend = (uint64_t)e->pc + (uint64_t)e->n_insns * 4u;
			if (e->code && e->pc < end && bend > start) {
				e->dying = true;
				victims[n++] = i;
			}
		}
	}
	if (n == 0)
		return;
	jit_stats.range_hits++;
	jit_stats.last_flush_start = start;
	jit_stats.last_flush_end = end;
	if (jit_full_flush_mode()) {
		ppc_jit_aarch64_flush();
		jit_stats.flush_range++;
		jit_stats.flush_other--;
		return;
	}
	if (!jit_writing)
		jit_cache_begin_write();
	for (int i = 0; i < n; i++)
		jit_bc_drop(victims[i]);
	if (!jit_writing) {
		jit_cache_end_write_only();
		jit_sync_written();
	}
	if (jit_check_enabled()) {
		static unsigned ranges = 0;
		jit_check_range(start, end, victims, n);
		if ((++ranges & 127) == 0)
			jit_check_tables(start, end);
	}
	jit_stats_report();
}
#endif /* __aarch64__ */
