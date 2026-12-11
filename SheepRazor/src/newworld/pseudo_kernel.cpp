/*
 *  pseudo_kernel.cpp - host stand-in for the NanoKernel of later NewWorld ROMs
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud
 *
 *  The design (a host kernel in place of NanoKernel v02.28, entered through
 *  the emulator's KCall trap table and sc, with the kernel records written by
 *  the host) follows the PseudoKernel of SheepStation's New Classic machine
 *  (GPL-2.0-or-later). This is our own, smaller implementation of it.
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
 *  How it fits. Mac OS 9.1 and later ship a ROM file whose NanoKernel
 *  (v02.28) our CPU core cannot run: it expects an MMU, real exceptions
 *  and the Open Firmware hand-off. The 68k emulator in the same ROM only
 *  needs a few things from it:
 *
 *  - kernel records in memory (KernelData, the emulator's context block,
 *    the InfoRecord page and the records it points at);
 *  - its KCall trap table (17 `twi` words) to switch contexts, return from
 *    exceptions and reach the MP services;
 *  - sc for two queries (and later the MP services).
 *
 *  So the NanoKernel never runs. PkPatchROM turns the trap table into one
 *  native op, PkStart writes the records and returns the emulator's own
 *  entry point, and PkHandleTrap / PkHandleSyscall answer the calls.
 *  Everything here is idle unless PkDetect matched the ROM.
 */

#include "sysdeps.h"

#ifndef _WIN32
#include <sys/types.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#endif
#include <stdarg.h>

#include "cpu_emulation.h"
#include "main.h"
#include "emul_op.h"
#include "thunks.h"
#include "vm_alloc.h"
#include "cpu/ppc/ppc-registers.hpp"
#include "pseudo_kernel.h"


// Fixed addresses, as ConfigInfo of the 9.1-9.2.2 ROMs names them
const uint32 PK_KDP = 0x68ffe000;				// KernelData (ConfigInfo+0xa0)
const uint32 PK_EDP = 0x68fff000;				// EmulatorData (ConfigInfo+0xa4)
const uint32 PK_IRP = 0x5fffe000;				// InfoRecord page (ConfigInfo+0x9c)
const uint32 PK_ECB = PK_EDP + 0x100;			// emulator context block (ConfigInfo+0x78)

// Offsets in the decoded ROM
const uint32 PK_CONFIG_INFO = 0x30d000;
const uint32 PK_EMU_CODE_OFS = 0x360000;		// emulator code, run from the copy at ROMBase+0x460000
const uint32 PK_ENTRY_OFS = 0xe8b0;				// emulator entry, from emulator code
const uint32 PK_TRAP_OFS = 0xe8c0;				// KCall trap table, from emulator code
const int PK_TRAP_SLOTS = 17;

// Devices the reset code writes but needs no answer from
const uint32 PK_MACIO_BASE = 0xf3000000;
const uint32 PK_MACIO_SIZE = 0x80000;
const uint32 PK_ROM_SHADOW = 0xffc00000;		// the ROM's physical address

static bool pk_active = false;
static FILE *pk_log_file = NULL;

static uint32 emu_code(void) { return ROMBase + 0x400000 + (PK_EMU_CODE_OFS - 0x300000); }
static uint32 dispatch_table(void) { return ROMBase + 0x480000; }
static uint32 trap_table(void) { return emu_code() + PK_TRAP_OFS; }

static uint32 rom32(uint32 ofs)
{
	return ntohl(*(uint32 *)(ROMBaseHost + ofs));
}

static void pk_log(const char *fmt, ...)
{
	static bool tried = false;
	if (!tried) {
		tried = true;
		const char *path = getenv("PK_LOG");
		if (path && *path)
			pk_log_file = fopen(path, "w");
	}
	if (pk_log_file == NULL)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(pk_log_file, fmt, ap);
	va_end(ap);
	fflush(pk_log_file);
}


/*
 *  Detection: ConfigInfo of the v02.28 ROMs
 */

bool PkDetect(void)
{
	const uint32 c = PK_CONFIG_INFO;
	pk_active = rom32(c + 0x78) == 0x100 && rom32(c + 0x7c) == 0x70
		&& rom32(c + 0x80) == PK_ENTRY_OFS && rom32(c + 0x84) == PK_TRAP_OFS
		&& rom32(c + 0xa0) == PK_KDP && rom32(c + 0xa4) == PK_EDP;
	if (pk_active)
		fprintf(stderr, "NewWorld: NanoKernel v02.28 ROM; the host pseudo-kernel stands in for it\n");
	return pk_active;
}

