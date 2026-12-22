#!/usr/bin/env python3
"""Turn a captured window tree into guest memory for test_guest --fixture.

Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.

Reads one of tools/guestwin/fixtures/*.json and prints the bytes of the
records it describes, laid out as Mac OS 9.0.4 has them (the offsets in
tools/guestwin/guestwin.py), then the windows a reader of that memory must
find: the visible ones with a region that is not empty, front to back.

Usage: fixture_mem.py FILE.json
"""
import json
import struct
import sys

d = json.load(open(sys.argv[1]))
mem = {}
HEAP = 0x18000000        # Handles, regions and titles go here; the records keep their addresses
heap = [HEAP]


def put(addr, data):
    for i, b in enumerate(data):
        mem[addr + i] = b


def alloc(data):
    a = heap[0]
    heap[0] += (len(data) + 15) & ~15
    put(a, data)
    return a


def handle(data):
    return alloc(struct.pack(">I", alloc(data)))


def record(n, parent, nxt):
    a = n["addr"]
    assert not HEAP - 0x9c < a < HEAP + 0x100000, "a record where this script puts the regions"
    put(a, bytes(0x9c))
    if n["layer"]:
        put(a + 0x4A, b"\xde\xad")
        put(a + 0x82, struct.pack(">I", parent))
        kids = n["children"]
        put(a + 0x94, struct.pack(">I", kids[0]["addr"] if kids else 0))
        for i, k in enumerate(kids):
            record(k, a, kids[i + 1]["addr"] if i + 1 < len(kids) else 0)
    else:
        put(a + 0x86, struct.pack(">I", handle(bytes([len(n["title"])]) + n["title"].encode("mac_roman"))))
    put(a + 0x6C, struct.pack(">h", n["kind"]))
    put(a + 0x6E, bytes([n["visible"], n["hilited"]]))
    for off, key in ((0x72, "struc"), (0x76, "cont")):
        if n[key]:
            put(a + off, struct.pack(">I", handle(bytes.fromhex(n[key]["raw"]))))
    put(a + 0x90, struct.pack(">I", nxt))


want = []


def expect(nodes, layer, depth, floating):
    for i, n in enumerate(nodes):
        floats = floating or (depth == 1 and i == 0)
        if not n["visible"]:
            continue
        if n["layer"]:
            expect(n["children"], n["addr"] if depth >= 1 else 0, depth + 1, floats)
        elif n["struc"]:
            t, l, b, r = n["struc"]["bounds"]
            if b <= t or r <= l:
                continue
            ct = n["cont"]["bounds"][0] if n["cont"] else t
            if not t <= ct <= b:
                ct = t
            title = n["title"].encode("mac_roman").hex() or "-"
            want.append(f"w {n['addr']} {layer} {int(floats)} {t} {l} {b} {r} {ct} {int(n['hilited'])} {title} {n['struc']['raw']}")


root = d["tree"][0]
record(root, 0, 0)
# Low memory names some layer, not always the root: take the last one
last = root
while any(k["layer"] for k in last["children"]):
    last = [k for k in last["children"] if k["layer"]][-1]
put(0x0A90, struct.pack(">I", last["addr"]))
expect(d["tree"], 0, 0, False)

addrs = sorted(mem)
i = 0
while i < len(addrs):
    j = i
    while j + 1 < len(addrs) and addrs[j + 1] == addrs[j] + 1 and j - i < 255:
        j += 1
    print("m", addrs[i], bytes(mem[a] for a in addrs[i:j + 1]).hex())
    i = j + 1
print("\n".join(want))
