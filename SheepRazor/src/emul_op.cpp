/*
 *  emul_op.cpp - 68k opcodes for ROM patches
 *
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
 *  Changed for SheepRazor by Isaac Braud, 2026 (see COPYRIGHT).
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

#include <stdio.h>
#include <stdlib.h>

#include "sysdeps.h"
#include "main.h"
#include "version.h"
#include "prefs.h"
#include "cpu_emulation.h"
#include "xlowmem.h"
#include "xpram.h"
#include "timer.h"
#include "adb.h"
#include "sony.h"
#include "disk.h"
#include "cdrom.h"
#include "scsi.h"
#include "video.h"
#include "audio.h"
#include "ether.h"
#include "serial.h"
#include "clip.h"
#include "extfs.h"
#include "macos_util.h"
#include "rom_patches.h"
#include "rsrc_patches.h"
#include "name_registry.h"
#include "user_strings.h"
#include "emul_op.h"
#include "thunks.h"
#include "core_hooks.h"
#include "strict_mode.h"

#define DEBUG 0
#include "debug.h"

extern bool tick_inhibit;

void PlayStartupSound();

// TVector of MakeExecutable
static uint32 MakeExecutableTvec;


/*
 *  Interrupt flags taken by EMUL_OP_IRQ: with the pseudo-kernel, the ones it
 *  has taken over from InterruptFlags, else InterruptFlags itself
 */

static inline uint32 IrqPending(void)
{
	return NewWorldActive() ? core_hooks::newworld->irq_pending() : InterruptFlags;
}

static inline void IrqAcknowledge(uint32 flag)
{
	if (NewWorldActive())
		core_hooks::newworld->irq_acknowledge(flag);
	else
		ClearInterruptFlag(flag);
}


/*
 *  The audio interrupt waits while the guest is in a call to the sound
 *  component. Most of those calls go on to Apple's mixer (AddSource,
 *  SetInfo, PlaySourceBuffer and others), and the audio interrupt runs the
 *  same mixer's GetSourceData. Taken in the middle of such a call, it ran
 *  the mixer while the call was changing it: Kid Pix, started after the
 *  QuickTime Player had played, stopped at a store through a bad free-list
 *  link in the mixer, in 1 interpreted start in 130 (1 in 7 when first
 *  seen), and in every start once interrupts were forced into those calls.
 *  An interrupt that comes during a call made outside the interrupt is
 *  held, and raised again when the call returns. Calls made inside the
 *  interrupt (the mixer asking the component for its settings) hold
 *  nothing. While a call has not returned after 100 ms, the interrupt goes
 *  through at the next tick, so that a guest that waits inside a call for
 *  its sound still gets it.
 */

static bool audio_call_open = false;		// a call made outside the audio interrupt is in progress
static int audio_interrupt_depth = 0;		// AudioInterrupt is running
static bool audio_interrupt_held = false;	// an audio interrupt waits for that call to return
static uint64 audio_interrupt_held_since = 0;
static const uint64 AUDIO_HOLD_USEC = 100000;

static void audio_interrupt(void)
{
	audio_interrupt_depth++;
	AudioInterrupt();
	audio_interrupt_depth--;
}

static int32 audio_dispatch(uint32 params, uint32 globals)
{
	if (audio_call_open || audio_interrupt_depth || NewWorldActive())
		return AudioDispatch(params, globals);
	audio_call_open = true;
	const int32 result = AudioDispatch(params, globals);
	audio_call_open = false;
	if (audio_interrupt_held) {
		audio_interrupt_held = false;
		SetInterruptFlag(INTFLAG_AUDIO);
		TriggerInterrupt();
	}
	return result;
}

static void audio_interrupt_released(void)
{
	static bool told = false;
	if (!told) {
		told = true;
		fprintf(stderr, "Audio: a call to the sound component has run for %d ms; its audio interrupt goes through\n", int(AUDIO_HOLD_USEC / 1000));
	}
	audio_interrupt_held = false;
	audio_interrupt();
}


