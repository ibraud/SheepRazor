#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build and run the RAVE tests that need no emulator, ROM or GPU:
#   - the copy of a picture into guest pixels (rave_pixels.h, test_pixels.cpp);
#   - the pixel types' row readers and masks (rave_formats.h, test_formats.cpp);
#   - a QuickDraw region as a clip mask (rave_region.h, test_region.cpp);
#   - the rasteriser alone, on pictures small enough to say every pixel of
#     (rave_soft.cpp, test_soft.cpp);
#   - the engine around a pretend guest, drawing with its own rasteriser
#     (test_engine.cpp): the values the guest gets back and a digest of each
#     scene's pixels must match engine_baseline.txt, and the RAVE_LOG lines
#     engine_log_baseline.txt.
# "run.sh bench" times the picture copy and the engine's draw loop instead.
# "run.sh record" rewrites the two baselines from this build. The commit
# that changes them says why each line changed.
# -ffp-contract=off keeps the digests the same on every host with IEEE
# single precision: no multiply and add is fused.
set -e
cd "$(dirname "$0")"
tmp="${TMPDIR:-/tmp}"
src=../../SheepRazor/src
CXX="${CXX:-c++}"
# A 32-bit x86 compiler computes on the x87 unless told otherwise, with more
# digits than a float between operations: 45 of the scenes' digests then
# differ. With SSE they are the baseline's. (The 32-bit emulator itself
# is built for the x87, so its pictures can differ from these in the last
# place.)
case "$($CXX -dumpmachine 2>/dev/null)" in
i?86-*) FP="-msse2 -mfpmath=sse" ;;
*) FP= ;;
esac

out="$tmp/rave_test_pixels"
$CXX -std=c++11 -O2 -Wall -o "$out" test_pixels.cpp
formats="$tmp/rave_test_formats"
$CXX -std=c++11 -O2 -Wall -I$src/rave -o "$formats" test_formats.cpp
region="$tmp/rave_test_region"
$CXX -std=c++11 -O2 -Wall -I$src/rave -o "$region" test_region.cpp
soft="$tmp/rave_test_soft"
$CXX -std=c++11 -O2 -Wall -ffp-contract=off $FP -Istubs -I$src/rave -o "$soft" test_soft.cpp $src/rave/rave_soft.cpp
engine="$tmp/rave_test_engine"
$CXX -std=c++11 -O2 -Wall -ffp-contract=off $FP -Istubs -I$src/include -I$src/rave \
	-o "$engine" test_engine.cpp $src/rave/*.cpp $src/gpu/gpu_sdl.cpp

if [ "$1" = bench ]; then
	"$out" bench
	"$engine" bench
	exit
fi

# On Windows the results come with a carriage return at the end of each
# line, which the comparisons leave out
"$out" "$@"
"$formats"
"$region"
"$soft"
rm -f "$engine.log"
RAVE_LOG="$engine.log" "$engine" > "$engine.txt"
if [ "$1" = record ]; then
	cp "$engine.txt" engine_baseline.txt
	cp "$engine.log" engine_log_baseline.txt
	echo "engine: baselines recorded"
	exit
fi
diff --strip-trailing-cr engine_baseline.txt "$engine.txt" || { echo "engine: results differ from engine_baseline.txt"; exit 1; }
diff --strip-trailing-cr engine_log_baseline.txt "$engine.log" || { echo "engine: RAVE_LOG differs from engine_log_baseline.txt"; exit 1; }
echo "engine: $(wc -l < engine_baseline.txt | tr -d ' ') results and $(wc -l < engine_log_baseline.txt | tr -d ' ') log lines match"
