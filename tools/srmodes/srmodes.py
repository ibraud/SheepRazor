#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Read SRModes (see mksrmodes.py) in a guest, and tell it to go on.

Usage:
    srmodes.py --port N wait STEP [--timeout SECS]   wait for the step, print the results
    srmodes.py --port N go G                         let the program past wait G (1, 2 or 3)
    srmodes.py --port N show                         print the results as they are

Reads and writes guest memory over the testctl channel (the "testctl N"
preference). Exit status 1 if the program is not running, or the step is
not reached in time.
"""

import argparse
import os
import socket
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mksrmodes as m     # noqa: E402

SIZE = m.R_LIST + 16 * m.LIST_MAX


def peek(f, addr, n):
    out = b""
    while n > 0:
        k = min(n, 1024)
        f.write("peek 0x%x %d\n" % (addr, k)); f.flush()
        r = f.readline().split()
        if len(r) < 2 or r[0] != "ok":
            raise IOError("peek: %s" % " ".join(r))
        out += bytes.fromhex(r[1])
        addr += k; n -= k
    return out


def find(f, timeout):
    t0 = time.time()
    while True:
        magic, addr = struct.unpack(">II", peek(f, m.APPL_SCRATCH, 8))
        if magic == m.MAGIC:
            return addr
        if time.time() - t0 >= timeout:
            return None
        time.sleep(0.5)


def attrs(b):
    v = struct.unpack(">13I", b[:52])
    return "%dx%d at %.2f Hz, colour needs %d, depth masks back %#x display %#x, best depths %d/%d, %d page(s)" % (
        v[1], v[2], v[0] / 65536.0, v[5], v[8], v[9], v[10], v[11], v[12])


def show(r):
    w = lambda off: struct.unpack(">I", r[off:off + 4])[0]
    print("step %d, go %d, DrawSprocket %s" % (w(m.R_STEP), w(m.R_GO), "present" if w(m.R_DSP) else "absent"))
    for k, name in enumerate(m.ERRS):
        e = w(m.R_ERR + 4 * k)
        if e != m.NOT_CALLED:
            print("  %-34s %d" % (name, struct.unpack(">i", r[m.R_ERR + 4 * k:m.R_ERR + 4 * k + 4])[0]))
    print("display ID %d, %d contexts:" % (w(m.R_DISPLAY), w(m.R_COUNT)))
    for i in range(min(w(m.R_COUNT), m.LIST_MAX)):
        cw, ch, mask, freq = struct.unpack(">4I", r[m.R_LIST + 16 * i:m.R_LIST + 16 * i + 16])
        print("  %4dx%-4d depth mask %#04x, %.2f Hz" % (cw, ch, mask, freq / 65536.0))
    for k, (ww, wh) in enumerate(m.WANT):
        print("asked for %dx%d: context %#x" % (ww, wh, w(m.R_CTX + 4 * k)))
        print("  wanted: %s" % attrs(m.initial_data()[m.D_WANT + m.ATTR_SIZE * k:]))
        if w(m.R_ERR + 4 * (4 + 2 * k)) == 0:
            print("  found:  %s" % attrs(r[m.R_FOUND + m.ATTR_SIZE * k:]))
    if w(m.R_ERR + 4 * 10) == 0:
        print("while active: %s" % attrs(r[m.R_ACTIVE:]))
    if w(m.R_PORT):
        top, left, bottom, right = struct.unpack(">4h", r[m.R_BOUNDS:m.R_BOUNDS + 8])
        print("front buffer: base %#x, row bytes %d, bounds %d,%d,%d,%d, %d bits a pixel" % (
            w(m.R_BASE), w(m.R_ROWBYTES), top, left, bottom, right, w(m.R_PIXSIZE)))
    v, h = struct.unpack(">2h", r[m.R_MOUSE:m.R_MOUSE + 4])
    print("DSpGetMouse: %d,%d (h,v) after %d reads" % (h, v, w(m.R_SAMPLES)))
    t = [w(m.R_TICKS + 4 * i) for i in range(3)]
    if t[0]:
        print("ticks: switch asked %d, active %+d, back %+d" % (t[0], t[1] - t[0] if t[1] else 0, t[2] - t[0] if t[2] else 0))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, required=True)
    ap.add_argument("--timeout", type=float, default=120)
    ap.add_argument("what", choices=["wait", "go", "show"])
    ap.add_argument("n", type=int, nargs="?", default=0)
    a = ap.parse_args()

    s = socket.create_connection(("127.0.0.1", a.port), timeout=30)
    f = s.makefile("rw")
    res = find(f, a.timeout if a.what == "wait" else 0)
    if res is None:
        print("SRModes is not running"); return 1
    if a.what == "go":
        f.write("poke 0x%x %08x\n" % (res + m.R_GO, a.n)); f.flush()
        print(f.readline().strip())
        return 0
    t0 = time.time()
    while True:
        r = peek(f, res, SIZE)
        if struct.unpack(">I", r[:4])[0] != m.MAGIC:
            print("results lost"); return 1
        step = struct.unpack(">I", r[m.R_STEP:m.R_STEP + 4])[0]
        if a.what == "show" or step >= a.n:
            break
        if time.time() - t0 >= a.timeout:
            show(r)
            print("step %d not reached" % a.n); return 1
        time.sleep(0.25)
    show(r)
    return 0


if __name__ == "__main__":
    sys.exit(main())
