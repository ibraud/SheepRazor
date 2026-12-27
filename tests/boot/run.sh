#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#
# The boot check: starts a guest again and again, with the JIT on and
# off, waits each time until the Finder is up, shuts the guest down and
# counts what went wrong. It catches faults that only a guest shows: the
# tests without a guest can all pass while every boot crashes.
#
#   run.sh [options] VM_FOLDER [COUNT]
#   run.sh --self-test   check which output lines fail a boot, on made-up
#                        lines, with no guest or emulator
#
#   VM_FOLDER   a folder with a prefs file that names a ROM ("rom") and
#               one or more disks ("disk") that start Mac OS and reach the
#               Finder on their own. The ROM and the disks are the
#               caller's; nothing of them goes into the tree. They are
#               only read: the check runs on a copy of the ROM and every
#               boot on a fresh copy of the disks, in a temporary folder
#               that is removed at the end.
#   COUNT       boots for each JIT setting (default 1)
#
# Options:
#   --bin PATH      the emulator binary (default: this host's usual build:
#                   the macOS Release app, src/Unix or src/Windows)
#   --jit on|off|both   the JIT settings to run (default both: on, then off)
#   --port N        the test channel's port on 127.0.0.1 (default 9977);
#                   the check stops if something already listens there
#   --screen MODE   the prefs' screen line (default: seamless on macOS,
#                   with every host window held back; win/1024/768 elsewhere)
#   --timeout S     seconds a boot may take to reach the Finder (default 240)
#   --settle S      seconds the guest runs on at the Finder (default 10)
#   --exit-wait S   seconds a shut-down may take (default 90)
#   --pref LINE     one more prefs line (may be repeated)
#   --no-ether      no `ether slirp` line for the guest
#   --ignore-faults keep the VM's own ignoresegv and ignoreillegal lines
#                   (default: both false, so that the emulator stops at a
#                   guest's illegal instruction or bad memory access
#                   instead of stepping over it)
#   --env NAME=VAL  one more environment variable for the emulator (may be
#                   repeated)
#   --show          let the emulator use the display and the sound output
#                   (default: no sound; on Linux no display either, and on
#                   macOS a background application)
#   --logs DIR      keep every boot's output there (default: only failed
#                   boots' output is kept, in a folder the last line names)
#
# The VM's other prefs lines are used as they are, but for screen, jit,
# testctl, nogui, extfs, cdrom, floppy, ether, xpram, ignoresegv and
# ignoreillegal. Its nvram file, if any, is copied for each boot. The
# guest gets `ether slirp` (the emulator's own network, which needs
# nothing of the host): the first packet reaches the guest as the Finder
# starts, and that interrupt is where the system heap was once damaged.
# --no-ether leaves it out.
#
# One line for each boot, then the counts. Exit 0 when every boot reached
# the Finder with the screen lit and the clock running, shut down, and
# left with status 0 and nothing about a fault in its output (an illegal
# instruction, a memory fault, the emulator's report of a Memory Manager
# call of its own at interrupt time or with the 68k's interrupts masked,
# or with --ignore-faults an access that was skipped: SS_FAULT_LOG=1 is
# set for the emulator; fault_lines below); 1
# otherwise;
# 2 when the check could not run.
#
# One known fault has a result of its own and does not fail the check:
# Mac OS 9.2.2's shut-down stall, where the Software Update Engine never
# closes its connection to its server and the shut-down never ends
# (PLAN.md, Open faults). A shut-down that has not ended is counted as
# that stall when, in the last 30 s of the wait, the test channel still
# saw the Engine as the current program and the guest's clock running
# (classify.py, which has a self-test). Its output and its record of the
# shut-down are kept, as a failed boot's output is.
#
# It needs Python 3, and runs on macOS, Linux, and Windows under an
# MSYS2 shell. It stops only the emulator it started itself.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
src="$here/../../SheepRazor/src"
case "$(uname -s)" in
Darwin) host=macos; bin="$src/MacOSX/build/Build/Products/Release/SheepRazor.app/Contents/MacOS/SheepRazor" ;;
MINGW*|MSYS*|CYGWIN*) host=windows; bin="$src/Windows/SheepRazor.exe" ;;
*) host=unix; bin="$src/Unix/SheepRazor" ;;
esac

