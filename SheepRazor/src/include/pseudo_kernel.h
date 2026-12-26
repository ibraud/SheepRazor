/*
 *  pseudo_kernel.h - NewWorld pseudo-kernel (Mac OS 9.1 to 9.2.2)
 *
 *  Part of SheepRazor.
 *  Copyright (C) 2026 Isaac Braud
 *
 *  The design follows SheepStation's New Classic pseudo-kernel
 *  (khawkins98/sheepstation, GPL-2.0-or-later); see COPYRIGHT.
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

#ifndef PSEUDO_KERNEL_H
#define PSEUDO_KERNEL_H

#include "sysdeps.h"

/*
 *  Later NewWorld ROMs (the 9.1 to 9.2.2 "Mac OS ROM" files) carry a
 *  NanoKernel that the classic SheepShaver ROM patches cannot fix up. With
 *  such a ROM the NanoKernel never runs: the host answers the 68k
 *  emulator's kernel calls (its trap table and sc) itself, and the
 *  emulator starts cold at its own entry point.
 *
 *  Everything here is a no-op unless PkDetect() found such a ROM.
 */

struct powerpc_registers;

// Hands the core its table of the routines below and the sound chip's
// (core_hooks.h); at start-up, before the ROM is patched
extern void PkRegister(void);

// Detect a ROM that needs the pseudo-kernel; called from PatchROM on the
// decoded image before any patch is applied
extern bool PkDetect(void);

// True once PkDetect() has accepted the ROM
extern bool PkActive(void);

// Where the machine's I/O chip is for the guest (the mac-io area PkStart
// maps, plain memory that reads as zero where no device is); 0 without
// the pseudo-kernel
extern uint32 PkMacIOBase(void);

// The NanoKernel version of the ROM, v02.28 being 0x0228 (9.2.2); valid
// after PkDetect()
extern uint32 PkNanoKernelVersion(void);

// ROM patches of the pseudo-kernel, applied in PatchROM before the
// top megabyte is mirrored
extern bool PkPatchROM(void);

// Host mappings and kernel data, on the emulation thread before the
// first instruction; returns the emulator's entry point (0 on failure)
// and fills in its registers
extern uint32 PkStart(powerpc_registers *r);

// From EMUL_OP_RESET, in the ROM's 68k reset code. False at power-on, when
// there is nothing to do. True when the guest restarts (the ROM jumped to
// its reset code again): the MP objects and tasks, the pending interrupts
// and the 60 Hz task's hold are then cleared, as PkStart left them, and
// the caller resets the devices.
extern bool PkGuestReset(void);

// Reserve the address space of the fixed areas PkStart maps. Call it before
// anything else is allocated; it does something on 32-bit Windows only
extern void PkReserveAreas(void);

// The emulator's kernel trap table (a NATIVE_PK_CALL in each slot)
extern void PkHandleTrap(powerpc_registers *r);

// sc; returns true if handled (the handler then sets pc)
extern bool PkHandleSyscall(powerpc_registers *r);

// A host interrupt (60 Hz tick and the like) for the guest. nested: it came
// inside a call of the emulator's own that runs guest code (an EmulOp, a
// native routine), not in the CPU's main loop
extern void PkHandleInterrupt(powerpc_registers *r, bool nested);
// The MP scheduler's own interrupt (the end of a slice) is due: an
// interrupt that carries no flag is still one for PkHandleInterrupt
extern bool PkSliceDue(void);
// Called by TriggerInterrupt, from any thread: ends the sleep of the
// emulation thread while no task can run
extern void PkKick(void);
// SS_PK_TEST=1: tests of the MP waits and wakes, with no ROM; the exit status
extern int PkSelfTest(void);
extern uint32 PkIrqPending(void);
extern void PkIrqAcknowledge(uint32 flag);
// From InsTime: host interrupts reach the 68k from the first one on (see
// "Before the Time Manager" in pseudo_kernel.cpp)
extern void PkNoteInsTime(void);

// The ROM's own 60 Hz Time Manager task: PrimeTime reports each priming
// of a task, and EMUL_OP_IRQ asks whether that one primed itself lately
extern void PkNotePrimeTime(uint32 tm, int32 us);
extern bool PkTickTaskRuns(void);

#endif
