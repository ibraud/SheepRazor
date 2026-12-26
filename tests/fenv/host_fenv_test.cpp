/*
 *  host_fenv_test.cpp - ieeefp.hpp's host_fe* against the C library's fenv
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  On 64-bit Windows (MinGW) host_fetestexcept, host_feclearexcept,
 *  host_feraiseexcept, host_fegetround and host_fesetround read and write
 *  MXCSR themselves. They must give what the library's functions give, and
 *  leave MXCSR and the x87 words as those leave them: for every set of
 *  flags raised in MXCSR and in the x87 status word, every set of flags
 *  asked for, and every pair of rounding modes. Exit status 0 when none
 *  differs. With an argument it also prints the time a call takes.
 *
 *  Build (in an MSYS2 MINGW64 shell, or with the cross compiler), from the
 *  top of the tree:
 *
 *    x86_64-w64-mingw32-g++ -O2 -static -ISheepRazor/src/kpx_cpu/src \
 *        -o host_fenv_test.exe tests/fenv/host_fenv_test.cpp
 *
 *  On AArch64 (macOS and Linux) host_fetestexcept and host_feclearexcept
 *  read and write FPSR themselves. The test compares them with the
 *  library's for every set of FPSR's flag bits raised, with FPSR's other
 *  bits clear and set, and every set of flags asked for: their results and
 *  the FPSR they leave. Build it there with
 *
 *    c++ -O2 -ISheepRazor/src/kpx_cpu/src -o host_fenv_test \
 *        tests/fenv/host_fenv_test.cpp
 *
 *  Elsewhere the names are the library's functions and the test says so.
 */

#include <stdio.h>
#include <stdint.h>
#include <fenv.h>
#include <time.h>
typedef uint32_t uint32; typedef uint64_t uint64; typedef int32_t int32; typedef int64_t int64;

