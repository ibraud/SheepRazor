/*
 *  seamless_hooks.cpp - Seamless window mode: the routines put into the guest
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  Window Manager calls are only safe from inside an application's event
 *  loop, so seamless mode hooks the guest's event filter (low memory
 *  jGNEFilter) and carries requests out there, in the context of the
 *  application that owns the window. It also puts a routine ahead of
 *  WaitNextEvent, to keep the front application's sleep short, and one
 *  ahead of SysError, to record what the guest reports.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "emul_op.h"
#include "thunks.h"
#include "seamless.h"
#include "core_hooks.h"
#include "seamless_guest.h"
#include "seamless_hooks.h"

#include <stdio.h>

namespace seamless {

static bool hook_installed = false;
static int hook_age = 1000000;			// Ticks since the filter last ran
static int hook_ticks = 0;				// Ticks counted while the window tree is readable
static InstallWait hook_wait;			// (it starts again while _OSDispatch is not in)
static int os_dispatch_seen = 0;		// Whether _OSDispatch was implemented at the last look: 0 not yet looked, 1 no, 2 yes

static uint32 req_window = 0;			// Pending select request
static uint32 req_layer = 0;
static int req_ttl = 0;
static bool req_fronted = false;		// The owning application has been asked to come forward

static LayerProcesses layer_processes;

// Window mode installs only the WaitNextEvent routine (WindowModeTick)
static bool window_mode = false;		// WindowModeTick runs: this is not seamless mode
static bool wm_installed = false;
static InstallWait wm_wait;

static uint32 reset_count = 0;
uint32 ResetCount(void) { return reset_count; }

void GuestReset(void)
{
	reset_count++;
	wm_installed = false;
	wm_wait.Reset();
	hook_installed = false;
	hook_age = 1000000;
	hook_wait.Reset();
	os_dispatch_seen = 0;
	req_window = 0;
	DebugLog("guest reset");
	layer_processes.Clear();
}

static uint32 guest_ticks(void)
{
	return ReadMacInt32(LM_Ticks);
}

// The layer of the application now running
static uint32 current_layer(void)
{
	return ReadMacInt32(LM_LayerPtr) & 0x7fffffff;
}

static std::string cur_app_name(void)
{
	char name[32];
	int n = ReadMacInt8(LM_CurApName);
	if (n > 31) n = 31;
	for (int i = 0; i < n; i++) name[i] = (char)ReadMacInt8(LM_CurApName + 1 + i);
	name[n] = 0;
	return name;
}

// Eight bytes of guest memory for a call's argument or result
static uint32 guest_scratch(void)
{
	static uint32 scratch = 0;
	if (scratch == 0)
		scratch = SheepMem::ReserveProc(8);		// Permanent, unlike SheepMem::Reserve()
	return scratch;
}

// What a 68k routine called through Execute68k left in D0, as an OSErr
static int result_of(const M68kRegisters &r)
{
	return (int)(int16)r.d[0];
}


/*
 *  Routines of ours ahead of the guest's
 */

// Where a Toolbox trap's routine is kept
static uint32 trap_entry(uint16 trap)
{
	return LM_ToolTable + 4 * (trap & 0x3ff);
}

// A routine that tells the emulator (an EMUL_OP) and then goes on to the
// routine that was there before it, whose address is kept at its end
const uint32 CHAIN_OLD = 10;

static uint32 make_chain_stub(uint16 emul_op)
{
	const uint8 stub_template[] = {
		(uint8)(emul_op >> 8), (uint8)(emul_op & 0xff),
		0x2f, 0x39, 0, 0, 0, 0,		// move.l	(old).l,-(sp)
		0x4e, 0x75,					// rts
		0, 0, 0, 0					// old
	};
	const uint32 stub = SheepMem::ReserveProc(sizeof(stub_template));
	Host2Mac_memcpy(stub, stub_template, sizeof(stub_template));
	WriteMacInt32(stub + 4, stub + CHAIN_OLD);
	return stub;
}

