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
#include <map>
#include <deque>
#include <thread>
#include <chrono>

#include "cpu_emulation.h"
#include "main.h"
#include "emul_op.h"
#include "thunks.h"
#include "vm_alloc.h"
#include "cpu/ppc/ppc-registers.hpp"
#include "pseudo_kernel.h"
#include "pk_wait.h"
#include "pk_tick.h"


// Fixed addresses, as ConfigInfo of the 9.1-9.2.2 ROMs names them
const uint32 PK_KDP = 0x68ffe000;				// KernelData (ConfigInfo+0xa0)
const uint32 PK_EDP = 0x68fff000;				// EmulatorData (ConfigInfo+0xa4)
const uint32 PK_IRP = 0x5fffe000;				// InfoRecord page (ConfigInfo+0x9c)
const uint32 PK_ECB = PK_EDP + 0x100;			// emulator context block (ConfigInfo+0x78)

// Offsets in the decoded ROM
const uint32 PK_CONFIG_INFO = 0x30d000;
const uint32 PK_NK_START = 0x310000;			// NanoKernel code
const uint32 PK_EMU_CODE_OFS = 0x360000;		// emulator code, run from the copy at ROMBase+0x460000
const uint32 PK_ENTRY_OFS = 0xe8b0;				// emulator entry, from emulator code
const uint32 PK_TRAP_OFS = 0xe8c0;				// KCall trap table, from emulator code
const int PK_TRAP_SLOTS = 17;					// at most; 16 in 9.1
static int pk_trap_slots = PK_TRAP_SLOTS;

// Devices the reset code writes but needs no answer from
const uint32 PK_MACIO_BASE = 0xf3000000;
const uint32 PK_MACIO_SIZE = 0x80000;
const uint32 PK_ROM_SHADOW = 0xffc00000;		// the ROM's physical address

static bool pk_active = false;

uint32 PkRomShadowBase = 0, PkRomShadowSize = 0;
static uint32 pk_nk_version = 0x02280160;	// NanoKernelInfo version and size, from the ROM
static uint32 pk_tick_task;					// the ROM's 60 Hz Time Manager task (tmAddr)
static uint64 pk_tick_due;					// when the task is next due (GetTicks_usec; 0: never primed)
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

// KCalls and sc -1 come thousands of times a second once the 68k side
// runs; the trace keeps the first ones and then only the samples.
static bool pk_log_call(void)
{
	static unsigned n = 0;
	if (pk_log_file == NULL && n > 0)
		return false;
	if (++n == 200000)
		pk_log("(further KCalls and sc -1 calls are not logged)\n");
	return n < 200000;
}


/*
 *  Detection: ConfigInfo of the 9.1-9.2.2 ROMs (NanoKernel v02.21-v02.28)
 */

bool PkDetect(void)
{
	const uint32 c = PK_CONFIG_INFO;
	pk_active = rom32(c + 0x78) == 0x100 && rom32(c + 0x7c) == 0x70
		&& rom32(c + 0x80) == PK_ENTRY_OFS && rom32(c + 0x84) == PK_TRAP_OFS
		&& rom32(c + 0xa0) == PK_KDP && rom32(c + 0xa4) == PK_EDP;
	if (!pk_active)
		return false;

	// The ROM's own NanoKernel stores its version and the size of its
	// NanoKernelInfo with li r12,X; sth r12,0xfe4(r1) and 0xfe6(r1):
	// v02.28 in 9.2.2, v02.24 in 9.2.1, v02.21 in 9.1. MPLibrary reads
	// them back, so the PK reports the ROM's values.
	uint32 version = 0, size = 0;
	for (uint32 a = PK_NK_START; a < PK_NK_START + 0x8000 && !(version && size); a += 4) {
		const uint32 li = rom32(a), sth = rom32(a + 4);
		if ((li & 0xffff0000) == 0x39800000 && sth == 0xb1810fe4)
			version = li & 0xffff;
		if ((li & 0xffff0000) == 0x39800000 && sth == 0xb1810fe6)
			size = li & 0xffff;
	}
	if (version && size)
		pk_nk_version = version << 16 | size;
	fprintf(stderr, "NewWorld: NanoKernel v%02x.%02x ROM; the host pseudo-kernel stands in for it\n",
		pk_nk_version >> 24, (pk_nk_version >> 16) & 0xff);
	return pk_active;
}

// The ROM's NanoKernel version in the high 16 bits (0x0228 is v02.28, 9.2.2)
uint32 PkNanoKernelVersion(void)
{
	return pk_nk_version >> 16;
}

bool PkActive(void)
{
	return pk_active;
}


/*
 *  ROM patches of our own (called by PatchROM before it copies the
 *  emulator to ROMBase+0x400000)
 */

// The offset of the first copy of data in ROM[start, end), or 0
static uint32 find_rom(uint32 start, uint32 end, const uint8 *data, uint32 len)
{
	for (uint32 ofs = start; ofs + len <= end; ofs++)
		if (memcmp(ROMBaseHost + ofs, data, len) == 0)
			return ofs;
	return 0;
}

bool PkPatchROM(void)
{
	// The KCall trap table: twi 31,r31,N in every slot, 17 slots in
	// 9.2.x and 16 in 9.1
	uint32 *tp = (uint32 *)(ROMBaseHost + PK_EMU_CODE_OFS + PK_TRAP_OFS);
	pk_trap_slots = 0;
	while (pk_trap_slots < PK_TRAP_SLOTS && (ntohl(tp[pk_trap_slots]) & 0xffffffe0) == 0x0fff0000)
		pk_trap_slots++;
	if (pk_trap_slots < 16) {
		fprintf(stderr, "NewWorld: KCall slot %d holds %08x, not a twi\n", pk_trap_slots, ntohl(tp[pk_trap_slots]));
		return false;
	}
	for (int i = 0; i < pk_trap_slots; i++)
		tp[i] = htonl(NativeOpcode(NATIVE_PK_CALL));

	// The emulator finds its code and opcode table through ConfigInfo
	uint32 *cp = (uint32 *)(ROMBaseHost + PK_CONFIG_INFO);
	cp[0xa8 >> 2] = htonl(dispatch_table());
	cp[0xac >> 2] = htonl(emu_code());

	// Cuda send primitive (a0 = packet): it polls VIA1 with no timeout.
	// Answer every request with noErr and no transfer, as the classic
	// Egret patch does.
	// (0x9bfa in 9.2.2, 0x9b2a in 9.2.1, 0xa85a in 9.1)
	static const uint8 cuda_dat[] = {0x61, 0x00, 0x00, 0xe6, 0x66, 0x00, 0x00, 0xde};
	uint32 cuda = find_rom(0x9000, 0xb000, cuda_dat, sizeof(cuda_dat));
	if (cuda) {
		uint16 *wp = (uint16 *)(ROMBaseHost + cuda);
		wp[0] = htons(0x7000);			// moveq #0,d0
		wp[1] = htons(0x4e75);			// rts
	} else
		fprintf(stderr, "NewWorld: Cuda send primitive not found, left alone\n");

	// PRAM byte read and write: our XPRAM image
	static const uint8 pram_rd_dat[] = {0x2f, 0x00, 0x02, 0x81, 0x00, 0x00, 0x00, 0xff};
	static const uint8 pram_wr_dat[] = {0x2f, 0x00, 0x02, 0x82, 0x00, 0x00, 0x00, 0xff};
	// (0x76bc in 9.2.2, 0x75fc in 9.2.1, 0x80c0 in 9.1; the write 24 bytes on)
	uint32 pram = find_rom(0x7000, 0x9000, pram_rd_dat, sizeof(pram_rd_dat));
	if (pram && memcmp(ROMBaseHost + pram + 0x18, pram_wr_dat, sizeof(pram_wr_dat)) == 0) {
		uint16 *wp = (uint16 *)(ROMBaseHost + pram);
		wp[0] = htons(M68K_EMUL_OP_XPRAM2);
		wp[1] = htons(0x4ed3);			// jmp (a3)
		wp = (uint16 *)(ROMBaseHost + pram + 0x18);
		wp[0] = htons(M68K_EMUL_OP_XPRAM3);
		wp[1] = htons(0x4ed3);			// jmp (a3)
	} else
		fprintf(stderr, "NewWorld: PRAM routines not found, left alone\n");

	// The ROM's 60 Hz Time Manager task, just before the 60 Hz handler
	// that EMUL_OP_IRQ patches: it primes itself again for 16626 us and
	// joins that handler at its Ticks increment
	// (0xbbb8 in 9.2.2; the same code at 0x117f8 in the 9.0.4 machines' ROM)
	static const uint8 tick_task_dat[] = {0x20, 0x49, 0x20, 0x3c, 0xff, 0xff, 0xbf, 0x0e, 0x22, 0x78, 0x05, 0x68, 0x4e, 0x91, 0x60, 0x08};
	const uint32 tick = find_rom(0xa000, 0x20000, tick_task_dat, sizeof(tick_task_dat));
	pk_tick_task = tick ? ROMBase + tick : 0;
	if (!tick)
		fprintf(stderr, "NewWorld: 60 Hz Time Manager task not found\n");

	return true;
}

// These ROMs run the 60 Hz handler (Ticks, VBL tasks, the cursor) from a
// Time Manager task when $0DD4 bit 6 is set, as it is on the NewWorld
// machines, and else from the VIA's 60 Hz interrupt. EMUL_OP_IRQ runs it
// from our host tick, so with the task installed it ran twice: Ticks
// rose about 118 times a second at boot. While the task is due, EMUL_OP_IRQ
// leaves the handler to it; once it is PK_TICK_GRACE_US late, the host
// tick takes the handler back (see pk_tick.h).
//
// The task primes itself as it runs, for `us` in the Time Manager's units
// (see pk_tick_delay_us), so it is due again that long after now. Counting
// from the run rather than the schedule errs late by the run's lateness:
// the hold then lasts that much longer when the task stops, and never ends
// before the task's run when it runs.
void PkNotePrimeTime(uint32 tm, int32 us)
{
	if (pk_tick_task && tm && ReadMacInt32(tm + 6) == pk_tick_task) {	// tmAddr
		const uint64 now = GetTicks_usec();
		// Scheduled from the last due time, a late task would run its
		// missed ticks back to back (Ticks counts each): reschedule it from now
		if (pk_tick_late(now, pk_tick_due, PK_TICK_GRACE_US))
			WriteMacInt32(tm + 14, 0);			// tmWakeUp
		pk_tick_due = now + pk_tick_delay_us(us);
	}
}

bool PkTickTaskRuns(void)
{
	return pk_tick_holds(GetTicks_usec(), pk_tick_due, PK_TICK_GRACE_US);
}


/*
 *  Kernel state
 */

