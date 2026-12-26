/*
 *  test_pm_active.cpp - the routine ahead of _OSDispatch that raises
 *                       processActiveTime (newworld/pm_active.cpp)
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  pm_active.cpp built as it is, on guest memory and a host clock of the
 *  test's own, with a stand-in for the Process Manager's _OSDispatch. Each
 *  call is made twice from the same memory and registers: straight to the
 *  stand-in, and through the trap table's entry (our routine, then the
 *  stand-in). Afterwards the two must have the same registers, pc and
 *  memory, byte for byte, except below the stack pointer and in
 *  processActiveTime where the test expects it raised. Also: when the
 *  routine goes in and when not, a later patch ahead of ours, a guest
 *  restart, and SS_PM_ACTIVE_HOST=0 (the argument "off").
 *
 *  c++ -std=c++11 -g -O1 -Wall -Istubs -I../rompatch/stubs \
 *      -I../../SheepRazor/src/include -I../../SheepRazor/src/newworld \
 *      test_pm_active.cpp ../../SheepRazor/src/newworld/pm_active.cpp
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "emul_op.h"
#include "thunks.h"
#include "pk_internal.h"

#include <map>
#include <vector>

static int failures = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// Guest memory, the clock, SheepMem and the trace: the test's
static const uint32 MEM_SIZE = 0x100000;
static uint8 mem[MEM_SIZE];
uint8 *test_guest_byte(uint32 addr)
{
	if (addr >= MEM_SIZE) {
		printf("FAIL: guest address %08x out of the test's memory\n", addr);
		exit(1);
	}
	return &mem[addr];
}
uint32 RAMBase, RAMSize, ROMBase;
uint8 *RAMBaseHost, *ROMBaseHost;

static uint64 now_us;
uint64 GetTicks_usec(void) { return now_us; }

uintptr SheepMem::proc = 0x20000;
uintptr SheepMem::data = 0x30000;
static uint32 proc_now(void) { return SheepMem::ReserveProc(0); }	// reserves nothing

static int log_lines;
void pk_log(const char *, ...) { log_lines++; }

// Low memory and the places the test uses
static const uint32 TICKS = 0x16a;
static uint32 entry(uint16 trap) { return 0xe00 + 4 * (trap & 0x3ff); }
static const uint32 UNIMPLEMENTED = 0x5000;		// _Unimplemented, A89F
static const uint32 ORIGINAL = 0x6000;			// the stand-in _OSDispatch
static const uint32 LATER = 0x6100;				// a program's patch, after ours
static const uint32 CALLER = 0x7000;			// where the caller goes on
static const uint32 S = 0x80000;				// the caller's frame
static const uint32 RECORD = 0x40000;
static const uint32 PSN = 0x41000;

// The stand-in Process Manager: processes by serial number
struct Process { uint32 launch, active; };
static std::map<uint64, Process> processes;

// What the stand-in saw at its start, and the patch's saved routine
struct Seen { uint32 a7; uint16 sel; uint32 info, psn; uint16 result_slot; };
static Seen seen;
static uint32 later_old;

struct Cpu {
	M68kRegisters r;
	uint32 pc;
};

static void rts(Cpu &c)
{
	c.pc = ReadMacInt32(c.r.a[7]);
	c.r.a[7] += 4;
}

// _OSDispatch, as far as its frame goes: pops the selector and arguments,
// leaves the result at the top of the stack, returns, and changes some
// registers on the way, as the real one may
static void original(Cpu &c)
{
	const uint32 s = c.r.a[7];
	const uint32 ret = ReadMacInt32(s);
	const uint16 sel = ReadMacInt16(s + 4);
	int16 result;
	uint32 args;
	seen.a7 = s;
	seen.sel = sel;
	if (sel == 0x3a) {					// GetProcessInformation(psn, info)
		const uint32 info = ReadMacInt32(s + 6), psn = ReadMacInt32(s + 10);
		seen.info = info;
		seen.psn = psn;
		seen.result_slot = ReadMacInt16(s + 14);
		args = 10;
		const uint64 key = ((uint64)ReadMacInt32(psn) << 32) | ReadMacInt32(psn + 4);
		std::map<uint64, Process>::const_iterator p = processes.find(key);
		if (info == 0)
			result = -50;				// paramErr
		else if (p == processes.end())
			result = -600;				// procNotFound
		else {
			const uint32 len = ReadMacInt32(info);
			WriteMacInt32(info + 4, 0x12340000);		// processName
			WriteMacInt32(info + 8, ReadMacInt32(psn));
			WriteMacInt32(info + 12, ReadMacInt32(psn + 4));
			if (len >= 52)
				WriteMacInt32(info + 48, p->second.launch);
			if (len >= 56)
				WriteMacInt32(info + 52, p->second.active);
			result = 0;
		}
	} else if (sel == 0x37) {			// GetCurrentProcess(psn)
		const uint32 psn = ReadMacInt32(s + 6);
		WriteMacInt32(psn, 0);
		WriteMacInt32(psn + 4, 0x2002);
		args = 6;
		result = 0;
	} else {
		printf("FAIL: the stand-in has no selector %04x\n", sel);
		exit(1);
	}
	c.r.a[7] = s + 4 + args;
	WriteMacInt16(c.r.a[7], (uint16)result);
	c.r.d[0] = (uint32)(int32)result;
	c.r.d[1] = 0x11110000 | sel;
	c.r.a[0] = 0xa0a00000 | args;
	c.r.a[1] = ret;						// returns as move.l (sp)+,a1 ... jmp (a1) would
	c.r.d[2] = ret;
	WriteMacInt32(s - 8, 0xdeadbeef);	// its own scratch, below the stack pointer
	c.pc = ret;
}

// Runs from c.pc until the caller's address comes back
static void run(Cpu &c)
{
	for (int steps = 0; c.pc != CALLER; steps++) {
		if (steps > 20) {
			printf("FAIL: no return to the caller\n");
			exit(1);
		}
		if (c.pc == ORIGINAL) {
			original(c);
			continue;
		}
		if (c.pc == LATER) {			// a patch that chains on to what it found
			c.pc = later_old;
			continue;
		}
		const uint16 w = ReadMacInt16(c.pc);
		if (w == M68K_EMUL_OP_PM_INFO_CALL) {
			PkPmInfoCall(&c.r);
			c.pc += 2;
		} else if (w == M68K_EMUL_OP_PM_INFO_RETURN) {
			PkPmInfoReturn(&c.r);
			c.pc += 2;
		} else if (w == 0x4e75)
			rts(c);
		else {
			printf("FAIL: no code at %08x (%04x)\n", c.pc, w);
			exit(1);
		}
	}
}

static Cpu caller_regs(void)
{
	Cpu c;
	for (int i = 0; i < 8; i++) {
		c.r.d[i] = 0xd0000000 + i;
		c.r.a[i] = 0xa0000000 + i;
	}
	c.r.a[7] = S;
	c.pc = 0;
	return c;
}

// The caller's frame for GetProcessInformation, and a record of len bytes
// with a pattern after it
static void frame_gpi(uint32 hi, uint32 lo, uint32 info, uint32 len)
{
	for (uint32 i = 0; i < 0x80; i++)
		WriteMacInt8(RECORD + i, 0x5a ^ i);
	WriteMacInt32(RECORD, len);
	WriteMacInt32(PSN, hi);
	WriteMacInt32(PSN + 4, lo);
	for (uint32 i = 0; i < 0x40; i++)
		WriteMacInt8(S + 16 + i, 0xc3 ^ i);	// the caller's own stack
	WriteMacInt32(S, CALLER);
	WriteMacInt16(S + 4, 0x3a);
	WriteMacInt32(S + 6, info);
	WriteMacInt32(S + 10, PSN);
	WriteMacInt16(S + 14, 0xaaaa);
}

static void frame_gcp(void)
{
	WriteMacInt32(S, CALLER);
	WriteMacInt16(S + 4, 0x37);
	WriteMacInt32(S + 6, PSN);
	WriteMacInt16(S + 10, 0xaaaa);
}

// The call straight to the stand-in and through the trap table, from the
// same state; raised_at is the address whose long may differ, or 0
struct Outcome { Cpu c; Seen seen; std::vector<uint8> m; };
static void compare(const char *name, uint32 raised_at, uint32 want)
{
	const std::vector<uint8> before(mem, mem + MEM_SIZE);
	Outcome d, p;
	d.c = caller_regs();
	d.c.pc = ORIGINAL;
	run(d.c);
	d.seen = seen;
	d.m.assign(mem, mem + MEM_SIZE);

	memcpy(mem, &before[0], MEM_SIZE);
	p.c = caller_regs();
	p.c.pc = ReadMacInt32(entry(0xA88F));
	CHECK(p.c.pc != ORIGINAL);
	run(p.c);
	p.seen = seen;
	p.m.assign(mem, mem + MEM_SIZE);

	int bad = failures;
	CHECK(memcmp(&d.c.r, &p.c.r, sizeof(d.c.r)) == 0);
	CHECK(d.c.pc == CALLER && p.c.pc == CALLER);
	CHECK(d.seen.sel == p.seen.sel && d.seen.info == p.seen.info && d.seen.psn == p.seen.psn
		&& d.seen.result_slot == p.seen.result_slot);
	// Everything but the stack below the stack pointer
	const uint32 sp = d.c.r.a[7];
	for (uint32 a = 0; a < MEM_SIZE; a++) {
		if (a >= S - 0x40 && a < sp)
			continue;
		if (raised_at && a >= raised_at && a < raised_at + 4)
			continue;
		if (d.m[a] != p.m[a]) {
			printf("FAIL: %s: byte %08x is %02x, not %02x\n", name, a, p.m[a], d.m[a]);
			failures++;
			break;
		}
	}
	if (raised_at) {
		const uint32 got = (p.m[raised_at] << 24) | (p.m[raised_at + 1] << 16) | (p.m[raised_at + 2] << 8) | p.m[raised_at + 3];
		const uint32 guest = (d.m[raised_at] << 24) | (d.m[raised_at + 1] << 16) | (d.m[raised_at + 2] << 8) | d.m[raised_at + 3];
		if (got != want) {
			printf("FAIL: %s: processActiveTime %u, not %u (the guest's %u)\n", name, got, want, guest);
			failures++;
		}
	}
	if (failures == bad)
		printf("ok: %s\n", name);
}

static int test_off(void)
{
	setenv("SS_PM_ACTIVE_HOST", "0", 1);
	WriteMacInt32(entry(0xA89F), UNIMPLEMENTED);
	WriteMacInt32(entry(0xA88F), ORIGINAL);
	const uint32 proc0 = proc_now();
	pk_pm_active_switch(0x2002);
	pk_pm_active_switch(0x2003);
	CHECK(ReadMacInt32(entry(0xA88F)) == ORIGINAL && proc_now() == proc0);
	unsigned long n_calls, n_raised;
	CHECK(!pk_pm_active_counts(n_calls, n_raised));
	printf("%s: SS_PM_ACTIVE_HOST=0: the trap table left as it is, nothing reserved (%d checks)\n",
		failures ? "FAIL" : "ok", checks);
	return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
	if (argc > 1 && strcmp(argv[1], "off") == 0)
		return test_off();
	unsetenv("SS_PM_ACTIVE_HOST");

	// Before the Process Manager puts in _OSDispatch: nothing goes in
	WriteMacInt32(entry(0xA89F), UNIMPLEMENTED);
	WriteMacInt32(entry(0xA88F), UNIMPLEMENTED);
	const uint32 proc0 = proc_now();
	WriteMacInt16(TICKS, 0);
	WriteMacInt16(TICKS + 2, 100);
	now_us = 1000000;
	pk_pm_active_switch(0x2002);
	CHECK(ReadMacInt32(entry(0xA88F)) == UNIMPLEMENTED && proc_now() == proc0);
	unsigned long n_calls, n_raised;
	CHECK(!pk_pm_active_counts(n_calls, n_raised));
	if (!failures)
		printf("ok: before _OSDispatch is in: the trap table left as it is\n");

	// Then it goes in at the next switch, once
	WriteMacInt32(entry(0xA88F), ORIGINAL);
	now_us += 9700;						// 0x2002 runs 9.7 ms
	pk_pm_active_switch(0x2003);
	const uint32 stub = ReadMacInt32(entry(0xA88F));
	int bad = failures;
	CHECK(stub == proc0 && proc_now() == proc0 + 12);
	CHECK(ReadMacInt16(stub) == M68K_EMUL_OP_PM_INFO_CALL && ReadMacInt16(stub + 2) == 0x4e75);
	CHECK(ReadMacInt16(stub + 4) == M68K_EMUL_OP_PM_INFO_RETURN && ReadMacInt16(stub + 6) == 0x4e75);
	CHECK(ReadMacInt32(stub + 8) == ORIGINAL);
	now_us += 3000;						// 0x2003 runs 3 ms so far
	pk_pm_active_switch(0x2002);
	now_us += 1000;
	pk_pm_active_switch(0x2003);
	CHECK(ReadMacInt32(entry(0xA88F)) == stub && proc_now() == proc0 + 12);
	if (failures == bad)
		printf("ok: in at the first switch after _OSDispatch is in, once\n");

	// 0x2002 has run 10.7 ms in two turns, the guest says 0; 0x2003 is
	// running, the guest says 0; 0x2004 was never switched to
	Process a = { 90, 0 }, b = { 95, 0 }, c = { 96, 7 };
	processes[0x2002] = a;
	processes[0x2003] = b;
	processes[0x2004] = c;
	processes[(1ull << 32) | 0x2002] = a;
	now_us += 6000;						// 0x2003's turns: 3 ms and 7 ms so far

	frame_gpi(0, 0x2002, RECORD, 64);
	compare("GetProcessInformation: the guest's 0 raised to 1 (10.7 ms), all else the same", RECORD + 52, 1);
	frame_gpi(0, 0x2003, RECORD, 56);
	compare("the running process's turn counts up to now (10 ms: 1)", RECORD + 52, 1);
	now_us += 25000;
	frame_gpi(0, 0x2003, RECORD, 56);
	compare("and on (35 ms: 2)", RECORD + 52, 2);
	frame_gpi(0, 0x2004, RECORD, 56);
	compare("a process never switched to: the guest's value", 0, 0);
	processes[0x2002].active = 9;
	frame_gpi(0, 0x2002, RECORD, 56);
	compare("the guest's value when it is the larger", 0, 0);
	frame_gpi(0, 0x2002, RECORD, 52);
	WriteMacInt32(RECORD + 52, 0);
	compare("a record without processActiveTime: the bytes after it left alone", 0, 0);
	frame_gpi(0, 0x2002, RECORD, 0);
	compare("a record of length 0", 0, 0);
	frame_gpi(0, 0x9999, RECORD, 56);
	compare("procNotFound: the record left alone, the result passed on", 0, 0);
	frame_gpi(0, 0x2002, 0, 56);
	compare("no record: paramErr passed on", 0, 0);
	processes[0x2002].active = 0;
	frame_gpi(1, 0x2002, RECORD, 56);
	compare("a serial number whose high long is not 0: left alone", 0, 0);
	frame_gcp();
	compare("another selector (GetCurrentProcess): passed on with the caller's frame", 0, 0);

	// A program patches the trap after us and chains on: ours still runs
	later_old = stub;
	WriteMacInt32(entry(0xA88F), LATER);
	frame_gpi(0, 0x2002, RECORD, 56);
	compare("a later patch ahead of ours: still raised", RECORD + 52, 1);
	pk_pm_active_switch(0x2002);
	CHECK(ReadMacInt32(entry(0xA88F)) == LATER && ReadMacInt32(stub + 8) == ORIGINAL);

	// PK_STATS's counts: 11 calls of GetProcessInformation, 4 raised
	CHECK(pk_pm_active_counts(n_calls, n_raised) && n_calls == 11 && n_raised == 4);

	// A guest restart: the table is new, the routine goes in again at the
	// same address, over what the trap table then holds (here a patch that
	// chains on to the stand-in)
	pk_pm_active_reset();
	WriteMacInt32(entry(0xA88F), UNIMPLEMENTED);
	pk_pm_active_switch(0x3001);
	CHECK(ReadMacInt32(entry(0xA88F)) == UNIMPLEMENTED);
	CHECK(!pk_pm_active_counts(n_calls, n_raised));
	later_old = ORIGINAL;
	WriteMacInt32(entry(0xA88F), LATER);
	pk_pm_active_switch(0x3002);
	bad = failures;
	CHECK(ReadMacInt32(entry(0xA88F)) == stub && ReadMacInt32(stub + 8) == LATER);
	CHECK(proc_now() == proc0 + 12);
	frame_gpi(0, 0x2002, RECORD, 56);
	compare("after a restart: pids from before it unknown", 0, 0);
	CHECK(pk_pm_active_counts(n_calls, n_raised) && n_calls == 1 && n_raised == 0);
	if (failures == bad)
		printf("ok: a guest restart: in again at the same address, the counts gone\n");

	printf("pm_active: %d checks, %s\n", checks, failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
