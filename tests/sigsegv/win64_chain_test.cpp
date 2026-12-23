/*
 *  win64_chain_test.cpp - memory faults under code with no unwind tables
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  On 64-bit Windows the dyngen JIT's code has no unwind tables. A memory
 *  fault in that code, or in a function it called (an interpreter routine
 *  called from a compiled block), must still reach the handler that
 *  sigsegv.cpp installs, and the faulting instruction must be skipped, as
 *  it is when the same function runs with no made code beneath it. The
 *  test makes code at run time that pushes registers, as the JIT's does,
 *  and calls a compiled function through it, one and four levels deep,
 *  for a load and for a store. Each case runs in a process of its own (a
 *  case that fails ends its process); the parent prints one line a case
 *  and exits 0 when all passed.
 *
 *  Build (in an MSYS2 MINGW64 shell, or with the cross compiler), from the
 *  top of the tree:
 *
 *    x86_64-w64-mingw32-g++ -O2 -static -DHAVE_WIN32_EXCEPTIONS=1 \
 *        -DHAVE_WIN32_VM=1 -DHAVE_SIGSEGV_SKIP_INSTRUCTION=1 \
 *        -ISheepRazor/src/CrossPlatform -o win64_chain_test.exe \
 *        tests/sigsegv/win64_chain_test.cpp SheepRazor/src/CrossPlatform/sigsegv.cpp
 *
 *  Run it on Windows. Elsewhere it has nothing to test and says so.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN64)
#include <windows.h>
#include "sigsegv.h"

static volatile int handled = 0;
static volatile char *bad;	// A reserved page with no access

static sigsegv_return_t handler(sigsegv_info_t *sip)
{
	if ((volatile char *)sigsegv_get_fault_address(sip) != bad)
		return SIGSEGV_RETURN_FAILURE;
	handled = handled + 1;
	return SIGSEGV_RETURN_SKIP_INSTRUCTION;
}

// The functions that fault, compiled as the emulator's own code is
typedef int (*fault_fn)(volatile int *);
static volatile int seven = 7;
__attribute__((noinline)) static int do_load(volatile int *p) { return *p + 1; }
__attribute__((noinline)) static int do_store(volatile int *p) { const int v = seven; *p = v; return v - 4; }
__attribute__((noinline)) static int deep(volatile int *p, fault_fn f, int n)
{
	volatile int pad[8];	// A frame of its own
	pad[0] = n;
	return n > 0 ? deep(p, f, n - 1) + pad[0] - n : f(p);
}
static fault_fn deep_fn;
__attribute__((noinline)) static int do_deep(volatile int *p) { return deep(p, deep_fn, 3); }

// An address inside a function whose frame is larger than what lies above
// it on the stack. Made code leaves such values on the stack: Windows,
// which takes made code for a leaf function, reads the nearest one as its
// return address, unwinds a frame that is not there and leaves the stack.
__attribute__((noinline)) static void *caller_address(volatile char *p) { p[0] = 1; return __builtin_return_address(0); }
__attribute__((noinline)) static void *address_in_large_frame(void)
{
	volatile char large[1 << 20];
	void *a = caller_address(large);
	large[sizeof(large) - 1] = 2;
	return large[0] + large[sizeof(large) - 1] == 3 ? a : NULL;
}

// Made code: int stub(volatile int *p, fault_fn f, void *v): pushes three
// registers, then v four times where the callee's home space is, calls
// f(p), and returns its result
static const unsigned char stub_code[] = {
	0x53,				// push rbx
	0x56,				// push rsi
	0x57,				// push rdi
	0x41, 0x50,			// push r8
	0x41, 0x50,			// push r8
	0x41, 0x50,			// push r8
	0x41, 0x50,			// push r8
	0xff, 0xd2,			// call rdx
	0x48, 0x83, 0xc4, 0x20,		// add rsp, 32
	0x5f,				// pop rdi
	0x5e,				// pop rsi
	0x5b,				// pop rbx
	0xc3				// ret
};
// Made code that faults itself: int leaf(volatile int *p, void *v), with
// v on the stack
static const unsigned char leaf_code[] = {
	0x52,				// push rdx
	0x8b, 0x01,			// mov eax, [rcx]
	0x5a,				// pop rdx
	0xc3				// ret
};
typedef int (*stub_fn)(volatile int *, fault_fn, void *);
typedef int (*leaf_fn)(volatile int *, void *);

static void *make_code(const unsigned char *code, size_t size)
{
	void *m = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
	if (m == NULL)
		exit(3);
	memcpy(m, code, size);
	FlushInstructionCache(GetCurrentProcess(), m, size);
	return m;
}

static const char *const case_names[] = {
	"load, no made code beneath",
	"store, no made code beneath",
	"load in made code",
	"load in a function called from made code",
	"store in a function called from made code",
	"load four calls above made code",
	"store four calls above made code",
};
enum { CASES = sizeof(case_names) / sizeof(case_names[0]) };

// One case, in this process: exit status 0 when the fault was handled
// once and the function carried on
static int run_case(int n)
{
	bad = (volatile char *)VirtualAlloc(NULL, 4096, MEM_RESERVE, PAGE_NOACCESS);
	if (bad == NULL || !sigsegv_install_handler(handler))
		return 3;
	stub_fn stub = (stub_fn)make_code(stub_code, sizeof(stub_code));
	leaf_fn leaf = (leaf_fn)make_code(leaf_code, sizeof(leaf_code));
	void *v = address_in_large_frame();
	volatile int *p = (volatile int *)bad;
	int r = -1, want = -1;
	switch (n) {
	case 0: r = do_load(p); want = 1; break;		// A skipped load leaves 0
	case 1: r = do_store(p); want = 3; break;
	case 2: r = leaf(p, v); want = 0; break;
	case 3: r = stub(p, do_load, v); want = 1; break;
	case 4: r = stub(p, do_store, v); want = 3; break;
	case 5: deep_fn = do_load; r = stub(p, do_deep, v); want = 1; break;
	case 6: deep_fn = do_store; r = stub(p, do_deep, v); want = 3; break;
	}
	return handled == 1 && r == want ? 0 : 1;
}

int main(int argc, char **argv)
{
	if (argc == 3 && strcmp(argv[1], "--case") == 0)
		return run_case(atoi(argv[2]));

	int failed = 0;
	for (int n = 0; n < CASES; n++) {
		char cmd[MAX_PATH + 64];
		char self[MAX_PATH];
		GetModuleFileNameA(NULL, self, sizeof(self));
		snprintf(cmd, sizeof(cmd), "\"%s\" --case %d", self, n);
		STARTUPINFOA si;
		PROCESS_INFORMATION pi;
		memset(&si, 0, sizeof(si));
		si.cb = sizeof(si);
		// No fault box on the screen for a case that dies
		SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
		DWORD status = 0xffffffff;
		if (CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
			if (WaitForSingleObject(pi.hProcess, 20000) != WAIT_OBJECT_0)
				TerminateProcess(pi.hProcess, 0xfffffffe);
			GetExitCodeProcess(pi.hProcess, &status);
			CloseHandle(pi.hProcess);
			CloseHandle(pi.hThread);
		}
		if (status == 0)
			printf("ok    %s\n", case_names[n]);
		else {
			printf("FAIL  %s (status 0x%08lx)\n", case_names[n], (unsigned long)status);
			failed++;
		}
	}
	printf("%d of %d cases failed\n", failed, (int)CASES);
	return failed != 0;
}

#else

int main(void)
{
	printf("win64_chain_test: nothing to test here (64-bit Windows only)\n");
	return 0;
}

#endif
