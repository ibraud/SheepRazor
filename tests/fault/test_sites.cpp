// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
//
// fault_sites.h: which stepped-over faults get a line in the log. Built
// and run by run.sh.
#include "fault_sites.h"
#include <stdio.h>
#include <thread>

static int fails = 0;
#define T(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)

static fault_sites a, b, c, d;

int main()
{
	// The first fault at a place gets a line; later ones there do not
	T(a.note(0x1000, 0));
	T(!a.note(0x1000, 10));
	T(!a.note(0x1000, 5000000));
	T(a.note(0x1004, 20));
	T(a.note(0xffffffff, 30));			// pc + 1 wraps to the free mark
	T(!a.note(0xffffffff, 40));
	T(a.faults() == 6 && a.sites() == 3 && a.lines() == 3);

	// No more than FAULT_SITES_RATE lines within a second; a place left
	// out gets its line at a later fault there
	for (int i = 0; i < FAULT_SITES_RATE; i++)
		T(b.note(0x2000 + 4 * i, 1000000 + i));
	T(!b.note(0x3000, 1500000));
	T(!b.note(0x3004, 1999999));
	T(b.sites() == FAULT_SITES_RATE);
	T(b.note(0x3000, 2000000));			// the next second
	T(!b.note(0x3000, 2000001));
	T(b.note(0x3004, 2000002));

	// A fault storm at one place costs one line
	for (int i = 0; i < 100000; i++)
		c.note(0x4000, 3000000 + i);
	T(c.faults() == 100000 && c.lines() == 1);

	// A full table: no more lines, said once, and the places already in
	// it still known. Every pc is counted.
	int lines = 0;
	uint64_t now = 0;
	for (uint32_t pc = 0; pc < 4 * 100000; pc += 4, now += 1000000)
		lines += c.note(0x100000 + pc, now) ? 1 : 0;
	T(lines > 0 && lines <= FAULT_SITES_SLOTS);
	T(c.overflowed());
	T(!c.overflowed());
	T(!c.note(0x4000, now));
	T(c.faults() == 200001);
	T(!a.overflowed());

	// Two threads at once: every fault counted, each place once or twice
	std::thread t1([] { for (int i = 0; i < 20000; i++) d.note(0x8000 + 4 * (i % 64), (uint64_t)i * 1000000); });
	std::thread t2([] { for (int i = 0; i < 20000; i++) d.note(0x8000 + 4 * (i % 64), (uint64_t)i * 1000000); });
	t1.join();
	t2.join();
	T(d.faults() == 40000);
	T(d.sites() >= 64 && d.sites() <= 128);

	printf(fails ? "fault_sites: %d FAILED\n" : "fault_sites: all tests pass\n", fails);
	return fails ? 1 : 0;
}
