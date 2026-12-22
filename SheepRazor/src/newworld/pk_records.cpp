/*
 *  pk_records.cpp - the kernel records the NanoKernel would have left for the 68k emulator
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

#include "sysdeps.h"

#include "cpu_emulation.h"
#include "main.h"
#include "pk_internal.h"

// KernelData header (NKPublic.a field names)
static void forge_kernel_data(void)
{
	const uint32 kdp = PK_KDP, edp = PK_EDP;
	WriteMacInt32(kdp + 0x630, ROMBase + PK_CONFIG_INFO);	// PA_ConfigInfo
	WriteMacInt32(kdp + 0x634, edp);						// PA_EmulatorData
	WriteMacInt32(kdp + 0x648, pk_trap_table());			// LA_EmulatorKernelTrapTable
	WriteMacInt32(kdp + 0x654, PK_ECB);						// LA_ECB
	WriteMacInt32(kdp + 0x658, PK_ECB);						// PA_ECB
	WriteMacInt32(kdp + 0x670, pk_rom32(PK_CONFIG_INFO + 0x88));	// TestIntMaskInit
	WriteMacInt32(PK_KDP_POST_INT_MASK, pk_rom32(PK_CONFIG_INFO + 0x90));	// PostIntMaskInit
	WriteMacInt32(PK_KDP_CLEAR_INT_MASK, pk_rom32(PK_CONFIG_INFO + 0x8c));	// ClearIntMaskInit
	WriteMacInt32(PK_KDP_EMU_IPL, edp + pk_rom32(PK_CONFIG_INFO + 0x7c));	// PA_EmulatorIplValue
}

// InfoRecord, at KDP+0xfc0 and IRP+0xfc0, and the NanoKernelInfo it names
static void forge_info_record(void)
{
	const uint32 kdp = PK_KDP, irp = PK_IRP;
	static const uint32 info[][2] = {
		{0xfc0, 0x68ffefc0},	// InfoRecord
		{0xfd0, 0x5fffef00},	// NKHWInfo (IRP+0xf00)
		{0xfd4, 0x010800c0},
		{0xfd8, 0x68ffef20},	// NKProcessorInfo (KDP+0xf20)
		{0xfdc, 0x011200a0},
		{0xfe0, 0x68ffedc0},	// NKNanoKernelInfo (KDP+0xdc0)
		{0xfe4, 0},				// version and size, below
		{0xff0, 0x5fffedc0},	// NKSystemInfo (IRP+0xdc0)
		{0xff4, 0x01070140},
		{0xff8, 0x68ffef20},	// NKProcessorInfo again
		{0xffc, 0x011200a0},
	};
	for (size_t i = 0; i < sizeof(info) / sizeof(info[0]); i++) {
		const uint32 v = info[i][0] == 0xfe4 ? pk_nk_version_and_size() : info[i][1];
		WriteMacInt32(kdp + info[i][0], v);
		WriteMacInt32(irp + info[i][0], v);
	}

	// NanoKernelInfo: the blue process and task, MPLibrary reads them
	WriteMacInt32(kdp + 0xec0, PK_PROCESS);		// blueProcessID
	WriteMacInt32(kdp + 0xec4, PK_BLUE);		// blueTaskID
	WriteMacInt32(kdp + 0xec8, PK_PAGE_QUEUE);	// pageQueueID
	WriteMacInt32(kdp + 0xecc, 2);				// TaskCount
}

// NKSystemInfo: one bank, all of RAM
static void forge_system_info(void)
{
	const uint32 si = PK_IRP + 0xdc0;
	WriteMacInt32(si + 0x00, RAMSize);			// PhysicalMemorySize
	WriteMacInt32(si + 0x04, RAMSize);			// UsableMemorySize
	WriteMacInt32(si + 0x08, RAMSize);			// LogicalMemorySize
	WriteMacInt32(si + 0x30, RAMBase);			// Bank0Start
	WriteMacInt32(si + 0x34, RAMSize);			// Bank0Size
}

// The offset in the ROM of its UniversalInfo record for machine 0x3035, or 0
static uint32 find_universal_info(void)
{
	for (uint32 ofs = 0x14; ofs < 0x30000; ofs += 2)
		if (pk_rom32(ofs) == 0x3fff0400 && (pk_rom32(ofs - 0x14 + 0x58) >> 16) == 0x3035)
			return ofs - 0x14;
	return 0;
}

// NKHWInfo, and ProductInfo (HWInfo+0x08): a RAM copy of the ROM's
// UniversalInfo record and of its AddrMap, which the reset code merges
static void forge_hw_info(void)
{
	const uint32 irp = PK_IRP;
	const uint32 hw = irp + 0xf00;
	WriteMacInt32(hw + 0x70, 0x486e666f);		// 'Hnfo'
	WriteMacInt32(hw + 0x74, 0x00003035);		// machine key 0x3035
	WriteMacInt32(hw + 0x18, 0xf3040000);		// OpenPICBaseAddr (in the mac-io latch)
	WriteMacInt32(hw + 0x80, 0x00190002);		// VIAIntVect

	const uint32 rec = find_universal_info();
	if (rec == 0) {
		fprintf(stderr, "NewWorld: UniversalInfo record not found\n");
		return;
	}
	const uint32 pi = irp, am_lo = irp + 0x100;
	const uint32 rom_am = rec + pk_rom32(rec);
	for (uint32 i = 0; i < 0x80; i += 4)
		WriteMacInt32(pi + i, pk_rom32(rec + i));
	for (uint32 i = 0; i < 0x128; i += 4)
		WriteMacInt32(am_lo + i, pk_rom32(rom_am - 0x28 + i));
	WriteMacInt32(pi + 0x00, am_lo + 0x28 - pi);		// link to the AddrMap copy
	WriteMacInt32(pi + 0x28, pk_rom32(rec + 0x28) | 0x04000000);	// ExtValid1: USB present
	WriteMacInt32(pi + 0x24, 0xc301bf06);				// ExtValid0: ADB on Cuda
	WriteMacInt32(hw + 0x08, pi);						// UniversalInfoTableBase
	pk_log("ProductInfo from ROM record %06x, AddrMap %06x\n", rec, rom_am);
}

// NKProcessorInfo
static void forge_processor_info(void)
{
	static const uint32 procinfo[] = {
		0x000c0000, 0x05f5e100, 0x05f5b704, 0x017d6dc1, 0x00001000, 0x00008000, 0x00008000, 0x00200020,
		0x00000020, 0x00200020, 0x00200020, 0x00080008, 0x00800002, 0x00100000, 0x00100000, 0x00010040,
		0x00400002, 0x00020000, 0x0000001f, 0, 0, 0, 0, 0,
		0x05f5e100, 0x05f5b704, 0x017d6dc1,
	};
	// The timebase entries (3, the timebase-frequency at KDP+0xf6c which is
	// entry 19, and 26) must be the rate the mftb value really ticks at,
	// TimebaseSpeed (main.cpp writes the same to KDP+0xf6c before this).
	// Entry 19 was 0 here, which overwrote that write; entry 3 said 24,997,313.
	uint32 pinfo[sizeof(procinfo) / sizeof(procinfo[0])];
	memcpy(pinfo, procinfo, sizeof(pinfo));
	pinfo[3] = pinfo[19] = pinfo[26] = TimebaseSpeed;
	for (size_t i = 0; i < sizeof(pinfo) / sizeof(pinfo[0]); i++)
		WriteMacInt32(PK_KDP + 0xf20 + 4 * i, pinfo[i]);
}

// The emulator's context block and where its code is
static void forge_emulator_context(void)
{
	// What InitEmulator reads
	WriteMacInt32(PK_ECB + 0x5c, pk_trap_table());
	WriteMacInt32(PK_ECB + 0x84, pk_emu_code() + PK_ENTRY_OFS);
	WriteMacInt32(PK_ECB + 0x94, PK_EDP);
	WriteMacInt32(PK_ECB + 0x9c, pk_dispatch_table());

	// Execute68k() reads the emulator's table and code from here
	WriteMacInt32(PK_KDP + 0x1074, pk_dispatch_table());
	WriteMacInt32(PK_KDP + 0x1078, pk_emu_code());
}

// Low memory, from ConfigInfo's list of (address, value) pairs that
// ends with address 0. It starts at +0xff4 in 9.2.x, with only the
// 68k reset pc in it, and at +0xfd4 in 9.1. Values in the ROM's
// physical range are moved to where the ROM is here.
static void forge_low_memory(void)
{
	WriteMacInt32(0, 0x00100000);
	for (uint32 a = PK_CONFIG_INFO + pk_rom32(PK_CONFIG_INFO + 0xb0); a + 8 <= PK_CONFIG_INFO + 0x1000; a += 8) {
		const uint32 addr = pk_rom32(a);
		uint32 val = pk_rom32(a + 4);
		if (addr == 0)
			break;
		if (val - PK_ROM_SHADOW < ROM_SIZE)
			val = ROMBase + (val - PK_ROM_SHADOW);
		pk_log("low memory %04x = %08x\n", addr, val);
		WriteMacInt32(addr, val);
	}
}

void pk_forge_kernel_records(void)
{
	Mac_memset(PK_KDP, 0, KERNEL_AREA_SIZE);
	Mac_memset(PK_IRP, 0, KERNEL_AREA_SIZE);
	forge_kernel_data();
	forge_info_record();
	forge_system_info();
	forge_hw_info();
	forge_processor_info();
	forge_emulator_context();
	forge_low_memory();
}
