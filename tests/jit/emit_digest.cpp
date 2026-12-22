/*
 *  emit_digest.cpp - What the AArch64 JIT emits for a fixed set of blocks
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 *
 *  Links the AArch64 JIT alone, with stand-ins for the emulator around
 *  it, and compiles a fixed, seeded set of PowerPC blocks: each primary
 *  opcode and each extended opcode with random operands, alone in its
 *  block, and then runs of them in longer blocks that chain. Nothing
 *  compiled is run. For each group of blocks it prints a digest of the
 *  code emitted, so that two builds of the JIT can be compared: a change
 *  that is meant to leave the emitted code alone must leave every line
 *  alone. See run.sh.
 *
 *  Emitted code holds host addresses (helpers, tables), which differ from
 *  run to run and from build to build. A MOVZ/MOVK run that loads one is
 *  replaced by the symbol's name before it is hashed.
 *
 *  Usage: emit_digest [--words CLASS]
 *    --words CLASS   print the emitted words of the blocks of one group
 *                    (a name from the first column) instead of digests
 */

#include "sysdeps.h"
#include "cpu/vm.hpp"
#include "thunks.h"
#include "cpu/jit/aarch64/ppc-jit.h"

#include <cxxabi.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#ifndef __aarch64__
#error "the AArch64 JIT is built on AArch64 hosts only"
#endif

/* ---- The emulator around the JIT ---- */

uint32 RAMBase = 0x00000000, RAMSize = 0x10000000, ROMBase = 0x40800000, PVR = 0x000c0000;
uint32 SheepMem::page_size = 0x4000;
uintptr SheepMem::zero_page = 0x60004000;
uintptr SheepMem::base = 0x60000000;
uintptr SheepMem::data = 0x60070000;
uintptr SheepMem::proc = 0x60008000;

/* None of these is called: nothing compiled is run */
static uint64_t icbi_pending[2];
extern "C" {
void sheepshaver_jit_execute_sheep(void *, uint32_t, uint32_t) { abort(); }
bool sheepshaver_jit_reserved_range(uint32_t *start, uint32_t *size) { *start = 0x60080000; *size = 0x02000000; return true; }
uint32_t sheepshaver_jit_safe_load(uint32_t, uint32_t, uint32_t) { abort(); }
void sheepshaver_jit_safe_store(uint32_t, uint32_t, uint32_t) { abort(); }
uint32_t sheepshaver_jit_safe_load_reversed(uint32_t, uint32_t, uint32_t) { abort(); }
void sheepshaver_jit_safe_store_reversed(uint32_t, uint32_t, uint32_t) { abort(); }
void sheepshaver_jit_fp_load(void *, uint32_t, uint32_t, uint32_t) { abort(); }
void sheepshaver_jit_fp_store(void *, uint32_t, uint32_t, uint32_t) { abort(); }
void sheepshaver_jit_fp_interp(void *, uint32_t) { abort(); }
ptrdiff_t sheepshaver_jit_fp_last_offset(void) { return 0x3008; }
void sheepshaver_jit_vec_load(void *, uint32_t, uint32_t) { abort(); }
void sheepshaver_jit_vec_store(void *, uint32_t, uint32_t) { abort(); }
void sheepshaver_jit_vec_elem_load(void *, uint32_t, uint32_t, uint32_t) { abort(); }
void sheepshaver_jit_vec_elem_store(void *, uint32_t, uint32_t, uint32_t) { abort(); }
void sheepshaver_jit_lmw(void *, uint32_t, uint32_t) { abort(); }
void sheepshaver_jit_stmw(void *, uint32_t, uint32_t) { abort(); }
void sheepshaver_jit_lswi(void *, uint32_t, uint32_t, uint32_t) { abort(); }
void sheepshaver_jit_stswi(void *, uint32_t, uint32_t, uint32_t) { abort(); }
uint32_t sheepshaver_jit_lwarx(void *, uint32_t) { abort(); }
uint32_t sheepshaver_jit_stwcx(void *, uint32_t, uint32_t) { abort(); }
uint64_t sheepshaver_jit_get_tb_ticks(void) { abort(); }
void sheepshaver_jit_dcbz(uint32_t) { abort(); }
void sheepshaver_jit_icbi(uint32_t) { abort(); }
const void *sheepshaver_jit_pending_icbi(void) { return icbi_pending; }
void sheepshaver_jit_isync(void) { abort(); }
}

/* ---- Hashing, with host addresses replaced by names ---- */

struct digest {
	uint64_t h;
	digest() : h(1469598103934665603ULL) {}
	void bytes(const void *p, size_t n) {
		const uint8_t *b = (const uint8_t *)p;
		for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ULL; }
	}
	void word(uint32_t w) { bytes(&w, 4); }
};