bool PkActive(void)
{
	return pk_active;
}


/*
 *  ROM patches of our own (called by PatchROM before it copies the
 *  emulator to ROMBase+0x400000)
 */

bool PkPatchROM(void)
{
	// The KCall trap table: twi 31,r31,N in every slot
	uint32 *tp = (uint32 *)(ROMBaseHost + PK_EMU_CODE_OFS + PK_TRAP_OFS);
	for (int i = 0; i < PK_TRAP_SLOTS; i++) {
		if ((ntohl(tp[i]) & 0xffffffe0) != 0x0fff0000) {
			fprintf(stderr, "NewWorld: KCall slot %d holds %08x, not a twi\n", i, ntohl(tp[i]));
			return false;
		}
	}
	for (int i = 0; i < PK_TRAP_SLOTS; i++)
		tp[i] = htonl(NativeOpcode(NATIVE_PK_CALL));

	// The emulator finds its code and opcode table through ConfigInfo
	uint32 *cp = (uint32 *)(ROMBaseHost + PK_CONFIG_INFO);
	cp[0xa8 >> 2] = htonl(dispatch_table());
	cp[0xac >> 2] = htonl(emu_code());

	// Cuda send primitive (a0 = packet): it polls VIA1 with no timeout.
	// Answer every request with noErr and no transfer, as the classic
	// Egret patch does.
	static const uint8 cuda_dat[] = {0x61, 0x00, 0x00, 0xe6, 0x66, 0x00, 0x00, 0xde};
	if (memcmp(ROMBaseHost + 0x9bfa, cuda_dat, sizeof(cuda_dat)) == 0) {
		uint16 *wp = (uint16 *)(ROMBaseHost + 0x9bfa);
		wp[0] = htons(0x7000);			// moveq #0,d0
		wp[1] = htons(0x4e75);			// rts
	} else
		fprintf(stderr, "NewWorld: Cuda send primitive not found, left alone\n");

	// PRAM byte read and write: our XPRAM image
	static const uint8 pram_rd_dat[] = {0x2f, 0x00, 0x02, 0x81, 0x00, 0x00, 0x00, 0xff};
	static const uint8 pram_wr_dat[] = {0x2f, 0x00, 0x02, 0x82, 0x00, 0x00, 0x00, 0xff};
	if (memcmp(ROMBaseHost + 0x76bc, pram_rd_dat, 8) == 0 && memcmp(ROMBaseHost + 0x76d4, pram_wr_dat, 8) == 0) {
		uint16 *wp = (uint16 *)(ROMBaseHost + 0x76bc);
		wp[0] = htons(M68K_EMUL_OP_XPRAM2);
		wp[1] = htons(0x4ed3);			// jmp (a3)
		wp = (uint16 *)(ROMBaseHost + 0x76d4);
		wp[0] = htons(M68K_EMUL_OP_XPRAM3);
		wp[1] = htons(0x4ed3);			// jmp (a3)
	} else
		fprintf(stderr, "NewWorld: PRAM routines not found, left alone\n");

	return true;
}


/*
 *  Kernel state
 */

static bool map_fixed(uint32 addr, uint32 size, const char *what)
{
	if (vm_acquire_fixed(Mac2HostAddr(addr), size) < 0) {
		fprintf(stderr, "NewWorld: cannot map %s at %08x (%08x bytes)\n", what, addr, size);
		return false;
	}
	return true;
}

// The InfoRecord page shares one shm segment with KernelData; here the
// two must be separate (NKSystemInfo at IRP+0xdc0 would overlay
// NanoKernelInfo at KDP+0xdc0).
static bool unalias_irp(void)
{
#ifdef _WIN32
	fprintf(stderr, "NewWorld: the pseudo-kernel is not ported to Windows yet\n");
	return false;
#else
	const uint32 base = PK_IRP & -SHMLBA;
	const uint32 size = (KERNEL_AREA_SIZE + SHMLBA - 1) & -SHMLBA;
	if (shmdt(Mac2HostAddr(base)) != 0) {
		fprintf(stderr, "NewWorld: cannot detach the second kernel page: %s\n", strerror(errno));
		return false;
	}
	if (!map_fixed(base, size, "the InfoRecord page"))
		return false;
	memset(Mac2HostAddr(base), 0, size);
	return true;
#endif
}

