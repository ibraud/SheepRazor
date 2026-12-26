#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build BasiliskII/src/prefs.cpp with the real items table and the real
# Unix and macOS platform part (prefs_unix.cpp), and run test_defaults.cpp:
# a VM whose prefs name no extfs shares no folder with the guest, saved
# or read again; one that names a folder keeps it. Twice: as SheepRazor
# builds them (SHEEPSHAVER, SheepRazor/src/prefs_items.cpp), and as
# Basilisk II does (BasiliskII/src/prefs_items.cpp), which shares
# prefs_unix.cpp. Under AddressSanitizer; NOASAN=1 leaves it out.
set -e
cd "$(dirname "$0")"
work="$(mktemp -d "${TMPDIR:-/tmp}/prefs_defaults.XXXXXX")"
trap 'rm -rf "$work"' EXIT
CXX="${CXX:-c++}"
san="-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
[ -n "$NOASAN" ] && san=""
# prefs_unix.cpp is built from a copy, so that its "sysdeps.h" is the stub
# here and not the configured one beside it
cp ../../BasiliskII/src/Unix/prefs_unix.cpp "$work/"
build() { # NAME DEFINES ITEMS
	$CXX -std=c++14 -g -O1 -Wall -Wno-deprecated-declarations $san $2 \
		-include string.h -include unistd.h -I"$PWD/stubs" -I../../BasiliskII/src/include \
		-o "$work/$1" test_defaults.cpp ../../BasiliskII/src/prefs.cpp "$3" "$work/prefs_unix.cpp"
}
build sheeprazor -DSHEEPSHAVER ../../SheepRazor/src/prefs_items.cpp
build basilisk "" ../../BasiliskII/src/prefs_items.cpp
rc=0
for t in sheeprazor basilisk; do
	echo "$t:"
	mkdir "$work/vms-$t"
	"$work/$t" "$work/vms-$t" || rc=1
done
exit $rc
