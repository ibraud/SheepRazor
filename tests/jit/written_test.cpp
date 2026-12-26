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
 *  its high-water mark. The sync under one set of barriers makes the
 *  same calls in each of its passes, the barriers between and after,
 *  and nothing at all when nothing was written. Any host: run.sh written.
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

/* The note after the last range is the first in the bitmap; the ranges are
 * still invalidated as noted */
static void test_first_note_past_the_ranges() {
	jit_written_set w = {};
	jit_written_init(&w, base, SIZE, 7, true);
	calls.clear();
	for (int i = 0; i < JIT_WRITTEN_RANGES - 1; i++)
		jit_written_note(&w, base + 0x40000 + i * 16, 8);
	jit_written_note(&w, base + 0x500, 8);           /* the last range */
	CHECK(!w.overflow, "the last range is not past the ranges");
	jit_written_note(&w, base + 0x1ff8, 16);         /* past them: granules 0x3f and 0x40 */
	CHECK(w.overflow && w.past == 1 && !w.whole, "one note past the ranges, in the bitmap");
	jit_written_sync(&w, base + SIZE, record);
	CHECK(calls.size() == JIT_WRITTEN_RANGES + 1, "%zu calls", calls.size());
	if (calls.size() == JIT_WRITTEN_RANGES + 1) {
		CHECK(calls[JIT_WRITTEN_RANGES - 1].off == 0x500 && calls[JIT_WRITTEN_RANGES - 1].len == 8, "the last range as noted");
		CHECK(calls.back().off == 0x1f80 && calls.back().len == 0x100,
		      "two granules across a bitmap word in one call (%zx %zx)", calls.back().off, calls.back().len);
	}
	jit_written_init(&w, NULL, 0, 7, false);
}

/* Runs that start or end on a bitmap word's first or last granule, a run
 * over whole words, and a run that ends with the last word noted, at the
 * JIT's granule of 128 bytes */
static void test_runs_at_word_edges() {
	struct { size_t first, last; } runs[] = {
		{0, 0}, {61, 63}, {65, 65}, {127, 129}, {192, 192}, {255, 255}, {320, 448}, {511, 511}, {700, 767},
	};
	jit_written_set w = {};
	jit_written_init(&w, base, SIZE, 7, true);
	for (int pass = 0; pass < 2; pass++) {   /* twice: the second after a sync */
		calls.clear();
		for (int i = 0; i < JIT_WRITTEN_RANGES; i++)
			jit_written_note(&w, base + 0x80000, 4);
		for (auto &r : runs)
			for (size_t g = r.first; g <= r.last; g++)
				jit_written_note(&w, base + (g << 7) + 0x7e, 2);
		jit_written_sync(&w, base + SIZE, record);
		const size_t n = sizeof runs / sizeof runs[0];
		CHECK(calls.size() == JIT_WRITTEN_RANGES + n, "pass %d: %zu calls", pass, calls.size());
		if (calls.size() == JIT_WRITTEN_RANGES + n)
			for (size_t k = 0; k < n; k++) {
				const call &c = calls[JIT_WRITTEN_RANGES + k];
				CHECK(c.off == runs[k].first << 7 && c.len == (runs[k].last - runs[k].first + 1) << 7,
				      "pass %d run %zu: %zx %zx", pass, k, c.off, c.len);
			}
		bool clear = true;
		for (size_t i = 0; i < w.words; i++) clear = clear && !w.bits[i];
		CHECK(clear && w.lo == w.words && w.hi == 0 && !w.overflow && !w.whole && w.count == 0 && w.past == 0,
		      "pass %d: the set starts afresh after the sync", pass);
	}
	jit_written_init(&w, NULL, 0, 7, false);
}

/* Made-up writes: every byte written is invalidated; past the ranges, no
 * granule that holds none; the calls are runs with a gap between; the
 * bitmap is clear after each sync. */
