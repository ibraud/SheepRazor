/*
 *  written_test.cpp — tests of the AArch64 JIT's record of code-cache writes
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2
 *  or later.
 *
 *  a64-jit-written.h with a pretend cache and a pretend invalidate that
 *  records the bytes it is given. Every byte noted must be invalidated at
 *  the sync. Past the ranges, only the granules written are, each run of
 *  neighbouring granules in one call; without a bitmap, the cache up to
 *  its high-water mark. Any host: run.sh written.
 */

#include "a64-jit-written.h"

#include <random>
#include <stdio.h>
#include <vector>

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const size_t SIZE = 1u << 20;   /* the pretend cache: 1 MB */
static uint8_t *base;

struct call { size_t off, len; };
static std::vector<call> calls;
static void record(void *p, size_t n) { calls.push_back({(size_t)((uint8_t *)p - base), n}); }

/* Bytes the calls covered, one flag a byte */
static std::vector<uint8_t> covered() {
	std::vector<uint8_t> c(SIZE);
	for (const call &k : calls)
		for (size_t i = 0; i < k.len; i++)
			if (k.off + i < SIZE) c[k.off + i] = 1;
	return c;
}

/* Every call inside the cache */
static bool calls_inside() {
	for (const call &k : calls)
		if (k.off > SIZE || k.len > SIZE - k.off) return false;
	return true;
}

static void test_ranges_only() {
	jit_written_set w = {};
	jit_written_init(&w, base, SIZE, 12, true);
	calls.clear();
	for (int i = 0; i < JIT_WRITTEN_RANGES; i++)
		jit_written_note(&w, base + i * 1000, 4 + i);
	jit_written_note(&w, base + 5, 0);   /* nothing written: not a range */
	jit_written_sync(&w, base + SIZE, record);
	CHECK(calls.size() == JIT_WRITTEN_RANGES, "%zu calls for %d ranges", calls.size(), JIT_WRITTEN_RANGES);
	bool same = true;
	for (int i = 0; i < (int)calls.size(); i++)
		same = same && calls[i].off == (size_t)i * 1000 && calls[i].len == (size_t)(4 + i);
	CHECK(same, "the ranges are invalidated as noted, in order");
	CHECK(w.granules == 0, "no granules under the ranges");
	jit_written_init(&w, NULL, 0, 12, false);
}

static void test_whole_without_bitmap() {
	jit_written_set w = {};
	jit_written_init(&w, base, SIZE, 12, false);
	calls.clear();
	for (int i = 0; i < JIT_WRITTEN_RANGES + 1; i++)
		jit_written_note(&w, base + i * 8, 4);
	jit_written_sync(&w, base + 300000, record);
	CHECK(calls.size() == 1 && calls[0].off == 0 && calls[0].len == 300000,
	      "past the ranges without a bitmap: the cache to its high-water mark (%zu calls)", calls.size());
	calls.clear();
	jit_written_note(&w, base + 64, 4);
	jit_written_sync(&w, base + 300000, record);
	CHECK(calls.size() == 1 && calls[0].off == 64 && calls[0].len == 4, "the next sync starts afresh");
	jit_written_init(&w, NULL, 0, 12, false);
}

static void test_granules() {
	jit_written_set w = {};
	jit_written_init(&w, base, SIZE, 12, true);
	calls.clear();
	for (int i = 0; i < JIT_WRITTEN_RANGES; i++)
		jit_written_note(&w, base + 0x80000 + i * 4, 4);
	jit_written_note(&w, base + 0x1004, 4);        /* granule 1 */
	jit_written_note(&w, base + 0x2ffe, 4);        /* granules 2 and 3: across the boundary */
	jit_written_note(&w, base + 0x9000, 4);        /* granule 9 */
	jit_written_note(&w, base + SIZE - 4, 4);      /* the last granule */
	jit_written_sync(&w, base + SIZE, record);
	CHECK(calls.size() == JIT_WRITTEN_RANGES + 3, "%zu calls", calls.size());
	if (calls.size() == JIT_WRITTEN_RANGES + 3) {
		const call *g = &calls[JIT_WRITTEN_RANGES];
		CHECK(g[0].off == 0x1000 && g[0].len == 0x3000, "granules 1 to 3 in one call (%zx %zx)", g[0].off, g[0].len);
		CHECK(g[1].off == 0x9000 && g[1].len == 0x1000, "granule 9 alone (%zx %zx)", g[1].off, g[1].len);
		CHECK(g[2].off == SIZE - 0x1000 && g[2].len == 0x1000, "the last granule (%zx %zx)", g[2].off, g[2].len);
	}
	CHECK(w.granules == 5, "%llu granules", (unsigned long long)w.granules);
	calls.clear();
	jit_written_sync(&w, base + SIZE, record);
	CHECK(calls.empty(), "nothing noted: nothing invalidated (%zu calls)", calls.size());
	jit_written_init(&w, NULL, 0, 12, false);
}

