/*
 *  vm_alloc.cpp - Wrapper to various virtual memory allocation schemes
 *                 (supports mmap, vm_allocate or fallbacks to malloc)
 *
 *  Basilisk II (C) 1997-2008 Christian Bauer
 *  Changed for SheepRazor by Isaac Braud, 2026 (see COPYRIGHT).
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

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#ifdef HAVE_FCNTL_H
#include <fcntl.h>
#endif

#ifdef HAVE_WIN32_VM
#define WIN32_LEAN_AND_MEAN /* avoid including junk */
#include <windows.h>
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <assert.h>
#include "vm_alloc.h"

#if defined(__APPLE__) && defined(__MACH__)
#include <sys/utsname.h>
#endif

#ifdef HAVE_MACH_VM
#ifndef HAVE_MACH_TASK_SELF
#ifdef HAVE_TASK_SELF
#define mach_task_self task_self
#else
#error "No task_self(), you lose."
#endif
#endif
#endif

#ifdef HAVE_WIN32_VM
/* Windows is either ILP32 or LLP64 */
typedef UINT_PTR vm_uintptr_t;
#else
/* Other systems are sane as they are either ILP32 or LP64 */
typedef unsigned long vm_uintptr_t;
#endif

/* We want MAP_32BIT, if available, for SheepShaver and BasiliskII
   because the emulated target is 32-bit and this helps to allocate
   memory so that branches could be resolved more easily (32-bit
   displacement to code in .text), on AMD64 for example.  */
#if defined(__hpux)
#define MAP_32BIT MAP_ADDR32
#endif
#ifndef MAP_32BIT
#define MAP_32BIT 0
#endif
#if defined(__FreeBSD__) || defined(__NetBSD__)
#define FORCE_MAP_32BIT MAP_FIXED
#else
#define FORCE_MAP_32BIT MAP_32BIT
#endif
#ifndef MAP_ANON
#define MAP_ANON 0
#endif
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS 0
#endif
#ifdef MEM_BULK
#define MAP_EXTRA_FLAGS 0
#else
#define MAP_EXTRA_FLAGS (MAP_32BIT)
#endif
#ifdef HAVE_MMAP_VM
#if (defined(__linux__) && defined(__i386__)) || defined(__sun__) || defined(__FreeBSD__) || defined(__NetBSD__) || HAVE_LINKER_SCRIPT
/* Force a reasonable address below 0x80000000 on x86 so that we
   don't get addresses above when the program is run on AMD64.
   NOTE: this is empirically determined on Linux/x86.  */
#define MAP_BASE	0x10000000
#else
#define MAP_BASE	0x00000000
#endif
static char * next_address = (char *)MAP_BASE;
#ifdef HAVE_MMAP_ANON
#define map_flags	(MAP_ANON | MAP_EXTRA_FLAGS)
#define zero_fd		-1
#else
#ifdef HAVE_MMAP_ANONYMOUS
#define map_flags	(MAP_ANONYMOUS | MAP_EXTRA_FLAGS)
#define zero_fd		-1
#else
#define map_flags	(MAP_EXTRA_FLAGS)
static int zero_fd	= -1;
#endif
#endif
#endif

/* Translate generic VM map flags to host values.  */

#ifdef HAVE_MMAP_VM
static int translate_map_flags(int vm_flags)
{
	int flags = 0;
	if (vm_flags & VM_MAP_SHARED)
		flags |= MAP_SHARED;
	if (vm_flags & VM_MAP_PRIVATE)
		flags |= MAP_PRIVATE;
	if (vm_flags & VM_MAP_FIXED)
		flags |= MAP_FIXED;
	if (vm_flags & VM_MAP_32BIT)
		flags |= FORCE_MAP_32BIT;
	return flags;
}
#endif

/* Align ADDR and SIZE to 64K boundaries.  */

#ifdef HAVE_WIN32_VM
static inline LPVOID align_addr_segment(LPVOID addr)
{
	return LPVOID(vm_uintptr_t(addr) & ~vm_uintptr_t(0xFFFF));
}