/*
 *  Idle until the next interrupt, unless one is already pending.
 *
 *  An interrupt can already be pending when the guest gets here: the tick
 *  that raised it woke idle_wait() before anyone waited, or HandleInterrupt
 *  let it pass while IRQ_NEST was set. Sleeping then lasts until the next
 *  tick, which finds INTFLAG_VIA still set and is lost, so the guest's
 *  Ticks and VBL tasks fall behind (up to one tick in five on an otherwise
 *  quiet host). Trigger the pending interrupt instead.
 */

/*
 *  The guest gets here from SynchIdleTime, which the Process Manager calls
 *  on every WaitNextEvent, whether the program asked to sleep or not. A
 *  program that draws a frame and then calls WaitNextEvent with no sleep
 *  (the iTunes visualizer) would wait here for the next interrupt after
 *  every frame, up to a tick each time. So a guest that has run for
 *  IDLE_BUSY_USEC since it last came here is taken to be working, and goes
 *  on; one that is waiting comes straight back and sleeps then.
 *  SS_IDLE_BUSY_USEC in the environment sets the time; 0 always sleeps, as
 *  before.
 */

static void idle_unless_pending(void)
{
	static int64 busy_usec = -1;
	static uint64 last_idle = 0;
	if (busy_usec < 0) {
		const char *e = getenv("SS_IDLE_BUSY_USEC");
		busy_usec = e && *e ? atoll(e) : 2000;
	}
	if (InterruptFlags) {
		TriggerInterrupt();
		return;
	}
	if (busy_usec > 0) {
		const uint64 now = GetTicks_usec();
		if (now - last_idle > (uint64)busy_usec) {
			last_idle = now;
			return;
		}
	}
	idle_wait();
	if (busy_usec > 0)
		last_idle = GetTicks_usec();
}


/*
 *  The EMUL_OP opcodes by group; EmulOp() below picks the group
 */

// XPRAM and NVRAM access
static void emul_op_nvram(M68kRegisters *r, int selector)
{
	switch (selector) {
		case OP_XPRAM1: {			// Read/write from/to XPRam
			uint32 len = r->d[3];
			uint8 *adr = Mac2HostAddr(r->a[3]);
			D(bug("XPRAMReadWrite d3: %08lx, a3: %p\n", len, adr));
			int ofs = len & 0xffff;
			len >>= 16;
			if (len & 0x8000) {
				len &= 0x7fff;
				for (uint32 i=0; i<len; i++)
					XPRAM[((ofs + i) & 0xff) + 0x1300] = *adr++;
			} else {
				for (uint32 i=0; i<len; i++)
					*adr++ = XPRAM[((ofs + i) & 0xff) + 0x1300];
			}
			break;
		}

		case OP_XPRAM2:				// Read from XPRam
			r->d[1] = XPRAM[(r->d[1] & 0xff) + 0x1300];
			break;

		case OP_XPRAM3:				// Write to XPRam
			XPRAM[(r->d[1] & 0xff) + 0x1300] = r->d[2];
			break;

		case OP_NVRAM1: {			// Read from NVRAM
			int ofs = r->d[0];
			r->d[0] = XPRAM[ofs & 0x1fff];
			bool localtalk = !(XPRAM[0x13e0] || XPRAM[0x13e1]);	// LocalTalk enabled?
			switch (ofs) {
				case 0x13e0:			// Disable LocalTalk (use EtherTalk instead)
					if (localtalk)
						r->d[0] = 0x00;
					break;
				case 0x13e1:
					if (localtalk)
						r->d[0] = 0x01;
					break;
				case 0x13e2:
					if (localtalk)
						r->d[0] = 0x00;
					break;
				case 0x13e3:
					if (localtalk)
						r->d[0] = 0x0a;
					break;
			}
			break;
		}

		case OP_NVRAM2:				// Write to NVRAM
			XPRAM[r->d[0] & 0x1fff] = r->d[1];
			break;

		case OP_NVRAM3:				// Read/write from/to NVRAM
			if (r->d[3]) {
				r->d[0] = XPRAM[(r->d[4] + 0x1300) & 0x1fff];
			} else {
				XPRAM[(r->d[4] + 0x1300) & 0x1fff] = r->d[5];
				r->d[0] = 0;
			}
			break;
	}
}

