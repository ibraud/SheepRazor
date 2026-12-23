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
 *  - pk_selftest.cpp: SS_PK_TEST.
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
// the native context that an interrupt ended, until that context runs
// again: the context block it is saved in, and where it goes on, name it.
// One is enough: the emulator runs the context again when the interrupt
// is done, before any other can be ended.
struct PkKeptVectors {
	bool have;
	uint32 cb, pc;
	uint8 vr[32 * 16];
	uint32 vscr, vrsave, fpscr;

	PkKeptVectors() : have(false), cb(0), pc(0), vscr(0), vrsave(0), fpscr(0) {}

	void keep(uint32 the_cb, uint32 the_pc, const void *the_vr, uint32 the_vscr, uint32 the_vrsave, uint32 the_fpscr)
	{
		have = true;
		cb = the_cb;
		pc = the_pc;
		memcpy(vr, the_vr, sizeof(vr));
		vscr = the_vscr;
		vrsave = the_vrsave;
		fpscr = the_fpscr;
	}

	// True, with the state given back, when this is the context kept
	bool give_back(uint32 the_cb, uint32 the_pc, void *the_vr, uint32 &the_vscr, uint32 &the_vrsave, uint32 &the_fpscr)
	{
		if (!have || cb != the_cb || pc != the_pc)
			return false;
		have = false;
		memcpy(the_vr, vr, sizeof(vr));
		the_vscr = vscr;
		the_vrsave = vrsave;
		the_fpscr = fpscr;
		return true;
	}

	void forget(void) { have = false; }
};

extern PkMp &pk_mp_services(void);
extern void pk_mp_reset(void);
extern PkCall pk_mpcall(powerpc_registers *r, uint32 sel);

#endif