static inline DWORD align_size_segment(LPVOID addr, DWORD size)
{
	return size + ((vm_uintptr_t)addr - (vm_uintptr_t)align_addr_segment(addr));
}

#ifdef _WIN64
// Areas of the guest's address space past the end of the MEM_BULK block,
// asked for before vm_init(): the block goes where they are free as well,
// and they are reserved with it (address space only). They lie beyond
// 4 GB in the host's address space, where memory accesses reach them as
// they reach the block: at the block's start plus the guest address.
// The areas the emulator cannot do without come first in the table
// (vm_bulk_need: the two kernel pages), then the others (vm_bulk_also).
static struct { vm_uintptr_t addr; size_t size; } win64_also[6];
static int win64_also_count = 0;
static int win64_need_count = 0;
static bool win64_also_wanted = false;	// set while vm_init() places the block

void vm_bulk_also(vm_uintptr_t guest_addr, size_t size)
{
	if (win64_also_count < 6) {
		win64_also[win64_also_count].addr = guest_addr;
		win64_also[win64_also_count].size = size;
		win64_also_count++;
	}
}

void vm_bulk_need(vm_uintptr_t guest_addr, size_t size)
{
	if (win64_also_count < 6) {
		for (int i = win64_also_count; i > win64_need_count; i--)
			win64_also[i] = win64_also[i - 1];
		win64_also[win64_need_count].addr = guest_addr;
		win64_also[win64_need_count].size = size;
		win64_need_count++;
		win64_also_count++;
	}
}

// Is the range free? If not, *busy_end is the end of what lies in it
static bool win64_range_free(vm_uintptr_t a, size_t size, vm_uintptr_t *busy_end)
{
	MEMORY_BASIC_INFORMATION mbi;
	vm_uintptr_t p = a;
	while (p < a + size) {
		if (VirtualQuery((LPCVOID)p, &mbi, sizeof(mbi)) != sizeof(mbi)) {
			*busy_end = a + size;
			return false;
		}
		const vm_uintptr_t end = (vm_uintptr_t)mbi.BaseAddress + mbi.RegionSize;
		if (mbi.State != MEM_FREE) {
			*busy_end = end;
			return false;
		}
		p = end;
	}
	return true;
}

// VM_MAP_32BIT on 64-bit Windows: below 2 GB, where the x86-64 JIT reaches
// guest memory with a signed 32-bit displacement. With ASLR, VirtualAlloc
// alone places memory anywhere.
static LPVOID win64_alloc_low_pass(size_t size, DWORD alloc_type, int also_count)
{
	SYSTEM_INFO si;
	GetSystemInfo(&si);
	const vm_uintptr_t gran = si.dwAllocationGranularity;
	const vm_uintptr_t limit = 0x80000000;
	vm_uintptr_t p = (vm_uintptr_t)si.lpMinimumApplicationAddress;
	MEMORY_BASIC_INFORMATION mbi;
	while (p < limit && VirtualQuery((LPCVOID)p, &mbi, sizeof(mbi)) == sizeof(mbi)) {
		const vm_uintptr_t end = (vm_uintptr_t)mbi.BaseAddress + mbi.RegionSize;
		vm_uintptr_t a = ((vm_uintptr_t)mbi.BaseAddress + gran - 1) & ~(gran - 1);
		while (mbi.State == MEM_FREE && a + size <= end && a + size <= limit) {
			// Past whatever lies in one of the areas
			vm_uintptr_t next = 0;
			for (int i = 0; i < also_count; i++) {
				vm_uintptr_t busy_end;
				if (!win64_range_free(a + win64_also[i].addr, win64_also[i].size, &busy_end)) {
					const vm_uintptr_t n = busy_end > win64_also[i].addr ? (busy_end - win64_also[i].addr + gran - 1) & ~(gran - 1) : 0;
					if (n > next)
						next = n;
					if (next <= a)
						next = a + gran;
				}
			}
			if (next) {
				a = next;
				continue;
			}
			LPVOID r = VirtualAlloc((LPVOID)a, size, alloc_type, PAGE_EXECUTE_READWRITE);
			if (r == NULL)
				break;
			int held = 0;
			while (held < also_count && VirtualAlloc((LPVOID)(a + win64_also[held].addr), win64_also[held].size, MEM_RESERVE, PAGE_NOACCESS))
				held++;
			if (held == also_count)
				return r;
			// Another thread took one of them meanwhile
			while (held-- > 0)
				VirtualFree((LPVOID)(a + win64_also[held].addr), 0, MEM_RELEASE);
			VirtualFree(r, 0, MEM_RELEASE);
			a += gran;
		}
		p = end;
	}
	return NULL;
}

