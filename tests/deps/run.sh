#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Test the include-graph checker (tools/deps), then run it on the tree.
# Needs Python 3 only; the header check at the end also needs the macOS
# build's compiler and SDL 3, and is left out elsewhere.
#
# run.sh record rewrites the expected outputs (fixtures/*.txt) from the
# checker as it is; read the diff before you commit it.
set -e
cd "$(dirname "$0")"
check="python3 -I ../../tools/deps/depcheck.py"
out="${TMPDIR:-/tmp}/deps_test_out.$$"
trap 'rm -f "$out"' EXIT
record=no
[ "$1" = record ] && record=yes

echo "== unit tests"
python3 -I test_deps.py

# run NAME STATUS ARGS...: the checker's output must be fixtures/NAME.txt
# and its exit status STATUS.
run() {
	name=$1 want=$2
	shift 2
	echo "== $name"
	status=0
	$check "$@" > "$out" || status=$?
	if [ $record = yes ]; then
		cp "$out" "fixtures/$name.txt"
	elif ! diff -u "fixtures/$name.txt" "$out"; then
		echo "FAIL: $name: the output differs from fixtures/$name.txt"
		exit 1
	fi
	if [ "$status" != "$want" ]; then
		echo "FAIL: $name: exit status $status, not $want"
		exit 1
	fi
}

run clean 0 --root fixtures/clean
run upward 1 --root fixtures/upward
run upward-unconditional 1 --root fixtures/upward --no-conditional
run upward-known 0 --root fixtures/upward --allow fixtures/upward/known.txt
run upward-stale 0 --root fixtures/upward --allow fixtures/upward/stale.txt
run upward-stale-strict 1 --root fixtures/upward --allow fixtures/upward/stale.txt --strict
run upward-arrows 0 --root fixtures/upward --list arrows
run upward-modules 0 --root fixtures/upward --list modules
run cycle 1 --root fixtures/cycle
run cycle-known 0 --root fixtures/cycle --allow fixtures/cycle/known.txt
run cycle-grown 1 --root fixtures/cycle --allow fixtures/cycle/small.txt

echo "== the tree"
$check
if [ "$(uname)" = Darwin ] && [ -d /opt/homebrew/include/SDL3 ] && command -v c++ > /dev/null; then
	echo "== the tree, with each header compiled alone"
	$check --headers
else
	echo "== headers compiled alone: left out (needs the macOS build's compiler and SDL 3)"
fi
echo "deps tests: ok"
