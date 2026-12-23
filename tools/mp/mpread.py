#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Wait for MP Probe (see mkmptest.py) to finish in a guest and print what it found.

Usage:
    mpread.py --port N [--timeout SECS]

Reads guest memory over the testctl channel (the "testctl N" preference).
Exit status 0 when the program finished, 1 when it did not.
"""

import argparse
import socket
import struct
import sys
import time

MAGIC = 0x53524d50
TB_HZ = 25e6
MAX_TASKS = 8
RES_SIZE = 84 + 16 * MAX_TASKS + 4


def peek(f, addr, n):
    f.write("peek 0x%x %d\n" % (addr, n)); f.flush()
    r = f.readline().split()
    if len(r) < 2 or r[0] != "ok":
        raise IOError("peek: %s" % " ".join(r))
    return bytes.fromhex(r[1])


def s32(v):
    return v - (1 << 32) if v & 0x80000000 else v


def report(r):
    (magic, phase, lib, init, procs, one_ticks, one_sum, qerr, t0, wall, loops,
     msgs, done) = struct.unpack(">13I", r[:52])
    terr = struct.unpack(">8I", r[52:84])
    print("phase %d" % phase)
    print("MPLibrary %s, _MPIsFullyInitialized %d, MPProcessors %d"
          % ("found" if lib else "MISSING", init & 0xff, procs))
    one = one_ticks / TB_HZ
    print("one pass in the main task: %.3f s, checksum %08x" % (one, one_sum))
    if not lib or not (init & 0xff):
        return
    print("MPCreateQueue %d" % s32(qerr))
    tasks = []
    for k in range(MAX_TASKS):
        start, end, chk, flag = struct.unpack(">4I", r[84 + 16 * k:100 + 16 * k])
        if start or flag or terr[k]:
            tasks.append(k)
            print("task %d: MPCreateTask %d, start +%.3f s, end +%.3f s, ran %.3f s, checksum %08x%s, done %d"
                  % (k, s32(terr[k]), ((start - t0) & 0xffffffff) / TB_HZ if start else -1,
                     ((end - t0) & 0xffffffff) / TB_HZ if flag else -1,
                     ((end - start) & 0xffffffff) / TB_HZ if flag else -1, chk,
                     "" if chk == one_sum or not flag else " WRONG", flag))
    werr = struct.unpack(">I", r[84 + 16 * MAX_TASKS:88 + 16 * MAX_TASKS])[0]
    if werr:
        print("MPSetTaskWeight %d" % s32(werr))
    print("main task: waited %.3f s, %d loops, %d queue messages, %d done flags"
          % (wall / TB_HZ, loops, msgs, done))
    if done and one:
        print("speed-up against %d passes in a row: %.2f" % (done, done * one / (wall / TB_HZ)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, required=True)
    ap.add_argument("--timeout", type=float, default=600)
    a = ap.parse_args()

    s = socket.create_connection(("127.0.0.1", a.port), timeout=10)
    f = s.makefile("rw")
    t0 = time.time()
    res = None
    while time.time() - t0 < a.timeout:
        try:
            magic, addr = struct.unpack(">II", peek(f, 0x0a78, 8))
        except (IOError, OSError):
            magic = 0
        if magic == MAGIC:
            res = addr
            break
        time.sleep(0.5)
    if res is None:
        print("MP Probe did not start"); return 1
    r, last = None, None
    while time.time() - t0 < a.timeout:
        try:
            r = peek(f, res, RES_SIZE)
        except (IOError, OSError):
            break                       # the emulator went away
        if struct.unpack(">I", r[:4])[0] != MAGIC:
            r = last
            break
        last = r
        if struct.unpack(">I", r[4:8])[0] >= 100:
            break
        time.sleep(0.25)
    if last is None:
        print("no results"); return 1
    report(last)
    return 0 if struct.unpack(">I", last[4:8])[0] >= 100 else 1


if __name__ == "__main__":
    sys.exit(main())
