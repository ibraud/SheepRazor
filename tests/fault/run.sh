#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#
# What the emulator does at a guest fault, with no ROM, disk or guest:
# an illegal instruction, a trap that is taken, a load and a store where
# the guest has no memory (SS_ISA_TEST=illegal, trap, load, store), a
# fault the emulator recovers from by itself (recovered) and a
# pseudo-kernel halt (SS_PK_TEST=halt). The load and the store are also
# made with each other kind of instruction (SS_FAULT_OP=lfd and so on:
# bytes, halves, byte-reversed, indexed, update, multiple, string, FP,
# AltiVec and its elements, dcbz), since the JIT makes each its own way.
# A load that is stepped over must leave 0 in its register (in an
# AltiVec element load, in that element alone), an update form the
# address it used in its base register, and nothing else may change,
# with the JIT on and off: the emulator says so, and exits with status 1
# if not.
#
# - Release mode (the default build's default): a line for the first
#   fault at a place, then on; a thousand faults at one place, one line.
# - Strict mode (prefs item strict true, SS_STRICT=1, or a build made
#   with it): the report, then the process ends abnormally where the
#   fault is, with nothing stepped over. SS_STRICT=0 and strict false
#   turn it off again, whatever the build.
# - ignoreillegal false and ignoresegv false, outside strict mode: the
#   report, then the emulator stops.
#
# First fault_sites.h alone (which faults get a line) and heap_call.h
# alone (which of the emulator's calls into the guest's Memory Manager
# are reported), under AddressSanitizer where the compiler has it.
#
# Then loads and stores where the guest has memory but some hosts move
# it, which compiled code makes in ways of its own (SS_ISA_TEST=lowmem:
# lmw, stmw, lwarx, stwcx., dcbz, lvx, lvxl, stvx, stvxl, stfsx and
# stfsux in the guest's low memory, which on macOS on x86-64 is an array
# of the emulator's): each must load and store what it should, with no
# fault, with the JIT on and off.
#
# A build that is strict by default is recognised, and gets the cases
# the other way round: its defaults stop, "strict false" and SS_STRICT=0
# go on.
#
#   run.sh [--bin PATH]
#
# Exit 0 when all cases pass. It runs on macOS, Linux, and Windows under
# an MSYS2 or Git shell. On macOS each strict case may leave a crash
# report in ~/Library/Logs/DiagnosticReports.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
src="$here/../../SheepRazor/src"
case "$(uname -s)" in
Darwin) host=macos; bin="$src/MacOSX/build/Build/Products/Release/SheepRazor.app/Contents/MacOS/SheepRazor" ;;
MINGW*|MSYS*|CYGWIN*) host=windows; bin="$src/Windows/SheepRazor.exe" ;;
*) host=unix; bin="$src/Unix/SheepRazor" ;;
esac
[ "${1:-}" = --bin ] && { bin="$2"; shift 2; }
[ -x "$bin" ] || { echo "run.sh: no emulator at $bin (--bin)" >&2; exit 2; }

work="$(mktemp -d "${TMPDIR:-/tmp}/fault.XXXXXX")" || exit 2
trap 'rm -rf "$work"' EXIT
vm="$work/fault.sheepvm"
mkdir "$vm" "$work/share"
share="$work/share"
[ "$host" = windows ] && share="$(cygpath -m "$share")"

fails=0

# fault_sites.h alone
CXX="${CXX:-c++}"
if command -v "$CXX" > /dev/null 2>&1; then
	san="-fsanitize=address,undefined"
	[ "$host" = windows ] && san=""
	[ -n "${NOASAN:-}" ] && san=""
	if "$CXX" -std=c++11 -O1 -g -Wall -pthread $san -I"$src/include" -o "$work/test_sites" "$here/test_sites.cpp" 2> "$work/cc.txt" \
		|| "$CXX" -std=c++11 -O1 -g -Wall -pthread -I"$src/include" -o "$work/test_sites" "$here/test_sites.cpp" 2>> "$work/cc.txt"; then
		"$work/test_sites" || fails=$((fails + 1))
	else
		cat "$work/cc.txt"; echo "FAIL test_sites.cpp does not compile"; fails=$((fails + 1))
	fi
	# heap_call.h alone: which heap calls are reported, and their lines
	if "$CXX" -std=c++11 -O1 -g -Wall $san -I"$src/include" -o "$work/test_heap_call" "$here/test_heap_call.cpp" 2> "$work/cc.txt" \
		|| "$CXX" -std=c++11 -O1 -g -Wall -I"$src/include" -o "$work/test_heap_call" "$here/test_heap_call.cpp" 2>> "$work/cc.txt"; then
		"$work/test_heap_call" || fails=$((fails + 1))
	else
		cat "$work/cc.txt"; echo "FAIL test_heap_call.cpp does not compile"; fails=$((fails + 1))
	fi
