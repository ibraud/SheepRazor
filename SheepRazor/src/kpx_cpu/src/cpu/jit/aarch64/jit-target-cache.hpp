/*
 *  jit-target-cache.hpp — AArch64 JIT code cache management
 *
 *  From khawkins98/sheepstation at 70b399bb. The cache flush is Rui
 *  Carmo's (rcarmo/macemu-jit); the macOS W^X handling (MAP_JIT,
 *  per-thread write protection, sys_icache_invalidate) is Ken Hawkins'
 *  (SheepStation, https://github.com/khawkins98/sheepstation). GNU GPL,
 *  version 2 or later.
 *  Changed for SheepRazor: the flush's line sizes come from CTR_EL0.
 *
 *  AArch64 requires explicit cache maintenance after writing code:
 *    1. DC CVAU  — clean data cache line to Point of Unification
 *    2. DSB ISH  — ensure clean completes
 *    3. IC IVAU  — invalidate instruction cache line
 *    4. DSB ISH  — ensure invalidation completes
 *    5. ISB      — synchronize instruction stream
 */

#ifndef JIT_TARGET_CACHE_HPP
#define JIT_TARGET_CACHE_HPP

#include <stdint.h>
#include <sys/mman.h>

/* ---- W^X / write-protect policy ----------------------------------------
 *
 * macOS arm64 enforces W^X: anonymous RWX mappings are rejected with EPERM.
 * The supported route is MAP_JIT (no entitlement needed for ad-hoc-signed
 * builds) plus per-thread write-protect toggling: pthread_jit_write_protect_np(0)
 * before writing code, pthread_jit_write_protect_np(1) afterwards, then an
 * sys_icache_invalidate() for instruction-cache coherence.
 *
 * Linux arm64 keeps its existing behavior byte-for-byte: a plain
 * MAP_PRIVATE|MAP_ANONYMOUS RWX mapping and the manual DC CVAU / IC IVAU
 * cache maintenance in jit_cache_flush(). The begin/end-write hooks are
 * no-ops there, and jit_cache_flush() (called from the same write sites)
 * performs the icache maintenance exactly as before. */
#if defined(__APPLE__) && defined(__aarch64__)
#include <pthread.h>
#include <libkern/OSCacheControl.h>
#define JIT_CACHE_MAP_FLAGS (MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT)
static inline void jit_cache_begin_write(void) {
    pthread_jit_write_protect_np(0); /* make JIT region writable on this thread */
}
static inline void jit_cache_end_write(void *addr, size_t len) {
    pthread_jit_write_protect_np(1); /* make JIT region executable again */
    sys_icache_invalidate(addr, len);
}
static inline void jit_cache_end_write_only(void) {
    pthread_jit_write_protect_np(1); /* make JIT region executable again without flushing */
}
#else
#define JIT_CACHE_MAP_FLAGS (MAP_PRIVATE | MAP_ANONYMOUS)
static inline void jit_cache_begin_write(void) {}
static inline void jit_cache_end_write(void *addr, size_t len) {
    /* Linux arm64: icache maintenance is performed by jit_cache_flush(),
     * which the write sites already call. Nothing to do here. */
    (void)addr; (void)len;
}
static inline void jit_cache_end_write_only(void) {}
#endif

#if !defined(__APPLE__)
/* The smallest data and instruction cache lines, in bytes, read once,
 * at the first flush, from CTR_EL0: DminLine (bits 19:16) and IminLine
 * (bits 3:0) are log2 of the line in 4-byte words. A fixed step longer
 * than a core's lines would skip some of them and leave stale code.
 * Linux lets user space read CTR_EL0, and where cores differ it gives
 * the smallest lines of any. */
struct jit_cache_lines_t { uintptr_t d, i; };
static inline jit_cache_lines_t jit_cache_read_lines(void) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    jit_cache_lines_t l;
    l.d = (uintptr_t)4 << ((ctr >> 16) & 0xf);
    l.i = (uintptr_t)4 << (ctr & 0xf);
    return l;
}
static inline const jit_cache_lines_t &jit_cache_lines(void) {
    static const jit_cache_lines_t l = jit_cache_read_lines();
    return l;
}
#endif

static inline void jit_cache_flush(void *start, size_t length) {
#if defined(__APPLE__) && defined(__aarch64__)
    /* On Apple, instruction-cache coherence is handled by sys_icache_invalidate()
     * inside jit_cache_end_write(). Avoid issuing the privileged DC CVAU / IC IVAU
     * maintenance here (and avoid double-flushing). */
    (void)start; (void)length;
    return;
#else
    uintptr_t addr = (uintptr_t)start;
    uintptr_t end = addr + length;
    const uintptr_t dline = jit_cache_lines().d;
    const uintptr_t iline = jit_cache_lines().i;

    /* Clean data cache */
    for (uintptr_t a = addr & ~(dline - 1); a < end; a += dline)
        __asm__ volatile("dc cvau, %0" :: "r"(a));

    __asm__ volatile("dsb ish");

    /* Invalidate instruction cache */
    for (uintptr_t a = addr & ~(iline - 1); a < end; a += iline)
        __asm__ volatile("ic ivau, %0" :: "r"(a));

    __asm__ volatile("dsb ish");
    __asm__ volatile("isb");
#endif
}

/* Invalidate a specific code-cache byte range AFTER jit_cache_end_write_only()
 * has closed the W^X write window (Apple Silicon requires W->X before icache
 * invalidation; Linux arm64 delegates to DC CVAU / IC IVAU in jit_cache_flush). */
static inline void jit_cache_icache_invalidate(void *addr, size_t len) {
    if (!len)
        return;
#if defined(__APPLE__) && defined(__aarch64__)
    sys_icache_invalidate(addr, len);
#else
    jit_cache_flush(addr, len);
#endif
}

static inline void *jit_cache_alloc(size_t size) {
    void *p = mmap(NULL, size,
                   PROT_READ | PROT_WRITE | PROT_EXEC,
                   JIT_CACHE_MAP_FLAGS, -1, 0);
    return (p == MAP_FAILED) ? NULL : p;
}

static inline void jit_cache_free(void *p, size_t size) {
    if (p) munmap(p, size);
}

#endif /* JIT_TARGET_CACHE_HPP */