#ifdef _WIN32
// Windows: the mac-io latch and the ROM shadow have fixed places, and
// whatever is allocated first gets them. The platform's main reserves both
// (address space only) before it allocates anything else, and map_fixed
// commits the pages when a NewWorld ROM runs.
// On 64-bit Windows guest memory is one block of 1.5 GB (MEM_BULK) that
// vm_init() places, and both areas lie past its end: at their guest
// addresses from the block's start all the same, beyond 4 GB in the
// host's address space, so that every memory access reaches them as it
// reaches RAM. vm_init() is told of them here; it places the block where
// they are free and reserves them with it.
static const uint32 pk_reserve_addr[2] = { PK_MACIO_BASE, PK_ROM_SHADOW };
static const uint32 pk_reserve_size[2] = { PK_MACIO_SIZE, ROM_SIZE };
static bool pk_reserve_held[2];

void PkReserveAreas(void)
{
	for (int i = 0; i < 2; i++) {
#ifdef MEM_BULK
		extern void vm_bulk_also(uintptr guest_addr, size_t size);
		vm_bulk_also(pk_reserve_addr[i], pk_reserve_size[i]);
		pk_reserve_held[i] = true;		// map_fixed finds out
#else
		pk_reserve_held[i] = VirtualAlloc(Mac2HostAddr(pk_reserve_addr[i]), pk_reserve_size[i], MEM_RESERVE, PAGE_NOACCESS) != NULL;
#endif
	}
}
#else
void PkReserveAreas(void)
{
}
#endif

static bool map_fixed(uint32 addr, uint32 size, const char *what)
{
#ifdef _WIN32
	for (int i = 0; i < 2; i++)
		if (pk_reserve_held[i] && addr == pk_reserve_addr[i] && size <= pk_reserve_size[i]
			&& VirtualAlloc(Mac2HostAddr(addr), size, MEM_COMMIT, PAGE_READWRITE))
			return true;
#endif
#if defined(_WIN32) && defined(MEM_BULK)
	// Past the end of the block, where vm_acquire_fixed has nothing to give
	const bool failed = VirtualAlloc(Mac2HostAddr(addr), size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) == NULL;
#else
	const bool failed = vm_acquire_fixed(Mac2HostAddr(addr), size) < 0;
#endif
	if (failed) {
		fprintf(stderr, "NewWorld: cannot map %s at %08x (%08x bytes)\n", what, addr, size);
#ifdef _WIN32
		// What holds the place: the host address, and the module if it is one
		MEMORY_BASIC_INFORMATION mbi;
		if (VirtualQuery(Mac2HostAddr(addr), &mbi, sizeof(mbi))) {
			char name[MAX_PATH] = "";
			if (mbi.Type == MEM_IMAGE)
				GetModuleFileNameA((HMODULE)mbi.AllocationBase, name, sizeof(name));
			fprintf(stderr, "NewWorld: host %p is in an allocation at %p (state %lx, type %lx) %s\n", (void *)Mac2HostAddr(addr),
				mbi.AllocationBase, (unsigned long)mbi.State, (unsigned long)mbi.Type, name);
		}
#endif
		return false;
	}
	return true;
}

// The InfoRecord page shares one shm segment with KernelData; here the
// two must be separate (NKSystemInfo at IRP+0xdc0 would overlay
// NanoKernelInfo at KDP+0xdc0).
static bool unalias_irp(void)
{
#ifdef MEM_BULK
	// Both kernel pages are one array there, in every memory access
	// (vm.hpp) and in the JIT's templates; the second one moves to an
	// array of its own
	static uint8 irp_page[KERNEL_AREA_SIZE];
	extern uint8 *volatile gKernelData2;
	memset(irp_page, 0, sizeof(irp_page));
	gKernelData2 = irp_page;
	return true;
#elif defined(_WIN32)
	// Windows: two views of one section, each from an allocation boundary
	// (64 KB) and a whole number of them long (kernel_data_init in
	// main_windows.cpp). The second view gives way to memory of its own.
	SYSTEM_INFO si;
	GetSystemInfo(&si);
	const uint32 gran = si.dwAllocationGranularity;
	const uint32 base = PK_IRP & -gran;
	const uint32 size = (KERNEL_AREA_SIZE + gran - 1) & -gran;
	if (!UnmapViewOfFile(Mac2HostAddr(base))) {
		fprintf(stderr, "NewWorld: cannot unmap the second kernel page: error %lu\n", (unsigned long)GetLastError());
		return false;
	}
	if (!map_fixed(base, size, "the InfoRecord page"))
		return false;
	memset(Mac2HostAddr(base), 0, size);
	return true;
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
		{0xfe4, 0},				// version and size, below
		{0xff0, 0x5fffedc0},	// NKSystemInfo (IRP+0xdc0)
		{0xff4, 0x01070140},
		{0xff8, 0x68ffef20},	// NKProcessorInfo again
		{0xffc, 0x011200a0},
	};
	for (size_t i = 0; i < sizeof(info) / sizeof(info[0]); i++) {
		const uint32 v = info[i][0] == 0xfe4 ? pk_nk_version : info[i][1];
		WriteMacInt32(kdp + info[i][0], v);
		WriteMacInt32(irp + info[i][0], v);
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
	// The timebase entries (3, the timebase-frequency at KDP+0xf6c which is
	// entry 19, and 26) must be the rate the mftb value really ticks at,
	// TimebaseSpeed (main.cpp writes the same to KDP+0xf6c before this).
	// Entry 19 was 0 here, which overwrote that write; entry 3 said 24,997,313.
	uint32 pinfo[sizeof(procinfo) / sizeof(procinfo[0])];
	memcpy(pinfo, procinfo, sizeof(pinfo));
	pinfo[3] = pinfo[19] = pinfo[26] = TimebaseSpeed;
	for (size_t i = 0; i < sizeof(pinfo) / sizeof(pinfo[0]); i++)
		WriteMacInt32(kdp + 0xf20 + 4 * i, pinfo[i]);

	// Emulator context block: what InitEmulator reads
	WriteMacInt32(PK_ECB + 0x5c, trap_table());
	WriteMacInt32(PK_ECB + 0x84, emu_code() + PK_ENTRY_OFS);
	WriteMacInt32(PK_ECB + 0x94, edp);
	WriteMacInt32(PK_ECB + 0x9c, dispatch_table());

	// Execute68k() reads the emulator's table and code from here
	WriteMacInt32(kdp + 0x1074, dispatch_table());
	WriteMacInt32(kdp + 0x1078, emu_code());

	// Low memory, from ConfigInfo's list of (address, value) pairs that
	// ends with address 0. It starts at +0xff4 in 9.2.x, with only the
	// 68k reset pc in it, and at +0xfd4 in 9.1. Values in the ROM's
	// physical range are moved to where the ROM is here.
	WriteMacInt32(0, 0x00100000);
	for (uint32 a = PK_CONFIG_INFO + rom32(PK_CONFIG_INFO + 0xb0); a + 8 <= PK_CONFIG_INFO + 0x1000; a += 8) {
		const uint32 addr = rom32(a);
		uint32 val = rom32(a + 4);
		if (addr == 0)
			break;
		if (val - PK_ROM_SHADOW < ROM_SIZE)
			val = ROMBase + (val - PK_ROM_SHADOW);
		pk_log("low memory %04x = %08x\n", addr, val);
		WriteMacInt32(addr, val);
	}
}

static uint32 pk_cur_cb = PK_ECB;				// context block that runs
static bool pk_alt_ctx = false;					// an alternate context runs (not the emulator)
static uint32 pk_alt_mask;						// CR bits that end it (RunAlternateContext r4)
static void mp_reset(void);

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
	PkRomShadowBase = PK_ROM_SHADOW;
	PkRomShadowSize = ROM_SIZE;

	forge_kernel_records();

	for (int i = 0; i < 32; i++)
		r->gpr[i] = 0;
	r->gpr[3] = PK_EDP;
	r->gpr[4] = dispatch_table();
	const uint32 entry = emu_code() + PK_ENTRY_OFS;
	r->pc = entry;
	pk_cur_cb = PK_ECB;
	pk_alt_ctx = false;
	mp_reset();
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
 *  MP services (sc N, or KCall 8 with N in r0)
 *
 *  One CPU. The blue task is the emulator with its native code; MP tasks
 *  are coroutines on the CPU thread, each running until it waits, delays
 *  or yields. Blue is never given an object while it waits: a wait it
 *  cannot meet at once returns kMPTimeoutErr (duration 0) or
 *  kMPBlueBlockingErr, and blue asks again. Arguments and results are in
 *  r3-r10 as the NanoKernel's handlers use them.
 *
 *  Waiting and waking. Everything below runs on the emulation thread
 *  alone: the MP calls, the tasks, the timers and every post to an object.
 *  So "is there something to do?" and "sleep" cannot be split by a post.
 *  The one thing that comes from other threads is a host interrupt
 *  (SetInterruptFlag, then TriggerInterrupt, which calls PkKick), and
 *  PkSleeper keeps a kick that comes before the sleep (pk_wait.h).
 *
 *  schedule() is the idle loop. With no task ready it sleeps until the
 *  first of: a kick; the end of blue's delay or wait; the next armed
 *  timer; the end of the next task's wait or delay. It polls nothing.
 *
 *  MP tasks that wait are in pk_waits, per object, the longest waiting
 *  first; a post wakes that one. Blue watches (pk_watch): the first time
 *  since it last slept that an object has nothing for it, it is answered
 *  at once, as the NanoKernel answers; asked again with nothing changed in
 *  between, it sleeps until one of the objects it asked for has something
 *  (or is deleted), an interrupt comes, or the caller's time is up. Then
 *  it gets the same answer as before and asks again. The answer at once
 *  the first time matters: the system's idle loop asks for two objects in
 *  turn, and sleeping at each one held everything an interrupt brought
 *  until the next interrupt.
 */

enum {
	kMPNoCpuPluginErr = -29286,
	kMPBlueBlockingErr = -29293,
	kMPDeletedErr = -29295,
	kMPTimeoutErr = -29296,
	kMPInsufficientResourcesErr = -29298,
	kMPInvalidIDErr = -29299,
	kParamErrMP = -50
};

// MPOpaqueIDClass values; MPGetNextID takes them from the guest
enum { ID_PROCESS = 1, ID_TASK = 2, ID_TIMER = 3, ID_QUEUE = 4, ID_SEMAPHORE = 5,
	ID_CRITICAL = 6, ID_ADDRSPACE = 8, ID_EVENT = 9, ID_AREA = 11, ID_NOTIFY = 12 };

// Objects that exist before the system starts
const uint32 PK_PROCESS = 0x00000001;
const uint32 PK_BLUE = 0x00050001;
const uint32 PK_PAGE_QUEUE = 0x00040001;
const uint32 PK_RAM_AREA = 0x000a0001;
const uint32 PK_CPU = 0x00020001;

struct PkMsg { uint32 w[3]; };

// One kernel object. Per class:
//   PROCESS:   a = 2 once terminated
//   TASK:      a = its process, d = its label (MPCall 63, sc -2)
//   SEMAPHORE: a = maximum, b = value
//   CRITICAL:  a = depth, b = owner task, c = owner key
//   QUEUE:     msgs, a = reserve
//   EVENT:     a = pending flags, b = 0x10 | SWI level (MPCall 54)
//   AREA:      a = base, b = length, c = PTE config, d = backing provider
//   TIMER:     the t* fields
struct PkObj {
	int cls;
	uint32 owner;
	uint32 a, b, c, d;
	uint32 tq, tmsg[3], tsem, tev, tflags;
	bool keep;
	uint64 due, armed;
	std::deque<PkMsg> msgs;
};

