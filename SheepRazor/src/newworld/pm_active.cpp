/*
 *  pm_active.cpp - processActiveTime counted on the host's clock, in
 *                  GetProcessInformation's answer (the NewWorld
 *                  pseudo-kernel, Mac OS 9.1 to 9.2.2)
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

/*
 *  pk_active.h says why and keeps the count. Here: the count's clock, and
 *  a routine of ours ahead of _OSDispatch (A88F), the Process Manager's
 *  trap.
 *
 *  - Any call but GetProcessInformation (selector 0x3A) goes on to the
 *    routine that was there, with the caller's frame as it is.
 *  - GetProcessInformation is passed on with a copy of the caller's frame
 *    whose return address is ours. When the routine returns, the result
 *    goes into the caller's frame; if it is noErr and the record holds
 *    processActiveTime, the value there is raised to pk_active.h's answer
 *    for the process the record names (so kCurrentProcess needs nothing of
 *    ours); and the caller gets back control with the stack pointer where
 *    the routine leaves it, at the result. The handlers change only a7,
 *    memory and a register left holding our return address (it gets the
 *    caller's): the other registers are the routine's.
 *
 *  It goes in once a boot, at the first switch of blue's process after the
 *  Process Manager has put in its _OSDispatch, and never again over
 *  another routine: a program that patches the trap later goes ahead of
 *  ours, and one that puts back what it found before us takes ours out.
 *  SS_PM_ACTIVE_HOST=0 leaves it out, and nothing is counted.
 */

#include "sysdeps.h"

#include <stdio.h>
#include <stdlib.h>

#include "cpu_emulation.h"
#include "main.h"
#include "emul_op.h"
#include "thunks.h"
#include "pk_active.h"
#include "pk_internal.h"

static PkActiveTime pm_active;

// Low memory
const uint32 LM_TICKS = 0x016a;
const uint32 LM_TOOL_TABLE = 0x0e00;

// The Process Manager's GetProcessInformation, and its ProcessInfoRec
const uint16 SEL_GET_PROCESS_INFORMATION = 0x3a;
const uint32 PI_LENGTH = 0;						// processInfoLength
const uint32 PI_NUMBER = 8;						// processNumber: high long, then low long
const uint32 PI_LAUNCH_DATE = 48;				// processLaunchDate
const uint32 PI_ACTIVE_TIME = 52;				// processActiveTime
const uint32 PI_WITH_ACTIVE_TIME = 56;			// the length of a record that holds it

// The caller's frame at _OSDispatch: its return address, the selector, the
// record's address, the serial number's address, then the result
const uint32 F_SELECTOR = 4, F_INFO = 6, F_PSN = 10, F_RESULT = 14;

// Our routine: each EMUL_OP leaves a7 at the address the rts goes to
const uint32 STUB_RETURN = 4;					// where the original returns to
const uint32 STUB_OLD = 8;						// the routine that was there
const uint32 STUB_SIZE = 12;

static uint32 stub = 0;							// kept for good: SheepMem gives nothing back
static bool installed = false;					// this boot
static unsigned long calls, raised;

static bool enabled(void)
{
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("SS_PM_ACTIVE_HOST");
		on = !(e && *e == '0');
	}
	return on != 0;
}

static uint32 trap_entry(uint16 trap)
{
	return LM_TOOL_TABLE + 4 * (trap & 0x3ff);
}

// Has the Process Manager put in _OSDispatch? Until it does, A88F's entry
// is _Unimplemented's (A89F)
static bool os_dispatch_ready(void)
{
	return ReadMacInt32(trap_entry(0xA88F)) != ReadMacInt32(trap_entry(0xA89F));
}

static void install(void)
{
	installed = true;
	if (stub == 0)
		stub = SheepMem::ReserveProc(STUB_SIZE);
	WriteMacInt16(stub + 0, M68K_EMUL_OP_PM_INFO_CALL);
	WriteMacInt16(stub + 2, 0x4e75);			// rts
	WriteMacInt16(stub + 4, M68K_EMUL_OP_PM_INFO_RETURN);
	WriteMacInt16(stub + 6, 0x4e75);			// rts
	WriteMacInt32(stub + STUB_OLD, ReadMacInt32(trap_entry(0xA88F)));
	WriteMacInt32(trap_entry(0xA88F), stub);
	calls = raised = 0;
	fprintf(stderr, "NewWorld: processActiveTime is counted on the host's clock (SS_PM_ACTIVE_HOST=0 turns that off)\n");
	pk_log("pm-active: in ahead of _OSDispatch %08x, at %08x\n", ReadMacInt32(stub + STUB_OLD), stub);
}