// Put the stub into a vector, ahead of what is there
static void chain_ahead(uint32 stub, uint32 vector)
{
	WriteMacInt32(stub + CHAIN_OLD, ReadMacInt32(vector));
	WriteMacInt32(vector, stub);
}

// The same for a Toolbox trap, unless the stub is there already
static void chain_ahead_of_trap(uint32 &stub, uint16 emul_op, uint16 trap)
{
	if (stub == 0)
		stub = make_chain_stub(emul_op);
	if (ReadMacInt32(trap_entry(trap)) != stub)
		chain_ahead(stub, trap_entry(trap));
}

// Our routine ahead of WaitNextEvent (see GuestWaitNextEvent)
static void install_wne_routine(void)
{
	static uint32 wne_stub = 0;
	chain_ahead_of_trap(wne_stub, M68K_EMUL_OP_SEAMLESS_WNE, 0xA860);
}

// Has the Process Manager put in _OSDispatch (A88F)? The filter calls it
// (GetCurrentProcess, SetFrontProcess). Before the Process Manager starts,
// A88F's entry in the trap table is _Unimplemented's (A89F), and a call
// ends the boot with SysError 12, "unimplemented trap". The test is the one
// Apple documents for a trap's presence.
static bool os_dispatch_ready(void)
{
	return ReadMacInt32(trap_entry(0xA88F)) != ReadMacInt32(trap_entry(0xA89F));
}

// The same, noting in the log when it is held back for it and when it comes
static bool process_manager_up(bool windows_up)
{
	const uint32 a88f = ReadMacInt32(trap_entry(0xA88F));
	const uint32 a89f = ReadMacInt32(trap_entry(0xA89F));
	if (!os_dispatch_ready()) {
		if (os_dispatch_seen != 1 && windows_up) {
			DebugLog("guest hooks held back: windows up, but _OSDispatch is not in yet (A88F %08x, A89F %08x), guest Ticks %u",
				a88f, a89f, (unsigned)guest_ticks());
			os_dispatch_seen = 1;
		}
		return false;
	}
	if (os_dispatch_seen == 1)
		DebugLog("_OSDispatch is in (A88F %08x), guest Ticks %u", a88f, (unsigned)guest_ticks());
	os_dispatch_seen = 2;
	return true;
}

// Put the event filter in, and with it the routines ahead of WaitNextEvent
// and SysError. False if the guest has no filter to chain to, or ours is
// already the first.
static bool install_hooks(void)
{
	static uint32 hook_stub = 0;			// Guest address of our filter
	static uint32 err_stub = 0;				// Guest address of our SysError routine
	const uint32 old = ReadMacInt32(LM_JGNEFilter);
	if (old == 0)
		return false;						// Nothing to chain to; leave it alone
	if (hook_stub == 0)
		hook_stub = make_chain_stub(M68K_EMUL_OP_SEAMLESS_GNE);
	if (old == hook_stub)
		return false;
	chain_ahead(hook_stub, LM_JGNEFilter);
	install_wne_routine();
	chain_ahead_of_trap(err_stub, M68K_EMUL_OP_SEAMLESS_ERR, 0xA9C9);
	return true;
}

void HookTick(bool windows_up)
{
	if (hook_age < 1000000)
		hook_age++;
	hook_ticks++;
	if (req_window && --req_ttl <= 0)
		req_window = 0;
	if (hook_installed)
		return;
	// Let the guest finish starting up (see InstallWait). Nor before the
	// Process Manager is up (see os_dispatch_ready). A boot from a disk that
	// was not shut down cleanly checks the disk first, and that check's
	// window stays up long enough for the wait: the hooks went in, and the
	// filter's first GetCurrentProcess ended the boot. The wait starts
	// again once it is up: a long check runs past the two minutes, and the
	// hooks would go in while the Process Manager is still starting, before
	// the Finder.
	if (!process_manager_up(windows_up)) {
		hook_wait.Reset();
		return;
	}
	if (!hook_wait.Tick(windows_up))
		return;
	DebugLog("installing guest hooks: windows up %d ticks, tree readable %d ticks, guest Ticks %u, A88F %08x, A89F %08x",
		hook_wait.Windows(), hook_wait.Readable(), (unsigned)guest_ticks(),
		ReadMacInt32(trap_entry(0xA88F)), ReadMacInt32(trap_entry(0xA89F)));
	hook_installed = install_hooks();
}

