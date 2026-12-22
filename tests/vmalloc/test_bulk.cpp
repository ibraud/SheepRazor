// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// Checks vm_bulk.h: the start-up sequence of 64-bit Windows, the frame
// buffer through changes of mode (the case that stopped the emulator until
// 0.3.1), and the block's end. Run by tests/vmalloc/run.sh.

#include <stdio.h>
#include "vm_bulk.h"

static int failures = 0;

#define CHECK(COND) do { if (!(COND)) { printf("FAIL line %d: %s\n", __LINE__, #COND); failures++; } } while (0)

static const size_t UNIT = 0x10000, BLOCK = 0x5fff0000;
static const size_t FAILED = vm_bulk_map::FAILED;

// What main_windows.cpp asks for at start: RAM, ROM, SheepShaver's data
static void start_up(vm_bulk_map &m)
{
	m.init(BLOCK, UNIT);
	CHECK(m.acquire_fixed(0, 0x10000000) == 0);				// RAM
	CHECK(m.acquire_fixed(0x40800000, 0x500000) == 0);		// ROM
	CHECK(m.acquire_fixed(0x51000000, 0x80000) == 0);		// SheepMem
	CHECK(m.acquire_fixed(0x51080000, 0x10000) == 0);		// its stack
	CHECK(m.top == 0x51090000);
}

static void test_mode_changes(void)
{
	vm_bulk_map m;
	bool again;
	start_up(m);
	const size_t small = 640 * 482 * 4, large = 1024 * 770 * 4;

	// The frame buffer, then something after it
	const size_t fb = m.acquire(large, &again);
	CHECK(fb == 0x51090000 && !again);
	const size_t after = m.acquire(0x20000, &again);
	CHECK(after == fb + m.round_up(large) && !again);

	// Ten changes of mode between two sizes that fit: the same place
	for (int i = 0; i < 10; i++) {
		CHECK(m.release(fb));
		CHECK(m.acquire_fixed(fb, i & 1 ? large : small) == 1);
	}
	CHECK(m.top == after + 0x20000);

	// A larger mode does not fit there: refused, and placed elsewhere
	const size_t larger = 1600 * 1202 * 4;
	CHECK(m.release(fb));
	CHECK(m.acquire_fixed(fb, larger) == -1);
	const size_t fb2 = m.acquire(larger, &again);
	CHECK(fb2 == after + 0x20000 && !again);

	// The old place serves a request that fits, and says it was used
	CHECK(m.acquire(small, &again) == fb && again);

	// The new frame buffer is the topmost part: it can grow where it is
	CHECK(m.release(fb2));
	CHECK(m.top == fb2);
	CHECK(m.acquire_fixed(fb2, 2 * larger) == 1);		// used before: not zero
	CHECK(m.top == fb2 + m.round_up(2 * larger));
}

static void test_refusals(void)
{
	vm_bulk_map m;
	bool again;
	start_up(m);

	// In or across a part in use, and a part twice
	CHECK(m.acquire_fixed(0, 0x1000) == -1);
	CHECK(m.acquire_fixed(0x40000000, 0x1000000) == -1);
	CHECK(m.acquire_fixed(0x40800000, 0x500000) == -1);
	CHECK(!m.release(0x12340000));
	CHECK(m.release(0x40800000));
	CHECK(!m.release(0x40800000));
	// Had again, but not at a larger size
	CHECK(m.acquire_fixed(0x40800000, 0x600000) == -1);
	CHECK(m.acquire_fixed(0x40800000, 0x500000) == 1);

	// The block's end
	CHECK(m.acquire_fixed(BLOCK, UNIT) == -1);
	CHECK(m.acquire_fixed(BLOCK - UNIT, 2 * UNIT) == -1);
	CHECK(m.acquire(BLOCK, &again) == FAILED);
	CHECK(m.acquire((size_t)-1, &again) == FAILED);
	CHECK(m.acquire_fixed(0x52000000, (size_t)-1) == -1);
	const size_t left = BLOCK - m.top;
	CHECK(m.acquire(left + 1, &again) == FAILED);
	CHECK(m.acquire(left, &again) == 0x51090000 && !again);
	CHECK(m.top == BLOCK);
	CHECK(m.acquire(1, &again) == FAILED);
	CHECK(m.acquire_fixed(BLOCK - UNIT, UNIT) == -1);
}

static void test_table_full(void)
{
	// More parts than the table holds: they are given out all the same,
	// and one that found no room is not given back
	vm_bulk_map m;
	bool again;
	m.init(BLOCK, UNIT);
	size_t last = 0;
	for (int i = 0; i < vm_bulk_map::MAX_PARTS + 4; i++) {
		last = m.acquire(UNIT, &again);
		CHECK(last == (size_t)i * UNIT && !again);
	}
	CHECK(!m.release(last));
	CHECK(m.release(0));
	CHECK(m.acquire(1, &again) == 0 && again);
}

int main(void)
{
	test_mode_changes();
	test_refusals();
	test_table_full();
	if (failures) {
		printf("vm_bulk: %d checks FAILED\n", failures);
		return 1;
	}
	printf("vm_bulk: all checks passed\n");
	return 0;
}
