#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make "SheepRazor Vector Test", a PowerPC application that checks that
its AltiVec registers survive interrupts.

The main program loads v0 to v19 with a value each, names them in VRSAVE
and then only looks at them, in a loop that calls nothing, until the
time is up (low memory's Ticks). Meanwhile a Time Manager task of its
own, native code that runs every millisecond at interrupt time, names
the same registers in VRSAVE, writes other values into them, and puts
VRSAVE back. Mac OS keeps a vector state for each context, so the main
program must never see a register change.

Results are in its data section; while it runs, the low-memory
ApplScratch (0x0A78) holds 'SRvT' and their address. vecread.py reads
them over the testctl channel:

    +0   'SRvT'
    +4   stage: 1 started, 2 the task runs, 3 looking, 10 done
    +8   times the main program looked at all twenty registers
    +12  registers found changed (each is loaded again when found)
    +16  times the task ran
    +20  the registers found changed, v0 as the top bit

Expect, after --seconds (default 5): stage 10, thousands of looks and of
task runs, 0 registers changed. It needs a guest whose CPU has AltiVec,
and matters on Mac OS 9.1 to 9.2.2, where the emulator's pseudo-kernel
switches the contexts: before 2026-12-23 that kept no vector registers
for a native context an interrupt ended, and this test counted
thousands of changes.

At the end it holds for --hold seconds (default 5), clears ApplScratch
and calls ExitToShell. It makes no window.

Output is a MacBinary II file:
    hcopy -m "SheepRazor Vector Test.bin" ":System Folder:Startup Items:"
"""

import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "gl"))
from mkgltest import (Program, application, li, addi, lwz, stw, stwu, cmpwi, mr, cmplw, _d,   # noqa: E402
                      MFLR_R0, BEQ, BNE, BLT)

TOOLBOX = ["InitGraf", "InitFonts", "InitWindows", "InitMenus", "TEInit", "InitDialogs",
           "InitCursor", "ExitToShell", "InsTime", "PrimeTime", "RmvTime", "NewRoutineDescriptor"]
APPL_SCRATCH = 0x0a78
TICKS = 0x016a
TIMER_PROC_INFO = 0xb802        # register based: the task record in A1
POWERPC_ISA = 1
TM_ADDR, CALLS = 6, 24
MTLR_R0, BLR = 0x7c0803a6, 0x4e800020
REGS = 20                       # v0 to v19, the ones a call may change
VRSAVE = 256
IN_USE = 0xfffff000             # v0 to v19


def cmpw(a, b): return (31 << 26) | (a << 16) | (b << 11)
def add(d, a, b): return (31 << 26) | (d << 21) | (a << 16) | (b << 11) | (266 << 1)
def oris(a, s, v): return _d(25, s, a, v)
def ori(a, s, v): return _d(24, s, a, v)
def li32(r, v): return (_d(15, r, 0, (v >> 16) & 0xffff), _d(24, r, r, v & 0xffff))
def rlwinm(a, s, sh, mb, me): return (21 << 26) | (s << 21) | (a << 16) | (sh << 11) | (mb << 6) | (me << 1)
def mfspr(d, spr): return (31 << 26) | (d << 21) | ((spr & 31) << 16) | ((spr >> 5) << 11) | (339 << 1)
def mtspr(spr, s): return (31 << 26) | (s << 21) | ((spr & 31) << 16) | ((spr >> 5) << 11) | (467 << 1)
def vspltisb(d, v): return (4 << 26) | (d << 21) | ((v & 31) << 16) | 780
def stvx(s, a, b): return (31 << 26) | (s << 21) | (a << 16) | (b << 11) | (231 << 1)


def mine(n):
    """What the main program keeps in vN: a byte, and the word of four"""
    v = n - 10
    return v, (v & 0xff) * 0x01010101


def program(seconds, hold):
    p = Program(b"SheepRazor Vector Test", b"SRvT", [(b"InterfaceLib", 0, 0, TOOLBOX)])
    c, data = p.code, p.data
    qd = data.add(bytes(206))
    res = data.add(bytes(32))
    task = data.add(bytes(40))
    tv = data.add(bytes(8))
    buf = data.add(bytes(48))

    def stage(n):
        c(li(0, n), stw(0, res + 4, 2))

    # r31 the aligned buffer, r29 the routine descriptor, r28 the tick to
    # stop at, r27 looks, r26 changes, r25 their mask
    c(MFLR_R0, stw(0, 8, 1), stwu(1, -160, 1))
    c(*[stw(r, 160 - 4 * (32 - r), 1) for r in range(24, 32)])
    c(addi(3, 2, res), stw(3, APPL_SCRATCH + 4, 0))
    c(*li32(0, 0x53527654))                              # 'SRvT'
    c(stw(0, APPL_SCRATCH, 0), stw(0, res, 2))
    c.call("InitGraf", addi(3, 2, qd + 202))
    for f in ("InitFonts", "InitWindows", "InitMenus", "TEInit"):
        c.call(f)
    c.call("InitDialogs", li(3, 0))
    c.call("InitCursor")
    stage(1)

    # The task's routine, with its address left in the link register by
    # the branch over it. r3: the task record.
    over = len(c.words)
    c(0)
    c(MFLR_R0, stw(0, 8, 1), stwu(1, -80, 1), stw(31, 76, 1))
    c(mr(31, 3))
    c(lwz(4, CALLS, 31), addi(4, 4, 1), stw(4, CALLS, 31))
    c(mfspr(5, VRSAVE), stw(5, 72, 1))
    c(oris(6, 5, IN_USE >> 16), ori(6, 6, IN_USE & 0xffff), mtspr(VRSAVE, 6))
    for n in range(REGS):
        c(vspltisb(n, 15 - (n & 3)))                     # never the main program's value
    c(lwz(5, 72, 1), mtspr(VRSAVE, 5))
    c.call("PrimeTime", mr(3, 31), li(4, 1))
    c(lwz(31, 76, 1), addi(1, 1, 80), lwz(0, 8, 1), MTLR_R0, BLR)
    c.words[over] = 0x48000001 | (4 * (len(c.words) - over))        # bl

    # Its transition vector and routine descriptor; the task
    c(MFLR_R0, stw(0, tv, 2), stw(2, tv + 4, 2))
    c.call("NewRoutineDescriptor", addi(3, 2, tv), *li32(4, TIMER_PROC_INFO), li(5, POWERPC_ISA))
    c(mr(29, 3), cmpwi(3, 0)); c.bc(BEQ, "quit")
    c(stw(29, task + TM_ADDR, 2))
    c.call("InsTime", addi(3, 2, task))
    c.call("PrimeTime", addi(3, 2, task), li(4, 1))
    stage(2)

    # The registers, and the loop that only looks at them
    c(addi(31, 2, buf + 15), rlwinm(31, 31, 0, 0, 27))
    c(mfspr(5, VRSAVE), oris(5, 5, IN_USE >> 16), ori(5, 5, IN_USE & 0xffff), mtspr(VRSAVE, 5))
    for n in range(REGS):
        c(vspltisb(n, mine(n)[0]))
    c(lwz(28, TICKS, 0), addi(28, 28, 60 * seconds), li(27, 0), li(26, 0), li(25, 0))
    stage(3)
    c.label("look")
    for n in range(REGS):
        c(stvx(n, 0, 31), lwz(4, 0, 31), lwz(6, 12, 31))
        c(*li32(5, mine(n)[1]))
        c(cmpw(4, 5)); c.bc(BNE, "changed%d" % n)
        c(cmpw(6, 5)); c.bc(BEQ, "same%d" % n)
        c.label("changed%d" % n)
        c(addi(26, 26, 1), oris(25, 25, 0x8000 >> n) if n < 16 else ori(25, 25, 0x8000 >> (n - 16)))
        c(vspltisb(n, mine(n)[0]))
        c.label("same%d" % n)
    c(addi(27, 27, 1), stw(27, res + 8, 2), stw(26, res + 12, 2), stw(25, res + 20, 2))
    c(lwz(4, task + CALLS, 2), stw(4, res + 16, 2))
    c(lwz(3, TICKS, 0), cmplw(3, 28)); c.bc(BLT, "look")

    # Done: the task off, the results stay for the hold
    c.call("RmvTime", addi(3, 2, task))
    c(lwz(4, task + CALLS, 2), stw(4, res + 16, 2))
    stage(10)
    c(lwz(28, TICKS, 0), addi(28, 28, 60 * hold))
    c.label("hold")
    c(lwz(3, TICKS, 0), cmplw(3, 28)); c.bc(BLT, "hold")
    c(li(0, 0), stw(0, APPL_SCRATCH, 0))
    c.label("quit")
    c.call("ExitToShell")                                # does not return
    return p


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=int, default=5)
    ap.add_argument("--hold", type=int, default=5)
    ap.add_argument("out", nargs="?")
    a = ap.parse_args()
    assert 1 <= a.seconds <= 500 and 0 <= a.hold <= 500
    p = program(a.seconds, a.hold)
    out = a.out or p.name.decode() + ".bin"
    binary, count = application(p, 1 << 20)                # 1 MB partition
    with open(out, "wb") as f:
        f.write(binary)
    print("wrote", out, "with", count, "instructions")
