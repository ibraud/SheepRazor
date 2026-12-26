/*
 *  core_hooks.h - what the emulator core asks of the services above it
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

#ifndef CORE_HOOKS_H
#define CORE_HOOKS_H

/*
 *  The core (the CPU glue, the EMUL_OP dispatcher, the ROM patches, the
 *  Name Registry patch) runs the guest; the NewWorld pseudo-kernel and
 *  seamless mode are services built on it. The core calls them through
 *  the two tables here and includes none of their headers. Each service
 *  hands its table over once, at start-up, before the ROM is patched
 *  (main.cpp, InitAll). Until then, and in a build or test without the
 *  service, every entry is a routine that does nothing: no entry is ever
 *  NULL, so callers do not test for it.
 *
 *  The tables are read by the core only (core_hooks.cpp owns them).
 */

#include "sysdeps.h"

struct powerpc_registers;
struct M68kRegisters;

/*
 *  The NewWorld machine: the pseudo-kernel that stands in for the
 *  NanoKernel of the Mac OS 9.1 to 9.2.2 ROMs, and its sound chip.
 *  pseudo_kernel.h and awacs_dbdma.h say what each routine does.
 */

struct NewWorldHooks {
	bool (*detect)(void);							// PatchROM: is this ROM the pseudo-kernel's? Sets the state below
	uint32 (*nanokernel_version)(void);				// 0x0228 is v02.28; 0 without such a ROM
	bool (*patch_rom)(void);
	uint32 (*start)(powerpc_registers *r);			// the entry point, 0 on failure
	bool (*guest_reset)(void);						// false at power-on: nothing to reset
	void (*trap)(powerpc_registers *r);				// NATIVE_PK_CALL
	bool (*syscall)(powerpc_registers *r);			// sc
	void (*interrupt)(powerpc_registers *r, bool nested);	// a host interrupt for the guest; nested: inside a call of the emulator's own that runs guest code
	void (*kick)(void);								// from TriggerInterrupt, any thread
	uint32 (*irq_pending)(void);
	void (*irq_acknowledge)(uint32 flag);
	void (*note_ins_time)(void);					// InsTime: the guest's Time Manager is up
	void (*note_prime_time)(uint32 tm, int32 us);
	bool (*tick_task_runs)(void);

	// The sound chip's nodes for the Name Registry, and its interrupt
	bool (*sound_start)(void);						// false: no sound nodes
	uint32 (*sound_address)(int n);
	uint32 (*sound_interrupt_set)(void);
	uint32 (*sound_interrupt_member)(int n);
	bool (*sound_irq_pending)(void);
	void (*sound_interrupt)(void);					// NATIVE_AWACS_IRQ

	// The MP scheduler's own interrupt (the end of a slice) is due: an
	// interrupt that carries no flag is still one for interrupt()
	bool (*slice_due)(void);

	// The I/O chip's address for the Name Registry's "mac-io" node; 0
	// without the pseudo-kernel: no node
	uint32 (*macio_base)(void);

	// A native context that an interrupt ended is kept, to run again
	// where it stopped: guest code is stopped mid-way (GuestHeapCall)
	bool (*context_kept)(void);

	// The pseudo-kernel's routine ahead of _OSDispatch, which counts
	// processActiveTime on the host's clock (pk_active.h): its start, and
	// the return to it. Each sets a7 to where the routine's rts goes
	void (*pm_info_call)(M68kRegisters *r);			// OP_PM_INFO_CALL
	void (*pm_info_return)(M68kRegisters *r);		// OP_PM_INFO_RETURN
};

// How many addresses and interrupts the sound chip's node has
enum { NEWWORLD_SOUND_ADDRESSES = 3, NEWWORLD_SOUND_INTERRUPTS = 3 };

// What the core tests on its hot paths (every interrupt, every address
// check of the JIT's helpers): plain data, no call
struct NewWorldState {
	bool active;									// the pseudo-kernel took the ROM
	uint32 rom_shadow_base, rom_shadow_size;		// its read-only copy of the ROM; size 0 until mapped
};

/*
 *  Seamless mode's routines in the guest's event loop (seamless.h)
 */

struct SeamlessHooks {
	void (*guest_reset)(void);
	void (*wait_next_event)(uint32 sp);				// OP_SEAMLESS_WNE
	void (*event_filter)(const M68kRegisters *r);	// OP_SEAMLESS_GNE
	void (*sys_error)(const M68kRegisters *r);		// OP_SEAMLESS_ERR
	void (*debug_log)(const char *fmt, ...);		// a line for SEAMLESS_LOG
};

namespace core_hooks {

// For the core's files only
extern const NewWorldHooks *newworld;
extern NewWorldState newworld_state;
extern const SeamlessHooks *seamless;

// For the services. A table must stay valid for good (a static one), with
// every entry set
void RegisterNewWorld(const NewWorldHooks *hooks);
void RegisterSeamless(const SeamlessHooks *hooks);
void SetNewWorldActive(bool active);
void SetNewWorldRomShadow(uint32 base, uint32 size);

} // namespace core_hooks

// The pseudo-kernel took the ROM
static inline bool NewWorldActive(void)
{
	return core_hooks::newworld_state.active;
}

#endif
