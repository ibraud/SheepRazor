#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build and run the CPU RAVE picture copy test (rave_pixels.h).
# "run.sh bench" times it on a 640 by 480 picture instead.
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/rave_test_pixels"
c++ -std=c++11 -O2 -Wall -o "$out" test_pixels.cpp
"$out" "$@"