struct PkRegs {
	uint32 gpr[32];
	uint64 fpr[32];
	powerpc_vr vr[32];
	uint32 cr, xer, vscr, vrsave, fpscr, lr, ctr, pc;
};

enum PkTaskState { T_CREATED, T_READY, T_RUNNING, T_WAITING, T_DELAYED };

struct PkTask {
	uint32 id;
	PkTaskState state;		// T_WAITING: it is in pk_waits, with what it waits on
	PkRegs regs;
	uint64 wait_due;		// T_DELAYED: when the delay ends (timebase)
	uint32 entry, toc, r12, lr0, term_q;
};

const uint64 PK_NEVER = ~(uint64)0;		// pk_blue_due: no time ends blue's sleep

static std::map<uint32, PkObj> pk_objs;
static std::map<uint32, PkTask> pk_tasks;
static uint32 pk_next_index;
static uint32 pk_cur = PK_BLUE;			// task whose registers are live
static PkRegs pk_blue_regs;				// blue's, while an MP task runs
static PkWaitTable pk_waits;			// the MP tasks that wait, per object
static PkBlueWatch pk_watch;			// objects that had nothing for blue since it last slept
static PkSleeper pk_sleeper;			// the emulation thread's sleep in schedule()
static uint64 pk_blue_due;				// blue's delay or wait ends (timebase), or PK_NEVER
static bool pk_blue_wake;				// an interrupt was posted for the emulator while blue slept
static bool pk_kicked;					// a kick ended a sleep and blue has not run since
static uint32 pk_blue_pid = PK_PROCESS;
static uint32 pk_last_run;
static uint32 pk_swi_cr;				// interrupt CR bits for the emulator
static unsigned long pk_mp_calls;

static void regs_save(PkRegs &s, const powerpc_registers *r, uint32 pc)
{
	memcpy(s.gpr, r->gpr, sizeof(s.gpr));
	for (int n = 0; n < 32; n++) {
		s.fpr[n] = r->fpr[n].j;
		s.vr[n] = r->vr[n];
	}
	s.cr = r->cr.get();
	s.xer = r->xer.get();
	s.vscr = r->vscr.get();
	s.vrsave = r->vrsave;
	s.fpscr = r->fpscr;
	s.lr = r->lr;
	s.ctr = r->ctr;
	s.pc = pc;
}

static void regs_load(const PkRegs &s, powerpc_registers *r)
{
	memcpy(r->gpr, s.gpr, sizeof(s.gpr));
	for (int n = 0; n < 32; n++) {
		r->fpr[n].j = s.fpr[n];
		r->vr[n] = s.vr[n];
	}
	r->cr.set(s.cr);
	r->xer.set(s.xer);
	r->vscr.set(s.vscr);
	r->vrsave = s.vrsave;
	r->fpscr = s.fpscr;
	r->lr = s.lr;
	r->ctr = s.ctr;
	r->pc = s.pc;
}

static void mp_reset(void)
{
	pk_objs.clear();
	pk_tasks.clear();
	pk_next_index = 0x1a;
	pk_cur = PK_BLUE;
	pk_waits.clear();
	pk_watch.clear();
	pk_blue_due = 0;
	pk_blue_wake = false;
	pk_kicked = false;
	pk_blue_pid = PK_PROCESS;
	pk_last_run = 0;
	pk_swi_cr = 0;
	pk_mp_calls = 0;

	PkObj o = PkObj();
	o.cls = ID_PROCESS; o.owner = PK_PROCESS;
	pk_objs[PK_PROCESS] = o;
	o = PkObj();
	o.cls = ID_TASK; o.owner = PK_PROCESS; o.a = PK_PROCESS;
	pk_objs[PK_BLUE] = o;
	o = PkObj();
	o.cls = ID_AREA; o.owner = PK_PROCESS;
	pk_objs[PK_RAM_AREA] = o;
	o = PkObj();
	o.cls = ID_QUEUE; o.owner = PK_PROCESS;
	pk_objs[PK_PAGE_QUEUE] = o;
}

static uint32 cur_process(void)
{
	if (pk_cur == PK_BLUE)
		return pk_blue_pid;
	std::map<uint32, PkObj>::const_iterator it = pk_objs.find(pk_cur);
	return it != pk_objs.end() ? it->second.a : PK_PROCESS;
}

static uint32 make_id(int cls)
{
	PkObj o = PkObj();
	o.cls = cls;
	o.owner = cur_process();
	// The index is 16 bits and never reused, so after 65536 objects it wraps:
	// skip the IDs that are still in use, or the new object replaces a live one
	uint32 id;
	for (unsigned tries = 0; tries < 0x10000; tries++) {
		id = (pk_next_index++ << 16) | 1;
		if (!pk_objs.count(id))
			break;
	}
	pk_objs[id] = o;
	return id;
}

static PkObj *lookup(uint32 id, int cls)
{
	std::map<uint32, PkObj>::iterator it = pk_objs.find(id);
	return (it == pk_objs.end() || it->second.cls != cls) ? NULL : &it->second;
}

// Duration: 0x7fffffff for ever, > 0 milliseconds, < 0 minus microseconds
static uint64 duration_due(uint32 dur)
{
	if (dur == 0x7fffffff)
		return 0;
	const int32 d = (int32)dur;
	const uint64 tps = TimebaseSpeed > 0 ? (uint64)TimebaseSpeed : 25000000;
	const uint64 ticks = d >= 0 ? (uint64)d * tps / 1000 : (uint64)(-(int64)d) * tps / 1000000;
	return GuestTimebase() + (ticks ? ticks : 1);
}

// The longest-waiting task of the object, NULL for none
static PkTask *first_waiter(uint32 id)
{
	for (;;) {
		const uint32 tid = pk_waits.first(id);
		if (tid == 0)
			return NULL;
		std::map<uint32, PkTask>::iterator it = pk_tasks.find(tid);
		if (it != pk_tasks.end())
			return &it->second;
		pk_waits.remove(tid);		// a task that is gone; MPTerminateTask removes them
	}
}

// The task's wait or delay is over, for whatever reason
static void make_ready(PkTask *t, uint32 r3)
{
	pk_waits.remove(t->id);
	t->regs.gpr[3] = r3;
	t->state = T_READY;
	t->wait_due = 0;
}

static void make_ready_id(uint32 tid, uint32 r3)
{
	std::map<uint32, PkTask>::iterator it = pk_tasks.find(tid);
	if (it != pk_tasks.end())
		make_ready(&it->second, r3);
}

static void queue_notify(uint32 qid, PkObj *q, const PkMsg &m)
{
	if (PkTask *t = first_waiter(qid)) {
		t->regs.gpr[4] = m.w[0];
		t->regs.gpr[5] = m.w[1];
		t->regs.gpr[6] = m.w[2];
		make_ready(t, 0);
		return;
	}
	q->msgs.push_back(m);
}

static void sem_signal(uint32 sid, PkObj *s)
{
	if (first_waiter(sid)) {
		make_ready(first_waiter(sid), 0);
		return;
	}
	if (s->b < s->a)
		s->b++;
}

// Would blue's wait on the object be met now? Also true once the object is
// gone, so that blue asks again and gets its error. This is what a post
// leaves behind when no MP task took it, so blue's sleep tests it and
// needs no word from each place that posts.
static bool obj_has_something(uint32 id)
{
	std::map<uint32, PkObj>::const_iterator it = pk_objs.find(id);
	if (it == pk_objs.end())
		return true;
	const PkObj &o = it->second;
	switch (o.cls) {
	case ID_QUEUE:		return !o.msgs.empty();
	case ID_SEMAPHORE:	return (int32)o.b > 0;
	case ID_EVENT:		return o.a != 0;
	case ID_CRITICAL:	return o.a == 0;
	}
	return true;
}

static bool watch_has_something(void)
{
	for (int i = 0; i < pk_watch.count(); i++)
		if (obj_has_something(pk_watch.at(i)))
			return true;
	return false;
}

// An event group with an SWI level (MPSetSWIEvent) interrupts the 68k:
// its ID goes into ECB+0xd0, or with a level table (EDP offset at
// ECB+0xc8) into the level's cell and the highest level into ECB+0xd0;
// then the emulator gets the CR bits PostIntMask & ClearIntMask.
static void post_swi(uint32 evid, PkObj *e)
{
	const uint32 off = ReadMacInt32(PK_ECB + 0xc8);
	const uint32 level = e->b & 0xf;
	if (off == 0) {
		if (ReadMacInt32(PK_ECB + 0xd0) != 0)
			return;
		WriteMacInt32(PK_ECB + 0xd0, evid);
	} else {
		const uint32 tbl = PK_EDP + off;
		if (ReadMacInt32(tbl + 4 * level) != 0)
			return;
		WriteMacInt32(tbl + 4 * level, evid);
		uint32 hi = 7;
		while (hi > 0 && ReadMacInt32(tbl + 4 * hi) == 0)
			hi--;
		if (level < hi)
			return;
		WriteMacInt32(PK_ECB + 0xd0, level);
	}
	pk_swi_cr |= ReadMacInt32(PK_KDP + 0x674) & ReadMacInt32(PK_KDP + 0x678);
	// The emulator has an interrupt to take. Asleep, blue is woken for it;
	// running, it gets a full pass before a wait may sleep again.
	if (pk_cur != PK_BLUE)
		pk_blue_wake = true;
	else
		pk_watch.clear();
}

// MPWaitForEvent on an SWI group takes the posted level back
static void retire_swi(uint32 evid, PkObj *e)
{
	const uint32 off = ReadMacInt32(PK_ECB + 0xc8);
	if (off == 0) {
		if (ReadMacInt32(PK_ECB + 0xd0) == evid)
			WriteMacInt32(PK_ECB + 0xd0, 0);
		return;
	}
	const uint32 tbl = PK_EDP + off;
	const uint32 level = e->b & 0xf;
	if (ReadMacInt32(tbl + 4 * level) != evid)
		return;
	WriteMacInt32(tbl + 4 * level, 0);
	uint32 hi = 7;
	while (hi > 0 && ReadMacInt32(tbl + 4 * hi) == 0)
		hi--;
	WriteMacInt32(PK_ECB + 0xd0, hi);
}

static void set_event(uint32 evid, PkObj *e, uint32 flags)
{
	e->a |= flags;
	if (PkTask *t = first_waiter(evid)) {
		t->regs.gpr[4] = e->a;
		e->a = 0;
		make_ready(t, 0);
	}
	if (e->b & 0x10)
		post_swi(evid, e);
}