#include "mathlib/ieeefp.hpp"
#if defined(HOST_FENV_FPSR)
static void set_fpsr(uint64 v) { __asm__ __volatile__("msr fpsr, %0" : : "r" (v) : "memory"); }
static uint64 get_fpsr() { uint64 v; __asm__ __volatile__("mrs %0, fpsr" : "=r" (v) : : "memory"); return v; }
int main(int argc, char **)
{
	long n = 0, bad = 0;
	// FPSR's cumulative flags: IOC, DZC, OFC, UFC, IXC and IDC (bits 0 to
	// 4 and 7); macOS's FE_ALL_EXCEPT takes IDC in too, glibc's does not
	const unsigned flags[6] = { 0x01, 0x02, 0x04, 0x08, 0x10, 0x80 };
	// Then the other bits: QC (27), and N, Z, C and V (28 to 31)
	const uint64 others[3] = { 0, 1u << 27, 0xf8000000u };
	for (unsigned r = 0; r < 64; r++) for (int o = 0; o < 3; o++) for (unsigned m = 0; m < 64; m++) {
		uint64 raised = others[o]; int e = 0;
		for (int i = 0; i < 6; i++) { if (r & (1 << i)) raised |= flags[i]; if (m & (1 << i)) e |= flags[i]; }
		set_fpsr(raised); int a = fetestexcept(e); uint64 fa = get_fpsr();
		set_fpsr(raised); int b = host_fetestexcept(e); uint64 fb = get_fpsr();
		n++; if (a != b || fa != fb) { bad++; if (bad < 10) printf("test fpsr %llx e %x: lib %x %llx here %x %llx\n", (unsigned long long)raised, e, a, (unsigned long long)fa, b, (unsigned long long)fb); }
		set_fpsr(raised); int ra = feclearexcept(e); fa = get_fpsr();
		set_fpsr(raised); int rb = host_feclearexcept(e); fb = get_fpsr();
		n++; if (ra != rb || fa != fb) { bad++; if (bad < 10) printf("clear fpsr %llx e %x: lib %d %llx here %d %llx\n", (unsigned long long)raised, e, ra, (unsigned long long)fa, rb, (unsigned long long)fb); }
	}
	set_fpsr(0);
	printf("%ld cases, %ld differ\n", n, bad);
	if (argc > 1) {
		// Nanoseconds a call pair: with a division in between, which raises
		// the inexact flag, and with nothing raised
		const int N = 5000000; volatile double x = 1.0, y = 3.0, z; volatile int s = 0;
		clock_t t = clock(); for (int i = 0; i < N; i++) { z = x / y; s += fetestexcept(FE_ALL_EXCEPT); feclearexcept(FE_ALL_EXCEPT); } double a = clock() - t;
		t = clock(); for (int i = 0; i < N; i++) { z = x / y; s += host_fetestexcept(FE_ALL_EXCEPT); host_feclearexcept(FE_ALL_EXCEPT); } double b = clock() - t;
		t = clock(); for (int i = 0; i < N; i++) { s += fetestexcept(FE_ALL_EXCEPT); feclearexcept(FE_ALL_EXCEPT); } double c = clock() - t;
		t = clock(); for (int i = 0; i < N; i++) { s += host_fetestexcept(FE_ALL_EXCEPT); host_feclearexcept(FE_ALL_EXCEPT); } double d = clock() - t;
		(void)z; (void)s;
		const double k = 1e9 / CLOCKS_PER_SEC / N;
		printf("test and clear after a division: library %.1f ns, here %.1f ns; with nothing raised: library %.1f ns, here %.1f ns\n", a * k, b * k, c * k, d * k);
	}
	return bad != 0;
}
#elif !defined(HOST_FENV_MXCSR)
int main() { printf("host_fe* are the library's own functions on this host: nothing to compare\n"); return 0; }
#else
static void set_state(unsigned mx_flags, unsigned sw_flags)
{
	feclearexcept(FE_ALL_EXCEPT);
	unsigned mxcsr; __asm__ __volatile__("stmxcsr %0" : "=m" (mxcsr));
	mxcsr = (mxcsr & ~0x3f) | mx_flags; __asm__ __volatile__("ldmxcsr %0" : : "m" (mxcsr));
	uint32 env[7]; __asm__ __volatile__("fnstenv %0" : "=m" (*&env));
	env[1] = (env[1] & ~0x3f) | sw_flags; __asm__ __volatile__("fldenv %0" : : "m" (*&env));
}
static void get_state(unsigned &mx, unsigned &sw, unsigned &cw)
{
	unsigned mxcsr; unsigned short s, c;
	__asm__ __volatile__("stmxcsr %0" : "=m" (mxcsr)); __asm__ __volatile__("fnstsw %0" : "=m" (s)); __asm__ __volatile__("fnstcw %0" : "=m" (c));
	mx = mxcsr; sw = s & 0x3f; cw = c;
}
int main(int argc, char **)
{
	long n = 0, bad = 0;
	const int all[5] = { FE_INEXACT, FE_UNDERFLOW, FE_OVERFLOW, FE_DIVBYZERO, FE_INVALID };
	for (unsigned mxf = 0; mxf < 64; mxf++) for (unsigned swf = 0; swf < 64; swf++) {
		if ((mxf | swf) & 2) continue;	// the denormal flag: not an FE_ value
		for (int m = 0; m < 32; m++) {
			int e = 0; for (int i = 0; i < 5; i++) if (m & (1 << i)) e |= all[i];
			set_state(mxf, swf); int a = fetestexcept(e);
			set_state(mxf, swf); int b = host_fetestexcept(e);
			n++; if (a != b) { bad++; if (bad < 10) printf("test mx %x sw %x e %x: lib %x here %x\n", mxf, swf, e, a, b); }
			unsigned m1, s1, c1, m2, s2, c2;
			set_state(mxf, swf); int ra = feclearexcept(e); get_state(m1, s1, c1);
			set_state(mxf, swf); int rb = host_feclearexcept(e); get_state(m2, s2, c2);
			n++; if (ra != rb || m1 != m2 || s1 != s2 || c1 != c2) { bad++; if (bad < 10) printf("clear mx %x sw %x e %x: lib %d %x %x %x here %d %x %x %x\n", mxf, swf, e, ra, m1, s1, c1, rb, m2, s2, c2); }
		}
	}
	const int modes[4] = { FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO };
	for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) for (unsigned f = 0; f < 64; f += 21) {
		unsigned m1, s1, c1, m2, s2, c2;
		set_state(f & 0x3d, 0); fesetround(modes[i]); int ra = fesetround(modes[j]); int ga = fegetround(); int gh = host_fegetround(); get_state(m1, s1, c1);
		set_state(f & 0x3d, 0); fesetround(modes[i]); int rb = host_fesetround(modes[j]); int gb = host_fegetround(); int gl = fegetround(); get_state(m2, s2, c2);
		n++; if (ra != rb || ga != gb || ga != gh || gl != gb || m1 != m2 || s1 != s2 || c1 != c2 || ga != modes[j]) { bad++; printf("round %d->%d: lib %d %x %x %x %x here %d %x %x %x %x\n", i, j, ra, ga, m1, s1, c1, rb, gb, m2, s2, c2); }
	}
	for (int m = 0; m < 32; m++) for (unsigned mxf = 0; mxf < 64; mxf += 9) {
		if (mxf & 2) continue;
		int e = 0; for (int i = 0; i < 5; i++) if (m & (1 << i)) e |= all[i];
		set_state(mxf, 0); feraiseexcept(e); int a = fetestexcept(FE_ALL_EXCEPT), a2 = host_fetestexcept(FE_ALL_EXCEPT);
		set_state(mxf, 0); host_feraiseexcept(e); int b = fetestexcept(FE_ALL_EXCEPT), b2 = host_fetestexcept(FE_ALL_EXCEPT);
		n++; if (a != b || a != a2 || b != b2) { bad++; if (bad < 10) printf("raise mx %x e %x: lib %x %x here %x %x\n", mxf, e, a, a2, b, b2); }
	}
	int r1 = fesetround(0x1234), r2 = host_fesetround(0x1234);
	if ((r1 != 0) != (r2 != 0)) { bad++; printf("bad mode: lib %d here %d\n", r1, r2); }
	fesetround(FE_TONEAREST);
	// speed
	printf("%ld cases, %ld differ\n", n, bad);
	if (argc > 1) {
		// Nanoseconds a call pair, with a division in between to raise the inexact flag
		const int N = 5000000; volatile double x = 1.0, y = 3.0, z; volatile int s = 0;
		clock_t t = clock(); for (int i = 0; i < N; i++) { z = x / y; s += fetestexcept(FE_ALL_EXCEPT); feclearexcept(FE_ALL_EXCEPT); } double a = clock() - t;
		t = clock(); for (int i = 0; i < N; i++) { z = x / y; s += host_fetestexcept(FE_ALL_EXCEPT); host_feclearexcept(FE_ALL_EXCEPT); } double b = clock() - t;
		t = clock(); for (int i = 0; i < N; i++) { int r = fegetround(); fesetround(FE_TOWARDZERO); fesetround(r); } double c = clock() - t;
		t = clock(); for (int i = 0; i < N; i++) { int r = host_fegetround(); host_fesetround(FE_TOWARDZERO); host_fesetround(r); } double d = clock() - t;
		(void)z; (void)s;
		const double k = 1e9 / CLOCKS_PER_SEC / N;
		printf("test and clear: library %.0f ns, here %.0f ns; get, set and set the rounding mode: library %.0f ns, here %.0f ns\n", a * k, b * k, c * k, d * k);
	}
	return bad != 0;
}
#endif
