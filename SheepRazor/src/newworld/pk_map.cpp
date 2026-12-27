/*
 *  pk_map.cpp - host memory for the pseudo-kernel's fixed guest areas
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

#include "sysdeps.h"

#ifndef _WIN32
#include <sys/types.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#endif

#include "cpu_emulation.h"
#include "main.h"
#include "vm_alloc.h"
#include "pseudo_kernel.h"
#include "pk_internal.h"

// Owned by the platform's main and by vm_alloc.cpp, which have no header
// for them
// Where the kernel pages are arrays in the emulator, not memory at their
// guest addresses: macOS x86-64 (main_unix.cpp)
#if defined(MEM_BULK) && !defined(_WIN32) || defined(__APPLE__) && defined(__x86_64__)
#define PK_KERNEL_PAGES_ARRAYS 1
#endif
#if defined(MEM_BULK) || PK_KERNEL_PAGES_ARRAYS
extern uint8 *volatile gKernelData2;		// the second kernel page, in every memory access (vm.hpp)
#endif
#if defined(MEM_BULK) && defined(_WIN32)
extern void vm_bulk_also(uintptr guest_addr, size_t size);
#endif

#ifdef _WIN32
// Windows: the mac-io latch and the ROM shadow have fixed places, and
// whatever is allocated first gets them. The platform's main reserves both
// (address space only) before it allocates anything else, and
// pk_map_fixed commits the pages when a NewWorld ROM runs.
// On 64-bit Windows guest memory is one block of 1.5 GB (MEM_BULK) that
// vm_init() places, and both areas lie past its end: at their guest
// addresses from the block's start all the same, beyond 4 GB in the
// host's address space, so that every memory access reaches them as it
// reaches RAM. vm_init() is told of them here; it places the block where
// they are free and reserves them with it.
static const uint32 pk_reserve_addr[2] = { PK_MACIO_BASE, PK_ROM_SHADOW };
static const uint32 pk_reserve_size[2] = { PK_MACIO_SIZE, ROM_SIZE };
static bool pk_reserve_held[2];

void PkReserveAreas(void)
{
	for (int i = 0; i < 2; i++) {
#ifdef MEM_BULK
		vm_bulk_also(pk_reserve_addr[i], pk_reserve_size[i]);
		pk_reserve_held[i] = true;		// pk_map_fixed finds out
#else
		pk_reserve_held[i] = VirtualAlloc(Mac2HostAddr(pk_reserve_addr[i]), pk_reserve_size[i], MEM_RESERVE, PAGE_NOACCESS) != NULL;
#endif
	}
}

// What holds the place: the host address, and the module if it is one
static void report_holder(uint32 addr)
{
	MEMORY_BASIC_INFORMATION mbi;
	if (VirtualQuery(Mac2HostAddr(addr), &mbi, sizeof(mbi))) {
		char name[MAX_PATH] = "";
		if (mbi.Type == MEM_IMAGE)
			GetModuleFileNameA((HMODULE)mbi.AllocationBase, name, sizeof(name));
		fprintf(stderr, "NewWorld: host %p is in an allocation at %p (state %lx, type %lx) %s\n", (void *)Mac2HostAddr(addr),
			mbi.AllocationBase, (unsigned long)mbi.State, (unsigned long)mbi.Type, name);
	}
}
#else
void PkReserveAreas(void)
{
}
#endif

bool pk_map_fixed(uint32 addr, uint32 size, const char *what)
{
#ifdef _WIN32
	for (int i = 0; i < 2; i++)
		if (pk_reserve_held[i] && addr == pk_reserve_addr[i] && size <= pk_reserve_size[i]
			&& VirtualAlloc(Mac2HostAddr(addr), size, MEM_COMMIT, PAGE_READWRITE))
			return true;
#endif
#if defined(_WIN32) && defined(MEM_BULK)
	// Past the end of the block, where vm_acquire_fixed has nothing to give
	const bool failed = VirtualAlloc(Mac2HostAddr(addr), size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) == NULL;
#else
	const bool failed = vm_acquire_fixed(Mac2HostAddr(addr), size) < 0;
#endif
	if (failed) {
		fprintf(stderr, "NewWorld: cannot map %s at %08x (%08x bytes)\n", what, addr, size);
#ifdef _WIN32
		report_holder(addr);
#endif
		return false;
	}
	return true;
}

// The InfoRecord page shares one shm segment with KernelData; here the
// two must be separate (NKSystemInfo at IRP+0xdc0 would overlay
// NanoKernelInfo at KDP+0xdc0).
bool pk_unalias_irp(void)
{
#if PK_KERNEL_PAGES_ARRAYS
	// Both kernel pages are one array there, in every memory access
	// (vm.hpp, sigsegv.cpp's safeLoad, and on macOS x86-64 the dyngen
	// ops' TRANS_RAX and TRANS_RDX); the second one moves to an array of
	// its own
	static uint8 irp_page[KERNEL_AREA_SIZE];
	memset(irp_page, 0, sizeof(irp_page));
	gKernelData2 = irp_page;
	return true;
#elif defined(_WIN32)
	// Windows: two views of one section, each from an allocation boundary
	// (64 KB) and a whole number of them long (kernel_data_init in
	// main_windows.cpp). The second view gives way to memory of its own.
	SYSTEM_INFO si;
	GetSystemInfo(&si);
	const uint32 gran = si.dwAllocationGranularity;
	const uint32 base = PK_IRP & -gran;
	const uint32 size = (KERNEL_AREA_SIZE + gran - 1) & -gran;
	if (!UnmapViewOfFile(Mac2HostAddr(base))) {
		fprintf(stderr, "NewWorld: cannot unmap the second kernel page: error %lu\n", (unsigned long)GetLastError());
		return false;
	}
	if (!pk_map_fixed(base, size, "the InfoRecord page"))
		return false;
	memset(Mac2HostAddr(base), 0, size);
	return true;
#else
	const uint32 base = PK_IRP & -SHMLBA;
	const uint32 size = (KERNEL_AREA_SIZE + SHMLBA - 1) & -SHMLBA;
	if (shmdt(Mac2HostAddr(base)) != 0) {
		fprintf(stderr, "NewWorld: cannot detach the second kernel page: %s\n", strerror(errno));
		return false;
	}
	if (!pk_map_fixed(base, size, "the InfoRecord page"))
		return false;
	memset(Mac2HostAddr(base), 0, size);
	return true;
#endif
}
