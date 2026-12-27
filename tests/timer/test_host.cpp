/*
 *  test_host.cpp - the host's time functions and timer thread
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 *
 *  Builds BasiliskII/src/timer.cpp with the host's own time functions
 *  (Unix/timer_unix.cpp or Windows/timer_windows.cpp) and its own timer
 *  thread (Mach, POSIX or Windows), against the stand-ins in stubs/ with
 *  TIMER_HOST defined. Guest memory is an array, Execute68k notes the time
 *  of each task call, and the main thread stands in for the emulation
 *  thread: it calls TimerInterrupt when the timer thread asks for one.
 *
 *  First the conversions between Time Manager counts and host times, then
 *  idle_wait and idle_resume (a resume that comes before the wait must end
 *  it), then runs on the real clock: every task is called, none before its
 *  time, and none more than LATE_LIMIT_US after it. The runs print how late
 *  the calls were. Last, TimerExit with a task pending. `test_host quick`
 *  runs each for a shorter time; `test_host idle` stops after the idle
 *  tests.
 */

#include "sysdeps.h"
#include "timer.h"
#include "main.h"
#include "cpu_emulation.h"
#include "macos_util.h"

#include <string.h>
#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

enum { tmAddr = 6, tmCount = 10, tmWakeUp = 14, tmReserved = 18 };
enum { TRAP_INSTIME = 0xa058, TRAP_INSXTIME = 0xa458 };

// A call this late means a lost wake-up, not a busy host
static const int64 LATE_LIMIT_US = 250000;

static int failures;
static std::string current_test;

static void fail(const char *what)
{
	printf("FAIL %s: %s\n", current_test.c_str(), what);
	failures++;
}


// Guest memory

static const uint32 MEM_SIZE = 0x10000;
static uint8 mem[MEM_SIZE];

uint32 ReadMacInt16(uint32 a) { return a + 2 <= MEM_SIZE ? (mem[a] << 8) | mem[a + 1] : 0; }
uint32 ReadMacInt32(uint32 a)
{
	return a + 4 <= MEM_SIZE ? ((uint32)mem[a] << 24) | (mem[a + 1] << 16) | (mem[a + 2] << 8) | mem[a + 3] : 0;
}
void WriteMacInt16(uint32 a, uint32 v) { if (a + 2 <= MEM_SIZE) { mem[a] = v >> 8; mem[a + 1] = v; } }
void WriteMacInt32(uint32 a, uint32 v)
{
	if (a + 4 <= MEM_SIZE) { mem[a] = v >> 24; mem[a + 1] = v >> 16; mem[a + 2] = v >> 8; mem[a + 3] = v; }
}

uint32 TimeToMacTime(time_t t) { return (uint32)t; }
void ErrorAlert(const char *text) { printf("%s", text); }
void QuitEmulator(void) { exit(1); }
#ifdef _WIN32
HANDLE emul_thread;
#endif


// Host times as microseconds

static int64 host_us(const tm_time_t &t)
{
#if defined(_WIN32)
	return t / 10;
#else
	return (int64)t.tv_sec * 1000000 + t.tv_nsec / 1000;
#endif
}

static int64 now_us()
{
	tm_time_t t;
	timer_current_time(t);
	return host_us(t);
}


// The interrupt the timer thread asks for

static std::mutex irq_lock;
static std::condition_variable irq_cond;
static bool irq_pending;
static int irq_count;

void SetInterruptFlag(uint32) {}

void TriggerInterrupt(void)
{
	std::lock_guard<std::mutex> l(irq_lock);
	irq_pending = true;
	irq_count++;
	irq_cond.notify_one();
}

// Wait for an interrupt for up to `us`, and run TimerInterrupt if one came
static bool serve(int64 us)
{
	{
		std::unique_lock<std::mutex> l(irq_lock);
		if (!irq_cond.wait_for(l, std::chrono::microseconds(us), [] { return irq_pending; }))
			return false;
		irq_pending = false;
	}
	TimerInterrupt();
	return true;
}


// Tasks

static const int TASKS = 32;
struct TaskState {
	int64 due;			// when its routine should run, 0 while not primed
	int calls;
	int32 reprime;		// count to prime itself with again from its routine, 0 for none
	int64 period_us;	// for an extended task: the time from one wake-up to the next
};
static TaskState state[TASKS];
static std::vector<int64> lateness;
static int early;

static uint32 task(int i) { return 0x1000 + i * 0x40; }
static uint32 routine(int i) { return 0x8000 + i * 0x10; }

