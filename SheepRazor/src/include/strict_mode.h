/*
 *  strict_mode.h - what the emulator does at a guest fault: stop where it
 *                  is, for diagnosis (strict mode), or log it and carry on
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

#ifndef STRICT_MODE_H
#define STRICT_MODE_H

#include <stdint.h>

/*
 *  Strict mode is for development: a guest illegal instruction, a guest
 *  access to memory that is not there and the other faults the emulator
 *  would step over or leave quietly at end the process where they happen,
 *  with the guest's registers on standard error and a core or the
 *  system's crash report. Without it (release builds) they are logged,
 *  once for each place, and the guest goes on, as the prefs items
 *  ignoreillegal and ignoresegv say.
 *
 *  Which it is, last one wins: the build (SHEEPRAZOR_STRICT=1, which the
 *  Xcode Debug configuration and configure --enable-strict define), the
 *  prefs item "strict true" or "strict false", the environment variable
 *  SS_STRICT=1 or 0.
 */

enum {
	FAULT_ILLEGAL = 0,		// an illegal instruction, a taken trap, an sc nothing answers
	FAULT_ACCESS = 1,		// a load or store where the guest has no memory
	FAULT_KINDS
};

// Works the mode out, once the prefs are read. The functions below do it
// themselves at their first call otherwise.
extern void StrictModeInit(void);

extern bool StrictMode(void);

// For the tests that fault on purpose (the instruction tests)
extern void StrictModeSet(bool on);

// True when a fault of this kind is stepped over: never in strict mode,
// else as ignoreillegal or ignoresegv says
extern bool FaultIgnored(int kind);

// For a fault that is stepped over: counts it, and says whether it gets a
// line in the log (the first at this pc, a few a second at most; every
// one with SS_FAULT_LOG=1). Safe in a signal handler.
extern bool FaultLogWanted(int kind, uint32_t pc);

// Writes a line to standard error with no buffer of the C library's in
// between. Safe in a signal handler.
extern void FaultWrite(const char *line);

// What was stepped over in this run, in one line; nothing if nothing was
extern void FaultSummary(void);

// After the report of a fault that is not stepped over. In strict mode:
// the host's call chain, then the process ends abnormally (a core, a
// crash report). Otherwise QuitEmulator(). Not for a memory fault's
// handler, which returns to the system instead (FaultStopsInHandler).
extern void FaultStop(const char *what);

// In a memory fault's handler, after the report: true when the handler
// should return and let the system end the process (strict mode, for the
// core); false when it should call QuitEmulator() first, as before
extern bool FaultStopsInHandler(void);

// A fault inside the emulator that it recovers from by itself (the JIT
// dropping a block table entry that points outside the code cache, a
// call with a selector nobody knows). In strict mode this is FaultStop();
// otherwise a line, the first 16 times.
extern void FaultRecovered(const char *what);

#endif