static LPVOID win64_alloc_low(size_t size, DWORD alloc_type)
{
	// With every area; failing that with those needed; failing that alone
	LPVOID r = NULL;
	if (win64_also_wanted && win64_also_count > win64_need_count)
		r = win64_alloc_low_pass(size, alloc_type, win64_also_count);
	if (r == NULL && win64_also_wanted && win64_need_count > 0)
		r = win64_alloc_low_pass(size, alloc_type, win64_need_count);
	if (r == NULL)
		r = win64_alloc_low_pass(size, alloc_type, 0);
	return r;
}
#endif
#endif

/* Translate generic VM prot flags to host values.  */

#ifdef HAVE_WIN32_VM
static int translate_prot_flags(int prot_flags)
{
	int prot = PAGE_READWRITE;
	if (prot_flags == (VM_PAGE_EXECUTE | VM_PAGE_READ | VM_PAGE_WRITE))
		prot = PAGE_EXECUTE_READWRITE;
	else if (prot_flags == (VM_PAGE_EXECUTE | VM_PAGE_READ))
		prot = PAGE_EXECUTE_READ;
	else if (prot_flags == (VM_PAGE_READ | VM_PAGE_WRITE))
		prot = PAGE_READWRITE;
	else if (prot_flags == VM_PAGE_READ)
		prot = PAGE_READONLY;
	else if (prot_flags == 0)
		prot = PAGE_NOACCESS;
	return prot;
}
#endif

/* Translate Mach return codes to POSIX errno values. */
#ifdef HAVE_MACH_VM
static int vm_error(kern_return_t ret_code)
{
	switch (ret_code) {
		case KERN_SUCCESS:
			return 0;
		case KERN_INVALID_ADDRESS:
		case KERN_NO_SPACE:
			return ENOMEM;
		case KERN_PROTECTION_FAILURE:
			return EACCES;
		default:
			return EINVAL;
	}
}
#endif

#ifdef MEM_BULK
#include "vm_bulk.h"
vm_uintptr_t VMBaseDiff;
static const int ALLOC_UNIT = 0x10000;
static vm_bulk_map bulk;	// the parts of the block given out
static void *vm_acquire_internal(size_t size, int options);
static int vm_acquire_fixed_internal(void *addr, size_t size, int options);
#endif

/* Initialize the VM system. Returns 0 if successful, -1 for errors.  */

int vm_init(void)
{
#ifdef HAVE_MMAP_VM
#ifndef zero_fd
	zero_fd = open("/dev/zero", O_RDWR);
	if (zero_fd < 0)
		return -1;
#endif
#endif

// On 10.4 and earlier, reset CrashReporter's task signal handler to
// avoid having it show up for signals that get handled.
#if defined(__APPLE__) && defined(__MACH__)
	struct utsname info;

	if (!uname(&info) && atoi(info.release) <= 8) {
		task_set_exception_ports(mach_task_self(),
			EXC_MASK_BAD_ACCESS | EXC_MASK_ARITHMETIC,
			MACH_PORT_NULL,
			EXCEPTION_STATE_IDENTITY,
			MACHINE_THREAD_STATE);
	}
#endif

#ifdef MEM_BULK
#ifdef _WIN64
	// The block ends 64 KB short of 0x60000000: the second kernel page
	// (0x5fffe000) is in that last piece, which is mapped apart from the
	// block, as a view of the section that the first kernel page
	// (0x68ffe000) is a view of too (main_windows.cpp, kernel_data_init)
	const size_t bulk_size = 0x5fff0000;
	win64_also_wanted = true;
	VMBaseDiff = (vm_uintptr_t)vm_acquire_internal(bulk_size, VM_MAP_DEFAULT | VM_MAP_32BIT);
	win64_also_wanted = false;
#else
	const size_t bulk_size = 0x60000000;
	VMBaseDiff = (vm_uintptr_t)vm_acquire_internal(bulk_size, VM_MAP_DEFAULT);
#endif
	bulk.init(bulk_size, ALLOC_UNIT);
#endif
	return 0;
}

