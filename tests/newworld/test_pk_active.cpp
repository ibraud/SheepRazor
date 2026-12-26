/*
 *  test_pk_active.cpp - processActiveTime counted on the host clock: the
 *                       cases for the accounting the 9.2.2 installer needs
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  The fault. The 9.2.2 installer waits until its Installer Engine's
 *  processActiveTime (GetProcessInformation) is above 0. The Process Manager
 *  counts it as the sum, over the process's turns, of Ticks at switch-out
 *  minus Ticks at switch-in. A process that sleeps in WaitNextEvent is woken
 *  when Ticks passes its wake time, so each of its turns begins just after a
 *  tick; one shorter than a tick then adds 0, every time. With the JIT the
 *  Engine's turns last 0.15 ms, and only its second turn (about 10 ms) can
 *  cross a tick, if one happens to fall inside it. When none does, the
 *  installer stands still until host jitter pushes a short turn across one.
 *
 *  The design. The pseudo-kernel sees every switch of blue's process
 *  (MPSetBlueProcessID, whose pid is the low long of the process's serial
 *  number) and adds the host time of each turn to that pid's total. A tail
 *  patch on GetProcessInformation sets processActiveTime to the larger of
 *  the guest's value and the total in ticks, rounded to the nearest. The
 *  interface below is the one this test expects:
 *
 *    PK_ACTIVE_TICK_US   the tick, 16626 us: the ROM's tick task's period
 *                        (pk_tick.h), which moves Ticks on 9.1 and later
 *    PK_ACTIVE_PIDS      the most pids kept, 64; past that the one switched
 *                        to least recently is dropped
 *    PkActiveTime::note_switch(to, now_us, ticks)
 *                        blue now runs pid `to` (ticks: Ticks then)
 *    PkActiveTime::answer(pid, guest_active, launch_ticks, now_us)
 *                        what processActiveTime should say for pid, given
 *                        the guest's value and processLaunchDate. A pid it
 *                        does not know gets the guest's value. A pid whose
 *                        first turn came more than a tick before the launch
 *                        date belonged to an earlier process: its total is
 *                        dropped and the guest's value given. The current
 *                        pid's running turn counts up to now_us.
 *
 *  The mutants (-DPK_ACTIVE_MUTANT=N, in the header) are wrong in one way
 *  each, and each must fail its case: 1 gives the guest's value (the fault
 *  as it is), 2 rounds down, 3 can give less than the guest's value.
 *  tests/newworld/run.sh builds the test and the three mutants:
 *
 *    c++ -std=c++11 -g -O1 -Wall -I../../SheepRazor/src/include test_pk_active.cpp
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <vector>

#include "pk_active.h"

static const uint64_t TICK = PK_ACTIVE_TICK_US;
static int failures = 0;

static void check(bool ok, const char *name, const char *fmt, long long a, long long b)
{
	if (!ok) {
		printf("FAIL: %s: ", name);
		printf(fmt, a, b);
		printf("\n");
		failures++;
	}
}

// A machine: the host clock, Ticks on it, blue's switches, the Process
// Manager's own measure (whole ticks between switches, the running turn
// included) and the accounting under test
struct Sim {
	PkActiveTime pk;
	uint64_t now, t0;
	uint32_t cur;
	uint32_t cur_in_ticks;
	struct Guest { uint32_t pid, active; };
	std::vector<Guest> guest;

	Sim(uint64_t phase) : now(1000000 + phase), t0(1000000), cur(0), cur_in_ticks(0)
	{
		switch_to(1);	// the system process
	}
	uint32_t ticks() const { return (uint32_t)((now - t0) / TICK) + 100; }
	uint32_t &guest_of(uint32_t pid)
	{
		for (size_t i = 0; i < guest.size(); i++)
			if (guest[i].pid == pid)
				return guest[i].active;
		guest.push_back(Guest{pid, 0});
		return guest.back().active;
	}
	void switch_to(uint32_t pid)
	{
		if (cur)
			guest_of(cur) += ticks() - cur_in_ticks;
		pk.note_switch(pid, now, ticks());
		cur = pid;
		cur_in_ticks = ticks();
	}
	uint32_t guest_now(uint32_t pid)
	{
		uint32_t g = guest_of(pid);
		if (pid == cur)
			g += ticks() - cur_in_ticks;
		return g;
	}
	uint32_t ask(uint32_t pid, uint32_t launch)
	{
		return pk.answer(pid, guest_now(pid), launch, now);
	}
	void run(uint64_t us) { now += us; }
	void to_next_tick(uint64_t after)		// to `after` us past the next tick
	{
		now = t0 + ((now - t0) / TICK + 1) * TICK + after;
	}
};

static const uint32_t SYS = 1, INSTALLER = 0x00410001, ENGINE = 0x00470001;

// The stall as traced (run f03): the Engine's second turn of `second` us
// falls between two ticks, and its later turns of 150 us each begin 50 us
// after a tick, one every 10 ticks, while the installer asks about it.
// Returns the number of short turns before the answer first left 0 (-1:
// never, in `turns`), and the guest's own value at the end.
static int engine_run(uint64_t second, int turns, uint32_t &guest_end)
{
	Sim s(3000);
	const uint32_t launch = s.ticks();
	s.switch_to(ENGINE);
	s.run(300);					// its first turn
	s.switch_to(SYS);
	s.to_next_tick(1000);
	s.switch_to(ENGINE);
	s.run(second);				// the 'oapp' turn
	s.switch_to(SYS);
	int first = -1;
	for (int k = 0; k <= turns; k++) {
		s.to_next_tick(2000);
		s.switch_to(INSTALLER);
		s.run(400);
		uint32_t a = s.ask(ENGINE, launch);
		if (a && first < 0)
			first = k;
		s.switch_to(SYS);
		for (int i = 0; i < 9; i++)
			s.to_next_tick(5000);
		s.to_next_tick(50);
		if (k < turns) {
			s.switch_to(ENGINE);
			s.run(150);
			s.switch_to(SYS);
		}
	}
	guest_end = s.guest_now(ENGINE);
	return first;
}

static void test_phase_lock()
{
	uint32_t guest;
	const int first = engine_run(9700, 30, guest);
	check(guest == 0, "phase lock", "the model's guest value is %lld, not 0: the case does not show the fault%.0lld", guest, 0);
	check(first == 0, "phase lock", "the answer left 0 after %lld short turns (-1: never), not at once (guest %lld)", first, guest);
	if (first == 0 && guest == 0)
		printf("ok: phase lock: the guest says 0 after 30 short turns; the answer is 1 at the first ask after the 9.7 ms turn\n");
}

static void test_short_second_turn()
{
	// 300 + 5000 us, then 150 us a turn: 8313 us (half a tick, rounded up)
	// after 21 short turns, 210 ticks or 3.5 s
	uint32_t guest;
	const int first = engine_run(5000, 40, guest);
	check(first == 21, "short second turn", "the answer left 0 after %lld short turns, not 21 (guest %lld)", first, guest);
	if (first == 21)
		printf("ok: short second turn: a 5 ms second turn reads 1 after 21 short turns (3.5 s)\n");
}

static void test_rounding()
{
	const struct { uint64_t us; uint32_t want; } c[] = {
		{0, 0}, {8312, 0}, {8313, 1}, {16626, 1}, {24938, 1}, {24939, 2}, {60 * TICK, 60},
	};
	bool all = true;
	for (size_t i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
		PkActiveTime pk;
		pk.note_switch(ENGINE, 5000000, 300);
		pk.note_switch(SYS, 5000000 + c[i].us, 300);
		const uint32_t a = pk.answer(ENGINE, 0, 300, 9000000);
		check(a == c[i].want, "rounding", "a turn of %lld us gives %lld", c[i].us, a);
		all = all && a == c[i].want;
	}
	if (all)
		printf("ok: rounding: to the nearest tick (8312 us 0, 8313 us 1, 24939 us 2)\n");
}

static void test_never_below_guest()
{
	// A 1 ms turn across a tick: the guest counts 1, the host time rounds to 0
	Sim s(0);
	const uint32_t launch = s.ticks();
	s.to_next_tick(TICK - 500);
	s.switch_to(ENGINE);
	s.run(1000);
	s.switch_to(SYS);
	const uint32_t a = s.ask(ENGINE, launch), g = s.guest_now(ENGINE);
	check(g == 1, "never below the guest", "the model's guest value is %lld, not 1%.0lld", g, 0);
	check(a == 1, "never below the guest", "a 1 ms turn across a tick gives %lld, below the guest's %lld", a, g);
	PkActiveTime pk;
	pk.note_switch(ENGINE, 1000, 10);
	pk.note_switch(SYS, 1000 + 3 * TICK, 13);
	const uint32_t b = pk.answer(ENGINE, 50, 10, 9000000);
	check(b == 50, "never below the guest", "3 ticks of host time against the guest's 50 gives %lld%.0lld", b, 0);
	if (a == 1 && b == 50)
		printf("ok: never below the guest: 1 ms across a tick gives the guest's 1; 3 ticks against 50 gives 50\n");
}

static void test_running_turn()
{
	PkActiveTime pk;
	pk.note_switch(ENGINE, 1000000, 60);
	const uint32_t early = pk.answer(ENGINE, 0, 60, 1000000 + 8000);
	const uint32_t late = pk.answer(ENGINE, 0, 60, 1000000 + 9000);
	check(early == 0 && late == 1, "running turn", "asked during its own turn, at 8 ms %lld and at 9 ms %lld (want 0, 1)", early, late);
	// A second switch to the pid that runs does not count its time twice
	pk.note_switch(ENGINE, 1000000 + 20000, 61);
	pk.note_switch(SYS, 1000000 + 30000, 61);
	const uint32_t after = pk.answer(ENGINE, 0, 60, 2000000);
	check(after == 2, "running turn", "30 ms with a repeated switch gives %lld, not 2%.0lld", after, 0);
	if (early == 0 && late == 1 && after == 2)
		printf("ok: running turn: the current pid's turn counts up to now, and a repeated switch adds nothing\n");
}

static void test_unknown_pids()
{
	PkActiveTime pk;
	pk.note_switch(ENGINE, 1000, 10);
	pk.note_switch(SYS, 1000 + 2 * TICK, 12);
	const uint32_t a = pk.answer(0x00990001, 7, 10, 90000), b = pk.answer(2, 3, 10, 90000), c = pk.answer(0, 0, 0, 90000);
	check(a == 7 && b == 3 && c == 0, "unknown pids", "a pid never switched to gives %lld; kCurrentProcess gives %lld (want 7, 3)", a, b);
	if (a == 7 && b == 3 && c == 0)
		printf("ok: unknown pids: the guest's value (kCurrentProcess is the patch's to resolve)\n");
}

static void test_table()
{
	PkActiveTime pk;
	uint64_t now = 1000000;
	uint32_t ticks = 100;
	for (uint32_t i = 0; i < PK_ACTIVE_PIDS + 1; i++) {
		pk.note_switch(0x00100001 + (i << 16), now, ticks);
		now += TICK;
		ticks++;
	}
	// The last one still runs: its turn counts up to now
	int kept = 0;
	for (uint32_t i = 1; i < PK_ACTIVE_PIDS + 1; i++)
		kept += pk.answer(0x00100001 + (i << 16), 0, 100, now) == 1;
	const uint32_t dropped = pk.answer(0x00100001, 0, 100, now);
	check(kept == PK_ACTIVE_PIDS && dropped == 0, "table", "%lld of the last pids kept, the first gives %lld (want all, 0)", kept, dropped);
	if (kept == PK_ACTIVE_PIDS && dropped == 0)
		printf("ok: table: %d pids kept; the 65th drops the one switched to least recently\n", PK_ACTIVE_PIDS);
}

static void test_pid_reuse()
{
	PkActiveTime pk;
	pk.note_switch(ENGINE, 1000000, 100);
	pk.note_switch(SYS, 1000000 + 3 * TICK, 103);
	const uint32_t before = pk.answer(ENGINE, 3, 100, 2000000);
	// Much later another process has the same pid, launched at Ticks 5000
	const uint64_t t = 1000000 + 4900 * TICK;
	pk.note_switch(ENGINE, t, 5000);
	pk.note_switch(SYS, t + 200, 5000);
	const uint32_t reused = pk.answer(ENGINE, 0, 5000, t + 1000);
	pk.note_switch(ENGINE, t + 2 * TICK, 5002);
	pk.note_switch(SYS, t + 2 * TICK + 9000, 5002);
	const uint32_t after = pk.answer(ENGINE, 0, 5000, t + 3 * TICK);
	check(before == 3 && reused == 0 && after == 1, "pid reuse", "the old process's 3 ticks: the new one reads %lld, then %lld (want 0, 1)", reused, after);
	if (before == 3 && reused == 0 && after == 1)
		printf("ok: pid reuse: a pid first switched to before its process's launch date starts again from 0\n");
}

static uint32_t rng = 7;
static uint32_t rnd(uint32_t n) { rng = rng * 1664525u + 1013904223u; return (rng >> 8) % n; }

static void test_random()
{
	// 20 processes, turns of 20 us to 40 ms, system turns between, asks at
	// random. Each pid's answer never falls, is the guest's value or more,
	// is the nearest whole tick of its host time when that is more, and is
	// never above the ticks since its first turn, rounded up
	Sim s(777);
	const int NP = 20;
	uint64_t host[NP] = {}, first_us[NP] = {};
	uint32_t last[NP] = {}, launch[NP];
	bool seen[NP] = {};
	for (int i = 0; i < NP; i++)
		launch[i] = s.ticks();
	long asks = 0, bad = 0;
	for (int step = 0; step < 200000; step++) {
		const int p = rnd(NP);
		const uint32_t pid = 0x00200001 + (p << 16);
		uint64_t len = 20 + rnd(rnd(4) == 0 ? 40000 : 2000);
		if (!seen[p]) {
			seen[p] = true;
			first_us[p] = s.now;
		}
		s.switch_to(pid);
		const uint64_t in = s.now;
		if (rnd(3) == 0) {		// it asks about another process
			s.run(len / 2);
			const int q = rnd(NP);
			const uint32_t qpid = 0x00200001 + (q << 16);
			const uint32_t a = s.ask(qpid, launch[q]), g = s.guest_now(qpid);
			const uint64_t h = host[q] + (q == p ? s.now - in : 0);
			const uint32_t want_h = (uint32_t)((h + TICK / 2) / TICK);
			const uint32_t want = seen[q] ? (want_h > g ? want_h : g) : g;
			const uint32_t cap = seen[q] ? (uint32_t)((s.now - first_us[q] + TICK - 1) / TICK) + 1 : g;
			asks++;
			if (a < last[q] || a < g || a != want || a > (cap > g ? cap : g)) {
				if (bad++ < 5)
					check(false, "random", "pid index %lld: answer %lld out of its bounds", q, a);
			}
			last[q] = a;
			s.run(len - len / 2);
		} else
			s.run(len);
		host[p] += s.now - in;
		s.switch_to(SYS);
		s.run(rnd(3000));
		if (rnd(50) == 0)
			s.to_next_tick(rnd(400));
	}
	check(bad == 0, "random", "%lld of %lld asks out of bounds", bad, asks);
	if (bad == 0)
		printf("ok: random: %ld asks over 20 processes: never falling, never below the guest, the nearest tick of the host time, never above the elapsed ticks\n", asks);
}

int main()
{
	test_phase_lock();
	test_short_second_turn();
	test_rounding();
	test_never_below_guest();
	test_running_turn();
	test_unknown_pids();
	test_table();
	test_pid_reuse();
	test_random();
	if (failures) {
		printf("%d failed\n", failures);
		return 1;
	}
	printf("all passed\n");
	return 0;
}