// Fixes during startup
static void emul_op_startup(M68kRegisters *r, int selector)
{
	switch (selector) {
		case OP_FIX_MEMTOP:			// Fixes MemTop in BootGlobs during startup
			D(bug("Fix MemTop\n"));
			WriteMacInt32(BootGlobsAddr - 20, RAMBase + RAMSize);	// MemTop
			r->a[6] = RAMBase + RAMSize;
			break;

		case OP_FIX_MEMSIZE: {		// Fixes physical/logical RAM size during startup
			D(bug("Fix MemSize\n"));
			uint32 diff = ReadMacInt32(0x1ef8) - ReadMacInt32(0x1ef4);
			WriteMacInt32(0x1ef8, RAMSize);			// Physical RAM size
			WriteMacInt32(0x1ef4, RAMSize - diff);	// Logical RAM size
			break;
		}

		case OP_FIX_BOOTSTACK:		// Fixes boot stack pointer in boot 3 resource
			D(bug("Fix BootStack\n"));
			r->a[1] = r->a[7] = RAMBase + RAMSize * 3 / 4;
			break;

		case OP_CHECK_SYSV: {		// Check we are not using MacOS < 8.1 with a NewWorld ROM
			r->a[1] = r->d[1];
			r->a[0] = ReadMacInt32(r->d[1]);
			uint32 sysv = ReadMacInt16(r->a[0]);
			D(bug("Detected MacOS version %d.%d.%d\n", (sysv >> 8) & 0xf, (sysv >> 4) & 0xf, sysv & 0xf));
			if (ROMType == ROMTYPE_NEWWORLD && sysv < 0x0801)
				r->d[1] = 0;
			break;
		}
	}
}

// Floppy, disk, CD-ROM and sound driver functions
static void emul_op_drivers(M68kRegisters *r, int selector)
{
	switch (selector) {
		case OP_SONY_OPEN:			// Floppy driver functions
			r->d[0] = SonyOpen(r->a[0], r->a[1]);
			break;
		case OP_SONY_PRIME:
			r->d[0] = SonyPrime(r->a[0], r->a[1]);
			break;
		case OP_SONY_CONTROL:
			r->d[0] = SonyControl(r->a[0], r->a[1]);
			break;
		case OP_SONY_STATUS:
			r->d[0] = SonyStatus(r->a[0], r->a[1]);
			break;

		case OP_DISK_OPEN:			// Disk driver functions
			r->d[0] = DiskOpen(r->a[0], r->a[1]);
			break;
		case OP_DISK_PRIME:
			r->d[0] = DiskPrime(r->a[0], r->a[1]);
			break;
		case OP_DISK_CONTROL:
			r->d[0] = DiskControl(r->a[0], r->a[1]);
			break;
		case OP_DISK_STATUS:
			r->d[0] = DiskStatus(r->a[0], r->a[1]);
			break;

		case OP_CDROM_OPEN:			// CD-ROM driver functions
			r->d[0] = CDROMOpen(r->a[0], r->a[1]);
			break;
		case OP_CDROM_PRIME:
			r->d[0] = CDROMPrime(r->a[0], r->a[1]);
			break;
		case OP_CDROM_CONTROL:
			r->d[0] = CDROMControl(r->a[0], r->a[1]);
			break;
		case OP_CDROM_STATUS:
			r->d[0] = CDROMStatus(r->a[0], r->a[1]);
			break;

		case OP_AUDIO_DISPATCH:		// Audio component functions
			r->d[0] = audio_dispatch(r->a[3], r->a[4]);
			break;

		case OP_SOUNDIN_OPEN:		// Sound input driver functions
			r->d[0] = SoundInOpen(r->a[0], r->a[1]);
			break;
		case OP_SOUNDIN_PRIME:
			r->d[0] = SoundInPrime(r->a[0], r->a[1]);
			break;
		case OP_SOUNDIN_CONTROL:
			r->d[0] = SoundInControl(r->a[0], r->a[1]);
			break;
		case OP_SOUNDIN_STATUS:
			r->d[0] = SoundInStatus(r->a[0], r->a[1]);
			break;
		case OP_SOUNDIN_CLOSE:
			r->d[0] = SoundInClose(r->a[0], r->a[1]);
			break;
	}
}

