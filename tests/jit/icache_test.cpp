/*
 *  icache_test.cpp — the AArch64 JIT's instruction-cache sync on the host itself
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2
 *  or later.
 *
 *  Short routines are written at places spread over a 64 MB cache from
 *  jit_cache_alloc, run so that the instruction cache holds them, written
 *  again with a new value, synced as the JIT syncs (a64-jit-written.h),
 *  and run again: each must return its new value. Each way of syncing is
 *  tried: one call with its own barriers a range, and passes under one
 *  set of barriers (a64-jit-icache.h); with more writes than the ranges
 *  hold, with fewer, and with no bitmap. Last, with no sync at all: the
 *  places that return their old value then show that the test can see
 *  stale code (this host's count is printed; it does not fail). On
 *  Linux the clean pass (DC CVAU) is also made where CTR_EL0 says the
 *  host does not need it, so that a host with IDC set still runs it.
 *  AArch64 hosts: run.sh icache. Exit 0 when no synced place was stale.
 */

#include "a64-jit-written.h"   /* first: jit-target-cache.hpp needs NULL */
#include "jit-target-cache.hpp"
#include "a64-jit-icache.h"

#include <random>
#include <stdio.h>
#include <vector>

typedef int (*routine)(void);

static const size_t SIZE = 64u << 20;
static uint8_t *base;

static void one_call(void *p, size_t n) { jit_cache_icache_invalidate(p, n); }

/* Places 8 bytes long, each in a 64-byte slot of its own: most spread
 * over the cache, some side by side in neighbouring granules */
static std::vector<size_t> make_places(std::mt19937_64 &rng, int spread, int side_by_side) {
	std::vector<size_t> at;
	std::vector<bool> used(SIZE / 64);
	while ((int)at.size() < spread) {
		const size_t slot = rng() % (SIZE / 64);
		if (used[slot]) continue;
		used[slot] = true;
		at.push_back(slot * 64 + (rng() % 8) * 8);
	}
	const size_t run = (rng() % (SIZE / 64 - 4 * side_by_side)) & ~(size_t)1;
	for (int k = 0; k < side_by_side; k++) {
		const size_t slot = run + 2 * k;   /* one place a 128-byte granule */
		if (used[slot]) continue;
		used[slot] = true;
		at.push_back(slot * 64 + (k % 8) * 8);
	}
	return at;
}

static uint32_t value(int round, size_t i) { return (uint32_t)((round * 131 + i) & 0xffff); }

static void write_all(const std::vector<size_t> &at, int round, jit_written_set *w) {
	jit_cache_begin_write();
	for (size_t i = 0; i < at.size(); i++) {
		uint32_t *c = (uint32_t *)(base + at[i]);
		c[0] = 0x52800000u | (value(round, i) << 5);   /* movz w0, #value */
		c[1] = 0xd65f03c0u;                            /* ret */
		if (w) jit_written_note(w, c, 8);
	}
	jit_cache_end_write_only();
}

static long run_all(const std::vector<size_t> &at, int round) {
	long stale = 0;
	for (size_t i = 0; i < at.size(); i++)
		stale += ((routine)(base + at[i]))() != (int)value(round, i);
	return stale;
}

enum how { ONE_CALL, PASSES, NONE };

static bool force_clean;   /* the clean pass even where IDC leaves it out */

/* rounds of: run (the cache holds the code), write, sync, run again */
static long trial(const char *name, how h, bool granules, int spread, int side_by_side, int rounds,
                  std::mt19937_64 &rng, long *runs) {
	const std::vector<size_t> at = make_places(rng, spread, side_by_side);
	jit_written_set w = {};
	jit_written_init(&w, base, SIZE, 7, granules);
	jit_written_passes passes = {force_clean || jit_icache_needs_clean() ? jit_icache_clean : NULL, jit_icache_cleaned,
	                             jit_icache_needs_invalidate() ? jit_icache_invalidate : NULL, jit_icache_done};
	write_all(at, 0, &w);
	jit_written_sync(&w, base + SIZE, one_call);
	long stale = run_all(at, 0);
	for (int r = 1; r <= rounds; r++) {
		run_all(at, r - 1);
		write_all(at, r, &w);
		if (h == ONE_CALL)
			jit_written_sync(&w, base + SIZE, one_call);
		else if (h == PASSES)
			jit_written_sync_passes(&w, base + SIZE, &passes);
		else
			jit_written_clear(&w);
		stale += run_all(at, r);
	}
	*runs = (long)at.size() * (rounds + 1);
	printf("%-44s %6zu places: %ld of %ld runs stale\n", name, at.size(), stale, *runs);
	jit_written_init(&w, NULL, 0, 7, false);
	return stale;
}

int main() {
	setvbuf(stdout, NULL, _IONBF, 0);
	base = (uint8_t *)jit_cache_alloc(SIZE);
	if (!base) {
		perror("icache_test: jit_cache_alloc");
		return 2;
	}
#if !defined(__APPLE__)
	const jit_icache_host_t &host = jit_icache_host();
	printf("CTR_EL0: data lines %zu B, instruction lines %zu B, clean pass %s, invalidate pass %s\n",
	       (size_t)host.dline, (size_t)host.iline, host.clean ? "needed" : "not needed (IDC)",
	       host.invalidate ? "needed" : "not needed (DIC)");
#endif
	std::mt19937_64 rng(26);
	long bad = 0, runs;
	bad += trial("one call a range, past the ranges", ONE_CALL, true, 400, 64, 200, rng, &runs);
	bad += trial("one call a range, no bitmap", ONE_CALL, false, 400, 64, 20, rng, &runs);
	bad += trial("passes, past the ranges", PASSES, true, 400, 64, 200, rng, &runs);
	bad += trial("passes, within the ranges", PASSES, true, 100, 16, 200, rng, &runs);
	bad += trial("passes, no bitmap", PASSES, false, 400, 64, 20, rng, &runs);
	bad += trial("passes, past the ranges, many places", PASSES, true, 20000, 256, 20, rng, &runs);
#if !defined(__APPLE__)
	force_clean = true;
	bad += trial("passes, the clean pass made", PASSES, true, 400, 64, 200, rng, &runs);
	force_clean = false;
#endif
	const long seen = trial("no sync (stale runs expected)", NONE, true, 64, 0, 200, rng, &runs);
	jit_cache_free(base, SIZE);
	if (!seen)
		printf("icache_test: no stale run without a sync on this host: the test cannot tell a missing sync here\n");
	if (bad) {
		printf("icache_test: %ld stale runs after a sync\n", bad);
		return 1;
	}
	printf("icache_test: all passed\n");
	return 0;
}
