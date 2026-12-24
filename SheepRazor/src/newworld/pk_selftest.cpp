/*
 *  pk_selftest.cpp - SS_PK_TEST=1: the MP waits and wakes inside the emulator, on its own clock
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
 *  Run with no ROM and no guest (tests/newworld/run.sh). The test makes
 *  the MP calls itself, as blue and as each MP task in turn: a task "runs"
 *  when the scheduler has loaded its registers, and its next call is made
 *  for it here. tests/newworld/test_pk_mp.cpp tests the services
 *  themselves on a clock of its own; this one is about real time, the
 *  emulation thread's real sleep and kicks from another thread.
 */

#include "sysdeps.h"

#include <thread>
#include <chrono>

#include "cpu_emulation.h"
#include "main.h"
#include "pseudo_kernel.h"
#include "pk_internal.h"
// After the standard headers: mathlib.hpp, which this includes, defines isinf and the like as macros
#include "cpu/ppc/ppc-registers.hpp"

static int pkt_failures;
static powerpc_registers *pkt_r;
static uint32 *g;				// its r0-r31
static uint64 t0;

#define PKT(c) do { if (!(c)) { pkt_failures++; fprintf(stderr, "PK-TEST: FAIL line %d: %s\n", __LINE__, #c); } } while (0)
#define MS() ((GetTicks_usec() - t0) / 1000)

static const uint32 FOREVER = PK_DURATION_FOREVER;
static const uint32 TIMEOUT = (uint32)kMPTimeoutErr, BLOCKING = (uint32)kMPBlueBlockingErr;

static PkCall pkt_call(uint32 sel, uint32 a3 = 0, uint32 a4 = 0, uint32 a5 = 0, uint32 a6 = 0, uint32 a7 = 0, uint32 a8 = 0)
{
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
	const uint32 id = g[10];
	PKT(pkt_call(8, id) == CALL_DONE && g[3] == 0);
	return id;
}

static PkTaskState pkt_state(uint32 id)
{
	const PkTask *t = pk_mp_services().task(id);
	return t ? t->state : T_CREATED;
}

static uint32 pkt_cur(void)
{
	return pk_mp_services().current();
}

// Blue's waits on a queue and a semaphore that have nothing for it
static void pkt_blue_waits(uint32 q, uint32 sem)
{
	std::thread th;

	// 1. A poll by blue: at once the first time; the second sleeps until a kick,
	//    with no 1 ms bound, and the answer is the same
	t0 = GetTicks_usec();
	PKT(pkt_call(18, q) == CALL_DONE && g[3] == TIMEOUT && MS() < 50);
	pkt_kick_after(th, 150);
	PKT(pkt_call(18, q) == CALL_SWITCHED && g[3] == TIMEOUT && pkt_cur() == PK_BLUE);
	PKT(MS() >= 140 && MS() < 1000);
	PKT(pkt_r->pc == 0x1004);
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
}

// What ends blue's sleep besides a kick and its own time
static void pkt_blue_watch(uint32 q, uint32 sem)
{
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
}

