#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make SRModes, a PowerPC application that changes the guest's screen size
the way a full-screen game does, through DrawSprocket.

It goes through these steps, recording each result in its data section:

     1  started; the Toolbox set up
     3  DSpStartup done (DrawSprocketLib is imported weakly: without it
        the program goes straight to step 30)
     4  the main display's ID (DMGetDisplayIDByGDevice), and every context
        DrawSprocket offers on it (DSpGetFirstContext, DSpGetNextContext):
        width, height, depth mask and refresh rate
    10  DSpFindBestContext for 640x480 and for 1024x768, each with the
        attributes of the context found. Then it waits for "go 1".
    20  the 640x480 context reserved and made active (the screen switches),
        its attributes and front buffer recorded, and a checkerboard of
        64-pixel squares drawn into it. Until "go 2" it reads the pointer
        with DSpGetMouse, over and over.
    30  the context made inactive and released (the screen switches back),
        DSpShutdown. It waits for "go 3", at most ten seconds, then quits.

Each wait gives the other programs time (WaitNextEvent) and ends on its
own: the first after ten minutes, the second after one.

While it runs, the low-memory ApplScratch (0x0A78) holds 'SRDM' and the
address of the results, for srmodes.py to read and to set "go" over the
testctl channel.

Output is a MacBinary II file:
    hcopy -m SRModes.bin ":System Folder:Startup Items:"
