/*
 *  test_timer.cpp - unit test for the Time Manager's task list
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 *
 *  Builds BasiliskII/src/timer.cpp unchanged against the stand-ins in
 *  stubs/: guest memory is an array here, the clock is set by the test,
 *  and Execute68k calls the test's own task routines by address. The tests
 *  are about TimerInterrupt's walk while a task's routine calls InsTime,
 *  PrimeTime or RmvTime, and about the wake-up time of a task inserted
 *  again.
 *
 *  Build with -DKEEP_FREED to make operator delete keep the memory as it
 *  was, so that a walk through a freed descriptor shows as a wrong task
 *  call instead of depending on the allocator, and operator new fill new
 *  memory with 0xbe, as AddressSanitizer does; build with
 *  -fsanitize=address to have such a read reported where it happens.
 */

#include "sysdeps.h"
#include "timer.h"
#include "main.h"
#include "cpu_emulation.h"
#include "macos_util.h"

#include <string.h>
#include <functional>
#include <map>
#include <new>
#include <string>
#include <vector>

#ifdef KEEP_FREED
void *operator new(size_t n)
{
	void *p = malloc(n ? n : 1);
	if (!p)
		throw std::bad_alloc();
	memset(p, 0xbe, n);
	return p;
}
void operator delete(void *) noexcept {}
void operator delete(void *, size_t) noexcept {}
#endif

// TMTask fields (as in timer.cpp)
enum { tmAddr = 6, tmCount = 10, tmWakeUp = 14, tmReserved = 18 };

// Traps InsTime takes its flags from
enum { TRAP_INSTIME = 0xa058, TRAP_INSXTIME = 0xa458 };


// Guest memory

static const uint32 MEM_SIZE = 0x10000;
static uint8 mem[MEM_SIZE];
static int failures;
static std::string current_test;

static void fail(const char *what)
{
	printf("FAIL %s: %s\n", current_test.c_str(), what);
	failures++;
}

static bool in_mem(uint32 addr, uint32 size)
{
	if (addr <= MEM_SIZE && size <= MEM_SIZE - addr)
		return true;
	char msg[80];
	snprintf(msg, sizeof(msg), "guest access outside memory at %08x", addr);
	fail(msg);
	return false;
}

uint32 ReadMacInt16(uint32 a)
{
	if (!in_mem(a, 2)) return 0;
	return (mem[a] << 8) | mem[a + 1];
}

uint32 ReadMacInt32(uint32 a)
{
	if (!in_mem(a, 4)) return 0;
	return ((uint32)mem[a] << 24) | (mem[a + 1] << 16) | (mem[a + 2] << 8) | mem[a + 3];
}

void WriteMacInt16(uint32 a, uint32 v)
{
	if (!in_mem(a, 2)) return;
	mem[a] = v >> 8; mem[a + 1] = v;
}

void WriteMacInt32(uint32 a, uint32 v)
{
	if (!in_mem(a, 4)) return;
	mem[a] = v >> 24; mem[a + 1] = v >> 16; mem[a + 2] = v >> 8; mem[a + 3] = v;
}


// Clock, in microseconds

static int64 clock_us;

void timer_current_time(tm_time_t &t) { t = clock_us; }
void timer_add_time(tm_time_t &res, tm_time_t a, tm_time_t b) { res = a + b; }
void timer_sub_time(tm_time_t &res, tm_time_t a, tm_time_t b) { res = a - b; }
int timer_cmp_time(tm_time_t a, tm_time_t b) { return a < b ? -1 : a > b ? 1 : 0; }

void timer_mac2host_time(tm_time_t &res, int32 mactime)
{
	res = mactime > 0 ? (int64)mactime * 1000 : -(int64)mactime;	// ms, or -us
}

int32 timer_host2mac_time(tm_time_t hosttime)
{
	if (hosttime < 0)
		return 0;
	return hosttime > 0x7fffffff ? (int32)(hosttime / 1000) : (int32)-hosttime;
}

