#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make "SheepRazor TM Test", a guest program that works the Time Manager.

    mktmtest.py [--seconds N] [--hold N] [out.bin]

It installs 18 Time Manager tasks, all with one PowerPC routine behind a
routine descriptor, and runs three stages:

  2  Elapsed time, as Inside Macintosh: Processes computes it: an extended
     task primed for 60 s, 30 ticks of waiting, RmvTime; 60 s less tmCount
     is set against Microseconds. Then the task is inserted again and primed
     with a count of 0, which continues the delay: after 6 more ticks
     RmvTime leaves about 100 ms less in tmCount.
  3  For N seconds (20 by default), nine tasks that prime themselves again
     from their own routines:
       P0  InsTime, 500 us
       P1  InsXTime, 2 ms, drift-free (tmWakeUp left set)
       P2  InsXTime, 1500 us, drift-free
       R0  1 ms; its routine also removes V0, inserts it again and primes
           it for 300 us
       R1  the same every 700 us, with V1
       S0  its routine removes itself, inserts itself again with InsXTime
           and primes itself for 1 ms
       S1  the same with 900 us
     Meanwhile the program's own loop removes eight more tasks (M0 to M7),
     pending or not, checks the tmCount each RmvTime left against the count
     it was primed with, inserts each again (InsTime and InsXTime in turn)
     and primes it: 0, 1 us, 250 us, 4 ms, 3 ms, 20 ms, 50 minutes and
     2147483647 us. Between passes it waits 0 to 700 us.
  4  Every task is removed.

It then waits HOLD seconds (5) and quits. From its start, ApplScratch
(0x0A78) holds 'TMsT' and the address of its results, 16 big-endian words,
with the 18 task records of 40 bytes after them:

   0  'TMsT'
   1  the stage reached; 10 is finished
   2  how many times RmvTime left a tmCount out of range
   3  passes of the loop
   4, 5    TickCount when stage 3 began and ended
   6  microseconds stage 3 took
   7, 8    stage 2: the elapsed time by tmCount, and by Microseconds
   9, 10   stage 2: microseconds left at the first and second RmvTime
  12, 13   the last tmCount out of range, and its M task

  task record: the TMTask (22 bytes), then at 24 the calls of its routine,
  28 what the routine does, 32 the task it removes, 36 its count

tools/timer/tmread.py reads and checks them through testctl.

Output is a MacBinary II application. To run it at start:
    hcopy -m "SheepRazor TM Test.bin" ":System Folder:Startup Items:"
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "gl"))
from mkgltest import (Program, pef, resource_fork, cfrg_app, macbinary, li, addi, lwz, stw,   # noqa: E402
                      stwu, cmpwi, mr, cmplw, _d, MFLR_R0, BEQ, BNE, BLT, ALWAYS)

TOOLBOX = ["InitGraf", "InitFonts", "InitWindows", "InitMenus", "TEInit", "InitDialogs",
           "InitCursor", "TickCount", "ExitToShell", "InsTime", "InsXTime", "PrimeTime",
           "RmvTime", "Microseconds", "NewRoutineDescriptor"]
APPL_SCRATCH = 0x0a78
TIMER_PROC_INFO = 0xb802        # register based: the task record in A1
POWERPC_ISA = 1
RECORD = 40
TM_ADDR, TM_COUNT, TM_WAKEUP, TM_RESERVED, CALLS, MODE, OTHER, COUNT = 6, 10, 14, 18, 24, 28, 32, 36
ONCE, AGAIN, REMOVE_OTHER, REMOVE_SELF = 0, 1, 2, 3
BGT, BGE, BLE = (12, 1), (4, 0), (4, 1)
MTLR_R0, BLR = 0x7c0803a6, 0x4e800020
ELAPSED_US = 60000000
LONG_MS = 3000000

# name, extended, what its routine does, count, the task it removes
TASKS = [
    ("P0", False, AGAIN, -500, None),
    ("P1", True, AGAIN, 2, None),
    ("P2", True, AGAIN, -1500, None),
    ("R0", False, REMOVE_OTHER, 1, "V0"),
    ("R1", False, REMOVE_OTHER, -700, "V1"),
    ("V0", False, ONCE, -300, None),
    ("V1", False, ONCE, -300, None),
    ("S0", True, REMOVE_SELF, 1, None),
    ("S1", True, REMOVE_SELF, -900, None),
] + [("M%d" % j, bool(j & 1), ONCE, count, None)
     for j, count in enumerate((0, -1, -250, -4000, 3, 20, LONG_MS, -2147483647))] + [
    ("E", True, ONCE, -ELAPSED_US, None),
]
NAMES = [t[0] for t in TASKS]


