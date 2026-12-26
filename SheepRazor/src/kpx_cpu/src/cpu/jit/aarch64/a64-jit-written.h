/*
 *  a64-jit-written.h — the AArch64 JIT: the code-cache bytes written since the last sync
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2
 *  or later.
 *
 *  Code written into the cache reaches instruction fetch only once the
 *  instruction cache is invalidated over it, and macOS wants the write
 *  window closed first. So the writes are noted as they are made (a
 *  compiled block, a chain site linked or unlinked) and invalidated
 *  together at the sync.
 *
 *  The first JIT_WRITTEN_RANGES writes are kept as they are. Each write
 *  after those marks the granules (1 << shift bytes of the cache) it
 *  touches in a bitmap over the cache, and the sync invalidates the
 *  marked granules, each run of neighbouring ones as one range. A drop
 *  of a few hundred blocks unlinks more sites than the ranges hold.
 *
 *  The sync makes one call for each range (jit_written_sync), each with
 *  its own barriers, or passes over all of them under one set of
 *  barriers (jit_written_sync_passes, with a64-jit-icache.h).
 *
 *  Without a bitmap (SS_JIT_ICACHE_GRANULES=0), a write past the ranges
 *  makes the sync invalidate the whole cache up to the most of it ever
 *  written, as before 2026-12-26: 64 MB, 11 to 13 ms on an M-series Mac,
 *  7 to 9 ms on a Raspberry Pi 5.
 *
 *  No host calls here: the sync is given the calls to make, so
 *  tests/jit/written_test.cpp runs this on any host.
 */

#ifndef A64_JIT_WRITTEN_H
#define A64_JIT_WRITTEN_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define JIT_WRITTEN_RANGES 256

struct jit_written_set {
	uint8_t *base;               /* the code cache */
	size_t   size;
	void    *at[JIT_WRITTEN_RANGES];
	size_t   len[JIT_WRITTEN_RANGES];
	int      count;              /* ranges kept */
	bool     overflow;           /* a write past the ranges */
	bool     whole;              /* the sync takes the whole cache */
	unsigned shift;              /* log2 of a granule's bytes */
	uint64_t *bits;              /* a bit for each granule; NULL: no bitmap */
	size_t   words;
	size_t   lo, hi;             /* marked bits lie in words [lo, hi) */
	uint64_t past;               /* writes past the ranges since the last sync */
	uint64_t granules;           /* marked at the last sync (for the counts) */
};

/* Sets up w over the cache [base, base + size). With granules false, or
 * when the bitmap cannot be had, a write past the ranges makes the sync
 * take the whole cache. */
static inline void jit_written_init(jit_written_set *w, uint8_t *base, size_t size,
                                    unsigned shift, bool granules) {
	free(w->bits);
	memset(w, 0, sizeof(*w));
	w->base = base;
	w->size = size;
	w->shift = shift;
	if (granules && size) {
		const size_t n = ((size - 1) >> shift) + 1;
		w->words = (n + 63) / 64;
		w->bits = (uint64_t *)calloc(w->words, sizeof(uint64_t));
		if (!w->bits)
			w->words = 0;
	}
	w->lo = w->words;
	w->hi = 0;
}

static inline void jit_written_note(jit_written_set *w, void *p, size_t n) {
	if (!n)
		return;
	if (w->count < JIT_WRITTEN_RANGES) {
		w->at[w->count] = p;
		w->len[w->count] = n;
		w->count++;
		return;
	}
	w->overflow = true;
	w->past++;
	const uint8_t *q = (const uint8_t *)p;
	if (!w->bits || q < w->base || n > w->size || (size_t)(q - w->base) > w->size - n) {
		w->whole = true;
		return;
	}
	const size_t first = (size_t)(q - w->base) >> w->shift;
	const size_t last = ((size_t)(q - w->base) + n - 1) >> w->shift;
	for (size_t g = first; g <= last; g++)
		w->bits[g >> 6] |= (uint64_t)1 << (g & 63);
	if ((first >> 6) < w->lo)
		w->lo = first >> 6;
	if ((last >> 6) + 1 > w->hi)
		w->hi = (last >> 6) + 1;
}

typedef void (*jit_written_invalidate_fn)(void *p, size_t n);

/* Invalidates granules [first, end), the last one cut at the cache's end */
static inline void jit_written_run(jit_written_set *w, size_t first, size_t end,
                                   jit_written_invalidate_fn invalidate) {
	const size_t from = first << w->shift;
	size_t to = end << w->shift;
	if (to > w->size)
		to = w->size;
	invalidate(w->base + from, to - from);
	w->granules += end - first;
}

/* True when something was written since the last sync */
static inline bool jit_written_pending(const jit_written_set *w) {
	return w->count || w->overflow;
}

/* Calls fn for each range and run of granules written, or for the
 * cache up to high (the end of the most of it ever written) when a
 * write past the ranges had no bitmap to go in. Changes nothing but the
 * granule count, so it can be called once for each pass of a sync. */
static inline void jit_written_visit(jit_written_set *w, uint8_t *high,
                                     jit_written_invalidate_fn fn) {
	w->granules = 0;
	if (w->overflow && w->whole) {
		if (high > w->base)
			fn(w->base, (size_t)(high - w->base));
		return;
	}
	for (int i = 0; i < w->count; i++)
		fn(w->at[i], w->len[i]);
	const size_t none = (size_t)-1;
	size_t run = none;   /* first granule of the run being gathered */
	for (size_t i = w->lo; i < w->hi; i++) {
		const uint64_t b = w->bits[i];
		if (b == (run == none ? 0 : ~(uint64_t)0))
			continue;   /* no run starts or ends in this word */
		for (unsigned k = 0; k < 64; k++) {
			const bool set = (b >> k) & 1;
			if (set && run == none)
				run = i * 64 + k;
			else if (!set && run != none) {
				jit_written_run(w, run, i * 64 + k, fn);
				run = none;
			}
		}
	}
	if (run != none)
		jit_written_run(w, run, w->hi * 64, fn);
}

/* Starts afresh: nothing written */
static inline void jit_written_clear(jit_written_set *w) {
	if (w->hi > w->lo)
		memset(w->bits + w->lo, 0, (w->hi - w->lo) * sizeof(uint64_t));
	w->count = 0;
	w->past = 0;
	w->overflow = false;
	w->whole = false;
	w->lo = w->words;
	w->hi = 0;
}

/* Invalidates what was written, one call (with its own barriers) for
 * each range and run, then starts afresh */
static inline void jit_written_sync(jit_written_set *w, uint8_t *high,
                                    jit_written_invalidate_fn invalidate) {
	jit_written_visit(w, high, invalidate);
	jit_written_clear(w);
}

/* A sync under one set of barriers (a64-jit-icache.h): the clean pass
 * over every range and run, the barrier between, the invalidate pass,
 * the barriers at the end. A pass left NULL is not made; with nothing
 * written, nothing is called. */
struct jit_written_passes {
	jit_written_invalidate_fn clean;
	void (*cleaned)(void);
	jit_written_invalidate_fn invalidate;
	void (*done)(void);
};

static inline void jit_written_sync_passes(jit_written_set *w, uint8_t *high,
                                           const jit_written_passes *p) {
	if (jit_written_pending(w)) {
		if (p->clean)
			jit_written_visit(w, high, p->clean);
		p->cleaned();
		if (p->invalidate)
			jit_written_visit(w, high, p->invalidate);
		p->done();
	}
	jit_written_clear(w);
}

#endif /* A64_JIT_WRITTEN_H */
