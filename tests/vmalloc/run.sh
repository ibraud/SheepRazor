#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build and run the check of vm_bulk.h, the record of which parts of the one
# block of guest memory are given out (MEM_BULK: 64-bit Windows). It needs
# no emulator, no guest and no Windows: the record makes no host calls.
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/vmalloc_test_bulk"
c++ -std=c++11 -O2 -Wall -I../../SheepRazor/src/include -o "$out" test_bulk.cpp
"$out" "$@"