// Time Manager replacements
static void emul_op_time(M68kRegisters *r, int selector)
{
	switch (selector) {
		case OP_INSTIME:			// InsTime() replacement
			// TimeVars ($B30) points to the Time Manager's globals, whose
			// first long heads its queue of tasks. Under the pseudo-kernel
			// nothing sets it up (the native Time Manager that would is not
			// loaded) and it stays at -1. Code that removes the tasks of
			// code it is unloading walks that queue, and spun on -1 for good
			// (9.2.2 at the desktop). Ours, like the 68k Time Manager's
			// under the old ROMs, holds an empty queue: the tasks are kept
			// here, in timer.cpp.
			if (NewWorldActive()) {
				if (ReadMacInt32(0xb30) - RAMBase >= RAMSize) {
					for (int i = 0; i < XLM_TIME_VARS_SIZE; i += 4)
						WriteMacInt32(XLM_TIME_VARS + i, 0);
					WriteMacInt32(0xb30, XLM_TIME_VARS);
				}
				// Host interrupts reach the 68k from the first InsTime on
				// (pseudo_kernel.cpp, "Before the Time Manager")
				core_hooks::newworld->note_ins_time();
			}
			r->d[0] = InsTime(r->a[0], r->d[1]);
			break;
		case OP_RMVTIME:			// RmvTime() replacement
			r->d[0] = RmvTime(r->a[0]);
			break;
		case OP_PRIMETIME:			// PrimeTime() replacement
			if (NewWorldActive())
				core_hooks::newworld->note_prime_time(r->a[0], (int32)r->d[0]);
			r->d[0] = PrimeTime(r->a[0], r->d[0]);
			break;

		case OP_MICROSECONDS:		// Microseconds() replacement
#if EMULATED_PPC
		{
			// From the time base's start, as UpTime(), so the two agree as
			// they do on a real machine
			const uint64 usec = GuestUptime_usec();
			r->a[0] = (uint32)(usec >> 32);
			r->d[0] = (uint32)usec;
			break;
		}
#else
			Microseconds(r->a[0], r->d[0]);
			break;
#endif
	}
}

// Scrap Manager patches
static void emul_op_scrap(M68kRegisters *r, int selector)
{
	switch (selector) {
		case OP_ZERO_SCRAP:			// ZeroScrap() patch
			ZeroScrap();
			break;

		case OP_PUT_SCRAP:			// PutScrap() patch
			PutScrap(ReadMacInt32(r->a[7] + 8), Mac2HostAddr(ReadMacInt32(r->a[7] + 4)), ReadMacInt32(r->a[7] + 12));
			break;

		case OP_GET_SCRAP:			// GetScrap() patch
			GetScrap((void **)Mac2HostAddr(ReadMacInt32(r->a[7] + 4)), ReadMacInt32(r->a[7] + 8), ReadMacInt32(r->a[7] + 12));
			break;
	}
}

// DebugStr() shows warning message
static void emul_op_debug_str(M68kRegisters *r)
{
	if (PrefsFindBool("nogui")) {
		uint8 *pstr = Mac2HostAddr(ReadMacInt32(r->a[7] + 4));
		char str[256];
		int i;
		for (i=0; i<pstr[0]; i++)
			str[i] = pstr[i+1];
		str[i] = 0;
		WarningAlert(str);
	}
}