// MP tasks that wait, beside blue. Deletes sem.
static void pkt_tasks(uint32 q, uint32 sem)
{
	const PkMp &mp = pk_mp_services();
	const PkWaitTable &waits = mp.wait_table();

	// 9. Tasks are woken in the order they began to wait, not by ID
	const uint32 t1 = pkt_task(), t2 = pkt_task(), t3 = pkt_task();
	PKT(t1 < t2 && t2 < t3);
	PKT(pkt_call(13) == CALL_SWITCHED && pkt_cur() == t1);
	PKT(pkt_call(13) == CALL_SWITCHED && pkt_cur() == t2);
	PKT(pkt_call(13) == CALL_SWITCHED && pkt_cur() == t3);
	// Blue yielded, so it has its place in the round: after t3
	PKT(pkt_call(23, sem, FOREVER) == CALL_SWITCHED && pkt_cur() == PK_BLUE);
	PKT(pkt_call(13) == CALL_SWITCHED && pkt_cur() == t1);
	PKT(pkt_call(23, sem, FOREVER) == CALL_SWITCHED && pkt_cur() == t2);
	PKT(pkt_call(23, sem, FOREVER) == CALL_SWITCHED && pkt_cur() == PK_BLUE);
	PKT(waits.size() == 3 && waits.first(sem) == t3);
	PKT(pkt_call(22, sem) == CALL_DONE);
	PKT(pkt_state(t3) == T_READY && pkt_state(t1) == T_WAITING && pkt_state(t2) == T_WAITING && waits.first(sem) == t1);
	PKT(pkt_call(22, sem) == CALL_DONE);
	PKT(pkt_state(t1) == T_READY && pkt_state(t2) == T_WAITING);
	PKT(pkt_call(22, sem) == CALL_DONE);
	PKT(pkt_state(t2) == T_READY && waits.size() == 0 && mp.task(t2)->regs.gpr[3] == 0);
	PKT(pkt_call(22, sem) == CALL_DONE && mp.object(sem)->sem.value == 1);		// nobody waits: it counts
	PKT(pkt_call(23, sem, 0) == CALL_DONE && g[3] == 0);

	// 10. A task's wait with a duration ends on time while blue sleeps longer,
	//     and blue's delay is not cut short by it. (The tasks run in the
	//     order they became ready: t3, t1, t2.)
	PKT(pkt_call(13) == CALL_SWITCHED && pkt_cur() == t3);
	PKT(pkt_call(23, sem, FOREVER) == CALL_SWITCHED && pkt_cur() == t1);
	PKT(pkt_call(23, sem, FOREVER) == CALL_SWITCHED && pkt_cur() == t2);
	t0 = GetTicks_usec();
	PKT(pkt_call(23, sem, 60) == CALL_SWITCHED && pkt_cur() == PK_BLUE);
	PKT(waits.size() == 3 && waits.first(sem) == t3);
	{
		const uint64 due = GuestTimebase() + (uint64)TimebaseSpeed * 300 / 1000;
		PKT(pkt_call(55, (uint32)(due >> 32), (uint32)due) == CALL_SWITCHED && pkt_cur() == t2);
	}
	PKT(g[3] == TIMEOUT && MS() >= 59 && MS() < 250);
	PKT(waits.size() == 2 && waits.object_of(t2) == 0);
	// t2 ends itself; blue's delay goes on to its end
	PKT(pkt_call(9, t2) == CALL_SWITCHED && pkt_cur() == PK_BLUE);
	PKT(MS() >= 299 && MS() < 1000 && g[3] == 0);

	// 11. A waiting task that is ended leaves the table; a deleted object
	//     gives its waiters kMPDeletedErr
	PKT(pkt_call(9, t3) == CALL_DONE);
	PKT(waits.size() == 1 && waits.first(sem) == t1 && waits.consistent());
	PKT(pkt_call(21, sem) == CALL_DONE && g[3] == 0);
	PKT(waits.size() == 0 && pkt_state(t1) == T_READY && mp.task(t1)->regs.gpr[3] == (uint32)kMPDeletedErr);

	// 12. A post by a task to what blue watches wakes blue at once; the
	//     task goes on after its call when blue lets go of the CPU
	PKT(pkt_call(18, q) == CALL_DONE && g[3] == TIMEOUT);
	t0 = GetTicks_usec();
	PKT(pkt_call(18, q) == CALL_SWITCHED && pkt_cur() == t1);		// blue sleeps; t1 was ready
	PKT(g[3] == (uint32)kMPDeletedErr);
	PKT(pkt_call(17, q, 0xaa, 0xbb, 0xcc) == CALL_SWITCHED && pkt_cur() == PK_BLUE && g[3] == TIMEOUT && MS() < 50);
	PKT(pkt_call(18, q) == CALL_DONE && g[3] == 0 && g[4] == 0xaa && g[6] == 0xcc);
	PKT(pkt_state(t1) == T_READY && mp.task(t1)->regs.gpr[3] == 0 && mp.task(t1)->regs.pc == 0x1004);
	PKT(pkt_call(9, t1) == CALL_DONE && waits.size() == 0);
}

// 13. An event group blue cannot have: asked twice, blue sleeps for its duration
static void pkt_event(void)
{
	PKT(pkt_call(49) == CALL_DONE);
	const uint32 ev = g[4];
	PKT(pkt_call(52, ev, 0, 0) == CALL_DONE && g[3] == TIMEOUT);
	t0 = GetTicks_usec();
	PKT(pkt_call(52, ev, 0, 40) == CALL_SWITCHED && g[3] == BLOCKING && MS() >= 39 && MS() < 500);
	PKT(pkt_call(51, ev, 5) == CALL_DONE);
	PKT(pkt_call(52, ev, 0, 0) == CALL_DONE && g[3] == 0 && g[4] == 5);
}