die() { echo "run.sh: $*" >&2; exit 2; }

# The lines of the emulator's output that fail a boot. "with the 68k at
# level": a Memory Manager call of the emulator's from an EmulOp with the
# 68k's interrupts masked, which no boot of 8.6, 9.0.4 or 9.2.2 gives
# since the ROM start code's Name Registry call is left out (PLAN.md,
# Fix wave, FindLibSymbol at level 7)
fault_lines='SIGSEGV|Segmentation|Assertion|assert|abort|ABORT|Bus error|Bad access skipped|at interrupt time|with the 68k at level'

# --self-test: each line of the first list must count, none of the
# second, and the emulator's source must still write the heap reports'
# words (macos_util.cpp, where the tree is there)
self_test() {
	st_bad=0; st_n=0
	while IFS= read -r l; do
		st_n=$((st_n + 1))
		printf '%s\n' "$l" | grep -q -E "$fault_lines" || { echo "not counted: $l"; st_bad=$((st_bad + 1)); }
	done <<'EOF'
SIGSEGV: the access to 0x7ffe0000 cannot be stepped over
Bad access skipped at 00412a3c, address 7fff0000, opcode = 80630000, lr 00412a10
WARNING: NewPtrSys (00000400) at interrupt time: the guest's Memory Manager may be in the middle of a call: in EMUL_OP_IRQ; 68k level 0, IRQ nest 1, deferred tasks none, guest pc 00000000 lr 00000000 (call 1)
Memory Manager call FindLibSymbol() (00000000) with the 68k at level 7 (an interrupt handler, or code that masks interrupts): IRQ nest 0, deferred tasks none, guest pc 00000000 lr 00000000 (call 1)
Memory Manager call NewHandle (00000020) with the 68k at level 1 (an interrupt handler, or code that masks interrupts): IRQ nest 1, deferred tasks queued, guest pc 00000000 lr 00000000 (call 4)
EOF
	while IFS= read -r l; do
		st_n=$((st_n + 1))
		printf '%s\n' "$l" | grep -q -E "$fault_lines" && { echo "counted: $l"; st_bad=$((st_bad + 1)); }
	done <<'EOF'
Reading ROM file...
WARNING: Unknown DiskStatus(6)
Ethernet: the driver's multicast list is kept in the emulator's memory
NewWorld: NanoKernel v02.28 ROM
Using SDL/dummy audio output
EOF
	if [ -f "$src/macos_util.cpp" ]; then
		for w in 'at interrupt time' 'with the 68k at level'; do
			st_n=$((st_n + 1))
			grep -q "$w" "$src/macos_util.cpp" || { echo "macos_util.cpp no longer writes: $w"; st_bad=$((st_bad + 1)); }
		done
	fi
	echo "run.sh self-test: $((st_n - st_bad)) of $st_n cases right"
	[ "$st_bad" = 0 ]
}

jits="on off"
port=9977
screen=""
timeout=240
settle=10
exit_wait=90
show=""
logs=""
nl='
'
more_prefs=""
more_env=""
own_faults=""
ether=1
while [ $# -gt 0 ]; do
	case "$1" in
	--bin) bin="$2"; shift 2 ;;
	--jit)
		case "$2" in on|off) jits="$2" ;; both) jits="on off" ;; *) die "--jit on, off or both" ;; esac
		shift 2 ;;
	--port) port="$2"; shift 2 ;;
	--screen) screen="$2"; shift 2 ;;
	--timeout) timeout="$2"; shift 2 ;;
	--settle) settle="$2"; shift 2 ;;
	--exit-wait) exit_wait="$2"; shift 2 ;;
	--pref) more_prefs="$more_prefs$2$nl"; shift 2 ;;
	--env) more_env="$more_env$2$nl"; shift 2 ;;
	--show) show=1; shift ;;
	--ignore-faults) own_faults=1; shift ;;
	--no-ether) ether=""; shift ;;
	--logs) logs="$2"; shift 2 ;;
	--self-test) self_test; exit $? ;;
	-*) sed -n '4,75p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2 ;;
	*) break ;;
	esac