// The guest called SysError: record it
void GuestSysError(const M68kRegisters *regs)
{
	DebugLog("GUEST SysError %d in '%s', Ticks %u", (int)(int16)regs->d[0], cur_app_name().c_str(), (unsigned)guest_ticks());
	DebugLog("  d0-7 %08x %08x %08x %08x %08x %08x %08x %08x", regs->d[0], regs->d[1], regs->d[2], regs->d[3], regs->d[4], regs->d[5], regs->d[6], regs->d[7]);
	DebugLog("  a0-7 %08x %08x %08x %08x %08x %08x %08x %08x", regs->a[0], regs->a[1], regs->a[2], regs->a[3], regs->a[4], regs->a[5], regs->a[6], regs->a[7]);
	char line[400]; int n = 0;
	for (int i = 0; i < 24; i++)
		n += snprintf(line + n, sizeof(line) - n, " %08x", (unsigned)ReadMacInt32(regs->a[7] + 4 * i));
	DebugLog("  stack%s", line);
}

bool GuestHookAlive(void)
{
	return hook_installed && hook_age < 120;
}

bool RequestSelect(uint32 window, uint32 app_layer)
{
	if (!GuestHookAlive() || !window || !app_layer)
		return false;
	req_window = window;
	req_layer = app_layer;
	req_fronted = false;
	req_ttl = 180;
	DebugLog("RequestSelect window %08x layer %08x", window, app_layer);
	return true;
}


/*
 *  Calls to the guest's Display Manager, asked for from the host and made
 *  from the event filter, where an application is fetching an event (trial).
 *    op 1: move the display to x,y   2: disable it   3: enable it
 *       4: make it the main display  5: set its depth (x the depth mode,
 *       y the resolution)  6: remove it  7: a new display for the driver
 *
 *  "regs" are the 68k registers the filter was called with. Calls into the
 *  guest are made with those, changed only where an argument goes: A5 in
 *  particular must be the application's (QuickDraw finds its globals through
 *  it), and calling with zeroed registers, as was done at first, made
 *  SelectWindow draw through whatever address 0 pointed to.
 */

static volatile int dm_op = 0;
static int dm_refnum = 0, dm_x = 0, dm_y = 0;
static int dm_result = 0;

void RequestDisplayCall(int op, int refnum, int x, int y)
{
	dm_refnum = refnum;
	dm_x = x;
	dm_y = y;
	dm_result = 1;			// Pending
	dm_op = op;
}

int DisplayCallResult(void)
{
	return dm_result;
}

// The result kept for DisplayCallResult(): the guest's error code, never
// the value that means "pending"
static int dm_error(const M68kRegisters &r)
{
	return result_of(r) <= 0 ? result_of(r) : -32768;
}

// DMNewDisplay for the driver dm_refnum, with mode dm_x
static void dm_new_display(const M68kRegisters *regs)
{
	static const uint8 newdisp_template[] = {
		0x55, 0x8f,					// subq.l	#2,sp
		0x2f, 0x0b,					// move.l	a3,-(sp)		where the device goes
		0x3f, 0x01,					// move.w	d1,-(sp)		driver
		0x2f, 0x02,					// move.l	d2,-(sp)		mode
		0x42, 0xa7,					// clr.l	-(sp)			reserved
		0x42, 0xa7,					// clr.l	-(sp)			display ID: a new one
		0x42, 0xa7,					// clr.l	-(sp)			no component
		0x42, 0xa7,					// clr.l	-(sp)			no display state
		0x30, 0x3c, 0x0d, 0x23,		// move.w	#$0d23,d0		DMNewDisplay
		0xab, 0xeb,					// _DisplayDispatch
		0x30, 0x1f,					// move.w	(sp)+,d0
		M68K_RTS >> 8, M68K_RTS & 0xff
	};
	BUILD_SHEEPSHAVER_PROCEDURE(newdisp);
	M68kRegisters r = *regs;
	const uint32 scratch = guest_scratch();
	WriteMacInt32(scratch, 0);
	r.a[3] = scratch;
	r.d[1] = (uint32)dm_refnum;
	r.d[2] = (uint32)dm_x;
	Execute68k(newdisp, &r);
	dm_result = dm_error(r);
	DebugLog("display call: new display for driver %d, mode %d: result %d, device %08x", dm_refnum, dm_x, result_of(r), (unsigned)ReadMacInt32(scratch));
}

