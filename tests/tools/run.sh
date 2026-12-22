#!/bin/sh
# Tests of the Python tools: the Mac file formats, the generators' output byte
# for byte, and the instruction checkers' verdicts on a saved dump.
# Part of SheepRazor. Needs Python 3 only; takes about a second.
exec python3 -I "$(dirname "$0")/test_tools.py" "$@"
