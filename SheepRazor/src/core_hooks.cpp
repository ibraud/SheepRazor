/*
 *  core_hooks.cpp - the tables through which the core calls its services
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
#include "core_hooks.h"

// What stands in until a service registers: nothing is there

static bool no_bool(void) { return false; }
static uint32 no_uint32(void) { return 0; }
static void no_void(void) {}
static uint32 no_start(powerpc_registers *) { return 0; }
static void no_registers(powerpc_registers *) {}
static void no_interrupt(powerpc_registers *, bool) {}
static bool no_syscall(powerpc_registers *) { return false; }
static void no_flag(uint32) {}
static void no_prime_time(uint32, int32) {}
static uint32 no_member(int) { return 0; }
static void no_m68k_frame(M68kRegisters *) {}

static const NewWorldHooks no_newworld = {
	no_bool,		// detect
	no_uint32,		// nanokernel_version
	no_bool,		// patch_rom
	no_start,		// start
	no_bool,		// guest_reset
	no_registers,	// trap
	no_syscall,		// syscall
	no_interrupt,	// interrupt
	no_void,		// kick
	no_uint32,		// irq_pending
	no_flag,		// irq_acknowledge
	no_void,		// note_ins_time
	no_prime_time,	// note_prime_time
	no_bool,		// tick_task_runs
	no_bool,		// sound_start
	no_member,		// sound_address
	no_uint32,		// sound_interrupt_set
	no_member,		// sound_interrupt_member
	no_bool,		// sound_irq_pending
	no_void,		// sound_interrupt
	no_bool,		// slice_due
	no_uint32,		// macio_base
	no_bool,		// context_kept
	no_m68k_frame,	// pm_info_call
	no_m68k_frame	// pm_info_return
};

static void no_m68k(const M68kRegisters *) {}
static void no_log(const char *, ...) {}

static const SeamlessHooks no_seamless = {
	no_void,		// guest_reset
	no_flag,		// wait_next_event
	no_m68k,		// event_filter
	no_m68k,		// sys_error
	no_log			// debug_log
};

namespace core_hooks {

const NewWorldHooks *newworld = &no_newworld;
NewWorldState newworld_state = { false, 0, 0 };
const SeamlessHooks *seamless = &no_seamless;

void RegisterNewWorld(const NewWorldHooks *hooks)
{
	newworld = hooks ? hooks : &no_newworld;
}

void RegisterSeamless(const SeamlessHooks *hooks)
{
	seamless = hooks ? hooks : &no_seamless;
}

void SetNewWorldActive(bool active)
{
	newworld_state.active = active;
}

void SetNewWorldRomShadow(uint32 base, uint32 size)
{
	newworld_state.rom_shadow_base = base;
	newworld_state.rom_shadow_size = size;
}

} // namespace core_hooks