def cmpw(a, b): return (31 << 26) | (a << 16) | (b << 11)
def subf(d, a, b): return (31 << 26) | (d << 21) | (a << 16) | (b << 11) | (40 << 1)   # b - a
def add(d, a, b): return (31 << 26) | (d << 21) | (a << 16) | (b << 11) | (266 << 1)
def neg(d, a): return (31 << 26) | (d << 21) | (a << 16) | (104 << 1)
def mulli(d, a, v): return _d(7, d, a, v)
def andi(a, s, v): return _d(28, s, a, v)
def li32(r, v): return (_d(15, r, 0, (v >> 16) & 0xffff), _d(24, r, r, v & 0xffff))


def program(seconds, hold):
    p = Program(b"SheepRazor TM Test", b"SRtm", [(b"InterfaceLib", 0, 0, TOOLBOX)])
    c, data = p.code, p.data
    qd = data.add(bytes(206))
    res = data.add(bytes(64))
    records = b""
    for name, extended, mode, count, other in TASKS:
        records += struct.pack(">24x2i4xi", 0, mode, count)
    tasks = data.add(records)
    assert tasks == res + 64
    tv = data.add(bytes(8))
    us0 = data.add(bytes(8))
    us1 = data.add(bytes(8))

    def at(name):
        return tasks + RECORD * NAMES.index(name)

    def stage(n):
        c(li(0, n), stw(0, res + 4, 2))

    def wait_ticks(n, label):
        c.call("TickCount")
        c(addi(28, 3, n))
        c.label(label)
        c.call("TickCount")
        c(cmplw(3, 28)); c.bc(BLT, label)

    def insert(name, reg=None):
        # With tmWakeUp and tmReserved clear for an extended task
        extended = TASKS[NAMES.index(name)][1]
        if reg is None:
            reg = 31
            c(addi(31, 2, at(name)))
        if extended:
            c(li(0, 0), stw(0, TM_WAKEUP, reg), stw(0, TM_RESERVED, reg))
        c.call("InsXTime" if extended else "InsTime", mr(3, reg))

    def prime(name):
        c.call("PrimeTime", addi(3, 2, at(name)), *li32(4, TASKS[NAMES.index(name)][3]))

    # r31 a task, r29 the routine descriptor, r28 the tick to stop at,
    # r27 passes, r26 counts out of range, r25 the microsecond to wait for
    c(MFLR_R0, stw(0, 8, 1), stwu(1, -160, 1))
    c(*[stw(r, 160 - 4 * (32 - r), 1) for r in range(24, 32)])
    c(addi(3, 2, res), stw(3, APPL_SCRATCH + 4, 0))
    c(*li32(0, 0x544d7354))                              # 'TMsT'
    c(stw(0, APPL_SCRATCH, 0), stw(0, res, 2))
    c.call("InitGraf", addi(3, 2, qd + 202))
    for f in ("InitFonts", "InitWindows", "InitMenus", "TEInit"):
        c.call(f)
    c.call("InitDialogs", li(3, 0))
    c.call("InitCursor")
    stage(1)

    # The tasks' routine, with its address left in the link register by the
    # branch over it. r3: the task record.
    over = len(c.words)
    c(0)
    c(MFLR_R0, stw(0, 8, 1), stwu(1, -80, 1), stw(31, 76, 1), stw(30, 72, 1))
    c(mr(31, 3))
    c(lwz(4, CALLS, 31), addi(4, 4, 1), stw(4, CALLS, 31))
    c(lwz(4, MODE, 31))
    c(cmpwi(4, AGAIN)); c.bc(BEQ, "again")
    c(cmpwi(4, REMOVE_OTHER)); c.bc(BEQ, "other")
    c(cmpwi(4, REMOVE_SELF)); c.bc(BEQ, "self")
    c.bc(ALWAYS, "out")
    c.label("other")
    c(lwz(30, OTHER, 31))
    c.call("RmvTime", mr(3, 30))
    c.call("InsTime", mr(3, 30))
    c.call("PrimeTime", mr(3, 30), lwz(4, COUNT, 30))
    c.bc(ALWAYS, "again")
    c.label("self")
    c.call("RmvTime", mr(3, 31))
    c.call("InsXTime", mr(3, 31))
    c.label("again")
    c.call("PrimeTime", mr(3, 31), lwz(4, COUNT, 31))
    c.label("out")
    c(lwz(31, 76, 1), lwz(30, 72, 1), addi(1, 1, 80), lwz(0, 8, 1), MTLR_R0, BLR)
    c.words[over] = 0x48000001 | (4 * (len(c.words) - over))        # bl

    # Its transition vector and routine descriptor
    c(MFLR_R0, stw(0, tv, 2), stw(2, tv + 4, 2))
    c.call("NewRoutineDescriptor", addi(3, 2, tv), *li32(4, TIMER_PROC_INFO), li(5, POWERPC_ISA))
    c(mr(29, 3), cmpwi(3, 0)); c.bc(BEQ, "quit")
    for name, extended, mode, count, other in TASKS:
        c(addi(4, 2, at(name)), stw(29, TM_ADDR, 4))
        if other:
            c(addi(5, 2, at(other)), stw(5, OTHER, 4))

    # Stage 2: elapsed time, and a delay continued
    stage(2)
    insert("E")
    prime("E")
    c.call("Microseconds", addi(3, 2, us0))
    wait_ticks(30, "elapsed")
    c.call("RmvTime", addi(3, 2, at("E")))
    c.call("Microseconds", addi(3, 2, us1))
    c(lwz(4, at("E") + TM_COUNT, 2), neg(4, 4), stw(4, res + 36, 2))
    c(*li32(5, ELAPSED_US))
    c(subf(4, 4, 5), stw(4, res + 28, 2))
    c(lwz(4, us0 + 4, 2), lwz(5, us1 + 4, 2), subf(4, 4, 5), stw(4, res + 32, 2))
    c.call("InsXTime", addi(3, 2, at("E")))              # tmWakeUp as it is
    c.call("PrimeTime", addi(3, 2, at("E")), li(4, 0))
    wait_ticks(6, "continued")
    c.call("RmvTime", addi(3, 2, at("E")))
    c(lwz(4, at("E") + TM_COUNT, 2), neg(4, 4), stw(4, res + 40, 2))

    # Stage 3
    stage(3)
    for name, extended, mode, count, other in TASKS:
        if name == "E":
            continue
        insert(name)
        if name[0] != "V":
            prime(name)
    c.call("Microseconds", addi(3, 2, us0))
    c.call("TickCount")
    c(stw(3, res + 16, 2), addi(28, 3, 60 * seconds), li(27, 0), li(26, 0))
    c.label("pass")
    for j in range(8):
        name = "M%d" % j
        count = TASKS[NAMES.index(name)][3]
        c(addi(31, 2, at(name)))
        c.call("RmvTime", mr(3, 31))
        c(lwz(4, TM_COUNT, 31))
        if count * 1000 > 0x7fffffff:
            # Too long for microseconds: milliseconds left, more than 0
            c(*li32(5, count))
            c(cmpwi(4, 0)); c.bc(BLE, "bad%d" % j)
            c(cmpw(4, 5)); c.bc(BLE, "good%d" % j)
        else:
            # Negated microseconds left, or 0
            c(*li32(5, count if count < 0 else -1000 * count))
            c(cmpwi(4, 0)); c.bc(BGT, "bad%d" % j)
            c(cmpw(4, 5)); c.bc(BGE, "good%d" % j)
        c.label("bad%d" % j)
        c(addi(26, 26, 1), stw(4, res + 48, 2), li(0, j), stw(0, res + 52, 2))
        c.label("good%d" % j)
        insert(name, 31)
        prime(name)
    c(addi(27, 27, 1))
    c.call("Microseconds", addi(3, 2, us1))
    c(lwz(25, us1 + 4, 2), andi(4, 27, 7), mulli(4, 4, 100), add(25, 25, 4))
    c.label("spin")
    c.call("Microseconds", addi(3, 2, us1))
    c(lwz(4, us1 + 4, 2), subf(4, 25, 4), cmpwi(4, 0)); c.bc(BLT, "spin")
    c.call("TickCount")
    c(cmplw(3, 28)); c.bc(BLT, "pass")

    # Stage 4: stop the routines priming, and remove every task
    stage(4)
    c.call("Microseconds", addi(3, 2, us1))
    c.call("TickCount")
    c(stw(3, res + 20, 2))
    c(lwz(4, us0 + 4, 2), lwz(5, us1 + 4, 2), subf(4, 4, 5), stw(4, res + 24, 2))
    c(stw(27, res + 12, 2), stw(26, res + 8, 2))
    c(li(0, ONCE))
    for name in NAMES:
        c(stw(0, at(name) + MODE, 2))
    for name in NAMES:
        if name != "E":
            c.call("RmvTime", addi(3, 2, at(name)))
    stage(10)
    wait_ticks(60 * hold, "hold")
    c.label("quit")
    c.call("ExitToShell")                                # does not return
    return p


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=int, default=20)
    ap.add_argument("--hold", type=int, default=5)
    ap.add_argument("out", nargs="?")
    a = ap.parse_args()
    assert 1 <= a.seconds <= 500 and 0 <= a.hold <= 500
    p = program(a.seconds, a.hold)
    out = a.out or p.name.decode() + ".bin"
    code = p.code.assemble()
    size = struct.pack(">HII", 0x0080, 1 << 20, 1 << 20)   # 32-bit clean; 1 MB partition
    rsrc = resource_fork([(b"cfrg", 0, cfrg_app(p.name)), (b"SIZE", -1, size)])
    with open(out, "wb") as f:
        f.write(macbinary(p.name, p.creator, pef(p, code), rsrc))
    print("wrote", out, "with", len(code) // 4, "instructions")
