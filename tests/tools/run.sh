#!/bin/sh
# Tests of the Python tools: the Mac file formats, the generators' output byte
# for byte, and the instruction checkers' verdicts on a saved dump; then the
# guest OpenGL bench's program, its cases against tools/gl/functions.txt, and
# its result files.
# Part of SheepRazor. Needs Python 3 only; takes about two seconds.
here="$(dirname "$0")"
python3 -I "$here/test_tools.py" "$@" || exit 1
exec python3 -I "$here/test_glbench.py" "$@"