static void forge_kernel_records(void)
{
	const uint32 kdp = PK_KDP, edp = PK_EDP, irp = PK_IRP;

	Mac_memset(kdp, 0, KERNEL_AREA_SIZE);
	Mac_memset(irp, 0, KERNEL_AREA_SIZE);

	// KernelData header (NKPublic.a field names)
	WriteMacInt32(kdp + 0x630, ROMBase + PK_CONFIG_INFO);	// PA_ConfigInfo
	WriteMacInt32(kdp + 0x634, edp);						// PA_EmulatorData
	WriteMacInt32(kdp + 0x648, trap_table());				// LA_EmulatorKernelTrapTable
	WriteMacInt32(kdp + 0x654, PK_ECB);						// LA_ECB
	WriteMacInt32(kdp + 0x658, PK_ECB);						// PA_ECB
	WriteMacInt32(kdp + 0x670, rom32(PK_CONFIG_INFO + 0x88));	// TestIntMaskInit
	WriteMacInt32(kdp + 0x674, rom32(PK_CONFIG_INFO + 0x90));	// PostIntMaskInit
	WriteMacInt32(kdp + 0x678, rom32(PK_CONFIG_INFO + 0x8c));	// ClearIntMaskInit
	WriteMacInt32(kdp + 0x67c, edp + rom32(PK_CONFIG_INFO + 0x7c));	// PA_EmulatorIplValue

	// InfoRecord, at KDP+0xfc0 and IRP+0xfc0
	static const uint32 info[][2] = {
		{0xfc0, 0x68ffefc0},	// InfoRecord
		{0xfd0, 0x5fffef00},	// NKHWInfo (IRP+0xf00)
		{0xfd4, 0x010800c0},
		{0xfd8, 0x68ffef20},	// NKProcessorInfo (KDP+0xf20)
		{0xfdc, 0x011200a0},
		{0xfe0, 0x68ffedc0},	// NKNanoKernelInfo (KDP+0xdc0)
		{0xfe4, 0x02280160},	// version 02.28
		{0xff0, 0x5fffedc0},	// NKSystemInfo (IRP+0xdc0)
		{0xff4, 0x01070140},
		{0xff8, 0x68ffef20},	// NKProcessorInfo again
		{0xffc, 0x011200a0},
	};
	for (size_t i = 0; i < sizeof(info) / sizeof(info[0]); i++) {
		WriteMacInt32(kdp + info[i][0], info[i][1]);
		WriteMacInt32(irp + info[i][0], info[i][1]);
	}

	// NanoKernelInfo: the blue process and task, MPLibrary reads them
	WriteMacInt32(kdp + 0xec0, 1);				// blueProcessID
	WriteMacInt32(kdp + 0xec4, 0x00050001);		// blueTaskID
	WriteMacInt32(kdp + 0xec8, 0x00040001);		// pageQueueID
	WriteMacInt32(kdp + 0xecc, 2);				// TaskCount

	// NKSystemInfo: one bank, all of RAM
	const uint32 si = irp + 0xdc0;
	WriteMacInt32(si + 0x00, RAMSize);			// PhysicalMemorySize
	WriteMacInt32(si + 0x04, RAMSize);			// UsableMemorySize
	WriteMacInt32(si + 0x08, RAMSize);			// LogicalMemorySize
	WriteMacInt32(si + 0x30, RAMBase);			// Bank0Start
	WriteMacInt32(si + 0x34, RAMSize);			// Bank0Size

	// NKHWInfo
	const uint32 hw = irp + 0xf00;
	WriteMacInt32(hw + 0x70, 0x486e666f);		// 'Hnfo'
	WriteMacInt32(hw + 0x74, 0x00003035);		// machine key 0x3035
	WriteMacInt32(hw + 0x18, 0xf3040000);		// OpenPICBaseAddr (in the mac-io latch)
	WriteMacInt32(hw + 0x80, 0x00190002);		// VIAIntVect

	// ProductInfo (HWInfo+0x08): a RAM copy of the ROM's UniversalInfo
	// record and of its AddrMap, which the reset code merges
	uint32 rec = 0;
	for (uint32 ofs = 0x14; ofs < 0x30000; ofs += 2)
		if (rom32(ofs) == 0x3fff0400 && (rom32(ofs - 0x14 + 0x58) >> 16) == 0x3035) {
			rec = ofs - 0x14;
			break;
		}
	if (rec) {
		const uint32 pi = irp, am_lo = irp + 0x100;
		const uint32 rom_am = rec + rom32(rec);
		for (uint32 i = 0; i < 0x80; i += 4)
			WriteMacInt32(pi + i, rom32(rec + i));
		for (uint32 i = 0; i < 0x128; i += 4)
			WriteMacInt32(am_lo + i, rom32(rom_am - 0x28 + i));
		WriteMacInt32(pi + 0x00, am_lo + 0x28 - pi);		// link to the AddrMap copy
		WriteMacInt32(pi + 0x28, rom32(rec + 0x28) | 0x04000000);	// ExtValid1: USB present
		WriteMacInt32(pi + 0x24, 0xc301bf06);				// ExtValid0: ADB on Cuda
		WriteMacInt32(hw + 0x08, pi);						// UniversalInfoTableBase
		pk_log("ProductInfo from ROM record %06x, AddrMap %06x\n", rec, rom_am);
	} else
		fprintf(stderr, "NewWorld: UniversalInfo record not found\n");

	// NKProcessorInfo
	static const uint32 procinfo[] = {
		0x000c0000, 0x05f5e100, 0x05f5b704, 0x017d6dc1, 0x00001000, 0x00008000, 0x00008000, 0x00200020,
		0x00000020, 0x00200020, 0x00200020, 0x00080008, 0x00800002, 0x00100000, 0x00100000, 0x00010040,
		0x00400002, 0x00020000, 0x0000001f, 0, 0, 0, 0, 0,
		0x05f5e100, 0x05f5b704, 0x017d6dc1,
	};
	for (size_t i = 0; i < sizeof(procinfo) / sizeof(procinfo[0]); i++)
		WriteMacInt32(kdp + 0xf20 + 4 * i, procinfo[i]);

	// Emulator context block: what InitEmulator reads
	WriteMacInt32(PK_ECB + 0x5c, trap_table());
	WriteMacInt32(PK_ECB + 0x84, emu_code() + PK_ENTRY_OFS);
	WriteMacInt32(PK_ECB + 0x94, edp);
	WriteMacInt32(PK_ECB + 0x9c, dispatch_table());

	// Execute68k() reads the emulator's table and code from here
	WriteMacInt32(kdp + 0x1074, dispatch_table());
	WriteMacInt32(kdp + 0x1078, emu_code());

	// 68k reset vectors, from the ROM's low-memory image
	WriteMacInt32(0, 0x00100000);
	WriteMacInt32(4, ROMBase + (rom32(0x30dff8) - PK_ROM_SHADOW));
}

