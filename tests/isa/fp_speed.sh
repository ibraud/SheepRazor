#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#
# Scalar floating point must not run slower with the JIT on than with it
# off. When the dyngen JIT left FP arithmetic to the interpreter's handlers
# on 64-bit Windows and each such call also brought the FPSCR up to date,
# the same loop ran 24 times slower with the JIT on, and iTunes's MP3
# decoder never caught up with the song. The JIT now compiles FP arithmetic
# with the FPSCR's record (ppc-jit.cpp, gen_x86_fp_arith); this still tells
# when a change sends it back to the handlers the slow way.
#
#   fp_speed.sh [--bin PATH]
#
# It runs the bench's scalar item (run.sh bench) with the prefs' jit on and
# off, and fails (exit 1) when the rate with it on is under half the rate
# with it off. SS_BENCH_SECS sets how long each runs (default 2).
set -e
here="$(cd "$(dirname "$0")" && pwd)"
rate() {
	SS_BENCH_ONLY=scalar SS_BENCH_NJ=0 SS_BENCH_SECS="${SS_BENCH_SECS:-2}" \
		sh "$here/run.sh" "$@" bench | awk '/^ISA-BENCH: scalar/ { for (i = 1; i < NF; i++) if ($i == "Minsn/s") r = $(i + 1) } END { print r }'
}
on="$(rate "$@" --jit on)"
off="$(rate "$@" --jit off)"
[ -n "$on" ] && [ -n "$off" ] || { echo "fp_speed: the bench gave no rate (jit on: '$on', off: '$off')" >&2; exit 2; }
echo "fp_speed: scalar FP, million guest instructions a second: jit on $on, jit off $off"
if awk "BEGIN { exit !($on < $off / 2) }"; then
	echo "fp_speed: FAILED: with the JIT on it runs at under half the interpreter's rate" >&2
	exit 1
fi
echo "fp_speed: ok"
