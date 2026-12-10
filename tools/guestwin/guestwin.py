#!/usr/bin/env python3
"""Dump the guest's window tree through the testctl channel.

Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.

Reads Mac OS 9.0.4 Window Manager structures straight from guest memory.
This is the reference for the C++ walker in SheepShaver/src/seamless and the
source of its test fixtures.

Usage:
    guestwin.py [--port N]            print the tree
    guestwin.py --json                print it as JSON, with raw region bytes

Layout facts, verified on Mac OS 9.0.4 (see PLAN.md):
    low memory 0x0A90      pointer to a layer (always; either the layer that
                           holds all application layers or the current
                           application's own layer)
    record + 0x4A  int16   0xDEAD marks a layer
    record + 0x6C  int16   windowKind (not usable to tell layers apart)
    record + 0x6E  byte    visible
    record + 0x6F  byte    hilited
    record + 0x72  handle  structure region
    record + 0x76  handle  content region
    record + 0x82  pointer parent layer (layers only)
    record + 0x86  handle  title (Pascal string; windows only)
    record + 0x90  pointer next sibling, front to back
    record + 0x94  pointer first child (layers only), front to back
Regions: int16 size, then top, left, bottom, right; size 10 means the
rectangle itself, larger sizes carry scanline data after the bounds.
"""
import argparse
import json
import socket
import struct
import sys

LOW_LAYER_PTR = 0x0A90
MAX_NODES = 512


class Guest:
    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=30)
        self.f = self.sock.makefile("rw", newline="\n")

    def cmd(self, c):
        self.f.write(c + "\n")
        self.f.flush()
        return self.f.readline().strip()

    def peek(self, addr, n):
        out = b""
        while n > 0:
            k = min(n, 1024)
            r = self.cmd(f"peek {addr} {k}")
            if not r.startswith("ok "):
                raise RuntimeError(f"{r} at {addr:#x}")
            out += bytes.fromhex(r[3:])
            addr += k
            n -= k
        return out

    def u8(self, a): return self.peek(a, 1)[0]
    def u16(self, a): return struct.unpack(">H", self.peek(a, 2))[0]
    def s16(self, a): return struct.unpack(">h", self.peek(a, 2))[0]
    def u32(self, a): return struct.unpack(">I", self.peek(a, 4))[0]

    def pstr(self, a):
        n = self.u8(a)
        return self.peek(a + 1, n).decode("mac_roman", "replace") if n else ""


def region(g, handle):
    """Return (bounds, raw bytes) for a region handle, or None."""
    if not handle:
        return None
    ptr = g.u32(handle)
    if not ptr:
        return None
    size = g.u16(ptr)
    if size < 10 or size > 32766:
        return None
    raw = g.peek(ptr, size)
    top, left, bottom, right = struct.unpack(">4h", raw[2:10])
    return {"bounds": [top, left, bottom, right], "raw": raw.hex()}


def is_layer(g, rec):
    return g.u16(rec + 0x4A) == 0xDEAD


def root_layer(g):
    rec = g.u32(LOW_LAYER_PTR) & 0x7FFFFFFF
    if not rec or not is_layer(g, rec):
        raise RuntimeError("low memory 0xA90 does not point at a layer")
    for _ in range(16):
        parent = g.u32(rec + 0x82)
        if not parent:
            return rec
        rec = parent
    raise RuntimeError("layer parent chain too deep")


def walk(g, rec, budget):
    nodes = []
    while rec and budget[0] > 0:
        budget[0] -= 1
        layer = is_layer(g, rec)
        node = {
            "addr": rec,
            "layer": layer,
            "kind": g.s16(rec + 0x6C),
            "visible": bool(g.u8(rec + 0x6E)),
            "hilited": bool(g.u8(rec + 0x6F)),
            "struc": region(g, g.u32(rec + 0x72)),
            "cont": region(g, g.u32(rec + 0x76)),
        }
        if layer:
            node["children"] = walk(g, g.u32(rec + 0x94), budget)
        else:
            th = g.u32(rec + 0x86)
            tp = g.u32(th) if th else 0
            node["title"] = g.pstr(tp) if tp else ""
        nodes.append(node)
        rec = g.u32(rec + 0x90)
    return nodes


def show(nodes, depth=0):
    for n in nodes:
        s = n["struc"]["bounds"] if n["struc"] else None
        extra = "" if n["layer"] else f" title={n['title']!r}"
        print("  " * depth + f"{'LAYER' if n['layer'] else 'win  '} {n['addr']:#010x} "
              f"kind={n['kind']} vis={int(n['visible'])} hil={int(n['hilited'])} struc={s}{extra}")
        if n["layer"]:
            show(n["children"], depth + 1)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=5911)
    ap.add_argument("--json", action="store_true")
    a = ap.parse_args()
    g = Guest(a.port)
    size = g.cmd("size").split()
    tree = walk(g, root_layer(g), [MAX_NODES])
    if a.json:
        json.dump({"screen": [int(size[1]), int(size[2])], "menu_bar_height": g.u16(0x0BAA), "tree": tree},
                  sys.stdout, indent=1)
        print()
    else:
        show(tree)


if __name__ == "__main__":
    main()