static int64 count_us(int32 count) { return count > 0 ? (int64)count * 1000 : -(int64)count; }

static void prime(int i, int32 count)
{
	state[i].due = now_us() + count_us(count);
	PrimeTime(task(i), count);
}

void Execute68k(uint32 addr, M68kRegisters *r)
{
	int64 now = now_us();
	int i = (addr - routine(0)) / 0x10;
	if (i < 0 || i >= TASKS || r->a[1] != task(i)) {
		fail("a call of an unknown routine");
		return;
	}
	TaskState &s = state[i];
	if (s.due == 0) {
		fail("a call of a task that was not primed");
		return;
	}
	if (now < s.due)
		early++;
	lateness.push_back(now - s.due);
	s.calls++;
	if (s.reprime) {
		if (s.period_us) {
			s.due += s.period_us;		// an extended task: from its last wake-up time
			PrimeTime(task(i), s.reprime);
		} else
			prime(i, s.reprime);
	} else
		s.due = 0;
}

static void reset(const char *name)
{
	current_test = name;
	// Let an interrupt asked for by the last test come and go
	serve(20000);
	TimerReset();
	memset(mem, 0, sizeof(mem));
	memset(state, 0, sizeof(state));
	lateness.clear();
	early = 0;
	{
		std::lock_guard<std::mutex> l(irq_lock);
		irq_pending = false;
	}
}

static void ins(int i, uint16 trap = TRAP_INSTIME)
{
	WriteMacInt32(task(i) + tmAddr, routine(i));
	InsTime(task(i), trap);
}

static void report()
{
	char msg[200];
	if (early) {
		snprintf(msg, sizeof(msg), "%d call(s) before the task's time", early);
		fail(msg);
	}
	if (lateness.empty()) {
		printf("  %s: no calls\n", current_test.c_str());
		return;
	}
	std::sort(lateness.begin(), lateness.end());
	int64 max = lateness.back();
	int64 p50 = lateness[lateness.size() / 2];
	int64 p99 = lateness[lateness.size() * 99 / 100];
	printf("  %s: %d calls, late by %lld us (median), %lld (99th of 100), %lld (most)\n", current_test.c_str(),
		(int)lateness.size(), (long long)p50, (long long)p99, (long long)max);
	if (max > LATE_LIMIT_US) {
		snprintf(msg, sizeof(msg), "a call %lld us late", (long long)max);
		fail(msg);
	}
}

static uint32 rnd_state = 12345;
static uint32 rnd(uint32 n)
{
	rnd_state = rnd_state * 1664525 + 1013904223;
	return (rnd_state >> 8) % n;
}

static void spin(int64 us)
{
	int64 end = now_us() + us;
	while (now_us() < end) ;
}


// Conversions

static void expect_us(int32 count, int64 want)
{
	tm_time_t t;
	timer_mac2host_time(t, count);
	if (host_us(t) != want) {
		char msg[200];
		snprintf(msg, sizeof(msg), "count %d is %lld us, expected %lld", count, (long long)host_us(t), (long long)want);
		fail(msg);
	}
}

// The count RmvTime gives for the time from `from_us` to `to_us` after now
static void expect_count(int64 from_us, int64 to_us, int32 want)
{
	tm_time_t base, a, b, d, res;
	timer_current_time(base);
	int32 c1 = from_us > 0x7fffffff ? (int32)(from_us / 1000) : -(int32)from_us;
	int32 c2 = to_us > 0x7fffffff ? (int32)(to_us / 1000) : -(int32)to_us;
	timer_mac2host_time(d, c1);
	timer_add_time(a, base, d);
	timer_mac2host_time(d, c2);
	timer_add_time(b, base, d);
	timer_sub_time(res, b, a);
	int32 got = timer_host2mac_time(res);
	if (got != want) {
		char msg[200];
		snprintf(msg, sizeof(msg), "the time from %lld us to %lld us is count %d, expected %d",
			(long long)from_us, (long long)to_us, got, want);
		fail(msg);
	}
	int cmp = timer_cmp_time(b, a);
	if ((to_us > from_us) != (cmp > 0) || (to_us < from_us) != (cmp < 0))
		fail("timer_cmp_time gives the wrong order");
}

