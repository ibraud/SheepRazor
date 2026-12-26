#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# The processor check of host_cpu_check.h, which the emulator makes
# before anything else: the message for faked CPUID bits (no SSE3, no SSE2, no
# CPUID leaf 1) and the answer on this host. No emulator needed.
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/host_cpu_test"
CXX="${CXX:-c++}"
$CXX -std=c++11 -O1 -Wall -Wextra -I../../SheepRazor/src/include -o "$out" test_host_cpu.cpp
"$out"