/* Deallocate all internal data used to wrap virtual memory allocators.  */

void vm_exit(void)
{
#ifdef HAVE_MMAP_VM
#ifndef zero_fd
	if (zero_fd != -1) {
		close(zero_fd);
		zero_fd = -1;
	}
#endif
#endif
}

static void *reserved_buf;
// 80 MB for the first display (6K Retina) and 48 MB for each of three more.
// In the guest's address space the area lies between the ROM and the
// emulator's own data (0x60000000), where there are about 250 MB.
static const size_t RESERVED_SIZE = (80 + 3 * 48) * 1024 * 1024;

void *vm_acquire_reserved(size_t size) {
	assert(reserved_buf && size <= RESERVED_SIZE);
	return reserved_buf;
}

// A place inside the reserved area, for another display's frame buffer
void *vm_reserved_at(size_t offset) {
	assert(reserved_buf && offset < RESERVED_SIZE);
	return (char *)reserved_buf + offset;
}

// The whole reserved area, NULL if there is none. It is mapped read and
// write once, by vm_init_reserved(), and stays so: frame buffers are
// placed in it, never mapped or unmapped.
void *vm_reserved_area(size_t *size) {
	*size = reserved_buf ? RESERVED_SIZE : 0;
	return reserved_buf;
}

int vm_init_reserved(void *hostAddress) {
    int result = vm_acquire_fixed(hostAddress, RESERVED_SIZE);
    if (result >= 0)
        reserved_buf = hostAddress;
    return result;
}

/* Allocate zero-filled memory of SIZE bytes. The mapping is private
   and default protection bits are read / write. The return value
   is the actual mapping address chosen or VM_MAP_FAILED for errors.  */

static void *vm_acquire_internal(size_t size, int options)
{
	void * addr;
	
	errno = 0;

	// VM_MAP_FIXED are to be used with vm_acquire_fixed() only
	if (options & VM_MAP_FIXED)
		return VM_MAP_FAILED;

#ifndef HAVE_VM_WRITE_WATCH
	if (options & VM_MAP_WRITE_WATCH)
		return VM_MAP_FAILED;
#endif

#if defined(HAVE_MACH_VM)
	// vm_allocate() returns a zero-filled memory region
	kern_return_t ret_code = vm_allocate(mach_task_self(), (vm_address_t *)&addr, reserved_buf ? size : size + RESERVED_SIZE, TRUE);
	if (ret_code != KERN_SUCCESS) {
		errno = vm_error(ret_code);
		return VM_MAP_FAILED;
	}
	if (!reserved_buf)
		reserved_buf = (char *)addr + size;
#elif defined(HAVE_MMAP_VM)
	int fd = zero_fd;
	int the_map_flags = translate_map_flags(options) | map_flags;
#ifdef __aarch64__
	if ((addr = mmap((caddr_t)next_address, reserved_buf ? size : size + RESERVED_SIZE, VM_PAGE_DEFAULT, the_map_flags, fd, 0)) == (void *)MAP_FAILED)
		return VM_MAP_FAILED;
	if (!reserved_buf)
		reserved_buf = (char *)addr + size;
#else
	if ((addr = mmap((caddr_t)next_address, size, VM_PAGE_DEFAULT, the_map_flags, fd, 0)) == (void *)MAP_FAILED)
		return VM_MAP_FAILED;
#endif
#if USE_JIT
	// Sanity checks for 64-bit platforms
	if (sizeof(void *) == 8 && (options & VM_MAP_32BIT) && !((char *)addr <= (char *)0xffffffff))
		return VM_MAP_FAILED;
#endif
	next_address = (char *)addr + size;
#elif defined(HAVE_WIN32_VM)
	int alloc_type = MEM_RESERVE | MEM_COMMIT;
	if (options & VM_MAP_WRITE_WATCH)
	  alloc_type |= MEM_WRITE_WATCH;

	addr = NULL;
#ifdef _WIN64
	if (options & VM_MAP_32BIT)
		addr = win64_alloc_low(size, alloc_type);
#endif
	if (addr == NULL && (addr = VirtualAlloc(NULL, size, alloc_type, PAGE_EXECUTE_READWRITE)) == NULL)
		return VM_MAP_FAILED;
#else
	if ((addr = calloc(size, 1)) == 0)
		return VM_MAP_FAILED;
	
	// Omit changes for protections because they are not supported in this mode
	return addr;
#endif

	// Explicitly protect the newly mapped region here because on some systems,
	// say MacOS X, mmap() doesn't honour the requested protection flags.
	if (vm_protect(addr, size, VM_PAGE_DEFAULT) != 0)
		return VM_MAP_FAILED;
	
	//fprintf(stderr, "vm_acquire_internal: %lx\n", (vm_uintptr_t)addr);
	return addr;
}

