#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build and run the checks of what puts the guest's frame on the host:
#   - the frame conversions (frame_convert.h) against SDL_BlitSurface, which
#     they replace on the way to the screen. Needs SDL 3 (pkg-config sdl3).
#     "run.sh time" also prints microseconds a frame for both;
#   - Thousands from the guest's words through the blitter the display picks
#     (video_blit.cpp) and the row conversion, against the colours the guest
#     means;
#   - the frame compare (frame_compare.h);
#   - the table made of the guest's gamma ramp (gamma_ramp.h);
#   - the copy of the frame into texture memory, and two buffers written
#     in turn (frame_upload.h).
# No emulator or display is needed.
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/frame_test"
inc=../../SheepRazor/src/include
src=../../SheepRazor/src/video
c++ -std=c++11 -O2 -Wall -I$inc $(pkg-config --cflags sdl3) -o "${out}_convert" test_convert.cpp $(pkg-config --libs sdl3)
SDL_VIDEO_DRIVER=dummy "${out}_convert" "$@"
b2=../../BasiliskII/src
c++ -std=c++11 -O2 -Wall -Iblit -I$b2/include -I$b2/CrossPlatform -I$inc -o "${out}_thousands" test_thousands.cpp $b2/CrossPlatform/video_blit.cpp
"${out}_thousands"
c++ -std=c++11 -O2 -Wall -I$inc -o "${out}_compare" test_compare.cpp $src/frame_compare.cpp
"${out}_compare"
c++ -std=c++11 -O2 -Wall -I$inc -o "${out}_gamma" test_gamma.cpp $src/gamma_ramp.cpp
"${out}_gamma"
c++ -std=c++11 -O2 -Wall -I$inc -o "${out}_upload" test_upload.cpp $src/frame_upload.cpp $src/gamma_ramp.cpp
"${out}_upload"
c++ -std=c++11 -O2 -Wall -pthread -I$inc -o "${out}_bands" test_bands.cpp $src/frame_upload.cpp $src/gamma_ramp.cpp
"${out}_bands"
