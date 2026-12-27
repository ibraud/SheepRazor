// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
//
// Tests of the pseudo-kernel's MP services (SheepRazor/src/include/pk_mp.h)
// on a machine of their own (fake_pk_host.h): no emulator, no ROM, and a
// clock that only the test and the kernel's sleeps move, so the times are
// exact. The test makes the calls itself, as blue and as each MP task in
// turn: a task "runs" when the scheduler has loaded its registers, and its
// next call is made for it here.
//
// Build and run: tests/newworld/run.sh

#include <stdio.h>
#include <stdint.h>
#include <map>
#include <vector>

#include "pk_layout.h"
#include "fake_pk_host.h"

using K::G;
using K::call;

static int failures = 0;
static int checks = 0;

#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static const uint32_t FOREVER = 0x7fffffff;
static const uint32_t TIMEOUT = (uint32_t)kMPTimeoutErr, BLOCKING = (uint32_t)kMPBlueBlockingErr;
static const uint32_t INVALID = (uint32_t)kMPInvalidIDErr, INSUFFICIENT = (uint32_t)kMPInsufficientResourcesErr;
static const uint32_t DELETED = (uint32_t)kMPDeletedErr;
static const uint32_t BLUE = PK_BLUE;
static const uint64_t MS = 25000;			// time base ticks in a millisecond on the test's machine

static uint32_t make(uint32_t sel)
{
	CHECK(call(sel) == CALL_DONE && G[3] == 0);
	return G[4];
}

static uint32_t make_queue(void) { return make(15); }
static uint32_t make_critical(void) { return make(25); }
static uint32_t make_timer(void) { return make(40); }
static uint32_t make_event(void) { return make(49); }
static uint32_t make_notification(void) { return make(64); }

static uint32_t make_sem(uint32_t maximum, uint32_t initial)
{
	CHECK(call(20, maximum, initial) == CALL_DONE && G[3] == 0);
	return G[5];
}

// A started task: its entry at 0x2000, its stack at 0x8000
static uint32_t make_task(uint32_t end_queue = 0, uint32_t param = 0)
{
	CHECK(call(7, PK_PROCESS, end_queue, 0, 0x700, 0x712, 0x2000, 0x7c0) == CALL_DONE && G[3] == 0);
	const uint32_t id = G[10];
	CHECK(call(8, id, 0, param, 0, 0, 0x8000) == CALL_DONE && G[3] == 0);
	return id;
}

// Blue gives the CPU to the ready tasks; true if `task` runs now
static bool yield_to(uint32_t task)
{
	return call(13) == CALL_SWITCHED && K::cur() == task;
}

// The task that runs ends itself; true if `next` runs now
static bool end_self(uint32_t next)
{
	return call(9, K::cur()) == CALL_SWITCHED && K::cur() == next;
}

// Blue's delay until a time base value (MPDelayUntilSys)
static PkCall delay_until(uint64_t due)
{
	return call(55, (uint32_t)(due >> 32), (uint32_t)due);
}

static void end_test(void)
{
	CHECK(K::check() == 0);
	CHECK(!K::stuck());
}


static void test_queues(void)
{
	K::reset();
	const uint32_t q = make_queue();
	CHECK(q == 0x001a0001);

	// Messages come out in the order they went in
	CHECK(call(17, q, 1, 2, 3) == CALL_DONE && G[3] == 0);
	CHECK(call(17, q, 4, 5, 6) == CALL_DONE && G[3] == 0);
	CHECK(call(17, q, 7, 8, 9) == CALL_DONE && G[3] == 0);
	CHECK(call(18, q) == CALL_DONE && G[3] == 0 && G[4] == 1 && G[5] == 2 && G[6] == 3);
	CHECK(call(18, q) == CALL_DONE && G[3] == 0 && G[4] == 4 && G[5] == 5 && G[6] == 6);
	CHECK(call(18, q) == CALL_DONE && G[3] == 0 && G[4] == 7 && G[5] == 8 && G[6] == 9);

	// Empty: blue is refused, a poll with kMPTimeoutErr and a wait with kMPBlueBlockingErr
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT);
	K::pass();
	CHECK(call(18, q, 0, 0, 0, 100) == CALL_DONE && G[3] == BLOCKING);
	CHECK(K::sleeps() == 0);

	// IDs of another class, and of nothing
	const uint32_t sem = make_sem(1, 0);
	CHECK(call(17, sem, 1, 2, 3) == CALL_DONE && G[3] == INVALID);
	CHECK(call(18, sem) == CALL_DONE && G[3] == INVALID);
	CHECK(call(18, 0x99990001) == CALL_DONE && G[3] == INVALID);

	// The reserve
	CHECK(call(39, q, 5) == CALL_DONE && G[3] == 0);
	CHECK(call(39, q, (uint32_t)-1) == CALL_DONE && G[3] == INSUFFICIENT);
	CHECK(call(39, sem, 1) == CALL_DONE && G[3] == INVALID);

	// Deleted once
	CHECK(call(16, sem) == CALL_DONE && G[3] == INVALID);
	CHECK(call(16, q) == CALL_DONE && G[3] == 0);
	CHECK(call(16, q) == CALL_DONE && G[3] == INVALID);
	CHECK(call(17, q, 1, 2, 3) == CALL_DONE && G[3] == INVALID);

	// The page queue is there from the start
	CHECK(call(17, PK_PAGE_QUEUE, 1, 1, 1) == CALL_DONE && G[3] == 0);
	end_test();
}

static void test_queue_waiters(void)
{
	K::reset();
	const uint32_t q = make_queue();
	const uint32_t ta = make_task(), tb = make_task();
	const uint64_t t0 = K::now_us();

	// ta waits for ever, tb for 20 ms; then blue runs again, its yield over
	CHECK(yield_to(ta));
	CHECK(call(18, q, 0, 0, 0, FOREVER) == CALL_SWITCHED && K::cur() == tb);
	CHECK(call(18, q, 0, 0, 0, 20) == CALL_SWITCHED && K::cur() == BLUE);
	CHECK(G[3] == 0 && K::pc() == 0x1004);
	CHECK(K::waiters() == 2 && K::first(q) == ta);
	CHECK(K::state(ta) == T_WAITING && K::state(tb) == T_WAITING);

	// A message goes to the task that has waited longest, not into the queue
	CHECK(call(17, q, 0xa, 0xb, 0xc) == CALL_DONE && G[3] == 0);
	CHECK(K::state(ta) == T_READY && K::state(tb) == T_WAITING && K::first(q) == tb);
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT);

	// Blue delays 100 ms: ta runs with the message; tb's wait ends after its
	// 20 ms, on time; blue's delay goes on to its end
	CHECK(delay_until(K::tb() + 100 * MS) == CALL_SWITCHED && K::cur() == ta);
	CHECK(G[3] == 0 && G[4] == 0xa && G[5] == 0xb && G[6] == 0xc && K::pc() == 0x1004);
	CHECK(end_self(tb));
	CHECK(G[3] == TIMEOUT && K::now_us() == t0 + 20000);
	CHECK(K::waiters() == 0);
	CHECK(end_self(BLUE));
	CHECK(G[3] == 0 && K::now_us() == t0 + 100000 && K::pc() == 0x1004);
	end_test();
}

static void test_semaphores(void)
{
	K::reset();
	CHECK(call(20, 1, 2) == CALL_DONE && G[3] == INSUFFICIENT);		// more than its maximum
	const uint32_t s = make_sem(2, 1);
	const uint32_t q = make_queue();

	CHECK(call(23, s) == CALL_DONE && G[3] == 0);
	CHECK(call(23, s) == CALL_DONE && G[3] == TIMEOUT);
	K::pass();
	CHECK(call(23, s, 50) == CALL_DONE && G[3] == BLOCKING);

	// It counts up to its maximum and no further
	for (int i = 0; i < 3; i++)
		CHECK(call(22, s) == CALL_DONE && G[3] == 0);
	CHECK(call(23, s) == CALL_DONE && G[3] == 0);
	CHECK(call(23, s) == CALL_DONE && G[3] == 0);
	K::pass();
	CHECK(call(23, s) == CALL_DONE && G[3] == TIMEOUT);

	CHECK(call(22, q) == CALL_DONE && G[3] == INVALID);
	CHECK(call(23, q) == CALL_DONE && G[3] == INVALID);

	// Three tasks wait; a signal wakes the first to have waited and is not counted
	const uint32_t t1 = make_task(), t2 = make_task(), t3 = make_task();
	CHECK(yield_to(t1));
	CHECK(call(23, s, FOREVER) == CALL_SWITCHED && K::cur() == t2);
	CHECK(call(23, s, FOREVER) == CALL_SWITCHED && K::cur() == t3);
	CHECK(call(23, s, FOREVER) == CALL_SWITCHED && K::cur() == BLUE);
	CHECK(K::waiters() == 3 && K::first(s) == t1);
	CHECK(call(22, s) == CALL_DONE && G[3] == 0);
	CHECK(K::state(t1) == T_READY && K::state(t2) == T_WAITING && K::state(t3) == T_WAITING && K::first(s) == t2);
	CHECK(call(23, s) == CALL_DONE && G[3] == TIMEOUT);

	// Deleted: the others get kMPDeletedErr, in the order they waited
	CHECK(call(21, q) == CALL_DONE && G[3] == INVALID);
	CHECK(call(21, s) == CALL_DONE && G[3] == 0);
	CHECK(K::waiters() == 0 && K::state(t2) == T_READY && K::state(t3) == T_READY);
	CHECK(yield_to(t1));
	CHECK(G[3] == 0);
	CHECK(end_self(t2));
	CHECK(G[3] == DELETED);
	CHECK(call(23, s, FOREVER) == CALL_DONE && G[3] == INVALID);
	CHECK(end_self(t3));
	CHECK(G[3] == DELETED);
	CHECK(end_self(BLUE));
	end_test();
}

