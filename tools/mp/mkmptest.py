#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make "MP Probe", a PowerPC application that asks Multiprocessing
Services what the machine has and times MP tasks.

What it does, in order (the phase word says how far it got):

    1  is MPLibrary there (a weak import), is it initialised
       (_MPIsFullyInitialized), how many processors (MPProcessors)
    2  one pass of the kernel (a Mandelbrot set in double precision) in
       the main task, timed with the time base
    3  MPCreateQueue, then MPCreateTask for each of --tasks tasks; every
       task runs the same kernel and records the time base at its start
       and end, its checksum and a done flag
    4  the main (blue) task waits for the done flags. By default it calls
       MPWaitOnQueue with a zero duration and MPYield in a loop, as a
       cooperative task should; with --spin it calls nothing and only
       reads the flags, which shows whether MP tasks preempt the main
       task. It gives up after --limit seconds.
  100  done

It makes no Toolbox calls until it is done. Results are in its data
section; while it runs, the low-memory ApplScratch (0x0A78) holds 'SRMP'
and their address. mpread.py reads them over the testctl channel. At the
end it holds for five seconds, clears ApplScratch and calls ExitToShell.

What to expect on Mac OS 9.1 to 9.2.2, where the tasks and the main task
share one CPU in slices (with P the time of phase 2's one pass):

    default            both tasks end at about 2 P, a slice apart, and the
                       main task's loop runs hundreds of times meanwhile
    --spin             both tasks end at about 3 P: the main task, which
                       never yields, has a third of the CPU
    --weights 100,300  the task of weight 300 ends at about 1.33 P, the
                       other at about 2 P
    SS_PK_PREEMPT=0    (in the emulator's environment) the tasks run one
                       after the other, at P and 2 P; with --spin neither
                       starts before --limit

Every checksum is the main task's own.

Output is a MacBinary II file:
    hcopy -m "MP Probe.bin" ":System Folder:Startup Items:"
"""

import argparse
import os
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "common"))
sys.path.insert(0, os.path.join(HERE, "..", "jitbench"))
import macfile
from mkbench import Asm

NAME = b"MP Probe"
MAGIC = 0x53524d50             # 'SRMP'
APPL_SCRATCH = 0x0a78
MAX_TASKS = 8
TB_HZ = 25000000

MP_IMPORTS = [b"MPProcessors", b"_MPIsFullyInitialized", b"MPCreateQueue",
              b"MPCreateTask", b"MPWaitOnQueue", b"MPYield", b"MPSetTaskWeight"]

# Data section
D_EXIT = 0                     # import words: ExitToShell, then MP_IMPORTS
D_MPPROC, D_MPINIT, D_MPQUEUE, D_MPTASK, D_MPWAIT, D_MPYIELD, D_MPWEIGHT = 4, 8, 12, 16, 20, 24, 28
D_MAIN = 32                    # TVECT: main
D_TASK = 40                    # TVECT: the task's entry
D_CONST = 48                   # doubles: 4.0, x0, y0, dx, dy, 0.0
D_Q = 96                       # the queue's ID
D_TID = 100                    # task IDs, MAX_TASKS words
D_P = 132                      # three words for MPWaitOnQueue's results
D_WT = 144                     # --weights: each task's weight, 0 to leave it
D_RES = 176
# Results, offsets from D_RES
R_MAGIC, R_PHASE, R_LIB, R_INIT, R_PROCS = 0, 4, 8, 12, 16
R_ONE_TICKS, R_ONE_SUM = 20, 24
R_QERR = 28
R_T0 = 32                      # time base when the tasks were made
R_WALL = 36                    # ticks until every task was done (or the limit)
R_LOOPS = 40                   # the main task's passes through its wait loop
R_MSGS = 44                    # completion messages it took from the queue
R_DONE = 48                    # done flags it counted
R_TERR = 52                    # MPCreateTask's result, MAX_TASKS words
R_TASK = 84                    # per task: start, end, checksum, done
R_WERR = R_TASK + 16 * MAX_TASKS  # MPSetTaskWeight's results, or'ed
RES_SIZE = R_WERR + 4
D_INIT = D_RES + RES_SIZE
DATA_SIZE = D_INIT + 64

W, H, IT = 128, 128, 256
X0, Y0, SPAN = -2.0, -1.25, 2.5


def code(p):
    a = Asm()
    RES = D_RES

    def call(slot):
        a.lwz(12, slot, 2)
        a.lwz(0, 0, 12)
        a.stw(2, 20, 1)
        a.mtctr(0)
        a.lwz(2, 4, 12)
        a.bctrl()
        a.lwz(2, 20, 1)

    def phase(n):
        a.li(0, n)
        a.stw(0, RES + R_PHASE, 2)

    a.label("main")
    a.mflr(0)
    a.stw(0, 8, 1)
    a.stwu(1, -160, 1)
    a.li32(0, MAGIC)
    a.stw(0, RES + R_MAGIC, 2)
    a.addi(6, 2, RES)
    a.stw(6, APPL_SCRATCH + 4, 0)
    a.stw(0, APPL_SCRATCH, 0)
    phase(1)

    # 1: the library
    a.lwz(31, D_MPPROC, 2)
    a.stw(31, RES + R_LIB, 2)
    a.cmpwi(0, 31, 0)
    a.beq("single")
    call(D_MPINIT)
    a.stw(3, RES + R_INIT, 2)
    a.andi_(3, 3, 0xff)
    a.beq("single")
    call(D_MPPROC)
    a.stw(3, RES + R_PROCS, 2)
    a.li(31, 1)                 # the library can be used
    a.b("single2")
    a.label("single")
    a.li(31, 0)
    a.label("single2")

    # 2: one pass here
    phase(2)
    a.mftb(15)
    a.li(3, p.passes)
    a.bl("kern")
    a.mftb(16)
    a.subf(16, 15, 16)
    a.stw(16, RES + R_ONE_TICKS, 2)
    a.stw(3, RES + R_ONE_SUM, 2)
    a.cmpwi(0, 31, 0)
    a.beq("finish")

    # 3: the queue and the tasks
    phase(3)
    a.addi(3, 2, D_Q)
    call(D_MPQUEUE)
    a.stw(3, RES + R_QERR, 2)
    a.mftb(15)
    a.stw(15, RES + R_T0, 2)
    a.li(30, 0)
    a.label("mk")
    a.addi(3, 2, D_TASK)        # the entry's TVECT
    a.mr(4, 30)                 # its parameter: the task's number
    a.li32(5, p.stack)
    a.lwz(6, D_Q, 2)
    a.li(7, 0)
    a.li(8, 0)
    a.li(9, 0)
    a.slwi(10, 30, 2)
    a.addi(10, 10, D_TID)
    a.add(10, 10, 2)
    call(D_MPTASK)
    a.slwi(4, 30, 2)
    a.addi(4, 4, RES + R_TERR)
    a.stwx(3, 2, 4)
    if p.weights:
        a.slwi(4, 30, 2)
        a.addi(4, 4, D_WT)
        a.lwzx(4, 2, 4)
        a.cmpwi(0, 4, 0)
        a.beq("noweight")
        a.slwi(3, 30, 2)
        a.addi(3, 3, D_TID)
        a.lwzx(3, 2, 3)
        call(D_MPWEIGHT)
        a.lwz(4, RES + R_WERR, 2)
        a.or_(4, 4, 3)
        a.stw(4, RES + R_WERR, 2)
        a.label("noweight")
    a.addi(30, 30, 1)
    a.cmpwi(0, 30, p.tasks)
    a.blt("mk")

    # 4: wait for them
    phase(4)
    a.li(29, 0)                 # loops
    a.li(28, 0)                 # messages
    a.li32(27, min(p.limit * TB_HZ, 0xf0000000))
    a.label("wait")
    a.addi(29, 29, 1)
    a.stw(29, RES + R_LOOPS, 2)
    if not p.spin:
        a.lwz(3, D_Q, 2)
        a.addi(4, 2, D_P)
        a.addi(5, 2, D_P + 4)
        a.addi(6, 2, D_P + 8)
        a.li(7, 0)              # kDurationImmediate
        call(D_MPWAIT)
        a.cmpwi(0, 3, 0)
        a.bne("nomsg")
        a.addi(28, 28, 1)
        a.stw(28, RES + R_MSGS, 2)
        a.label("nomsg")
        call(D_MPYIELD)
    a.li(26, 0)                 # done flags
    for k in range(p.tasks):
        a.lwz(5, RES + R_TASK + 16 * k + 12, 2)
        a.add(26, 26, 5)
    a.stw(26, RES + R_DONE, 2)
    a.mftb(16)
    a.subf(16, 15, 16)
    a.stw(16, RES + R_WALL, 2)
    a.cmpwi(0, 26, p.tasks)
    a.beq("finish")
    a.cmplw(0, 16, 27)
    a.blt("wait")

    a.label("finish")
    phase(100)
    a.mftb(15)
    a.li32(17, 5 * TB_HZ)
    a.label("hold")
    a.mftb(16)
    a.subf(16, 15, 16)
    a.cmplw(0, 16, 17)
    a.blt("hold")
    a.li(0, 0)
    a.stw(0, APPL_SCRATCH, 0)
    a.stw(0, APPL_SCRATCH + 4, 0)
    call(D_EXIT)
    a.addi(1, 1, 160)
    a.lwz(0, 8, 1)
    a.mtlr(0)
    a.blr()

    # The task: r3 its number
    a.label("task")
    a.mflr(0)
    a.stw(0, 8, 1)
    a.stwu(1, -64, 1)
    a.stw(31, 60, 1)
    a.slwi(31, 3, 4)
    a.addi(31, 31, RES + R_TASK)
    a.add(31, 31, 2)
    a.mftb(8)
    a.stw(8, 0, 31)
    a.li(3, p.passes)
    a.bl("kern")
    a.stw(3, 8, 31)
    a.mftb(8)
    a.stw(8, 4, 31)
    a.li(0, 1)
    a.stw(0, 12, 31)
    a.li(3, 0)
    a.lwz(31, 60, 1)
    a.addi(1, 1, 64)
    a.lwz(0, 8, 1)
    a.mtlr(0)
    a.blr()

    # kern(r3 passes) -> r3: volatile registers only
    a.label("kern")
    a.mr(4, 3)
    a.lfd(1, D_CONST + 0, 2)
    a.lfd(3, D_CONST + 8, 2)
    a.lfd(4, D_CONST + 16, 2)
    a.lfd(5, D_CONST + 24, 2)
    a.lfd(6, D_CONST + 32, 2)
    a.lfd(7, D_CONST + 40, 2)
    a.li(3, 0)
    a.label("m_pass")
    a.fmr(9, 4)
    a.li(5, H)
    a.label("m_row")
    a.fmr(8, 3)
    a.li(6, W)
    a.label("m_col")
    a.fmr(10, 7)
    a.fmr(11, 7)
    a.li(7, IT)
    a.label("m_it")
    a.fmul(12, 10, 10)
    a.fmul(13, 11, 11)
    a.fadd(0, 12, 13)
    a.fcmpu(1, 0, 1)
    a.bgt("m_esc", 1)
    a.fadd(0, 10, 10)
    a.fmadd(11, 0, 11, 9)
    a.fsub(10, 12, 13)
    a.fadd(10, 10, 8)
    a.addic_(7, 7, -1)
    a.bne("m_it")
    a.label("m_esc")
    a.add(3, 3, 7)
    a.fadd(8, 8, 5)
    a.addic_(6, 6, -1)
    a.bne("m_col")
    a.fadd(9, 9, 6)
    a.addic_(5, 5, -1)
    a.bne("m_row")
    a.addic_(4, 4, -1)
    a.bne("m_pass")
    a.blr()

    return a.assemble(), a.labels["main"], a.labels["task"]


def build(p):
    text, main, task = code(p)
    data = bytearray(D_INIT)
    struct.pack_into(">I", data, D_MAIN, main)
    struct.pack_into(">I", data, D_TASK, task)
    struct.pack_into(">6d", data, D_CONST, 4.0, X0, Y0, SPAN / W, SPAN / H, 0.0)
    for k, w in enumerate(p.weights):
        struct.pack_into(">I", data, D_WT + 4 * k, w)
    imports = [(b"InterfaceLib", [b"ExitToShell"]), (b"MPLibrary", MP_IMPORTS, True)]
    relocs = macfile.import_relocs(1 + len(MP_IMPORTS)) + macfile.tvect_relocs(2)
    pef = macfile.container(text, bytes(data), DATA_SIZE, relocs, imports, [], main=D_MAIN)
    rsrc = macfile.resource_fork([
        (b"SIZE", -1, macfile.size_resource(0x0080, 2 << 20, 2 << 20)),
        (b"cfrg", 0, macfile.cfrg(NAME, macfile.CFRG_APPLICATION)),
    ])
    return pef, rsrc


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("-o", "--output", default="MP Probe.bin")
    ap.add_argument("--tasks", type=int, default=2, help="MP tasks to make (1 to %d)" % MAX_TASKS)
    ap.add_argument("--passes", type=int, default=60, help="passes over the 128x128 set, per task")
    ap.add_argument("--stack", type=int, default=0x10000, help="each task's stack in bytes")
    ap.add_argument("--limit", type=int, default=120, help="seconds the main task waits")
    ap.add_argument("--spin", action="store_true", help="the main task makes no MP calls while it waits")
    ap.add_argument("--weights", default="", metavar="W,W,...",
                    help="MPSetTaskWeight for each task in turn (1 to 10000; 0 or none leaves the default, 100)")
    ap.add_argument("--forks", metavar="DIR", help="also write the two forks as DIR/data and DIR/rsrc")
    p = ap.parse_args()
    if not 1 <= p.tasks <= MAX_TASKS:
        ap.error("--tasks")
    p.weights = [int(w) for w in p.weights.split(",") if w]
    if len(p.weights) > p.tasks:
        ap.error("--weights")
    pef, rsrc = build(p)
    with open(p.output, "wb") as f:
        f.write(macfile.macbinary(NAME, b"APPL", b"SRmp", pef, rsrc, int(time.time()) + macfile.MAC_EPOCH))
    if p.forks:
        os.makedirs(p.forks, exist_ok=True)
        with open(os.path.join(p.forks, "data"), "wb") as f:
            f.write(pef)
        with open(os.path.join(p.forks, "rsrc"), "wb") as f:
            f.write(rsrc)
    print("wrote", p.output)


if __name__ == "__main__":
    main()