void SetInterruptFlag(uint32) {}
void TriggerInterrupt(void) {}


// Task routines, called by address

struct Call { uint32 addr, task; };
static std::vector<Call> calls;
static std::map<uint32, std::function<void(uint32)> > routines;

void Execute68k(uint32 addr, M68kRegisters *r)
{
	Call c = { addr, r->a[1] };
	calls.push_back(c);
	std::map<uint32, std::function<void(uint32)> >::iterator i = routines.find(addr);
	if (i == routines.end()) {
		char msg[80];
		snprintf(msg, sizeof(msg), "called unknown routine %08x for task %08x", addr, r->a[1]);
		fail(msg);
		return;
	}
	i->second(r->a[1]);
}


// Helpers

static const uint32 POISON = 0xdead0000;	// a routine address nobody installed

static uint32 task(int i) { return 0x1000 + i * 0x40; }
static uint32 routine(int i) { return 0x8000 + i * 0x10; }

static void reset(const char *name)
{
	current_test = name;
	TimerReset();
	memset(mem, 0, sizeof(mem));
	routines.clear();
	calls.clear();
	clock_us = 1000000;
}

// Install task i with routine i (which does nothing unless the test sets it)
static void ins(int i, uint16 trap = TRAP_INSTIME)
{
	WriteMacInt32(task(i) + tmAddr, routine(i));
	if (!routines.count(routine(i)))
		routines[routine(i)] = [](uint32) {};
	InsTime(task(i), trap);
}

static void on_call(int i, std::function<void(uint32)> f) { routines[routine(i)] = f; }

// Advance the clock, run the interrupt, and give the tasks called, as "A B ..."
static std::string tick(int64 us)
{
	clock_us += us;
	calls.clear();
	TimerInterrupt();
	std::string s;
	for (size_t i = 0; i < calls.size(); i++) {
		char n[16];
		if (calls[i].addr >= routine(0) && calls[i].addr < routine(26) && (calls[i].addr - routine(0)) % 0x10 == 0)
			snprintf(n, sizeof(n), "%c", 'A' + (calls[i].addr - routine(0)) / 0x10);
		else
			snprintf(n, sizeof(n), "?%08x", calls[i].addr);
		if (!s.empty()) s += ' ';
		s += n;
	}
	return s;
}

static void expect(const std::string &got, const char *want, const char *step)
{
	if (got != want) {
		char msg[200];
		snprintf(msg, sizeof(msg), "%s: called [%s], expected [%s]", step, got.c_str(), want);
		fail(msg);
	}
}

enum { A, B, C };


// Tests

// Expired tasks run in list order (last inserted first); others wait.
static void test_basic()
{
	reset("basic");
	ins(C); ins(B); ins(A);			// list A, B, C
	PrimeTime(task(A), 1);
	PrimeTime(task(B), 5);
	PrimeTime(task(C), 1);
	expect(tick(2000), "A C", "after 2 ms");
	expect(tick(5000), "B", "after 7 ms");
	expect(tick(5000), "", "after 12 ms");
}

// A's routine removes B, the next entry, and the program then reuses B's
// memory: the record now looks active and names a routine nobody installed.
static void test_remove_next_then_reuse()
{
	reset("remove next, then its memory is reused");
	ins(B); ins(A);					// list A, B
	PrimeTime(task(A), 1);
	PrimeTime(task(B), 1);
	on_call(A, [](uint32) {
		RmvTime(task(B));
		WriteMacInt16(task(B) + qType, 0x8000);
		WriteMacInt32(task(B) + tmAddr, POISON);
	});
	expect(tick(2000), "A", "first pass");
	expect(tick(2000), "", "second pass");
}

// A's routine removes itself.
static void test_remove_self()
{
	reset("remove self");
	ins(B); ins(A);					// list A, B
	PrimeTime(task(A), 1);
	PrimeTime(task(B), 1);
	on_call(A, [](uint32 tm) { RmvTime(tm); });
	expect(tick(2000), "A B", "first pass");
	expect(tick(2000), "", "second pass");
}