// Patch to install our own drivers during startup
static void emul_op_install_drivers(void)
{
	// Install drivers
	InstallDrivers();

	// Patch MakeExecutable()
	MakeExecutableTvec = FindLibSymbol("\023PrivateInterfaceLib", "\016MakeExecutable");
	D(bug("MakeExecutable TVECT at %08x\n", MakeExecutableTvec));
	if (MakeExecutableTvec == 0)
		fprintf(stderr, "InstallDrivers: no MakeExecutable in PrivateInterfaceLib\n");
	else {
		WriteMacInt32(MakeExecutableTvec, NativeFunction(NATIVE_MAKE_EXECUTABLE));
#if !EMULATED_PPC
		WriteMacInt32(MakeExecutableTvec + 4, (uint32)TOC);
#endif
	}

	// Patch DebugStr()
	static const uint8 proc_template[] = {
		M68K_EMUL_OP_DEBUG_STR >> 8, M68K_EMUL_OP_DEBUG_STR & 0xFF,
		0x4e, 0x74,			// rtd	#4
		0x00, 0x04
	};
	BUILD_SHEEPSHAVER_PROCEDURE(proc);
	WriteMacInt32(0x1dfc, proc);
}

// Early in MacOS reset
static void emul_op_reset(void)
{
	D(bug("*** RESET ***\n"));
	// The pseudo-kernel's ROMs get here at power-on too, with
	// nothing to reset; only a guest restart goes on
	if (NewWorldActive() && !core_hooks::newworld->guest_reset())
		return;
	core_hooks::seamless->guest_reset();
	tick_inhibit = true;
	CDROMRemount(); // for System 7.x
	TimerReset();
	MacOSUtilReset();
	EtherResetCachedAllocation();
	ether_reset();
	AudioReset();
#ifdef USE_SDL_AUDIO
	if (!NewWorldActive())		// those ROMs start without it
		PlayStartupSound();
#endif
	// Enable DR emulator (disabled for now)
	if (PrefsFindBool("jit68k") && 0) {
		D(bug("DR activated\n"));
		WriteMacInt32(KernelDataAddr + 0x17a0, 3);		// Prepare for DR emulator activation
		WriteMacInt32(KernelDataAddr + 0x17c0, DR_CACHE_BASE);
		WriteMacInt32(KernelDataAddr + 0x17c4, DR_CACHE_SIZE);
		WriteMacInt32(KernelDataAddr + 0x1b04, DR_CACHE_BASE);
		WriteMacInt32(KernelDataAddr + 0x1b00, DR_EMULATOR_BASE);
		memcpy((void *)DR_EMULATOR_BASE, (void *)(ROMBase + 0x370000), DR_EMULATOR_SIZE);
		MakeExecutable(0, DR_EMULATOR_BASE, DR_EMULATOR_SIZE);
	}
	tick_inhibit = false;
}

// Level 1 interrupt
static int irq_work = 0;		// emul_op_irq() runs

bool EmulOpAtInterrupt(void)
{
	return irq_work > 0;
}

