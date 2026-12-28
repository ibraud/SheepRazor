#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build and run the OpenGL tests that need no emulator: the picture copy
# (gl_pixels.h, test_pixels.cpp), the texture coordinate generation
# arithmetic (gl_texgen.h, test_texgen.cpp) and the lighting equation
# (gl_light.h, test_light.cpp), the matrices (gl_math.h,
# test_math.cpp), primitive assembly (gl_primitive.cpp, test_primitive.cpp)
# and the whole state machine with a pretend GPU (gl_*.cpp, test_state.cpp).
# Then the state machine against the OpenGL 1.2.1 specification where Apple's
# did less (test_spec_core.cpp, with the software GPU of soft_gpu.h).
# Then the 1.2-era features, the texture environments, the imaging subset
# and images that the pixel storage puts beyond the guest's memory
# (test_gl12.cpp, test_texenv.cpp, test_imaging.cpp, test_extent.cpp).
# Then the state machine's answers to the calls of tools/gl/oracle_cases.py
# against those of Apple's OpenGL 1.2.4 (test_oracle.cpp, oracle_apple.txt,
# oracle_exceptions.txt; needs Python 3).
# Then the pixel path against Apple's OpenGL 1.2.4 (test_script.cpp): the
# scripts of tools/gl/scripts, which mkglscript.py also makes into a guest
# program, run here on a pretend GPU and are compared with what the same
# calls gave in a Mac OS 9.2.2 guest with Apple's library (NAME.txt, our
# measurements). apple/NAME.known.txt lists the differences that stay,
# each with its reason. It needs Python 3.
# The measured files (NAME.txt and oracle_apple.txt) are not kept in the
# tree (over a megabyte). GL_APPLE_DIR names a folder that holds them;
# without a file its comparison is skipped, and the calls are still made. To measure them again, run each script in a guest that has
# Apple's OpenGLLibrary: "mkglscript.py make NAME", then "mkglscript.py
# read NAME PORT > NAME.txt" (the docstring of tools/gl/mkglscript.py), and
# "mkgloracle.py --read PORT > oracle_apple.txt" for the oracle.
# Last, what the state machine answers of OpenGL 1.0 to 1.2 (test_coverage.cpp)
# against coverage.txt. When a line differs because a feature was added or
# dropped on purpose, write the file again:
#     "${TMPDIR:-/tmp}/opengl_test_coverage" > tests/opengl/coverage.txt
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
out="${TMPDIR:-/tmp}/opengl_test_spec_core"
c++ -std=c++11 -O2 -Wall -Wno-unused-function -I. -I../../tools/gl/gltest -o "$out" test_spec_core.cpp ../../SheepRazor/src/opengl/gl_*.cpp
"$out"
# The 1.2-era features Apple's has only stubs for (3D textures and the
# rest: test_gl12.cpp), on the software GPU of soft_gpu.h
out="${TMPDIR:-/tmp}/opengl_test_gl12"
c++ -std=c++11 -O1 -Wall -I. -I../../tools/gl/gltest -o "$out" test_gl12.cpp ../../SheepRazor/src/opengl/gl_*.cpp
"$out"
# The texture environments, the combiners among them (test_texenv.cpp and
# texenv_cases.inc), on the software GPU of soft_gpu.h
out="${TMPDIR:-/tmp}/opengl_test_texenv"
c++ -std=c++11 -O1 -Wall -I. -I../../tools/gl/gltest -o "$out" test_texenv.cpp ../../SheepRazor/src/opengl/gl_*.cpp
"$out"
# The imaging subset (colour tables, convolution, the colour matrix, the
# histogram, the minimum and maximum: test_imaging.cpp), the same way
out="${TMPDIR:-/tmp}/opengl_test_imaging"
c++ -std=c++11 -O1 -Wall -I. -I../../tools/gl/gltest -o "$out" test_imaging.cpp ../../SheepRazor/src/opengl/gl_*.cpp
"$out"
# Images the pixel storage puts beyond the guest's memory, which every call
# must leave alone (test_extent.cpp), the same way
out="${TMPDIR:-/tmp}/opengl_test_extent"
c++ -std=c++11 -O1 -Wall -I. -I../../tools/gl/gltest -o "$out" test_extent.cpp ../../SheepRazor/src/opengl/gl_*.cpp
"$out"
out="${TMPDIR:-/tmp}/opengl_test_oracle"
mkdir -p "$out.d"
python3 -I ../../tools/gl/mkgloracle.py --inc "$out.d/oracle_steps.inc" > /dev/null
c++ -std=c++11 -O1 -Wall -I. -I"$out.d" -I../../tools/gl/gltest -o "$out" test_oracle.cpp ../../SheepRazor/src/opengl/gl_*.cpp
apple="${GL_APPLE_DIR:-apple}"
oracle=oracle_apple.txt
[ -f "$oracle" ] || oracle="$apple/oracle_apple.txt"
if [ -f "$oracle" ]; then
	"$out" "$oracle" oracle_exceptions.txt
else
	"$out" > /dev/null
	echo "oracle: the calls were made; not compared, as oracle_apple.txt is not here (see the top of run.sh)"
fi
out="${TMPDIR:-/tmp}/opengl_test_script"
c++ -std=c++11 -O2 -Wall -I. -I../../tools/gl/gltest -o "$out" test_script.cpp ../../SheepRazor/src/opengl/gl_*.cpp
for s in formats store tex buf plain aux; do
	python3 -I ../../tools/gl/mkglscript.py text "$s" > "$out.$s.txt"
	if [ ! -f "$apple/$s.txt" ]; then
		"$out" "$out.$s.txt" > /dev/null
		echo "script $s: the calls were made; not compared, as $apple/$s.txt is not here (see the top of run.sh)"
		continue
	fi
	"$out" "$out.$s.txt" "$apple/$s.txt" "apple/$s.known.txt" > "$out.$s.log" || { grep -A3 '^FAIL' "$out.$s.log" | head -40; tail -1 "$out.$s.log"; exit 1; }
	tail -1 "$out.$s.log"
done
out="${TMPDIR:-/tmp}/opengl_test_coverage"
c++ -std=c++11 -O2 -Wall -I. -I../../tools/gl/gltest -o "$out" test_coverage.cpp ../../SheepRazor/src/opengl/gl_*.cpp
# On Windows the program writes its lines with a carriage return
"$out" | tr -d '\r' > "$out.txt"
if diff coverage.txt "$out.txt" > "$out.diff"; then
	echo "coverage: $(wc -l < coverage.txt | tr -d ' ') lines, as in coverage.txt"
else
	cat "$out.diff"
	echo "FAIL  coverage: what OpenGL answers differs from coverage.txt (see the top of run.sh)"
	exit 1
fi