static void test_conversions()
{
	current_test = "conversions";
	expect_us(0, 0);
	expect_us(1, 1000);
	expect_us(1500, 1500000);
	expect_us(0x7fffffff, 2147483647000LL);
	expect_us(-1, 1);
	expect_us(-999999, 999999);
	expect_us(-1000000, 1000000);
	expect_us(-70000000, 70000000);
	expect_us(-0x7fffffff, 2147483647LL);
	expect_us((int32)0x80000000, 2147483648LL);

	expect_count(0, 0, 0);
	expect_count(0, 1, -1);
	expect_count(0, 999999, -999999);
	expect_count(400000, 1300000, -900000);		// a borrow from the seconds
	expect_count(0, 2147483647LL, -2147483647);
	expect_count(0, 2147484000LL, 2147484);		// too many microseconds: milliseconds
	expect_count(0, 3000000000LL, 3000000);
	// A time that has passed is 0
	expect_count(1, 0, 0);
	expect_count(1300000, 400000, 0);
	expect_count(5000000, 0, 0);
	expect_count(5000000, 4999999, 0);
	expect_count(3000000000LL, 0, 0);
}


// idle_wait and idle_resume
//
// The emulation thread tests for a pending interrupt and then calls
// idle_wait; another thread sets the interrupt's flag and then calls
// idle_resume. A resume that comes after the test and before the wait
// must end that wait: otherwise the thread sleeps until the next
// interrupt, up to a tick later, and when that one is the next tick too
// the two are one and the guest loses a tick. The order is made here
// with no second thread: idle_resume first, then idle_wait.

// Runs idle_wait on a thread of its own and calls idle_resume `resume_us`
// later (never when it is negative). True if the wait ended within
// `within_us`. A wait still going then is ended with idle_resume, so that
// the thread can be joined.
static bool wait_ends(int64 resume_us, int64 within_us)
{
	std::mutex m;
	std::condition_variable c;
	bool done = false;
	std::thread t([&] {
		idle_wait();
		std::lock_guard<std::mutex> l(m);
		done = true;
		c.notify_one();
	});
	int64 start = now_us();
	if (resume_us >= 0) {
		while (now_us() - start < resume_us)
			std::this_thread::sleep_for(std::chrono::microseconds(500));
		idle_resume();
	}
	bool ended;
	{
		std::unique_lock<std::mutex> l(m);
		int64 left = within_us - (now_us() - start);
		ended = c.wait_for(l, std::chrono::microseconds(left > 0 ? left : 0), [&] { return done; });
		while (!done) {
			l.unlock();
			idle_resume();
			l.lock();
			c.wait_for(l, std::chrono::milliseconds(20), [&] { return done; });
		}
	}
	t.join();
	return ended;
}

static void test_idle()
{
	current_test = "idle";
	// No resume: the wait waits
	if (wait_ends(-1, 100000))
		fail("idle_wait returned with no idle_resume");
	// A resume while it waits ends it
	if (!wait_ends(50000, 1000000))
		fail("idle_resume during idle_wait did not end it");
	// A resume before the wait ends it: the interrupt came between the
	// emulation thread's test and its wait
	idle_resume();
	if (!wait_ends(-1, 1000000))
		fail("idle_resume just before idle_wait did not end it (a lost wake-up)");
	// Resumes do not add up: after two, one wait ends at once and the next
	// one waits
	idle_resume();
	idle_resume();
	if (!wait_ends(-1, 1000000))
		fail("idle_resume twice before idle_wait did not end it (a lost wake-up)");
	if (wait_ends(-1, 100000))
		fail("a second idle_wait after two idle_resume calls returned at once");
	printf("  idle: %s\n", failures ? "failed" : "a resume before, during or twice before a wait ends that one wait");
}


// Runs on the real clock

// One task at a time, over the range of counts
static void test_one_task(bool quick)
{
	reset("one task");
	static const int32 counts[] = { 0, -1, -200, -1000, -4999, 1, 2, 5, 17, 40 };
	ins(0);
	for (int round = 0; round < (quick ? 2 : 10); round++)
		for (size_t c = 0; c < sizeof(counts) / sizeof(counts[0]); c++) {
			int before = state[0].calls;
			prime(0, counts[c]);
			int64 give_up = now_us() + 2000000;
			while (state[0].calls == before && now_us() < give_up)
				serve(1000);
			if (state[0].calls == before) {
				char msg[80];
				snprintf(msg, sizeof(msg), "primed with %d, not called within 2 s", counts[c]);
				fail(msg);
				RmvTime(task(0));
				ins(0);
			}
		}
	report();
}

