#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build BasiliskII/src/timer.cpp with the test's stand-ins and run the Time
# Manager tests twice: under AddressSanitizer, which reports any read of a
# freed task descriptor, and with freed memory kept as it was, where such a
# read shows as a wrong task call.
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/timer_test"
src="test_timer.cpp ../../BasiliskII/src/timer.cpp"
inc="-Istubs -I../../BasiliskII/src/include"
CXX="${CXX:-c++}"
echo "== AddressSanitizer"
$CXX -std=c++14 -g -O1 -Wall -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-fno-omit-frame-pointer $inc -o "$out-asan" $src
"$out-asan"
echo "== freed memory kept"
$CXX -std=c++14 -g -O1 -Wall -DKEEP_FREED $inc -o "$out-keep" $src
"$out-keep"