static void emul_op_irq(M68kRegisters *r)
{
	WriteMacInt16(ReadMacInt32(KernelDataAddr + 0x67c), 0);	// Clear interrupt
	r->d[0] = 0;
	irq_work++;
	if (HasMacStarted()) {
		if (IrqPending() & INTFLAG_VIA) {
			IrqAcknowledge(INTFLAG_VIA);
#if !PRECISE_TIMING
			TimerInterrupt();
#endif
			ExecuteNative(NATIVE_VIDEO_VBL);

			static int tick_counter = 0;
			if (++tick_counter >= 60) {
				tick_counter = 0;
				SonyInterrupt();
				DiskInterrupt();
				CDROMInterrupt();
			}

			r->d[0] = 1;		// Flag: 68k interrupt routine executes VBLTasks etc.
			if (NewWorldActive() && core_hooks::newworld->tick_task_runs())
				r->d[0] = 0;	// The ROM's 60 Hz Time Manager task runs that routine
		}
		if (IrqPending() & INTFLAG_SERIAL) {
			IrqAcknowledge(INTFLAG_SERIAL);
			SerialInterrupt();
		}
		if (IrqPending() & INTFLAG_ETHER) {
			IrqAcknowledge(INTFLAG_ETHER);
			ExecuteNative(NATIVE_ETHER_IRQ);
		}
		if (IrqPending() & INTFLAG_TIMER) {
			IrqAcknowledge(INTFLAG_TIMER);
			TimerInterrupt();
		}
		if (IrqPending() & INTFLAG_AUDIO) {
			IrqAcknowledge(INTFLAG_AUDIO);
			if (core_hooks::newworld->sound_irq_pending())
				ExecuteNative(NATIVE_AWACS_IRQ);	// the NewWorld machine's sound hardware
			else if (audio_call_open) {
				audio_interrupt_held = true;	// until the sound component's call returns
				audio_interrupt_held_since = GetTicks_usec();
			} else
				audio_interrupt();
		} else if (audio_interrupt_held && GetTicks_usec() - audio_interrupt_held_since >= AUDIO_HOLD_USEC)
			audio_interrupt_released();
		if (IrqPending() & INTFLAG_ADB) {
			IrqAcknowledge(INTFLAG_ADB);
			ADBInterrupt();
		}
	} else
		r->d[0] = 1;
	irq_work--;
}

// SCSIDispatch() replacement
static void emul_op_scsi_dispatch(M68kRegisters *r)
{
	uint32 ret = ReadMacInt32(r->a[7]);
	uint16 sel = ReadMacInt16(r->a[7] + 4);
	r->a[7] += 6;
//			D(bug("SCSIDispatch(%d)\n", sel));
	int stack;
	switch (sel) {
		case 0:		// SCSIReset
			WriteMacInt16(r->a[7], SCSIReset());
			stack = 0;
			break;
		case 1:		// SCSIGet
			WriteMacInt16(r->a[7], SCSIGet());
			stack = 0;
			break;
		case 2:		// SCSISelect
		case 11:	// SCSISelAtn
			WriteMacInt16(r->a[7] + 2, SCSISelect(ReadMacInt8(r->a[7] + 1)));
			stack = 2;
			break;
		case 3:		// SCSICmd
			WriteMacInt16(r->a[7] + 6, SCSICmd(ReadMacInt16(r->a[7]), Mac2HostAddr(ReadMacInt32(r->a[7] + 2))));
			stack = 6;
			break;
		case 4:		// SCSIComplete
			WriteMacInt16(r->a[7] + 12, SCSIComplete(ReadMacInt32(r->a[7]), ReadMacInt32(r->a[7] + 4), ReadMacInt32(r->a[7] + 8)));
			stack = 12;
			break;
		case 5:		// SCSIRead
		case 8:		// SCSIRBlind
			WriteMacInt16(r->a[7] + 4, SCSIRead(ReadMacInt32(r->a[7])));
			stack = 4;
			break;
		case 6:		// SCSIWrite
		case 9:		// SCSIWBlind
			WriteMacInt16(r->a[7] + 4, SCSIWrite(ReadMacInt32(r->a[7])));
			stack = 4;
			break;
		case 10:	// SCSIStat
			WriteMacInt16(r->a[7], SCSIStat());
			stack = 0;
			break;
		case 12:	// SCSIMsgIn
			WriteMacInt16(r->a[7] + 4, 0);
			stack = 4;
			break;
		case 13:	// SCSIMsgOut
			WriteMacInt16(r->a[7] + 2, 0);
			stack = 2;
			break;
		case 14:	// SCSIMgrBusy
			WriteMacInt16(r->a[7], SCSIMgrBusy());
			stack = 0;
			break;
		default:
			// Carried on from, with nothing taken off the stack; strict mode stops here
			FaultRecovered("SCSIDispatch with an illegal selector");
			stack = 0;
			//!! SysError(12)
	}
	r->a[0] = ret;
	r->a[7] += stack;
}