/* A cache whose size is not a whole number of granules */
static void test_last_partial_granule() {
	jit_written_set w = {};
	const size_t size = 0x2800;
	jit_written_init(&w, base, size, 12, true);
	calls.clear();
	for (int i = 0; i < JIT_WRITTEN_RANGES; i++)
		jit_written_note(&w, base, 4);
	jit_written_note(&w, base + 0x27fc, 4);
	jit_written_sync(&w, base + size, record);
	CHECK(calls.size() == JIT_WRITTEN_RANGES + 1 && calls.back().off == 0x2000 && calls.back().len == 0x800,
	      "the last granule ends at the cache's end (%zx %zx)", calls.back().off, calls.back().len);
	jit_written_init(&w, NULL, 0, 12, false);
}

/* A write outside the cache cannot be marked: the whole cache */
static void test_outside() {
	jit_written_set w = {};
	jit_written_init(&w, base, SIZE / 2, 12, true);
	calls.clear();
	for (int i = 0; i < JIT_WRITTEN_RANGES; i++)
		jit_written_note(&w, base, 4);
	jit_written_note(&w, base + 0x3000, 4);
	jit_written_note(&w, base + SIZE / 2 - 2, 4);   /* runs past the end */
	jit_written_sync(&w, base + 0x40000, record);
	CHECK(calls.size() == 1 && calls[0].off == 0 && calls[0].len == 0x40000, "outside: the whole cache (%zu calls)", calls.size());
	bool clear = true;
	for (size_t i = 0; i < w.words; i++) clear = clear && !w.bits[i];
	CHECK(clear, "the bitmap is clear after the sync");
	jit_written_init(&w, NULL, 0, 12, false);
}

/* Every granule written: one call over the whole cache, no more than before */
static void test_every_granule() {
	jit_written_set w = {};
	jit_written_init(&w, base, SIZE, 12, true);
	calls.clear();
	for (int i = 0; i < JIT_WRITTEN_RANGES; i++)
		jit_written_note(&w, base, 4);
	for (size_t o = 0; o < SIZE; o += 0x1000)
		jit_written_note(&w, base + o + 0x10, 4);
	jit_written_sync(&w, base + SIZE, record);
	CHECK(calls.size() == JIT_WRITTEN_RANGES + 1 && calls.back().off == 0 && calls.back().len == SIZE,
	      "every granule: one call over the cache (%zu calls)", calls.size());
	jit_written_init(&w, NULL, 0, 12, false);
}

/* Made-up writes: every byte written is invalidated; past the ranges, no
 * granule that holds none; the calls are runs with a gap between; the
 * bitmap is clear after each sync. */
static void test_random() {
	std::mt19937 rng(26);
	for (unsigned shift : {6u, 8u, 12u}) {
		jit_written_set w = {};
		jit_written_init(&w, base, SIZE, shift, true);
		for (int trial = 0; trial < 300; trial++) {
			calls.clear();
			std::vector<uint8_t> written(SIZE), granule_written(SIZE >> shift);
			const int n = rng() % 3000;
			for (int i = 0; i < n; i++) {
				const size_t len = 1 + rng() % (rng() % 8 ? 8 : 5000);
				const size_t off = rng() % (SIZE - len + 1);
				jit_written_note(&w, base + off, len);
				for (size_t b = off; b < off + len; b++) {
					written[b] = 1;
					if (i >= JIT_WRITTEN_RANGES) granule_written[b >> shift] = 1;
				}
			}
			jit_written_sync(&w, base + SIZE, record);
			CHECK(calls_inside(), "shift %u trial %d: a call outside the cache", shift, trial);
			std::vector<uint8_t> c = covered();
			size_t missed = 0;
			for (size_t b = 0; b < SIZE; b++) missed += written[b] && !c[b];
			CHECK(!missed, "shift %u trial %d: %zu bytes written and not invalidated", shift, trial, missed);
			size_t extra = 0, gaps = 0;
			const size_t first_granule_call = n < JIT_WRITTEN_RANGES ? n : JIT_WRITTEN_RANGES;
			for (size_t k = first_granule_call; k < calls.size(); k++) {
				const call &g = calls[k];
				CHECK(g.off % ((size_t)1 << shift) == 0, "shift %u trial %d: a run not on a granule", shift, trial);
				for (size_t o = g.off; o < g.off + g.len; o += (size_t)1 << shift)
					extra += !granule_written[o >> shift];
				if (k > first_granule_call && calls[k - 1].off + calls[k - 1].len >= g.off) gaps++;
			}
			CHECK(!extra, "shift %u trial %d: %zu granules invalidated with nothing written past the ranges", shift, trial, extra);
			CHECK(!gaps, "shift %u trial %d: %zu runs not apart from the one before", shift, trial, gaps);
			bool clear = true;
			for (size_t i = 0; i < w.words; i++) clear = clear && !w.bits[i];
			CHECK(clear, "shift %u trial %d: the bitmap is not clear after the sync", shift, trial);
			if (failures > 20) return;
		}
		jit_written_init(&w, NULL, 0, shift, false);
	}
}

int main() {
	base = new uint8_t[SIZE];
	test_ranges_only();
	test_whole_without_bitmap();
	test_granules();
	test_last_partial_granule();
	test_outside();
	test_every_granule();
	test_random();
	delete[] base;
	if (failures) {
		printf("written_test: %d failures\n", failures);
		return 1;
	}
	printf("written_test: all passed\n");
	return 0;
}