/* Allocate zero-filled memory at exactly ADDR (which must be page-aligned).
   Returns 0 if successful, -1 on errors.  */

static int vm_acquire_fixed_internal(void * addr, size_t size, int options)
{
	errno = 0;
	
	// Fixed mappings are required to be private
	if (options & VM_MAP_SHARED)
		return -1;

#ifndef HAVE_VM_WRITE_WATCH
	if (options & VM_MAP_WRITE_WATCH)
		return -1;
#endif

#if defined(HAVE_MACH_VM)
	// vm_allocate() returns a zero-filled memory region
	kern_return_t ret_code = vm_allocate(mach_task_self(), (vm_address_t *)&addr, size, 0);
	if (ret_code != KERN_SUCCESS) {
		errno = vm_error(ret_code);
		return -1;
	}
#elif defined(HAVE_MMAP_VM)
	int fd = zero_fd;
	int the_map_flags = translate_map_flags(options) | map_flags | MAP_FIXED;

	if (mmap((caddr_t)addr, size, VM_PAGE_DEFAULT, the_map_flags, fd, 0) == (void *)MAP_FAILED)
		return -1;
#elif defined(HAVE_WIN32_VM)
	// Windows cannot allocate Low Memory
	if (addr == NULL)
		return -1;

	int alloc_type = MEM_RESERVE | MEM_COMMIT;
	if (options & VM_MAP_WRITE_WATCH)
	  alloc_type |= MEM_WRITE_WATCH;

	// Allocate a possibly offset region to align on 64K boundaries
	LPVOID req_addr = align_addr_segment(addr);
	DWORD  req_size = align_size_segment(addr, size);
	LPVOID ret_addr = VirtualAlloc(req_addr, req_size, alloc_type, PAGE_EXECUTE_READWRITE);
	if (ret_addr != req_addr)
		return -1;
#else
	// Unsupported
	return -1;
#endif

	// Explicitly protect the newly mapped region here because on some systems,
	// say MacOS X, mmap() doesn't honour the requested protection flags.
	if (vm_protect(addr, size, VM_PAGE_DEFAULT) != 0)
		return -1;

	return 0;
}

void *vm_acquire(size_t size, int options) {
#ifdef MEM_BULK
	bool again;
	const size_t addr_mac = bulk.acquire(size, &again);
	if (addr_mac == vm_bulk_map::FAILED) {
		errno = ENOMEM;
		return VM_MAP_FAILED;
	}
	void *addr = (void *)(addr_mac + VMBaseDiff);
	if (vm_protect(addr, size, VM_PAGE_DEFAULT) != 0)
		return VM_MAP_FAILED;
	if (again)
		memset(addr, 0, size);
	return addr;
#else
	return vm_acquire_internal(size, options);
#endif
}

