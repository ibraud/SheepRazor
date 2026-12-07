#!/usr/bin/env python3
"""Check that host windows match guest windows in per-window seamless mode.

SheepShaver seamless fork. GPL v2 or later.

Compares the guest's visible windows (read through testctl) with the
emulator's host windows as the window server reports them: position, size
and front-to-back order. macOS only; needs the Swift compiler once.

Usage: hostcheck.py [--port N] [--label TEXT]     exit status 0 = match
"""
import argparse
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import guestwin

SWIFT = r'''
import CoreGraphics
import Foundation
let l = CGWindowListCopyWindowInfo([.optionOnScreenOnly], kCGNullWindowID) as! [[String: Any]]
for w in l {
    let o = w["kCGWindowOwnerName"] as? String ?? ""
    let b = w["kCGWindowBounds"] as! [String: Any]
    if o == "SheepShaver" {
        print(w["kCGWindowLayer"]!, b["X"]!, b["Y"]!, b["Width"]!, b["Height"]!)
    }
}
'''


def host_windows():
    exe = os.path.join(tempfile.gettempdir(), "seamless_hostwin")
    if not os.path.exists(exe):
        src = exe + ".swift"
        open(src, "w").write(SWIFT)
        subprocess.check_call(["swiftc", "-O", "-o", exe, src])
    out = subprocess.check_output([exe], text=True)
    wins = []
    for line in out.splitlines():
        layer, x, y, w, h = [int(float(v)) for v in line.split()]
        wins.append((layer, x, y, w, h))
    return wins          # front to back


def guest_windows(g):
    def flat(nodes):
        for n in nodes:
            if not n["visible"]:
                continue
            if n["layer"]:
                yield from flat(n["children"])
            elif n["struc"]:
                t, l, b, r = n["struc"]["bounds"]
                if b > t and r > l:
                    yield (l, t, r - l, b - t)
    return list(flat(guestwin.walk(g, guestwin.root_layer(g), [guestwin.MAX_NODES])))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=5911)
    ap.add_argument("--label", default="")
    a = ap.parse_args()
    g = guestwin.Guest(a.port)
    info = g.cmd("seamless").split()      # ok win X Y guest X Y opaque N
    ox, oy = int(info[2]), int(info[3])
    want = [(x + ox, y + oy, w, h) for (x, y, w, h) in guest_windows(g)]
    have = [(x, y, w, h) for (layer, x, y, w, h) in host_windows() if layer == 0]
    ok = want == have
    print(f"{'ok  ' if ok else 'FAIL'} {a.label}: {len(want)} guest windows, {len(have)} host windows")
    if not ok:
        print("  guest (front to back, host coordinates):", want)
        print("  host  (front to back):                  ", have)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