static uint32 pk_cur_cb = PK_ECB;				// context block that runs
static bool pk_alt_ctx = false;					// an alternate context runs (not the emulator)

uint32 PkStart(powerpc_registers *r)
{
	if (!pk_active)
		return 0;
	if (!unalias_irp())
		return 0;
	if (!map_fixed(PK_MACIO_BASE, PK_MACIO_SIZE, "the mac-io latch"))
		return 0;
	memset(Mac2HostAddr(PK_MACIO_BASE), 0, PK_MACIO_SIZE);
	if (!map_fixed(PK_ROM_SHADOW, ROM_SIZE, "the ROM shadow"))
		return 0;
	memcpy(Mac2HostAddr(PK_ROM_SHADOW), ROMBaseHost, ROM_SIZE);

	forge_kernel_records();

	for (int i = 0; i < 32; i++)
		r->gpr[i] = 0;
	r->gpr[3] = PK_EDP;
	r->gpr[4] = dispatch_table();
	const uint32 entry = emu_code() + PK_ENTRY_OFS;
	r->pc = entry;
	pk_cur_cb = PK_ECB;
	pk_alt_ctx = false;
	pk_log("start: entry %08x, r3 %08x, r4 %08x\n", entry, r->gpr[3], r->gpr[4]);
	return entry;
}


/*
 *  Context blocks
 */

const uint32 PK_MSR = 0xf072;					// what mfmsr reads in our core

