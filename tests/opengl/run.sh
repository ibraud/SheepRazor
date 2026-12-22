#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build and run the OpenGL tests that need no emulator: the picture copy
# (gl_pixels.h, test_pixels.cpp), the texture coordinate generation
# arithmetic (gl_texgen.h, test_texgen.cpp) and the lighting equation
# (gl_light.h, test_light.cpp), the matrices (gl_math.h,
# test_math.cpp), primitive assembly (gl_primitive.cpp, test_primitive.cpp)
# and the whole state machine with a pretend GPU (gl_*.cpp, test_state.cpp).
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/opengl_test_pixels"
c++ -std=c++11 -O2 -Wall -o "$out" test_pixels.cpp
"$out" "$@"
out="${TMPDIR:-/tmp}/opengl_test_texgen"
c++ -std=c++11 -O2 -Wall -o "$out" test_texgen.cpp -lm
"$out"
out="${TMPDIR:-/tmp}/opengl_test_light"
c++ -std=c++11 -O2 -Wall -Wextra -o "$out" test_light.cpp
"$out"
out="${TMPDIR:-/tmp}/opengl_test_math"
c++ -std=c++11 -O2 -Wall -Wextra -o "$out" test_math.cpp
"$out"
out="${TMPDIR:-/tmp}/opengl_test_primitive"
c++ -std=c++11 -O2 -Wall -I. -o "$out" test_primitive.cpp ../../SheepRazor/src/opengl/gl_primitive.cpp
"$out"
out="${TMPDIR:-/tmp}/opengl_test_state"
c++ -std=c++11 -O2 -Wall -I. -I../../tools/gl/gltest -o "$out" test_state.cpp ../../SheepRazor/src/opengl/gl_*.cpp
"$out"
