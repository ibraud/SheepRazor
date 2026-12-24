#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#
# The fault handler's instruction skipper (CrossPlatform/sigsegv.cpp) on
# Linux x86-64: SSE stores and loads against a page with no access are
# stepped over, and an instruction the skipper does not know ends the
# process with a line that says so (skip_test.cpp). On Linux AArch64:
# loads and stores are stepped over, and a load leaves 0 in the general
# and vector registers it loads into (skip_test_a64.cpp). It needs a C++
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
if [ "$(uname -s)" = Linux ]; then
	case "$(uname -m)" in
	x86_64) test=skip_test ;;
	aarch64) test=skip_test_a64 ;;
	esac
fi
if [ -z "$test" ]; then
	echo "skip_test: nothing to test on this host (Linux x86-64 and AArch64 only)"
	exit 0
fi
out="$(mktemp -d "${TMPDIR:-/tmp}/sigsegv.XXXXXX")"
trap 'rm -rf "$out"' EXIT
${CXX:-c++} -O2 -DHAVE_SIGINFO_T=1 -DHAVE_SIGACTION=1 -DHAVE_SIGSEGV_SKIP_INSTRUCTION=1 \
	-I$src/CrossPlatform -o "$out/$test" $test.cpp $src/CrossPlatform/sigsegv.cpp
"$out/$test"
