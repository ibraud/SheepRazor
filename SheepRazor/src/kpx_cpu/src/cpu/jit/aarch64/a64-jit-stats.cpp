/*
 *  a64-jit-stats.cpp — the AArch64 JIT: what SS_JIT_STATS counts and reports
 *
 *  Part of SheepRazor's AArch64 JIT, which began as ppc-jit.cpp, written by
 *  Rui Carmo (https://github.com/rcarmo/macemu-jit, at ba4a541f), GNU GPL,
 *  version 2 or later. Changes for SheepRazor Copyright (C) 2026 Isaac
 *  Braud; a64-jit.cpp lists them.
 */

#ifdef __aarch64__

#include "a64-jit-internal.h"

struct jit_stats_counts jit_stats;
int jit_stats_on = -1;

bool jit_stats_enabled(void) {
	if (jit_stats_on < 0) {
		const char *e = getenv("SS_JIT_STATS");
		jit_stats_on = e && e[0] && e[0] != '0';
	}
	return jit_stats_on > 0;
}

static const char *const jit_exit_name[JIT_EXIT_KINDS] = {
	"after the interpreter", "branch back", "direct, unchained", "to code not compiled",
	"blr/bctr", "icbi", "isync", "emulator op", "FPSCR[RN] not nearest", "other"
};
uint32_t jit_exit_now;
int jit_exit_tag = JIT_EXIT_OTHER;	/* what the next emit_return_to_dispatch() stores */
static uint64_t jit_exits[JIT_EXIT_KINDS];
static uint64_t jit_exits_found[JIT_EXIT_KINDS];
static uint64_t jit_exits_last;
/* blr/bctr exits that found their target compiled: its jump cache entry
 * named it (a flag was up), was empty, or named another PC */
uint64_t jit_jc_why[3];
#define JIT_EXIT_SLOTS 4096
struct jit_exit_slot { uint32_t pc, kind; uint64_t n, found; };
static struct jit_exit_slot jit_exit_tab[JIT_EXIT_SLOTS];

/* A lookup at pc, which found a block or compiled one if found */
void jit_exit_note(uint32_t pc, bool found)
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

void jit_exit_report(void)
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

bool jit_log_ok(struct jit_log *l)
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
struct jit_miss { uint32_t pc, op; uint64_t n; const uint8_t *at; };
static struct jit_miss jit_miss_tab[JIT_MISS_SLOTS];
uint64_t jit_miss_total;
static uint64_t jit_miss_untabled;
static uint64_t jit_miss_last;

void jit_miss_note(uint32_t pc, const uint8_t *at)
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

void jit_miss_report(void)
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

#ifdef SS_JIT_BENCH_CENSUS
ppc_jit_bench_stats jit_bench_stats = {};
#endif

/* ---- Opcode miss tracking ---- */
uint32_t jit_miss_count[64] = {0};  /* primary opcode histogram */
uint32_t jit_xo_miss[1024] = {0};   /* XO opcode histogram for opc=31 */
uint32_t jit_total_miss = 0;
uint32_t jit_total_hit = 0;
uint32_t jit_blocks_attempted = 0;
uint32_t jit_blocks_complete = 0;
uint32_t jit_cum_fail_opc[64] = {0};
uint32_t jit_cum_fail_xo31[1024] = {0};
uint32_t jit_cum_fail_total = 0;

static void jit_report_misses_now(void);

/* Every 100,000 blocks, from the compiler, between two guest instructions:
 * the host flags its FP arithmetic raises are the guest's FPSCR bits until
 * fpscr_sync() reads them, so they are put back as they were (as
 * jit_stats_report does). Before 2026-12-27 they were not, and an FP
 * operation whose block came just before the report could find FPSCR[XX]
 * set by it. */
void jit_report_misses(void) {
	if (jit_total_miss == 0 && jit_total_hit == 0) return;
	fexcept_t flags;
	fegetexceptflag(&flags, FE_ALL_EXCEPT);
	jit_report_misses_now();
	fesetexceptflag(&flags, FE_ALL_EXCEPT);
}

static void jit_report_misses_now(void) {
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

/* The most frequent of counts[], zeroed as it is returned; -1 when all are 0 */
static int jit_take_highest(uint32_t *counts, int n, uint32_t *count) {
	uint32_t max_v = 0; int max_i = -1;
	for (int i = 0; i < n; i++) if (counts[i] > max_v) { max_v = counts[i]; max_i = i; }
	if (max_i < 0)
		return -1;
	*count = max_v;
	counts[max_i] = 0;
	return max_i;
}

/* Cumulative miss report, every 100,000 blocks — doesn't clear counters */
void jit_cum_report(void) {
	static uint32_t cum_report_at = 100000;
	if (jit_blocks_attempted < cum_report_at)
		return;
	cum_report_at += 100000;
	if (jit_cum_fail_total == 0)
		return;
	fprintf(stderr, "PPC-JIT-A64-CUM: %u fail opcodes in %u blocks (%u attempted), top blockers:\n", jit_cum_fail_total, jit_blocks_attempted - jit_blocks_complete, jit_blocks_attempted);
	/* Copy arrays for sorted output without destroying data */
	uint32_t tmp_opc[64]; memcpy(tmp_opc, jit_cum_fail_opc, sizeof(tmp_opc));
	uint32_t n;
	for (int pass = 0; pass < 15; pass++) {
		int opc = jit_take_highest(tmp_opc, 64, &n);
		if (opc < 0) break;
		fprintf(stderr, "  opc=%d: %u blocks\n", opc, n);
	}
	uint32_t tmp_xo[1024]; memcpy(tmp_xo, jit_cum_fail_xo31, sizeof(tmp_xo));
	fprintf(stderr, "PPC-JIT-A64-CUM: top XO31 blockers:\n");
	for (int pass = 0; pass < 10; pass++) {
		int xo = jit_take_highest(tmp_xo, 1024, &n);
		if (xo < 0) break;
		fprintf(stderr, "  XO=%d: %u blocks\n", xo, n);
	}
}

#endif /* __aarch64__ */