// Blue now runs process pid (MPSetBlueProcessID succeeded)
void pk_pm_active_switch(uint32 pid)
{
	if (!enabled())
		return;
	pm_active.note_switch(pid, GetTicks_usec(), ReadMacInt32(LM_TICKS));
	if (!installed && os_dispatch_ready())
		install();
}

// The guest restarts: its processes and trap table are new
void pk_pm_active_reset(void)
{
	if (installed)
		pk_log("pm-active: guest restart after %lu GetProcessInformation calls, %lu raised; A88F %s ours\n",
			calls, raised, ReadMacInt32(trap_entry(0xA88F)) == stub ? "still" : "no longer");
	pm_active.reset();
	installed = false;
}

// PK_STATS: GetProcessInformation calls answered, and values raised, since
// the guest started; false while the routine is not in
bool pk_pm_active_counts(unsigned long &n_calls, unsigned long &n_raised)
{
	n_calls = calls;
	n_raised = raised;
	return installed;
}

// OP_PM_INFO_CALL, at the routine's start: a7 is at the caller's frame
void PkPmInfoCall(M68kRegisters *r)
{
	const uint32 s = r->a[7];
	uint32 sp = s;
	if (ReadMacInt16(s + F_SELECTOR) == SEL_GET_PROCESS_INFORMATION) {
		// The same frame, below the caller's, with our return address
		sp -= 2;
		WriteMacInt16(sp, ReadMacInt16(s + F_RESULT));
		sp -= 4;
		WriteMacInt32(sp, ReadMacInt32(s + F_PSN));
		sp -= 4;
		WriteMacInt32(sp, ReadMacInt32(s + F_INFO));
		sp -= 2;
		WriteMacInt16(sp, SEL_GET_PROCESS_INFORMATION);
		sp -= 4;
		WriteMacInt32(sp, stub + STUB_RETURN);
		calls++;
	}
	sp -= 4;
	WriteMacInt32(sp, ReadMacInt32(stub + STUB_OLD));	// for the rts
	r->a[7] = sp;
}

// OP_PM_INFO_RETURN, where the routine returned to: it has taken its frame
// off, and a7 is at the result, just below the caller's frame
void PkPmInfoReturn(M68kRegisters *r)
{
	const int16 result = (int16)ReadMacInt16(r->a[7]);
	const uint32 s = r->a[7] + 2;
	const uint32 info = ReadMacInt32(s + F_INFO);
	if (result == 0 && info && ReadMacInt32(info + PI_LENGTH) >= PI_WITH_ACTIVE_TIME
		&& ReadMacInt32(info + PI_NUMBER) == 0) {
		const uint32 guest = ReadMacInt32(info + PI_ACTIVE_TIME);
		const uint32 v = pm_active.answer(ReadMacInt32(info + PI_NUMBER + 4), guest,
			ReadMacInt32(info + PI_LAUNCH_DATE), GetTicks_usec());
		if (v != guest) {
			WriteMacInt32(info + PI_ACTIVE_TIME, v);
			if (++raised <= 40)
				pk_log("pm-active: process %08x: processActiveTime %u, raised to %u\n",
					ReadMacInt32(info + PI_NUMBER + 4), guest, v);
		}
	}
	// The caller's frame as the routine leaves it: the result at its place,
	// and the stack pointer there once the rts has taken the return address.
	// A routine that returns through a register (move.l (sp)+,a0 ... jmp
	// (a0)) leaves its return address there: the caller's, not ours
	const uint32 caller = ReadMacInt32(s);
	WriteMacInt16(s + F_RESULT, (uint16)result);
	WriteMacInt32(s + F_PSN, caller);
	for (int i = 0; i < 8; i++)
		if (r->d[i] == stub + STUB_RETURN)
			r->d[i] = caller;
	for (int i = 0; i < 7; i++)
		if (r->a[i] == stub + STUB_RETURN)
			r->a[i] = caller;
	r->a[7] = s + F_PSN;
}