// The device handle whose driver is dm_refnum, or 0
static uint32 dm_device(void)
{
	uint32 gd = ReadMacInt32(LM_DeviceList);
	for (int n = 0; gd && n < 16; n++) {
		const uint32 p = ReadMacInt32(gd);
		if ((int16)ReadMacInt16(p) == dm_refnum)
			break;
		gd = ReadMacInt32(p + 30);			// gdNextGD
	}
	return gd;
}

// DMSetDisplayMode: the resolution dm_y at depth mode dm_x (0x80 is 1 bit
// ... 0x85 is 32)
static void dm_set_depth(const M68kRegisters *regs, uint32 gd)
{
	static const uint8 depth_template[] = {
		0x55, 0x8f,					// subq.l	#2,sp
		0x2f, 0x0a,					// move.l	a2,-(sp)		device
		0x2f, 0x02,					// move.l	d2,-(sp)		resolution
		0x2f, 0x0b,					// move.l	a3,-(sp)		pointer to the depth mode
		0x42, 0xa7,					// clr.l	-(sp)			reserved
		0x42, 0xa7,					// clr.l	-(sp)			no display state
		0x30, 0x3c, 0x0a, 0x11,		// move.w	#$0a11,d0		DMSetDisplayMode
		0xab, 0xeb,					// _DisplayDispatch
		0x30, 0x1f,					// move.w	(sp)+,d0
		M68K_RTS >> 8, M68K_RTS & 0xff
	};
	BUILD_SHEEPSHAVER_PROCEDURE(depth);
	M68kRegisters r = *regs;
	const uint32 scratch = guest_scratch();
	WriteMacInt32(scratch, (uint32)dm_x);
	r.a[2] = gd;
	r.a[3] = scratch;
	r.d[2] = (uint32)dm_y;
	Execute68k(depth, &r);
	dm_result = dm_error(r);
	DebugLog("display call: depth mode %02x on driver %d: result %d", dm_x, dm_refnum, result_of(r));
}

// DMSaveScreenPrefs. A display the guest has no saved place for starts to
// the right of the main one, top edges level, and a move made here is not
// saved by itself. Saved, the next start puts the display where it was
// moved to at once, instead of only once these calls can be made (tens of
// seconds after start; see HookTick).
static void dm_save_arrangement(const M68kRegisters *regs)
{
	static const uint8 save_template[] = {
		0x55, 0x8f,					// subq.l	#2,sp
		0x42, 0xa7,					// clr.l	-(sp)			reserved1
		0x42, 0xa7,					// clr.l	-(sp)			saveFlags
		0x42, 0xa7,					// clr.l	-(sp)			reserved2
		0x30, 0x3c, 0x06, 0x32,		// move.w	#$0632,d0		DMSaveScreenPrefs
		0xab, 0xeb,					// _DisplayDispatch
		0x30, 0x1f,					// move.w	(sp)+,d0
		M68K_RTS >> 8, M68K_RTS & 0xff
	};
	BUILD_SHEEPSHAVER_PROCEDURE(save);
	M68kRegisters s = *regs;
	Execute68k(save, &s);
	DebugLog("display arrangement saved: result %d", result_of(s));
}