done
[ $# -ge 1 ] || { sed -n '4,75p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
vm="$1"
count="${2:-1}"
[ -x "$bin" ] || die "no emulator at $bin (--bin)"
[ -f "$vm/prefs" ] || die "no prefs file in $vm"
bin="$(cd "$(dirname "$bin")" && pwd)/$(basename "$bin")"
vm="$(cd "$vm" && pwd)"
case "$count" in ''|*[!0-9]*) die "COUNT is a number" ;; esac
if command -v python3 >/dev/null 2>&1; then py=python3; else py=python; fi
"$py" -c 'import socket' 2>/dev/null || die "Python 3 is needed"
ctl() { "$py" -I "$here/ctl.py" "$port" "$@"; }
ctl free || die "something listens on 127.0.0.1:$port already (--port)"
[ -n "$screen" ] || { if [ $host = macos ]; then screen=seamless; else screen=win/1024/768; fi; }

# A path as the emulator takes it
native() { if [ $host = windows ]; then cygpath -m "$1"; else echo "$1"; fi; }
# A copy that shares the blocks or keeps the holes where the host can
copy() {
	case $host in
	macos) cp -c "$1" "$2" 2>/dev/null || cp "$1" "$2" ;;
	unix) cp --reflink=auto --sparse=always "$1" "$2" 2>/dev/null || cp "$1" "$2" ;;
	*) cp "$1" "$2" ;;
	esac
}
# A prefs value's path, absolute
abspath() { case "$1" in /*|[A-Za-z]:*|\\*) echo "$1" ;; *) echo "$vm/$1" ;; esac; }

prefs="$(tr -d '\r' < "$vm/prefs")"
rom="$(echo "$prefs" | sed -n 's/^rom  *//p' | sed -n 1p)"
[ -n "$rom" ] || die "$vm/prefs names no rom"
rom="$(abspath "$rom")"
[ -f "$rom" ] || die "no ROM at $rom"
disks="$(echo "$prefs" | sed -n 's/^disk  *//p')"
[ -n "$disks" ] || die "$vm/prefs names no disk"

work="$(mktemp -d "${TMPDIR:-/tmp}/boot.XXXXXX")" || die "no temporary folder"
keep_logs="$logs"
[ -n "$logs" ] || logs="$(mktemp -d "${TMPDIR:-/tmp}/boot-logs.XXXXXX")"
mkdir -p "$logs" || die "cannot make $logs"
logs="$(cd "$logs" && pwd)"
cp "$rom" "$work/ROM" || die "cannot copy the ROM"
rom="$work/ROM"
pid=""
watcher=""
cleanup() {
	[ -z "$watcher" ] || kill "$watcher" 2>/dev/null
	if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
		kill "$pid" 2>/dev/null
		sleep 1
		kill -9 "$pid" 2>/dev/null
	fi
	rm -rf "$work"
}
trap 'cleanup; exit 2' INT TERM HUP
trap cleanup EXIT

now() { date +%s; }

# boot JIT N: one boot. Sets the counters.
boot() {
	jit="$1"; n="$2"
	tag="jit-$jit-$n"
	v="$work/vm.sheepvm"
	rm -rf "$v" "$work/shared"
	mkdir -p "$v" "$work/shared"
	{
		echo "rom $(native "$rom")"
		i=0
		echo "$disks" | while IFS= read -r d; do
			i=$((i + 1))
			copy "$(abspath "$d")" "$v/disk$i.img" || exit 1
			echo "disk $(native "$v/disk$i.img")"
		done
		if [ -n "$own_faults" ]; then
			echo "$prefs" | grep -v -E '^(rom|disk|screen|jit|testctl|nogui|extfs|cdrom|floppy|ether|xpram)( |$)'
		else
			echo "$prefs" | grep -v -E '^(rom|disk|screen|jit|testctl|nogui|extfs|cdrom|floppy|ether|xpram|ignoresegv|ignoreillegal)( |$)'
			echo "ignoresegv false"
			echo "ignoreillegal false"
		fi
		echo "screen $screen"
		[ -z "$ether" ] || echo "ether slirp"
		if [ "$jit" = on ]; then echo "jit true"; else echo "jit false"; fi
		echo "testctl $port"
		echo "nogui true"
		echo "extfs $(native "$work/shared")"
		printf '%s' "$more_prefs"
	} > "$v/prefs"
	for f in nvram SheepShaver_nvram.dat; do
		[ -f "$vm/$f" ] && cp "$vm/$f" "$v/$f"
	done
	if [ "$(grep -c '^disk ' "$v/prefs")" -lt 1 ]; then
		echo "boot $n jit $jit: FAIL, could not copy the disks"
		fails=$((fails + 1))
		return
	fi

	out="$logs/$tag.out"
	(
		cd "$v" || exit 1
		if [ -z "$show" ]; then
			SDL_AUDIO_DRIVER=dummy; export SDL_AUDIO_DRIVER
			case $host in
			macos) SDL_MAC_BACKGROUND_APP=1; export SDL_MAC_BACKGROUND_APP ;;
			unix) SDL_VIDEO_DRIVER=offscreen; export SDL_VIDEO_DRIVER ;;
			esac
		fi
		# Nothing of the guest shows on the host's screen, and no window
		# of it takes the keyboard
		SEAMLESS_DEBUG=space,nooverlay; export SEAMLESS_DEBUG
		SDL_WINDOW_ACTIVATE_WHEN_SHOWN=0; export SDL_WINDOW_ACTIVATE_WHEN_SHOWN
		# A line for each guest access that is skipped (ignoresegv)
		SS_FAULT_LOG=1; export SS_FAULT_LOG
		old_ifs="$IFS"; IFS="$nl"
		for e in $more_env; do export "$e"; done
		IFS="$old_ifs"
		if [ $host = windows ]; then
			exec "$bin" --config "$(cygpath -w "$v/prefs")"
		else
			exec "$bin" "$v"
		fi
	) > "$out" 2>&1 < /dev/null &
	pid=$!
	t0=$(now)

	# To the Finder
	state=timeout
	app=""
	while [ $(($(now) - t0)) -lt "$timeout" ]; do
		if ! kill -0 "$pid" 2>/dev/null; then state=died; break; fi
		app="$(ctl app 2>/dev/null)"
		if [ "$app" = Finder ]; then state=finder; break; fi
		sleep 1
	done
	boot_s=$(($(now) - t0))
	why=""
	if [ $state = finder ]; then
		sleep "$settle"
		if ! kill -0 "$pid" 2>/dev/null; then
			state=died
		else
			k1="$(ctl ticks 2>/dev/null)"
			sleep 2
			k2="$(ctl ticks 2>/dev/null)"
			lit="$(ctl lit "$(native "$work/shot.bmp")" 2>/dev/null)"
			if [ -z "$k1" ] || [ -z "$k2" ] || [ "$k1" = "$k2" ]; then
				state=stall; why="the guest's clock stands still at ${k1:-?}"
			elif [ "${lit:-0}" -lt 1000 ]; then
				state=stall; why="the screen is black"
			fi
		fi
	elif [ $state = timeout ]; then
		state=stall; why="no Finder in $timeout s (program '$app')"
	fi

	status=""
	exit_s=""
	case $state in
	finder)
		reached=$((reached + 1))
		# The power key, then Return. Meanwhile the client asks about
		# the guest without a pause, as a script that watches a shut-down
		# does: the emulator must not fault on a question that comes
		# while it takes itself apart.
		t1=$(now)
		rec="$(native "$work/shutdown.rec")"
		rm -f "$work/shutdown.rec"
		ctl shutdown "$exit_wait" "$rec" >/dev/null 2>&1 &
		watcher=$!
		while kill -0 "$pid" 2>/dev/null && [ $(($(now) - t1)) -lt "$exit_wait" ]; do
			sleep 1
		done
		exit_s=$(($(now) - t1))
		if kill -0 "$pid" 2>/dev/null; then
			# The known stall, or another shut-down that never ends
			kind="$("$py" -I "$here/classify.py" "$rec" 30 2>/dev/null)"
			case "$kind" in
			update\ *) state=updatestall; updatestalls=$((updatestalls + 1)) ;;
			*) state=noexit; noexits=$((noexits + 1)); why="${kind#other }" ;;
			esac
			[ ! -f "$work/shutdown.rec" ] || cp "$work/shutdown.rec" "$logs/$tag.shutdown"
		fi
		;;
	stall) stalls=$((stalls + 1)) ;;
	died) crashes=$((crashes + 1)) ;;
	esac
	[ -z "$watcher" ] || { kill "$watcher"; wait "$watcher"; } 2>/dev/null
	watcher=""
	# The shell's own line about how a job ended is left out
	if kill -0 "$pid" 2>/dev/null; then
		kill "$pid" 2>/dev/null
		sleep 1
		kill -9 "$pid" 2>/dev/null
		{ wait "$pid"; } 2>/dev/null
	else
		{ wait "$pid"; status=$?; } 2>/dev/null
	fi
	pid=""

	segv=$(grep -c -E "$fault_lines" "$out")
	ill=$(grep -c -i 'illegal instruction' "$out")
	illegals=$((illegals + ill))
	bad=""
	case $state in
	finder)
		line="Finder in $boot_s s, shut down in $exit_s s, status $status"
		if [ "$status" != 0 ]; then bad=1; exitfaults=$((exitfaults + 1)); fi
		;;
	noexit) line="Finder in $boot_s s, no exit $exit_wait s after Shut Down${why:+ ($why)}"; bad=1 ;;
	updatestall)
		line="Finder in $boot_s s, KNOWN: stalled at shut-down, the Software Update Engine still ran $exit_wait s after Shut Down"
		;;
	died) line="the emulator left after $boot_s s with status $status, before the Finder was up"; bad=1 ;;
	stall) line="$why"; bad=1 ;;
	esac
	if [ "$segv" != 0 ] || [ "$ill" != 0 ]; then
		line="$line; in its output: $segv fault lines, $ill illegal instructions"
		[ "$segv" = 0 ] || faultlines=$((faultlines + 1))
		bad=1
	fi
	if [ -n "$bad" ]; then
		fails=$((fails + 1))
		# A guest that runs wild can write a line a microsecond
		if [ "$(wc -l < "$out")" -gt 4000 ]; then
			{ sed -n 1,2000p "$out"; echo "[...]"; tail -n 2000 "$out"; } > "$out.cut" && mv "$out.cut" "$out"
		fi
		echo "boot $n jit $jit: FAIL, $line (output: $out)"
	else
		echo "boot $n jit $jit: $line"
		[ -n "$keep_logs" ] || [ $state = updatestall ] || rm -f "$out"
	fi
}

total_fails=0
total_known=0
for j in $jits; do
	reached=0; crashes=0; stalls=0; noexits=0; updatestalls=0; exitfaults=0; faultlines=0; illegals=0; fails=0
	n=1
	while [ "$n" -le "$count" ]; do
		# Without the shell's own lines about how its jobs ended
		boot "$j" "$n" 2>/dev/null
		n=$((n + 1))
	done
	echo "jit $j: $reached of $count reached the Finder; $crashes died before it, $stalls stalled, $noexits did not exit, $updatestalls stalled at shut-down in the Software Update Engine (known, not failed), $exitfaults left with a status other than 0, $faultlines with fault lines, $illegals illegal instructions; $fails failed"
	total_fails=$((total_fails + fails))
	total_known=$((total_known + updatestalls))
done
if [ -z "$keep_logs" ]; then
	if [ "$total_fails" != 0 ]; then echo "failed boots' output: $logs"
	elif [ "$total_known" != 0 ]; then echo "the known stalls' output: $logs"
	else rm -rf "$logs"; fi
fi
[ "$total_fails" = 0 ]
