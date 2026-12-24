#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#
# The fault handler's instruction skipper (CrossPlatform/sigsegv.cpp) on
# Linux x86-64: SSE stores and loads against a page with no access are
# stepped over, and an instruction the skipper does not know ends the
# process with a line that says so (skip_test.cpp). It needs a C++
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
if [ "$(uname -s)" != Linux ] || [ "$(uname -m)" != x86_64 ]; then
	echo "skip_test: nothing to test on this host (Linux x86-64 only)"
	exit 0
fi
out="$(mktemp -d "${TMPDIR:-/tmp}/sigsegv.XXXXXX")"
trap 'rm -rf "$out"' EXIT
${CXX:-c++} -O2 -DHAVE_SIGINFO_T=1 -DHAVE_SIGACTION=1 -DHAVE_SIGSEGV_SKIP_INSTRUCTION=1 \
	-I$src/CrossPlatform -o "$out/skip_test" skip_test.cpp $src/CrossPlatform/sigsegv.cpp
"$out/skip_test"