// Resource Manager patches
static void emul_op_resources(M68kRegisters *r, int selector)
{
	switch (selector) {
		case OP_NTRB_17_PATCH:
			r->a[2] = ReadMacInt32(r->a[7]);
			r->a[7] += 4;
			if (ReadMacInt16(r->a[2] + 6) == 17)
				PatchNativeResourceManager();
			break;

		case OP_NTRB_17_PATCH2:
			r->a[7] += 8;
			PatchNativeResourceManager();
			break;

		case OP_NTRB_17_PATCH3:
			r->a[2] = ReadMacInt32(r->a[7]);
			r->a[7] += 4;
		 	D(bug("%d %d\n", ReadMacInt16(r->a[2]), ReadMacInt16(r->a[2] + 6)));
			if (ReadMacInt16(r->a[2]) == 11 && ReadMacInt16(r->a[2] + 6) == 17)
				PatchNativeResourceManager();
			break;

		case OP_NTRB_17_PATCH4:
			r->d[0] = ReadMacInt16(r->a[7]);
			r->a[7] += 2;
		 	D(bug("%d %d\n", ReadMacInt16(r->a[2]), ReadMacInt16(r->a[2] + 6)));
			if (ReadMacInt16(r->a[2]) == 11 && ReadMacInt16(r->a[2] + 6) == 17)
				PatchNativeResourceManager();
			break;

		case OP_CHECKLOAD: {		// vCheckLoad() patch
			uint32 type = ReadMacInt32(r->a[7]);
			r->a[7] += 4;
			int16 id = ReadMacInt16(r->a[2]);
			if (r->a[0] == 0)
				break;
			uint32 adr = ReadMacInt32(r->a[0]);
			if (adr == 0)
				break;
			uint16 *p = (uint16 *)Mac2HostAddr(adr);
			uint32 size = ReadMacInt32(adr - 8) & 0xffffff;
			CheckLoad(type, id, p, size);
			break;
		}
	}
}

// SynchIdleTime() patches
static void emul_op_idle(M68kRegisters *r, int selector)
{
	switch (selector) {
		case OP_IDLE_TIME:
			// Sleep if no events pending
			if (ReadMacInt32(0x14c) == 0)
				idle_unless_pending();
			r->a[0] = ReadMacInt32(0x2b6);
			break;

		case OP_IDLE_TIME_2:
			// Sleep if no events pending
			if (ReadMacInt32(0x14c) == 0)
				idle_unless_pending();
			r->d[0] = (uint32)-2;
			break;
	}
}


/*
 *  Execute EMUL_OP opcode (called by 68k emulator)
 */