// Fire due timers and end timed-out waits
static void timers_poll(void)
{
	const uint64 now = GuestTimebase();
	for (std::map<uint32, PkObj>::iterator it = pk_objs.begin(); it != pk_objs.end(); ) {
		PkObj &t = it->second;
		if (t.cls != ID_TIMER || !t.due || now < t.due) {
			++it;
			continue;
		}
		t.due = 0;
		const uint32 tq = t.tq, tsem = t.tsem, tev = t.tev, tflags = t.tflags;
		PkMsg m;
		memcpy(m.w, t.tmsg, sizeof(m.w));
		const bool keep = t.keep;
		std::map<uint32, PkObj>::iterator cur = it++;
		if (!keep)
			pk_objs.erase(cur);
		if (PkObj *q = lookup(tq, ID_QUEUE))
			queue_notify(tq, q, m);
		if (PkObj *s = lookup(tsem, ID_SEMAPHORE))
			sem_signal(tsem, s);
		if (PkObj *e = lookup(tev, ID_EVENT))
			set_event(tev, e, tflags);
	}
	const std::vector<uint32> late = pk_waits.expire(now);
	for (size_t i = 0; i < late.size(); i++)
		make_ready_id(late[i], (uint32)kMPTimeoutErr);
	for (std::map<uint32, PkTask>::iterator it = pk_tasks.begin(); it != pk_tasks.end(); ++it) {
		PkTask &t = it->second;
		if (t.state == T_DELAYED && now >= t.wait_due)
			make_ready(&t, 0);
	}
}

// The first time something is due that schedule() must be awake for: the
// end of blue's delay or wait, an armed timer, the end of a task's wait or
// delay. PK_NEVER for none.
static uint64 next_due(void)
{
	uint64 due = pk_blue_due;
	const uint64 w = pk_waits.next_due();
	if (w && w < due)
		due = w;
	for (std::map<uint32, PkObj>::const_iterator it = pk_objs.begin(); it != pk_objs.end(); ++it)
		if (it->second.cls == ID_TIMER && it->second.due && it->second.due < due)
			due = it->second.due;
	for (std::map<uint32, PkTask>::const_iterator it = pk_tasks.begin(); it != pk_tasks.end(); ++it)
		if (it->second.state == T_DELAYED && it->second.wait_due < due)
			due = it->second.wait_due;
	return due;
}

// The emulator takes posted interrupts from its CR, in blue's system context
static void deliver_swi(powerpc_registers *r)
{
	if (pk_swi_cr == 0 || pk_cur != PK_BLUE || pk_alt_ctx)
		return;
	r->cr.set(r->cr.get() | pk_swi_cr);
	pk_swi_cr = 0;
}

// An interrupt posted for the emulator ends a running alternate context
// whose CR mask covers it, as the NanoKernel does: the context is saved
// with exception code 0, and the emulator, seeing the posted bit, takes
// the interrupt and then runs the context again where it stopped. Native
// code that polls TickCount (the USB expert at start-up) needs this.
static void preempt_alt(powerpc_registers *r)
{
	if (!(pk_swi_cr & pk_alt_mask) || pk_cur != PK_BLUE || !pk_alt_ctx)
		return;
	save_cb(pk_cur_cb, r, r->pc);
	WriteMacInt8(pk_cur_cb, 0);
	load_cb(PK_ECB, r);
	pk_cur_cb = PK_ECB;
	pk_alt_ctx = false;
}

// What ended blue's sleeps, for PK_STATS
enum { WAKE_IRQ, WAKE_POST, WAKE_TIME, WAKE_SWI, WAKE_KINDS };
static struct {
	unsigned long first;			// refused waits answered at once
	unsigned long sleeps;			// refused waits that slept
	unsigned long delays;			// MPDelayUntilSys and yields that slept
	unsigned long wakes[WAKE_KINDS];
	unsigned long host_sleeps;		// times the emulation thread went to sleep
	unsigned long long slept_us;
	unsigned long long longest_us;	// the longest single sleep
	unsigned long over_1s;			// sleeps over a second: with the 60 Hz tick, none
	unsigned long early;			// sleeps a kick ended within 50 us: it came while blue ran
	unsigned long taken[4];			// host flags taken over: tick, Time Manager, ADB, others
} pk_stats;

// Run the next ready MP task, else blue once something ends its sleep:
// - an interrupt from the host (a kick, or a flag nobody has taken yet);
// - an interrupt posted for the emulator by a task or a timer;
// - one of the objects blue watches has something for it, or is gone;
// - blue's time (pk_blue_due) is up.
// With nothing to run this is the machine's idle loop, and it sleeps until
// the first time anything is due, or a kick.
static void schedule(powerpc_registers *r)
{
	const uint64 tps = TimebaseSpeed > 0 ? (uint64)TimebaseSpeed : 25000000;
	for (;;) {
		timers_poll();
		std::map<uint32, PkTask>::iterator it = pk_tasks.upper_bound(pk_last_run);
		PkTask *next = NULL;
		for (int pass = 0; pass < 2 && !next; pass++) {
			for (; it != pk_tasks.end(); ++it)
				if (it->second.state == T_READY) {
					next = &it->second;
					break;
				}
			it = pk_tasks.begin();
		}
		if (next) {
			pk_last_run = next->id;
			next->state = T_RUNNING;
			regs_load(next->regs, r);
			pk_cur = next->id;
			return;
		}
		const uint64 now = GuestTimebase();
		// A host interrupt (ADB motion and buttons, the 60 Hz tick) is
		// taken only when the CPU loop runs, so blue goes back to it.
		// Blue's callers check the time and their objects again.
		int why = -1;
		if (pk_kicked || InterruptFlags)
			why = WAKE_IRQ;
		else if (pk_blue_wake)
			why = WAKE_SWI;
		else if (watch_has_something())
			why = WAKE_POST;
		else if (now >= pk_blue_due)
			why = WAKE_TIME;
		if (pk_cur == PK_BLUE || why >= 0) {
			if (why >= 0)
				pk_stats.wakes[why]++;
			pk_blue_wake = false;
			pk_kicked = false;
			pk_watch.clear();
			pk_blue_due = 0;
			if (pk_cur != PK_BLUE) {
				regs_load(pk_blue_regs, r);
				pk_cur = PK_BLUE;
			}
			deliver_swi(r);
			return;
		}
		// Nothing can run. Sleep until the first thing is due, rounded up
		// so that it is due on waking; a kick ends the sleep. An hour at
		// most at a time, then look again: that wakes nobody.
		const uint64 due = next_due();
		const bool forever = due == PK_NEVER;
		uint64 usec = 0;
		if (!forever) {
			const uint64 left = due > now ? due - now : 0;
			usec = left > 3600 * tps ? (uint64)3600 * 1000000 : (left * 1000000 + tps - 1) / tps;
		}
		const uint64 t0 = GetTicks_usec();
		if (pk_sleeper.sleep(forever, usec))
			pk_kicked = true;
		const uint64 dt = GetTicks_usec() - t0;
		pk_stats.host_sleeps++;
		pk_stats.slept_us += dt;
		if (dt > pk_stats.longest_us)
			pk_stats.longest_us = dt;
		if (dt > 1000000)
			pk_stats.over_1s++;
		if (pk_kicked && dt < 50)
			pk_stats.early++;
	}
}

// Blue sleeps until due (MPDelayUntilSys, MPYieldWithHint) and resumes at pc.
// A delay returns after 2 s at most; its callers check the time again.
static void blue_sleep(powerpc_registers *r, uint32 pc, uint64 due)
{
	const uint64 tps = TimebaseSpeed > 0 ? (uint64)TimebaseSpeed : 25000000;
	const uint64 cap = GuestTimebase() + 2 * tps;
	r->gpr[3] = 0;
	regs_save(pk_blue_regs, r, pc);
	pk_blue_due = due < cap ? due : cap;
	pk_cur = 0;			// nobody's registers are live
	pk_stats.delays++;
	schedule(r);
}

// The running MP task waits on an object, delays or yields; whoever wakes
// it fills in its results. It resumes after its sc.
static void task_wait(powerpc_registers *r, uint32 id, uint64 due, PkTaskState st)
{
	PkTask &t = pk_tasks[pk_cur];
	regs_save(t.regs, r, r->pc + 4);
	t.state = st;
	t.wait_due = 0;
	if (st == T_WAITING)
		pk_waits.add(id, t.id, due);	// due 0: for ever
	else if (st == T_DELAYED)
		t.wait_due = due;
	pk_cur = 0;
	schedule(r);
}

enum PkCall { CALL_UNKNOWN, CALL_DONE, CALL_SWITCHED };

// A wait that cannot be met at once. An MP task with a duration waits in
// pk_waits. Blue gets kMPTimeoutErr for a zero duration (a poll) and
// kMPBlueBlockingErr for any other, as before; what differs is when:
// - the first time since blue last slept that this object has nothing for
//   it, at once;
// - asked again with nothing changed since, after a sleep that ends when a
//   watched object has something or is gone, when an interrupt comes, or
//   when the caller's duration is up. A zero duration has no time that ends
//   the sleep, and neither has kDurationForever.
// Polls in a loop used to return at once and spun a host core (the
// MPWaitOnQueue/MPWaitOnSemaphore loop with duration 0 in the 2026-12-19
// traces), and then slept 1 ms at a time.
static PkCall wait_or_refuse(powerpc_registers *r, uint32 id, uint32 dur)
{
	if (pk_cur == PK_BLUE) {
		r->gpr[3] = (uint32)(dur == 0 ? kMPTimeoutErr : kMPBlueBlockingErr);
		if (!pk_watch.add(id)) {
			pk_stats.first++;
			return CALL_DONE;
		}
		pk_stats.sleeps++;
		regs_save(pk_blue_regs, r, r->pc + 4);
		const uint64 due = (dur == 0 || dur == 0x7fffffff) ? 0 : duration_due(dur);
		pk_blue_due = due ? due : PK_NEVER;
		pk_cur = 0;			// nobody's registers are live
		schedule(r);		// loads blue's registers, with the result, on return
		return CALL_SWITCHED;
	}
	if (dur == 0) {
		r->gpr[3] = (uint32)kMPTimeoutErr;
		return CALL_DONE;
	}
	task_wait(r, id, duration_due(dur), T_WAITING);
	return CALL_SWITCHED;
}

static uint32 cur_label(void)
{
	PkObj *t = lookup(pk_cur, ID_TASK);
	return t ? t->d : 0;
}

#define FAIL(err) do { g[3] = (uint32)(err); return CALL_DONE; } while (0)
#define OK() do { g[3] = 0; return CALL_DONE; } while (0)

