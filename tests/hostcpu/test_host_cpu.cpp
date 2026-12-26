// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// host_cpu_check.h: the message the emulator stops with on a processor without
// SSE3, for faked CPUID bits, and the answer for this host's processor.
#include <stdio.h>
#include <string.h>
#include "host_cpu_check.h"

static int failures = 0;

static void expect(const char *what, bool have_leaf1, uint32_t ecx, uint32_t edx, bool stops)
{
	const char *m = host_cpu_missing(have_leaf1, ecx, edx);
	bool ok = stops ? (m != NULL && strstr(m, "SSE3") != NULL) : (m == NULL);
	printf("%s %s: %s\n", ok ? "ok  " : "FAIL", what, m ? m : "(goes on)");
	if (!ok)
		failures++;
}

int main()
{
	const uint32_t SSE3 = 1u << 0, SSSE3 = 1u << 9, SSE2 = 1u << 26, SSE = 1u << 25;
	expect("SSE3 and SSE2", true, SSE3, SSE2, false);
	expect("SSE3, SSSE3 and everything in EDX", true, SSE3 | SSSE3, 0xffffffffu, false);
	expect("every bit but SSE3", true, ~SSE3, 0xffffffffu, true);
	expect("SSE and SSE2 only (a Pentium 4 before 2004)", true, 0, SSE | SSE2, true);
	expect("SSE3 without SSE2", true, SSE3, ~SSE2, true);
	expect("no CPUID leaf 1", false, 0xffffffffu, 0xffffffffu, true);

	const char *here = host_cpu_check();
#if defined(__i386__) || defined(__x86_64__)
	printf("this host (x86): %s\n", here ? here : "has SSE3");
#else
	printf("this host (not x86): %s\n", here ? here : "nothing to check");
#endif
	// Every host these tests run on can run the emulator
	if (here) {
		printf("FAIL this host would not start\n");
		failures++;
	}
	printf("%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
