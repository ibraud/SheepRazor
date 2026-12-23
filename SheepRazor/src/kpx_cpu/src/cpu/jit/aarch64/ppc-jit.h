/*
 *  ppc-jit.h — PPC → AArch64 direct codegen JIT interface
 *
 *  From rcarmo/macemu-jit at ba4a541f (Rui Carmo), GNU GPL, version 2 or
 *  later. Added for SheepRazor, Copyright (C) 2026 Isaac Braud:
 *  ppc_jit_aarch64_invalidate_range (as SheepStation names it) and the
 *  store check (ppc_jit_code_lines).
 */

#ifndef PPC_JIT_H
#define PPC_JIT_H

#include <stdint.h>
#include <stddef.h>

#ifdef __aarch64__

struct powerpc_registers;

struct ppc_jit_block {
	uint32_t *code;       /* normal ABI entry point (with prologue) */
	uint32_t *chain_code; /* chain entry point (after prologue) */
	size_t    code_size;
	uint32_t  ppc_start_pc;
	uint32_t  ppc_end_pc;
	int       n_insns;
	bool      complete;
};

bool ppc_jit_aarch64_init(size_t cache_size_kb);
void ppc_jit_aarch64_exit(void);
void ppc_jit_aarch64_flush(void);
void ppc_jit_aarch64_invalidate_pc(uint32_t pc);
void ppc_jit_aarch64_invalidate_range(uint32_t start, uint32_t end);

/* Called, when set, each time the JIT finds its own tables wrong and
 * recovers by itself (a block table entry whose code lies outside the code
 * cache: the cache is flushed and the block compiled again). The emulator
 * sets it to log the fault, or in strict mode to stop there. */
extern void (*ppc_jit_aarch64_recovered)(const char *what);

/* Bit n of ppc_jit_code_lines[page] is set while compiled code covers the
 * 128-byte line n of that 4 KB guest page. A store of size bytes (at most
 * 128) at ea that may have gone over compiled code is checked with
 * ppc_jit_aarch64_store_hits_code(); when it did, the caller invalidates
 * [ea, ea + size) through the CPU, as for icbi. */
extern uint32_t ppc_jit_code_lines[];
bool ppc_jit_aarch64_store_hits_code(uint32_t ea, uint32_t size);

/* Calls of ppc_jit_aarch64_compile() (the dispatcher's lookups after
 * compiled code returns), and those that found no code, so that the
 * interpreter ran the next block. Counted always; read by the bench. */
extern uint64_t ppc_jit_aarch64_lookups, ppc_jit_aarch64_misses;
#define PPC_JIT_AARCH64_LOOKUPS 1

static inline bool ppc_jit_aarch64_store_in_code_lines(uint32_t ea, uint32_t size) {
	const uint32_t last = ea + size - 1;
	return ((ppc_jit_code_lines[ea >> 12] >> ((ea >> 7) & 31)) & 1)
	    || ((ppc_jit_code_lines[last >> 12] >> ((last >> 7) & 31)) & 1);
}

#ifdef SS_JIT_BENCH_CENSUS
struct ppc_jit_bench_stats {
	uint64_t compile_requests;
	uint64_t cache_hits;
	uint64_t fresh_attempts;
	uint64_t fresh_success;
	uint64_t fresh_complete;
	uint64_t fresh_partial;
	uint64_t compile_failures;
	uint64_t full_flushes;
	uint64_t generation_start;
	uint64_t generation_current;
};
struct ppc_jit_bench_exec_stats {
	uint64_t native_dispatches;
	uint64_t native_retired;
	uint64_t interpreter_blocks;
	uint64_t interpreter_retired;
	uint64_t skip_disabled;
	uint64_t skip_region;
	uint64_t skip_compile_false;
	uint64_t skip_gate3;
};
void ppc_jit_aarch64_bench_stats_reset(void);
void ppc_jit_aarch64_bench_stats_snapshot(ppc_jit_bench_stats *out);
void ppc_jit_aarch64_bench_exec_reset(void);
void ppc_jit_aarch64_bench_exec_snapshot(ppc_jit_bench_exec_stats *out);
#endif

bool ppc_jit_aarch64_compile(
	uint32_t pc,
	const uint8_t *host_base,
	uint32_t guest_base,
	size_t region_size,
	ppc_jit_block *out
);

typedef void (*ppc_jit_entry_fn)(void *regs);

#endif /* __aarch64__ */
#endif /* PPC_JIT_H */