static const uint8_t *cache_lo, *cache_hi;	/* the code cache, as far as seen */
static bool print_words;

/* The name that stands for a host address, or "" for a plain number */
static std::string address_name(uint64_t v)
{
	char buf[256];
	if (v >= (uint64_t)(uintptr_t)cache_lo && v < (uint64_t)(uintptr_t)cache_hi)
		return "<code cache>";
	Dl_info info;
	if (v >= 0x100000000ULL && dladdr((void *)(uintptr_t)v, &info) && info.dli_fbase) {
		if (info.dli_sname) {
			/* The plain name: no mangling and no parameter list, so that a
			 * function made static or given another signature keeps it */
			int status = 1;
			char *plain = abi::__cxa_demangle(info.dli_sname, NULL, NULL, &status);
			std::string name = status == 0 ? plain : info.dli_sname;
			free(plain);
			name = name.substr(0, name.find('('));
			snprintf(buf, sizeof(buf), "<%s+%llu>", name.c_str(),
			         (unsigned long long)(v - (uint64_t)(uintptr_t)info.dli_saddr));
		} else
			snprintf(buf, sizeof(buf), "<image>");
		return buf;
	}
	return "";
}

/* Hash (or print) n words of code. A MOVZ Xd followed by MOVKs of the same
 * Xd is taken together; when the value is a host address, its name is
 * hashed in place of the words. */
static void hash_code(digest &d, const uint32_t *code, size_t n)
{
	for (size_t i = 0; i < n; ) {
		const uint32_t w = code[i];
		size_t run = 1;
		std::string name;
		if ((w & 0xFF800000) == 0xD2800000) {
			const uint32_t rd = w & 31;
			uint64_t v = (uint64_t)((w >> 5) & 0xFFFF) << (16 * ((w >> 21) & 3));
			while (i + run < n && (code[i + run] & 0xFF80001F) == (0xF2800000 | rd)) {
				const uint32_t k = code[i + run];
				const int sh = 16 * ((k >> 21) & 3);
				v = (v & ~((uint64_t)0xFFFF << sh)) | ((uint64_t)((k >> 5) & 0xFFFF) << sh);
				run++;
			}
			name = address_name(v);
			if (!name.empty())
				name += " -> x" + std::to_string(rd);
		}
		/* A MOVK Xd with no MOVZ before it: the rest of an address whose
		 * first word a chained exit replaced with its branch */
		if (name.empty() && (w & 0xFF800000) == 0xF2800000 && (w >> 21) & 3)
			name = "<part of an address> -> x" + std::to_string(w & 31);
		if (name.empty()) {
			for (size_t k = 0; k < run; k++) {
				d.word(code[i + k]);
				if (print_words) printf("    %08x\n", code[i + k]);
			}
			i += run;
		} else {
			d.bytes(name.data(), name.size());
			if (print_words) printf("    %s\n", name.c_str());
			i += run;
		}
	}
}

/* ---- The blocks ---- */

static uint64_t rng_state;
static uint32_t rnd(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 7;
	rng_state ^= rng_state << 17;
	return (uint32_t)(rng_state >> 16);
}

enum { GUEST_BASE = 0x00100000, GUEST_SIZE = 0x00100000, CACHE_KB = 64 * 1024 };
static uint8_t guest[GUEST_SIZE];

static void put(uint32_t pc, uint32_t op)
{
	uint8_t *p = guest + (pc - GUEST_BASE);
	p[0] = op >> 24; p[1] = op >> 16; p[2] = op >> 8; p[3] = op;
}

/* Compile the block at pc and add what came out to d */
static void compile(digest &d, uint32_t pc)
{
	ppc_jit_block blk;
	memset(&blk, 0, sizeof(blk));
	const bool ok = ppc_jit_aarch64_compile(pc, guest, GUEST_BASE, GUEST_SIZE, &blk);
	d.word(ok);
	if (print_words) printf("  block %08x: %s\n", pc, ok ? "compiled" : "left to the interpreter");
	if (!ok)
		return;
	if (!cache_lo) {	/* the first block compiled starts the cache */
		cache_lo = (const uint8_t *)blk.code;
		cache_hi = cache_lo + CACHE_KB * 1024;
	}
	d.word((uint32_t)blk.n_insns);
	d.word(blk.complete);
	d.word(blk.ppc_end_pc - blk.ppc_start_pc);
	d.word((uint32_t)(blk.chain_code - blk.code));
	if (print_words)
		printf("  %d instructions, %s, ends %+d, chain entry at word %d\n", blk.n_insns,
		       blk.complete ? "complete" : "partial", (int)(blk.ppc_end_pc - blk.ppc_start_pc),
		       (int)(blk.chain_code - blk.code));
	hash_code(d, blk.code, blk.code_size / 4);
}

