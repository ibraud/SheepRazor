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

#include "cpu_emulation.h"
#include "main.h"
#include "pseudo_kernel.h"
#include "awacs_dbdma.h"
#include "core_hooks.h"
#include "strict_mode.h"
#include "pk_internal.h"
// After the standard headers: mathlib.hpp, which this includes, defines isinf and the like as macros
#include "cpu/ppc/ppc-registers.hpp"

static uint32 pk_cur_cb = PK_ECB;				// context block that runs
static bool pk_alt_ctx = false;					// an alternate context runs (not the emulator)
static uint32 pk_alt_mask;						// CR bits that end it (RunAlternateContext r4)
static unsigned long pk_mp_calls;


/*
 *  The MP services' machine: the emulator's CPU, memory and clock
 */

typedef char pk_vr_is_16_bytes[sizeof(powerpc_vr) == 16 ? 1 : -1];

static PkSleeper pk_sleeper;					// the emulation thread's sleep in the MP scheduler

// The end of a slice while MP tasks share the CPU: an interrupt with no
// flag, so that PkHandleInterrupt calls the scheduler
static void pk_alarm_ring(void)
{
	TriggerInterrupt();
}

static PkAlarm pk_alarm(pk_alarm_ring);
static unsigned long pk_alarms_set;				// for PK_STATS
static powerpc_registers *pk_live;				// the CPU's own registers (PkStart)
static bool pk_irq_nested;						// the interrupt came inside a call of the emulator's own
static bool blue_may_lose_cpu(const powerpc_registers *r);
static PkKeptVectors pk_kept;					// of the native context an interrupt ended

class PkEmulatorHost : public PkHost {
public:
	powerpc_registers *r;						// the CPU's, set at every entry
	// Where the vector registers, VSCR and the reservation are: r itself,
	// except at an interrupt, whose r is a copy that has only the vector
	// registers VRSAVE names and no VSCR
	powerpc_registers *vec;

	PkEmulatorHost() : r(NULL), vec(NULL) {}

	void enter(powerpc_registers *regs, powerpc_registers *vectors)
	{
		r = regs;
		vec = vectors;
	}

	uint32_t *gpr(void) { return r->gpr; }
	uint32_t pc(void) { return r->pc; }

	void save_regs(PkRegs &s, uint32_t resume_pc)
	{
		memcpy(s.gpr, r->gpr, sizeof(s.gpr));
		for (int n = 0; n < 32; n++) {
			s.fpr[n] = r->fpr[n].j;
			memcpy(&s.vr[n], &vec->vr[n], 16);
		}
		s.cr = r->cr.get();
		s.xer = r->xer.get();
		s.vscr = vec->vscr.get();
		s.vrsave = r->vrsave;
		s.fpscr = r->fpscr;
		s.lr = r->lr;
		s.ctr = r->ctr;
		s.pc = resume_pc;
	}

	void load_regs(const PkRegs &s)
	{
		memcpy(r->gpr, s.gpr, sizeof(s.gpr));
		for (int n = 0; n < 32; n++) {
			r->fpr[n].j = s.fpr[n];
			memcpy(&r->vr[n], &s.vr[n], 16);
			if (vec != r)
				memcpy(&vec->vr[n], &s.vr[n], 16);
		}
		r->cr.set(s.cr);
		r->xer.set(s.xer);
		vec->vscr.set(s.vscr);
		// Another task goes on: a reservation (lwarx) does not outlive the
		// switch, or the stwcx. of a task switched out between the two
		// would store over what another stored meanwhile
		vec->reserve_valid = 0;
		r->vrsave = s.vrsave;
		r->fpscr = s.fpscr;
		r->lr = s.lr;
		r->ctr = s.ctr;
		r->pc = s.pc;
	}

	// The emulator takes posted interrupts from its CR, in its own context
	bool post_cr(uint32_t bits)
	{
		if (pk_alt_ctx)
			return false;
		r->cr.set(r->cr.get() | bits);
		return true;
	}