// DMMoveDisplay to dm_x,dm_y (op 1), or one of the calls that take the
// device alone
static void dm_move_or_switch(const M68kRegisters *regs, int op, uint32 gd)
{
	static const uint8 move_template[] = {
		0x55, 0x8f,					// subq.l	#2,sp
		0x2f, 0x0a,					// move.l	a2,-(sp)		device
		0x3f, 0x01,					// move.w	d1,-(sp)		x
		0x3f, 0x02,					// move.w	d2,-(sp)		y
		0x42, 0xa7,					// clr.l	-(sp)			no display state: at once
		0x30, 0x3c, 0x06, 0x09,		// move.w	#$0609,d0		DMMoveDisplay
		0xab, 0xeb,					// _DisplayDispatch
		0x30, 0x1f,					// move.w	(sp)+,d0
		M68K_RTS >> 8, M68K_RTS & 0xff
	};
	static const uint8 two_template[] = {
		0x55, 0x8f,					// subq.l	#2,sp
		0x2f, 0x0a,					// move.l	a2,-(sp)		device
		0x42, 0xa7,					// clr.l	-(sp)			no display state
		0x30, 0x03,					// move.w	d3,d0			selector
		0xab, 0xeb,					// _DisplayDispatch
		0x30, 0x1f,					// move.w	(sp)+,d0
		M68K_RTS >> 8, M68K_RTS & 0xff
	};
	BUILD_SHEEPSHAVER_PROCEDURE(move);
	BUILD_SHEEPSHAVER_PROCEDURE(two);
	M68kRegisters r = *regs;
	r.a[2] = gd;
	r.d[1] = (uint32)dm_x;
	r.d[2] = (uint32)dm_y;
	r.d[3] = op == 2 ? 0x040a : op == 3 ? 0x040b : op == 6 ? 0x040c : 0x0410;	// DMDisableDisplay, DMEnableDisplay, DMRemoveDisplay, DMSetMainDisplay
	Execute68k(op == 1 ? move : two, &r);
	dm_result = dm_error(r);
	DebugLog("display call %d on driver %d (%d,%d) in '%s': result %d", op, dm_refnum, dm_x, dm_y, cur_app_name().c_str(), result_of(r));
	if (op == 1 && dm_result == 0)
		dm_save_arrangement(regs);
}

static void display_call(const M68kRegisters *regs)
{
	const int op = dm_op;
	dm_op = 0;
	if (op == 7) {
		dm_new_display(regs);
		return;
	}
	const uint32 gd = dm_device();
	if (!gd) {
		dm_result = -1;
		DebugLog("display call %d: no device with driver %d", op, dm_refnum);
		return;
	}
	if (op == 5)
		dm_set_depth(regs, gd);
	else
		dm_move_or_switch(regs, op, gd);
}


/*
 *  The event filter: called in the context of whichever application is
 *  fetching an event
 */

// Learn which process owns the current layer (see LayerProcesses)
static void learn_process(const M68kRegisters *regs, uint32 cur_layer)
{
	if (!layer_processes.Wanted(cur_layer, hook_ticks))
		return;
	static const uint8 getpsn_template[] = {
		0x55, 0x8f,					// subq.l	#2,sp
		0x2f, 0x0a,					// move.l	a2,-(sp)		process serial number
		0x3f, 0x3c, 0x00, 0x37,		// move.w	#$37,-(sp)		GetCurrentProcess
		0xa8, 0x8f,					// _OSDispatch
		0x30, 0x1f,					// move.w	(sp)+,d0
		M68K_RTS >> 8, M68K_RTS & 0xff
	};
	BUILD_SHEEPSHAVER_PROCEDURE(getpsn);
	const uint32 psn = guest_scratch();
	M68kRegisters r = *regs;
	r.a[2] = psn;
	Execute68k(getpsn, &r);
	DebugLog("guest call GetCurrentProcess in '%s' (layer %08x): result %d (code at %08x, serial number at %08x)",
		cur_app_name().c_str(), (unsigned)cur_layer, result_of(r), (unsigned)getpsn, (unsigned)psn);
	if (result_of(r) == 0)
		layer_processes.Learn(cur_layer, ReadMacInt32(psn), ReadMacInt32(psn + 4));
}

