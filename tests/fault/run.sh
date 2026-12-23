#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#
# What the emulator does at an instruction no program interrupt can be
# delivered for: an illegal instruction, and a trap that is taken. With
# the prefs item ignoreillegal false it says where the instruction is and
# stops; with ignoreillegal true it says so and steps over it, with the
# JIT on and off. No ROM or disk is needed.
#
#   run.sh [--bin PATH]
#
# Exit 0 when all cases pass. It runs on macOS, Linux, and Windows under
# an MSYS2 or Git shell.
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
# case WHAT IGNORE JIT
run_case() {
	what="$1"; ignore="$2"; jit="$3"
	cat > "$vm/prefs" <<EOF
ramsize 268435456
jit $jit
nogui true
nosound true
extfs $share
ignoreillegal $ignore
EOF
	out="$work/out.txt"
	(
		SS_ISA_TEST="$what"; export SS_ISA_TEST
		if [ "$host" != macos ]; then
			SDL_VIDEO_DRIVER=dummy; SDL_AUDIO_DRIVER=dummy; export SDL_VIDEO_DRIVER SDL_AUDIO_DRIVER
		else
			SDL_MAC_BACKGROUND_APP=1; export SDL_MAC_BACKGROUND_APP
		fi
		if [ "$host" = windows ]; then
			exec "$bin" --config "$(cygpath -w "$vm/prefs")"
		else
			exec "$bin" "$vm"
		fi
	) > "$out" 2>&1 < /dev/null
	status=$?
	said=$(grep -c '^Illegal instruction at ' "$out")
	went=$(grep -c '^FAULT-TEST: .* stepped over, r3 = 55' "$out")
	stopped=$(grep -c '^The emulator stops here' "$out")
	ok=""
	if [ "$ignore" = true ]; then
		[ "$said" = 1 ] && [ "$went" = 1 ] && [ "$stopped" = 0 ] && [ "$status" = 0 ] && ok=1
	else
		[ "$said" = 1 ] && [ "$went" = 0 ] && [ "$stopped" = 1 ] && ok=1
	fi
	if [ -n "$ok" ]; then
		echo "ok   $what, ignoreillegal $ignore, jit $jit"
	else
		echo "FAIL $what, ignoreillegal $ignore, jit $jit: status $status, message $said, stepped over $went, stopped $stopped"
		sed 's/^/     | /' "$out" | tail -n 12
		fails=$((fails + 1))
	fi
}

for what in illegal trap; do
	for jit in false true; do
		run_case "$what" true "$jit"
		run_case "$what" false "$jit"
	done
done
[ "$fails" = 0 ] && echo "fault: all cases pass"
[ "$fails" = 0 ]
