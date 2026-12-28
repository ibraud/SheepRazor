#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Build and run the seamless unit tests against every captured window tree.
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/seamless_test_region"
src=../../SheepRazor/src/seamless
c++ -std=c++11 -O1 -Wall -DSEAMLESS_NO_GUEST -I../../SheepRazor/src/include -o "$out" test_region.cpp $src/seamless_pure.cpp
echo "== stacking rule, text conversion, desktop mode for full-screen programs"
"$out" --pure
echo "== the depth Icon Services draws at, on displays of different depths"
c++ -std=c++11 -O1 -Wall -o "${out}_icon" test_icon_depth.cpp
"${out}_icon"
echo "== the guest's window tree, open menus and device list, read from a memory built by hand"
c++ -std=c++11 -O1 -Wall -DSEAMLESS_NO_GUEST -I../../SheepRazor/src/include -o "${out}_guest" test_guest.cpp $src/seamless_guest.cpp
"${out}_guest"
echo "== when the guest hooks go in, whose process is asked for, how long the front application sleeps"
c++ -std=c++11 -O1 -Wall -DSEAMLESS_NO_GUEST -I../../SheepRazor/src/include -o "${out}_hooks" test_hooks.cpp $src/seamless_pure.cpp
"${out}_hooks"
echo "== the base mask and owner map of a scene, its signature, canvas coordinates"
c++ -std=c++11 -O1 -Wall -DSEAMLESS_NO_GUEST -I../../SheepRazor/src/include -o "${out}_mask" test_mask.cpp $src/seamless_pure.cpp
"${out}_mask"
echo "== host window pieces: where, in what order, and the pixels kept, against the code as it was at v0.3.1"
c++ -std=c++11 -O2 -Wall -DSEAMLESS_NO_GUEST -I../../SheepRazor/src/include -o "${out}_pieces" test_pieces.cpp $src/seamless_pure.cpp
"${out}_pieces"
echo "== the test channel: a command line taken apart, hex bytes, pixels at each depth, the BMP header"
c++ -std=c++11 -O1 -Wall -o "${out}_testctl" test_testctl.cpp
"${out}_testctl"
case "$(uname -s)" in
MINGW*|MSYS*|CYGWIN*) ;;	# The test is written for POSIX sockets and threads
*)
	echo "== the test channel at shut-down: no command runs once TestCtlExit() has returned"
	c++ -std=c++11 -O1 -Wall -Istubs -I../../SheepRazor/src/include -o "${out}_channel" test_channel_exit.cpp $src/testctl.cpp -lpthread
	"${out}_channel" 2>/dev/null
	echo "== the same under ThreadSanitizer: nothing the two threads share is a data race"
	# Skipped where the compiler has no ThreadSanitizer, or where its run-time
	# refuses the host's address space (GCC 14's on a 47-bit AArch64 kernel)
	if ! c++ -std=c++11 -g -O1 -Wall -fsanitize=thread -Istubs -I../../SheepRazor/src/include -o "${out}_channel_tsan" test_channel_exit.cpp $src/testctl.cpp -lpthread 2>/dev/null; then
		echo "skipped: the compiler builds no ThreadSanitizer program here"
	elif TSAN_OPTIONS="halt_on_error=1" "${out}_channel_tsan" 2>"${out}_channel_tsan.err"; then
		:
	elif grep -q '^FATAL: ThreadSanitizer' "${out}_channel_tsan.err" && ! grep -q 'WARNING: ThreadSanitizer' "${out}_channel_tsan.err"; then
		echo "skipped: $(grep -m1 '^FATAL: ThreadSanitizer' "${out}_channel_tsan.err")"
	else
		grep -v '^testctl: listening' "${out}_channel_tsan.err"
		exit 1
	fi
	;;
esac
# Every command the comment at the top of testctl_commands.cpp describes is
# in its table, and every command in the table is described ("quit" is the
# channel's own)
python3 - $src/testctl_commands.cpp <<'PY'
import re, sys
text = open(sys.argv[1]).read()
described = set(re.findall(r'^ \*    ([a-z]+)\b', text.split('*/')[0], re.M)) - {'quit'}
table = set(re.findall(r'^\t\{ "([a-z]+)", cmd_', text, re.M))
undocumented = {'rel', 'adb', 'layout', 'dm', 'xd', 'vsize', 'dci', 'regs'}	# Described where they are defined
if described - table or table - described - undocumented or len(table) != 31:
    print("FAILED: commands described but not in the table:", sorted(described - table),
          "in the table but not described:", sorted(table - described - undocumented), "table has", len(table))
    sys.exit(1)
print("%d commands in the table, %d of them described at the top" % (len(table), len(described)))
PY
# The checker of host windows against guest windows (tools/guestwin/hostcheck.py)
# on a pretend emulator: shown, and hidden with the host windows held back
python3 -I test_hostcheck.py ../../tools/guestwin/fixtures/*.json
for f in ../../tools/guestwin/fixtures/*.json; do
	echo "== $f"
	python3 fixture_mem.py "$f" | "${out}_guest" --fixture
	python3 - "$f" <<'PY' | "$out"
import json, sys
d = json.load(open(sys.argv[1]))
def wins(ns):
    for n in ns:
        if not n["visible"]:
            continue
        if n["layer"]:
            yield from wins(n["children"])
        elif n["struc"]:
            yield n
print(d["tree"][0]["struc"]["raw"])
for w in wins(d["tree"][0]["children"]):
    print(w["struc"]["raw"])
PY
done
