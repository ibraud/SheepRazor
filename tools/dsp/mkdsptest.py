#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make "SheepRazor DSp Test", a guest program that times DrawSprocket.

    mkdsptest.py [--depth 8|16|32] [--size WxH] [--nosync] [--seconds N]
                 [--hold N] [--fadewait TICKS] [out.bin]

It needs Apple's DrawSprocketLib, which Mac OS 9.0.4 installs. It reserves
a full-screen context of the size and depth given (640x480, 32 bits) with
a back buffer, and runs four stages:

  A  DSpContext_SwapBuffers alone, as often as it returns, for N seconds
     (10 by default);
  B  a PaintRect of the whole back buffer in a new colour, then the swap;
  C  a PaintRect of a 64x64 square, DSpContext_InvalBackBufferRect of it,
     then the swap;
  D  three fades to black and back with DSpContext_FadeGamma, in steps of
     5%: 120 calls;
  E  the program's own loop storing a word at a time into the screen's
     memory, the context's size from ScrnBase, as often as it can.

--fadewait waits that many ticks after each fade step, so that a fade can
be looked at: the screen keeps stage C's picture, and with 15 the three
fades take 30 seconds, black at 5, 15 and 25 seconds into stage D.

--nosync asks DSpContext_Reserve for kDSpContextOption_DontSyncVBL.
DrawSprocket 1.7.3 takes it and still swaps once per vertical blank.

What it showed on Mac OS 9.0.4 (DrawSprocket 1.7.3): the back buffer is a
GWorld in the program's heap; the swap is a copy into the screen's memory
made by DrawSprocket's VBL interrupt handler, of the rectangles made
invalid, or of the whole buffer when none was. With drawing between them
there are 60 swaps a second at most. Stage A's calls return at once, some
10 million a second, and the whole buffer is still copied at every VBL.
DrawSprocket asks the video driver for no second page.

It then waits HOLD seconds (8) and quits. From its start, ApplScratch
(0x0A78) holds 'DSpT' and the address of its results, 16 big-endian words:

   0  'DSpT'
   1  the stage reached: 1 DSpStartup, 2 DSpFindBestContext,
      3 DSpContext_Reserve, 4 DSpContext_SetState, 5 to 9 stages A to E,
      10 finished
   2  the result of the call that failed, or 0
   3  the context
   4, 5    A: swaps, ticks
   6, 7    B: swaps, ticks
   8, 9    C: swaps, ticks
  10, 11   D: calls, ticks
  12  the back buffer's port (a CGrafPtr)
  13  TickCount when stage A began
  14, 15  E: passes over the screen, ticks

Read them with testctl: "peek 0xa78 8", then "peek ADDRESS 64".

Output is a MacBinary II application. To run it at start:
    hcopy -m "SheepRazor DSp Test.bin" ":System Folder:Startup Items:"
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "gl"))
from mkgltest import (Program, pef, resource_fork, cfrg_app, macbinary, li, addi, lwz, stw,   # noqa: E402
                      stwu, cmpwi, mr, cmplw, _d, MFLR_R0, MTCTR_R0, BEQ, BNE, BLT, ALWAYS)

TOOLBOX = ["InitGraf", "InitFonts", "InitWindows", "InitMenus", "TEInit", "InitDialogs",
           "InitCursor", "HideCursor", "SetPort", "RGBForeColor", "PaintRect", "TickCount",
           "ExitToShell"]
DSP = ["DSpStartup", "DSpShutdown", "DSpFindBestContext", "DSpContext_Reserve",
       "DSpContext_SetState", "DSpContext_GetBackBuffer", "DSpContext_SwapBuffers",
       "DSpContext_InvalBackBufferRect", "DSpContext_FadeGamma", "DSpContext_Release"]
APPL_SCRATCH = 0x0a78
SCRN_BASE = 0x0824
DONT_SYNC_VBL = 1 << 4
FADE_CYCLES = 3


def sth(s, off, a): return _d(44, s, a, off)
def mulli(d, a, v): return _d(7, d, a, v)
def subf(d, a, b): return (31 << 26) | (d << 21) | (a << 16) | (b << 11) | (40 << 1)   # b - a
def add(d, a, b): return (31 << 26) | (d << 21) | (a << 16) | (b << 11) | (266 << 1)