	uint32_t read32(uint32_t addr) { return ReadMacInt32(addr); }
	void write32(uint32_t addr, uint32_t value) { WriteMacInt32(addr, value); }
	uint32_t ram_base(void) { return RAMBase; }
	uint32_t ram_size(void) { return RAMSize; }

	uint64_t timebase(void) { return GuestTimebase(); }
	uint64_t timebase_hz(void) { return TimebaseSpeed > 0 ? (uint64)TimebaseSpeed : 25000000; }
	uint64_t usec(void) { return GetTicks_usec(); }
	bool sleep(bool forever, uint64_t usec) { return pk_sleeper.sleep(forever, usec); }
	bool host_interrupt(void) { return InterruptFlags != 0; }

	void alarm(uint64_t due)
	{
		if (due == 0) {
			pk_alarm.clear();
			return;
		}
		const uint64_t now = timebase();
		pk_alarm.set(due > now ? ((due - now) * 1000000 + timebase_hz() - 1) / timebase_hz() : 0);
		pk_alarms_set++;
	}

	bool blue_preemptible(void) { return blue_may_lose_cpu(r); }

	void log(const char *fmt, ...)
	{
		va_list args;
		va_start(args, fmt);
		pk_vlog(fmt, args);
		va_end(args);
	}
};

static PkEmulatorHost pk_host;
static PkMp pk_mp(pk_host);

PkMp &pk_mp_services(void)
{
	return pk_mp;
}

// SS_PK_PREEMPT=0: no slices, as before: an MP task runs until it waits,
// delays, yields or ends, and blue until it sleeps. SS_PK_SLICE_MS=N: the
// slice of a task of weight 100, in milliseconds (1 to 1000).
void pk_mp_reset(void)
{
	const char *e = getenv("SS_PK_PREEMPT");
	pk_mp.set_preempt(!(e && *e == '0'));
	e = getenv("SS_PK_SLICE_MS");
	if (e && *e)
		pk_mp.set_slice_ms((unsigned)atoi(e));
	pk_mp.reset();
	pk_mp_calls = 0;
}

PkCall pk_mpcall(powerpc_registers *r, uint32 sel)
{
	pk_host.enter(r, r);
	if (++pk_mp_calls <= 4000)
		pk_log("mp %u from %08x r3 %08x r4 %08x r5 %08x task %08x\n", sel, r->lr, r->gpr[3], r->gpr[4], r->gpr[5], pk_mp.current());
	return pk_mp.call(sel);
}

// KCalls and sc -1 come thousands of times a second once the 68k side
// runs; the trace keeps the first ones and then only the samples.
static bool pk_log_call(void)
{
	static unsigned n = 0;
	if (!pk_log_enabled())
		return false;
	if (++n == 200000)
		pk_log("(further KCalls and sc -1 calls are not logged)\n");
	return n < 200000;
}


/*
 *  The start: host mappings and kernel records, then the emulator's entry
 */