static bool window_listed(uint32 addr)
{
	const std::vector<Window> &ws = Windows();
	for (size_t i = 0; i < ws.size(); i++)
		if (ws[i].addr == addr)
			return true;
	return false;
}

// Some other application is fetching an event. Ask the requested window's
// owner to come forward, once; the window is selected once the owner runs.
static void front_owner(const M68kRegisters *regs)
{
	uint32 psn_hi, psn_lo;
	if (req_fronted || !layer_processes.Find(req_layer, psn_hi, psn_lo))
		return;
	static const uint8 front_template[] = {
		0x55, 0x8f,					// subq.l	#2,sp
		0x2f, 0x0a,					// move.l	a2,-(sp)
		0x3f, 0x3c, 0x00, 0x3b,		// move.w	#$3b,-(sp)		SetFrontProcess
		0xa8, 0x8f,					// _OSDispatch
		0x30, 0x1f,					// move.w	(sp)+,d0
		M68K_RTS >> 8, M68K_RTS & 0xff
	};
	BUILD_SHEEPSHAVER_PROCEDURE(front);
	const uint32 psn = guest_scratch();
	WriteMacInt32(psn, psn_hi);
	WriteMacInt32(psn + 4, psn_lo);
	M68kRegisters r = *regs;
	r.a[2] = psn;
	Execute68k(front, &r);
	DebugLog("guest call SetFrontProcess from '%s': result %d", cur_app_name().c_str(), result_of(r));
	req_fronted = true;
}

// In the owner's context: bring the application and the window forward
static void select_window(const M68kRegisters *regs, uint32 w)
{
	static const uint8 select_template[] = {
		0x55, 0x8f,					// subq.l	#2,sp
		0x2f, 0x0a,					// move.l	a2,-(sp)		process serial number
		0x3f, 0x3c, 0x00, 0x37,		// move.w	#$37,-(sp)		GetCurrentProcess
		0xa8, 0x8f,					// _OSDispatch
		0x30, 0x1f,					// move.w	(sp)+,d0
		0x66, 0x0c,					// bne.s	select
		0x55, 0x8f,					// subq.l	#2,sp
		0x2f, 0x0a,					// move.l	a2,-(sp)
		0x3f, 0x3c, 0x00, 0x3b,		// move.w	#$3b,-(sp)		SetFrontProcess
		0xa8, 0x8f,					// _OSDispatch
		0x30, 0x1f,					// move.w	(sp)+,d0
		0x2f, 0x0b,					// select: move.l a3,-(sp)	window
		0xa9, 0x1f,					// _SelectWindow
		M68K_RTS >> 8, M68K_RTS & 0xff
	};
	BUILD_SHEEPSHAVER_PROCEDURE(select);
	M68kRegisters r = *regs;
	r.a[2] = guest_scratch();
	r.a[3] = w;
	DebugLog("guest call SelectWindow(%08x) in '%s', A5 %08x", (unsigned)w, cur_app_name().c_str(), (unsigned)r.a[5]);
	Execute68k(select, &r);
}

void GuestEventFilter(const M68kRegisters *regs)
{
	hook_age = 0;
	if (dm_op)
		display_call(regs);
	if (!os_dispatch_ready())
		return;							// The calls below need the Process Manager
	const uint32 cur_layer = current_layer();
	guest_scratch();					// (reserved before the calls' own code, as it always was)
	learn_process(regs, cur_layer);

	if (!req_window)
		return;
	if (!window_listed(req_window)) {	// The window must still be there
		req_window = 0;
		return;
	}
	if (cur_layer != req_layer) {
		front_owner(regs);
		return;
	}
	const uint32 w = req_window;
	req_window = 0;
	select_window(regs, w);
}