def program(depth, width, height, nosync, seconds, hold, fadewait=0):
    p = Program(b"SheepRazor DSp Test", b"SRds", [
        (b"InterfaceLib", 0, 0, TOOLBOX),
        (b"DrawSprocketLib", 0, 0, DSP),
    ])
    c, data = p.code, p.data
    qd = data.add(bytes(206))
    res = data.add(bytes(64))
    # DSpContextAttributes: frequency, displayWidth, displayHeight, two
    # reserved, colorNeeds (2: require), colorTable, contextOptions,
    # backBufferDepthMask, displayDepthMask, backBufferBestDepth,
    # displayBestDepth, pageCount, three bytes and gameMustConfirmSwitch,
    # four reserved
    attrs = data.add(struct.pack(">13I4B4I", 0, width, height, 0, 0, 2, 0,
                                 0, depth, depth, depth, depth,
                                 2, 0, 0, 0, 0, 0, 0, 0, 0))
    ctx = data.add(bytes(4))
    port = data.add(bytes(4))
    colour = data.add(bytes(8))
    full = data.add(struct.pack(">4h", 0, 0, height, width))
    small = data.add(struct.pack(">4h", 100, 100, 164, 164))

    def stage(n):
        c(li(0, n), stw(0, res + 4, 2))

    def check(label="fail"):
        c(stw(3, res + 8, 2), cmpwi(3, 0)); c.bc(BNE, label)

    def timed(n, slot, body):
        # Run BODY until SECONDS have gone; count in r29
        stage(n)
        c.call("TickCount")
        c(mr(27, 3), addi(28, 3, 60 * seconds), li(29, 0))
        if n == 5:
            c(stw(3, res + 52, 2))
        c.label("loop%d" % n)
        body()
        c(addi(29, 29, 1))
        c.call("TickCount")
        c(cmplw(3, 28)); c.bc(BLT, "loop%d" % n)
        c(subf(3, 27, 3), stw(29, res + slot, 2), stw(3, res + slot + 4, 2))

    def swap():
        c.call("DSpContext_SwapBuffers", mr(3, 31), li(4, 0), li(5, 0))

    def paint(rect):
        c.call("DSpContext_GetBackBuffer", mr(3, 31), li(4, 0), addi(5, 2, port))
        c.call("SetPort", lwz(3, port, 2))
        c(mulli(0, 29, 1543), sth(0, colour, 2), mulli(0, 29, 3001), sth(0, colour + 2, 2),
          mulli(0, 29, 811), sth(0, colour + 4, 2))
        c.call("RGBForeColor", addi(3, 2, colour))
        c.call("PaintRect", addi(3, 2, rect))

    # r31 context, r30 fade percentage, r29 count, r28 the tick to stop at,
    # r27 the tick the stage began at, r26 fade step
    c(MFLR_R0, stw(0, 8, 1), stwu(1, -160, 1))
    c(*[stw(r, 160 - 4 * (32 - r), 1) for r in range(26, 32)])
    c(li(31, 0))
    c(addi(3, 2, res), stw(3, APPL_SCRATCH + 4, 0))
    c(_d(15, 0, 0, 0x4453), _d(24, 0, 0, 0x7054),        # lis, ori: 'DSpT'
      stw(0, APPL_SCRATCH, 0), stw(0, res, 2))
    c.call("InitGraf", addi(3, 2, qd + 202))
    for f in ("InitFonts", "InitWindows", "InitMenus", "TEInit"):
        c.call(f)
    c.call("InitDialogs", li(3, 0))
    c.call("InitCursor")
    stage(1)
    c.call("DSpStartup"); check("quit")
    stage(2)
    c.call("DSpFindBestContext", addi(3, 2, attrs), addi(4, 2, ctx)); check()
    c(lwz(31, ctx, 2), stw(31, res + 12, 2))
    stage(3)
    if nosync:                                           # asked of Reserve only: with it,
        c(li(0, DONT_SYNC_VBL), stw(0, attrs + 28, 2))   # DSpFindBestContext finds nothing
    c.call("DSpContext_Reserve", mr(3, 31), addi(4, 2, attrs)); check()
    c.call("HideCursor")
    stage(4)
    c.call("DSpContext_SetState", mr(3, 31), li(4, 0)); check()               # active
    c.call("DSpContext_GetBackBuffer", mr(3, 31), li(4, 0), addi(5, 2, port))
    c(lwz(0, port, 2), stw(0, res + 48, 2))

    timed(5, 16, swap)
    timed(6, 24, lambda: (paint(full), swap()))

    def square():
        paint(small)
        c.call("DSpContext_InvalBackBufferRect", mr(3, 31), addi(4, 2, small))
        swap()
    timed(7, 32, square)

    # D: 100% down to 0 and back, FADE_CYCLES times
    stage(8)
    c.call("TickCount")
    c(mr(27, 3), li(29, 0), li(30, 100), li(26, -5))
    c.label("fade")
    c(add(30, 30, 26))
    c.call("DSpContext_FadeGamma", mr(3, 31), mr(4, 30), li(5, 0))
    c(addi(29, 29, 1))
    if fadewait:
        c.call("TickCount")
        c(addi(28, 3, fadewait))
        c.label("fadewait")
        c.call("TickCount")
        c(cmplw(3, 28)); c.bc(BLT, "fadewait")
    c(cmpwi(30, 0)); c.bc(BNE, "notzero")
    c(li(26, 5))
    c.label("notzero")
    c(cmpwi(30, 100)); c.bc(BNE, "notfull")
    c(li(26, -5))
    c.label("notfull")
    c(cmpwi(29, 40 * FADE_CYCLES)); c.bc(BLT, "fade")
    c.call("TickCount")
    c(subf(3, 27, 3), stw(29, res + 40, 2), stw(3, res + 44, 2))

    def stores():
        # lis and ori: the count of words; then stwu and bdnz
        c(lwz(3, SCRN_BASE, 0), addi(3, 3, -4), _d(15, 0, 0, words >> 16),
          _d(24, 0, 0, words & 0xffff), MTCTR_R0)
        c.label("store")
        c(stwu(29, 4, 3)); c.bc((16, 0), "store")
    words = width * height * depth // 32
    timed(9, 56, stores)
    stage(10)
    c(li(0, 0), stw(0, res + 8, 2))
    c.bc(ALWAYS, "hold")

    c.label("fail")                                      # the results stay up to be read
    c(li(31, 0))
    c.label("hold")
    c.call("TickCount")
    c(addi(28, 3, 60 * hold))
    c.label("wait")
    c.call("TickCount")
    c(cmplw(3, 28)); c.bc(BLT, "wait")
    c(cmpwi(31, 0)); c.bc(BEQ, "shutdown")
    c.call("DSpContext_SetState", mr(3, 31), li(4, 2))   # inactive
    c.call("DSpContext_Release", mr(3, 31))
    c.label("shutdown")
    c.call("DSpShutdown")
    c.label("quit")
    c.call("ExitToShell")                                # does not return
    return p


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--depth", type=int, default=32, choices=(8, 16, 32))
    ap.add_argument("--size", default="640x480")
    ap.add_argument("--nosync", action="store_true")
    ap.add_argument("--seconds", type=int, default=10)
    ap.add_argument("--hold", type=int, default=8)
    ap.add_argument("--fadewait", type=int, default=0)
    ap.add_argument("out", nargs="?")
    a = ap.parse_args()
    width, height = (int(v) for v in a.size.split("x"))
    assert 1 <= a.seconds <= 500 and 0 <= a.hold <= 500 and 0 <= a.fadewait <= 600
    p = program(a.depth, width, height, a.nosync, a.seconds, a.hold, a.fadewait)
    out = a.out or p.name.decode() + ".bin"
    code = p.code.assemble()
    size = struct.pack(">HII", 0x0080, 40 << 20, 40 << 20)   # 32-bit clean; 40 MB partition,
    # for the back buffer of a large context
    rsrc = resource_fork([(b"cfrg", 0, cfrg_app(p.name)), (b"SIZE", -1, size)])
    with open(out, "wb") as f:
        f.write(macbinary(p.name, p.creator, pef(p, code), rsrc))
    print("wrote", out, "with", len(code) // 4, "instructions")