// The vector state kept for a native context that an interrupt ended
static void pkt_kept_vectors(void)
{
	PkKeptVectors k;
	uint8 mine[32 * 16], other[32 * 16], seen[32 * 16];
	for (unsigned i = 0; i < sizeof(mine); i++) {
		mine[i] = (uint8)(i * 7 + 1);
		other[i] = (uint8)(i * 3 + 2);
	}
	uint32 vscr = 0, vrsave = 0, fpscr = 0;
	const uint32 CB = 0x1000, PC = 0x2000, SP = 0x3000;

	// Nothing kept: nothing given back
	memset(seen, 0xee, sizeof(seen));
	PKT(!k.give_back(CB, PC, SP, seen, vscr, vrsave, fpscr));
	PKT(seen[0] == 0xee && seen[sizeof(seen) - 1] == 0xee);

	// Kept; another context (another block, another place in the code,
	// another stack) gets nothing and takes nothing away
	k.keep(CB, PC, SP, mine, 0x00010000, 0x80000000, 0x82028000);
	PKT(!k.give_back(CB + 0x100, PC, SP, seen, vscr, vrsave, fpscr));
	PKT(!k.give_back(CB, PC + 4, SP, seen, vscr, vrsave, fpscr));
	PKT(!k.give_back(CB, PC, SP - 64, seen, vscr, vrsave, fpscr));
	PKT(seen[0] == 0xee && vscr == 0 && vrsave == 0 && fpscr == 0);

	// The context itself gets all of it back, once
	PKT(k.give_back(CB, PC, SP, seen, vscr, vrsave, fpscr));
	PKT(memcmp(seen, mine, sizeof(mine)) == 0);
	PKT(vscr == 0x00010000 && vrsave == 0x80000000 && fpscr == 0x82028000);
	memset(seen, 0xee, sizeof(seen));
	PKT(!k.give_back(CB, PC, SP, seen, vscr, vrsave, fpscr));
	PKT(seen[0] == 0xee);

	// Two at once in one block: the interrupt's own native code is ended
	// by the next interrupt before the program has gone on
	k.keep(CB, PC, SP, mine, 1, 2, 3);
	k.keep(CB, PC + 0x800, SP - 0x200, other, 4, 5, 6);
	PKT(k.give_back(CB, PC + 0x800, SP - 0x200, seen, vscr, vrsave, fpscr));
	PKT(memcmp(seen, other, sizeof(other)) == 0 && vscr == 4 && vrsave == 5 && fpscr == 6);
	PKT(k.give_back(CB, PC, SP, seen, vscr, vrsave, fpscr));
	PKT(memcmp(seen, mine, sizeof(mine)) == 0 && vscr == 1 && vrsave == 2 && fpscr == 3);

	// Kept again, a context holds the later state; more contexts than
	// there is room for cost the oldest its state, and no other
	k.keep(CB, PC, SP, mine, 1, 2, 3);
	k.keep(CB, PC, SP, other, 4, 5, 6);
	PKT(k.give_back(CB, PC, SP, seen, vscr, vrsave, fpscr) && vscr == 4);
	PKT(!k.give_back(CB, PC, SP, seen, vscr, vrsave, fpscr));
	const uint32 N = PkKeptVectors::SLOTS + 1;
	for (uint32 b = 0; b < N; b++)
		k.keep(CB, PC, SP + 16 * b, b & 1 ? other : mine, b, b, b);
	PKT(!k.give_back(CB, PC, SP, seen, vscr, vrsave, fpscr));
	for (uint32 b = 1; b < N; b++) {
		PKT(k.give_back(CB, PC, SP + 16 * b, seen, vscr, vrsave, fpscr));
		PKT(vscr == b && memcmp(seen, b & 1 ? other : mine, sizeof(seen)) == 0);
	}

	// A guest restart forgets it
	k.keep(CB, PC, SP, mine, 1, 2, 3);
	k.forget();
	PKT(!k.give_back(CB, PC, SP, seen, vscr, vrsave, fpscr));
}

int PkSelfTest(void)
{
	static powerpc_registers regs;
	pkt_r = &regs;
	g = regs.gpr;
	if (TimebaseSpeed <= 0)
		TimebaseSpeed = 25000000;

	// SS_PK_TEST=halt (tests/fault): what a halt does. Strict mode ends the
	// process there; otherwise the emulator quits.
	const char *which = getenv("SS_PK_TEST");
	if (which && strcmp(which, "halt") == 0) {
		pk_test_halt(&regs);
		fprintf(stderr, "PK-TEST: the halt came back\n");
		return 1;
	}
	pk_mp_reset();
	pk_mp_services().set_preempt(true);			// the tests are of the default, whatever SS_PK_PREEMPT says

	PKT(pkt_call(15) == CALL_DONE);
	const uint32 q = g[4];
	PKT(pkt_call(20, 10, 0) == CALL_DONE);
	const uint32 sem = g[5];

	pkt_blue_waits(q, sem);
	pkt_blue_watch(q, sem);
	pkt_tasks(q, sem);
	pkt_event();
	pkt_kept_vectors();

	// The idle check finds nothing wrong
	PkMp::TaskCounts n;
	PKT(pk_mp_services().check(n, stderr) == 0);
	PKT(pk_mp_services().stats.over_1s == 1);		// test 4's sleep, and no other

	pk_mp_reset();
	fprintf(stderr, "PK-TEST: %s\n", pkt_failures ? "FAILED" : "all tests passed");
	return pkt_failures ? 1 : 0;
}
