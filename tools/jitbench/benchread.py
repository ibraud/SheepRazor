#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Wait for SRBench (see mkbench.py) to finish in a guest and print its times.

Usage:
    benchread.py --port N [--timeout SECS] [--expect C0 C1 C2 C3]

Reads guest memory over the testctl channel (the "testctl N" preference):
ApplScratch for the address of the results, then the results themselves.
Prints one line per kernel, its seconds (25 MHz time base) and checksum,
and the total. With --expect, each checksum is compared with the given one
(mkbench.py --expect prints them); the exit status is 1 if any differs or
the program did not finish.
"""

import argparse
import socket
import struct
import sys
import time

MAGIC = 0x5352424d
KERNELS = ["fib", "dispatch", "mandel", "crc"]
TB_HZ = 25e6


def peek(f, addr, n):
    f.write("peek 0x%x %d\n" % (addr, n)); f.flush()
    r = f.readline().split()
    if len(r) < 2 or r[0] != "ok":
        raise IOError("peek: %s" % " ".join(r))
    return bytes.fromhex(r[1])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, required=True)
    ap.add_argument("--timeout", type=float, default=600)
    ap.add_argument("--expect", nargs=4)
    a = ap.parse_args()

    s = socket.create_connection(("127.0.0.1", a.port), timeout=10)
    f = s.makefile("rw")
    t0 = time.time()
    res = None
    while time.time() - t0 < a.timeout:
        magic, addr = struct.unpack(">II", peek(f, 0x0a78, 8))
        if magic == MAGIC:
            res = addr
            break
        time.sleep(0.5)
    if res is None:
        print("SRBench did not start"); return 1
    done = 0
    while time.time() - t0 < a.timeout:
        r = peek(f, res, 40)
        magic, done = struct.unpack(">II", r[:8])
        if magic != MAGIC:
            print("results lost"); return 1
        if done >= len(KERNELS):
            break
        time.sleep(0.25)
    if done < len(KERNELS):
        print("SRBench did not finish: %d kernels done" % done); return 1

    bad, total = 0, 0.0
    for k, name in enumerate(KERNELS):
        ticks, check = struct.unpack(">II", r[8 + 8 * k:16 + 8 * k])
        sec = ticks / TB_HZ
        total += sec
        mark = ""
        if a.expect:
            ok = int(a.expect[k], 16) == check
            bad += not ok
            mark = "  ok" if ok else "  WRONG, expected " + a.expect[k]
        print("%-9s %8.3f s  %08x%s" % (name, sec, check, mark))
    print("%-9s %8.3f s" % ("total", total))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
