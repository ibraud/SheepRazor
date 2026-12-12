/*
 *  jit-cache.cpp - Translation cache management
 *
 *  Kheperix (C) 2003-2005 Gwenole Beauchesne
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

#include "sysdeps.h"

#if ENABLE_DYNGEN

#include "vm_alloc.h"
#include "cpu/jit/jit-cache.hpp"

#define DEBUG 0
#include "debug.h"

// Default cache size in KB
#if defined(__alpha__)
const int JIT_CACHE_SIZE = 2 * 1024;
#elif defined(__powerpc__) || defined(__ppc__)
const int JIT_CACHE_SIZE = 4 * 1024;
#else
const int JIT_CACHE_SIZE = 8 * 1024;
#endif
const int JIT_CACHE_SIZE_GUARD = 4096;

#ifdef _WIN64
#include <windows.h>

// dyngen's templates reach the emulator's functions and globals relative
// to rip, and the x86-64 code generator reaches its data pool relative to
// rip or, failing that, at an absolute 32-bit address. On x86-64 Linux the
// executable and MAP_32BIT memory lie in the low 2 GB. On 64-bit Windows,
// where ASLR places the executable anywhere, the cache and the data pool
// are placed within 1 GB of it, so that any two of the three are within
// 2 GB of each other.
// The cache is W^X: executable, and only the pages named between
// begin_write() and end_write() are writable, as a single range. Changing
// the protection of the whole cache at each compile took longer than the
// compile. SS_JIT_WX=0 leaves the cache writable and executable.
static const uintptr WIN64_JIT_SPAN = 0x40000000;
static const uintptr WIN64_PAGE = 4096;
static uint8 *wx_start;
static uint32 wx_size;
static int wx_depth;
static bool wx_on = true;
static uint8 *wx_lo, *wx_hi;	// the writable pages

// Free memory within WIN64_JIT_SPAN of the executable: stepping down from
// it, then up
static void *win64_alloc_near(size_t size, DWORD prot)
{
	SYSTEM_INFO si;
	GetSystemInfo(&si);
	const uintptr gran = si.dwAllocationGranularity;
	const uintptr image = (uintptr)GetModuleHandle(NULL);
	const uintptr min_addr = (uintptr)si.lpMinimumApplicationAddress;
	const uintptr lo = image > min_addr + WIN64_JIT_SPAN ? image - WIN64_JIT_SPAN : min_addr;
	const uintptr hi = image + WIN64_JIT_SPAN;
	MEMORY_BASIC_INFORMATION mbi;
	uintptr p = image - 1;
	while (p >= lo && VirtualQuery((void *)p, &mbi, sizeof(mbi)) == sizeof(mbi)) {
		const uintptr base = (uintptr)mbi.BaseAddress;
		const uintptr end = base + mbi.RegionSize;
		if (mbi.State == MEM_FREE && end - base >= size) {
			const uintptr a = (end - size) & ~(gran - 1);
			if (a >= base && a >= lo) {
				void *r = VirtualAlloc((void *)a, size, MEM_RESERVE | MEM_COMMIT, prot);
				if (r)
					return r;
			}
		}
		if (base <= lo)
			break;
		p = base - 1;
	}
	p = image;
	while (p < hi && VirtualQuery((void *)p, &mbi, sizeof(mbi)) == sizeof(mbi)) {
		const uintptr end = (uintptr)mbi.BaseAddress + mbi.RegionSize;
		const uintptr a = ((uintptr)mbi.BaseAddress + gran - 1) & ~(gran - 1);
		if (mbi.State == MEM_FREE && a + size <= end && a + size <= hi) {
			void *r = VirtualAlloc((void *)a, size, MEM_RESERVE | MEM_COMMIT, prot);
			if (r)
				return r;
		}
		p = end;
	}
	return NULL;
}

static void win64_protect(uint8 *start, uint8 *end, DWORD prot)
{
	DWORD old;
	if (!VirtualProtect(start, end - start, prot, &old)) {
		fprintf(stderr, "FATAL: JIT: cannot change the translation cache's protection (error %lu)\n", GetLastError());
		abort();
	}
}

void
basic_jit_cache::make_writable(uint8 *start, uint32 len)
{
	if (!wx_on || !wx_start || wx_depth == 0)
		return;
	uint8 *end = start + len;
	if (start < wx_start)
		start = wx_start;
	if (end > wx_start + wx_size)
		end = wx_start + wx_size;
	if (start >= end || (start >= wx_lo && end <= wx_hi))
		return;
	start = (uint8 *)((uintptr)start & ~(WIN64_PAGE - 1));
	end = (uint8 *)(((uintptr)end + WIN64_PAGE - 1) & ~(WIN64_PAGE - 1));
	if (wx_lo == NULL) {
		win64_protect(start, end, PAGE_READWRITE);
		wx_lo = start;
		wx_hi = end;
		return;
	}
	if (start < wx_lo) {
		win64_protect(start, wx_lo, PAGE_READWRITE);
		wx_lo = start;
	}
	if (end > wx_hi) {
		win64_protect(wx_hi, end, PAGE_READWRITE);
		wx_hi = end;
	}
}

void
basic_jit_cache::begin_write(uint8 *start, uint32 len)
{
	wx_depth++;
	if (start)
		make_writable(start, len);
	else
		make_writable(wx_start, wx_size);
}

void
basic_jit_cache::end_write()
{
	assert(wx_depth > 0);
	if (--wx_depth == 0 && wx_lo) {
		win64_protect(wx_lo, wx_hi, PAGE_EXECUTE_READ);
		FlushInstructionCache(GetCurrentProcess(), wx_lo, wx_hi - wx_lo);
		wx_lo = wx_hi = NULL;
	}
}
#endif

basic_jit_cache::basic_jit_cache()
	: cache_size(0), tcode_start(NULL), code_start(NULL), code_p(NULL), code_end(NULL), data(NULL)
{
}

basic_jit_cache::~basic_jit_cache()
{
	kill_translation_cache();

	// Release data pool
	data_chunk_t *p = data;
	while (p) {
		data_chunk_t *d = p;
		p = p->next;
		D(bug("basic_jit_cache: Release data pool %p (%d KB)\n", d, d->size / 1024));
#ifdef _WIN64
		VirtualFree(d, 0, MEM_RELEASE);
#else
		vm_release(d, d->size);
#endif
	}
}

bool
basic_jit_cache::init_translation_cache(uint32 size)
{
	size *= 1024;

	// Round up translation cache size to 16 KB boundaries
	const uint32 roundup = 16 * 1024;
	cache_size = (size + JIT_CACHE_SIZE_GUARD + roundup - 1) & -roundup;
	assert(cache_size > 0);

#ifdef _WIN64
	const char *wx = getenv("SS_JIT_WX");
	wx_on = !(wx && wx[0] == '0');
	tcode_start = (uint8 *)win64_alloc_near(cache_size, wx_on ? PAGE_EXECUTE_READ : PAGE_EXECUTE_READWRITE);
	if (tcode_start == NULL) {
		fprintf(stderr, "JIT: no room for a %u KB translation cache within 1 GB of the executable\n", cache_size / 1024);
		return false;
	}
	wx_start = tcode_start;
	wx_size = cache_size;
	wx_depth = 0;
	wx_lo = wx_hi = NULL;
	if (getenv("SS_JIT_STATS"))
		fprintf(stderr, "JIT: translation cache %u KB at %p, executable at %p%s\n",
				cache_size / 1024, tcode_start, (void *)GetModuleHandle(NULL), wx_on ? ", W^X" : ", RWX");
#else
	tcode_start = (uint8 *)vm_acquire(cache_size, VM_MAP_PRIVATE | VM_MAP_32BIT);
	if (tcode_start == VM_MAP_FAILED) {
		tcode_start = NULL;
		return false;
	}

	if (vm_protect(tcode_start, cache_size,
				   VM_PAGE_READ | VM_PAGE_WRITE | VM_PAGE_EXECUTE) < 0) {
		vm_release(tcode_start, cache_size);
		tcode_start = NULL;
		return false;
	}
#endif
	
	D(bug("basic_jit_cache: Translation cache: %d KB at %p\n", cache_size / 1024, tcode_start));
	code_start = tcode_start;
	code_p = code_start;
	code_end = code_p + size;
	return true;
}

void
basic_jit_cache::kill_translation_cache()
{
	if (tcode_start) {
		D(bug("basic_jit_cache: Release translation cache\n"));
#ifdef _WIN64
		VirtualFree(tcode_start, 0, MEM_RELEASE);
		wx_start = NULL;
#else
		vm_release(tcode_start, cache_size);
#endif
		cache_size = 0;
		tcode_start = NULL;
	}
}

bool
basic_jit_cache::initialize(void)
{
	if (cache_size == 0)
		set_cache_size(JIT_CACHE_SIZE);
	return tcode_start && cache_size;
}

void
basic_jit_cache::set_cache_size(uint32 size)
{
	kill_translation_cache();
	if (size)
		init_translation_cache(size);
}

uint8 *
basic_jit_cache::copy_data(const uint8 *block, uint32 size)
{
	const int ALIGN = 16;
	uint8 *ptr;

	if (data && (data->offs + size) < data->size)
		ptr = (uint8 *)data + data->offs;
	else {
		// No free space left, allocate a new chunk
		uint32 to_alloc = sizeof(*data) + size + ALIGN;
#ifdef _WIN64
		uint32 page_size = 64 * 1024;	// the allocation granularity
#else
		uint32 page_size = vm_get_page_size();
#endif
		to_alloc = (to_alloc + page_size - 1) & -page_size;

		D(bug("basic_jit_cache: Allocate data pool (%d KB)\n", to_alloc / 1024));
#ifdef _WIN64
		ptr = (uint8 *)win64_alloc_near(to_alloc, PAGE_READWRITE);
		if (ptr == NULL) {
#else
		ptr = (uint8 *)vm_acquire(to_alloc, VM_MAP_PRIVATE | VM_MAP_32BIT);
		if (ptr == VM_MAP_FAILED) {
#endif
			fprintf(stderr, "FATAL: Could not allocate data pool!\n");
			abort();
		}

		data_chunk_t *dcp = (data_chunk_t *)ptr;
		dcp->size = to_alloc;
		dcp->offs = (sizeof(*data) + ALIGN - 1) & -ALIGN;
		dcp->next = data;
		data = dcp;

		ptr += dcp->offs;
	}

	memcpy(ptr, block, size);
	data->offs += (size + ALIGN - 1) & -ALIGN;
	D(bug("basic_jit_cache: DATA %p, %d bytes [data=%p, offs=%u]\n", ptr, size, data, data->offs));
	return ptr;
}

#endif //ENABLE_DYNGEN