static void test_random() {
	std::mt19937 rng(26);
	for (unsigned shift : {6u, 7u, 8u, 12u}) {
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

/* The sync under one set of barriers: each pass makes the calls that the
 * sync of one call a range makes, in the same order; the barrier comes
 * between the passes and the last one after; a pass left out makes no
 * calls; nothing written, nothing called; afterwards nothing is pending
 * and the bitmap is clear. */
struct event { char kind; size_t off, len; };
static std::vector<event> events;
static void ev_clean(void *p, size_t n) { events.push_back({'c', (size_t)((uint8_t *)p - base), n}); }
static void ev_cleaned(void) { events.push_back({'b', 0, 0}); }
static void ev_invalidate(void *p, size_t n) { events.push_back({'i', (size_t)((uint8_t *)p - base), n}); }
static void ev_done(void) { events.push_back({'d', 0, 0}); }

/* The events a sync of the passes should make, from the calls of the sync of one call a range */
static std::vector<event> expected(const std::vector<call> &one, bool clean, bool invalidate) {
	std::vector<event> e;
	if (clean)
		for (const call &k : one) e.push_back({'c', k.off, k.len});
	e.push_back({'b', 0, 0});
	if (invalidate)
		for (const call &k : one) e.push_back({'i', k.off, k.len});
	e.push_back({'d', 0, 0});
	return e;
}

static bool same_events(const std::vector<event> &a, const std::vector<event> &b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); i++)
		if (a[i].kind != b[i].kind || a[i].off != b[i].off || a[i].len != b[i].len) return false;
	return true;
}

static void test_passes() {
	std::mt19937 rng(98);
	const jit_written_passes all = {ev_clean, ev_cleaned, ev_invalidate, ev_done};
	const jit_written_passes no_clean = {NULL, ev_cleaned, ev_invalidate, ev_done};
	const jit_written_passes no_invalidate = {ev_clean, ev_cleaned, NULL, ev_done};
	const jit_written_passes *kinds[] = {&all, &no_clean, &no_invalidate};
	for (bool granules : {true, false}) {
		jit_written_set a = {}, b = {};
		jit_written_init(&a, base, SIZE, 7, granules);
		jit_written_init(&b, base, SIZE, 7, granules);
		events.clear();
		jit_written_sync_passes(&a, base + SIZE, &all);
		CHECK(events.empty(), "granules %d: %zu calls with nothing written", granules, events.size());
		for (int trial = 0; trial < 200; trial++) {
			const jit_written_passes *p = kinds[trial % 3];
			const int n = trial % 5 == 0 ? 1 + rng() % 8 : rng() % 2000;
			for (int i = 0; i < n; i++) {
				const size_t len = 1 + rng() % (rng() % 8 ? 8 : 3000);
				const size_t off = rng() % (SIZE - len + 1);
				jit_written_note(&a, base + off, len);
				jit_written_note(&b, base + off, len);
			}
			calls.clear();
			jit_written_sync(&b, base + SIZE / 2, record);
			const uint64_t granules_one = b.granules;
			events.clear();
			CHECK(jit_written_pending(&a), "granules %d trial %d: nothing pending after %d writes", granules, trial, n);
			jit_written_sync_passes(&a, base + SIZE / 2, p);
			CHECK(same_events(events, expected(calls, p->clean != NULL, p->invalidate != NULL)),
			      "granules %d trial %d: %zu events, not the %zu calls of each pass with the barriers around them",
			      granules, trial, events.size(), calls.size());
			CHECK(a.granules == granules_one, "granules %d trial %d: %llu granules counted, not %llu", granules, trial,
			      (unsigned long long)a.granules, (unsigned long long)granules_one);
			CHECK(!jit_written_pending(&a), "granules %d trial %d: still pending after the sync", granules, trial);
			bool clear = true;
			for (size_t i = 0; i < a.words; i++) clear = clear && !a.bits[i];
			CHECK(clear, "granules %d trial %d: the bitmap is not clear after the sync", granules, trial);
			events.clear();
			jit_written_sync_passes(&a, base + SIZE / 2, p);
			CHECK(events.empty(), "granules %d trial %d: %zu calls at a second sync with nothing written",
			      granules, trial, events.size());
			if (failures > 20) return;
		}
		jit_written_init(&a, NULL, 0, 7, false);
		jit_written_init(&b, NULL, 0, 7, false);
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
	test_first_note_past_the_ranges();
	test_runs_at_word_edges();
	test_random();
	test_passes();
	delete[] base;
	if (failures) {
		printf("written_test: %d failures\n", failures);
		return 1;
	}
	printf("written_test: all passed\n");
	return 0;
}
