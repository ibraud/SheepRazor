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
 *      registers it loads into, and the other registers as they were;
 *    - a store is stepped over, and no register changes;
 *    - a load or store that writes its base register back (pre- and
 *      post-indexed) still does: a loop that counts on the base register
 *      never ended otherwise.
 *
 *  It prints one line a case and exits 0 when all passed. run.sh builds
 *  and runs it on Linux AArch64; elsewhere it has nothing to test and says
 *  so. (On macOS the same decoder runs behind Mach exceptions, which this
 *  file does not set up; tests/fault covers it there with the emulator.)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#if defined(__linux__) && defined(__aarch64__)
#include <signal.h>
#include <unistd.h>
#include <sys/mman.h>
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

// The address is in x0, and x2 is 0. gprs: bit 0 for x3, bit 1 for x4;
// vregs: bits 0 to 3 for v0 to v3; those the instruction loads into.
// With based set, x4 is the address too, and the instruction must leave
// it "add" higher.
struct insn {
	const char *name;
	uint32_t word;
	int gprs, vregs;
	bool based;
	int add;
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
};

// Made code: void f(unsigned char *addr, unsigned char *out80)
//   x2 = 0; x3, x4 and v0 to v3 all ones (x4 the address, for a based
//   case); the instruction; x3, x4 and v0 to v3 stored to out80
typedef void (*made_fn)(unsigned char *, unsigned char *);
static made_fn make(uint32_t *code, const insn &in)
{
	uint32_t *p = code;
	*p++ = 0xd2800002;						// mov x2,#0
	*p++ = 0x92800003;						// mov x3,#-1
	*p++ = 0x92800004;						// mov x4,#-1
	for (uint32_t r = 0; r < 4; r++)
		*p++ = 0x4f07e7e0 | r;				// movi vR.16b,#0xff
	if (in.based)
		*p++ = 0xaa0003e4;					// mov x4,x0
	*p++ = in.word;
	*p++ = 0xa9001023;						// stp x3,x4,[x1]
	for (uint32_t r = 0; r < 4; r++)
		*p++ = 0x3d800020 | ((r + 1) << 10) | r;	// str qR,[x1,#16 * (R + 1)]
	*p++ = 0xd65f03c0;						// ret
	__builtin___clear_cache((char *)code, (char *)p);
	return (made_fn)code;
}

int main(void)
{
	bad = (unsigned char *)mmap(NULL, 8192, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	uint32_t *code = (uint32_t *)mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (bad == MAP_FAILED || code == MAP_FAILED || !sigsegv_install_handler(handler)) {
		printf("skip_test_a64: no memory, or no handler\n");
		return 2;
	}
	int fails = 0;
	const int n = (int)(sizeof(insns) / sizeof(insns[0]));
	for (int i = 0; i < n; i++) {
		const insn &in = insns[i];
		made_fn f = make(code, in);
		unsigned char out[80];
		memset(out, 0x55, sizeof(out));
		handled = 0;
		unsigned char * const addr = bad + 4096;
		f(addr, out);
		bool ok = handled == 1;
		char got[64] = "";
		for (int r = 0; r < 6; r++) {
			// x3, x4 in 8 bytes each, then v0 to v3 in 16 each
			const unsigned char *at = r < 2 ? out + 8 * r : out + 16 * (r - 1);
			const int size = r < 2 ? 8 : 16;
			const bool loaded = r < 2 ? (in.gprs >> r) & 1 : (in.vregs >> (r - 2)) & 1;
			bool zero = true, ones = true;
			for (int k = 0; k < size; k++) {
				zero = zero && at[k] == 0;
				ones = ones && at[k] == 0xff;
			}
			if (r == 1 && in.based) {		// x4, the base register
				const uint64_t want = (uint64_t)(uintptr_t)addr + (uint64_t)(int64_t)in.add;
				if (memcmp(at, &want, 8) != 0) {
					ok = false;
					snprintf(got + strlen(got), sizeof(got) - strlen(got), " x4 not the address + %d", in.add);
				}
			}
			else if (loaded ? !zero : !ones) {
				ok = false;
				snprintf(got + strlen(got), sizeof(got) - strlen(got), " %s%d %s", r < 2 ? "x" : "v", r < 2 ? r + 3 : r - 2,
						 loaded ? "not 0" : "changed");
			}
		}
		printf("skip_test_a64: %-28s %s: %d fault%s%s\n", in.name, ok ? "ok" : "FAILED", handled, handled == 1 ? "" : "s", got);
		if (!ok)
			fails++;
	}
	printf("skip_test_a64: %d cases, %d failed\n", n, fails);
	return fails ? 1 : 0;
}

#else

int main(void)
{
	printf("skip_test_a64: nothing to test on this host (Linux AArch64 only)\n");
	return 0;
}

#endif