static void save_cb(uint32 cb, const powerpc_registers *r, uint32 resume_pc)
{
	for (int n = 0; n < 32; n++)
		WriteMacInt32(cb + 0x104 + 8 * n, r->gpr[n]);
	for (int n = 0; n < 32; n++) {
		WriteMacInt32(cb + 0x200 + 8 * n, (uint32)(r->fpr[n].j >> 32));
		WriteMacInt32(cb + 0x204 + 8 * n, (uint32)r->fpr[n].j);
	}
	WriteMacInt32(cb + 0xa4, PK_MSR);
	WriteMacInt32(cb + 0xd4, r->xer.get());
	WriteMacInt32(cb + 0xdc, r->cr.get());
	WriteMacInt32(cb + 0xec, r->lr);
	WriteMacInt32(cb + 0xf4, r->ctr);
	WriteMacInt32(cb + 0xfc, resume_pc);
}

static void load_cb(uint32 cb, powerpc_registers *r)
{
	for (int n = 0; n < 32; n++)
		r->gpr[n] = ReadMacInt32(cb + 0x104 + 8 * n);
	for (int n = 0; n < 32; n++)
		r->fpr[n].j = ((uint64)ReadMacInt32(cb + 0x200 + 8 * n) << 32) | ReadMacInt32(cb + 0x204 + 8 * n);
	r->xer.set(ReadMacInt32(cb + 0xd4));
	r->cr.set(ReadMacInt32(cb + 0xdc));
	r->lr = ReadMacInt32(cb + 0xec);
	r->ctr = ReadMacInt32(cb + 0xf4);
	r->pc = ReadMacInt32(cb + 0xfc);
}

static void set_cr0(powerpc_registers *r, int32 v)
{
	uint32 f = v < 0 ? 8 : v > 0 ? 4 : 2;
	if (r->xer.get_so())
		f |= 1;
	r->cr.set((r->cr.get() & 0x0fffffff) | (f << 28));
}


/*
 *  Stop with everything needed to find the cause
 */

static void pk_halt(const char *what, powerpc_registers *r)
{
	fprintf(stderr, "NewWorld: pseudo-kernel halt: %s\n", what);
	fprintf(stderr, "  pc %08x lr %08x ctr %08x cr %08x xer %08x  context %s cb %08x\n",
		r->pc, r->lr, r->ctr, r->cr.get(), r->xer.get(), pk_alt_ctx ? "alternate" : "emulator", pk_cur_cb);
	for (int i = 0; i < 32; i += 4)
		fprintf(stderr, "  r%-2d %08x %08x %08x %08x\n", i, r->gpr[i], r->gpr[i + 1], r->gpr[i + 2], r->gpr[i + 3]);
	fprintf(stderr, "  68k pc %08x a7 %08x opcode %08x\n", r->gpr[24], r->gpr[1], r->gpr[27]);
	fflush(stderr);
	pk_log("halt: %s\n", what);
	QuitEmulator();
}


/*
 *  MP services (MPCall N), not there yet
 */

static bool pk_mpcall(powerpc_registers *r, uint32 sel)
{
	(void)r;
	(void)sel;
	return false;
}


/*
 *  KCall trap table
 */