// A's routine removes B, inserts it again and primes it.
static void test_remove_next_reinsert()
{
	reset("remove next, insert and prime it again");
	ins(B); ins(A);					// list A, B
	PrimeTime(task(A), 1);
	PrimeTime(task(B), 1);
	on_call(A, [](uint32) {
		RmvTime(task(B));
		InsTime(task(B), TRAP_INSTIME);
		PrimeTime(task(B), 1);
	});
	expect(tick(2000), "A", "first pass");
	expect(tick(2000), "B", "second pass");
}

// A's routine removes B and inserts and primes a new task C.
static void test_remove_next_insert_other()
{
	reset("remove next, insert another");
	ins(B); ins(A);					// list A, B
	PrimeTime(task(A), 1);
	PrimeTime(task(B), 1);
	WriteMacInt32(task(C) + tmAddr, routine(C));
	routines[routine(C)] = [](uint32) {};
	on_call(A, [](uint32) {
		RmvTime(task(B));
		InsTime(task(C), TRAP_INSTIME);
		PrimeTime(task(C), 0);
	});
	expect(tick(2000), "A", "first pass");
	expect(tick(2000), "C", "second pass");
}

// A's routine inserts and primes a new task C.
static void test_insert_other()
{
	reset("insert and prime another");
	ins(A);
	PrimeTime(task(A), 1);
	WriteMacInt32(task(C) + tmAddr, routine(C));
	routines[routine(C)] = [](uint32) {};
	on_call(A, [](uint32) {
		InsTime(task(C), TRAP_INSTIME);
		PrimeTime(task(C), 1);
	});
	expect(tick(2000), "A", "first pass");
	expect(tick(2000), "C", "second pass");
}

// A's routine primes itself again, as a periodic task does.
static void test_reprime_self()
{
	reset("prime self again");
	ins(B); ins(A);					// list A, B
	PrimeTime(task(A), 1);
	PrimeTime(task(B), 1);
	on_call(A, [](uint32 tm) { PrimeTime(tm, 1); });
	expect(tick(2000), "A B", "first pass");
	expect(tick(2000), "A", "second pass");
	expect(tick(2000), "A", "third pass");
}

// An extended task behind time primes itself from its last wake-up, which
// is still due: it runs once a pass, and catches up over later passes.
static void test_extended_catch_up()
{
	reset("extended task catching up");
	ins(A, TRAP_INSXTIME);
	PrimeTime(task(A), 1);
	on_call(A, [](uint32 tm) { PrimeTime(tm, 1); });
	expect(tick(10000), "A", "first pass, 9 ms behind");
	expect(tick(0), "A", "second pass, same time");
}

// A's routine primes C, an extended task later in the list, from C's last
// wake-up, so that C is due at once: C runs in the same pass.
static void test_prime_later_due()
{
	reset("prime a later task that is due at once");
	ins(C, TRAP_INSXTIME); ins(A);	// list A, C
	PrimeTime(task(C), 1);
	expect(tick(2000), "C", "at 2 ms");
	PrimeTime(task(A), 1);
	on_call(A, [](uint32) { PrimeTime(task(C), 1); });	// due at 2 ms
	expect(tick(10000), "A C", "at 12 ms");
	expect(tick(10000), "", "at 22 ms");
}

// An extended task removed before it ran, while another is removed too, then
// inserted again: tmWakeUp is still set, so PrimeTime counts the delay from
// the wake-up time the task had (10 ms).
static void test_reinsert_extended()
{
	reset("extended task removed and inserted again");
	ins(B, TRAP_INSXTIME); ins(A, TRAP_INSXTIME);
	PrimeTime(task(A), 10);
	PrimeTime(task(B), 50);
	expect(tick(4000), "", "at 4 ms");
	RmvTime(task(A));
	RmvTime(task(B));
	InsTime(task(A), TRAP_INSXTIME);
	PrimeTime(task(A), 20);
	expect(tick(25000), "", "at 29 ms");
	expect(tick(1000), "A", "at 30 ms");
}

