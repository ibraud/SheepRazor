#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build and run the check of the frame conversions (frame_convert.h) against
# SDL_BlitSurface, which they replace on the way to the screen. Needs SDL 3
# (pkg-config sdl3) and no emulator or display. "run.sh time" also prints
# microseconds a frame for both.
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/frame_test_convert"
c++ -std=c++11 -O2 -Wall -I../../SheepRazor/src/include $(pkg-config --cflags sdl3) -o "$out" test_convert.cpp $(pkg-config --libs sdl3)
SDL_VIDEO_DRIVER=dummy "$out" "$@"
