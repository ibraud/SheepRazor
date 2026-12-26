/*
 *  skip_test.cpp - the fault handler steps over SSE moves, and says so
 *  when it cannot step over an instruction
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
 *  instruction (prefs item ignoresegv, writes to the ROM). The skipper
 *  knew only the integer moves: a guest AltiVec or FP store, which the
 *  dyngen JIT's ops and the interpreter make with movdqa, movups, movsd and
 *  their kin, was not skipped, and the emulator then died at the fault with
 *  nothing said. This runs each move against a page with no access, from
 *  code made at run time:
 *
 *    - a store is stepped over, and nothing but the instruction pointer
 *      changes (the SSE moves, and since 2026-12-25 the moves of a
 *      constant into memory, which the dyngen ops' dcbz makes);
 *    - a load is stepped over and leaves 0 in its XMM register;
 *    - an instruction the skipper does not know ends the process at the
 *      fault, as before, but with a line on standard error that names the
 *      instruction and the address.
 *
 *  Each case runs in a process of its own. It prints one line a case and
 *  exits 0 when all passed. run.sh builds and runs it on Linux x86-64;
 *  elsewhere it has nothing to test and says so.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__) && defined(__x86_64__)
#include <signal.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include "sigsegv.h"

static volatile int handled = 0;
static unsigned char *bad;	// A page with no access

static sigsegv_return_t handler(sigsegv_info_t *sip)
{
	const unsigned char *a = (const unsigned char *)sigsegv_get_fault_address(sip);
	if (a < bad || a >= bad + 4096)
		return SIGSEGV_RETURN_FAILURE;
	handled = handled + 1;
	return SIGSEGV_RETURN_SKIP_INSTRUCTION;
}

static void dumper(sigsegv_info_t *)
{
	fprintf(stderr, "skip_test: the state dumper ran\n");
}

enum { STORE, LOAD, REFUSED };
struct insn {
	const char *name;
	int kind;
	int xmm;			// The register, for a load
	int len;
	unsigned char bytes[12];
};

// The address is in rdi (and rbx, r10 for the forms that use them)
static const insn insns[] = {
	{ "movdqa %xmm4,(%rdi)",			STORE, 4, 4, { 0x66, 0x0f, 0x7f, 0x27 } },
	{ "movdqa %xmm4,0x10(%rbx)",		STORE, 4, 5, { 0x66, 0x0f, 0x7f, 0x63, 0x10 } },
	{ "movdqa %xmm4,0x100(%rbx)",		STORE, 4, 8, { 0x66, 0x0f, 0x7f, 0xa3, 0x00, 0x01, 0x00, 0x00 } },
	{ "movdqa %xmm12,(%rdi)",			STORE, 12, 5, { 0x66, 0x44, 0x0f, 0x7f, 0x27 } },
	{ "movdqu %xmm1,(%rdi)",			STORE, 1, 4, { 0xf3, 0x0f, 0x7f, 0x0f } },
	{ "movdqu %xmm9,8(%rdi,%r10,1)",	STORE, 9, 7, { 0xf3, 0x46, 0x0f, 0x7f, 0x4c, 0x17, 0x08 } },
	{ "movaps %xmm2,(%rdi)",			STORE, 2, 3, { 0x0f, 0x29, 0x17 } },
	{ "movapd %xmm2,(%rdi)",			STORE, 2, 4, { 0x66, 0x0f, 0x29, 0x17 } },
	{ "movups %xmm3,(%rdi)",			STORE, 3, 3, { 0x0f, 0x11, 0x1f } },
	{ "movupd %xmm3,(%rdi)",			STORE, 3, 4, { 0x66, 0x0f, 0x11, 0x1f } },
	{ "movsd %xmm0,(%rdi)",				STORE, 0, 4, { 0xf2, 0x0f, 0x11, 0x07 } },
	{ "movss %xmm0,(%rdi)",				STORE, 0, 4, { 0xf3, 0x0f, 0x11, 0x07 } },
	{ "movq %xmm5,(%rdi)",				STORE, 5, 4, { 0x66, 0x0f, 0xd6, 0x2f } },
	{ "movd %xmm5,(%rdi)",				STORE, 5, 4, { 0x66, 0x0f, 0x7e, 0x2f } },
	{ "movlps %xmm6,(%rdi)",			STORE, 6, 3, { 0x0f, 0x13, 0x37 } },
	{ "movhps %xmm6,(%rdi)",			STORE, 6, 3, { 0x0f, 0x17, 0x37 } },
	{ "movntdq %xmm7,(%rdi)",			STORE, 7, 4, { 0x66, 0x0f, 0xe7, 0x3f } },
	{ "movntps %xmm7,(%rdi)",			STORE, 7, 3, { 0x0f, 0x2b, 0x3f } },
	{ "movnti %eax,(%rdi)",				STORE, 0, 3, { 0x0f, 0xc3, 0x07 } },
	{ "mov %eax,(%rdi)",				STORE, 0, 2, { 0x89, 0x07 } },
	{ "movq $0,(%rdi)",					STORE, 0, 7, { 0x48, 0xc7, 0x07, 0x00, 0x00, 0x00, 0x00 } },
	{ "movq $0,0x18(%rbx)",				STORE, 0, 8, { 0x48, 0xc7, 0x43, 0x18, 0x00, 0x00, 0x00, 0x00 } },
	{ "movq $-1,0x100(%rbx)",			STORE, 0, 11, { 0x48, 0xc7, 0x83, 0x00, 0x01, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff } },
	{ "movl $0x11223344,(%rdi)",			STORE, 0, 6, { 0xc7, 0x07, 0x44, 0x33, 0x22, 0x11 } },
	{ "movl $0,8(%rdi,%r10,1)",			STORE, 0, 9, { 0x42, 0xc7, 0x44, 0x17, 0x08, 0x00, 0x00, 0x00, 0x00 } },
	{ "movw $0x1234,(%rdi)",				STORE, 0, 5, { 0x66, 0xc7, 0x07, 0x34, 0x12 } },
	{ "movb $0x12,(%rdi)",				STORE, 0, 3, { 0xc6, 0x07, 0x12 } },
	{ "movb $0x12,0x10(%rbx)",			STORE, 0, 4, { 0xc6, 0x43, 0x10, 0x12 } },
	{ "movdqa (%rdi),%xmm4",			LOAD, 4, 4, { 0x66, 0x0f, 0x6f, 0x27 } },
	{ "movdqa (%rdi),%xmm12",			LOAD, 12, 5, { 0x66, 0x44, 0x0f, 0x6f, 0x27 } },
	{ "movdqu 0x100(%rbx),%xmm1",		LOAD, 1, 8, { 0xf3, 0x0f, 0x6f, 0x8b, 0x00, 0x01, 0x00, 0x00 } },
	{ "movaps (%rdi),%xmm2",			LOAD, 2, 3, { 0x0f, 0x28, 0x17 } },
	{ "movups (%rdi),%xmm3",			LOAD, 3, 3, { 0x0f, 0x10, 0x1f } },
	{ "movsd (%rdi),%xmm0",				LOAD, 0, 4, { 0xf2, 0x0f, 0x10, 0x07 } },
	{ "movss (%rdi),%xmm0",				LOAD, 0, 4, { 0xf3, 0x0f, 0x10, 0x07 } },
	{ "movq (%rdi),%xmm5",				LOAD, 5, 4, { 0xf3, 0x0f, 0x7e, 0x2f } },
	{ "movd (%rdi),%xmm5",				LOAD, 5, 4, { 0x66, 0x0f, 0x6e, 0x2f } },
	{ "incl (%rdi)",					REFUSED, 0, 2, { 0xff, 0x07 } },
	{ "addsd (%rdi),%xmm0",				REFUSED, 0, 4, { 0xf2, 0x0f, 0x58, 0x07 } },
	{ "movlps (%rdi),%xmm6",			REFUSED, 6, 3, { 0x0f, 0x12, 0x37 } },
	{ "fldl (%rdi)",					REFUSED, 0, 2, { 0xdd, 0x07 } },
};

// Made code: void f(unsigned char *addr, unsigned char *out16)
//   every XMM register all ones; rbx = r10 = 0 or as the form needs; the
//   instruction; the register tested stored to out16
typedef void (*made_fn)(unsigned char *, unsigned char *);
static made_fn make(const insn &in)
{
	unsigned char *code = (unsigned char *)mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (code == MAP_FAILED)
		return NULL;
	unsigned char *p = code;
	*p++ = 0x53;									// push %rbx
	*p++ = 0x48; *p++ = 0x89; *p++ = 0xfb;			// mov %rdi,%rbx
	*p++ = 0x45; *p++ = 0x31; *p++ = 0xd2;			// xor %r10d,%r10d
	*p++ = 0xb8; *p++ = 0x78; *p++ = 0x56; *p++ = 0x34; *p++ = 0x12;	// mov $0x12345678,%eax
	for (int r = 0; r < 16; r++) {					// pcmpeqd %xmmR,%xmmR
		*p++ = 0x66;
		if (r >= 8) *p++ = 0x45;
		*p++ = 0x0f; *p++ = 0x76; *p++ = 0xc0 | ((r & 7) << 3) | (r & 7);
	}
	memcpy(p, in.bytes, in.len); p += in.len;
	*p++ = 0xf3;									// movdqu %xmmN,(%rsi)
	if (in.xmm >= 8) *p++ = 0x44;
	*p++ = 0x0f; *p++ = 0x7f; *p++ = 0x06 | ((in.xmm & 7) << 3);
	*p++ = 0x5b;									// pop %rbx
	*p++ = 0xc3;									// ret
	return (made_fn)code;
}

// Run one case here; the exit status says how it went
static int run_case(const insn &in)
{
	bad = (unsigned char *)mmap(NULL, 8192, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (bad == MAP_FAILED || !sigsegv_install_handler(handler))
		return 10;
	sigsegv_set_dump_state(dumper);
	made_fn f = make(in);
	if (f == NULL)
		return 10;
	unsigned char out[16];
	memset(out, 0x55, sizeof(out));
	f(bad, out);
	if (handled != 1)
		return 11;				// Not one fault
	if (in.kind == LOAD) {
		for (int i = 0; i < 16; i++)
			if (out[i] != 0)
				return 12;		// The load's register is not 0
	}
	else {
		for (int i = 0; i < 16; i++)
			if (out[i] != 0xff)
				return 13;		// A store changed a register
	}
	return 0;
}

int main(int argc, char **argv)
{
	if (argc == 2)
		return run_case(insns[atoi(argv[1])]);

	int fails = 0;
	const int n = (int)(sizeof(insns) / sizeof(insns[0]));
	for (int i = 0; i < n; i++) {
		int fds[2];
		if (pipe(fds) != 0)
			return 2;
		fflush(stdout);
		const pid_t pid = fork();
		if (pid == 0) {
			// No core file for the cases that are meant to die
			signal(SIGSEGV, SIG_DFL);
			dup2(fds[1], 2);
			close(fds[0]);
			char num[16];
			snprintf(num, sizeof(num), "%d", i);
			execl(argv[0], argv[0], num, (char *)NULL);
			_exit(20);
		}
		close(fds[1]);
		char err[2048];
		size_t got = 0;
		ssize_t k;
		while (got < sizeof(err) - 1 && (k = read(fds[0], err + got, sizeof(err) - 1 - got)) > 0)
			got += (size_t)k;
		err[got] = 0;
		close(fds[0]);
		int status = 0;
		waitpid(pid, &status, 0);

		bool ok;
		char how[160];
		if (insns[i].kind == REFUSED) {
			// It dies at the fault, having said why, and the dumper ran
			const bool died = WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV;
			const bool said = strstr(err, "cannot be stepped over") != NULL;
			const bool dumped = strstr(err, "the state dumper ran") != NULL;
			ok = died && said && dumped;
			snprintf(how, sizeof(how), "%s, %s, %s", died ? "ended by SIGSEGV" : "NOT ended by SIGSEGV",
					 said ? "reported" : "NOTHING REPORTED", dumped ? "state dumped" : "NO STATE DUMP");
		}
		else {
			ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
			if (ok)
				snprintf(how, sizeof(how), "stepped over%s", insns[i].kind == LOAD ? ", register 0" : "");
			else if (WIFSIGNALED(status))
				snprintf(how, sizeof(how), "ended by signal %d%s", WTERMSIG(status),
						 strstr(err, "cannot be stepped over") ? " (reported)" : ", nothing reported");
			else
				snprintf(how, sizeof(how), "exit status %d (11: not one fault, 12: the register is not 0, 13: a register changed)", WEXITSTATUS(status));
		}
		printf("skip_test: %-30s %s: %s\n", insns[i].name, ok ? "ok" : "FAILED", how);
		if (!ok)
			fails++;
	}
	printf("skip_test: %d cases, %d failed\n", n, fails);
	return fails ? 1 : 0;
}

#else

int main(void)
{
	printf("skip_test: nothing to test on this host (Linux x86-64 only; skip_test_a64.cpp is for AArch64)\n");
	return 0;
}

#endif