else
	echo "skipped: fault_sites.h and heap_call.h alone (no C++ compiler)"
fi

# run_case WHAT JIT WANT PREFS [NAME=VALUE...]
#   WHAT   illegal, trap, load, store, recovered, or halt (the pseudo-kernel's)
#   WANT   on: a line, then on, status 0
#          quit: the report, then the emulator stops by itself
#          strict: the report, then the process ends abnormally
#   PREFS  prefs lines, separated by ";" ("" for the defaults)
run_case() {
	what="$1"; jit="$2"; want="$3"; lines="$4"; shift 4
	{
		echo "ramsize 268435456"
		echo "jit $jit"
		echo "nogui true"
		echo "nosound true"
		echo "extfs $share"
		echo "$lines" | tr ';' '\n'
	} > "$vm/prefs"
	out="$work/out.txt"
	# Not exec'd: the shell that waits for a process a signal ends says so,
	# and here that goes into the output file
	(
		if [ "$what" = halt ]; then
			SS_PK_TEST=halt; export SS_PK_TEST
		else
			SS_ISA_TEST="$what"; export SS_ISA_TEST
		fi
		for e in "$@"; do export "$e"; done
		if [ "$host" != macos ]; then
			SDL_VIDEO_DRIVER=dummy; SDL_AUDIO_DRIVER=dummy; export SDL_VIDEO_DRIVER SDL_AUDIO_DRIVER
		else
			SDL_MAC_BACKGROUND_APP=1; export SDL_MAC_BACKGROUND_APP
		fi
		if [ "$host" = windows ]; then
			"$bin" --config "$(cygpath -w "$vm/prefs")"
		else
			"$bin" "$vm"
		fi
		echo $? > "$work/status.txt"
	) > "$out" 2>&1 < /dev/null
	status=$(cat "$work/status.txt")
	label="$what, jit $jit, ${lines:-defaults}${*:+, $*}: $want"
	# A case this host cannot run, which the emulator says
	if grep -q '^FAULT-TEST: not run: ' "$out"; then
		echo "skip $label ($(sed -n 's/^FAULT-TEST: not run: //p' "$out"))"
		return
	fi
	case "$what" in
	illegal|trap) said=$(grep -c '^Illegal instruction at ' "$out") ;;
	load|store) said=$(grep -c -E '^(Bad access skipped at |SIGSEGV$)' "$out") ;;
	recovered) said=$(grep -c '^Fault recovered from: ' "$out") ;;
	halt) said=$(grep -c '^NewWorld: pseudo-kernel halt: ' "$out") ;;
	esac
	went=$(grep -c -E '^(FAULT-TEST: .* stepped over, r3 = 55|FAULT-TEST: recovered, and on)$' "$out")
	strict=$(grep -c '^Strict mode: stopped at ' "$out")
	regs=$(grep -c -E '^ *(r0 |pc )[0-9a-f]{8}' "$out")
	summary=$(grep -c '^Guest faults stepped over: ' "$out")
	ok=""
	case "$want" in
	on)
		[ "$said" = 1 ] && [ "$went" = 1 ] && [ "$strict" = 0 ] && [ "$status" = 0 ] && ok=1
		# every kind but "recovered" is counted for the line at the end
		[ "$what" != recovered ] && [ "$summary" != 1 ] && ok=""
		;;
	quit)
		# The emulator leaves by itself: by its own exit for an illegal
		# instruction and a halt; a memory fault goes back to the system
		[ "$said" = 1 ] && [ "$went" = 0 ] && [ "$strict" = 0 ] && ok=1
		;;
	strict)
		# Ended abnormally (a signal, or on Windows an exception's status), with the registers said
		[ "$said" = 1 ] && [ "$went" = 0 ] && [ "$strict" = 1 ] && [ "$status" -gt 1 ] && ok=1
		case "$what" in illegal|trap|load|store|halt) [ "$regs" -ge 1 ] || ok="" ;; esac
		;;
	esac
	if [ -n "$ok" ]; then
		echo "ok   $label"
	else
		echo "FAIL $label: status $status, message $said, went on $went, strict stop $strict, registers $regs, summary $summary"
		sed 's/^/     | /' "$out" | tail -n 14
		fails=$((fails + 1))
	fi
}

