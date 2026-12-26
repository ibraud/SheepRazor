/*
 *  a64-jit-blocks.cpp — the AArch64 JIT: the compiled blocks: found by guest PC, chained, dropped by range
 *
 *  Part of SheepRazor's AArch64 JIT, which began as ppc-jit.cpp, written by
 *  Rui Carmo (https://github.com/rcarmo/macemu-jit, at ba4a541f), GNU GPL,
 *  version 2 or later. Changes for SheepRazor Copyright (C) 2026 Isaac
 *  Braud; a64-jit.cpp lists them.
 */

#ifdef __aarch64__

#include "a64-jit-internal.h"
#include "jit-target-cache.hpp"
#include "a64-jit-written.h"
#include "a64-jit-icache.h"

/* ---- Code cache ---- */
uint8_t  *jit_cache_base = NULL;
size_t    jit_cache_size = 0;
uint32_t *jit_cache_wp   = NULL;
uint32_t *jit_cache_end  = NULL;
uint32_t *jit_cache_high = NULL;   /* the most of the cache ever written */

static int jit_bc_live = 0;  /* blocks in the block address cache */

static void jit_stats_report_now(void);

/* The report's own FP arithmetic raises host flags, which are the guest's
 * FPSCR bits until fpscr_sync() reads them: they are put back as they were */
void jit_stats_report(void) {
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
	fprintf(stderr, "PPC-JIT-A64-STATS: stores into lines with code %llu, over code %llu; FP records compiled %llu, of them jumped over %llu; icache syncs past the ranges %llu (%llu writes past them), %llu KB\n",
	        (unsigned long long)jit_stats.store_lines, (unsigned long long)jit_stats.store_hits,
	        (unsigned long long)jit_stats.fp_records, (unsigned long long)jit_stats.fp_records_dead,
	        (unsigned long long)jit_stats.icache_past, (unsigned long long)jit_stats.icache_past_notes,
	        (unsigned long long)jit_stats.icache_past_kb);
	jit_miss_report();
	jit_exit_report();
}

/* Code written since the last sync (a compile, the drop of blocks, a
 * flush), made visible to instruction fetch once the write window is
 * closed: see a64-jit-written.h. A granule is 128 bytes, a cache line
 * of Apple's cores and two of the Pi 5's. The sync passes over all the
 * ranges and runs under one set of barriers (a64-jit-icache.h); each
 * line costs about 20 ns. */
#define JIT_WRITTEN_SHIFT 7
static jit_written_set jit_written;
static bool jit_icache_batch = true;
static jit_written_passes jit_icache_passes;

/* SS_JIT_ICACHE_GRANULES=0: past the ranges, the sync takes the whole
 * cache up to the most of it ever written, as before 2026-12-26.
 * SS_JIT_ICACHE_BATCH=0: one call with its own barriers for each range
 * and run, as before 2026-12-26 (130 to 170 ns a call). */
void jit_written_setup(void) {
	const char *e = getenv("SS_JIT_ICACHE_GRANULES");
	jit_written_init(&jit_written, jit_cache_base, jit_cache_size, JIT_WRITTEN_SHIFT, !(e && e[0] == '0'));
	e = getenv("SS_JIT_ICACHE_BATCH");
	jit_icache_batch = !(e && e[0] == '0');
	jit_icache_passes.clean = jit_icache_needs_clean() ? jit_icache_clean : NULL;
	jit_icache_passes.cleaned = jit_icache_cleaned;
	jit_icache_passes.invalidate = jit_icache_needs_invalidate() ? jit_icache_invalidate : NULL;
	jit_icache_passes.done = jit_icache_done;
}

void jit_note_written(void *p, size_t n) {
	jit_written_note(&jit_written, p, n);
}

static void jit_icache_invalidate_range(void *p, size_t n) {
	jit_cache_icache_invalidate(p, n);
}

