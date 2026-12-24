#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build SheepRazor/src/core_hooks.cpp with test_core_hooks.cpp and run it:
# the tables through which the core calls the pseudo-kernel and seamless
# mode, idle and registered. No emulator, ROM or guest needed. The stand-in
# sysdeps.h is the ROM patch test's. Under AddressSanitizer and
# UndefinedBehaviorSanitizer, which also catches a call through a pointer
# of the wrong type.
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/core_hooks_test"
CXX="${CXX:-c++}"
$CXX -std=c++11 -g -O1 -Wall -fsanitize=address,undefined -fno-omit-frame-pointer \
	-I../rompatch/stubs -I../../SheepRazor/src/include \
	-o "$out" test_core_hooks.cpp ../../SheepRazor/src/core_hooks.cpp
"$out"