# run_lowmem JIT ADDRESS: SS_ISA_TEST=lowmem at that address (hex)
run_lowmem() {
	{
		echo "ramsize 268435456"
		echo "jit $1"
		echo "nogui true"
		echo "nosound true"
		echo "extfs $share"
	} > "$vm/prefs"
	out="$work/out.txt"
	(
		SS_ISA_TEST=lowmem; SS_FAULT_ADDR="$2"; export SS_ISA_TEST SS_FAULT_ADDR
		if [ "$host" != macos ]; then
			SDL_VIDEO_DRIVER=dummy; SDL_AUDIO_DRIVER=dummy; export SDL_VIDEO_DRIVER SDL_AUDIO_DRIVER
		else
			SDL_MAC_BACKGROUND_APP=1; export SDL_MAC_BACKGROUND_APP
		fi
		if [ "$host" = windows ]; then
			"$bin" --config "$(cygpath -w "$vm/prefs")"
		else
			"$bin" "$vm"
		fi
		echo $? > "$work/status.txt"
	) > "$out" 2>&1 < /dev/null
	status=$(cat "$work/status.txt")
	label="lowmem, jit $1, at $2"
	if [ "$status" = 0 ] && grep -q '^FAULT-TEST: lowmem: 0 of [0-9]* failed$' "$out" \
		&& ! grep -q -E '^(Bad access skipped at |SIGSEGV|Strict mode: stopped at )' "$out"; then
		echo "ok   $label ($(grep -c '^FAULT-TEST: lowmem .*: ok$' "$out") instructions)"
	else
		echo "FAIL $label: status $status"
		grep -E '^(FAULT-TEST|Bad access|SIGSEGV|Strict)' "$out" | sed 's/^/     | /' | tail -n 16
		fails=$((fails + 1))
	fi
}
for jit in false true; do
	for addr in 8f0 2fd0; do
		run_lowmem "$jit" "$addr"
	done
done

# A build that is strict by default (Xcode's Debug configuration,
# configure --enable-strict) says so at its first fault: its defaults
# stop, and the prefs and the environment turn that off
run_case illegal false strict "" > "$work/probe.txt"
if grep -q '^Strict mode (the build)' "$out"; then
	echo "this build is strict by default"
	for what in illegal trap load store halt; do
		run_case "$what" false strict ""
		run_case "$what" false "$([ "$what" = halt ] && echo quit || echo on)" "strict false"
	done
	run_case illegal true strict ""
	run_case store true strict ""
	run_case illegal true on "" SS_STRICT=0
	run_case load true on "" SS_STRICT=0
	run_case load true strict "" SS_FAULT_OP=lvx
	run_case store true on "strict false" SS_FAULT_OP=stfd
	run_case illegal false strict "strict false" SS_STRICT=1
	run_case illegal false on "strict true" SS_STRICT=0
	run_case illegal false quit "strict false;ignoreillegal false"
	[ "$fails" = 0 ] && echo "fault: all cases pass"
	[ "$fails" = 0 ]
	exit
fi
fails=$((fails - $(grep -c '^FAIL' "$work/probe.txt")))

for jit in false true; do
	for what in illegal trap load store; do
		run_case "$what" "$jit" on ""
		run_case "$what" "$jit" on "" SS_FAULT_REPEAT=1000
		run_case "$what" "$jit" strict "strict true"
	done
	# The older items, outside strict mode
	run_case illegal "$jit" on "ignoreillegal true"
	run_case illegal "$jit" quit "ignoreillegal false"
	run_case load "$jit" quit "ignoresegv false"
	# The other loads and stores
	for op in lbz lhz lha lwzu lbzu lhzu lhau lwzx lwzux lmw lwbrx lhbrx lswi lwarx \
		lfs lfd lfsu lfdu lfsx lfdux lvx lvxl lvebx lvehx lvewx; do
		run_case load "$jit" on "" SS_FAULT_OP=$op
	done
	# An element load at an address that picks another element
	for op in lvebx lvehx lvewx; do
		run_case load "$jit" on "" SS_FAULT_OP=$op SS_FAULT_ADDR=e0000007
	done
	for op in stb sth stwu stbu sthu stwx stwux stmw stwbrx sthbrx stswi \
		stfs stfd stfsu stfdu stfdx stfiwx stvx stvxl stvebx stvehx stvewx dcbz; do
		run_case store "$jit" on "" SS_FAULT_OP=$op
	done
	run_case load "$jit" strict "strict true" SS_FAULT_OP=lfd
	run_case store "$jit" strict "strict true" SS_FAULT_OP=stvx
done
# Each override, last one wins: the build, the prefs, the environment;
# and strict mode over the older items
run_case illegal false strict "" SS_STRICT=1
run_case store false strict "ignoresegv true" SS_STRICT=1
run_case illegal false strict "ignoreillegal true;strict true"
run_case illegal false strict "strict false" SS_STRICT=1
run_case illegal false on "strict true" SS_STRICT=0
run_case load false on "strict true" SS_STRICT=0
run_case illegal false on "strict false"
# Faults the emulator recovers from by itself, and the pseudo-kernel's halt
run_case recovered false on ""
run_case recovered false strict "strict true"
run_case halt false quit ""
run_case halt false strict "strict true"
[ "$fails" = 0 ] && echo "fault: all cases pass"
[ "$fails" = 0 ]
