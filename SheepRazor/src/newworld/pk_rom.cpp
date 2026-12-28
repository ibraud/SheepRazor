/*
 *  pk_rom.cpp - the pseudo-kernel and the ROM: detection, our patches, the ROM's 60 Hz task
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
#include "emul_op.h"
#include "thunks.h"
#include "pseudo_kernel.h"
#include "core_hooks.h"
#include "pk_internal.h"
#include "pk_tick.h"

static bool pk_active = false;
static int trap_slots = PK_TRAP_SLOTS;
static uint32 rom_base_at_start;			// ROMBase when the ROM was recognised, for the halt report
static uint32 nk_version = 0x02280160;		// NanoKernelInfo version and size, from the ROM
static uint32 pk_tick_task;					// the ROM's 60 Hz Time Manager task (tmAddr)
static uint64 pk_tick_due;					// when the task is next due (GetTicks_usec; 0: never primed)

uint32 pk_emu_code(void) { return ROMBase + 0x400000 + (PK_EMU_CODE_OFS - 0x300000); }
uint32 pk_dispatch_table(void) { return ROMBase + 0x480000; }
uint32 pk_trap_table(void) { return pk_emu_code() + PK_TRAP_OFS; }
int pk_trap_slots(void) { return trap_slots; }
uint32 pk_rom_base_at_start(void) { return rom_base_at_start; }
uint32 pk_nk_version_and_size(void) { return nk_version; }

// Copied out with memcpy: callers search in steps of 2 (find_universal_info),
// and a load through a uint32 pointer that is not aligned is undefined in C++
uint32 pk_rom32(uint32 ofs)
{
	uint32 v;
	memcpy(&v, ROMBaseHost + ofs, 4);
	return ntohl(v);
}


/*
 *  Detection: ConfigInfo of the 9.1-9.2.2 ROMs (NanoKernel v02.21-v02.28)
 */

bool PkDetect(void)
{
	const uint32 c = PK_CONFIG_INFO;
	pk_active = pk_rom32(c + 0x78) == 0x100 && pk_rom32(c + 0x7c) == 0x70
		&& pk_rom32(c + 0x80) == PK_ENTRY_OFS && pk_rom32(c + 0x84) == PK_TRAP_OFS
		&& pk_rom32(c + 0xa0) == PK_KDP && pk_rom32(c + 0xa4) == PK_EDP;
	core_hooks::SetNewWorldActive(pk_active);
	if (!pk_active)
		return false;
	rom_base_at_start = ROMBase;

	// The ROM's own NanoKernel stores its version and the size of its
	// NanoKernelInfo with li r12,X; sth r12,0xfe4(r1) and 0xfe6(r1):
	// v02.28 in 9.2.2, v02.24 in 9.2.1, v02.21 in 9.1. MPLibrary reads
	// them back, so the PK reports the ROM's values.
	uint32 version = 0, size = 0;
	for (uint32 a = PK_NK_START; a < PK_NK_START + 0x8000 && !(version && size); a += 4) {
		const uint32 li = pk_rom32(a), sth = pk_rom32(a + 4);
		if ((li & 0xffff0000) == 0x39800000 && sth == 0xb1810fe4)
			version = li & 0xffff;
		if ((li & 0xffff0000) == 0x39800000 && sth == 0xb1810fe6)
			size = li & 0xffff;
	}
	if (version && size)
		nk_version = version << 16 | size;
	fprintf(stderr, "NewWorld: NanoKernel v%02x.%02x ROM; the host pseudo-kernel stands in for it\n",
		nk_version >> 24, (nk_version >> 16) & 0xff);
	return pk_active;
}

// The ROM's NanoKernel version in the high 16 bits (0x0228 is v02.28, 9.2.2)
uint32 PkNanoKernelVersion(void)
{
	return nk_version >> 16;
}

bool PkActive(void)
{
	return pk_active;
}

