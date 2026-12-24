/*
 *  strict_mode.cpp - what the emulator does at a guest fault: stop where
 *                    it is, for diagnosis (strict mode), or log it and
 *                    carry on
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 */

#include "sysdeps.h"
#include "main.h"
#include "prefs.h"
#include "strict_mode.h"
#include "fault_sites.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif
#if defined(__APPLE__) || defined(__GLIBC__)
#include <execinfo.h>
#define HAVE_HOST_BACKTRACE 1
#else
#define HAVE_HOST_BACKTRACE 0
#endif
#if defined(_WIN64) && defined(__GNUC__)
// The compiler's own stack walk, and the address the executable is loaded
// at (the linker's symbol): no header of Windows' is needed for either
#include <unwind.h>
extern "C" char __ImageBase;
#endif

#ifndef SHEEPRAZOR_STRICT
#define SHEEPRAZOR_STRICT 0
#endif

static int strict_mode = -1;			// -1: not worked out yet
static int log_every = -1;				// SS_FAULT_LOG=1
static fault_sites sites[FAULT_KINDS];
static const char * const kind_name[FAULT_KINDS] = { "illegal instructions", "bad accesses" };
static const char * const kind_pref[FAULT_KINDS] = { "ignoreillegal", "ignoresegv" };

// "true", "on", "yes", "1" and "false", "off", "no", "0"; -1 for anything else
static int truth(const char *s)
{
	if (s == NULL)
		return -1;
	if (!strcmp(s, "true") || !strcmp(s, "on") || !strcmp(s, "yes") || !strcmp(s, "1"))
		return 1;
	if (!strcmp(s, "false") || !strcmp(s, "off") || !strcmp(s, "no") || !strcmp(s, "0"))
		return 0;
	return -1;
}

void StrictModeInit(void)
{
	int on = SHEEPRAZOR_STRICT ? 1 : 0;
	const char *from = on ? "the build" : NULL;
	const char *item = PrefsFindString("strict");
	if (item) {
		if (truth(item) >= 0) {
			on = truth(item);
			from = "the prefs";
		} else
			fprintf(stderr, "prefs: strict is true or false, not '%s'\n", item);
	}
	const char *env = getenv("SS_STRICT");
	if (env && *env) {
		if (truth(env) >= 0) {
			on = truth(env);
			from = "SS_STRICT";
		} else
			fprintf(stderr, "SS_STRICT is 1 or 0, not '%s'\n", env);
	}
	const char *every = getenv("SS_FAULT_LOG");
	log_every = (every && *every && strcmp(every, "0") != 0) ? 1 : 0;
#if HAVE_HOST_BACKTRACE
	if (on) {
		// The first call loads what backtrace() needs; not in a handler
		void *frames[2];
		backtrace(frames, 2);
	}
#endif
	if (on && strict_mode != 1)
		fprintf(stderr, "Strict mode (%s): a guest fault ends the emulator where it happens\n", from);
	strict_mode = on;
}

bool StrictMode(void)
{
	if (strict_mode < 0)
		StrictModeInit();
	return strict_mode > 0;
}

void StrictModeSet(bool on)
{
	if (strict_mode < 0)
		StrictModeInit();
	strict_mode = on ? 1 : 0;
}

bool FaultIgnored(int kind)
{
	if (StrictMode())
		return false;
	return PrefsFindBool(kind_pref[kind]);
}

bool FaultLogWanted(int kind, uint32_t pc)
{
	if (strict_mode < 0)
		StrictModeInit();
	const bool first = sites[kind].note(pc, GetTicks_usec());
	return first || log_every > 0;
}

void FaultWrite(const char *line)
{
	size_t left = strlen(line);
	while (left > 0) {
#ifdef _WIN32
		const int n = _write(2, line, (unsigned)left);
#else
		const ssize_t n = write(2, line, left);
#endif
		if (n <= 0)
			break;
		line += n;
		left -= n;
	}
}

void FaultSummary(void)
{
	char line[256];
	for (int kind = 0; kind < FAULT_KINDS; kind++) {
		if (sites[kind].overflowed()) {
			snprintf(line, sizeof(line), "Guest faults: more places with %s than the log lists (SS_FAULT_LOG=1 lists every one)\n", kind_name[kind]);
			FaultWrite(line);
		}
		if (sites[kind].faults() == 0)
			continue;
		snprintf(line, sizeof(line), "Guest faults stepped over: %llu %s, %llu places listed above\n",
			(unsigned long long)sites[kind].faults(), kind_name[kind], (unsigned long long)sites[kind].sites());
		FaultWrite(line);
	}
}

#if defined(_WIN64) && defined(__GNUC__)
// One frame: its address as an offset into the executable, which is loaded
// somewhere else each time (addr2line takes the offset plus the image base)
static _Unwind_Reason_Code chain_frame(struct _Unwind_Context *context, void *arg)
{
	int * const n = (int *)arg;
	const uintptr_t ip = (uintptr_t)_Unwind_GetIP(context);
	if (ip == 0 || ++*n > 48)
		return _URC_END_OF_STACK;
	const uintptr_t exe = (uintptr_t)&__ImageBase;
	char frame[40];
	if (ip >= exe && ip - exe < 0x10000000)
		snprintf(frame, sizeof(frame), " exe+0x%lx", (unsigned long)(ip - exe));
	else
		snprintf(frame, sizeof(frame), " %p", (void *)ip);
	FaultWrite(frame);
	return _URC_NO_REASON;
}
#endif

static void host_call_chain(void)
{
#if HAVE_HOST_BACKTRACE
	void *frames[48];
	const int n = backtrace(frames, 48);
	FaultWrite("Host call chain:\n");
	backtrace_symbols_fd(frames, n, 2);
#elif defined(_WIN64) && defined(__GNUC__)
	// As far as the frames have unwind tables: it ends at code the JIT
	// made. (32-bit Windows: the compiler's walk gives nothing there; the
	// unanswered-exception report names the place.)
	int n = 0;
	FaultWrite("Host call chain:");
	_Unwind_Backtrace(chain_frame, &n);
	FaultWrite("\n");
#endif
}

void FaultStop(const char *what)
{
	fflush(stdout);
	fflush(stderr);
	if (!StrictMode()) {
		QuitEmulator();
		return;
	}
	char line[256];
	snprintf(line, sizeof(line), "Strict mode: stopped at %s (prefs: strict false, or SS_STRICT=0, to carry on)\n", what);
	FaultWrite(line);
	host_call_chain();
#ifdef _WIN32
	// An exception that nothing answers, so that Windows keeps a dump
	// where it is set up to; abort() there only exits with status 3
	__builtin_trap();
#else
	abort();
#endif
}

bool FaultStopsInHandler(void)
{
	if (!StrictMode())
		return false;
	FaultWrite("Strict mode: stopped at a memory fault; the system ends the process (prefs: strict false, or SS_STRICT=0, to carry on)\n");
	return true;
}

void FaultRecovered(const char *what)
{
	if (StrictMode()) {
		char line[256];
		snprintf(line, sizeof(line), "Fault recovered from: %s\n", what);
		FaultWrite(line);
		FaultStop(what);
		return;
	}
	static int said = 0;
	if (said < 16) {
		said++;
		char line[256];
		snprintf(line, sizeof(line), "Fault recovered from: %s%s\n", what, said == 16 ? " (further ones are not logged)" : "");
		FaultWrite(line);
	}
}
