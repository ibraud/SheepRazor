#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#
# Tests of the AArch64 JIT that need no emulator, ROM or disk.
#
#   run.sh encode           any host: the instruction words of a64-encode.h
#                           against an assembler's (encode_test.cpp).
#                           Exit 0 when all match.
#   run.sh emit             AArch64 hosts: a digest of the code the JIT emits
#                           for a fixed set of blocks, for each JIT setting
#                           (see emit_digest.cpp), on standard output. Save it
#                           before a change that should leave the emitted code
#                           alone, and compare with it after:
#                               run.sh emit > before.txt
#                               ... edit, then ...
#                               run.sh emit | cmp before.txt -
#                           A difference names the group (op31.266 is opcode
#                           31, extended opcode 266; "runs" the longer blocks).
#   run.sh words GROUP      the emitted words of one group, to compare by eye
#   run.sh written          any host: the record of the code-cache bytes
#                           written between two syncs (a64-jit-written.h),
#                           and what the sync invalidates (written_test.cpp).
#                           Exit 0 when all pass.
#   run.sh icache           AArch64 hosts: the instruction-cache sync on the
#                           host itself, each way the JIT can make it: code
#                           rewritten in place must run as written
#                           (icache_test.cpp). Exit 0 when all pass.
#
# dumpcmp.py, beside this file, compares two SS_JIT_DUMP files of the
# emulator itself in the same way.
set -e
here="$(cd "$(dirname "$0")" && pwd)"
src="$here/../../SheepRazor/src"
jit="$src/kpx_cpu/src/cpu/jit/aarch64"
CXX="${CXX:-c++}"
out="${TMPDIR:-/tmp}/jit_test.$$"
trap 'rm -rf "$out"' EXIT
mkdir -p "$out"

# The emulator's own include folders: the JIT reads its configuration
case "$(uname -s)" in
Darwin) config="-I$src/MacOSX/config" ;;
*) config="" ;;
esac
inc="$config -I$src/Unix -I$src/kpx_cpu/src -I$src/kpx_cpu/include -I$src/include -I$jit"

build_emit() {
	case "$(uname -m)" in
	arm64|aarch64) ;;
	*) echo "run.sh: the AArch64 JIT is built on AArch64 hosts only" >&2; exit 2 ;;
	esac
	[ -f "$src/Unix/config.h" ] || [ -n "$config" ] || {
		echo "run.sh: run configure in SheepRazor/src/Unix first (config.h)" >&2; exit 2; }
	# shellcheck disable=SC2086
	$CXX -std=c++17 -O1 -g -w -DHAVE_CONFIG_H $inc -o "$out/emit_digest" \
		"$here/emit_digest.cpp" "$jit"/a64-*.cpp $EMIT_LIBS
}

case "$1" in
encode)
	$CXX -std=c++17 -O1 -Wall -I"$jit" -o "$out/encode_test" "$here/encode_test.cpp"
	"$out/encode_test"
	;;
written)
	$CXX -std=c++17 -O1 -Wall -I"$jit" -o "$out/written_test" "$here/written_test.cpp"
	"$out/written_test"
	;;
icache)
	case "$(uname -m)" in
	arm64|aarch64) ;;
	*) echo "run.sh: the AArch64 JIT is built on AArch64 hosts only" >&2; exit 2 ;;
	esac
	$CXX -std=c++17 -O1 -Wall -I"$jit" -o "$out/icache_test" "$here/icache_test.cpp"
	"$out/icache_test"
	;;
emit)
	build_emit
	# Each setting that changes what is emitted
	for setting in "" SS_JIT_STATS=1 SS_DISABLE_JIT_CHAIN=1 SS_JIT_JUMP_CACHE=0 \
		SS_JIT_CHAIN_BACK=0 SS_JIT_STORE_CHECK=0 SS_JIT_REGCACHE_BC=0 \
		SS_JIT_DENY=31.266,14,4.10 SS_JIT_SHORT_CR=0 SS_JIT_CR_BIT_TEST=0 \
		SS_JIT_FP_ZERO=0 SS_JIT_FP_FORWARD=0; do
		echo "== ${setting:-default}"
		# shellcheck disable=SC2086
		env $setting "$out/emit_digest" 2>/dev/null
	done
	;;
words)
	[ -n "$2" ] || { echo "run.sh words: name the group" >&2; exit 2; }
	build_emit
	"$out/emit_digest" --words "$2" 2>/dev/null
	;;
*)
	sed -n '3,30p' "$0" | sed 's/^# \{0,1\}//' >&2
	exit 2
	;;
esac
