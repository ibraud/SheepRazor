#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build BasiliskII/src/timer.cpp with the test's stand-ins and run the Time
# Manager tests twice: under AddressSanitizer, which reports any read of a
# freed task descriptor, and with freed memory kept as it was, where such a
# read shows as a wrong task call. Then build it with the host's own time
# functions and timer thread (test_host.cpp) and run tasks on the real
# clock, about 10 s; "run.sh quick" makes that 2 s. On Windows, run it in an
# MSYS2 MinGW shell; NOASAN=1 leaves out the AddressSanitizer build there.
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/timer_test"
src="test_timer.cpp ../../BasiliskII/src/timer.cpp"
inc="-Istubs -I../../BasiliskII/src/include"
CXX="${CXX:-c++}"
if [ -z "$NOASAN" ]; then
	echo "== AddressSanitizer"
	$CXX -std=c++14 -g -O1 -Wall -fsanitize=address,undefined -fno-sanitize-recover=undefined \
		-fno-omit-frame-pointer $inc -o "$out-asan" $src
	"$out-asan"
fi
echo "== freed memory kept"
$CXX -std=c++14 -g -O1 -Wall -DKEEP_FREED $inc -o "$out-keep" $src
"$out-keep"
echo "== warnings kept when the process dies"
"$out-keep" warn > "$out-warn.txt" 2>&1
for w in "WARNING: InsTime(00001000): Task re-inserted" \
	"WARNING: RmvTime(00001040): Descriptor not found" \
	"FATAL: PrimeTime(00001040): Descriptor not found"; do
	if ! grep -qxF "$w" "$out-warn.txt"; then
		echo "FAIL: lost \"$w\""
		exit 1
	fi
done
echo "== a task that has run, then RmvTime: no warning"
"$out-keep" fired > "$out-fired.txt" 2>&1
if [ -s "$out-fired.txt" ]; then
	cat "$out-fired.txt"
	echo "FAIL: \"fired\" printed the lines above"
	exit 1
fi
echo "all passed"
echo "== the host's clock and timer thread"
case "$(uname -s)" in
	MINGW*|MSYS*|CYGWIN*) host=../../BasiliskII/src/Windows/timer_windows.cpp; libs=-static ;;
	*) host=../../BasiliskII/src/Unix/timer_unix.cpp; libs=-pthread ;;
esac
# The host file's own sysdeps.h is beside it: the stand-in goes in first
$CXX -std=c++14 -g -O1 -Wall -DTIMER_HOST -include stubs/sysdeps.h $inc -o "$out-host" \
	test_host.cpp ../../BasiliskII/src/timer.cpp $host $libs
"$out-host" "$@"