// A new extended task whose record has tmWakeUp set already counts its delay
// from the time it was inserted.
static void test_new_extended_wakeup_set()
{
	reset("new extended task with tmWakeUp set");
	WriteMacInt32(task(A) + tmWakeUp, 0x12345678);
	ins(A, TRAP_INSXTIME);
	PrimeTime(task(A), 10);
	expect(tick(9000), "", "at 9 ms");
	expect(tick(1000), "A", "at 10 ms");
}

// What RmvTime leaves in tmCount: the time left as negated microseconds
// while that fits 32 bits, otherwise in milliseconds; 0 for a task that is
// overdue, has run, or was never primed.
static void expect_count(int i, int32 want, const char *step)
{
	int32 got = (int32)ReadMacInt32(task(i) + tmCount);
	if (got != want) {
		char msg[200];
		snprintf(msg, sizeof(msg), "%s: tmCount %d, expected %d", step, got, want);
		fail(msg);
	}
}

static void test_remove_count()
{
	reset("tmCount after RmvTime");
	ins(A); ins(B); ins(C);
	WriteMacInt32(task(C) + tmCount, 0x55555555);
	RmvTime(task(C));
	expect_count(C, 0, "never primed");
	PrimeTime(task(A), 10);
	PrimeTime(task(B), -2500);
	expect(tick(1000), "", "at 1 ms");
	RmvTime(task(A));
	expect_count(A, -9000, "9 ms left");
	RmvTime(task(B));
	expect_count(B, -1500, "1500 us left");
	ins(A); ins(B); ins(C);
	PrimeTime(task(A), 3000000);		// 50 minutes: more microseconds than 31 bits
	PrimeTime(task(B), 5);
	PrimeTime(task(C), 5);
	clock_us += 6000;					// B and C are overdue, and C has run
	WriteMacInt16(task(C) + qType, ReadMacInt16(task(C) + qType) & 0x7fff);
	RmvTime(task(A));
	expect_count(A, 2999994, "50 minutes less 6 ms left");
	RmvTime(task(B));
	expect_count(B, 0, "overdue");
	RmvTime(task(C));
	expect_count(C, 0, "has run");
}

// An extended task stopped before its time with RmvTime, inserted again with
// InsXTime and primed with a count of 0 goes on to the time it was first
// primed for ("you can continue the previous delay", Inside Macintosh:
// Processes, PrimeTime).
static void test_continue_delay()
{
	reset("extended task stopped, then continued with a count of 0");
	ins(A, TRAP_INSXTIME);
	PrimeTime(task(A), 10);
	expect(tick(4000), "", "at 4 ms");
	RmvTime(task(A));
	expect_count(A, -6000, "6 ms left");
	clock_us += 1000;
	InsTime(task(A), TRAP_INSXTIME);
	PrimeTime(task(A), 0);
	expect(tick(4000), "", "at 9 ms");
	expect(tick(1000), "A", "at 10 ms");
}

// The same with a delay whose remainder RmvTime gives in milliseconds, a
// count of more than 16 bits.
static void test_continue_long_delay()
{
	reset("extended task with a long delay stopped, then continued");
	ins(A, TRAP_INSXTIME);
	PrimeTime(task(A), 3000000);
	expect(tick(1000000), "", "at 1 s");
	RmvTime(task(A));
	expect_count(A, 2999000, "2999 s left");
	InsTime(task(A), TRAP_INSXTIME);
	PrimeTime(task(A), 0);
	expect(tick(2998000000LL), "", "at 2999 s");
	expect(tick(1000000), "A", "at 3000 s");
}

// A stopped task whose time passes before it is continued runs at once.
static void test_continue_late()
{
	reset("extended task continued after its time");
	ins(A, TRAP_INSXTIME);
	PrimeTime(task(A), 10);
	expect(tick(4000), "", "at 4 ms");
	RmvTime(task(A));
	clock_us += 20000;
	InsTime(task(A), TRAP_INSXTIME);
	PrimeTime(task(A), 0);
	expect(tick(0), "A", "at 24 ms");
}

