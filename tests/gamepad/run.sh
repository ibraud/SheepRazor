#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build and run the gamepad unit tests.
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/gamepad_test_twin"
c++ -std=c++11 -O1 -Wall -I../../SheepRazor/src/include -o "$out" test_twin.cpp
echo "== the rule for a controller SDL lists twice"
"$out"
echo "== the driver's rules: controls, values, needs, slots, stub layout"
c++ -std=c++11 -O1 -Wall -I../../SheepRazor/src/include -I../../SheepRazor/src/gamepad -o "$out-model" \
	test_model.cpp ../../SheepRazor/src/gamepad/gamepad_model.cpp
"$out-model"
echo "== the guest stubs against this build's layout"
python3 test_stubs.py