uint32 PkStart(powerpc_registers *r)
{
	if (!PkActive())
		return 0;
	if (!pk_unalias_irp())
		return 0;
	if (!pk_map_fixed(PK_MACIO_BASE, PK_MACIO_SIZE, "the mac-io latch"))
		return 0;
	memset(Mac2HostAddr(PK_MACIO_BASE), 0, PK_MACIO_SIZE);
	if (!pk_map_fixed(PK_ROM_SHADOW, ROM_SIZE, "the ROM shadow"))
		return 0;
	memcpy(Mac2HostAddr(PK_ROM_SHADOW), ROMBaseHost, ROM_SIZE);
	core_hooks::SetNewWorldRomShadow(PK_ROM_SHADOW, ROM_SIZE);

	pk_forge_kernel_records();

	for (int i = 0; i < 32; i++)
		r->gpr[i] = 0;
	r->gpr[3] = PK_EDP;
	r->gpr[4] = pk_dispatch_table();
	const uint32 entry = pk_emu_code() + PK_ENTRY_OFS;
	r->pc = entry;
	pk_host.enter(r, r);
	pk_live = r;
	pk_kept.forget();
	pk_cur_cb = PK_ECB;
	pk_alt_ctx = false;
	pk_mp_reset();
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

// The alternate context stops with a code in its block (0: an interrupt
// ended it) and the emulator's own context goes on
static void leave_alt_context(powerpc_registers *r, uint32 resume_pc, uint8 code)
{
	save_cb(pk_cur_cb, r, resume_pc);
	WriteMacInt8(pk_cur_cb, code);
	load_cb(PK_ECB, r);
	pk_cur_cb = PK_ECB;
	pk_alt_ctx = false;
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
	// Strict mode ends the process here, for a core; otherwise the emulator quits
	FaultStop("a pseudo-kernel halt");
}

void pk_test_halt(powerpc_registers *r)
{
	pk_halt("the halt test", r);
}


/*
 *  An MP service, from the trap table (KCall 8) or sc. The caller goes on
 *  at resume_pc. False if there is no such service.
 */

static bool mp_service(powerpc_registers *r, uint32 sel, uint32 resume_pc)
{
	const bool from_blue = pk_mp.current() == PK_BLUE;
	const uint32 arg = r->gpr[3];
	switch (pk_mpcall(r, sel)) {
	case CALL_DONE:
		// MPSetBlueProcessID, done: blue runs that process from now
		if (sel == 99 && r->gpr[3] == 0)
			pk_pm_active_switch(arg);
		r->pc = resume_pc;
		pk_mp.deliver_interrupts();
		return true;
	case CALL_SWITCHED:
		// Other registers are live. Blue, if it made the call, goes on
		// at resume_pc: now if it runs again already, else when it does
		if (from_blue) {
			if (pk_mp.current() == PK_BLUE)
				r->pc = resume_pc;
			else
				pk_mp.set_blue_pc(resume_pc);
		}
		return true;
	case CALL_UNKNOWN:
		break;
	}
	return false;
}


/*
 *  KCall trap table. A handler returns false for a call it does not know
 *  in the context it came from.
 */

// ReturnFromException
static bool kcall_return_from_exception(powerpc_registers *r)
{
	if (r->gpr[3] == 0 && !pk_alt_ctx) {
		// Resume the emulator at its entry
		r->pc = ReadMacInt32(pk_cur_cb + 0x84);
		r->gpr[3] = ReadMacInt32(pk_cur_cb + 0x94);
		r->gpr[4] = ReadMacInt32(pk_cur_cb + 0x9c);
		pk_mp.deliver_interrupts();
		return true;
	}
	if (r->gpr[3] >= 32 && r->gpr[3] < 256 && pk_alt_ctx) {
		// An alternate context ends with an exception code: back to the emulator
		leave_alt_context(r, r->lr, (uint8)r->gpr[3]);
		pk_mp.deliver_interrupts();
		return true;
	}
	return false;
}

// RunAlternateContext (r3 = its context block, r4 = CR mask)
static bool kcall_run_alternate_context(powerpc_registers *r)
{
	if (pk_alt_ctx)
		return false;
	if (r->cr.get() & r->gpr[4]) {
		r->pc = r->lr;		// an interrupt is pending: don't switch
		return true;
	}
	const uint32 ncb = r->gpr[3];
	pk_alt_mask = r->gpr[4];
	save_cb(PK_ECB, r, r->lr);
	WriteMacInt8(PK_ECB, 0);
	WriteMacInt32(ncb + 0x5c, pk_trap_table());
	load_cb(ncb, r);
	{
		// The context an interrupt ended goes on: its vector state back
		uint32 vscr = 0, vrsave = 0, fpscr = 0;
		if (pk_kept.give_back(ncb, r->pc, r->gpr[1], r->vr, vscr, vrsave, fpscr)) {
			r->vscr.set(vscr);
			r->vrsave = vrsave;
			r->fpscr = fpscr;
		}
	}
	pk_cur_cb = ncb;
	pk_alt_ctx = true;
	return true;
}

// VMDispatch
static bool kcall_vm_dispatch(powerpc_registers *r)
{
	switch (r->gpr[3]) {
	case 0x0a:		// a logical address is its physical one
		r->gpr[3] = r->gpr[4];
		r->pc = r->lr;
		return true;
	case 0x02:		// VMFinalInit
		r->gpr[3] = 1;
		r->pc = r->lr;
		return true;
	case 0x11:		// page cache attributes: nothing to do on the host
	case 0x12:
		r->pc = r->lr;
		return true;
	}
	return false;
}

// PrioritizeInterrupts: no level is posted that would need it
static bool kcall_prioritize_interrupts(powerpc_registers *r)
{
	r->pc = r->lr;
	pk_mp.deliver_interrupts();
	return true;
}

// MPDispatch: service r0; blue goes on at lr
static bool kcall_mp_dispatch(powerpc_registers *r)
{
	const uint32 sel = r->gpr[0];
	if (mp_service(r, sel, r->lr))
		return true;
	char what[192];
	snprintf(what, sizeof(what), "KCall 8, MPCall %u (r3 %08x r4 %08x r5 %08x)", r->gpr[0], r->gpr[3], r->gpr[4], r->gpr[5]);
	pk_halt(what, r);
	return true;
}

typedef bool (*PkKCall)(powerpc_registers *r);

static const PkKCall pk_kcalls[PK_TRAP_SLOTS] = {
	kcall_return_from_exception,	// 0
	kcall_run_alternate_context,	// 1
	NULL,
	kcall_vm_dispatch,				// 3
	kcall_prioritize_interrupts,	// 4
	NULL,
	NULL,
	NULL,
	kcall_mp_dispatch,				// 8
};

void PkHandleTrap(powerpc_registers *r)
{
	char what[192];
	pk_host.enter(r, r);
	const uint32 table = pk_trap_table();
	if (r->pc - table > 4 * (uint32)(pk_trap_slots() - 1) || (r->pc & 3)) {
		// What the test compared, and ROMBase as it was at the start: a
		// table that moved means the emulator's own data was overwritten
		snprintf(what, sizeof(what), "pseudo-kernel call from %08x, outside the trap table"
			" (%08x, %d slots; ROMBase %08x, %08x at the start; RAMBase %08x)",
			r->pc, table, pk_trap_slots(), ROMBase, pk_rom_base_at_start(), RAMBase);
		pk_halt(what, r);
		return;
	}
	const unsigned slot = (r->pc - table) >> 2;
	if (pk_log_call())
		pk_log("kcall %u lr %08x r3 %08x r4 %08x ctx %s\n", slot, r->lr, r->gpr[3], r->gpr[4], pk_alt_ctx ? "alt" : "emu");
	if (pk_mp.current() != PK_BLUE) {
		snprintf(what, sizeof(what), "KCall %u from MP task %08x", slot, pk_mp.current());
		pk_halt(what, r);
		return;
	}

	if (pk_kcalls[slot] && pk_kcalls[slot](r))
		return;

	snprintf(what, sizeof(what), "KCall %u in the %s context (r3 %08x r4 %08x r5 %08x)",
		slot, pk_alt_ctx ? "alternate" : "emulator", r->gpr[3], r->gpr[4], r->gpr[5]);
	pk_halt(what, r);
}


/*
 *  sc: two questions of its own (-1, -2), else an MP service
 */

bool PkHandleSyscall(powerpc_registers *r)
{
	if (!PkActive())
		return false;
	pk_host.enter(r, r);
	const int32 sel = (int32)r->gpr[0];
	if (sel != -1 || pk_log_call())
		pk_log("sc %d lr %08x r3 %08x\n", sel, r->lr, r->gpr[3]);
	if (sel == -1) {			// "is this the blue task?"
		r->gpr[0] = pk_mp.current() == PK_BLUE ? 0x00010000 : 0;
		set_cr0(r, (int32)r->gpr[0]);
		r->pc += 4;
		return true;
	}
	if (sel == -2) {			// the current task's label
		set_cr0(r, 0);
		r->gpr[0] = pk_mp.current_label();
		r->pc += 4;
		return true;
	}
	if (sel >= 0 && mp_service(r, (uint32)sel, r->pc + 4))
		return true;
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
// (masked, or before the Mac started) kept the MP scheduler from sleeping,
// so blue returned at once on every poll: 2000+ wakes at boot.
static uint32 pk_irq_pending;
static unsigned long pk_irq_taken[4];			// for PK_STATS: tick, Time Manager, ADB, others

uint32 PkIrqPending(void)
{
	return pk_irq_pending;
}

void PkIrqAcknowledge(uint32 flag)
{
	pk_irq_pending &= ~flag;
}

/*
 *  Before the Time Manager. The ROM's start code keeps the 68k's
 *  interrupts masked, but for its CPU speed test (ROM+0x4b0 to 0x580),
 *  which unmasks them around timing loops, with a level-1 handler of its
 *  own. That handler does not return: it goes on where the test's a2
 *  points, which is the right place only while a loop runs. Our host tick
 *  came as level 1 from the first one, wherever the test was, and one that
 *  came between the loops sent the 68k astray: out through the zero memory
 *  above the ROM, or to a read just below it. Nothing of the guest's needs
 *  a level-1 interrupt before its 60 Hz work starts, at the boot's first
 *  InsTime (Enable60HzInts; patch_68k_pk puts our InsTime in the trap
 *  table): host flags wait in pk_irq_pending until then. The test's loops
 *  then all count out, as all but the one a tick landed in did before.
 */
static bool pk_time_manager_up = false;

void PkNoteInsTime(void)
{
	pk_time_manager_up = true;
}

// From any thread, by TriggerInterrupt: the emulation thread has something
// to look at. It ends the scheduler's sleep, or the next one if none is on.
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
	pk_log("guest restart: %u objects, %u tasks, task %08x, context %s\n", (unsigned)pk_mp.object_count(),
		(unsigned)pk_mp.task_count(), pk_mp.current(), pk_alt_ctx ? "alternate" : "emulator");
	pk_mp_reset();
	ClearInterruptFlag(InterruptFlags);
	pk_irq_pending = 0;
	pk_time_manager_up = false;							// the speed test runs again
	WriteMacInt16(ReadMacInt32(PK_KDP_EMU_IPL), 0);		// no interrupt level posted
	pk_tick_task_reset();
	pk_pm_active_reset();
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

	PkMp::TaskCounts n;
	const unsigned bad = pk_mp.check(n, stderr);
	PkMp::Stats &s = pk_mp.stats;
	if (s.task_preempts || s.task_slices || s.blue_slices || s.blue_lends || s.blue_held)
		fprintf(stderr, "pk-stats: slices of %u ms: MP tasks switched out for blue %lu, at their slice's end %lu; "
			"blue switched out at its slice's end %lu, held past it %lu, lent the CPU for an interrupt %lu; alarms set %lu\n",
			pk_mp.slice_length_ms(), s.task_preempts, s.task_slices, s.blue_slices, s.blue_held, s.blue_lends, pk_alarms_set);
	pk_alarms_set = 0;
	unsigned long pm_calls, pm_raised;
	if (pk_pm_active_counts(pm_calls, pm_raised))
		fprintf(stderr, "pk-stats: processActiveTime on the host's clock: GetProcessInformation answered %lu times, raised %lu\n",
			pm_calls, pm_raised);
	fprintf(stderr, "pk-stats: %.1f s: blue waits answered at once %lu, slept %lu, delays %lu; wakes: interrupt %lu, object %lu, "
		"time %lu, posted interrupt %lu; host flags: tick %lu, Time Manager %lu, ADB %lu, other %lu; "
		"host sleeps %lu (%lu ended at once), asleep %.1f%%, longest %.1f ms, over 1 s %lu; tasks waiting %u, delayed %u, ready %u; check %s\n",
		secs, s.first, s.sleeps, s.delays, s.wakes[PkMp::WAKE_IRQ], s.wakes[PkMp::WAKE_POST],
		s.wakes[PkMp::WAKE_TIME], s.wakes[PkMp::WAKE_SWI], pk_irq_taken[0], pk_irq_taken[1], pk_irq_taken[2],
		pk_irq_taken[3], s.host_sleeps, s.early, s.slept_us / secs / 1e4,
		s.longest_us / 1e3, s.over_1s, n.waiting, n.delayed, n.ready, bad ? "FAILED" : "ok");
	memset(&s, 0, sizeof(s));
	memset(pk_irq_taken, 0, sizeof(pk_irq_taken));
}

// Take the new host flags over. Clearing InterruptFlags here means the
// scheduler wakes blue only for flags that arrived since the last one.
// False if there were none.
static bool take_host_flags(void)
{
	if (!InterruptFlags)
		return false;
	const uint32 flags = InterruptFlags;
	pk_irq_pending |= flags;
	ClearInterruptFlag(flags);
	pk_irq_taken[0] += (flags & INTFLAG_VIA) != 0;
	pk_irq_taken[1] += (flags & INTFLAG_TIMER) != 0;
	pk_irq_taken[2] += (flags & INTFLAG_ADB) != 0;
	pk_irq_taken[3] += (flags & ~(uint32)(INTFLAG_VIA | INTFLAG_TIMER | INTFLAG_ADB)) != 0;
	pk_mp.host_interrupt_taken();
	return true;
}

// An interrupt posted for the emulator ends a running alternate context
// whose CR mask covers it, as the NanoKernel does: the context is saved
// with exception code 0, and the emulator, seeing the posted bit, takes
// the interrupt and then runs the context again where it stopped. Native
// code that polls TickCount (the USB expert at start-up) needs this.
//
// A context block holds no vector registers, and the CPU has one set.
// The interrupt's own native code (a block move in a driver, say) uses
// them, so the context ended here gets its own back when it runs again,
// with VSCR, VRSAVE and FPSCR: the NanoKernel keeps a vector state for
// each context. Without this the Finder's start on 9.2.2 saw v0 to v7
// change under native code twice in a start.
static void preempt_alt(powerpc_registers *r)
{
	if (!(pk_mp.posted_interrupts() & pk_alt_mask) || pk_mp.current() != PK_BLUE || !pk_alt_ctx)
		return;
	const powerpc_registers *v = pk_live ? pk_live : r;	// r is the interrupt's copy
	pk_kept.keep(pk_cur_cb, r->pc, r->gpr[1], v->vr, v->vscr.get(), r->vrsave, r->fpscr);
	leave_alt_context(r, r->pc, 0);
}

// For now only a trace, once a second, of where the guest is
static void trace_tick(const powerpc_registers *r)
{
	static unsigned calls = 0;
	if (++calls % 60 != 0)
		return;
	pk_log("tick %u: pc %08x lr %08x ctr %08x r3 %08x 68k pc %08x a7 %08x opcode %08x\n",
		calls / 60, r->pc, r->lr, r->ctr, r->gpr[3], r->gpr[24], r->gpr[1], r->gpr[27]);
	pk_log("  d0-7 %08x %08x %08x %08x %08x %08x %08x %08x\n", r->gpr[8], r->gpr[9], r->gpr[10],
		r->gpr[11], r->gpr[12], r->gpr[13], r->gpr[14], r->gpr[15]);
	pk_log("  a0-6 %08x %08x %08x %08x %08x %08x %08x\n", r->gpr[16], r->gpr[17], r->gpr[18],
		r->gpr[19], r->gpr[20], r->gpr[21], r->gpr[22]);
}

/*
 *  Where blue may lose the CPU to an MP task. An MP task may run at any
 *  time as far as the guest goes (Multiprocessing Services: "A task may be
 *  executing at any time", and on two processors it does), so this is
 *  about the 68k's interrupts and the emulator's own calls:
 *  - not inside an EmulOp or a native routine that runs guest code (the
 *    interrupt came in a nested run of the CPU): the host's stack holds
 *    the call, and it goes on first;
 *  - not while the 68k masks interrupts or handles one (its interrupt
 *    level, the low three bits of the emulator's r25, is not 0): 68k
 *    interrupts come before every MP task;
 *  - not while an interrupt is posted that the 68k has not taken.
 *  While an alternate context runs, the emulator's r25 is in its context
 *  block.
 */
static bool blue_may_lose_cpu(const powerpc_registers *r)
{
	if (pk_irq_nested || pk_irq_pending || pk_mp.posted_interrupts())
		return false;
	if (ReadMacInt16(ReadMacInt32(PK_KDP_EMU_IPL)) != 0)
		return false;
	const uint32 r25 = pk_alt_ctx ? ReadMacInt32(PK_ECB + 0x104 + 8 * 25) : r->gpr[25];
	return (r25 & 7) == 0;
}

bool PkSliceDue(void)
{
	return pk_mp.alarm_passed();
}

// A native context an interrupt ended (preempt_alt) has not run again:
// the code it stopped, which may be the Memory Manager's, is unfinished
static bool PkContextKept(void)
{
	return pk_kept.holds();
}

void PkHandleInterrupt(powerpc_registers *r, bool nested)
{
	pk_host.enter(r, pk_live ? pk_live : r);
	pk_irq_nested = nested;
	pk_mp.poll_timers();
	pk_stats_tick();
	// The MP scheduler's own interrupt (a slice ends) brings nothing for
	// the 68k: a level it has left masked is not posted again for that
	const bool slice_only = !take_host_flags() && pk_mp.alarm_passed();

	// Our host interrupt sources reach the 68k as level 1, posted as the
	// NanoKernel posts one: the level in the emulator's IPL value, and
	// PostIntMask in its CR. The emulator compares the level with SR's
	// mask in its slow path; EMUL_OP_IRQ sets the level back to 0. Left
	// masked, the level is posted again on the next tick. None before the
	// Time Manager is up (above).
	const bool for_68k = pk_irq_pending && pk_time_manager_up;
	if (for_68k && !slice_only) {
		WriteMacInt16(ReadMacInt32(PK_KDP_EMU_IPL), 1);
		pk_mp.post_interrupt(ReadMacInt32(PK_KDP_POST_INT_MASK));
	}
	// The MP tasks and blue share the CPU here; nothing while no task is ready
	pk_mp.timeslice(for_68k || pk_mp.posted_interrupts() != 0);
	preempt_alt(r);
	pk_mp.deliver_interrupts();
	trace_tick(r);
}


/*
 *  The core's table (core_hooks.h): how the CPU glue, the EMUL_OP
 *  dispatcher, the ROM patches and the Name Registry patch reach the
 *  pseudo-kernel and its sound chip
 */

void PkRegister(void)
{
	static const NewWorldHooks hooks = {
		PkDetect,
		PkNanoKernelVersion,
		PkPatchROM,
		PkStart,
		PkGuestReset,
		PkHandleTrap,
		PkHandleSyscall,
		PkHandleInterrupt,
		PkKick,
		PkIrqPending,
		PkIrqAcknowledge,
		PkNoteInsTime,
		PkNotePrimeTime,
		PkTickTaskRuns,
		AwacsDbdmaStart,
		AwacsDbdmaAddress,
		AwacsDbdmaInterruptSet,
		AwacsDbdmaInterruptMember,
		AwacsDbdmaIrqPending,
		AwacsDbdmaInterrupt,
		PkSliceDue,
		PkMacIOBase,
		PkContextKept,
		PkPmInfoCall,
		PkPmInfoReturn
	};
	core_hooks::RegisterNewWorld(&hooks);
}
