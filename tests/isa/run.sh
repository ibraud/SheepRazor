#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#
# Recorded results for every instruction: runs each instruction of the
# decode table on chosen inputs and compares the state it leaves with
# baseline.txt. No ROM or disk is needed.
#
#   run.sh check            every leg against the baseline (exit 0: all match),
#                           then fp-chains again under two SS_JIT_DENY lists
#   run.sh record           record the baseline from the interpreter
#   run.sh dump INSN...     print each case's inputs and results (globs)
#   run.sh bench            AltiVec and scalar floating-point speed (see
#                           SheepRazor/src/kpx_cpu/isa_bench.inc; SS_BENCH_SECS
#                           and the other SS_BENCH_ settings pass through)
#
# Options, before the command:
#   --bin PATH      the emulator binary (default: this host's usual build:
#                   the macOS Release app, src/Unix or src/Windows)
#   --only GLOBS    only these instructions (comma list, e.g. 'vadd*,lvx')
#   --legs LIST     interp-block, jit, jit-block (comma list); interp always runs
#   --jit on|off    the prefs' jit setting (default: on; the JIT legs run
#                   where the build has a JIT)
#
# Environment: SS_ISA_EXCEPTIONS overrides the exceptions file. Runs on
# macOS, Linux, and Windows under an MSYS2 or Git shell.
set -e
here="$(cd "$(dirname "$0")" && pwd)"
src="$here/../../SheepRazor/src"
case "$(uname -s)" in
Darwin) host=macos; bin="$src/MacOSX/build/Build/Products/Release/SheepRazor.app/Contents/MacOS/SheepRazor" ;;
MINGW*|MSYS*|CYGWIN*) host=windows; bin="$src/Windows/SheepRazor.exe" ;;
*) host=unix; bin="$src/Unix/SheepRazor" ;;
esac
only=""
legs=""
jit=""
while [ $# -gt 0 ]; do
	case "$1" in
	--bin) bin="$2"; shift 2 ;;
	--only) only="$2"; shift 2 ;;
	--legs) legs="$2"; shift 2 ;;
	--jit) jit="$2"; shift 2 ;;
	*) break ;;
	esac
done
mode="$1"
case "$mode" in
check|record|bench) shift ;;
dump)
	shift
	[ $# -gt 0 ] || { echo "run.sh dump: name the instructions" >&2; exit 2; }
	only="$(echo "$@" | tr ' ' ',')"
	;;
*) sed -n '4,25p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2 ;;
esac
[ -x "$bin" ] || { echo "run.sh: no emulator at $bin (--bin)" >&2; exit 2; }
case "${jit:-on}" in on) jit=true ;; off) jit=false ;; esac

# A VM folder with prefs only, and an empty folder beside it for the
# shared folder, which would otherwise be the host's root
vm="$(mktemp -d "${TMPDIR:-/tmp}/isa.XXXXXX")/isa.sheepvm"
mkdir "$vm"
trap 'rm -rf "$(dirname "$vm")"' EXIT
share="$(dirname "$vm")/share"
mkdir "$share"
[ "$host" = windows ] && share="$(cygpath -m "$share")"
cat > "$vm/prefs" <<EOF
ramsize 268435456
jit $jit
nogui true
nosound true
extfs $share
EOF

# The VM: a folder, or on Windows its prefs file. The test opens no
# window or sound: elsewhere than macOS, SDL needs neither a display nor
# a sound device for it.
file="$here/baseline.txt"
exc="${SS_ISA_EXCEPTIONS:-$here/exceptions.txt}"
set -- "$vm"
case "$host" in
windows)
	file="$(cygpath -m "$file")"; exc="$(cygpath -m "$exc")"
	set -- --config "$(cygpath -m "$vm/prefs")"
	;;
esac
if [ "$host" != macos ]; then
	export SDL_VIDEO_DRIVER="${SDL_VIDEO_DRIVER:-dummy}" SDL_AUDIO_DRIVER="${SDL_AUDIO_DRIVER:-dummy}"
fi

if [ "$mode" = bench ]; then
	out="$(dirname "$vm")/bench.out"
	SS_ISA_TEST=bench SDL_MAC_BACKGROUND_APP=1 "$bin" "$@" > "$out" && status=0 || status=$?
	grep '^ISA-BENCH' "$out" || true
	exit $status
fi
SS_ISA_TEST="$mode" SS_ISA_FILE="$file" SS_ISA_EXCEPTIONS="$exc" \
SS_ISA_ONLY="$only" SS_ISA_LEGS="$legs" SDL_MAC_BACKGROUND_APP=1 \
	"$bin" "$@" > "$(dirname "$vm")/stdout.txt" && status=0 || status=$?
# A start-up error (real addressing without page zero, say) goes to standard
# output and leaves status 0 with no test run: show it and fail
if grep '^ERROR' "$(dirname "$vm")/stdout.txt" >&2; then
	[ $status -ne 0 ] || status=1
fi

# fp-chains twice more, with fadd left to the interpreter, then fdiv and
# fmul (single and double: SS_JIT_DENY tries 59 and 63 on bits 1-5 too).
# A block ends straight after FP arithmetic only before an instruction
# left to the interpreter (or at the block's size cap or the end of guest
# code), so state that compiled code carries from one FP instruction to
# the next, and must drop at a block's start, is tried across a block's
# end only here. Not when the caller gave a deny list of their own, a set
# of instructions, or the JIT off.
if [ "$mode" = check ] && [ -z "$only" ] && [ "$jit" = true ] && [ -z "${SS_JIT_DENY+set}" ]; then
	for deny in 63.21,59.21 63.18,59.18,63.25,59.25; do
		echo "ISA-TEST: fp-chains with SS_JIT_DENY=$deny" >&2
		SS_JIT_DENY="$deny" SS_ISA_TEST=check SS_ISA_FILE="$file" SS_ISA_EXCEPTIONS="$exc" \
		SS_ISA_ONLY=fp-chains SS_ISA_LEGS="$legs" SDL_MAC_BACKGROUND_APP=1 \
			"$bin" "$@" > "$(dirname "$vm")/stdout.txt" && s=0 || s=$?
		if grep '^ERROR' "$(dirname "$vm")/stdout.txt" >&2; then
			[ $s -ne 0 ] || s=1
		fi
		[ $s -eq 0 ] || status=$s
	done
fi
exit $status