void jit_sync_written(void) {
	const bool past = jit_written.overflow;
	const bool whole = jit_written.whole;
	const uint64_t notes = jit_written.past;
#if defined(__APPLE__)
	/* The whole cache is one range: Apple's own routine takes 64 MB in
	 * 11.5 ms on an M-series Mac, the passes (which wait after every 20
	 * lines on every core) in 12.8. On a Pi 5 the passes are the faster. */
	const bool one_call = past && whole;
#else
	const bool one_call = false;
#endif
	if (jit_icache_batch && !one_call)
		jit_written_sync_passes(&jit_written, (uint8_t *)jit_cache_high, &jit_icache_passes);
	else
		jit_written_sync(&jit_written, (uint8_t *)jit_cache_high, jit_icache_invalidate_range);
	if (past) {
		jit_stats.icache_past++;
		jit_stats.icache_past_notes += notes;
		jit_stats.icache_past_kb += whole ? (size_t)((uint8_t *)jit_cache_high - jit_cache_base) >> 10
		                                  : (jit_written.granules << JIT_WRITTEN_SHIFT) >> 10;
	}
}

static_assert(512 * 4 <= 4096, "a block is on at most two pages");

struct jit_chain_site chain_site_pool[JIT_SITE_POOL];
static int chain_site_heads[JIT_BC_BUCKETS]; /* -1=empty; initialised by jit_bc_flush() before first use */
static int chain_site_pool_next = 0;
static int chain_site_free = -1;
int jit_compile_sites = -1;           /* sites of the block being compiled */

struct jit_bc_entry jit_bc_pool[JIT_BC_POOL];
int jit_bc_heads[JIT_BC_BUCKETS];  /* -1=empty; initialised by jit_bc_flush() before first use */
static int jit_bc_pool_next = 0;          /* entries ever used since the last flush */
static int jit_bc_free = -1;              /* dropped entries, for reuse */
static int jit_page_head[JIT_PAGES];      /* entry + 1 of the first block on the page, 0 = none */

static_assert(sizeof(struct jit_jc_entry) == 16 && offsetof(struct jit_jc_entry, chain_code) == 8,
              "emit_indirect_exit() reads entries as 16 bytes, chain_code at 8");
struct jit_jc_entry jit_jc[JIT_JC_SIZE];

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

bool jit_store_check_enabled(void) {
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

uint32_t jit_nc_pc[JIT_NC_SIZE];
uint64_t jit_nc_min = UINT64_MAX;
uint64_t jit_nc_max = 0;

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

void jit_bc_flush(void) {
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

bool jit_chain_enabled(void) {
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
bool jit_chain_back_enabled(void) {
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("SS_JIT_CHAIN_BACK");
		on = !(e && e[0] == '0');
	}
	return on && jit_chain_enabled();
}

/* SS_JIT_JUMP_CACHE=0: blr and bctr always return to the dispatcher */
bool jit_jump_cache_enabled(void) {
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("SS_JIT_JUMP_CACHE");
		on = !(e && e[0] == '0');
	}
	return on && jit_chain_enabled();
}

/* Point a site at chain_code. Writes inside the block being compiled are
 * made visible with the rest of it; other writes are noted. */
bool jit_site_link(struct jit_chain_site *site, uint32_t *chain_code, bool note) {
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
int jit_site_new(uint32_t target_pc, uint32_t *patch_loc) {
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
void jit_sites_release(int s) {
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

bool jit_bc_full(void) {
	return jit_bc_free < 0 && jit_bc_pool_next >= JIT_BC_POOL;
}

/* Called inside the compile's write window. The sites recorded during the
 * compile become the block's. */
void jit_bc_insert(uint32_t pc, uint32_t *code, uint32_t *chain_code, bool complete, int n_insns) {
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
bool jit_check_enabled(void) {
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

void jit_check_tables(uint32_t start, uint32_t end) {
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

/* True while a compile has the code cache open for writing */
bool jit_writing = false;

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
