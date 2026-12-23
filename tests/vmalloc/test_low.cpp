// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// Checks vm_low.h, guest memory below 2 GB on Linux on x86-64: on any host,
// that every area the emulator maps lies in a reserved one and that the
// layout fits below the executable; on Linux on x86-64, that after the
// reservation no allocation without a fixed address lands in guest memory
// (without it, MAP_32BIT allocations do), that guest mappings replace
// their part of it, and that a place already taken is reported.
// Run by tests/vmalloc/run.sh.

#include <stdio.h>
#include <string.h>
#include "vm_low.h"

static int failures = 0;

#define CHECK(COND) do { if (!(COND)) { printf("FAIL line %d: %s\n", __LINE__, #COND); failures++; } } while (0)

static const uint64_t OFFSET = 0x10000;		// configure's default on Linux on x86-64

// What main_unix.cpp and the pseudo-kernel map (guest addresses)
static const vm_low_area guest_maps[] = {
	{ 0x00000000, 0x00003000 },		// low memory
	{ 0x10000000, 0x40000000 },		// RAM_BASE, the most RAM (1 GB, up to ROM_BASE)
	{ 0x50000000, 0x00510000 },		// ROM_BASE, ROM_AREA_SIZE + SIG_STACK_SIZE
	{ 0x50510000, 0x00080000 },		// SheepMem
	{ 0x50590000, 0x0e000000 },		// the frame buffers' area (RESERVED_SIZE, 224 MB)
	{ 0x5fffe000, 0x00002000 },		// KERNEL_DATA2_BASE
	{ 0x68070000, 0x00010000 },		// DR_EMULATOR_BASE
	{ 0x68ffe000, 0x00002000 },		// KERNEL_DATA_BASE
	{ 0x69000000, 0x00080000 },		// DR_CACHE_BASE
	{ 0xf3000000, 0x00080000 },		// the mac-io latch
	{ 0xffc00000, 0x00400000 },		// the ROM shadow
};

static void test_layout(void)
{
	CHECK(vm_low_fits(OFFSET, 4096));
	CHECK(vm_low_fits(OFFSET, 0x10000));
	CHECK(!vm_low_fits(0, 4096));				// real addressing
	CHECK(!vm_low_fits(OFFSET + 0x800, 4096));	// not whole pages
	CHECK(!vm_low_fits(0x10000000, 4096));		// would run into the executable
	CHECK(vm_low_fits(0x100000, 4096));			// a larger mmap_min_addr

	for (unsigned i = 0; i < sizeof(guest_maps) / sizeof(guest_maps[0]); i++)
		CHECK(vm_low_holds(guest_maps[i].guest, guest_maps[i].size));
	CHECK(!vm_low_holds(0x69f00000, 0x200000));	// across the first area's end
	CHECK(!vm_low_holds(0x80000000, 0x1000));
	CHECK(!vm_low_holds(0xffc00000, 0x400001));

	// The areas are in order and apart; the first, the JIT's room and the
	// executable follow one another below 2 GB
	for (int i = 1; i < VM_LOW_AREAS; i++)
		CHECK(vm_low_areas[i - 1].guest + vm_low_areas[i - 1].size <= vm_low_areas[i].guest);
	CHECK(OFFSET + vm_low_areas[0].size + VM_LOW_JIT_ROOM <= VM_LOW_IMAGE);
	CHECK(VM_LOW_IMAGE < VM_LOW_REACH);
	CHECK(OFFSET + vm_low_areas[1].guest >= VM_LOW_HEAP_END);
}

#if defined(__linux__) && defined(__x86_64__)
#include <stdlib.h>
#include <unistd.h>
#include <sys/wait.h>

static bool in_guest(void *p, size_t size)
{
	const uint64_t a = (uint64_t)(uintptr_t)p;
	for (int i = 0; i < VM_LOW_AREAS; i++) {
		const uint64_t lo = OFFSET + vm_low_areas[i].guest, hi = lo + vm_low_areas[i].size;
		if (a < hi && a + size > lo)
			return true;
	}
	return false;
}

// As vm_alloc.cpp asks for the code cache, the JIT's data and the decode
// cache: MAP_32BIT with a hint
static void *alloc_32bit(size_t size)
{
	return mmap((void *)0x10000000, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
}

static void test_host(void)
{
	unsigned long min_addr = 0;
	FILE *f = fopen("/proc/sys/vm/mmap_min_addr", "r");
	if (f) {
		if (fscanf(f, "%lu", &min_addr) != 1)
			min_addr = 0;
		fclose(f);
	}
	// Below vm.mmap_min_addr the kernel refuses, and the error says why
	if (min_addr > 0x1000) {
		void *at = NULL;
		errno = 0;
		CHECK(vm_low_reserve(0x1000, &at) == -1);
		CHECK(at == (void *)0x1000 && errno != 0);
	}
	if (min_addr > OFFSET) {
		printf("vm_low: vm.mmap_min_addr is %lu here, above the offset: the host checks are left out\n", min_addr);
		return;
	}

	// Without the reservation (a child process): where MAP_32BIT memory goes
	fflush(stdout);
	pid_t pid = fork();
	if (pid == 0) {
		int inside = 0;
		for (int i = 0; i < 16; i++) {
			void *p = alloc_32bit(8 << 20);
			if (p != MAP_FAILED && in_guest(p, 8 << 20))
				inside++;
		}
		_exit(inside);
	}
	int status = 0;
	waitpid(pid, &status, 0);
	printf("vm_low: without the reservation, %d of 16 MAP_32BIT allocations lie in guest memory\n", WEXITSTATUS(status));

	void *where = NULL;
	CHECK(vm_low_reserve(OFFSET, &where) == 0);
	if (failures)
		return;

	// Nothing without a fixed address lands in guest memory, and
	// MAP_32BIT memory stays below 2 GB
	for (int i = 0; i < 16; i++) {
		void *p = alloc_32bit(8 << 20);
		CHECK(p != MAP_FAILED);
		if (p == MAP_FAILED)
			break;
		CHECK(!in_guest(p, 8 << 20));
		CHECK((uint64_t)(uintptr_t)p + (8 << 20) <= VM_LOW_REACH);
	}
	for (int i = 0; i < 64; i++) {
		void *p = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		CHECK(p != MAP_FAILED && !in_guest(p, 1 << 20));
		void *q = malloc(1 << 20);
		CHECK(q && !in_guest(q, 1 << 20));
	}

	// A guest mapping replaces its part of the reservation
	char *ram = (char *)(uintptr_t)(OFFSET + 0x10000000);
	CHECK(mmap(ram, 16 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == ram);
	memset(ram, 0x5a, 16 << 20);
	CHECK(ram[(16 << 20) - 1] == 0x5a);
	char *low = (char *)(uintptr_t)OFFSET;
	CHECK(mmap(low, 0x3000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == low);
	low[0] = 1;
	CHECK(low[0] == 1);

	// A place that is taken is reported, with the address, and nothing
	// of the second try stays mapped
	where = NULL;
	CHECK(vm_low_reserve(OFFSET, &where) == -1);
	CHECK(where == (void *)(uintptr_t)OFFSET);
	CHECK(ram[0] == 0x5a);
}
#else
static void test_host(void)
{
	printf("vm_low: not Linux on x86-64: the host checks are left out\n");
}
#endif

int main(void)
{
	test_layout();
	test_host();
	printf(failures ? "vm_low: %d FAILED\n" : "vm_low: ok\n", failures);
	return failures != 0;
}