static const char *only_class;

/* A group of blocks under one name: begin, compile some, end */
static digest group_digest;
static bool group_on;
static void group_begin(const char *name)
{
	group_digest = digest();
	group_on = !only_class || !strcmp(only_class, name);
	print_words = only_class && group_on;
	if (print_words) printf("%s\n", name);
}
static void group_end(const char *name)
{
	if (!only_class)
		printf("%-12s %016llx\n", name, (unsigned long long)group_digest.h);
}

/* One instruction alone in its block, at a PC that varies, followed by the
 * zero word that ends a block. The tables are flushed first, so that no
 * block chains to another. */
static void single(uint32_t op)
{
	const uint32_t pc = GUEST_BASE + 0x1000 + (rnd() & 0xFFC);
	put(pc, op);
	put(pc + 4, 0);
	if (group_on) {
		ppc_jit_aarch64_flush();
		compile(group_digest, pc);
	}
}

/* Random operand bits around a primary opcode and, with mask, the bits of
 * an extended opcode */
static uint32_t random_op(uint32_t opc, uint32_t fixed, uint32_t mask)
{
	uint32_t op = (rnd() & 0x03FFFFFF & ~mask) | fixed | (opc << 26);
	/* Now and then rA = 0, a zero displacement or equal registers, which
	 * have paths of their own */
	const uint32_t r = rnd();
	if ((r & 7) == 0) op &= ~(0x1Fu << 16) | mask;
	if ((r & 0x38) == 0) op &= ~0xFFFFu | mask;
	if ((r & 0x1C0) == 0) op = (op & (~(0x1Fu << 11) | mask)) | (((op >> 16) & 0x1F) << 11 & ~mask);
	if ((r & 0xE00) == 0) op = (op & (~(0x1Fu << 21) | mask)) | (((op >> 16) & 0x1F) << 21 & ~mask);
	return op;
}

static void singles(void)
{
	char name[32];
	/* Primary opcodes, each with random operands */
	for (uint32_t opc = 0; opc < 64; opc++) {
		if (opc == 4 || opc == 19 || opc == 31 || opc == 59 || opc == 63)
			continue;
		snprintf(name, sizeof(name), "op%u", opc);
		group_begin(name);
		for (int i = 0; i < 96; i++)
			single(random_op(opc, 0, 0));
		group_end(name);
	}
	/* Extended opcodes: bits 1 to 10 */
	static const uint32_t ext[] = { 19, 31, 59, 63 };
	for (unsigned e = 0; e < sizeof(ext) / sizeof(ext[0]); e++)
		for (uint32_t xo = 0; xo < 1024; xo++) {
			snprintf(name, sizeof(name), "op%u.%u", ext[e], xo);
			group_begin(name);
			for (int i = 0; i < 12; i++)
				single(random_op(ext[e], xo << 1, 0x7FE));
			group_end(name);
		}
	/* AltiVec: bits 0 to 10 */
	for (uint32_t xo = 0; xo < 2048; xo++) {
		snprintf(name, sizeof(name), "op4.%u", xo);
		group_begin(name);
		for (int i = 0; i < 6; i++)
			single(random_op(4, xo, 0x7FF));
		group_end(name);
	}
}

/* An instruction for the longer blocks: mostly the common ones */
static uint32_t common_op(int at, int len)
{
	static const uint8_t prim[] = {
		14, 14, 14, 15, 32, 32, 36, 36, 34, 38, 40, 44, 21, 21, 20, 23, 24, 25, 28, 11, 10,
		12, 13, 7, 8, 33, 37, 48, 50, 52, 54, 46, 47, 26, 27, 29, 42, 35, 41
	};
	static const uint16_t x31[] = {
		266, 40, 28, 444, 316, 104, 26, 922, 954, 235, 491, 459, 19, 144, 339, 467, 824, 24, 536,
		792, 0, 32, 23, 151, 8, 136, 10, 138, 202, 200, 476, 124, 60, 87, 215, 279, 407, 343, 55,
		183, 534, 662, 535, 599, 663, 727, 103, 231, 6, 38, 778, 552, 747, 512, 20, 150, 75, 11
	};
	static const uint16_t x63[] = { 21, 20, 25, 18, 29, 28, 31, 30, 23 };
	static const uint16_t x63l[] = { 72, 40, 264, 136, 0, 32, 12, 15, 711, 583, 14 };
	static const uint16_t x4[] = {
		0, 64, 128, 10, 74, 1034, 1098, 198, 454, 710, 6, 70, 134, 518, 1028, 1156, 1220, 1284,
		266, 330, 394, 458, 522, 908, 844, 780, 258, 2, 770, 514, 260, 4, 524, 588, 652, 966,
		512, 768, 12, 76, 778, 842, 846, 974, 906, 970, 8, 72, 14, 78, 526, 452, 1036, 1540, 1604,
		782, 1544, 1672, 1928, 198 | 0x400, 6 | 0x400, 46, 47, 44, 43, 42, 32, 34, 36, 39, 41
	};
	const uint32_t r = rnd() % 100;
	if (r < 50)
		return random_op(prim[rnd() % sizeof(prim)], 0, 0);
	if (r < 78)
		return random_op(31, (uint32_t)x31[rnd() % (sizeof(x31) / 2)] << 1, 0x7FE);
	if (r < 83)
		return random_op((rnd() & 1) ? 63 : 59, (uint32_t)x63[rnd() % (sizeof(x63) / 2)] << 1, 0x3E);
	if (r < 87)
		return random_op(63, (uint32_t)x63l[rnd() % (sizeof(x63l) / 2)] << 1, 0x7FE);
	if (r < 95) {
		const uint32_t x = x4[rnd() % (sizeof(x4) / 2)];
		return x < 48 && x >= 32 ? random_op(4, x, 0x3F) : random_op(4, x, 0x7FF);
	}
	if (r < 97)
		return random_op(19, (uint32_t)((rnd() & 1) ? 150 : 257) << 1, 0x7FE);
	/* A conditional branch to somewhere in or near the block */
	const int to = (int)(rnd() % (unsigned)(len + 4)) - 2 - at;
	return (16u << 26) | (rnd() & 0x03FF0000) | ((uint32_t)(to * 4) & 0xFFFC);
}

