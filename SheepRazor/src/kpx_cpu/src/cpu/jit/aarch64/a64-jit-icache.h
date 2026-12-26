/*
 *  a64-jit-icache.h — the AArch64 JIT: written code made visible to
 *  instruction fetch, many ranges under one set of barriers
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2
 *  or later.
 *
 *  jit_cache_icache_invalidate() (jit-target-cache.hpp) takes one range
 *  and waits on its own barriers: 130 to 170 ns a call, against about
 *  20 ns a line. A sync of thousands of short runs (a64-jit-written.h)
 *  spent nearly all its time in them. These pieces let the sync put one
 *  set of barriers around all its ranges:
 *
 *    jit_icache_clean(p, n), each range       DC CVAU, where it is needed
 *    jit_icache_cleaned()                     DSB ISH
 *    jit_icache_invalidate(p, n), each range  IC IVAU, where it is needed
 *    jit_icache_done()                        DSB ISH, ISB
 *
 *  Linux: the line sizes, and whether each pass is needed, come from
 *  CTR_EL0, which Linux lets user code read (where cores differ, or an
 *  erratum calls for it, the kernel answers with the values safe on
 *  every core). With IDC set, instruction fetch sees the data cache and
 *  the clean pass is left out; with DIC set, the invalidate pass is.
 *
 *  macOS: reading CTR_EL0 from user code traps, so this does what
 *  sys_icache_invalidate does there: no clean, a DSB ISH, the invalidate
 *  in 64-byte steps, a DSB ISH and an ISB. Apple's routine also waits
 *  with a DSB ISH after every 20 lines on some of its cores; this does
 *  so on every core, counting the lines across ranges.
 *
 *  Only the JIT's own thread syncs, so the line count is a plain static.
 */

#ifndef A64_JIT_ICACHE_H
#define A64_JIT_ICACHE_H

#include <stddef.h>
#include <stdint.h>

#if defined(__APPLE__)

#define JIT_ICACHE_APPLE_LINE 64
#define JIT_ICACHE_APPLE_RUN 20

static unsigned jit_icache_lines_since_dsb;

static inline bool jit_icache_needs_clean(void) { return false; }
static inline bool jit_icache_needs_invalidate(void) { return true; }

static inline void jit_icache_clean(void *p, size_t n) { (void)p; (void)n; }

static inline void jit_icache_cleaned(void) {
	__asm__ volatile("dsb ish" ::: "memory");
	jit_icache_lines_since_dsb = 0;
}

static inline void jit_icache_invalidate(void *p, size_t n) {
	const uintptr_t end = (uintptr_t)p + n;
	for (uintptr_t a = (uintptr_t)p & ~(uintptr_t)(JIT_ICACHE_APPLE_LINE - 1); a < end; a += JIT_ICACHE_APPLE_LINE) {
		__asm__ volatile("ic ivau, %0" :: "r"(a) : "memory");
		if (++jit_icache_lines_since_dsb == JIT_ICACHE_APPLE_RUN) {
			__asm__ volatile("dsb ish" ::: "memory");
			jit_icache_lines_since_dsb = 0;
		}
	}
}

#else

struct jit_icache_host_t {
	uintptr_t dline, iline;   /* the smallest lines, in bytes */
	bool clean, invalidate;   /* each pass needed */
};

static inline jit_icache_host_t jit_icache_read_host(void) {
	uint64_t ctr;
	__asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
	jit_icache_host_t h;
	h.dline = (uintptr_t)4 << ((ctr >> 16) & 0xf);   /* DminLine, log2 of words */
	h.iline = (uintptr_t)4 << (ctr & 0xf);           /* IminLine */
	h.clean = !((ctr >> 28) & 1);                    /* IDC */
	h.invalidate = !((ctr >> 29) & 1);               /* DIC */
	return h;
}

static inline const jit_icache_host_t &jit_icache_host(void) {
	static const jit_icache_host_t h = jit_icache_read_host();
	return h;
}

static inline bool jit_icache_needs_clean(void) { return jit_icache_host().clean; }
static inline bool jit_icache_needs_invalidate(void) { return jit_icache_host().invalidate; }

static inline void jit_icache_clean(void *p, size_t n) {
	const uintptr_t line = jit_icache_host().dline, end = (uintptr_t)p + n;
	for (uintptr_t a = (uintptr_t)p & ~(line - 1); a < end; a += line)
		__asm__ volatile("dc cvau, %0" :: "r"(a) : "memory");
}

static inline void jit_icache_cleaned(void) {
	__asm__ volatile("dsb ish" ::: "memory");
}

static inline void jit_icache_invalidate(void *p, size_t n) {
	const uintptr_t line = jit_icache_host().iline, end = (uintptr_t)p + n;
	for (uintptr_t a = (uintptr_t)p & ~(line - 1); a < end; a += line)
		__asm__ volatile("ic ivau, %0" :: "r"(a) : "memory");
}

#endif

static inline void jit_icache_done(void) {
	__asm__ volatile("dsb ish" ::: "memory");
	__asm__ volatile("isb" ::: "memory");
}

#endif /* A64_JIT_ICACHE_H */
