#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build SheepRazor/src/rom_patches.cpp with the test's stand-ins and run
# PatchROM() on made-up images of every kind of ROM it knows, comparing the
# patched images with digests.txt (see test_patches.cpp). No ROM file needed.
#   run.sh           compare (exit 0: all the same)
#   run.sh asan      the same, then once more under AddressSanitizer and
#                    UndefinedBehaviorSanitizer, which stops at the first
#                    report (minutes)
#   run.sh record    rewrite digests.txt
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/rompatch_test"
CXX="${CXX:-c++}"
build() {	# name, flags
	$CXX -std=c++14 -g $2 -w -Istubs -I../../SheepRazor/src/include -I../../BasiliskII/src/include \
		-include stubs/watch_memcmp.h -c -o "$out-$1-rom_patches.o" ../../SheepRazor/src/rom_patches.cpp
	$CXX -std=c++14 -g $2 -Wall -Istubs -I../../SheepRazor/src/include -I../../BasiliskII/src/include \
		-o "$out-$1" test_patches.cpp ../../SheepRazor/src/core_hooks.cpp "$out-$1-rom_patches.o"
}
if [ "$1" = record ]; then
	build plain -O2
	"$out-plain" record digests.txt
	exit
fi
build plain -O2
"$out-plain" digests.txt
if [ "$1" = asan ]; then
	echo "== AddressSanitizer and UndefinedBehaviorSanitizer"
	build asan "-O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
	"$out-asan" digests.txt
fi
