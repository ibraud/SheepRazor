#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build and run the OpenGL picture copy test (gl_pixels.h).
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/opengl_test_pixels"
c++ -std=c++11 -O2 -Wall -o "$out" test_pixels.cpp
"$out" "$@"