static PkCall pk_mpcall(powerpc_registers *r, uint32 sel)
{
	uint32 *g = r->gpr;
	if (++pk_mp_calls <= 4000)
		pk_log("mp %u from %08x r3 %08x r4 %08x r5 %08x task %08x\n", sel, r->lr, g[3], g[4], g[5], pk_cur);
	timers_poll();

	switch (sel) {
	case 3:			// MPProcessors
		g[3] = 1;
		return CALL_DONE;

	case 4:			// MPCreateProcess -> r5
		g[5] = make_id(ID_PROCESS);
		OK();

	case 5: {		// MPTerminateProcess: marks it; its tasks stay
		PkObj *p = lookup(g[3], ID_PROCESS);
		if (!p)
			FAIL(kMPInvalidIDErr);
		if (p->a & 2)
			FAIL(kMPInsufficientResourcesErr);
		p->a |= 2;
		OK();
	}

	case 6: {		// MPDeleteProcess: only terminated, with no tasks left
		PkObj *p = lookup(g[3], ID_PROCESS);
		if (!p)
			FAIL(kMPInvalidIDErr);
		bool tasks = false;
		for (std::map<uint32, PkObj>::const_iterator it = pk_objs.begin(); it != pk_objs.end(); ++it)
			if (it->second.cls == ID_TASK && it->second.a == g[3])
				tasks = true;
		if (!(p->a & 2) || tasks)
			FAIL(kMPInsufficientResourcesErr);
		pk_objs.erase(g[3]);
		OK();
	}

	case 7: {		// MPCreateTask(process r3, end queue r4, lr r6, r12 r7, entry r8, toc r9) -> r10
		if (!lookup(g[3], ID_PROCESS))
			FAIL(kMPInvalidIDErr);
		const uint32 id = make_id(ID_TASK);
		make_id(ID_SEMAPHORE);		// its page-fault semaphore, as the NanoKernel numbers them
		pk_objs[id].a = g[3];
		PkTask t = PkTask();
		t.id = id;
		t.state = T_CREATED;
		t.term_q = g[4];
		t.lr0 = g[6];
		t.r12 = g[7];
		t.entry = g[8];
		t.toc = g[9];
		pk_tasks[id] = t;
		pk_log("task %08x created: entry %08x toc %08x\n", id, t.entry, t.toc);
		g[10] = id;
		OK();
	}

	case 8: {		// start a task (r5 its parameter, r8 its stack)
		std::map<uint32, PkTask>::iterator it = pk_tasks.find(g[3]);
		if (it == pk_tasks.end())
			FAIL(kMPInvalidIDErr);
		PkTask &t = it->second;
		if (t.state != T_CREATED)
			FAIL(kMPInsufficientResourcesErr);
		regs_save(t.regs, r, t.entry);
		memset(t.regs.gpr, 0, sizeof(t.regs.gpr));
		t.regs.gpr[1] = g[8];
		t.regs.gpr[2] = t.toc;
		t.regs.gpr[3] = g[5];
		t.regs.gpr[12] = t.r12;
		t.regs.lr = t.lr0;
		t.regs.cr = 0;
		t.state = T_READY;
		pk_log("task %08x started: pc %08x r1 %08x r3 %08x\n", g[3], t.entry, g[8], g[5]);
		OK();
	}

	case 9: {		// MPTerminateTask(task, status r4): its end is posted to its queue
		std::map<uint32, PkTask>::iterator it = pk_tasks.find(g[3]);
		if (it == pk_tasks.end())
			FAIL(kMPInvalidIDErr);
		const bool self = g[3] == pk_cur;
		const uint32 tq = it->second.term_q;
		PkMsg note = {{it->second.lr0, 0, 0}};
		pk_waits.remove(g[3]);		// if it waited, it waits no more
		pk_tasks.erase(it);
		pk_objs.erase(g[3]);
		if (PkObj *q = lookup(tq, ID_QUEUE))
			queue_notify(tq, q, note);
		pk_log("task %08x ended\n", g[3]);
		g[3] = 0;
		if (!self)
			return CALL_DONE;
		pk_cur = 0;
		schedule(r);
		return CALL_SWITCHED;
	}

	case 10:		// after a task's end
		OK();

	case 11:		// is task r3 (0: the current one) the blue task -> r3
		g[3] = (g[3] ? g[3] : pk_cur) == PK_BLUE;
		return CALL_DONE;

	case 12:		// MPCurrentTaskID -> r3, label r4
		g[3] = pk_cur;
		g[4] = cur_label();
		return CALL_DONE;

	case 13:		// MPYieldWithHint
		g[3] = 0;
		{
			bool ready = false;
			for (std::map<uint32, PkTask>::iterator it = pk_tasks.begin(); it != pk_tasks.end(); ++it)
				if (it->second.state == T_READY)
					ready = true;
			if (!ready)
				return CALL_DONE;
		}
		if (pk_cur == PK_BLUE)
			blue_sleep(r, r->pc + 4, GuestTimebase());
		else
			task_wait(r, 0, 0, T_READY);
		return CALL_SWITCHED;

	case 15:		// MPCreateQueue -> r4
		g[4] = make_id(ID_QUEUE);
		OK();

	case 16:		// MPDeleteQueue
	case 21:		// MPDeleteSemaphore
	case 26:		// MPDeleteCriticalRegion
	case 50:		// MPDeleteEvent
	case 65: {		// MPDeleteNotification
		const int cls = sel == 16 ? ID_QUEUE : sel == 21 ? ID_SEMAPHORE : sel == 26 ? ID_CRITICAL
			: sel == 50 ? ID_EVENT : ID_NOTIFY;
		if (!lookup(g[3], cls))
			FAIL(kMPInvalidIDErr);
		{
			// Every waiter gets kMPDeletedErr, the longest waiting first.
			// Blue, if it watches the object, is woken by its absence.
			const std::vector<uint32> gone = pk_waits.drop_object(g[3]);
			for (size_t i = 0; i < gone.size(); i++)
				make_ready_id(gone[i], (uint32)kMPDeletedErr);
		}
		pk_objs.erase(g[3]);
		OK();
	}

	case 17: {		// MPNotifyQueue(q, r4-r6)
		PkObj *q = lookup(g[3], ID_QUEUE);
		if (!q)
			FAIL(kMPInvalidIDErr);
		PkMsg m = {{g[4], g[5], g[6]}};
		queue_notify(g[3], q, m);
		OK();
	}

	case 18: {		// MPWaitOnQueue(q, timeout r7) -> r4-r6
		PkObj *q = lookup(g[3], ID_QUEUE);
		if (!q)
			FAIL(kMPInvalidIDErr);
		if (!q->msgs.empty()) {
			const PkMsg m = q->msgs.front();
			q->msgs.pop_front();
			g[4] = m.w[0];
			g[5] = m.w[1];
			g[6] = m.w[2];
			OK();
		}
		return wait_or_refuse(r, g[3], g[7]);
	}

	case 20: {		// MPCreateSemaphore(maximum r3, initial r4) -> r5
		if ((int32)g[4] > (int32)g[3])
			FAIL(kMPInsufficientResourcesErr);
		const uint32 id = make_id(ID_SEMAPHORE);
		pk_objs[id].a = g[3];
		pk_objs[id].b = g[4];
		g[5] = id;
		OK();
	}

	case 22: {		// MPSignalSemaphore
		PkObj *s = lookup(g[3], ID_SEMAPHORE);
		if (!s)
			FAIL(kMPInvalidIDErr);
		sem_signal(g[3], s);
		OK();
	}

	case 23: {		// MPWaitOnSemaphore(id, timeout r4)
		PkObj *s = lookup(g[3], ID_SEMAPHORE);
		if (!s)
			FAIL(kMPInvalidIDErr);
		if (s->b > 0) {
			s->b--;
			OK();
		}
		return wait_or_refuse(r, g[3], g[4]);
	}

	case 25:		// MPCreateCriticalRegion -> r4
		g[4] = make_id(ID_CRITICAL);
		OK();

	case 27: {		// MPEnterCriticalRegion(id, timeout r4, key r5): the same owner and key nest
		PkObj *c = lookup(g[3], ID_CRITICAL);
		if (!c)
			FAIL(kMPInvalidIDErr);
		if (c->a && (c->b != pk_cur || c->c != g[5]))
			return wait_or_refuse(r, g[3], g[4]);
		c->a++;
		c->b = pk_cur;
		c->c = g[5];
		OK();
	}

	case 28: {		// MPExitCriticalRegion(id, key r4)
		PkObj *c = lookup(g[3], ID_CRITICAL);
		if (!c)
			FAIL(kMPInvalidIDErr);
		if (!c->a || c->c != g[4])
			FAIL(kMPInsufficientResourcesErr);
		if (--c->a == 0) {
			if (PkTask *t = first_waiter(g[3])) {
				c->a = 1;
				c->b = t->id;
				c->c = t->regs.gpr[5];
				make_ready(t, 0);
			}
		}
		OK();
	}

	case 30: {		// MPSetTimerNotify(timer, queue/semaphore/event r4, r5-r7)
		PkObj *t = lookup(g[3], ID_TIMER);
		if (!t)
			FAIL(kMPInvalidIDErr);
		if (lookup(g[4], ID_QUEUE)) {
			t->tq = g[4];
			t->tmsg[0] = g[5];
			t->tmsg[1] = g[6];
			t->tmsg[2] = g[7];
		} else if (lookup(g[4], ID_SEMAPHORE))
			t->tsem = g[4];
		else if (lookup(g[4], ID_EVENT)) {
			t->tev = g[4];
			t->tflags = g[5];
		} else
			FAIL(kMPInvalidIDErr);
		OK();
	}

	case 31: {		// MPArmTimer(timer, time r4:r5, options r6)
		PkObj *t = lookup(g[3], ID_TIMER);
		if (!t)
			FAIL(kMPInvalidIDErr);
		// options: 1 keep the timer, 2 time is a delta, 4 time is a Duration
		if ((g[6] & 4) && g[4] == 0x7fffffff) {	// kDurationForever: never due
			t->armed = 0;
			t->due = 0;
			t->keep = (g[6] & 1) != 0;
			OK();
		}
		uint64 when = ((uint64)g[4] << 32) | g[5];
		if (g[6] & 4)
			when = duration_due(g[4]) - GuestTimebase();
		if (g[6] & 2)
			when += t->armed;
		else if (g[6] & 4)
			when += GuestTimebase();
		t->armed = when;
		t->due = when ? when : 1;
		t->keep = (g[6] & 1) != 0;
		OK();
	}

	case 32: {		// MPCancelTimer -> r4:r5 left
		PkObj *t = lookup(g[3], ID_TIMER);
		if (!t)
			FAIL(kMPInvalidIDErr);
		const uint64 now = GuestTimebase();
		const uint64 left = (t->due && t->due > now) ? t->due - now : 0;
		t->due = 0;
		g[4] = (uint32)(left >> 32);
		g[5] = (uint32)left;
		OK();
	}

	case 33:		// MPDelayUntil (MP tasks)
	case 55: {		// MPDelayUntilSys(r3:r4)
		const uint64 due = ((uint64)(g[3] & 0x7fffffff) << 32) | g[4];
		g[3] = 0;
		if (pk_cur != PK_BLUE) {
			task_wait(r, 0, due ? due : 1, T_DELAYED);
			return CALL_SWITCHED;
		}
		if (sel == 33)
			FAIL(kMPBlueBlockingErr);
		// schedule() returns at once when something blue watches is there
		blue_sleep(r, r->pc + 4, due ? due : 1);
		return CALL_SWITCHED;
	}

	case 37: {		// MPGetNextID(class r3, previous r4) -> r4
		std::map<uint32, PkObj>::iterator it = g[4] ? pk_objs.upper_bound(g[4]) : pk_objs.begin();
		while (it != pk_objs.end() && it->second.cls != (int)g[3])
			++it;
		if (it == pk_objs.end()) {
			g[4] = 0;
			FAIL(kMPInvalidIDErr);
		}
		g[4] = it->first;
		OK();
	}

	case 39: {		// MPSetQueueReserve
		if ((int32)g[4] < 0)
			FAIL(kMPInsufficientResourcesErr);
		PkObj *q = lookup(g[3], ID_QUEUE);
		if (!q)
			FAIL(kMPInvalidIDErr);
		q->a = g[4];
		OK();
	}

	case 40:		// MPCreateTimer -> r4
		g[4] = make_id(ID_TIMER);
		OK();

	case 41:		// MPDeleteTimer: only a timer
		if (!lookup(g[3], ID_TIMER))
			FAIL(kMPInvalidIDErr);
		pk_objs.erase(g[3]);
		OK();

	case 46:		// MPCpuPlugin: there is none
		g[4] = 0;
		FAIL(kMPNoCpuPluginErr);

	case 49:		// MPCreateEvent -> r4
		g[4] = make_id(ID_EVENT);
		OK();

	case 51: {		// MPSetEvent(id, flags r4)
		PkObj *e = lookup(g[3], ID_EVENT);
		if (!e)
			FAIL(kMPInvalidIDErr);
		set_event(g[3], e, g[4]);
		OK();
	}

	case 52: {		// MPWaitForEvent(id, timeout r5) -> r4 flags
		PkObj *e = lookup(g[3], ID_EVENT);
		if (!e)
			FAIL(kMPInvalidIDErr);
		if (e->a) {
			g[4] = e->a;
			e->a = 0;
			if (e->b & 0x10)
				retire_swi(g[3], e);
			OK();
		}
		return wait_or_refuse(r, g[3], g[5]);
	}

	case 54: {		// MPSetSWIEvent(id, level r4)
		PkObj *e = lookup(g[3], ID_EVENT);
		if (!e)
			FAIL(kMPInvalidIDErr);
		// Levels are the 68k's interrupt priorities, 1 to 7: 0 was always 1,
		// and 8 (never reached by the scan of cells 0 to 7) is now 7
		e->b = 0x10 | (g[4] == 0 ? 1 : g[4] > 7 ? 7 : g[4]);
		OK();
	}

	case 58:		// Not documented (NKMPCalls.s names it MPCall_58 but has no handler).
					// Met with noErr and no results, as 59 is; a guess, see PLAN.md
		OK();
	case 59:		// a queue ID for the processor's records
		OK();

	case 62:		// MPGetNextCpuID(previous r4) -> r4: one CPU
		if (g[4] != 0)
			FAIL(kMPInvalidIDErr);
		g[4] = PK_CPU;
		OK();

	case 63: {		// a task's label (r4)
		PkObj *t = lookup(g[3], ID_TASK);
		if (!t)
			FAIL(kMPInvalidIDErr);
		t->d = g[4];
		OK();
	}

	case 64:		// MPCreateNotification -> r4
		g[4] = make_id(ID_NOTIFY);
		OK();

	case 66: {		// MPModifyNotification(notify r3, anID r4, p1 r5, p2 r6, p3 r7)
		// Its simple notifications are set as MPSetTimerNotify sets a timer's
		// (fields tq/tmsg, tsem, tev/tflags): one of each kind at most.
		PkObj *n = lookup(g[3], ID_NOTIFY);
		if (!n)
			FAIL(kMPInvalidIDErr);
		if (lookup(g[4], ID_QUEUE)) {
			n->tq = g[4];
			n->tmsg[0] = g[5];
			n->tmsg[1] = g[6];
			n->tmsg[2] = g[7];
		} else if (lookup(g[4], ID_SEMAPHORE))
			n->tsem = g[4];
		else if (lookup(g[4], ID_EVENT)) {
			n->tev = g[4];
			n->tflags = g[5];
		} else
			FAIL(kMPInvalidIDErr);
		OK();
	}

	case 67: {		// MPCauseNotification(notify r3): fires what it holds; it stays
		PkObj *n = lookup(g[3], ID_NOTIFY);
		if (!n)
			FAIL(kMPInvalidIDErr);
		const uint32 tq = n->tq, tsem = n->tsem, tev = n->tev, tflags = n->tflags;
		PkMsg m;
		memcpy(m.w, n->tmsg, sizeof(m.w));
		if (PkObj *q = lookup(tq, ID_QUEUE))
			queue_notify(tq, q, m);
		if (PkObj *s = lookup(tsem, ID_SEMAPHORE))
			sem_signal(tsem, s);
		if (PkObj *e = lookup(tev, ID_EVENT))
			set_event(tev, e, tflags);
		OK();
	}

	case 72: {		// MPCreateArea(space, PTE config r4, length r5, flags r7, base r8) -> r9
		// One flat address space; nothing to map
		if (g[3] != 0 && !lookup(g[3], ID_ADDRSPACE))
			FAIL(kMPInvalidIDErr);
		const uint32 id = make_id(ID_AREA);
		pk_objs[id].a = g[8];
		pk_objs[id].b = g[5];
		pk_objs[id].c = g[4];
		g[9] = id;
		OK();
	}

	case 77: {		// MPSetAreaBackingProvider(area, provider r4)
		PkObj *a = lookup(g[3], ID_AREA);
		if (!a)
			FAIL(kMPInvalidIDErr);
		a->d = g[4];
		OK();
	}

	case 78: {		// area information: 16 bytes from offset r5 -> r6-r9, count r10
		PkObj *a = lookup(g[3], ID_AREA);
		if (!a)
			FAIL(kMPInvalidIDErr);
		const bool ram = g[3] == PK_RAM_AREA;
		const uint32 len = ram ? RAMSize : a->b;
		const uint32 rec[15] = {1, 1, 0x00030001, 0, a->d, ram ? 7u : a->c, ram ? 0x600cu : 0xe00cu,
			ram ? 0u : a->a, len, 0, 0, len, 0x1000, 0, 0};
		const uint32 off = g[5];
		if (off >= sizeof(rec) || (off & 3)) {
			g[10] = 0;
			OK();
		}
		const uint32 n = sizeof(rec) - off < 16 ? sizeof(rec) - off : 16;
		for (uint32 k = 0; k < n / 4; k++)
			g[6 + k] = rec[off / 4 + k];
		g[10] = n;
		OK();
	}

	case 80:		// MPGetAreaFromAddress -> r5: all of RAM is one area
		g[5] = PK_RAM_AREA;
		OK();

	case 82:		// MPRegisterAger
	case 94:		// MPSetPageAge
	case 100:		// MPGetFreePageCount
	case 132:		// clock drift correction: the host timebase has none
		OK();

	case 85:		// MPMapPage(area, logical r4, physical r5): logical = physical here
	case 86:		// MPUnmapPages
		if (!lookup(g[3], ID_AREA))
			FAIL(kMPInvalidIDErr);
		if (sel == 85 && g[4] != g[5])
			return CALL_UNKNOWN;
		OK();

	case 93:		// MPGetPageAge -> r5
		g[5] = 0x7fff;
		OK();

	case 95:		// MPFindVictimPage -> r4 area, r5 page: no VM, walk RAM
		g[4] = PK_RAM_AREA;
		g[5] = (g[6] == 1) ? ((g[7] + 0x1000) % RAMSize) : 0;
		g[9] = 1;
		g[10] = 0;
		OK();

	case 99:		// MPSetBlueProcessID(process r3)
		if (pk_cur != PK_BLUE)
			FAIL(kMPInsufficientResourcesErr);
		if (!lookup(g[3], ID_PROCESS))
			FAIL(kMPInvalidIDErr);
		pk_blue_pid = g[3];
		OK();

	case 116: {		// next ID of class r4 owned by process r3, after r5 -> r5
		if (!lookup(g[3], ID_PROCESS))
			FAIL(kMPInvalidIDErr);
		std::map<uint32, PkObj>::iterator it = g[5] ? pk_objs.upper_bound(g[5]) : pk_objs.begin();
		for (; it != pk_objs.end(); ++it) {
			if (it->second.cls != (int)g[4])
				continue;
			const uint32 pid = it->second.cls != ID_TASK ? it->second.owner
				: it->first == PK_BLUE ? pk_blue_pid : it->second.a;
			if (pid == g[3])
				break;
		}
		if (it == pk_objs.end()) {
			g[5] = 0;
			FAIL(kMPInvalidIDErr);
		}
		g[5] = it->first;
		OK();
	}

	case 126:		// MPSetTaskType
		if (!lookup(g[3], ID_TASK))
			FAIL(kMPInvalidIDErr);
		OK();

	case 128:		// notification parameters (kind r4: 4 or 9)
		if (!lookup(g[3], ID_NOTIFY))
			FAIL(kMPInvalidIDErr);
		g[3] = (g[4] == 4 || g[4] == 9) ? 0 : (uint32)kParamErrMP;
		return CALL_DONE;
	}
	return CALL_UNKNOWN;
}

