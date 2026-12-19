#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build and run the OpenGL tests: the picture copy (gl_pixels.h) and the
# texture coordinate generation arithmetic (gl_texgen.h).
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/opengl_test_pixels"
c++ -std=c++11 -O2 -Wall -o "$out" test_pixels.cpp
"$out" "$@"
out="${TMPDIR:-/tmp}/opengl_test_texgen"
c++ -std=c++11 -O2 -Wall -o "$out" test_texgen.cpp -lm
"$out"
