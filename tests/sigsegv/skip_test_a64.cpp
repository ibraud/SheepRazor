/*
 *  skip_test_a64.cpp - on AArch64 the fault handler steps over loads and
 *  stores, and a load it steps over leaves 0 in its registers
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  A guest access outside its memory faults in the host instruction that
 *  makes it, and the emulator's handler asks sigsegv.cpp to step over that
 *  instruction (prefs item ignoresegv, writes to the ROM). On AArch64 the
 *  skipper only moved the pc on: the register of a load kept what it held,
 *  so the guest read whatever that was, and the interpreter and the JIT
 *  read different things. On the other hosts such a load gives 0. This
 *  runs each kind of load and store against a page with no access, from
 *  code made at run time:
 *
 *    - a load is stepped over and leaves 0 in the general or vector
 *      registers it loads into, and the other registers as they were; a
 *      load into one lane of vector registers (LD1 to LD4 with an index)
 *      leaves 0 in that lane alone, and one that fills them (LD1R to
 *      LD4R) in the whole registers;
 *    - exclusive, acquire and atomic loads the same; a compare and swap
 *      leaves 0 in the register it compares with (what it would have
 *      read), and a store exclusive 0 in its status register (the store
 *      is taken as done, so a loop that retries it ends);
 *    - a store, a store-release, a cache operation (DC ZVA) is stepped
 *      over, and no register changes;
 *    - a load or store that writes its base register back (pre- and
 *      post-indexed) still does: a loop that counts on the base register
 *      never ended otherwise;
 *    - an instruction the skipper does not know (LDRAA with write-back)
 *      is stepped over with its registers as they were, and the handler
 *      says so on standard error in one line, once for each instruction
 *      however often it faults; no other case gives that line.
 *
 *  Instructions the CPU lacks (the LSE atomics, LDAPR, LDAPUR, LDRAA,
 *  DC ZVA where it is not allowed) are left out, with a line that says
 *  so.
 *
 *  It prints one line a case and exits 0 when all passed. run.sh builds
 *  and runs it on Linux AArch64, where the skipper works on the signal
 *  frame, and on macOS on AArch64, where it works behind Mach exceptions
 *  on the thread's state; elsewhere it has nothing to test and says so.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#if (defined(__linux__) || defined(__APPLE__)) && defined(__aarch64__)
#include <signal.h>
#include <unistd.h>
#include <sys/mman.h>
#if defined(__linux__)
#include <sys/auxv.h>
#else
#include <pthread.h>
#include <sys/sysctl.h>
#include <libkern/OSCacheControl.h>
#endif
#include "sigsegv.h"

static volatile int handled = 0;
static unsigned char *bad;	// A page with no access

static sigsegv_return_t handler(sigsegv_info_t *sip)
{
	const unsigned char *a = (const unsigned char *)sigsegv_get_fault_address(sip);
	if (a < bad || a >= bad + 8192)
		return SIGSEGV_RETURN_FAILURE;
	handled = handled + 1;
	return SIGSEGV_RETURN_SKIP_INSTRUCTION;
}

// What a case needs of the CPU
enum { NEED_NONE, NEED_LSE, NEED_LRCPC, NEED_LRCPC2, NEED_PAUTH, NEED_DCZVA };

// The address is in x0, x2 is 0 and x3 all ones. gprs: bit 0 for x3,
// bit 1 for x4; vregs: bits 0 to 3 for v0 to v3; those the instruction
// loads into. lanes: the vector registers it loads one lane of, the
// bytes lane_at to lane_at + lane_bytes - 1 (the register as stored to
// memory). With based set, x4 is the address too, and the instruction
// must leave it "add" higher. pre, when not 0, comes just before the
// instruction. An undecoded one is one the skipper does not know: it
// must leave every register as it was (x4 is not looked at), and the
// handler must say so once.
struct insn {
	const char *name;
	uint32_t word;
	int gprs, vregs;
	bool based;
	int add;
	int lanes, lane_at, lane_bytes;
	int need;
	uint32_t pre;
	bool undecoded;
};

static const insn insns[] = {
	{ "ldr w3,[x0]",				0xb9400003, 1, 0 },
	{ "ldr x3,[x0]",				0xf9400003, 1, 0 },
	{ "ldrb w3,[x0]",				0x39400003, 1, 0 },
	{ "ldrh w3,[x0]",				0x79400003, 1, 0 },
	{ "ldrsh w3,[x0]",				0x79c00003, 1, 0 },
	{ "ldrsw x3,[x0]",				0xb9800003, 1, 0 },
	{ "ldur w3,[x0,#1]",			0xb8401003, 1, 0 },
	{ "ldr w4,[x0,x2]",				0xb8626804, 2, 0 },
	{ "ldr x4,[x0,#8]",				0xf9400404, 2, 0 },
	{ "ldp x3,x4,[x0]",				0xa9401003, 3, 0 },
	{ "ldp w3,w4,[x0]",				0x29401003, 3, 0 },
	{ "ldr q0,[x0]",				0x3dc00000, 0, 1 },
	{ "ldr d1,[x0]",				0xfd400001, 0, 2 },
	{ "ldr s2,[x0]",				0xbd400002, 0, 4 },
	{ "ldur q3,[x0]",				0x3cc00003, 0, 8 },
	{ "ldr q1,[x0,x2]",				0x3ce26801, 0, 2 },
	{ "ldp q0,q1,[x0]",				0xad400400, 0, 3 },
	{ "ldp d2,d3,[x0]",				0x6d400c02, 0, 12 },
	{ "ld1 {v2.16b},[x0]",			0x4c407002, 0, 4 },
	{ "ld1 {v0.16b,v1.16b},[x0]",	0x4c40a000, 0, 3 },
	{ "ld1 {v0.4s-v3.4s},[x0]",		0x4c402800, 0, 15 },
	{ "str w3,[x0]",				0xb9000003, 0, 0 },
	{ "str x3,[x0]",				0xf9000003, 0, 0 },
	{ "strb w3,[x0]",				0x39000003, 0, 0 },
	{ "strh w3,[x0]",				0x79000003, 0, 0 },
	{ "stur w3,[x0,#1]",			0xb8001003, 0, 0 },
	{ "str w4,[x0,x2]",				0xb8226804, 0, 0 },
	{ "stp x3,x4,[x0]",				0xa9001003, 0, 0 },
	{ "str q0,[x0]",				0x3d800000, 0, 0 },
	{ "str d1,[x0]",				0xfd000001, 0, 0 },
	{ "stp q0,q1,[x0]",				0xad000400, 0, 0 },
	{ "st1 {v2.16b},[x0]",			0x4c007002, 0, 0 },
	{ "ldr w3,[x4],#4",				0xb8404483, 1, 0, true, 4 },
	{ "ldr w3,[x4,#8]!",			0xb8408c83, 1, 0, true, 8 },
	{ "ldrb w3,[x4],#1",			0x38401483, 1, 0, true, 1 },
	{ "ldr x3,[x4,#-8]!",			0xf85f8c83, 1, 0, true, -8 },
	{ "ldp x3,x2,[x4],#16",			0xa8c10883, 1, 0, true, 16 },
	{ "ldp w3,w2,[x4,#-8]!",		0x29ff0883, 1, 0, true, -8 },
	{ "ldr q0,[x4],#16",			0x3cc10480, 0, 1, true, 16 },
	{ "ldp q0,q1,[x4],#32",			0xacc10480, 0, 3, true, 32 },
	{ "ld1 {v0.16b},[x4],#16",		0x4cdf7080, 0, 1, true, 16 },
	{ "ld1 {v0.8b,v1.8b},[x4],#16",	0x0cdfa080, 0, 3, true, 16 },
	{ "ld1 {v2.16b},[x4],x2",		0x4cc27082, 0, 4, true, 0 },
	{ "str w3,[x4],#4",				0xb8004483, 0, 0, true, 4 },
	{ "str w3,[x4,#-4]!",			0xb81fcc83, 0, 0, true, -4 },
	{ "strb w3,[x4],#1",			0x38001483, 0, 0, true, 1 },
	{ "stp x3,x2,[x4,#-16]!",		0xa9bf0883, 0, 0, true, -16 },
	{ "stp x3,x2,[x4],#16",			0xa8810883, 0, 0, true, 16 },
	{ "str q0,[x4],#16",			0x3c810480, 0, 0, true, 16 },
	{ "st1 {v0.16b,v1.16b},[x4],#32",	0x4c9fa080, 0, 0, true, 32 },
	// One lane, and all lanes (replicate)
	{ "ld1 {v1.s}[1],[x0]",			0x0d409001, 0, 0, false, 0, 2, 4, 4 },
	{ "ld1 {v2.b}[15],[x0]",		0x4d401c02, 0, 0, false, 0, 4, 15, 1 },
	{ "ld1 {v0.h}[3],[x0]",			0x0d405800, 0, 0, false, 0, 1, 6, 2 },
	{ "ld1 {v3.d}[1],[x0]",			0x4d408403, 0, 0, false, 0, 8, 8, 8 },
	{ "ld2 {v0.s,v1.s}[2],[x0]",	0x4d608000, 0, 0, false, 0, 3, 8, 4 },
	{ "ld3 {v1.h-v3.h}[7],[x0]",	0x4d407801, 0, 0, false, 0, 14, 14, 2 },
	{ "ld4 {v0.b-v3.b}[0],[x0]",	0x0d602000, 0, 0, false, 0, 15, 0, 1 },
	{ "ld4 {v31.s-v2.s}[3],[x0]",	0x4d60b01f, 0, 0, false, 0, 7, 12, 4 },
	{ "ld1 {v1.s}[1],[x4],#4",		0x0ddf9081, 0, 0, true, 4, 2, 4, 4 },
	{ "ld2 {v0.d,v1.d}[0],[x4],#16",	0x0dff8480, 0, 0, true, 16, 3, 0, 8 },
	{ "ld1 {v2.h}[1],[x4],x3",		0x0dc34882, 0, 0, true, -1, 4, 2, 2 },
	{ "ld1r {v1.4s},[x0]",			0x4d40c801, 0, 2 },
	{ "ld1r {v0.8b},[x0]",			0x0d40c000, 0, 1 },
	{ "ld2r {v2.8h,v3.8h},[x0]",	0x4d60c402, 0, 12 },
	{ "ld4r {v0.16b-v3.16b},[x4],#4",	0x4dffe080, 0, 15, true, 4 },
	{ "ld1r {v1.2d},[x4],#8",		0x4ddfcc81, 0, 2, true, 8 },
	{ "ld3r {v1.2s-v3.2s},[x4],x3",	0x0dc3e881, 0, 14, true, -1 },
	{ "st1 {v1.s}[1],[x0]",			0x0d009001, 0, 0 },
	{ "st2 {v0.b,v1.b}[3],[x4],#2",	0x0dbf0c80, 0, 0, true, 2 },
	{ "st4 {v0.d-v3.d}[1],[x4],#32",	0x4dbfa480, 0, 0, true, 32 },
	// Exclusive, acquire and release
	{ "ldxr w3,[x0]",				0x885f7c03, 1, 0 },
	{ "ldxr x3,[x0]",				0xc85f7c03, 1, 0 },
	{ "ldaxr x4,[x0]",				0xc85ffc04, 2, 0 },
	{ "ldxrb w3,[x0]",				0x085f7c03, 1, 0 },
	{ "ldaxrh w3,[x0]",				0x485ffc03, 1, 0 },
	{ "ldxp x3,x4,[x0]",			0xc87f1003, 3, 0 },
	{ "ldaxp w3,w4,[x0]",			0x887f9003, 3, 0 },
	{ "ldar x3,[x0]",				0xc8dffc03, 1, 0 },
	{ "ldarb w3,[x0]",				0x08dffc03, 1, 0 },
	{ "ldarh w4,[x0]",				0x48dffc04, 2, 0 },
	{ "stxr w3,x4,[x0]",			0xc8037c04, 1, 0 },	// the status, 0
	{ "stlxrb w3,w4,[x0]",			0x0803fc04, 1, 0 },
	{ "stxp w3,x4,x2,[x0]",			0xc8230804, 1, 0 },
	{ "stlxp w3,w2,w4,[x0]",		0x88239002, 1, 0 },
	{ "stlr x3,[x0]",				0xc89ffc03, 0, 0 },
	{ "stlrb w3,[x0]",				0x089ffc03, 0, 0 },
	// Atomics (ARMv8.1 LSE)
	{ "ldadd x2,x3,[x0]",			0xf8220003, 1, 0, false, 0, 0, 0, 0, NEED_LSE },
	{ "ldaddal w2,w3,[x0]",			0xb8e20003, 1, 0, false, 0, 0, 0, 0, NEED_LSE },
	{ "swp x2,x3,[x0]",				0xf8228003, 1, 0, false, 0, 0, 0, 0, NEED_LSE },
	{ "swpal x2,x4,[x0]",			0xf8e28004, 2, 0, false, 0, 0, 0, 0, NEED_LSE },
	{ "ldsetb w2,w3,[x0]",			0x38223003, 1, 0, false, 0, 0, 0, 0, NEED_LSE },
	{ "ldumaxh w2,w4,[x0]",			0x78226004, 2, 0, false, 0, 0, 0, 0, NEED_LSE },
	{ "ldclra x2,x3,[x0]",			0xf8a21003, 1, 0, false, 0, 0, 0, 0, NEED_LSE },
	{ "stadd x2,[x0]",				0xf822001f, 0, 0, false, 0, 0, 0, 0, NEED_LSE },
	{ "cas x3,x4,[x0]",				0xc8a37c04, 1, 0, false, 0, 0, 0, 0, NEED_LSE },	// x3, what it compares with
	{ "casal w3,w4,[x0]",			0x88e3fc04, 1, 0, false, 0, 0, 0, 0, NEED_LSE },
	{ "casb w3,w4,[x0]",			0x08a37c04, 1, 0, false, 0, 0, 0, 0, NEED_LSE },
	{ "casp x2,x3,x4,x5,[x0]",		0x48227c04, 1, 0, false, 0, 0, 0, 0, NEED_LSE },	// x2 and x3
	// Load-acquire RCpc (ARMv8.3), and with an offset (ARMv8.4)
	{ "ldapr x3,[x0]",				0xf8bfc003, 1, 0, false, 0, 0, 0, 0, NEED_LRCPC },
	{ "ldaprb w4,[x0]",				0x38bfc004, 2, 0, false, 0, 0, 0, 0, NEED_LRCPC },
	{ "ldapur w3,[x0,#1]",			0x99401003, 1, 0, false, 0, 0, 0, 0, NEED_LRCPC2 },
	{ "ldapursh x4,[x0,#2]",		0x59802004, 2, 0, false, 0, 0, 0, 0, NEED_LRCPC2 },
	{ "stlur w3,[x0]",				0x99000003, 0, 0, false, 0, 0, 0, 0, NEED_LRCPC2 },
	// A cache operation that writes memory
	{ "dc zva,x0",					0xd50b7420, 0, 0, false, 0, 0, 0, 0, NEED_DCZVA },
	// One the skipper does not know: the authenticated base would be
	// written back. pacdza x4 signs the address first, so that it
	// authenticates (with the key off, both leave it as it is)
	{ "ldraa x3,[x4,#0]!",			0xf8200c83, 0, 0, true, 0, 0, 0, 0, NEED_PAUTH, 0xdac12be4, true },
};

// Whether the CPU has what a case needs
static bool has(int need)
{
	if (need == NEED_NONE)
		return true;
	if (need == NEED_DCZVA) {
		uint64_t dczid;
		__asm__ volatile("mrs %0, dczid_el0" : "=r"(dczid));
		return !(dczid & 16);					// DZP: DC ZVA prohibited
	}
#if defined(__linux__)
	const unsigned long hw = getauxval(AT_HWCAP);
	switch (need) {
	case NEED_LSE: return hw & (1ul << 8);		// HWCAP_ATOMICS
	case NEED_LRCPC: return hw & (1ul << 15);	// HWCAP_LRCPC
	case NEED_LRCPC2: return hw & (1ul << 26);	// HWCAP_ILRCPC
	case NEED_PAUTH: return hw & (1ul << 30);	// HWCAP_PACA
	}
#else
	static const char * const names[] = { "", "hw.optional.arm.FEAT_LSE", "hw.optional.arm.FEAT_LRCPC", "hw.optional.arm.FEAT_LRCPC2", "hw.optional.arm.FEAT_PAuth" };
	int v = 0;
	size_t size = sizeof(v);
	return sysctlbyname(names[need], &v, &size, NULL, 0) == 0 && v != 0;
#endif
	return false;
}

// Made code: void f(unsigned char *addr, unsigned char *out80)
//   x2 = 0; x3, x4 and v0 to v3 all ones (x4 the address, for a based
//   case); the instruction; x3, x4 and v0 to v3 stored to out80
typedef void (*made_fn)(unsigned char *, unsigned char *);
static made_fn make(uint32_t *code, const insn &in)
{
#if defined(__APPLE__)
	pthread_jit_write_protect_np(0);
#endif
	uint32_t *p = code;
	*p++ = 0xd2800002;						// mov x2,#0
	*p++ = 0x92800003;						// mov x3,#-1
	*p++ = 0x92800004;						// mov x4,#-1
	for (uint32_t r = 0; r < 4; r++)
		*p++ = 0x4f07e7e0 | r;				// movi vR.16b,#0xff
	if (in.based)
		*p++ = 0xaa0003e4;					// mov x4,x0
	if (in.pre)
		*p++ = in.pre;
	*p++ = in.word;
	*p++ = 0xa9001023;						// stp x3,x4,[x1]
	for (uint32_t r = 0; r < 4; r++)
		*p++ = 0x3d800020 | ((r + 1) << 10) | r;	// str qR,[x1,#16 * (R + 1)]
	*p++ = 0xd65f03c0;						// ret
#if defined(__APPLE__)
	pthread_jit_write_protect_np(1);
	sys_icache_invalidate(code, (char *)p - (char *)code);
#else
	__builtin___clear_cache((char *)code, (char *)p);
#endif
	return (made_fn)code;
}

int main(void)
{
	bad = (unsigned char *)mmap(NULL, 8192, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#if defined(__APPLE__)
	const int jit = MAP_JIT;
#else
	const int jit = 0;
#endif
	uint32_t *code = (uint32_t *)mmap(NULL, 16384, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | jit, -1, 0);
	if (bad == MAP_FAILED || code == MAP_FAILED || !sigsegv_install_handler(handler)) {
		printf("skip_test_a64: no memory, or no handler\n");
		return 2;
	}
	// Standard error goes to a file, to count the handler's lines about
	// instructions stepped over without decoding
	FILE * const err = tmpfile();
	const int saved_err = dup(2);
	if (!err || saved_err < 0 || dup2(fileno(err), 2) < 0) {
		printf("skip_test_a64: no file for standard error\n");
		return 2;
	}
	int fails = 0, left_out = 0;
	const int n = (int)(sizeof(insns) / sizeof(insns[0]));
	for (int i = 0; i < n; i++) {
		const insn &in = insns[i];
		if (!has(in.need)) {
			printf("skip_test_a64: %-28s left out: this CPU lacks it\n", in.name);
			left_out++;
			continue;
		}
		made_fn f = make(code, in);
		unsigned char out[80];
		memset(out, 0x55, sizeof(out));
		handled = 0;
		unsigned char * const addr = bad + 4096;
		fflush(stderr);
		const off_t err_at = lseek(fileno(err), 0, SEEK_END);
		f(addr, out);
		// An undecoded one twice, at the same place: one line all the same
		if (in.undecoded)
			f(addr, out);
		bool ok = handled == (in.undecoded ? 2 : 1);
		char got[160] = "";
		fflush(stderr);
		const off_t err_end = lseek(fileno(err), 0, SEEK_END);
		char said[1024] = "";
		const ssize_t said_n = pread(fileno(err), said, err_end - err_at < (off_t)sizeof(said) - 1 ? (size_t)(err_end - err_at) : sizeof(said) - 1, err_at);
		said[said_n > 0 ? said_n : 0] = 0;
		int lines = 0;
		for (const char *at = said; (at = strstr(at, "stepped over without decoding")) != NULL; at++)
			lines++;
		char bytes[32];
		snprintf(bytes, sizeof(bytes), "(bytes %02x %02x %02x %02x)", in.word & 0xff, (in.word >> 8) & 0xff, (in.word >> 16) & 0xff, in.word >> 24);
		if (lines != (in.undecoded ? 1 : 0) || (in.undecoded && !strstr(said, bytes))) {
			ok = false;
			snprintf(got + strlen(got), sizeof(got) - strlen(got), " %d lines about stepping over without decoding%s", lines,
					 in.undecoded && lines == 1 ? ", without the bytes" : "");
		}
		for (int r = 0; r < 6; r++) {
			// x3, x4 in 8 bytes each, then v0 to v3 in 16 each
			const unsigned char *at = r < 2 ? out + 8 * r : out + 16 * (r - 1);
			const int size = r < 2 ? 8 : 16;
			const bool loaded = r < 2 ? (in.gprs >> r) & 1 : (in.vregs >> (r - 2)) & 1;
			const bool lane = r >= 2 && ((in.lanes >> (r - 2)) & 1);
			// zero: the bytes loaded are 0; ones: the others are as they were
			bool zero = true, ones = true;
			for (int k = 0; k < size; k++) {
				const bool in_lane = lane ? k >= in.lane_at && k < in.lane_at + in.lane_bytes : loaded;
				if (in_lane)
					zero = zero && at[k] == 0;
				else
					ones = ones && at[k] == 0xff;
			}
			if (r == 1 && in.undecoded)		// x4, signed or not: not looked at
				;
			else if (r == 1 && in.based) {		// x4, the base register
				const uint64_t want = (uint64_t)(uintptr_t)addr + (uint64_t)(int64_t)in.add;
				if (memcmp(at, &want, 8) != 0) {
					ok = false;
					snprintf(got + strlen(got), sizeof(got) - strlen(got), " x4 not the address + %d", in.add);
				}
			}
			else if (!zero || !ones) {
				ok = false;
				snprintf(got + strlen(got), sizeof(got) - strlen(got), " %s%d %s", r < 2 ? "x" : "v", r < 2 ? r + 3 : r - 2,
						 !zero ? "not 0" : "changed");
			}
		}
		printf("skip_test_a64: %-28s %s: %d fault%s%s\n", in.name, ok ? "ok" : "FAILED", handled, handled == 1 ? "" : "s", got);
		if (!ok)
			fails++;
	}
	fflush(stderr);
	dup2(saved_err, 2);
	printf("skip_test_a64: %d cases, %d failed, %d left out\n", n, fails, left_out);
	return fails ? 1 : 0;
}

#else

int main(void)
{
	printf("skip_test_a64: nothing to test on this host (Linux and macOS on AArch64 only)\n");
	return 0;
}

#endif