"""

import argparse
import os
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "jitbench"))
sys.path.insert(0, os.path.join(HERE, "..", "common"))
from mkbench import Asm     # noqa: E402  (SRBench's assembler)
import macfile              # noqa: E402  (PEF container, resource fork, MacBinary)

Asm.bge = lambda self, target, crf=0: self.bc(4, 4 * crf + 0, target)

NAME = b"SRModes"
MAGIC = 0x5352444d              # 'SRDM'
APPL_SCRATCH = 0x0a78

LIBS = [
    (b"InterfaceLib", False, [
        "ExitToShell", "InitGraf", "InitFonts", "InitWindows", "InitMenus", "TEInit", "InitDialogs",
        "InitCursor", "WaitNextEvent", "TickCount", "GetMainDevice", "DMGetDisplayIDByGDevice"]),
    (b"DrawSprocketLib", True, [
        "DSpStartup", "DSpShutdown", "DSpGetFirstContext", "DSpGetNextContext", "DSpFindBestContext",
        "DSpContext_GetAttributes", "DSpContext_Reserve", "DSpContext_Release", "DSpContext_SetState",
        "DSpContext_GetFrontBuffer", "DSpGetMouse"]),
]
IMPORTS = [s for _, _, syms in LIBS for s in syms]

# Data section layout
D_MAIN = 0                      # our main TVECT: code address, data address
D_IMP = 8                       # imported TVECT pointers, in IMPORTS order
D_WANT = 112                    # desired attributes: 640x480, then 1024x768
ATTR_SIZE = 72                  # DSpContextAttributes
D_QD = 256                      # QDGlobals (206 bytes); thePort is its last field
D_EVENT = 464                   # an EventRecord
D_CTX = 480                     # a context reference, for listing
D_ATTR = 512                    # attributes, for listing
D_RES = 640                     # the results, below
D_INIT = D_RES + 128            # initialised data ends here; the rest is zero-filled
DATA_SIZE = 2304

# Results (offsets from D_RES); srmodes.py reads them
R_MAGIC, R_STEP, R_GO, R_DISPLAY, R_COUNT = 0, 4, 8, 12, 16
R_MOUSE, R_SAMPLES = 20, 24     # DSpGetMouse's Point (v, h) and how many reads
R_PORT, R_BASE, R_ROWBYTES, R_BOUNDS, R_PIXSIZE = 28, 32, 36, 40, 48
R_CTX = 52                      # the contexts found: 640x480, 1024x768
R_DSP = 60                      # 1: DrawSprocketLib is there
R_ERR = 64                      # 16 OSStatus results, 0x7fffffff where not called
R_FOUND = 128                   # attributes of the contexts found, 640x480 then 1024x768
R_ACTIVE = 272                  # attributes of the 640x480 context while active
R_TICKS = 352                   # TickCount: switch asked, active, back
R_LIST = 384                    # up to 32 contexts: width, height, depth mask, frequency
LIST_MAX = 32
NOT_CALLED = 0x7fffffff

ERRS = ["DSpStartup", "DMGetDisplayIDByGDevice", "DSpGetFirstContext",
        "DSpFindBestContext 640x480", "DSpContext_GetAttributes 640x480",
        "DSpFindBestContext 1024x768", "DSpContext_GetAttributes 1024x768",
        "DSpContext_Reserve", "DSpContext_SetState active", "DSpContext_GetFrontBuffer",
        "DSpContext_GetAttributes active", "DSpContext_SetState inactive",
        "DSpContext_Release", "DSpShutdown", "DSpGetMouse"]

kDSpColorNeeds_Require = 2
kDSpDepthMask_8, kDSpDepthMask_16, kDSpDepthMask_32 = 8, 16, 32
kDSpContextState_Active, kDSpContextState_Inactive = 0, 2
WANT = [(640, 480), (1024, 768)]

R = D_RES


def imp(name):
    return D_IMP + 4 * IMPORTS.index(name)


# ------------------------------------------------------------------ the code
# Each piece below appends its instructions to the assembler; code() runs
# them in order. Labels are the assembler's, so a branch may leave its piece.

def cntlzw(a, ra, rs): a.w(Asm.X(31, rs, ra, 0, 26))
def slw(a, ra, rs, rb): a.w(Asm.X(31, rs, ra, rb, 24))
def lhz(a, rt, d, ra): a.w(Asm.D(40, rt, ra, d))


def call(a, name):
    """Call an imported routine through its TVECT, keeping our r2"""
    a.lwz(12, imp(name), 2)
    a.lwz(0, 0, 12)
    a.stw(2, 20, 1)
    a.mtctr(0)
    a.lwz(2, 4, 12)
    a.bctrl()
    a.lwz(2, 20, 1)


def err(a, k):
    """Record r3 as result k"""
    a.stw(3, R + R_ERR + 4 * k, 2)


def step(a, n):
    a.li(0, n)
    a.stw(0, R + R_STEP, 2)


def wait_go(a, n, ticks, tag):
    """WaitNextEvent until go >= n, or 'ticks' have gone by"""
    call(a, "TickCount")
    a.mr(30, 3)
    a.label(tag)
    a.lwz(0, R + R_GO, 2)
    a.cmpwi(0, 0, n)
    a.bge(tag + "_done")
    a.li(3, -1)
    a.addi(4, 2, D_EVENT)
    a.li(5, 2)
    a.li(6, 0)
    call(a, "WaitNextEvent")
    call(a, "TickCount")
    a.subf(3, 30, 3)
    a.cmplwi(0, 3, ticks)
    a.blt(tag)
    a.label(tag + "_done")


def emit_start(a):
    """main's entry: the results' address into ApplScratch, the Toolbox set up"""
    a.label("main")
    a.mflr(0)
    a.stw(0, 8, 1)
    a.stwu(1, -160, 1)
    a.li32(0, MAGIC)
    a.addi(6, 2, R)
    a.stw(6, APPL_SCRATCH + 4, 0)
    a.stw(0, APPL_SCRATCH, 0)

    a.addi(3, 2, D_QD + 202)
    call(a, "InitGraf")
    call(a, "InitFonts")
    call(a, "InitWindows")
    call(a, "InitMenus")
    call(a, "TEInit")
    a.li(3, 0)
    call(a, "InitDialogs")
    call(a, "InitCursor")
    step(a, 1)


def emit_dsp_startup(a):
    """DSpStartup, if DrawSprocketLib is there"""
    a.lwz(12, imp("DSpStartup"), 2)
    a.cmpwi(0, 12, 0)
    a.beq("finish")
    a.li(0, 1)
    a.stw(0, R + R_DSP, 2)
    call(a, "DSpStartup")
    err(a, 0)
    a.cmpwi(0, 3, 0)
    a.bne("finish")
    step(a, 3)


def emit_list_contexts(a):
    """The main display, and every context on it"""
    call(a, "GetMainDevice")
    a.addi(4, 2, R + R_DISPLAY)
    a.li(5, 0)
    call(a, "DMGetDisplayIDByGDevice")
    err(a, 1)
    a.lwz(3, R + R_DISPLAY, 2)
    a.addi(4, 2, D_CTX)
    call(a, "DSpGetFirstContext")
    err(a, 2)
    a.li(31, 0)
    a.cmpwi(0, 3, 0)
    a.bne("list_done")
    a.label("list_loop")
    a.lwz(3, D_CTX, 2)
    a.addi(4, 2, D_ATTR)
    call(a, "DSpContext_GetAttributes")
    a.cmpwi(0, 3, 0)
    a.bne("list_next")
    a.slwi(5, 31, 4)
    a.addi(5, 5, R + R_LIST)
    a.add(5, 5, 2)
    for to, frm in ((0, 4), (4, 8), (8, 36), (12, 0)):     # width, height, depth mask, frequency
        a.lwz(6, D_ATTR + frm, 2)
        a.stw(6, to, 5)
    a.addi(31, 31, 1)
    a.label("list_next")
    a.cmpwi(0, 31, LIST_MAX)
    a.bge("list_done")
    a.lwz(3, D_CTX, 2)
    a.addi(4, 2, D_CTX)
    call(a, "DSpGetNextContext")
    a.cmpwi(0, 3, 0)
    a.beq("list_loop")
    a.label("list_done")
    a.stw(31, R + R_COUNT, 2)
    step(a, 4)


def emit_find_best(a):
    """The best contexts for 640x480 and 1024x768"""
    for k in range(2):
        a.addi(3, 2, D_WANT + ATTR_SIZE * k)
        a.addi(4, 2, R + R_CTX + 4 * k)
        call(a, "DSpFindBestContext")
        err(a, 3 + 2 * k)
        a.cmpwi(0, 3, 0)
        a.bne("found%d" % k)
        a.lwz(3, R + R_CTX + 4 * k, 2)
        a.addi(4, 2, R + R_FOUND + ATTR_SIZE * k)
        call(a, "DSpContext_GetAttributes")
        err(a, 4 + 2 * k)
        a.label("found%d" % k)
    step(a, 10)
    wait_go(a, 1, 36000, "wait1")


def emit_switch(a):
    """Switch to 640x480, draw, read the pointer, switch back"""
    a.lwz(3, R + R_CTX, 2)
    a.cmpwi(0, 3, 0)
    a.beq("shutdown")
    call(a, "TickCount")
    a.stw(3, R + R_TICKS, 2)
    a.lwz(3, R + R_CTX, 2)
    a.addi(4, 2, D_WANT)
    call(a, "DSpContext_Reserve")
    err(a, 7)
    a.cmpwi(0, 3, 0)
    a.bne("shutdown")
    a.lwz(3, R + R_CTX, 2)
    a.li(4, kDSpContextState_Active)
    call(a, "DSpContext_SetState")
    err(a, 8)
    a.cmpwi(0, 3, 0)
    a.bne("release")
    call(a, "TickCount")
    a.stw(3, R + R_TICKS + 4, 2)
    a.lwz(3, R + R_CTX, 2)
    a.addi(4, 2, R + R_ACTIVE)
    call(a, "DSpContext_GetAttributes")
    err(a, 10)
    a.lwz(3, R + R_CTX, 2)
    a.addi(4, 2, R + R_PORT)
    call(a, "DSpContext_GetFrontBuffer")
    err(a, 9)
    a.cmpwi(0, 3, 0)
    a.bne("drawn")


def emit_checkerboard(a):
    """A checkerboard of 64-pixel squares, all bits set or clear, at any depth"""
    a.lwz(3, R + R_PORT, 2)
    a.lwz(4, 2, 3)              # portPixMap
    a.lwz(4, 0, 4)
    a.lwz(5, 0, 4)              # baseAddr
    a.stw(5, R + R_BASE, 2)
    lhz(a, 6, 4, 4)                # rowBytes
    a.andi_(6, 6, 0x3fff)
    a.stw(6, R + R_ROWBYTES, 2)
    a.lwz(7, 6, 4)              # bounds
    a.stw(7, R + R_BOUNDS, 2)
    a.lwz(7, 10, 4)
    a.stw(7, R + R_BOUNDS + 4, 2)
    lhz(a, 8, 32, 4)               # pixelSize
    a.stw(8, R + R_PIXSIZE, 2)
    lhz(a, 9, 6, 4)
    lhz(a, 10, 10, 4)
    a.subf(10, 9, 10)           # rows
    cntlzw(a, 11, 8)
    a.addi(11, 11, -26)         # pixels per word, as a shift: 32 bits 0, 16 bits 1, 8 bits 2
    a.srwi(12, 6, 2)            # words per row
    a.li(14, 0)
    a.label("y_loop")
    a.cmpw(0, 14, 10)
    a.bge("drawn")
    a.mullw(15, 14, 6)
    a.add(15, 15, 5)
    a.srwi(16, 14, 6)
    a.li(17, 0)
    a.label("x_loop")
    a.cmplw(0, 17, 12)
    a.bge("x_done")
    slw(a, 18, 17, 11)
    a.srwi(18, 18, 6)
    a.xor(18, 18, 16)
    a.andi_(18, 18, 1)
    a.li(19, 0)
    a.beq("x_put")
    a.li(19, -1)
    a.label("x_put")
    a.slwi(20, 17, 2)
    a.stwx(19, 15, 20)
    a.addi(17, 17, 1)
    a.b("x_loop")
    a.label("x_done")
    a.addi(14, 14, 1)
    a.b("y_loop")
    a.label("drawn")
    step(a, 20)


def emit_read_pointer(a):
    """The pointer, as a game reads it, until go 2 or a minute"""
    call(a, "TickCount")
    a.mr(30, 3)
    a.label("mouse")
    a.addi(3, 2, R + R_MOUSE)
    call(a, "DSpGetMouse")
    err(a, 14)
    a.lwz(0, R + R_SAMPLES, 2)
    a.addi(0, 0, 1)
    a.stw(0, R + R_SAMPLES, 2)
    a.lwz(0, R + R_GO, 2)
    a.cmpwi(0, 0, 2)
    a.bge("mouse_done")
    a.li(3, -1)
    a.addi(4, 2, D_EVENT)
    a.li(5, 1)
    a.li(6, 0)
    call(a, "WaitNextEvent")
    call(a, "TickCount")
    a.subf(3, 30, 3)
    a.cmplwi(0, 3, 3600)
    a.blt("mouse")
    a.label("mouse_done")


def emit_switch_back(a):
    """The context made inactive and released, DSpShutdown"""
    a.lwz(3, R + R_CTX, 2)
    a.li(4, kDSpContextState_Inactive)
    call(a, "DSpContext_SetState")
    err(a, 11)
    a.label("release")
    a.lwz(3, R + R_CTX, 2)
    call(a, "DSpContext_Release")
    err(a, 12)
    call(a, "TickCount")
    a.stw(3, R + R_TICKS + 8, 2)
    a.label("shutdown")
    call(a, "DSpShutdown")
    err(a, 13)


def emit_finish(a):
    """Wait for go 3, then quit"""
    a.label("finish")
    step(a, 30)
    wait_go(a, 3, 600, "wait3")
    a.li(0, 0)
    a.stw(0, APPL_SCRATCH, 0)
    a.stw(0, APPL_SCRATCH + 4, 0)
    call(a, "ExitToShell")
    a.addi(1, 1, 160)
    a.lwz(0, 8, 1)
    a.mtlr(0)
    a.blr()


def code():
    """The code section, and the offset of main in it"""
    a = Asm()
    for emit in (emit_start, emit_dsp_startup, emit_list_contexts, emit_find_best, emit_switch,
                 emit_checkerboard, emit_read_pointer, emit_switch_back, emit_finish):
        emit(a)
    return a.assemble(), a.labels["main"]


def initial_data():
    d = bytearray(D_INIT)
    for k, (w, h) in enumerate(WANT):
        any_depth = kDSpDepthMask_8 | kDSpDepthMask_16 | kDSpDepthMask_32
        struct.pack_into(">13I", d, D_WANT + ATTR_SIZE * k,
                         0, w, h, 0, 0, kDSpColorNeeds_Require, 0, 0,
                         any_depth, any_depth, 32, 32, 1)
    struct.pack_into(">I", d, R + R_MAGIC, MAGIC)
    for k in range(16):
        struct.pack_into(">I", d, R + R_ERR + 4 * k, NOT_CALLED)
    return bytes(d)


# ---------------------------------------------------------------- containers

def pef():
    text, main = code()
    data = bytearray(initial_data())
    struct.pack_into(">I", data, D_MAIN, main)  # main's TVECT holds main's code offset before relocation
    imports = [(lib, [n.encode() for n in names], weak) for lib, weak, names in LIBS]
    # main's TVECT (code address, data address), then every import, in order
    relocs = macfile.tvect_relocs(1) + macfile.import_relocs(len(IMPORTS))
    return macfile.container(text, bytes(data), DATA_SIZE, relocs, imports, [], main=D_MAIN)


def resource_fork():
    return macfile.resource_fork([
        (b"SIZE", -1, macfile.size_resource(0x0080, 4 << 20, 4 << 20)),     # 32-bit clean, 4 MB
        (b"cfrg", 0, macfile.cfrg(NAME, macfile.CFRG_APPLICATION)),
    ])


def macbinary(data, rsrc, stamp):
    return macfile.macbinary(NAME, b"APPL", b"SRmd", data, rsrc, stamp)


def build(stamp):
    """SRModes.bin's bytes. stamp: the file's dates, in seconds since 1904."""
    return macbinary(pef(), resource_fork(), stamp)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("-o", "--output", default="SRModes.bin")
    p = ap.parse_args()
    with open(p.output, "wb") as f:
        f.write(build(int(time.time()) + macfile.MAC_EPOCH))
    print("wrote", p.output)


if __name__ == "__main__":
    main()