static void test_critical_regions(void)
{
	K::reset();
	const uint32_t c = make_critical();

	// The same owner and key nest; another key waits
	CHECK(call(27, c, 0, 0x11) == CALL_DONE && G[3] == 0);
	CHECK(call(27, c, 0, 0x11) == CALL_DONE && G[3] == 0);
	CHECK(call(27, c, 0, 0x22) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(call(28, c, 0x22) == CALL_DONE && G[3] == INSUFFICIENT);
	CHECK(call(28, c, 0x11) == CALL_DONE && G[3] == 0);

	// A task waits for it; blue's last exit hands it over, with the task's key
	const uint32_t t = make_task();
	CHECK(yield_to(t));
	CHECK(call(27, c, FOREVER, 0x33) == CALL_SWITCHED && K::cur() == BLUE);
	CHECK(K::state(t) == T_WAITING && K::first(c) == t);
	CHECK(call(28, c, 0x11) == CALL_DONE && G[3] == 0);
	CHECK(K::state(t) == T_READY && K::waiters() == 0);
	CHECK(call(27, c, 0, 0x11) == CALL_DONE && G[3] == TIMEOUT);		// it is the task's now
	CHECK(yield_to(t));
	CHECK(G[3] == 0);
	CHECK(call(27, c, 0, 0x33) == CALL_DONE && G[3] == 0);			// nests for the task
	CHECK(call(28, c, 0x33) == CALL_DONE && G[3] == 0);
	CHECK(call(28, c, 0x33) == CALL_DONE && G[3] == 0);
	CHECK(call(28, c, 0x33) == CALL_DONE && G[3] == INSUFFICIENT);	// nobody is in it
	CHECK(end_self(BLUE));

	// A task that is not in the region exits it: refused with
	// kMPInsufficientResourcesErr, as the MP API documents, and the region
	// is as it was: still blue's, at the same depth, and blue's exit works.
	// The kernel knows who is in by the key, which the guest's MP library
	// keeps per task (blue's is 1 on 9.2.2) and passes to both calls.
	CHECK(call(27, c, 0, 0x11) == CALL_DONE && G[3] == 0);
	const uint32_t t2 = make_task();
	CHECK(yield_to(t2));
	K::host.last_log[0] = 0;
	CHECK(call(28, c, 0x55) == CALL_DONE && G[3] == INSUFFICIENT);
	CHECK(strstr(K::host.last_log, "refused") && strstr(K::host.last_log, "key 00000055") && strstr(K::host.last_log, "depth 1"));	// PK_LOG says so
	const PkObj *region = K::mp.object(c);
	CHECK(region && region->crit.depth == 1 && region->crit.owner == BLUE && region->crit.key == 0x11);
	CHECK(K::cur() == t2 && K::waiters() == 0);
	CHECK(call(27, c, 0, 0x55) == CALL_DONE && G[3] == TIMEOUT);		// nor can it enter
	CHECK(end_self(BLUE));
	CHECK(G[3] == 0);
	CHECK(call(28, c, 0x11) == CALL_DONE && G[3] == 0);
	CHECK(K::mp.object(c)->crit.depth == 0);

	CHECK(call(27, c, 0, 0x44) == CALL_DONE && G[3] == 0);
	CHECK(call(27, 0x12340001, 0, 0x44) == CALL_DONE && G[3] == INVALID);
	CHECK(call(28, 0x12340001, 0x44) == CALL_DONE && G[3] == INVALID);
	CHECK(call(26, c) == CALL_DONE && G[3] == 0);
	CHECK(call(28, c, 0x44) == CALL_DONE && G[3] == INVALID);
	end_test();
}

static void test_event_groups(void)
{
	K::reset();
	const uint32_t e = make_event();

	// Flags gather until a wait takes them all
	CHECK(call(52, e) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(call(51, e, 0x05) == CALL_DONE && G[3] == 0);
	CHECK(call(51, e, 0x12) == CALL_DONE && G[3] == 0);
	CHECK(call(52, e) == CALL_DONE && G[3] == 0 && G[4] == 0x17);
	K::pass();
	CHECK(call(52, e, 0, 30) == CALL_DONE && G[3] == BLOCKING);

	// A task that waits takes them at the post
	const uint32_t t = make_task();
	CHECK(yield_to(t));
	CHECK(call(52, e, 0, FOREVER) == CALL_SWITCHED && K::cur() == BLUE);
	CHECK(call(51, e, 0x40) == CALL_DONE && G[3] == 0);
	CHECK(K::state(t) == T_READY);
	CHECK(call(52, e) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(yield_to(t));
	CHECK(G[3] == 0 && G[4] == 0x40);
	CHECK(end_self(BLUE));

	CHECK(call(51, 0x12340001, 1) == CALL_DONE && G[3] == INVALID);
	CHECK(call(52, 0x12340001) == CALL_DONE && G[3] == INVALID);
	CHECK(call(54, 0x12340001, 1) == CALL_DONE && G[3] == INVALID);
	CHECK(call(50, e) == CALL_DONE && G[3] == 0);
	CHECK(call(51, e, 1) == CALL_DONE && G[3] == INVALID);
	end_test();
}

// Event groups with an SWI level interrupt the 68k emulator
static void test_software_interrupts(void)
{
	K::reset();
	const uint32_t POST = 0x00f00000, CLEAR = 0x00300000, BITS = POST & CLEAR;
	K::set_mem(PK_KDP_POST_INT_MASK, POST);
	K::set_mem(PK_KDP_CLEAR_INT_MASK, CLEAR);

	// With no level table, the one posted group's ID is in the context block
	const uint32_t ea = make_event(), eb = make_event();
	CHECK(call(54, ea, 3) == CALL_DONE && G[3] == 0);
	CHECK(call(54, eb, 3) == CALL_DONE && G[3] == 0);
	CHECK(call(51, ea, 1) == CALL_DONE && G[3] == 0);
	CHECK(K::mem(PK_ECB_SWI) == ea && K::posted() == BITS);
	K::set_cr(0x80000000);
	K::deliver();
	CHECK(K::cr() == (0x80000000 | BITS) && K::posted() == 0);
	CHECK(call(51, eb, 1) == CALL_DONE && G[3] == 0);				// one is posted already: not this one
	CHECK(K::mem(PK_ECB_SWI) == ea && K::posted() == 0);
	CHECK(call(52, eb) == CALL_DONE && G[3] == 0 && G[4] == 1);		// its flags are there all the same
	CHECK(K::mem(PK_ECB_SWI) == ea);
	CHECK(call(52, ea) == CALL_DONE && G[3] == 0 && G[4] == 1);		// the wait takes the post back
	CHECK(K::mem(PK_ECB_SWI) == 0);

	// With a table: each level's group in its cell, the highest level in the context block
	const uint32_t tbl = PK_EDP + 0x400;
	K::set_mem(PK_ECB_SWI_TABLE, 0x400);
	const uint32_t e2 = make_event(), e5 = make_event(), e3 = make_event();
	CHECK(call(54, e2, 2) == CALL_DONE && call(54, e5, 5) == CALL_DONE && call(54, e3, 3) == CALL_DONE);
	K::set_cr(0);
	CHECK(call(51, e2, 1) == CALL_DONE && G[3] == 0);
	CHECK(K::mem(tbl + 4 * 2) == e2 && K::mem(PK_ECB_SWI) == 2 && K::posted() == BITS);
	// While an alternate context runs, the emulator's CR is left alone
	K::set_alt(true);
	K::deliver();
	CHECK(K::cr() == 0 && K::posted() == BITS);
	K::set_alt(false);
	K::deliver();
	CHECK(K::cr() == BITS && K::posted() == 0);
	CHECK(call(51, e5, 1) == CALL_DONE && G[3] == 0);
	CHECK(K::mem(tbl + 4 * 5) == e5 && K::mem(PK_ECB_SWI) == 5 && K::posted() == BITS);
	K::deliver();
	CHECK(call(51, e3, 1) == CALL_DONE && G[3] == 0);				// below the highest: its cell only
	CHECK(K::mem(tbl + 4 * 3) == e3 && K::mem(PK_ECB_SWI) == 5 && K::posted() == 0);
	CHECK(call(51, e5, 2) == CALL_DONE && G[3] == 0);				// posted already
	CHECK(K::posted() == 0);
	CHECK(call(52, e5) == CALL_DONE && G[3] == 0 && G[4] == 3);
	CHECK(K::mem(tbl + 4 * 5) == 0 && K::mem(PK_ECB_SWI) == 3);
	CHECK(call(52, e3) == CALL_DONE && G[4] == 1 && K::mem(tbl + 4 * 3) == 0 && K::mem(PK_ECB_SWI) == 2);
	CHECK(call(52, e2) == CALL_DONE && G[4] == 1 && K::mem(tbl + 4 * 2) == 0 && K::mem(PK_ECB_SWI) == 0);

	// Levels are 1 to 7
	const uint32_t e0 = make_event(), e9 = make_event();
	CHECK(call(54, e0, 0) == CALL_DONE && call(54, e9, 9) == CALL_DONE);
	CHECK(call(51, e0, 1) == CALL_DONE && K::mem(tbl + 4 * 1) == e0 && K::mem(PK_ECB_SWI) == 1);
	CHECK(call(51, e9, 1) == CALL_DONE && K::mem(tbl + 4 * 7) == e9 && K::mem(PK_ECB_SWI) == 7);
	CHECK(call(52, e9) == CALL_DONE && call(52, e0) == CALL_DONE && K::mem(PK_ECB_SWI) == 0);
	K::deliver();

	// A post by a task while blue sleeps wakes blue, with the bits in its CR
	const uint32_t q = make_queue(), s = make_sem(1, 0);
	const uint32_t t = make_task();
	K::set_cr(0);
	const uint64_t t0 = K::now_us();
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(call(18, q) == CALL_SWITCHED && K::cur() == t);			// blue sleeps; the task was ready
	// at once: an interrupt for the 68k comes before the task that posted it
	CHECK(call(51, e5, 8) == CALL_SWITCHED && K::cur() == BLUE);
	CHECK(G[3] == TIMEOUT && K::now_us() == t0 && K::sleeps() == 0);
	CHECK(K::cr() == BITS && K::posted() == 0 && K::state(t) == T_READY);
	CHECK(call(52, e5) == CALL_DONE && G[4] == 8);
	// the task goes on after its call, with the call's result
	CHECK(yield_to(t) && G[3] == 0 && K::pc() == 0x1004);
	CHECK(call(23, s, FOREVER) == CALL_SWITCHED && K::cur() == BLUE);
	CHECK(call(9, t) == CALL_DONE && G[3] == 0);
	end_test();
}

static void test_timers(void)
{
	K::reset();
	const uint32_t q = make_queue(), s = make_sem(10, 0), e = make_event();

	// One shot, for a duration, to a queue: blue's second poll sleeps until
	// it is due, and the message is there
	uint32_t tm = make_timer();
	CHECK(call(30, tm, q, 0x11, 0x22, 0x33) == CALL_DONE && G[3] == 0);
	uint64_t t0 = K::now_us();
	CHECK(call(31, tm, 50, 0, 4) == CALL_DONE && G[3] == 0);
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(call(18, q) == CALL_SWITCHED && G[3] == TIMEOUT && K::cur() == BLUE);
	CHECK(K::now_us() == t0 + 50000 && K::sleeps() == 1);
	CHECK(call(18, q) == CALL_DONE && G[3] == 0 && G[4] == 0x11 && G[5] == 0x22 && G[6] == 0x33);
	CHECK(call(31, tm, 50, 0, 4) == CALL_DONE && G[3] == INVALID);	// fired, and not kept: gone

	// Blue watches every object it asked for: the timer's post to the queue
	// ends a sleep begun at the semaphore
	tm = make_timer();
	CHECK(call(30, tm, q, 7, 8, 9) == CALL_DONE && G[3] == 0);
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(call(23, s) == CALL_DONE && G[3] == TIMEOUT);
	t0 = K::now_us();
	CHECK(call(31, tm, (uint32_t)-1500, 0, 4) == CALL_DONE && G[3] == 0);	// 1500 microseconds
	CHECK(call(23, s) == CALL_SWITCHED && G[3] == TIMEOUT && K::now_us() == t0 + 1500);
	CHECK(call(18, q) == CALL_DONE && G[3] == 0 && G[4] == 7);

	// Kept, at an absolute time, to a semaphore; cancelled with the time left
	tm = make_timer();
	CHECK(call(30, tm, s) == CALL_DONE && G[3] == 0);
	t0 = K::now_us();
	const uint64_t at = K::tb() + 100 * MS;
	CHECK(call(31, tm, (uint32_t)(at >> 32), (uint32_t)at, 1) == CALL_DONE && G[3] == 0);
	K::advance_us(30000);
	CHECK(call(32, tm) == CALL_DONE && G[3] == 0 && G[4] == 0 && G[5] == 70 * MS);
	K::advance_us(200000);
	K::pass();
	CHECK(call(23, s) == CALL_DONE && G[3] == TIMEOUT);				// cancelled: nothing came
	CHECK(call(32, tm) == CALL_DONE && G[3] == 0 && G[4] == 0 && G[5] == 0);

	// Armed again by a delta: from the time it was last armed for, not from now
	CHECK(call(31, tm, 0, (uint32_t)(250 * MS), 3) == CALL_DONE && G[3] == 0);	// 100 + 250 ms after t0
	K::advance_us(119999);											// 349.999 ms after t0
	K::pass();
	CHECK(call(23, s) == CALL_DONE && G[3] == TIMEOUT);
	K::advance_us(1);
	CHECK(call(23, s) == CALL_DONE && G[3] == 0);
	CHECK(K::now_us() == t0 + 350000);
	CHECK(call(31, tm, 0, (uint32_t)(10 * MS), 3) == CALL_DONE && G[3] == 0);	// kept: it is still there
	K::advance_us(10000);
	CHECK(call(23, s) == CALL_DONE && G[3] == 0);

	// A duration of for ever is never due
	CHECK(call(31, tm, FOREVER, 0, 5) == CALL_DONE && G[3] == 0);
	K::advance_us(3600000000ull);
	K::pass();
	CHECK(call(23, s) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(call(32, tm) == CALL_DONE && G[3] == 0 && G[4] == 0 && G[5] == 0);

	// To an event group, with its flags; one target of each kind
	CHECK(call(30, tm, e, 0x5) == CALL_DONE && G[3] == 0);
	CHECK(call(31, tm, 1, 0, 5) == CALL_DONE && G[3] == 0);
	K::advance_us(1000);
	CHECK(call(52, e) == CALL_DONE && G[3] == 0 && G[4] == 0x5);
	CHECK(call(23, s) == CALL_DONE && G[3] == 0);					// the semaphore is still its target too

	// A task's wait is ended by a timer's post while blue sleeps
	const uint32_t t = make_task();
	const uint32_t s2 = make_sem(1, 0);
	CHECK(call(30, tm, s2) == CALL_DONE && G[3] == 0);
	CHECK(yield_to(t));
	CHECK(call(23, s2, FOREVER) == CALL_SWITCHED && K::cur() == BLUE);
	t0 = K::now_us();
	CHECK(call(31, tm, 40, 0, 5) == CALL_DONE && G[3] == 0);
	CHECK(delay_until(K::tb() + 500 * MS) == CALL_SWITCHED && K::cur() == t);
	CHECK(G[3] == 0 && K::now_us() == t0 + 40000);
	CHECK(end_self(BLUE));
	CHECK(K::now_us() == t0 + 500000);

	// What is not a timer, and what a timer cannot post to
	CHECK(call(30, tm, 0x12340001) == CALL_DONE && G[3] == INVALID);
	CHECK(call(30, tm, tm) == CALL_DONE && G[3] == INVALID);
	CHECK(call(30, q, q) == CALL_DONE && G[3] == INVALID);
	CHECK(call(31, q, 1, 0, 4) == CALL_DONE && G[3] == INVALID);
	CHECK(call(32, q) == CALL_DONE && G[3] == INVALID);
	CHECK(call(41, q) == CALL_DONE && G[3] == INVALID);
	CHECK(call(41, tm) == CALL_DONE && G[3] == 0);
	CHECK(call(41, tm) == CALL_DONE && G[3] == INVALID);
	end_test();
}

static void test_notifications(void)
{
	K::reset();
	const uint32_t n = make_notification();
	const uint32_t q = make_queue(), s = make_sem(5, 0), e = make_event();

	CHECK(call(66, n, q, 1, 2, 3) == CALL_DONE && G[3] == 0);
	CHECK(call(66, n, s) == CALL_DONE && G[3] == 0);
	CHECK(call(66, n, e, 0x9) == CALL_DONE && G[3] == 0);
	CHECK(call(66, n, 0x12340001) == CALL_DONE && G[3] == INVALID);
	CHECK(call(66, q, q) == CALL_DONE && G[3] == INVALID);

	// Caused: each target gets its post, and the notification stays
	CHECK(call(67, n) == CALL_DONE && G[3] == 0);
	CHECK(call(67, n) == CALL_DONE && G[3] == 0);
	CHECK(call(18, q) == CALL_DONE && G[3] == 0 && G[4] == 1 && G[5] == 2 && G[6] == 3);
	CHECK(call(18, q) == CALL_DONE && G[3] == 0 && G[4] == 1);
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(call(23, s) == CALL_DONE && G[3] == 0);
	CHECK(call(23, s) == CALL_DONE && G[3] == 0);
	CHECK(call(23, s) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(call(52, e) == CALL_DONE && G[3] == 0 && G[4] == 0x9);

	// A target that is gone is passed over
	CHECK(call(16, q) == CALL_DONE && G[3] == 0);
	CHECK(call(67, n) == CALL_DONE && G[3] == 0);
	CHECK(call(23, s) == CALL_DONE && G[3] == 0);

	CHECK(call(128, n, 4) == CALL_DONE && G[3] == 0);
	CHECK(call(128, n, 9) == CALL_DONE && G[3] == 0);
	CHECK(call(128, n, 5) == CALL_DONE && G[3] == (uint32_t)kParamErrMP);
	CHECK(call(128, s, 4) == CALL_DONE && G[3] == INVALID);
	CHECK(call(67, s) == CALL_DONE && G[3] == INVALID);
	CHECK(call(65, n) == CALL_DONE && G[3] == 0);
	CHECK(call(67, n) == CALL_DONE && G[3] == INVALID);
	end_test();
}

static void test_tasks(void)
{
	K::reset();
	const uint32_t endq = make_queue();

	// Created, then started once
	CHECK(call(7, 0x77770001, endq, 0, 0x700, 0x712, 0x2000, 0x7c0) == CALL_DONE && G[3] == INVALID);
	CHECK(call(7, PK_PROCESS, endq, 0, 0x700, 0x712, 0x2000, 0x7c0) == CALL_DONE && G[3] == 0);
	const uint32_t t = G[10];
	CHECK(t == 0x001b0001 && K::state(t) == T_CREATED);
	CHECK(make_queue() == 0x001d0001);		// the task's page-fault semaphore has the ID between
	CHECK(call(8, t, 0, 0xabc, 0, 0, 0x8000) == CALL_DONE && G[3] == 0);
	CHECK(K::state(t) == T_READY);
	CHECK(call(8, t, 0, 0xabc, 0, 0, 0x8000) == CALL_DONE && G[3] == INSUFFICIENT);
	CHECK(call(8, endq) == CALL_DONE && G[3] == INVALID);

	// Who runs, and labels
	CHECK(call(11) == CALL_DONE && G[3] == 1);
	CHECK(call(11, t) == CALL_DONE && G[3] == 0);
	CHECK(call(11, BLUE) == CALL_DONE && G[3] == 1);
	CHECK(call(12) == CALL_DONE && G[3] == BLUE && G[4] == 0);
	CHECK(call(63, BLUE, 0x626c7565) == CALL_DONE && G[3] == 0);
	CHECK(call(12) == CALL_DONE && G[3] == BLUE && G[4] == 0x626c7565);
	CHECK(call(63, t, 0x7461736b) == CALL_DONE && G[3] == 0);
	CHECK(call(63, endq, 1) == CALL_DONE && G[3] == INVALID);
	CHECK(call(126, t) == CALL_DONE && G[3] == 0);
	CHECK(call(126, endq) == CALL_DONE && G[3] == INVALID);

	// MPDelayUntil is not for blue
	CHECK(call(33, 0, 5) == CALL_DONE && G[3] == BLOCKING);

	// Its first run: the registers it was created and started with
	const uint64_t t0 = K::now_us();
	CHECK(yield_to(t));
	CHECK(G[1] == 0x8000 && G[2] == 0x7c0 && G[3] == 0xabc && G[12] == 0x712 && K::pc() == 0x2000);
	CHECK(G[0] == 0 && G[4] == 0 && G[31] == 0);
	CHECK(call(12) == CALL_DONE && G[3] == t && G[4] == 0x7461736b);
	CHECK(call(11) == CALL_DONE && G[3] == 0);
	CHECK(call(99, PK_PROCESS) == CALL_DONE && G[3] == INSUFFICIENT);	// only blue may
	// Blue yielded and can run: the task's yield gives it the CPU back, and
	// with the task the only other one blue's next yield goes to it
	CHECK(call(13) == CALL_SWITCHED && K::cur() == BLUE && G[3] == 0 && K::pc() == 0x1004);
	CHECK(yield_to(t) && G[3] == 0);

	// The task delays 30 ms and blue 100 ms: each runs again on time
	const uint64_t due = K::tb() + 30 * MS;
	CHECK(call(33, (uint32_t)(due >> 32), (uint32_t)due) == CALL_SWITCHED && K::cur() == BLUE);
	CHECK(K::state(t) == T_DELAYED && K::now_us() == t0);
	CHECK(delay_until(K::tb() + 100 * MS) == CALL_SWITCHED && K::cur() == t);
	CHECK(G[3] == 0 && K::now_us() == t0 + 30000 && K::pc() == 0x1004);

	// Its end is posted to its queue
	CHECK(end_self(BLUE));
	CHECK(G[3] == 0 && K::now_us() == t0 + 100000);
	CHECK(K::state(t) == -1);
	CHECK(call(18, endq) == CALL_DONE && G[3] == 0 && G[4] == 0x700 && G[5] == 0 && G[6] == 0);
	CHECK(call(9, t) == CALL_DONE && G[3] == INVALID);

	// Ended by another, ready or waiting
	const uint32_t t2 = make_task(endq), t3 = make_task();
	const uint32_t s = make_sem(1, 0);
	CHECK(call(9, t2) == CALL_DONE && G[3] == 0);
	CHECK(call(18, endq) == CALL_DONE && G[3] == 0 && G[4] == 0x700);
	CHECK(yield_to(t3));
	CHECK(call(23, s, FOREVER) == CALL_SWITCHED && K::cur() == BLUE);
	CHECK(K::waiters() == 1);
	CHECK(call(9, t3) == CALL_DONE && G[3] == 0);
	CHECK(K::waiters() == 0 && K::state(t3) == -1);
	CHECK(call(22, s) == CALL_DONE && G[3] == 0);
	CHECK(call(23, s) == CALL_DONE && G[3] == 0);					// the signal was counted: nobody waited

	// Ready tasks take turns in the order they became ready, and blue,
	// which yielded, with them: a yield is a place at the end of the queue
	const uint32_t a = make_task(), b = make_task(), c = make_task();
	CHECK(yield_to(a));
	CHECK(call(13) == CALL_SWITCHED && K::cur() == b);
	CHECK(call(13) == CALL_SWITCHED && K::cur() == c);
	CHECK(call(13) == CALL_SWITCHED && K::cur() == BLUE);
	CHECK(yield_to(a));
	CHECK(end_self(b));
	CHECK(end_self(c));
	CHECK(end_self(BLUE));
	CHECK(call(13) == CALL_DONE && G[3] == 0);						// nobody else is ready
	end_test();
}

// What ends blue's sleep, and when
static void test_blue_sleep(void)
{
	K::reset();
	const uint32_t q = make_queue(), s = make_sem(1, 0);

	// A poll: at once the first time; the second sleeps until a kick, and
	// the answer is the same
	uint64_t t0 = K::now_us();
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT && K::sleeps() == 0);
	K::kick_at(t0 + 150000);
	CHECK(call(18, q) == CALL_SWITCHED && G[3] == TIMEOUT && K::cur() == BLUE);
	CHECK(K::now_us() == t0 + 150000 && K::pc() == 0x1004 && K::sleeps() == 1);
	// after the sleep blue asks afresh: at once again
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT && K::sleeps() == 1);

	// A kick that came before the sleep is not lost
	K::kick_now();
	CHECK(call(18, q) == CALL_SWITCHED && G[3] == TIMEOUT && K::now_us() == t0 + 150000);

	// A wait with a duration ends when the duration is up: milliseconds, or
	// microseconds when negative
	CHECK(call(23, s, 80) == CALL_DONE && G[3] == BLOCKING);
	t0 = K::now_us();
	CHECK(call(23, s, 80) == CALL_SWITCHED && G[3] == BLOCKING && K::now_us() == t0 + 80000);
	CHECK(call(23, s, (uint32_t)-30000) == CALL_DONE && G[3] == BLOCKING);
	CHECK(call(23, s, (uint32_t)-30000) == CALL_SWITCHED && G[3] == BLOCKING && K::now_us() == t0 + 110000);

	// A wait for ever and a poll have no time that ends the sleep
	CHECK(call(23, s, FOREVER) == CALL_DONE && G[3] == BLOCKING);
	t0 = K::now_us();
	K::kick_at(t0 + 5000000);
	CHECK(call(23, s, FOREVER) == CALL_SWITCHED && G[3] == BLOCKING && K::now_us() == t0 + 5000000);
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT);
	K::kick_at(t0 + 9000000);
	CHECK(call(18, q) == CALL_SWITCHED && G[3] == TIMEOUT && K::now_us() == t0 + 9000000);

	// A host interrupt nobody has taken: no sleep
	K::set_host_irq(true);
	unsigned n = K::sleeps();
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(call(18, q) == CALL_SWITCHED && G[3] == TIMEOUT && K::sleeps() == n);
	K::set_host_irq(false);

	// A post by blue itself to something it watches: no sleep
	CHECK(call(23, s) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(call(22, s) == CALL_DONE && G[3] == 0);
	CHECK(call(18, q) == CALL_SWITCHED && G[3] == TIMEOUT && K::sleeps() == n);
	CHECK(call(23, s) == CALL_DONE && G[3] == 0);

	// A watched object that is deleted ends the sleep
	const uint32_t qd = make_queue();
	CHECK(call(18, qd) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(call(16, qd) == CALL_DONE && G[3] == 0);
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(call(18, q) == CALL_SWITCHED && G[3] == TIMEOUT && K::sleeps() == n);
	CHECK(call(18, qd) == CALL_DONE && G[3] == INVALID);

	// A host interrupt taken in between: blue is answered at once again
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT);
	K::pass();
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT && K::sleeps() == n);
	K::pass();

	// A delay ends on time, after 2 s at most, at once for a time gone by,
	// and early at a kick
	t0 = K::now_us();
	CHECK(delay_until(K::tb() + 7 * MS) == CALL_SWITCHED && K::cur() == BLUE);
	CHECK(G[3] == 0 && K::now_us() == t0 + 7000 && K::pc() == 0x1004);
	CHECK(delay_until(K::tb() + 10000 * MS) == CALL_SWITCHED && K::now_us() == t0 + 2007000);
	n = K::sleeps();
	CHECK(delay_until(1) == CALL_SWITCHED && K::now_us() == t0 + 2007000 && K::sleeps() == n);
	K::kick_at(t0 + 2307000);
	CHECK(delay_until(K::tb() + 1000 * MS) == CALL_SWITCHED && G[3] == 0 && K::now_us() == t0 + 2307000);

	// With nothing to run the machine sleeps an hour at a time at most
	const uint32_t t = make_task();
	CHECK(yield_to(t));
	t0 = K::now_us();
	const uint64_t due = K::tb() + 3 * 3600 * 1000 * MS;
	CHECK(call(33, (uint32_t)(due >> 32), (uint32_t)due) == CALL_SWITCHED && K::cur() == BLUE);
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT);
	n = K::sleeps();
	CHECK(call(18, q) == CALL_SWITCHED && K::cur() == t);
	CHECK(K::now_us() == t0 + 3 * 3600000000ull && K::sleeps() == n + 3);
	K::kick_at(t0 + 4 * 3600000000ull);
	CHECK(end_self(BLUE));
	CHECK(G[3] == TIMEOUT && K::now_us() == t0 + 4 * 3600000000ull);
	end_test();
}

static void test_ids(void)
{
	K::reset();
	CHECK(call(3) == CALL_DONE && G[3] == 1);						// one processor
	CHECK(call(62, 0, 0) == CALL_DONE && G[3] == 0 && G[4] == PK_CPU);
	CHECK(call(62, 0, PK_CPU) == CALL_DONE && G[3] == INVALID);
	CHECK(call(46) == CALL_DONE && G[3] == (uint32_t)kMPNoCpuPluginErr && G[4] == 0);

	// What is there from the start, by class
	CHECK(call(37, ID_PROCESS, 0) == CALL_DONE && G[3] == 0 && G[4] == PK_PROCESS);
	CHECK(call(37, ID_PROCESS, PK_PROCESS) == CALL_DONE && G[3] == INVALID && G[4] == 0);
	CHECK(call(37, ID_TASK, 0) == CALL_DONE && G[3] == 0 && G[4] == BLUE);
	CHECK(call(37, ID_AREA, 0) == CALL_DONE && G[3] == 0 && G[4] == PK_RAM_AREA);
	CHECK(call(37, ID_TIMER, 0) == CALL_DONE && G[3] == INVALID && G[4] == 0);

	// Each class in ID order
	const uint32_t q1 = make_queue(), s = make_sem(1, 1), q2 = make_queue();
	CHECK(call(37, ID_QUEUE, 0) == CALL_DONE && G[4] == PK_PAGE_QUEUE);
	CHECK(call(37, ID_QUEUE, PK_PAGE_QUEUE) == CALL_DONE && G[4] == q1);
	CHECK(call(37, ID_QUEUE, q1) == CALL_DONE && G[4] == q2);
	CHECK(call(37, ID_QUEUE, q2) == CALL_DONE && G[3] == INVALID && G[4] == 0);
	CHECK(call(37, ID_SEMAPHORE, 0) == CALL_DONE && G[4] == s);

	// By the process that made them; a task counts for its own process,
	// and blue for the one it was last set to
	CHECK(call(116, PK_PROCESS, ID_QUEUE, 0) == CALL_DONE && G[3] == 0 && G[5] == PK_PAGE_QUEUE);
	CHECK(call(116, PK_PROCESS, ID_QUEUE, PK_PAGE_QUEUE) == CALL_DONE && G[5] == q1);
	CHECK(call(116, PK_PROCESS, ID_QUEUE, q2) == CALL_DONE && G[3] == INVALID && G[5] == 0);
	CHECK(call(116, 0x05550001, ID_QUEUE, 0) == CALL_DONE && G[3] == INVALID);
	CHECK(call(4) == CALL_DONE && G[3] == 0);
	const uint32_t p2 = G[5];
	CHECK(call(116, PK_PROCESS, ID_TASK, 0) == CALL_DONE && G[5] == BLUE);
	CHECK(call(99, q1) == CALL_DONE && G[3] == INVALID);
	CHECK(call(99, p2) == CALL_DONE && G[3] == 0);
	const uint32_t q3 = make_queue();
	CHECK(call(116, p2, ID_QUEUE, 0) == CALL_DONE && G[3] == 0 && G[5] == q3);
	CHECK(call(116, p2, ID_QUEUE, q3) == CALL_DONE && G[3] == INVALID);
	CHECK(call(116, p2, ID_TASK, 0) == CALL_DONE && G[5] == BLUE);
	CHECK(call(116, PK_PROCESS, ID_TASK, 0) == CALL_DONE && G[3] == INVALID);
	const uint32_t t = make_task();
	CHECK(call(116, PK_PROCESS, ID_TASK, 0) == CALL_DONE && G[3] == 0 && G[5] == t);
	CHECK(call(9, t) == CALL_DONE && G[3] == 0);

	// Services that are met with noErr and nothing else, and selectors that are none
	static const uint32_t nothing[] = {10, 58, 59, 82, 94, 100, 132};
	for (size_t i = 0; i < sizeof(nothing) / sizeof(nothing[0]); i++)
		CHECK(call(nothing[i], 0x55) == CALL_DONE && G[3] == 0);
	static const uint32_t unknown[] = {0, 1, 2, 19, 24, 29, 34, 133, 1000, 0xffffffff};
	for (size_t i = 0; i < sizeof(unknown) / sizeof(unknown[0]); i++)
		CHECK(call(unknown[i]) == CALL_UNKNOWN);
	end_test();
}

// The index in an ID is 16 bits: after 65536 objects it comes round, and
// must pass over the IDs still in use
static void test_id_wrap(void)
{
	K::reset();
	const uint32_t q = make_queue();
	CHECK(call(17, q, 0x51, 0x52, 0x53) == CALL_DONE && G[3] == 0);
	bool clash = false, wrapped = false;
	uint32_t last = q;
	for (int i = 0; i < 0x10020; i++) {
		if (call(40) != CALL_DONE || G[3] != 0) {
			clash = true;
			break;
		}
		const uint32_t tm = G[4];
		if (tm == q || tm == PK_PROCESS || tm == BLUE || tm == PK_PAGE_QUEUE || tm == PK_RAM_AREA)
			clash = true;
		if (tm < last)
			wrapped = true;
		last = tm;
		if (call(41, tm) != CALL_DONE || G[3] != 0)
			clash = true;
	}
	CHECK(!clash && wrapped);
	CHECK(last == 0x003f0001);		// index 0x1b + 0x1001f, and five more for the IDs passed over
	CHECK(call(18, q) == CALL_DONE && G[3] == 0 && G[4] == 0x51 && G[6] == 0x53);
	CHECK(call(37, ID_PROCESS, 0) == CALL_DONE && G[4] == PK_PROCESS);
	end_test();
}

static void test_processes(void)
{
	K::reset();
	const uint32_t q = make_queue();
	CHECK(call(4) == CALL_DONE && G[3] == 0);
	const uint32_t p = G[5];
	CHECK(call(37, ID_PROCESS, PK_PROCESS) == CALL_DONE && G[4] == p);

	// Deleted only once terminated and with no task left
	CHECK(call(6, p) == CALL_DONE && G[3] == INSUFFICIENT);
	CHECK(call(7, p, 0, 0, 0x700, 0x712, 0x2000, 0x7c0) == CALL_DONE && G[3] == 0);
	const uint32_t t = G[10];
	CHECK(call(5, p) == CALL_DONE && G[3] == 0);
	CHECK(call(5, p) == CALL_DONE && G[3] == INSUFFICIENT);
	CHECK(call(5, q) == CALL_DONE && G[3] == INVALID);
	CHECK(call(6, p) == CALL_DONE && G[3] == INSUFFICIENT);
	CHECK(call(9, t) == CALL_DONE && G[3] == 0);
	CHECK(call(6, p) == CALL_DONE && G[3] == 0);
	CHECK(call(6, p) == CALL_DONE && G[3] == INVALID);
	end_test();
}

static void test_areas(void)
{
	K::reset();
	const uint32_t q = make_queue();
	const uint32_t RAM = 0x10000000;

	// MPCreateArea(space, PTE config, length, -, flags, base) -> r9
	CHECK(call(72, 0x12340001, 0x55, 0x4000, 0, 0, 0x100000) == CALL_DONE && G[3] == INVALID);
	CHECK(call(72, 0, 0x55, 0x4000, 0, 0, 0x100000) == CALL_DONE && G[3] == 0);
	const uint32_t a = G[9];
	CHECK(call(77, a, 0xbac) == CALL_DONE && G[3] == 0);
	CHECK(call(77, q, 0xbac) == CALL_DONE && G[3] == INVALID);

	// Its record, 16 bytes at a time
	CHECK(call(78, a, 0, 0) == CALL_DONE && G[3] == 0 && G[10] == 16);
	CHECK(G[6] == 1 && G[7] == 1 && G[8] == 0x00030001 && G[9] == 0);
	CHECK(call(78, a, 0, 16) == CALL_DONE && G[3] == 0 && G[10] == 16);
	CHECK(G[6] == 0xbac && G[7] == 0x55 && G[8] == 0xe00c && G[9] == 0x100000);
	CHECK(call(78, a, 0, 32) == CALL_DONE && G[3] == 0 && G[10] == 16);
	CHECK(G[6] == 0x4000 && G[7] == 0 && G[8] == 0 && G[9] == 0x4000);
	CHECK(call(78, a, 0, 48) == CALL_DONE && G[3] == 0 && G[10] == 12);
	CHECK(G[6] == 0x1000 && G[7] == 0 && G[8] == 0);
	CHECK(call(78, a, 0, 60) == CALL_DONE && G[3] == 0 && G[10] == 0);
	CHECK(call(78, a, 0, 2) == CALL_DONE && G[3] == 0 && G[10] == 0);
	CHECK(call(78, q, 0, 0) == CALL_DONE && G[3] == INVALID);
	// All of RAM is one area
	CHECK(call(78, PK_RAM_AREA, 0, 16) == CALL_DONE && G[3] == 0 && G[10] == 16);
	CHECK(G[6] == 0 && G[7] == 7 && G[8] == 0x600c && G[9] == 0);
	CHECK(call(78, PK_RAM_AREA, 0, 32) == CALL_DONE && G[6] == RAM && G[9] == RAM);
	CHECK(call(80, 0, 0x1234) == CALL_DONE && G[3] == 0 && G[5] == PK_RAM_AREA);

	// Pages: a logical address is its physical one, and no other mapping is known
	CHECK(call(85, a, 0x1000, 0x1000) == CALL_DONE && G[3] == 0);
	CHECK(call(85, a, 0x1000, 0x2000) == CALL_UNKNOWN);
	CHECK(call(85, q, 0x1000, 0x1000) == CALL_DONE && G[3] == INVALID);
	CHECK(call(86, a) == CALL_DONE && G[3] == 0);
	CHECK(call(86, q) == CALL_DONE && G[3] == INVALID);
	CHECK(call(93) == CALL_DONE && G[3] == 0 && G[5] == 0x7fff);
	CHECK(call(95, 0, 0, 0, 1, 0x5000) == CALL_DONE && G[3] == 0 && G[4] == PK_RAM_AREA && G[5] == 0x6000 && G[9] == 1 && G[10] == 0);
	CHECK(call(95, 0, 0, 0, 1, RAM - 0x1000) == CALL_DONE && G[5] == 0);
	CHECK(call(95, 0, 0, 0, 0, 0x5000) == CALL_DONE && G[5] == 0);
	end_test();
}

/*
 *  The RAM area where the guest's RAM does not start at 0: at 256 MB, as on
 *  macOS on AArch64 and on Linux, and 192 MB of it. Its record and the
 *  victim pages give addresses inside it.
 */

static void test_ram_area_base(void)
{
	K::reset();
	const uint32_t BASE = 0x10000000, SIZE = 0x0c000000;
	K::host.ram_base_ = BASE;
	K::host.ram_size_ = SIZE;

	// The record: logical base, length
	CHECK(call(78, PK_RAM_AREA, 0, 16) == CALL_DONE && G[3] == 0 && G[10] == 16);
	CHECK(G[6] == 0 && G[7] == 7 && G[8] == 0x600c && G[9] == BASE);
	CHECK(call(78, PK_RAM_AREA, 0, 32) == CALL_DONE && G[3] == 0 && G[6] == SIZE && G[9] == SIZE);
	CHECK(call(80, 0, BASE + 0x1234) == CALL_DONE && G[3] == 0 && G[5] == PK_RAM_AREA);

	// Victim pages: the first page of RAM, the one after a page, and the
	// first again after the last
	CHECK(call(95, 0, 0, 0, 0, 0) == CALL_DONE && G[3] == 0 && G[4] == PK_RAM_AREA && G[5] == BASE);
	CHECK(call(95, 0, 0, 0, 1, BASE) == CALL_DONE && G[5] == BASE + 0x1000);
	CHECK(call(95, 0, 0, 0, 1, BASE + 0x5000) == CALL_DONE && G[5] == BASE + 0x6000);
	CHECK(call(95, 0, 0, 0, 1, BASE + SIZE - 0x1000) == CALL_DONE && G[5] == BASE);
	// Walking from the first page comes back to it, and never leaves RAM
	uint32_t page = BASE, pages = 0;
	bool inside = true;
	do {
		CHECK(call(95, 0, 0, 0, 1, page) == CALL_DONE && G[3] == 0);
		page = G[5];
		inside = inside && page - BASE < SIZE && (page & 0xfff) == 0;
		pages++;
	} while (page != BASE && pages <= SIZE / 0x1000);
	CHECK(inside && pages == SIZE / 0x1000);
	end_test();
}


/*
 *  Sharing the CPU. Whoever runs computes: it makes no call, and counts
 *  its milliseconds in its own r31, so that a register lost at a switch
 *  shows. Time moves 1 ms a step, and the interrupt the scheduler asked
 *  its host for (the alarm) comes when it is due.
 */

struct Shares {
	std::map<uint32_t, unsigned> ms;		// what each one ran
	std::vector<uint32_t> order;			// who ran, in order
	std::vector<unsigned> runs;				// and for how long each time
	unsigned switches;
};

static void compute(Shares &sh, unsigned ms, unsigned tick_every = 0)
{
	for (unsigned i = 0; i < ms; i++) {
		const uint32_t c = K::cur();
		sh.ms[c]++;
		if (sh.order.empty() || sh.order.back() != c) {
			sh.order.push_back(c);
			sh.runs.push_back(0);
		}
		sh.runs.back()++;
		G[31]++;
		K::host.pc_ = 0x4000 + 4 * G[31];
		K::advance_us(1000);
		// A 60 Hz tick, with nothing in it for the 68k once blue has taken it
		const bool tick = tick_every && (i + 1) % tick_every == 0;
		if (tick || (K::alarm() && K::tb() >= K::alarm()))
			sh.switches += K::interrupt(tick);
	}
}

static Shares shares(void)
{
	Shares sh;
	sh.switches = 0;
	return sh;
}

static bool near(unsigned got, unsigned want, unsigned slack)
{
	return got + slack >= want && got <= want + slack;
}

// Blue never yields and two tasks compute: all three take turns, a slice each
static void test_slices(void)
{
	K::reset();
	const uint32_t a = make_task(), b = make_task();
	// Blue's slice counts from the call that made a task ready
	CHECK(K::alarm() == K::tb() + PK_SLICE_MS * MS);
	G[31] = 0;
	Shares sh = shares();
	compute(sh, 300);
	CHECK(sh.ms[BLUE] == 100 && sh.ms[a] == 100 && sh.ms[b] == 100);
	CHECK(sh.order.size() == 30 && sh.switches == 30);
	for (size_t i = 0; i < sh.order.size(); i++) {
		CHECK(sh.order[i] == (i % 3 == 0 ? BLUE : i % 3 == 1 ? a : b));
		CHECK(sh.runs[i] == PK_SLICE_MS);
	}
	// Each one's registers are its own: r31 counted its milliseconds, the
	// pc is where it stopped, and a task's others are as it was started
	CHECK(K::cur() == BLUE && G[31] == 100 && K::pc() == 0x4000 + 4 * 100);
	CHECK(K::mp.task(a)->regs.gpr[31] == 100 && K::mp.task(a)->regs.pc == 0x4000 + 4 * 100);
	CHECK(K::mp.task(b)->regs.gpr[31] == 100 && K::mp.task(b)->regs.gpr[1] == 0x8000);
	CHECK(K::state(a) == T_READY && K::state(b) == T_READY && K::mp.blue_waits_its_turn() == false);
	CHECK(K::sleeps() == 0);

	// A task that ends leaves its share to the others
	compute(sh, 10);						// blue's slice
	CHECK(K::cur() == a);
	CHECK(end_self(b));
	sh = shares();
	compute(sh, 200);
	CHECK(sh.ms[BLUE] == 100 && sh.ms[b] == 100 && sh.ms[a] == 0);
	// The last task ends: blue is alone, and no interrupt is asked for
	while (K::cur() != b)
		compute(sh, 1);
	CHECK(end_self(BLUE));
	CHECK(K::alarm() == 0);
	sh = shares();
	compute(sh, 100);
	CHECK(sh.ms[BLUE] == 100 && sh.switches == 0 && K::alarm() == 0);
	end_test();
}

// MPSetTaskWeight: a task's share is its weight's part of the ready tasks' weights
static void test_weights(void)
{
	K::reset();
	const uint32_t a = make_task(), b = make_task(), q = make_queue();
	CHECK(call(14, a, 300) == CALL_DONE && G[3] == 0);
	CHECK(K::mp.task(a)->weight == 300 && K::mp.task(b)->weight == PK_WEIGHT_DEFAULT);
	CHECK(call(14, q, 300) == CALL_DONE && G[3] == INVALID);
	CHECK(call(14, 0x77770001, 300) == CALL_DONE && G[3] == INVALID);
	Shares sh = shares();
	compute(sh, 500);
	CHECK(sh.ms[BLUE] == 100 && sh.ms[a] == 300 && sh.ms[b] == 100);
	CHECK(sh.runs[1] == 3 * PK_SLICE_MS);

	// Out of range: brought into it. Blue has a weight too.
	while (K::cur() != BLUE)
		compute(sh, 1);
	CHECK(call(14, a, 0) == CALL_DONE && G[3] == 0 && K::mp.task(a)->weight == 1);
	CHECK(call(14, a, 20000) == CALL_DONE && G[3] == 0 && K::mp.task(a)->weight == PK_WEIGHT_MAX);
	CHECK(call(14, a, 50) == CALL_DONE && call(14, b, 50) == CALL_DONE && call(14, BLUE, 200) == CALL_DONE && G[3] == 0);
	while (K::cur() != a)
		compute(sh, 1);
	while (K::cur() != BLUE)
		compute(sh, 1);
	sh = shares();
	compute(sh, 300);
	CHECK(sh.ms[BLUE] == 200 && sh.ms[a] == 50 && sh.ms[b] == 50);

	// The slice's length is the host's to set
	K::mp.set_slice_ms(2);
	sh = shares();
	compute(sh, 300);
	CHECK(near(sh.ms[BLUE], 200, 8) && near(sh.ms[a], 50, 4) && near(sh.ms[b], 50, 4));	// the slice under way was a long one
	CHECK(sh.switches >= 100);
	K::mp.set_slice_ms(PK_SLICE_MS);
	CHECK(call(9, a) == CALL_DONE || K::cur() == a);
	end_test();
}

// Run until `task` has the CPU, then it ends itself; true if someone else runs then
static bool end_self_from(uint32_t task, Shares &sh)
{
	for (int i = 0; i < 1000 && K::cur() != task; i++)
		compute(sh, 1);
	return K::cur() == task && call(9, task) == CALL_SWITCHED && K::cur() != task;
}

// A blocked task takes no turn; woken, it runs before the ready ones that were not blocked
static void test_blocked_and_woken(void)
{
	K::reset();
	const uint32_t s = make_sem(1, 0);
	const uint32_t a = make_task(), b = make_task(), c = make_task();
	Shares sh = shares();
	compute(sh, 10);
	CHECK(K::cur() == a);
	compute(sh, 10);
	CHECK(K::cur() == b);
	CHECK(call(23, s, FOREVER) == CALL_SWITCHED && K::cur() == c);	// b blocks: the next in the queue runs
	sh = shares();
	compute(sh, 300);
	CHECK(sh.ms[b] == 0 && sh.ms[BLUE] == 100 && sh.ms[a] == 100 && sh.ms[c] == 100);
	CHECK(K::state(b) == T_WAITING && K::check() == 0);

	// Blue signals: b is ready, and blue keeps the CPU for the rest of its slice
	while (K::cur() != BLUE)
		compute(sh, 1);
	compute(sh, 3);
	CHECK(call(22, s) == CALL_DONE && G[3] == 0 && K::cur() == BLUE && K::state(b) == T_READY);
	sh = shares();
	compute(sh, 7);
	CHECK(sh.ms[BLUE] == 7 && K::cur() == b);						// before a and c, which were ready all along
	compute(sh, 10);
	CHECK(K::cur() == a && sh.ms[b] == 10);							// for one slice, then in its turn
	compute(sh, 30);
	CHECK(K::cur() == b && sh.ms[a] == 10 && sh.ms[c] == 10 && sh.ms[BLUE] == 17);

	// A wait with a time: the task is ready when the time is up, with nobody making a call
	const uint64_t t0 = K::now_us();
	CHECK(call(23, s, 25) == CALL_SWITCHED && K::state(b) == T_WAITING);
	sh = shares();
	while (K::state(b) == T_WAITING)
		compute(sh, 1);
	CHECK(near((unsigned)(K::now_us() - t0), 25000, 10000));		// at the next switch after its time
	while (K::cur() != b)
		compute(sh, 1);
	CHECK(G[3] == TIMEOUT && K::now_us() - t0 <= 35000);

	// A delay likewise (MPDelayUntil)
	const uint64_t due = K::tb() + 40 * MS;
	CHECK(call(33, (uint32_t)(due >> 32), (uint32_t)due) == CALL_SWITCHED && K::state(b) == T_DELAYED);
	sh = shares();
	while (K::cur() != b)
		compute(sh, 1);
	CHECK(G[3] == 0 && K::tb() >= due && K::tb() <= due + 10 * MS && sh.ms[b] == 0);
	end_test();
}

// 68k interrupts come first; the task they took the CPU from goes on after them
static void test_interrupts(void)
{
	K::reset();
	const uint32_t q = make_queue();
	const uint32_t a = make_task(), b = make_task();

	// Blue sleeps in a wait; a runs
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(call(18, q) == CALL_SWITCHED && K::cur() == a);
	Shares sh = shares();
	compute(sh, 4);
	// An interrupt for the 68k, 4 ms into a's slice: blue at once
	CHECK(K::interrupt(true) && K::cur() == BLUE && G[3] == TIMEOUT);
	CHECK(K::state(a) == T_READY && K::mp.task(a)->left == 6 * MS);
	K::pass();
	compute(sh, 1);													// the handler
	// Blue sleeps again: a goes on, not b, for the 6 ms it had left
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(call(18, q) == CALL_SWITCHED && K::cur() == a);
	sh = shares();
	compute(sh, 6);
	CHECK(sh.ms[a] == 6 && K::cur() == b);
	// Slices go on between the two tasks while blue sleeps
	sh = shares();
	compute(sh, 100);
	CHECK(sh.ms[a] == 50 && sh.ms[b] == 50 && sh.ms[BLUE] == 0 && K::sleeps() == 0);

	// Blue's time is up (MPDelayUntilSys) while a task computes: blue at once
	CHECK(K::interrupt(true) && K::cur() == BLUE);
	const uint64_t due = K::tb() + 3 * MS;
	CHECK(delay_until(due) == CALL_SWITCHED && K::cur() != BLUE);
	const uint32_t was = K::cur();
	CHECK(K::alarm() == due);										// the first thing due, before the slice's end
	sh = shares();
	compute(sh, 3);
	CHECK(K::cur() == BLUE && sh.ms[was] == 3 && K::pc() == 0x1004);

	// Blue computes and is switched out at its slice's end; an interrupt
	// lends it the CPU, and the task gets it back when the interrupt is done
	sh = shares();
	compute(sh, 10);
	CHECK(K::cur() != BLUE && K::mp.blue_waits_its_turn());
	const uint32_t t = K::cur();
	compute(sh, 2);
	CHECK(K::interrupt(true) && K::cur() == BLUE && !K::mp.blue_waits_its_turn());
	const unsigned left = (unsigned)(K::mp.task(t)->left / MS);
	CHECK(left == 5);												// it had run 3 ms of this slice before blue's delay ended
	CHECK(K::alarm() == K::tb() + PK_LEND_US * MS / 1000);
	sh = shares();
	compute(sh, 1);
	CHECK(K::cur() == t && sh.ms[BLUE] == 1 && K::mp.blue_waits_its_turn());
	sh = shares();
	compute(sh, left);
	CHECK(sh.ms[t] == left && K::cur() != t);						// the rest of its slice, and no more

	// While the 68k has not taken the interrupt, blue keeps the CPU
	while (K::cur() != BLUE)
		compute(sh, 1);
	compute(sh, 9);
	K::advance_us(1000);
	// past its slice's end; it is looked at again after 250 us, then
	// after twice as long each time, up to a slice
	uint64_t wait = PK_LEND_US;
	for (int i = 0; i < 8; i++) {
		CHECK(!K::interrupt(true) && K::cur() == BLUE);
		CHECK(K::alarm() == K::tb() + wait * MS / 1000);
		K::advance_us(wait);
		wait = wait * 2 > PK_SLICE_MS * 1000 ? PK_SLICE_MS * 1000 : wait * 2;
	}
	CHECK(wait == PK_SLICE_MS * 1000);
	CHECK(K::interrupt(false) && K::cur() != BLUE);
	end_test();
}

// Blue loses the CPU only where its host says it may
static void test_blue_safe_points(void)
{
	K::reset();
	const uint32_t a = make_task();
	K::set_blue_safe(false);
	Shares sh = shares();
	compute(sh, 25);
	CHECK(sh.ms[BLUE] == 25 && sh.switches == 0 && K::state(a) == T_READY);
	CHECK(K::alarm() > K::tb() && K::alarm() <= K::tb() + PK_SLICE_MS * MS);		// it looks again
	K::set_blue_safe(true);
	while (K::cur() == BLUE && sh.ms[BLUE] < 100)
		compute(sh, 1);
	CHECK(K::cur() == a && sh.ms[BLUE] <= 25 + PK_SLICE_MS);
	// An MP task can lose it anywhere
	K::set_blue_safe(false);
	compute(sh, 10);
	CHECK(K::cur() == BLUE);
	K::set_blue_safe(true);
	CHECK(end_self_from(a, sh));
	end_test();
}

// Yields: a place at the end of the queue. MPDelayUntilSys to a time that
// has passed is one too.
static void test_yields(void)
{
	K::reset();
	const uint32_t a = make_task(), b = make_task();
	CHECK(yield_to(a));
	Shares sh = shares();
	compute(sh, 20);
	CHECK(sh.ms[a] == 10 && sh.ms[b] == 10 && K::cur() == BLUE && K::pc() == 0x1004 && G[3] == 0);
	// a yields after 3 ms of its slice: b, then blue, then a
	compute(sh, 10);
	CHECK(K::cur() == a);
	compute(sh, 3);
	CHECK(call(13) == CALL_SWITCHED && K::cur() == b);
	sh = shares();
	compute(sh, 20);
	CHECK(sh.ms[b] == 10 && sh.ms[BLUE] == 10 && K::cur() == a && G[3] == 0);
	// Blue delays until now: the tasks get their turn, and it is not asleep
	while (K::cur() != BLUE)
		compute(sh, 1);
	CHECK(delay_until(K::tb()) == CALL_SWITCHED && K::cur() != BLUE && K::mp.blue_waits_its_turn());
	sh = shares();
	compute(sh, 20);
	CHECK(sh.ms[a] == 10 && sh.ms[b] == 10 && K::cur() == BLUE && G[3] == 0);
	// Blue delays 50 ms: the tasks share them, and blue is back on time
	const uint64_t t0 = K::now_us();
	CHECK(delay_until(K::tb() + 50 * MS) == CALL_SWITCHED && !K::mp.blue_waits_its_turn());
	sh = shares();
	while (K::cur() != BLUE)
		compute(sh, 1);
	CHECK(K::now_us() == t0 + 50000 && sh.ms[a] + sh.ms[b] == 50 && near(sh.ms[a], 25, 5));
	end_test();
}

// What a task posts for blue reaches blue at once
static void test_post_to_blue(void)
{
	K::reset();
	const uint32_t q = make_queue();
	const uint32_t a = make_task();
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(call(18, q) == CALL_SWITCHED && K::cur() == a);			// blue sleeps until the queue has something
	Shares sh = shares();
	compute(sh, 4);
	CHECK(K::alarm() == 0);											// alone, and nothing is due: no interrupt asked for
	CHECK(call(17, q, 7, 8, 9) == CALL_SWITCHED && K::cur() == BLUE && G[3] == TIMEOUT);
	CHECK(call(18, q) == CALL_DONE && G[3] == 0 && G[4] == 7 && G[6] == 9);
	// The task goes on after its call, with its result and the rest of its slice
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(call(18, q) == CALL_SWITCHED && K::cur() == a && G[3] == 0 && K::pc() == 0x1004);
	K::kick_now();													// an interrupt ends blue's sleep
	CHECK(end_self(BLUE));
	end_test();
}

// No MP task ready: the scheduler asks its host for nothing, and an
// interrupt changes nothing
static void test_nothing_to_share(void)
{
	K::reset();
	const uint32_t q = make_queue(), s = make_sem(1, 0);
	// No task at all
	CHECK(!K::interrupt(true) && !K::interrupt(false) && K::alarms() == 0);
	K::kick_at(K::now_us() + 5000);
	CHECK(call(18, q) == CALL_DONE && call(18, q) == CALL_SWITCHED && K::cur() == BLUE);
	CHECK(delay_until(K::tb() + 20 * MS) == CALL_SWITCHED && K::cur() == BLUE);
	CHECK(K::alarms() == 0);
	// Tasks that wait, as the system's own do
	const uint32_t a = make_task(), b = make_task();
	CHECK(yield_to(a));
	CHECK(call(23, s, FOREVER) == CALL_SWITCHED && K::cur() == b);
	CHECK(call(18, q, 0, 0, 0, FOREVER) == CALL_SWITCHED && K::cur() == BLUE);
	const unsigned n = K::alarms();
	const unsigned sl = K::sleeps();
	Shares sh = shares();
	compute(sh, 100, 16);
	CHECK(sh.ms[BLUE] == 100 && sh.switches == 0 && K::alarm() == 0);
	CHECK(delay_until(K::tb() + 20 * MS) == CALL_SWITCHED && K::cur() == BLUE);
	CHECK(call(18, q) == CALL_DONE && G[3] == TIMEOUT);
	CHECK(K::alarm() == 0 && K::alarms() == n && K::sleeps() == sl + 1);
	end_test();
}

// SS_PK_PREEMPT=0: the kernel as it was
static void test_no_slices(void)
{
	K::reset();
	K::mp.set_preempt(false);
	const uint32_t a = make_task(), b = make_task();
	Shares sh = shares();
	compute(sh, 100, 16);
	CHECK(sh.ms[BLUE] == 100 && !K::interrupt(true) && K::alarms() == 0);	// blue never yields: no task runs
	CHECK(yield_to(a));
	sh = shares();
	compute(sh, 100, 16);
	CHECK(sh.ms[a] == 100 && sh.switches == 0);						// and a task holds the CPU until it gives it up
	CHECK(call(13) == CALL_SWITCHED && K::cur() == b);
	CHECK(call(13) == CALL_SWITCHED && K::cur() == a);				// blue is not in the tasks' round
	CHECK(end_self(b));
	CHECK(call(13) == CALL_DONE);
	CHECK(end_self(BLUE));
	CHECK(call(14, BLUE, 5) == CALL_DONE && G[3] == 0);				// MPSetTaskWeight is still answered
	CHECK(K::alarms() == 0);
	K::mp.set_preempt(true);
	end_test();
}

// Two tasks and a blue that only polls and yields, as the documentation
// asks of a cooperative task: the work is done in the time it takes, and
// blue's loop goes round all the while
static void test_work_adds_up(void)
{
	K::reset();
	const uint32_t endq = make_queue();
	const uint32_t a = make_task(endq);
	make_task(endq);
	unsigned loops = 0, done = 0, work_a = 0, work_b = 0, blue_ms = 0;
	const uint64_t t0 = K::now_us();
	for (unsigned step = 0; step < 100000 && done < 2; step++) {
		const uint32_t c = K::cur();
		if (c == BLUE) {
			// one pass of blue's loop: 1 ms of its own work, a poll, a yield
			loops++;
			blue_ms++;
			K::advance_us(1000);
			K::pass();
			if (call(18, endq) == CALL_DONE && G[3] == 0)
				done++;
			else if (K::cur() == BLUE)
				call(13);
			continue;
		}
		unsigned &w = c == a ? work_a : work_b;
		if (w == 400) {											// 400 ms of work each
			call(9, c);
			continue;
		}
		w++;
		K::host.pc_ = 0x4000;
		K::advance_us(1000);
		if (K::alarm() && K::tb() >= K::alarm())
			K::interrupt(false);
	}
	CHECK(done == 2 && work_a == 400 && work_b == 400);
	CHECK(K::now_us() - t0 == (uint64_t)(800 + blue_ms) * 1000);		// no time lost: nobody slept
	CHECK(loops >= 30 && K::sleeps() == 0);								// blue's loop kept going: once a round of slices
	end_test();
}

int main(void)
{
	test_queues();
	test_queue_waiters();
	test_semaphores();
	test_critical_regions();
	test_event_groups();
	test_software_interrupts();
	test_timers();
	test_notifications();
	test_tasks();
	test_blue_sleep();
	test_ids();
	test_id_wrap();
	test_processes();
	test_areas();
	test_ram_area_base();
	test_slices();
	test_weights();
	test_blocked_and_woken();
	test_interrupts();
	test_blue_safe_points();
	test_yields();
	test_post_to_blue();
	test_nothing_to_share();
	test_no_slices();
	test_work_adds_up();
	printf("pk_mp: %d checks, %s\n", checks, failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