/*
 *  An application is about to call WaitNextEvent. sp points at the return
 *  address; above it are the mouse region, the sleep time, the event
 *  record and the event mask.
 *
 *  Some applications draw their own pointer (Kid Pix's stamp) on null
 *  events and ask to sleep for a long time without giving a mouse region.
 *  Under emulation nothing wakes them when the pointer moves, so the
 *  pointer they draw trails far behind the host's. Keep the front
 *  application's sleep short, and shorter still while the pointer moves.
 *
 *  Window mode has no seamless refresh to put the hooks in, and there the
 *  stamp moved only a few times a second. Window mode installs this
 *  routine alone (WindowModeTick) and cuts the front application's sleep,
 *  to one tick, only while the pointer moves: with the pointer still or
 *  outside the window, applications sleep as they ask and the guest idles
 *  as before. The first move after a rest still waits out the sleep in
 *  progress.
 */

const uint32 WNE_MOUSE_REGION = 4, WNE_SLEEP = 8;	// From the stack pointer

static uint32 wm_last_pos = 0;
static uint32 wm_last_move = 0;			// Guest Ticks at the pointer's last move
static bool wm_moved = false;

// The front application's layer in window mode, where no Update() keeps the
// window list. The tree is read at most once a tick.
static uint32 wm_front_layer(void)
{
	static uint32 at = 0, layer = 0;
	static bool valid = false;
	const uint32 now = guest_ticks();
	if (!valid || now != at) {
		std::vector<Window> ws;
		layer = ReadWindows(ws) ? FrontLayer(ws) : 0;
		at = now;
		valid = true;
	}
	return layer;
}

static void window_mode_wait(uint32 sp)
{
	const uint32 asked = ReadMacInt32(sp + WNE_SLEEP);
	if (asked <= 1 || !wm_moved || guest_ticks() - wm_last_move >= 15)
		return;
	const uint32 cur_layer = current_layer();
	if (!cur_layer || cur_layer != wm_front_layer())
		return;
	WriteMacInt32(sp + WNE_SLEEP, 1);
	static uint32 logged_layer = 0, logged_sleep = 0;
	if (cur_layer != logged_layer || asked != logged_sleep) {
		logged_layer = cur_layer;
		logged_sleep = asked;
		DebugLog("window mode: '%s' asks WaitNextEvent to sleep %u ticks, mouse region %08x: one tick while the pointer moves",
			cur_app_name().c_str(), (unsigned)asked, (unsigned)ReadMacInt32(sp + WNE_MOUSE_REGION));
	}
}

void WindowModeTick(void)
{
	window_mode = true;
	const uint32 pos = ReadMacInt32(LM_MTemp);
	if (pos != wm_last_pos) {
		wm_last_pos = pos;
		wm_last_move = guest_ticks();
		wm_moved = true;
	}
	if (wm_installed)
		return;
	// When, as in HookTick
	std::vector<Window> ws;
	if (!ReadWindows(ws) || !wm_wait.Tick(!ws.empty()))
		return;
	DebugLog("window mode: installing the WaitNextEvent routine: windows up %d ticks, tree readable %d ticks, guest Ticks %u",
		wm_wait.Windows(), wm_wait.Readable(), (unsigned)guest_ticks());
	install_wne_routine();
	wm_installed = true;
}

void GuestWaitNextEvent(uint32 sp)
{
	if (window_mode) {
		window_mode_wait(sp);
		return;
	}
	static uint32 last_pos = 0;
	static int last_move = -1000;
	const uint32 pos = ReadMacInt32(LM_MTemp);
	if (pos != last_pos) {
		last_pos = pos;
		last_move = hook_ticks;
	}

	// Only the front application
	const uint32 cur_layer = current_layer();
	if (!cur_layer || cur_layer != FrontLayer(Windows()))
		return;

	const uint32 limit = SleepLimit(hook_ticks - last_move);
	if (ReadMacInt32(sp + WNE_SLEEP) > limit)
		WriteMacInt32(sp + WNE_SLEEP, limit);
}


/*
 *  The core's table (core_hooks.h): how the EMUL_OP dispatcher and the CPU
 *  glue reach the routines above
 */

void RegisterCoreHooks(void)
{
	static const SeamlessHooks hooks = {
		GuestReset,
		GuestWaitNextEvent,
		GuestEventFilter,
		GuestSysError,
		DebugLog
	};
	core_hooks::RegisterSeamless(&hooks);
}

}
