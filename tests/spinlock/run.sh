#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Checks of the spinlock in Unix/sysdeps.h, which guards the CPU's special
# flags (spcflags.hpp). Neither needs an emulator or a guest.
#
#   run.sh [MS]        build and run test_spinlock.cpp: two threads for MS
#                      milliseconds (default 1500).
#   run.sh --obj DIR   also read the code of a built tree's objects
#                      (DIR is SheepRazor/src/Unix/obj, x86 hosts, needs
#                      objdump): in the dyngen JIT's op_spcflags_clear and
#                      in powerpc_cpu::check_spcflags, no store may follow
#                      the store that releases the lock before the next
#                      lock is taken. Whether the compiler moves the unlock
#                      depends on the code around it, so the threads above
#                      do not always meet the fault; this reads the code
#                      the emulator runs.
set -e
cd "$(dirname "$0")"
src=../../SheepRazor/src
obj=
if [ "$1" = "--obj" ]; then obj=$2; shift 2; fi
out="${TMPDIR:-/tmp}/spinlock_test"
CXX="${CXX:-c++}"
$CXX -std=c++11 -O2 -Wall -Istubs -I$src/Unix -I$src/include -I$src/kpx_cpu/src/cpu \
	-o "$out" test_spinlock.cpp -lpthread
"$out" "$@"

[ -n "$obj" ] || exit 0
# A lock is taken by xchg and released by a store of 0. Between a release
# and the next xchg, call, jump or return, an instruction whose last
# operand is memory (other than cmp and test) is a store made too late.
check() {
	objdump -d --no-show-raw-insn "$obj/$1" | awk -v fn="$2" -v file="$1" '
		/^[0-9a-f]+ <.*>:$/ { infn = index($2, fn) > 0; held = 0; freed = 0; if (infn) seen++; next }
		!infn || NF < 2 { next }
		{ op = $2; last = $NF }
		op == "xchg" && last ~ /\(/ { held = 1; freed = 0; locks++; next }
		held && op ~ /^mov[lq]?$/ && $3 ~ /^\$0x0,/ && last ~ /\(/ { held = 0; freed = 1; next }
		freed && (op ~ /^(j|call|ret)/ || op == "xchg") { freed = 0 }
		freed && last ~ /\)$/ && op !~ /^(cmp|test|nop|data16|cs$)/ { bad++; print "spinlock: " file " " fn ": a store after the unlock: " $0 }
		END {
			if (!seen || !locks) { print "spinlock: " file ": no lock found in " fn; exit 1 }
			if (bad) exit 1
			print "spinlock: " file " " fn ": " locks " locks, no store after an unlock"
		}'
}
check ppc-dyngen-ops.o op_spcflags_clear
check ppc-cpu.o check_spcflags