int vm_acquire_fixed(void *addr, size_t size, int options) {
#ifdef MEM_BULK
	vm_uintptr_t addr_mac = (vm_uintptr_t)addr - VMBaseDiff;
	// A part given back can be had again: the frame buffer asks for its
	// old address at every change of mode. (Until 0.3.1 this stopped the
	// emulator there, on an assertion that addresses only go up.)
	const int how = bulk.acquire_fixed(addr_mac, size);
	if (how < 0) {
		errno = ENOMEM;
		return -1;
	}
	if (vm_protect(addr, size, VM_PAGE_DEFAULT) != 0)
		return -1;
	if (how > 0)
		memset(addr, 0, size);
	return 0; // success
#else
	return vm_acquire_fixed_internal(addr, size, options);
#endif
}

/* Deallocate any mapping for the region starting at ADDR and extending
   LEN bytes. Returns 0 if successful, -1 on errors.  */

int vm_release(void * addr, size_t size)
{
	// Safety check: don't try to release memory that was not allocated
	if (addr == VM_MAP_FAILED)
		return 0;

#ifdef MEM_BULK
	// A part of the block is given back to its record only: the block
	// stays mapped
	if ((vm_uintptr_t)addr - VMBaseDiff < bulk.limit)
		return bulk.release((vm_uintptr_t)addr - VMBaseDiff) ? 0 : -1;
#endif

#ifdef HAVE_MACH_VM
	if (vm_deallocate(mach_task_self(), (vm_address_t)addr, size) != KERN_SUCCESS)
		return -1;
#else
#ifdef HAVE_MMAP_VM
	if (munmap((caddr_t)addr, size) != 0)
		return -1;
#else
#ifdef HAVE_WIN32_VM
	if (VirtualFree(align_addr_segment(addr), 0, MEM_RELEASE) == 0)
		return -1;
#else
	free(addr);
#endif
#endif
#endif
	
	return 0;
}

/* Change the memory protection of the region starting at ADDR and
   extending LEN bytes to PROT. Returns 0 if successful, -1 for errors.  */

int vm_protect(void * addr, size_t size, int prot)
{
#ifdef HAVE_MACH_VM
	int ret_code = vm_protect(mach_task_self(), (vm_address_t)addr, size, 0, prot);
	return ret_code == KERN_SUCCESS ? 0 : -1;
#else
#ifdef HAVE_MMAP_VM
	int ret_code = mprotect((caddr_t)addr, size, prot);
	return ret_code == 0 ? 0 : -1;
#else
#ifdef HAVE_WIN32_VM
	DWORD old_prot;
	int ret_code = VirtualProtect(addr, size, translate_prot_flags(prot), &old_prot);
	return ret_code != 0 ? 0 : -1;
#else
	// Unsupported
	return -1;
#endif
#endif
#endif
}

/* Return the addresses of the pages that got modified in the
   specified range [ ADDR, ADDR + SIZE [ since the last reset of the watch
   bits. Returns 0 if successful, -1 for errors.  */

int vm_get_write_watch(void * addr, size_t size,
					   void ** pages, unsigned int * n_pages,
					   int options)
{
#ifdef HAVE_VM_WRITE_WATCH
#ifdef HAVE_WIN32_VM
	DWORD flags = 0;
	if (options & VM_WRITE_WATCH_RESET)
		flags |= WRITE_WATCH_FLAG_RESET;

	ULONG page_size;
	ULONG_PTR count = *n_pages;
	int ret_code = GetWriteWatch(flags, addr, size, pages, &count, &page_size);
	if (ret_code != 0)
		return -1;

	*n_pages = count;
	return 0;
#endif
#endif
	// Unsupported
	return -1;
}

/* Reset the write-tracking state for the specified range [ ADDR, ADDR
   + SIZE [. Returns 0 if successful, -1 for errors.  */

int vm_reset_write_watch(void * addr, size_t size)
{
#ifdef HAVE_VM_WRITE_WATCH
#ifdef HAVE_WIN32_VM
	int ret_code = ResetWriteWatch(addr, size);
	return ret_code == 0 ? 0 : -1;
#endif
#endif
	// Unsupported
	return -1;
}

/* Returns the size of a page.  */

int vm_get_page_size(void)
{
#ifdef HAVE_WIN32_VM
	static vm_uintptr_t page_size = 0;
	if (page_size == 0) {
		SYSTEM_INFO si;
		GetSystemInfo(&si);
		page_size = si.dwAllocationGranularity;
	}
	return page_size;
#else
	return getpagesize();
#endif
}