#undef FAIL
#undef OK


/*
 *  KCall trap table
 */

void PkHandleTrap(powerpc_registers *r)
{
	char what[192];
	const uint32 table = trap_table();
	if (r->pc - table > 4 * (pk_trap_slots - 1) || (r->pc & 3)) {
		snprintf(what, sizeof(what), "pseudo-kernel call from %08x, outside the trap table", r->pc);
		pk_halt(what, r);
		return;
	}
	const unsigned slot = (r->pc - table) >> 2;
	if (pk_log_call())
		pk_log("kcall %u lr %08x r3 %08x r4 %08x ctx %s\n", slot, r->lr, r->gpr[3], r->gpr[4], pk_alt_ctx ? "alt" : "emu");
	if (pk_cur != PK_BLUE) {
		snprintf(what, sizeof(what), "KCall %u from MP task %08x", slot, pk_cur);
		pk_halt(what, r);
		return;
	}

	switch (slot) {
	case 0:		// ReturnFromException
		if (r->gpr[3] == 0 && !pk_alt_ctx) {
			// Resume the emulator at its entry
			r->pc = ReadMacInt32(pk_cur_cb + 0x84);
			r->gpr[3] = ReadMacInt32(pk_cur_cb + 0x94);
			r->gpr[4] = ReadMacInt32(pk_cur_cb + 0x9c);
			deliver_swi(r);
			return;
		}
		if (r->gpr[3] >= 32 && r->gpr[3] < 256 && pk_alt_ctx) {
			// An alternate context ends with an exception code: back to the emulator
			save_cb(pk_cur_cb, r, r->lr);
			WriteMacInt8(pk_cur_cb, (uint8)r->gpr[3]);
			load_cb(PK_ECB, r);
			pk_cur_cb = PK_ECB;
			pk_alt_ctx = false;
			deliver_swi(r);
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
			pk_alt_mask = r->gpr[4];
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

	case 4:		// PrioritizeInterrupts: no level is posted that would need it
		r->pc = r->lr;
		deliver_swi(r);
		return;

	case 8: {	// MPDispatch
		const uint32 lr = r->lr;
		switch (pk_mpcall(r, r->gpr[0])) {
		case CALL_DONE:
			r->pc = lr;
			deliver_swi(r);
			return;
		case CALL_SWITCHED:		// blue resumes at lr
			if (pk_cur == PK_BLUE)
				r->pc = lr;
			else
				pk_blue_regs.pc = lr;
			return;
		case CALL_UNKNOWN:
			break;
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
	if (sel != -1 || pk_log_call())
		pk_log("sc %d lr %08x r3 %08x\n", sel, r->lr, r->gpr[3]);
	if (sel == -1) {			// "is this the blue task?"
		r->gpr[0] = pk_cur == PK_BLUE ? 0x00010000 : 0;
		set_cr0(r, (int32)r->gpr[0]);
		r->pc += 4;
		return true;
	}
	if (sel == -2) {			// the current task's label
		set_cr0(r, 0);
		r->gpr[0] = cur_label();
		r->pc += 4;
		return true;
	}
	if (sel >= 0) {
		switch (pk_mpcall(r, (uint32)sel)) {
		case CALL_DONE:
			r->pc += 4;
			deliver_swi(r);
			return true;
		case CALL_SWITCHED:
			return true;
		case CALL_UNKNOWN:
			break;
		}
	}
	char what[160];
	snprintf(what, sizeof(what), "sc %d (r3 %08x r4 %08x r5 %08x)", sel, r->gpr[3], r->gpr[4], r->gpr[5]);
	pk_halt(what, r);
	return true;
}


/*
 *  Interrupts
 */

// Host interrupt flags the 68k has not taken yet. PkHandleInterrupt takes
// them over from InterruptFlags, and EMUL_OP_IRQ acknowledges each one it
// handles. Until then they wait here, as they did in InterruptFlags. They
// used to stay in InterruptFlags, where a flag the 68k never acknowledged
// (masked, or before the Mac started) kept schedule() from sleeping, so
// blue returned at once on every poll: 2000+ wakes at boot.
static uint32 pk_irq_pending;

uint32 PkIrqPending(void)
{
	return pk_irq_pending;
}

void PkIrqAcknowledge(uint32 flag)
{
	pk_irq_pending &= ~flag;
}

// From any thread, by TriggerInterrupt: the emulation thread has something
// to look at. It ends schedule()'s sleep, or the next one if none is on.
void PkKick(void)
{
	pk_sleeper.kick();
}

/*
 *  A guest restart. The Shutdown Manager ends with "jmp ROMBase+0xa", the
 *  same 68k reset code that runs at power-on, and the emulator's context
 *  goes on as it is: the kernel records stay. What the boot must not find
 *  again is ours: MP tasks that would run code the boot has overwritten,
 *  their queues, timers and waits, and interrupts posted for the system
 *  that ended.
 */

static bool pk_powered_on = false;				// the reset code has run once

bool PkGuestReset(void)
{
	if (!pk_powered_on) {
		pk_powered_on = true;
		return false;
	}
	fprintf(stderr, "NewWorld: the guest restarts\n");
	pk_log("guest restart: %u objects, %u tasks, task %08x, context %s\n", (unsigned)pk_objs.size(),
		(unsigned)pk_tasks.size(), pk_cur, pk_alt_ctx ? "alternate" : "emulator");
	mp_reset();
	ClearInterruptFlag(InterruptFlags);
	pk_irq_pending = 0;
	WriteMacInt16(ReadMacInt32(PK_KDP + 0x67c), 0);		// no interrupt level posted
	pk_tick_due = 0;									// TimerReset() drops the 60 Hz task
	return true;
}

// PK_STATS=1: every 5 seconds, a line on standard error with what blue's
// waits did since the last one, and a check that nothing waits on an
// object that has something for it (a missed wake).
static void pk_stats_tick(void)
{
	static int on = -1;
	static uint64 last;
	if (on < 0) {
		const char *e = getenv("PK_STATS");
		on = e && *e && *e != '0';
		last = GetTicks_usec();
	}
	if (!on)
		return;
	const uint64 now = GetTicks_usec();
	if (now - last < 5000000)
		return;
	const double secs = (now - last) / 1e6;
	last = now;

	unsigned waiting = 0, delayed = 0, ready = 0, bad = 0;
	for (std::map<uint32, PkTask>::const_iterator it = pk_tasks.begin(); it != pk_tasks.end(); ++it) {
		const PkTask &t = it->second;
		waiting += t.state == T_WAITING;
		delayed += t.state == T_DELAYED;
		ready += t.state == T_READY;
		if ((t.state == T_WAITING) != (pk_waits.object_of(t.id) != 0)) {
			fprintf(stderr, "PK-CHECK: task %08x state %d, wait table says object %08x\n", t.id, (int)t.state, pk_waits.object_of(t.id));
			bad++;
		}
	}
	if (!pk_waits.consistent() || pk_waits.size() != waiting) {
		fprintf(stderr, "PK-CHECK: wait table holds %u waiters, %u tasks wait\n", (unsigned)pk_waits.size(), waiting);
		bad++;
	}
	const std::vector<uint32> objs = pk_waits.objects();
	for (size_t i = 0; i < objs.size(); i++)
		if (obj_has_something(objs[i])) {
			std::map<uint32, PkObj>::const_iterator o = pk_objs.find(objs[i]);
			fprintf(stderr, "PK-CHECK: missed wake: task %08x waits on %08x (class %d), which has something\n",
				pk_waits.first(objs[i]), objs[i], o == pk_objs.end() ? 0 : o->second.cls);
			bad++;
		}

	fprintf(stderr, "pk-stats: %.1f s: blue waits answered at once %lu, slept %lu, delays %lu; wakes: interrupt %lu, object %lu, "
		"time %lu, posted interrupt %lu; host flags: tick %lu, Time Manager %lu, ADB %lu, other %lu; "
		"host sleeps %lu (%lu ended at once), asleep %.1f%%, longest %.1f ms, over 1 s %lu; tasks waiting %u, delayed %u, ready %u; check %s\n",
		secs, pk_stats.first, pk_stats.sleeps, pk_stats.delays, pk_stats.wakes[WAKE_IRQ], pk_stats.wakes[WAKE_POST],
		pk_stats.wakes[WAKE_TIME], pk_stats.wakes[WAKE_SWI], pk_stats.taken[0], pk_stats.taken[1], pk_stats.taken[2],
		pk_stats.taken[3], pk_stats.host_sleeps, pk_stats.early, pk_stats.slept_us / secs / 1e4,
		pk_stats.longest_us / 1e3, pk_stats.over_1s, waiting, delayed, ready, bad ? "FAILED" : "ok");
	memset(&pk_stats, 0, sizeof(pk_stats));
}

void PkHandleInterrupt(powerpc_registers *r)
{
	timers_poll();
	pk_stats_tick();

	// Take the new host flags over. Clearing InterruptFlags here means
	// schedule() wakes blue only for flags that arrived since the last one.
	if (InterruptFlags) {
		const uint32 flags = InterruptFlags;
		pk_irq_pending |= flags;
		ClearInterruptFlag(flags);
		pk_stats.taken[0] += (flags & INTFLAG_VIA) != 0;
		pk_stats.taken[1] += (flags & INTFLAG_TIMER) != 0;
		pk_stats.taken[2] += (flags & INTFLAG_ADB) != 0;
		pk_stats.taken[3] += (flags & ~(uint32)(INTFLAG_VIA | INTFLAG_TIMER | INTFLAG_ADB)) != 0;
		// Blue gets a full pass over what the interrupt brought before a
		// wait of its may sleep again
		pk_watch.clear();
	}

	// Our host interrupt sources reach the 68k as level 1, posted as the
	// NanoKernel posts one: the level in the emulator's IPL value, and
	// PostIntMask in its CR. The emulator compares the level with SR's
	// mask in its slow path; EMUL_OP_IRQ sets the level back to 0. Left
	// masked, the level is posted again on the next tick.
	if (pk_irq_pending) {
		WriteMacInt16(ReadMacInt32(PK_KDP + 0x67c), 1);
		pk_swi_cr |= ReadMacInt32(PK_KDP + 0x674);
	}
	preempt_alt(r);
	deliver_swi(r);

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


/*
 *  SS_PK_TEST=1: the MP waits and wakes, run with no ROM and no guest
 *  (tests/newworld/run.sh). The test makes the MP calls itself, as blue and
 *  as each MP task in turn: a task "runs" when schedule() has loaded its
 *  registers, and its next call is made for it here.
 */

static int pkt_failures;
static powerpc_registers *pkt_r;

#define PKT(c) do { if (!(c)) { pkt_failures++; fprintf(stderr, "PK-TEST: FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static PkCall pkt_call(uint32 sel, uint32 a3 = 0, uint32 a4 = 0, uint32 a5 = 0, uint32 a6 = 0, uint32 a7 = 0, uint32 a8 = 0)
{
	uint32 *g = pkt_r->gpr;
	g[3] = a3; g[4] = a4; g[5] = a5; g[6] = a6; g[7] = a7; g[8] = a8;
	pkt_r->pc = 0x1000;
	return pk_mpcall(pkt_r, sel);
}

static void pkt_kick_after(std::thread &t, int ms)
{
	t = std::thread([ms] {
		std::this_thread::sleep_for(std::chrono::milliseconds(ms));
		PkKick();
	});
}

static uint32 pkt_task(void)
{
	PKT(pkt_call(7, PK_PROCESS, 0, 0, 0, 0, 0x2000) == CALL_DONE);
	const uint32 id = pkt_r->gpr[10];
	PKT(pkt_call(8, id) == CALL_DONE && pkt_r->gpr[3] == 0);
	return id;
}

static PkTaskState pkt_state(uint32 id)
{
	return pk_tasks.count(id) ? pk_tasks[id].state : T_CREATED;
}

int PkSelfTest(void)
{
	const uint32 FOREVER = 0x7fffffff;
	const uint32 TIMEOUT = (uint32)kMPTimeoutErr, BLOCKING = (uint32)kMPBlueBlockingErr;
	static powerpc_registers regs;
	pkt_r = &regs;
	uint32 *g = regs.gpr;
	if (TimebaseSpeed <= 0)
		TimebaseSpeed = 25000000;
	mp_reset();
	std::thread th;
	uint64 t0;
	#define MS() ((GetTicks_usec() - t0) / 1000)

	PKT(pkt_call(15) == CALL_DONE);
	const uint32 q = g[4];
	PKT(pkt_call(20, 10, 0) == CALL_DONE);
	const uint32 sem = g[5];

	// 1. A poll by blue: at once the first time; the second sleeps until a kick,
	//    with no 1 ms bound, and the answer is the same
	t0 = GetTicks_usec();
	PKT(pkt_call(18, q) == CALL_DONE && g[3] == TIMEOUT && MS() < 50);
	pkt_kick_after(th, 150);
	PKT(pkt_call(18, q) == CALL_SWITCHED && g[3] == TIMEOUT && pk_cur == PK_BLUE);
	PKT(MS() >= 140 && MS() < 1000);
	PKT(regs.pc == 0x1004);
	th.join();
	// after the sleep the watch set is empty: at once again
	t0 = GetTicks_usec();
	PKT(pkt_call(18, q) == CALL_DONE && g[3] == TIMEOUT && MS() < 50);

	// 2. A kick that comes before the sleep is not lost
	PkKick();
	t0 = GetTicks_usec();
	PKT(pkt_call(18, q) == CALL_SWITCHED && g[3] == TIMEOUT && MS() < 50);

	// 3. A wait with a duration ends when the duration is up
	PKT(pkt_call(23, sem, 80) == CALL_DONE && g[3] == BLOCKING);
	t0 = GetTicks_usec();
	PKT(pkt_call(23, sem, 80) == CALL_SWITCHED && g[3] == BLOCKING);
	PKT(MS() >= 79 && MS() < 500);
	// ... also in microseconds (a negative duration)
	PKT(pkt_call(23, sem, (uint32)-30000) == CALL_DONE && g[3] == BLOCKING);
	t0 = GetTicks_usec();
	PKT(pkt_call(23, sem, (uint32)-30000) == CALL_SWITCHED && g[3] == BLOCKING);
	PKT(MS() >= 29 && MS() < 500);

	// 4. A wait for ever does not end by itself: not after 1 ms, not after 2 s
	PKT(pkt_call(23, sem, FOREVER) == CALL_DONE && g[3] == BLOCKING);
	t0 = GetTicks_usec();
	pkt_kick_after(th, 2400);
	PKT(pkt_call(23, sem, FOREVER) == CALL_SWITCHED && g[3] == BLOCKING);
	PKT(MS() >= 2390 && MS() < 4000);
	th.join();

	// 5. A timer's post wakes blue when the timer is due, and the message is there
	PKT(pkt_call(40) == CALL_DONE);
	const uint32 timer = g[4];
	PKT(pkt_call(30, timer, q, 0x111, 0x222, 0x333) == CALL_DONE && g[3] == 0);
	t0 = GetTicks_usec();
	PKT(pkt_call(31, timer, 60, 0, 4) == CALL_DONE && g[3] == 0);
	PKT(pkt_call(18, q) == CALL_DONE && g[3] == TIMEOUT);
	PKT(pkt_call(18, q) == CALL_SWITCHED && g[3] == TIMEOUT);
	PKT(MS() >= 59 && MS() < 500);
	PKT(pkt_call(18, q) == CALL_DONE && g[3] == 0 && g[4] == 0x111 && g[5] == 0x222 && g[6] == 0x333);

	// 6. Blue watches every object it asked for: a post to the first ends a
	//    sleep begun at the second
	PKT(pkt_call(18, q) == CALL_DONE && g[3] == TIMEOUT);
	PKT(pkt_call(23, sem, 0) == CALL_DONE && g[3] == TIMEOUT);
	PKT(pkt_call(40) == CALL_DONE);
	const uint32 timer2 = g[4];
	PKT(pkt_call(30, timer2, q, 7, 8, 9) == CALL_DONE);
	t0 = GetTicks_usec();
	PKT(pkt_call(31, timer2, 50, 0, 4) == CALL_DONE);
	PKT(pkt_call(23, sem, 0) == CALL_SWITCHED && g[3] == TIMEOUT);
	PKT(MS() >= 49 && MS() < 500);
	PKT(pkt_call(18, q) == CALL_DONE && g[3] == 0 && g[4] == 7);

	// 7. A post by blue itself to something it watches: no sleep
	PKT(pkt_call(23, sem, 0) == CALL_DONE && g[3] == TIMEOUT);
	PKT(pkt_call(18, q) == CALL_DONE && g[3] == TIMEOUT);
	PKT(pkt_call(22, sem) == CALL_DONE && g[3] == 0);
	t0 = GetTicks_usec();
	PKT(pkt_call(18, q) == CALL_SWITCHED && g[3] == TIMEOUT && MS() < 50);
	PKT(pkt_call(23, sem, 0) == CALL_DONE && g[3] == 0);

	// 8. A watched object that is deleted ends the sleep
	PKT(pkt_call(15) == CALL_DONE);
	const uint32 qd = g[4];
	PKT(pkt_call(18, qd) == CALL_DONE && g[3] == TIMEOUT);
	PKT(pkt_call(16, qd) == CALL_DONE && g[3] == 0);
	PKT(pkt_call(18, q) == CALL_DONE && g[3] == TIMEOUT);
	t0 = GetTicks_usec();
	PKT(pkt_call(18, q) == CALL_SWITCHED && g[3] == TIMEOUT && MS() < 50);
	PKT(pkt_call(18, qd) == CALL_DONE && g[3] == (uint32)kMPInvalidIDErr);

	// 9. Tasks are woken in the order they began to wait, not by ID
	const uint32 t1 = pkt_task(), t2 = pkt_task(), t3 = pkt_task();
	PKT(t1 < t2 && t2 < t3);
	PKT(pkt_call(13) == CALL_SWITCHED && pk_cur == t1);
	PKT(pkt_call(13) == CALL_SWITCHED && pk_cur == t2);
	PKT(pkt_call(13) == CALL_SWITCHED && pk_cur == t3);
	PKT(pkt_call(23, sem, FOREVER) == CALL_SWITCHED && pk_cur == t1);
	PKT(pkt_call(23, sem, FOREVER) == CALL_SWITCHED && pk_cur == t2);
	PKT(pkt_call(23, sem, FOREVER) == CALL_SWITCHED && pk_cur == PK_BLUE);
	PKT(pk_waits.size() == 3 && pk_waits.first(sem) == t3);
	PKT(pkt_call(22, sem) == CALL_DONE);
	PKT(pkt_state(t3) == T_READY && pkt_state(t1) == T_WAITING && pkt_state(t2) == T_WAITING && pk_waits.first(sem) == t1);
	PKT(pkt_call(22, sem) == CALL_DONE);
	PKT(pkt_state(t1) == T_READY && pkt_state(t2) == T_WAITING);
	PKT(pkt_call(22, sem) == CALL_DONE);
	PKT(pkt_state(t2) == T_READY && pk_waits.size() == 0 && pk_tasks[t2].regs.gpr[3] == 0);
	PKT(pkt_call(22, sem) == CALL_DONE && pk_objs[sem].b == 1);		// nobody waits: it counts
	PKT(pkt_call(23, sem, 0) == CALL_DONE && g[3] == 0);

	// 10. A task's wait with a duration ends on time while blue sleeps longer,
	//     and blue's delay is not cut short by it. (The tasks take turns
	//     from the one after the last that ran: t3, t1, t2.)
	PKT(pkt_call(13) == CALL_SWITCHED && pk_cur == t3);
	PKT(pkt_call(23, sem, FOREVER) == CALL_SWITCHED && pk_cur == t1);
	PKT(pkt_call(23, sem, FOREVER) == CALL_SWITCHED && pk_cur == t2);
	t0 = GetTicks_usec();
	PKT(pkt_call(23, sem, 60) == CALL_SWITCHED && pk_cur == PK_BLUE);
	PKT(pk_waits.size() == 3 && pk_waits.first(sem) == t3);
	{
		const uint64 due = GuestTimebase() + (uint64)TimebaseSpeed * 300 / 1000;
		PKT(pkt_call(55, (uint32)(due >> 32), (uint32)due) == CALL_SWITCHED && pk_cur == t2);
	}
	PKT(g[3] == TIMEOUT && MS() >= 59 && MS() < 250);
	PKT(pk_waits.size() == 2 && pk_waits.object_of(t2) == 0);
	// t2 ends itself; blue's delay goes on to its end
	PKT(pkt_call(9, t2) == CALL_SWITCHED && pk_cur == PK_BLUE);
	PKT(MS() >= 299 && MS() < 1000 && g[3] == 0);

	// 11. A waiting task that is ended leaves the table; a deleted object
	//     gives its waiters kMPDeletedErr
	PKT(pkt_call(9, t3) == CALL_DONE);
	PKT(pk_waits.size() == 1 && pk_waits.first(sem) == t1 && pk_waits.consistent());
	PKT(pkt_call(21, sem) == CALL_DONE && g[3] == 0);
	PKT(pk_waits.size() == 0 && pkt_state(t1) == T_READY && pk_tasks[t1].regs.gpr[3] == (uint32)kMPDeletedErr);

	// 12. A post by a task to what blue watches wakes blue, once the task
	//     lets go of the CPU
	PKT(pkt_call(20, 10, 0) == CALL_DONE);
	const uint32 sem2 = g[5];
	PKT(pkt_call(18, q) == CALL_DONE && g[3] == TIMEOUT);
	t0 = GetTicks_usec();
	PKT(pkt_call(18, q) == CALL_SWITCHED && pk_cur == t1);		// blue sleeps; t1 was ready
	PKT(g[3] == (uint32)kMPDeletedErr);
	PKT(pkt_call(17, q, 0xaa, 0xbb, 0xcc) == CALL_DONE);
	PKT(pkt_call(23, sem2, FOREVER) == CALL_SWITCHED && pk_cur == PK_BLUE && g[3] == TIMEOUT && MS() < 50);
	PKT(pkt_call(18, q) == CALL_DONE && g[3] == 0 && g[4] == 0xaa && g[6] == 0xcc);
	PKT(pkt_call(9, t1) == CALL_DONE && pk_waits.size() == 0);

	// 13. An event group and a critical region blue cannot have: asked twice,
	//     blue sleeps for its duration
	PKT(pkt_call(49) == CALL_DONE);
	const uint32 ev = g[4];
	PKT(pkt_call(52, ev, 0, 0) == CALL_DONE && g[3] == TIMEOUT);
	t0 = GetTicks_usec();
	PKT(pkt_call(52, ev, 0, 40) == CALL_SWITCHED && g[3] == BLOCKING && MS() >= 39 && MS() < 500);
	PKT(pkt_call(51, ev, 5) == CALL_DONE);
	PKT(pkt_call(52, ev, 0, 0) == CALL_DONE && g[3] == 0 && g[4] == 5);

	// The idle check finds nothing wrong
	for (std::map<uint32, PkTask>::const_iterator it = pk_tasks.begin(); it != pk_tasks.end(); ++it)
		PKT((it->second.state == T_WAITING) == (pk_waits.object_of(it->first) != 0));
	const std::vector<uint32> objs = pk_waits.objects();
	for (size_t i = 0; i < objs.size(); i++)
		PKT(!obj_has_something(objs[i]));
	PKT(pk_stats.over_1s == 1);		// test 4's sleep, and no other
	#undef MS

	mp_reset();
	fprintf(stderr, "PK-TEST: %s\n", pkt_failures ? "FAILED" : "all tests passed");
	return pkt_failures ? 1 : 0;
}