void PkHandleTrap(powerpc_registers *r)
{
	char what[192];
	const uint32 table = trap_table();
	if (r->pc - table > 4 * (PK_TRAP_SLOTS - 1) || (r->pc & 3)) {
		snprintf(what, sizeof(what), "pseudo-kernel call from %08x, outside the trap table", r->pc);
		pk_halt(what, r);
		return;
	}
	const unsigned slot = (r->pc - table) >> 2;
	pk_log("kcall %u lr %08x r3 %08x r4 %08x ctx %s\n", slot, r->lr, r->gpr[3], r->gpr[4], pk_alt_ctx ? "alt" : "emu");

	switch (slot) {
	case 0:		// ReturnFromException
		if (r->gpr[3] == 0 && !pk_alt_ctx) {
			// Resume the emulator at its entry
			r->pc = ReadMacInt32(pk_cur_cb + 0x84);
			r->gpr[3] = ReadMacInt32(pk_cur_cb + 0x94);
			r->gpr[4] = ReadMacInt32(pk_cur_cb + 0x9c);
			return;
		}
		if (r->gpr[3] >= 32 && r->gpr[3] < 256 && pk_alt_ctx) {
			// An alternate context ends with an exception code: back to the emulator
			save_cb(pk_cur_cb, r, r->lr);
			WriteMacInt8(pk_cur_cb, (uint8)r->gpr[3]);
			load_cb(PK_ECB, r);
			pk_cur_cb = PK_ECB;
			pk_alt_ctx = false;
			return;
		}
		break;

	case 1:		// RunAlternateContext (r3 = its context block, r4 = CR mask)
		if (!pk_alt_ctx) {
			if (r->cr.get() & r->gpr[4]) {
				r->pc = r->lr;		// an interrupt is pending: don't switch
				return;
			}
			const uint32 ncb = r->gpr[3];
			save_cb(PK_ECB, r, r->lr);
			WriteMacInt8(PK_ECB, 0);
			WriteMacInt32(ncb + 0x5c, table);
			load_cb(ncb, r);
			pk_cur_cb = ncb;
			pk_alt_ctx = true;
			return;
		}
		break;

	case 3:		// VMDispatch
		switch (r->gpr[3]) {
		case 0x0a:		// a logical address is its physical one
			r->gpr[3] = r->gpr[4];
			r->pc = r->lr;
			return;
		case 0x02:		// VMFinalInit
			r->gpr[3] = 1;
			r->pc = r->lr;
			return;
		case 0x11:		// page cache attributes: nothing to do on the host
		case 0x12:
			r->pc = r->lr;
			return;
		}
		break;

	case 4:		// ResetSystem and friends: return
		r->pc = r->lr;
		return;

	case 8: {	// MPDispatch
		const uint32 lr = r->lr;
		if (pk_mpcall(r, r->gpr[0])) {
			r->pc = lr;
			return;
		}
		snprintf(what, sizeof(what), "KCall 8, MPCall %u (r3 %08x r4 %08x r5 %08x)", r->gpr[0], r->gpr[3], r->gpr[4], r->gpr[5]);
		pk_halt(what, r);
		return;
	}
	}

	snprintf(what, sizeof(what), "KCall %u in the %s context (r3 %08x r4 %08x r5 %08x)",
		slot, pk_alt_ctx ? "alternate" : "emulator", r->gpr[3], r->gpr[4], r->gpr[5]);
	pk_halt(what, r);
}


/*
 *  sc
 */

bool PkHandleSyscall(powerpc_registers *r)
{
	if (!pk_active)
		return false;
	const int32 sel = (int32)r->gpr[0];
	pk_log("sc %d lr %08x r3 %08x\n", sel, r->lr, r->gpr[3]);
	if (sel == -1) {			// "is this the blue task?"
		r->gpr[0] = 0x00010000;
		set_cr0(r, (int32)r->gpr[0]);
		r->pc += 4;
		return true;
	}
	if (sel == -2) {			// the current task's label
		set_cr0(r, 0);
		r->gpr[0] = 0;
		r->pc += 4;
		return true;
	}
	if (sel >= 0 && pk_mpcall(r, (uint32)sel)) {
		r->pc += 4;
		return true;
	}
	char what[160];
	snprintf(what, sizeof(what), "sc %d (r3 %08x r4 %08x r5 %08x)", sel, r->gpr[3], r->gpr[4], r->gpr[5]);
	pk_halt(what, r);
	return true;
}


/*
 *  Interrupts, not there yet
 */

void PkHandleInterrupt(powerpc_registers *r)
{
	// For now only a trace, once a second, of where the guest is
	static unsigned calls = 0;
	if (++calls % 60 == 0) {
		pk_log("tick %u: pc %08x lr %08x ctr %08x r3 %08x 68k pc %08x a7 %08x opcode %08x\n",
			calls / 60, r->pc, r->lr, r->ctr, r->gpr[3], r->gpr[24], r->gpr[1], r->gpr[27]);
		pk_log("  d0-7 %08x %08x %08x %08x %08x %08x %08x %08x\n", r->gpr[8], r->gpr[9], r->gpr[10],
			r->gpr[11], r->gpr[12], r->gpr[13], r->gpr[14], r->gpr[15]);
		pk_log("  a0-6 %08x %08x %08x %08x %08x %08x %08x\n", r->gpr[16], r->gpr[17], r->gpr[18],
			r->gpr[19], r->gpr[20], r->gpr[21], r->gpr[22]);
	}
}
