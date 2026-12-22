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