void EmulOp(M68kRegisters *r, uint32 pc, int selector)
{
	D(bug("EmulOp %04x at %08x\n", selector, pc));
	switch (selector) {
		case OP_BREAK:				// Breakpoint
			printf("*** Breakpoint\n");
			Dump68kRegs(r);
			break;

		case OP_XPRAM1:
		case OP_XPRAM2:
		case OP_XPRAM3:
		case OP_NVRAM1:
		case OP_NVRAM2:
		case OP_NVRAM3:
			emul_op_nvram(r, selector);
			break;

		case OP_FIX_MEMTOP:
		case OP_FIX_MEMSIZE:
		case OP_FIX_BOOTSTACK:
		case OP_CHECK_SYSV:
			emul_op_startup(r, selector);
			break;

		case OP_SONY_OPEN:
		case OP_SONY_PRIME:
		case OP_SONY_CONTROL:
		case OP_SONY_STATUS:
		case OP_DISK_OPEN:
		case OP_DISK_PRIME:
		case OP_DISK_CONTROL:
		case OP_DISK_STATUS:
		case OP_CDROM_OPEN:
		case OP_CDROM_PRIME:
		case OP_CDROM_CONTROL:
		case OP_CDROM_STATUS:
		case OP_AUDIO_DISPATCH:
		case OP_SOUNDIN_OPEN:
		case OP_SOUNDIN_PRIME:
		case OP_SOUNDIN_CONTROL:
		case OP_SOUNDIN_STATUS:
		case OP_SOUNDIN_CLOSE:
			emul_op_drivers(r, selector);
			break;

		case OP_ADBOP:				// ADBOp() replacement
			ADBOp(r->d[0], Mac2HostAddr(ReadMacInt32(r->a[0])));
			break;

		case OP_INSTIME:
		case OP_RMVTIME:
		case OP_PRIMETIME:
		case OP_MICROSECONDS:
			emul_op_time(r, selector);
			break;

		case OP_ZERO_SCRAP:
		case OP_PUT_SCRAP:
		case OP_GET_SCRAP:
			emul_op_scrap(r, selector);
			break;

		case OP_DEBUG_STR:			// DebugStr() shows warning message
			emul_op_debug_str(r);
			break;

		case OP_INSTALL_DRIVERS:	// Patch to install our own drivers during startup
			emul_op_install_drivers();
			break;

		case OP_NAME_REGISTRY: {	// Patch Name Registry and initialize CallUniversalProc
			// In place of the ROM start code's own _NameRegistry call,
			// with interrupts masked: its library lookups are not heap
			// calls of an interrupt handler
			GuestHeapStartUp start_up;
			r->d[0] = (uint32)-1;
			PatchNameRegistry();
			InitCallUniversalProc();
			break;
		}

		case OP_RESET:				// Early in MacOS reset
			emul_op_reset();
			break;

		case OP_IRQ:			// Level 1 interrupt
			emul_op_irq(r);
			break;

		case OP_SCSI_DISPATCH:	// SCSIDispatch() replacement
			emul_op_scsi_dispatch(r);
			break;

		case OP_SCSI_ATOMIC:		// SCSIAtomic() replacement
			D(bug("SCSIAtomic\n"));
			r->d[0] = (uint32)-7887;
			break;

		case OP_NTRB_17_PATCH:
		case OP_NTRB_17_PATCH2:
		case OP_NTRB_17_PATCH3:
		case OP_NTRB_17_PATCH4:
		case OP_CHECKLOAD:
			emul_op_resources(r, selector);
			break;

		case OP_EXTFS_COMM:			// External file system routines
			WriteMacInt16(r->a[7] + 14, ExtFSComm(ReadMacInt16(r->a[7] + 12), ReadMacInt32(r->a[7] + 8), ReadMacInt32(r->a[7] + 4)));
			break;

		case OP_EXTFS_HFS:
			WriteMacInt16(r->a[7] + 20, ExtFSHFS(ReadMacInt32(r->a[7] + 16), ReadMacInt16(r->a[7] + 14), ReadMacInt32(r->a[7] + 10), ReadMacInt32(r->a[7] + 6), ReadMacInt16(r->a[7] + 4)));
			break;

		case OP_IDLE_TIME:
		case OP_IDLE_TIME_2:
			emul_op_idle(r, selector);
			break;

		case OP_SEAMLESS_WNE:		// Seamless mode: an application calls WaitNextEvent
			core_hooks::seamless->wait_next_event(r->a[7]);
			break;

		case OP_SEAMLESS_GNE:		// Seamless mode's event filter, in an application's event loop
			core_hooks::seamless->event_filter(r);
			break;

		case OP_SEAMLESS_ERR:		// Seamless mode: the guest calls SysError
			core_hooks::seamless->sys_error(r);
			break;

		case OP_PM_INFO_CALL:		// NewWorld: the pseudo-kernel's routine ahead of _OSDispatch
			core_hooks::newworld->pm_info_call(r);
			break;

		case OP_PM_INFO_RETURN:		// NewWorld: _OSDispatch returns to that routine
			core_hooks::newworld->pm_info_return(r);
			break;

		default:
			printf("FATAL: EMUL_OP called with bogus selector %08x\n", selector);
			FaultStop("an EMUL_OP with a bogus selector");
			break;
	}
}
