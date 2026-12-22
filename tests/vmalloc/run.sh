#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build and run the checks of guest memory's two special layouts:
#   vm_bulk.h  the record of which parts of the one block of guest memory
#              are given out (MEM_BULK: 64-bit Windows). It makes no host
#              calls, so the check needs no Windows.
#   vm_low.h   guest memory below 2 GB (Linux on x86-64): the layout on any
#              host, and the reservation itself on Linux on x86-64.
# Neither needs an emulator or a guest.
set -e
cd "$(dirname "$0")"
src=../../SheepRazor/src
out="${TMPDIR:-/tmp}/vmalloc_test_bulk"
c++ -std=c++11 -O2 -Wall -I$src/include -o "$out" test_bulk.cpp
"$out" "$@"

# vm_low.h repeats these addresses: they must be the ones the emulator uses
same() {
	grep -Eq "$2" "$src/$1" || { echo "vm_low: $1 no longer has: $2" >&2; exit 1; }
}
same newworld/pk_internal.h 'PK_MACIO_BASE = 0xf3000000;'
same newworld/pk_internal.h 'PK_MACIO_SIZE = 0x80000;'
same newworld/pk_internal.h 'PK_ROM_SHADOW = 0xffc00000;'
same include/cpu_emulation.h 'ROM_SIZE = 0x400000;'
same include/cpu_emulation.h 'ROM_AREA_SIZE = 0x500000;'
same include/cpu_emulation.h 'DR_CACHE_BASE = 0x69000000;'
same include/cpu_emulation.h 'KERNEL_DATA_BASE = 0x68ffe000;'
same include/cpu_emulation.h 'KERNEL_DATA2_BASE = 0x5fffe000;'
same Unix/main_unix.cpp 'RAM_BASE = 0x10000000;'
same Unix/main_unix.cpp 'ROM_BASE = 0x50000000;'
same Unix/ldscripts/linux-x86_64.ld '\. = 0x78048000 \+ SIZEOF_HEADERS;'
same CrossPlatform/vm_alloc.cpp 'RESERVED_SIZE = \(80 \+ 3 \* 48\) \* 1024 \* 1024;'
out="${TMPDIR:-/tmp}/vmalloc_test_low"
c++ -std=c++11 -O2 -Wall -I$src/include -o "$out" test_low.cpp
"$out"