// A count of 0 for a task that is not extended, or whose tmWakeUp is clear,
// means now.
static void test_count_zero()
{
	reset("a count of 0");
	ins(A); ins(B, TRAP_INSXTIME);
	WriteMacInt32(task(A) + tmCount, 0x00050000);	// not a time: PrimeTime does not read it
	WriteMacInt32(task(B) + tmCount, 0x00050000);
	PrimeTime(task(A), 0);
	PrimeTime(task(B), 0);
	expect(tick(0), "B A", "at once");
}

// Negative counts are microseconds, and the whole 32 bits count.
static void test_microseconds()
{
	reset("counts in microseconds");
	ins(A); ins(B);
	PrimeTime(task(A), -500);
	PrimeTime(task(B), -70000000);		// 70 s
	expect(tick(499), "", "at 499 us");
	expect(tick(1), "A", "at 500 us");
	expect(tick(69999499), "", "at 70 s less 1 us");
	expect(tick(1), "B", "at 70 s");
}

// A task that has run stays installed until RmvTime, as in the Time
// Manager: TimerInterrupt only marks it inactive. RmvTime then finds it
// (with no warning: run.sh checks "fired") and leaves 0 in tmCount, and
// until then PrimeTime starts it again.
static void fired_then_removed()
{
	ins(A);
	PrimeTime(task(A), 1);
	expect(tick(2000), "A", "at 2 ms");
	if (ReadMacInt16(task(A) + qType) & 0x8000)
		fail("still active after its routine ran");
	PrimeTime(task(A), 1);
	expect(tick(2000), "A", "primed again, at 4 ms");
	WriteMacInt32(task(A) + tmCount, 0x55555555);	// RmvTime leaves it alone when it finds no task
	if (RmvTime(task(A)) != 0)
		fail("RmvTime did not return 0");
	expect_count(A, 0, "has run");
}

static void test_fired_stays_installed()
{
	reset("a task that has run stays installed");
	fired_then_removed();
	expect(tick(2000), "", "after RmvTime");
}

// Removing a task twice warns and changes nothing.
static void test_remove_twice()
{
	reset("remove twice");
	ins(B); ins(A);
	PrimeTime(task(A), 1);
	PrimeTime(task(B), 1);
	if (RmvTime(task(B)) != 0 || RmvTime(task(B)) != 0)
		fail("RmvTime did not return 0");
	expect(tick(2000), "A", "first pass");
}

// The three warnings, then the end of the process with nothing flushed, as
// when a signal kills the emulator. run.sh sends the output to a file and
// looks for the warnings there.
static void warn_and_die()
{
	reset("warnings");
	ins(A);
	InsTime(task(A), TRAP_INSTIME);
	RmvTime(task(B));
	PrimeTime(task(B), 1);
	_Exit(0);
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "warn"))
		warn_and_die();
	if (argc > 1 && !strcmp(argv[1], "fired")) {
		reset("fired");
		fired_then_removed();
		TimerReset();
		return failures ? 1 : 0;
	}
	setvbuf(stdout, NULL, _IONBF, 0);
	test_basic();
	test_remove_self();
	test_reprime_self();
	test_extended_catch_up();
	test_insert_other();
	test_remove_twice();
	test_fired_stays_installed();
	test_remove_next_then_reuse();
	test_remove_next_reinsert();
	test_remove_next_insert_other();
	test_prime_later_due();
	test_reinsert_extended();
	test_new_extended_wakeup_set();
	test_remove_count();
	test_continue_delay();
	test_continue_long_delay();
	test_continue_late();
	test_count_zero();
	test_microseconds();
	TimerReset();
	if (failures) {
		printf("%d failure(s)\n", failures);
		return 1;
	}
	printf("all passed\n");
	return 0;
}