#ifdef CONFIGURE_TEST_VM_WRITE_WATCH
int main(void)
{
	int i, j;

	vm_init();

	vm_uintptr_t page_size = vm_get_page_size();
	
	char *area;
	const int n_pages = 7;
	const int area_size = n_pages * page_size;
	const int map_options = VM_MAP_DEFAULT | VM_MAP_WRITE_WATCH;
	if ((area = (char *)vm_acquire(area_size, map_options)) == VM_MAP_FAILED)
		return 1;

	unsigned int n_modified_pages_expected = 0;
	static const int touch_page[n_pages] = { 0, 1, 1, 0, 1, 0, 1 };
	for (i = 0; i < n_pages; i++) {
		if (touch_page[i]) {
			area[i * page_size] = 1;
			++n_modified_pages_expected;
		}
	}

	char *modified_pages[n_pages];
	unsigned int n_modified_pages = n_pages;
	if (vm_get_write_watch(area, area_size, (void **)modified_pages, &n_modified_pages) < 0)
		return 2;
	if (n_modified_pages != n_modified_pages_expected)
		return 3;
	for (i = 0, j = 0; i < n_pages; i++) {
		char v = area[i * page_size];
		if ((touch_page[i] && !v) || (!touch_page[i] && v))
			return 4;
		if (!touch_page[i])
			continue;
		if (modified_pages[j] != (area + i * page_size))
			return 5;
		++j;
	}

	vm_release(area, area_size);
	return 0;
}
#endif

#ifdef CONFIGURE_TEST_VM_MAP
#include <stdlib.h>
#include <signal.h>

static void fault_handler(int sig)
{
	exit(1);
}

/* Tests covered here:
   - TEST_VM_PROT_* program slices actually succeeds when a crash occurs
   - TEST_VM_MAP_ANON* program slices succeeds when it could be compiled
*/
int main(void)
{
	vm_init();

	signal(SIGSEGV, fault_handler);
#ifdef SIGBUS
	signal(SIGBUS,  fault_handler);
#endif
	
#define page_align(address) ((char *)((vm_uintptr_t)(address) & -page_size))
	vm_uintptr_t page_size = vm_get_page_size();
	
	const int area_size = 6 * page_size;
	volatile char * area = (volatile char *) vm_acquire(area_size);
	volatile char * fault_address = area + (page_size * 7) / 2;

#if defined(TEST_VM_MMAP_ANON) || defined(TEST_VM_MMAP_ANONYMOUS)
	if (area == VM_MAP_FAILED)
		return 1;

	if (vm_release((char *)area, area_size) < 0)
		return 1;
	
	return 0;
#endif

#if defined(TEST_VM_PROT_NONE_READ) || defined(TEST_VM_PROT_NONE_WRITE)
	if (area == VM_MAP_FAILED)
		return 0;
	
	if (vm_protect(page_align(fault_address), page_size, VM_PAGE_NOACCESS) < 0)
		return 0;
#endif

#if defined(TEST_VM_PROT_RDWR_WRITE)
	if (area == VM_MAP_FAILED)
		return 1;
	
	if (vm_protect(page_align(fault_address), page_size, VM_PAGE_READ) < 0)
		return 1;
	
	if (vm_protect(page_align(fault_address), page_size, VM_PAGE_READ | VM_PAGE_WRITE) < 0)
		return 1;
#endif

#if defined(TEST_VM_PROT_READ_WRITE)
	if (vm_protect(page_align(fault_address), page_size, VM_PAGE_READ) < 0)
		return 0;
#endif

#if defined(TEST_VM_PROT_NONE_READ)
	// this should cause a core dump
	char foo = *fault_address;
	return 0;
#endif

#if defined(TEST_VM_PROT_NONE_WRITE) || defined(TEST_VM_PROT_READ_WRITE)
	// this should cause a core dump
	*fault_address = 'z';
	return 0;
#endif

#if defined(TEST_VM_PROT_RDWR_WRITE)
	// this should not cause a core dump
	*fault_address = 'z';
	return 0;
#endif
}
#endif
