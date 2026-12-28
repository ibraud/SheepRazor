#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build and run the Native QuickDraw pixel tests (include/nqd_pixels.h): every
# fill, inversion and copy mode against a pixel-by-pixel reference, on small
# buffers. Three times: as the emulator builds it (UNALIGNED_PROFITABLE), the
# same under UndefinedBehaviorSanitizer (which stops at a store through a
# pointer that is not aligned for its type, at every alignment the rows
# start at), and with the row fill's aligning prelude, under
# AddressSanitizer and UndefinedBehaviorSanitizer.
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/gfxaccel_test_pixels"
CXX="${CXX:-c++}"
ub="-fsanitize=undefined -fno-sanitize-recover=undefined"
echo "== as built (UNALIGNED_PROFITABLE)"
$CXX -std=c++11 -O2 -Wall -DUNALIGNED_PROFITABLE=1 -o "$out" test_pixels.cpp
"$out"
echo "== as built, UndefinedBehaviorSanitizer"
$CXX -std=c++11 -g -O1 -Wall -DUNALIGNED_PROFITABLE=1 $ub -fno-omit-frame-pointer -o "$out-ubsan" test_pixels.cpp
"$out-ubsan"
echo "== aligning prelude, AddressSanitizer and UndefinedBehaviorSanitizer"
$CXX -std=c++11 -g -O1 -Wall -fsanitize=address $ub -fno-omit-frame-pointer -o "$out-asan" test_pixels.cpp
"$out-asan"
