/*
 *  pk_internal.h - what the pseudo-kernel's own files share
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
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

/*
 *  The pseudo-kernel's files, each including only those before it:
 *
 *  - pk_layout.h, pk_wait.h, pk_tick.h, pk_mp.h (in include/): constants,
 *    the wait table, the tick's hold and the MP services, none of which
 *    knows the emulator (tests/newworld builds them alone);
 *  - pk_log.cpp: the PK_LOG trace;
 *  - pk_rom.cpp: what the ROM says (detection, addresses in it, our
 *    patches, its 60 Hz task);
 *  - pk_map.cpp: the host's memory for the fixed guest areas;
 *  - pk_records.cpp: the kernel records the 68k emulator reads;
 *  - pseudo_kernel.cpp: the start, the context blocks, the KCall table,
 *    sc and the interrupts, and PkHost for the MP services;
 *  - pk_selftest.cpp: SS_PK_TEST;
 *  - pm_active.cpp: processActiveTime counted on the host's clock
 *    (pk_active.h), in GetProcessInformation's answer.
 *
 *  The rest of the emulator sees pseudo_kernel.h only.
 */

#ifndef PK_INTERNAL_H
#define PK_INTERNAL_H

#include "sysdeps.h"

#include <stdarg.h>
#include <string.h>

#include "pk_layout.h"
#include "pk_mp.h"

struct powerpc_registers;
struct M68kRegisters;

// Offsets in the decoded ROM
const uint32 PK_CONFIG_INFO = 0x30d000;
const uint32 PK_NK_START = 0x310000;			// NanoKernel code
const uint32 PK_EMU_CODE_OFS = 0x360000;		// emulator code, run from the copy at ROMBase+0x460000
const uint32 PK_ENTRY_OFS = 0xe8b0;				// emulator entry, from emulator code
const uint32 PK_TRAP_OFS = 0xe8c0;				// KCall trap table, from emulator code
const int PK_TRAP_SLOTS = 17;					// at most; 16 in 9.1

// Devices the reset code writes but needs no answer from
const uint32 PK_MACIO_BASE = 0xf3000000;
const uint32 PK_MACIO_SIZE = 0x80000;
const uint32 PK_ROM_SHADOW = 0xffc00000;		// the ROM's physical address

// pk_log.cpp: the PK_LOG trace, if one was asked for
extern void pk_log(const char *fmt, ...);
extern void pk_vlog(const char *fmt, va_list args);
extern bool pk_log_enabled(void);

// pk_rom.cpp
extern uint32 pk_rom32(uint32 ofs);				// a word of the decoded ROM
extern uint32 pk_emu_code(void);				// where the 68k emulator's code runs
extern uint32 pk_dispatch_table(void);			// its opcode table
extern uint32 pk_trap_table(void);				// its KCall trap table
extern int pk_trap_slots(void);					// the slots the ROM's table has
extern uint32 pk_rom_base_at_start(void);			// ROMBase when the ROM was recognised
extern uint32 pk_nk_version_and_size(void);		// NanoKernelInfo's version and size word
extern void pk_tick_task_reset(void);			// the ROM's 60 Hz task is not primed any more

// pk_map.cpp: host memory at a fixed guest address; the InfoRecord page
// apart from KernelData
extern bool pk_map_fixed(uint32 addr, uint32 size, const char *what);
extern bool pk_unalias_irp(void);

// pk_records.cpp: KernelData, the InfoRecord page, the emulator's context
// block and low memory, as the NanoKernel would have left them
extern void pk_forge_kernel_records(void);

// pseudo_kernel.cpp, for the self-test: the MP services, and one of them
// called with r's registers as the trap and sc handlers call it
// The vector state (32 registers of 16 bytes, VSCR, VRSAVE) and FPSCR of
// each native context that an interrupt ended, until that context runs
// again. A context is named by its context block, where it goes on and
// its stack pointer: one block serves the program's native code and the
// native code of an interrupt taken meanwhile (a Time Manager task, say),
// and that code can be ended by the next interrupt in its turn, so more
// than one waits here. A context that never goes on leaves its entry to
// be used again, the oldest first.
struct PkKeptVectors {
	enum { SLOTS = 8 };
	struct Slot {
		bool have;
		uint32 cb, pc, sp;
		uint8 vr[32 * 16];
		uint32 vscr, vrsave, fpscr;
	} slot[SLOTS];
	unsigned next;					// the slot to take when none is free

	PkKeptVectors() : next(0) { forget(); }

	int find(uint32 cb, uint32 pc, uint32 sp) const
	{
		for (int i = 0; i < SLOTS; i++)
			if (slot[i].have && slot[i].cb == cb && slot[i].pc == pc && slot[i].sp == sp)
				return i;
		return -1;
	}

	void keep(uint32 cb, uint32 pc, uint32 sp, const void *vr, uint32 vscr, uint32 vrsave, uint32 fpscr)
	{
		int n = find(cb, pc, sp);
		for (int i = 0; i < SLOTS && n < 0; i++)
			if (!slot[i].have)
				n = i;
		if (n < 0) {
			n = (int)next;
			next = (next + 1) % SLOTS;
		}
		Slot &k = slot[n];
		k.have = true;
		k.cb = cb;
		k.pc = pc;
		k.sp = sp;
		memcpy(k.vr, vr, sizeof(k.vr));
		k.vscr = vscr;
		k.vrsave = vrsave;
		k.fpscr = fpscr;
	}

	// True, with the state given back, when this context's is kept
	bool give_back(uint32 cb, uint32 pc, uint32 sp, void *vr, uint32 &vscr, uint32 &vrsave, uint32 &fpscr)
	{
		const int n = find(cb, pc, sp);
		if (n < 0)
			return false;
		Slot &k = slot[n];
		k.have = false;
		memcpy(vr, k.vr, sizeof(k.vr));
		vscr = k.vscr;
		vrsave = k.vrsave;
		fpscr = k.fpscr;
		return true;
	}

	void forget(void)
	{
		for (int i = 0; i < SLOTS; i++)
			slot[i].have = false;
	}

	// True while any context is kept: guest code stopped mid-way
	bool holds(void) const
	{
		for (int i = 0; i < SLOTS; i++)
			if (slot[i].have)
				return true;
		return false;
	}
};

extern PkMp &pk_mp_services(void);
extern void pk_mp_reset(void);
extern PkCall pk_mpcall(powerpc_registers *r, uint32 sel);
extern void pk_test_halt(powerpc_registers *r);	// SS_PK_TEST=halt: the halt, as for a call the kernel does not know

// pm_active.cpp
extern void pk_pm_active_switch(uint32 pid);		// blue now runs process pid (MPSetBlueProcessID)
extern void pk_pm_active_reset(void);				// the guest restarts
extern void PkPmInfoCall(M68kRegisters *r);			// OP_PM_INFO_CALL: our routine ahead of _OSDispatch
extern void PkPmInfoReturn(M68kRegisters *r);		// OP_PM_INFO_RETURN: the original's return to it
extern bool pk_pm_active_counts(unsigned long &calls, unsigned long &raised);	// PK_STATS; false while not in

#endif