uint32 PkMacIOBase(void)
{
	return pk_active ? PK_MACIO_BASE : 0;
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

// The KCall trap table: twi 31,r31,N in every slot, 17 slots in 9.2.x and
// 16 in 9.1. Each becomes our native op.
static bool patch_trap_table(void)
{
	uint32 *tp = (uint32 *)(ROMBaseHost + PK_EMU_CODE_OFS + PK_TRAP_OFS);
	trap_slots = 0;
	while (trap_slots < PK_TRAP_SLOTS && (ntohl(tp[trap_slots]) & 0xffffffe0) == 0x0fff0000)
		trap_slots++;
	if (trap_slots < 16) {
		fprintf(stderr, "NewWorld: KCall slot %d holds %08x, not a twi\n", trap_slots, ntohl(tp[trap_slots]));
		return false;
	}
	for (int i = 0; i < trap_slots; i++)
		tp[i] = htonl(NativeOpcode(NATIVE_PK_CALL));
	return true;
}

// Cuda send primitive (a0 = packet): it polls VIA1 with no timeout.
// Answer every request with noErr and no transfer, as the classic
// Egret patch does.
// (0x9bfa in 9.2.2, 0x9b2a in 9.2.1, 0xa85a in 9.1)
static void patch_cuda(void)
{
	static const uint8 cuda_dat[] = {0x61, 0x00, 0x00, 0xe6, 0x66, 0x00, 0x00, 0xde};
	const uint32 cuda = find_rom(0x9000, 0xb000, cuda_dat, sizeof(cuda_dat));
	if (cuda) {
		uint16 *wp = (uint16 *)(ROMBaseHost + cuda);
		wp[0] = htons(0x7000);			// moveq #0,d0
		wp[1] = htons(0x4e75);			// rts
	} else
		fprintf(stderr, "NewWorld: Cuda send primitive not found, left alone\n");
}

// PRAM byte read and write: our XPRAM image
// (0x76bc in 9.2.2, 0x75fc in 9.2.1, 0x80c0 in 9.1; the write 24 bytes on)
static void patch_pram(void)
{
	static const uint8 pram_rd_dat[] = {0x2f, 0x00, 0x02, 0x81, 0x00, 0x00, 0x00, 0xff};
	static const uint8 pram_wr_dat[] = {0x2f, 0x00, 0x02, 0x82, 0x00, 0x00, 0x00, 0xff};
	const uint32 pram = find_rom(0x7000, 0x9000, pram_rd_dat, sizeof(pram_rd_dat));
	if (pram && memcmp(ROMBaseHost + pram + 0x18, pram_wr_dat, sizeof(pram_wr_dat)) == 0) {
		uint16 *wp = (uint16 *)(ROMBaseHost + pram);
		wp[0] = htons(M68K_EMUL_OP_XPRAM2);
		wp[1] = htons(0x4ed3);			// jmp (a3)
		wp = (uint16 *)(ROMBaseHost + pram + 0x18);
		wp[0] = htons(M68K_EMUL_OP_XPRAM3);
		wp[1] = htons(0x4ed3);			// jmp (a3)
	} else
		fprintf(stderr, "NewWorld: PRAM routines not found, left alone\n");
}

// The ROM's 60 Hz Time Manager task, just before the 60 Hz handler
// that EMUL_OP_IRQ patches: it primes itself again for 16626 us and
// joins that handler at its Ticks increment
// (0xbbb8 in 9.2.2; the same code at 0x117f8 in the 9.0.4 machines' ROM)
static void find_tick_task(void)
{
	static const uint8 tick_task_dat[] = {0x20, 0x49, 0x20, 0x3c, 0xff, 0xff, 0xbf, 0x0e, 0x22, 0x78, 0x05, 0x68, 0x4e, 0x91, 0x60, 0x08};
	const uint32 tick = find_rom(0xa000, 0x20000, tick_task_dat, sizeof(tick_task_dat));
	pk_tick_task = tick ? ROMBase + tick : 0;
	if (!tick)
		fprintf(stderr, "NewWorld: 60 Hz Time Manager task not found\n");
}

bool PkPatchROM(void)
{
	if (!patch_trap_table())
		return false;

	// The emulator finds its code and opcode table through ConfigInfo
	uint32 *cp = (uint32 *)(ROMBaseHost + PK_CONFIG_INFO);
	cp[0xa8 >> 2] = htonl(pk_dispatch_table());
	cp[0xac >> 2] = htonl(pk_emu_code());

	patch_cuda();
	patch_pram();
	find_tick_task();
	return true;
}


/*
 *  The ROM's 60 Hz task
 */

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

// A guest restart: TimerReset() drops the task
void pk_tick_task_reset(void)
{
	pk_tick_due = 0;
}