/* Longer blocks, laid one after the other so that they chain, ending in
 * the branches that end blocks. Nothing is flushed between them, and at
 * the end the whole of the code is hashed again, with the links made. */
static void runs(void)
{
	group_begin("runs");
	if (group_on)
		ppc_jit_aarch64_flush();
	uint32_t pc = GUEST_BASE + 0x10000;
	std::vector<uint32_t> starts;
	for (int b = 0; b < 4000; b++) {
		const int len = 1 + (int)(rnd() % 14);
		starts.push_back(pc);
		for (int i = 0; i < len; i++, pc += 4)
			put(pc, common_op(i, len));
		const uint32_t r = rnd() % 10;
		uint32_t last;
		if (r < 3)
			last = 0x4E800020;	/* blr */
		else if (r < 4)
			last = 0x4E800420 | (rnd() & 1);	/* bctr, bctrl */
		else if (r < 7) {
			/* b or bl to an earlier or a later block's start, or to itself */
			const uint32_t to = r == 4 && !starts.empty() ? starts[rnd() % starts.size()] : pc + 4 + (rnd() & 0x3C);
			last = (18u << 26) | ((to - pc) & 0x03FFFFFC) | (rnd() & 1);
		} else if (r < 9)
			last = (16u << 26) | (rnd() & 0x03FF0000) | ((uint32_t)(starts[rnd() % starts.size()] - pc) & 0xFFFC) | (rnd() & 1);
		else
			last = (19u << 26) | (rnd() & 0x03E00000 & ~(4u << 21)) | (16 << 1);	/* bclr */
		put(pc, last);
		pc += 4;
	}
	put(pc, 0);
	if (group_on) {
		const uint32_t *lo = NULL, *hi = NULL;
		for (size_t i = 0; i < starts.size(); i++) {
			ppc_jit_block blk;
			memset(&blk, 0, sizeof(blk));
			compile(group_digest, starts[i]);
			if (ppc_jit_aarch64_compile(starts[i], guest, GUEST_BASE, GUEST_SIZE, &blk)) {
				if (!lo || blk.code < lo) lo = blk.code;
				if (!hi || blk.code > hi) hi = blk.code;
			}
		}
		/* Every block again, linked now: up to the start of the last one */
		const bool pw = print_words;
		print_words = false;
		if (lo)
			hash_code(group_digest, lo, hi - lo);
		print_words = pw;
		/* Guest code changes under some of them, and they are compiled again */
		for (size_t i = 0; i < starts.size(); i += 7) {
			ppc_jit_aarch64_invalidate_range(starts[i], starts[i] + 8);
			compile(group_digest, starts[i]);
		}
		if (lo)
			hash_code(group_digest, lo, hi - lo);
	}
	group_end("runs");
}

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "--words"))
		only_class = argv[2];
	else if (argc != 1) {
		fprintf(stderr, "usage: emit_digest [--words CLASS]\n");
		return 2;
	}
	if (!ppc_jit_aarch64_init(CACHE_KB)) {
		fprintf(stderr, "emit_digest: no code cache\n");
		return 1;
	}
	rng_state = 0x9E3779B97F4A7C15ULL;
	singles();
	runs();
	ppc_jit_aarch64_exit();
	return 0;
}
