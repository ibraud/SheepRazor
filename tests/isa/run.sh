#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#
# Recorded results for every instruction: runs each instruction of the
# decode table on chosen inputs and compares the state it leaves with
# baseline.txt. No ROM or disk is needed.
#
#   run.sh check            every leg against the baseline (exit 0: all match)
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
# Environment: SS_ISA_EXCEPTIONS overrides the exceptions file. On Linux
# x86-64, check, record and dump set SS_JIT_FP_INLINE=1 unless it is set
# (see below). Runs on macOS, Linux, and Windows under an MSYS2 or Git shell.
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
# Linux on x86-64 compiles FP arithmetic from the precompiled ops by
# default, which are faster there and leave FPRF, FR, FI and the
# invalid-operation bits as they were (AGENTS.md, JIT). The JIT legs here
# run the JIT's own FP code, the default on the other x86 hosts, which
# gives the interpreter's results; SS_JIT_FP_INLINE=0 in the environment
# runs the host's default instead. (The bench above times the default.)
if [ "$(uname -s)" = Linux ] && [ "$(uname -m)" = x86_64 ] && [ -z "${SS_JIT_FP_INLINE+set}" ]; then
	export SS_JIT_FP_INLINE=1
	echo "run.sh: the JIT legs run with SS_JIT_FP_INLINE=1 (this host's default is 0: the precompiled FP ops)" >&2
fi
SS_ISA_TEST="$mode" SS_ISA_FILE="$file" SS_ISA_EXCEPTIONS="$exc" \
SS_ISA_ONLY="$only" SS_ISA_LEGS="$legs" SDL_MAC_BACKGROUND_APP=1 \
	"$bin" "$@" > "$(dirname "$vm")/stdout.txt" && status=0 || status=$?
# A start-up error (real addressing without page zero, say) goes to standard
# output and leaves status 0 with no test run: show it and fail
if grep '^ERROR' "$(dirname "$vm")/stdout.txt" >&2; then
	[ $status -ne 0 ] || status=1
fi
exit $status
