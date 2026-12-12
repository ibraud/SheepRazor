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
#
# Options, before the command:
#   --bin PATH      the emulator binary (default: the macOS Release build)
#   --only GLOBS    only these instructions (comma list, e.g. 'vadd*,lvx')
#   --legs LIST     interp-block, jit, jit-block (comma list); interp always runs
#   --jit on|off    the prefs' jit setting (default: on where there is a JIT)
#
# Environment: SS_ISA_EXCEPTIONS overrides the exceptions file.
set -e
here="$(cd "$(dirname "$0")" && pwd)"
bin="$here/../../SheepRazor/src/MacOSX/build/Build/Products/Release/SheepRazor.app/Contents/MacOS/SheepRazor"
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
check|record) shift ;;
dump)
	shift
	[ $# -gt 0 ] || { echo "run.sh dump: name the instructions" >&2; exit 2; }
	only="$(echo "$@" | tr ' ' ',')"
	;;
*) sed -n '4,17p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2 ;;
esac
[ -x "$bin" ] || { echo "run.sh: no emulator at $bin (--bin)" >&2; exit 2; }
if [ -z "$jit" ]; then
	case "$(uname -m)" in arm64|aarch64) jit=on ;; *) jit=off ;; esac
fi
case "$jit" in on) jit=true ;; off) jit=false ;; esac

# A VM folder with prefs only
vm="$(mktemp -d "${TMPDIR:-/tmp}/isa.XXXXXX")/isa.sheepvm"
mkdir "$vm"
trap 'rm -rf "$(dirname "$vm")"' EXIT
cat > "$vm/prefs" <<EOF
ramsize 268435456
jit $jit
nogui true
nosound true
EOF

SS_ISA_TEST="$mode" SS_ISA_FILE="$here/baseline.txt" \
SS_ISA_EXCEPTIONS="${SS_ISA_EXCEPTIONS:-$here/exceptions.txt}" \
SS_ISA_ONLY="$only" SS_ISA_LEGS="$legs" SDL_MAC_BACKGROUND_APP=1 \
	"$bin" "$vm" > /dev/null && status=0 || status=$?
exit $status
