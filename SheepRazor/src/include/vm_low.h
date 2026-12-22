/*
 *  vm_low.h - Guest memory below 2 GB on Linux on x86-64
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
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
 */

#ifndef VM_LOW_H
#define VM_LOW_H

#include <stdint.h>
#include <errno.h>

// Linux on x86-64 under direct addressing with a small offset (configure's
// default there: 64 KB, the stock vm.mmap_min_addr). The dyngen JIT's code
// reaches guest memory at a 32-bit displacement and the emulator's code
// and data at 32-bit addresses, so everything it touches lies below 2 GB:
//
//   offset .. offset + 0x6a000000   the guest's first 1.66 GB: low memory,
//                                   RAM, the ROM, the emulator's data, the
//                                   frame buffers, both kernel pages
//   above that, below the image     the code cache, the JIT's data and the
//                                   decode cache (mmap with MAP_32BIT)
//   0x78048000                      the executable (ldscripts/linux-x86_64.ld)
//   past the image                  the brk heap, which the kernel starts
//                                   up to 1 GB further on
//
// The areas below are reserved at start-up, before anything is allocated,
// so that the kernel gives none of their addresses to an mmap without a
// fixed address and no guest mapping lands on memory of the host's. The
// two above 2 GB are the NewWorld pseudo-kernel's (pk_internal.h); only
// the interpreter and the handlers reach them.
struct vm_low_area {
	uint64_t guest;		// guest address
	uint64_t size;
};

static const vm_low_area vm_low_areas[] = {
	{ 0x00000000, 0x6a000000 },		// low memory to the end of the DR cache's place
	{ 0xf3000000, 0x00080000 },		// PK_MACIO_BASE, PK_MACIO_SIZE
	{ 0xffc00000, 0x00400000 },		// PK_ROM_SHADOW, ROM_SIZE
};
static const int VM_LOW_AREAS = sizeof(vm_low_areas) / sizeof(vm_low_areas[0]);

static const uint64_t VM_LOW_IMAGE = 0x78048000;	// the executable's start
static const uint64_t VM_LOW_REACH = 0x80000000;	// 2 GB
static const uint64_t VM_LOW_JIT_ROOM = 0x04000000;	// least room kept below the image
static const uint64_t VM_LOW_HEAP_END = 0xc0000000;	// the brk heap starts below this

// Whether the layout above holds with this offset. If not (a large offset
// was configured), nothing is reserved and guest memory is mapped as under
// direct addressing elsewhere.
static inline bool vm_low_fits(uint64_t offset, uint64_t page_size)
{
	if (offset == 0 || offset % page_size != 0)
		return false;
	if (offset + vm_low_areas[0].size + VM_LOW_JIT_ROOM > VM_LOW_IMAGE)
		return false;
	for (int i = 1; i < VM_LOW_AREAS; i++)
		if (offset + vm_low_areas[i].guest < VM_LOW_HEAP_END)
			return false;
	return true;
}

// Whether a guest range lies wholly inside one reserved area
static inline bool vm_low_holds(uint64_t guest, uint64_t size)
{
	for (int i = 0; i < VM_LOW_AREAS; i++)
		if (guest >= vm_low_areas[i].guest && size <= vm_low_areas[i].size
			&& guest - vm_low_areas[i].guest <= vm_low_areas[i].size - size)
			return true;
	return false;
}

#if defined(__linux__)
#include <sys/mman.h>
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

// Reserves every area at offset plus its guest address, with no memory
// and no access. Returns 0, or -1 with *where set to the host address that
// could not be had (errno 0: something else is mapped there). On failure
// the areas reserved so far are given back.
static inline int vm_low_reserve(uint64_t offset, void **where)
{
	for (int i = 0; i < VM_LOW_AREAS; i++) {
		void *want = (void *)(uintptr_t)(offset + vm_low_areas[i].guest);
		// A kernel that does not know MAP_FIXED_NOREPLACE (before 4.17)
		// takes the address as a hint
		void *got = mmap(want, vm_low_areas[i].size, PROT_NONE,
			MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
		if (got == want)
			continue;
		const int err = got == MAP_FAILED ? errno : 0;
		if (got != MAP_FAILED)
			munmap(got, vm_low_areas[i].size);
		while (--i >= 0)
			munmap((void *)(uintptr_t)(offset + vm_low_areas[i].guest), vm_low_areas[i].size);
		*where = want;
		errno = err;
		return -1;
	}
	return 0;
}
#endif

#endif
