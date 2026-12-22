#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build and run the Native QuickDraw pixel tests (include/nqd_pixels.h): every
# fill, inversion and copy mode against a pixel-by-pixel reference, on small
# buffers. Twice: as the emulator builds it (UNALIGNED_PROFITABLE), and with
# the row fill's aligning prelude, under AddressSanitizer.
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/gfxaccel_test_pixels"
CXX="${CXX:-c++}"
echo "== as built (UNALIGNED_PROFITABLE)"
$CXX -std=c++11 -O2 -Wall -DUNALIGNED_PROFITABLE=1 -o "$out" test_pixels.cpp
"$out"
echo "== aligning prelude, AddressSanitizer"
$CXX -std=c++11 -g -O1 -Wall -fsanitize=address -fno-omit-frame-pointer -o "$out-asan" test_pixels.cpp
"$out-asan"