// A task primed while the timer thread has nothing to wait for, after pauses
// of every length around the thread's own turn-round: the wake-up that the
// 9.2.2 boot lost (2026-12-20).
static void test_prime_from_idle(bool quick)
{
	reset("primed from idle");
	ins(0);
	int rounds = quick ? 300 : 3000;
	for (int round = 0; round < rounds; round++) {
		int before = state[0].calls;
		prime(0, -(int32)(50 + rnd(300)));
		int64 give_up = now_us() + 2000000;
		while (state[0].calls == before && now_us() < give_up)
			serve(1000);
		if (state[0].calls == before) {
			fail("not called within 2 s");
			RmvTime(task(0));
			ins(0);
		}
		spin(rnd(120));
	}
	report();
}

// A periodic task, an extended drift-free one, and tasks primed, removed and
// inserted again by the emulation thread between interrupts
static void test_busy(bool quick)
{
	reset("periodic tasks and others coming and going");
	ins(0);
	state[0].reprime = -700;
	prime(0, -700);
	ins(1, TRAP_INSXTIME);
	state[1].reprime = 3;
	state[1].period_us = 3000;
	prime(1, 3);
	for (int i = 2; i < TASKS; i++)
		ins(i);
	int64 length = quick ? 500000 : 3000000;
	int64 start = now_us(), end = start + length;
	int removed_pending = 0;
	while (now_us() < end) {
		serve(rnd(300));
		int i = 2 + rnd(TASKS - 2);
		switch (rnd(3)) {
			case 0:
				if (state[i].due == 0)
					prime(i, rnd(2) ? -(int32)(1 + rnd(5000)) : (int32)rnd(6));
				break;
			case 1:		// remove it, pending or not, and insert it again
				if (state[i].due)
					removed_pending++;
				state[i].due = 0;
				RmvTime(task(i));
				ins(i);
				break;
			case 2:		// prime again what is pending: the later time counts
				if (state[i].due)
					prime(i, -(int32)(1 + rnd(3000)));
				break;
		}
	}
	// The tasks left pending all run
	state[0].reprime = state[1].reprime = 0;
	int64 give_up = now_us() + 2000000;
	for (;;) {
		bool pending = false;
		for (int i = 0; i < TASKS; i++)
			if (state[i].due)
				pending = true;
		if (!pending || now_us() > give_up)
			break;
		serve(1000);
	}
	for (int i = 0; i < TASKS; i++)
		if (state[i].due) {
			char msg[80];
			snprintf(msg, sizeof(msg), "task %d still pending 2 s after the run", i);
			fail(msg);
		}
	// The drift-free task keeps its rate; the other falls behind by the time
	// each call takes to come, but not by much
	int64 ran = now_us() - start;
	int want1 = (int)(length / 3000);
	if (state[1].calls < want1 - 2 || state[1].calls > (int)(ran / 3000) + 2) {
		char msg[120];
		snprintf(msg, sizeof(msg), "the extended 3 ms task ran %d times in %lld us", state[1].calls, (long long)length);
		fail(msg);
	}
	if (state[0].calls < (int)(length / 700 / 4)) {
		char msg[120];
		snprintf(msg, sizeof(msg), "the 700 us task ran only %d times in %lld us", state[0].calls, (long long)length);
		fail(msg);
	}
	printf("  (%d and %d periodic calls, %d tasks removed while pending, %d interrupts)\n",
		state[0].calls, state[1].calls, removed_pending, irq_count);
	report();
}

// TimerExit with a task pending: no interrupt is asked for after it
// returns. Each round starts the timer thread again and stops it a little
// later than the round before, up to the task's time.
static void test_exit(bool quick)
{
	const int rounds = quick ? 10 : 40;
	int after = 0;
	for (int r = 0; r < rounds; r++) {
		if (r)
			TimerInit();
		reset("exit with a task pending");
		ins(0);
		prime(0, 3);
		spin(r * 3000 / rounds);
		TimerExit();
		int before = irq_count;
		spin(12000);
		if (irq_count != before)
			after++;
	}
	if (after)
		fail("the timer thread asked for an interrupt after TimerExit");
	printf("  exit with a task pending: %d rounds, an interrupt after TimerExit in %d\n", rounds, after);
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	bool quick = argc > 1 && !strcmp(argv[1], "quick");
#ifdef _WIN32
	timer_init();
#endif
	test_conversions();
	if (argc > 1 && !strcmp(argv[1], "conversions"))
		goto done;
	test_idle();
	if (argc > 1 && !strcmp(argv[1], "idle"))
		goto done;
	TimerInit();
	test_one_task(quick);
	test_prime_from_idle(quick);
	test_busy(quick);
	test_exit(quick);
done:
	if (failures) {
		printf("%d failure(s)\n", failures);
		return 1;
	}
	printf("all passed\n");
	return 0;
}
