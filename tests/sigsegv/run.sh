#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#
# The fault handler's instruction skipper (CrossPlatform/sigsegv.cpp) on
# Linux x86-64: SSE stores and loads against a page with no access are
# stepped over, and an instruction the skipper does not know ends the
# process with a line that says so (skip_test.cpp). On Linux and macOS
# on AArch64: loads and stores are stepped over, and a load leaves 0 in
# the general and vector registers (or the vector lanes) it loads into,
# and one the skipper does not know is stepped over with a line that
# says so (skip_test_a64.cpp; on macOS behind Mach exceptions). It needs a C++
# compiler only: no emulator, ROM or guest.
#
#   run.sh
#
# Exit 0 when every case passes, and on other hosts, where it has nothing
# to test and says so. (win64_chain_test.cpp, for 64-bit Windows, is
# built and run by hand: the command is at its top.)
set -e
cd "$(dirname "$0")"
src=../../SheepRazor/src
test=""
defs="-DHAVE_SIGINFO_T=1 -DHAVE_SIGACTION=1 -DHAVE_SIGSEGV_SKIP_INSTRUCTION=1"
case "$(uname -s)-$(uname -m)" in
Linux-x86_64) test=skip_test ;;
Linux-aarch64) test=skip_test_a64 ;;
# As the emulator's macOS build has it (MacOSX/config/config-macosx-aarch64.h;
# EMULATED_PPC reads the fault address from the thread's exception state)
Darwin-arm64) test=skip_test_a64; defs="-DHAVE_MACH_EXCEPTIONS=1 -DHAVE_MACH_VM=1 -DHAVE_SIGACTION=1 -DHAVE_SIGSEGV_SKIP_INSTRUCTION=1 -DEMULATED_PPC=1" ;;
esac
if [ -z "$test" ]; then
	echo "skip_test: nothing to test on this host (Linux x86-64, Linux and macOS on AArch64 only)"
	exit 0
fi
out="$(mktemp -d "${TMPDIR:-/tmp}/sigsegv.XXXXXX")"
trap 'rm -rf "$out"' EXIT
${CXX:-c++} -O2 $defs \
	-I$src/CrossPlatform -o "$out/$test" $test.cpp $src/CrossPlatform/sigsegv.cpp
"$out/$test"
