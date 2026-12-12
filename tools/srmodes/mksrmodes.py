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

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "jitbench"))
from mkbench import Asm, pad, crc16     # noqa: E402  (the assembler and containers of SRBench)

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


def code():
    a = Asm()

    def cntlzw(ra, rs): a.w(Asm.X(31, rs, ra, 0, 26))
    def slw(ra, rs, rb): a.w(Asm.X(31, rs, ra, rb, 24))
    def lhz(rt, d, ra): a.w(Asm.D(40, rt, ra, d))

    def call(name):
        a.lwz(12, imp(name), 2)
        a.lwz(0, 0, 12)
        a.stw(2, 20, 1)
        a.mtctr(0)
        a.lwz(2, 4, 12)
        a.bctrl()
        a.lwz(2, 20, 1)

    def err(k):
        a.stw(3, R + R_ERR + 4 * k, 2)

    def step(n):
        a.li(0, n)
        a.stw(0, R + R_STEP, 2)

    def wait_go(n, ticks, tag):
        # WaitNextEvent until go >= n, or 'ticks' have gone by
        call("TickCount")
        a.mr(30, 3)
        a.label(tag)
        a.lwz(0, R + R_GO, 2)
        a.cmpwi(0, 0, n)
        a.bge(tag + "_done")
        a.li(3, -1)
        a.addi(4, 2, D_EVENT)
        a.li(5, 2)
        a.li(6, 0)
        call("WaitNextEvent")
        call("TickCount")
        a.subf(3, 30, 3)
        a.cmplwi(0, 3, ticks)
        a.blt(tag)
        a.label(tag + "_done")

    a.label("main")
    a.mflr(0)
    a.stw(0, 8, 1)
    a.stwu(1, -160, 1)
    a.li32(0, MAGIC)
    a.addi(6, 2, R)
    a.stw(6, APPL_SCRATCH + 4, 0)
    a.stw(0, APPL_SCRATCH, 0)

    a.addi(3, 2, D_QD + 202)
    call("InitGraf")
    call("InitFonts")
    call("InitWindows")
    call("InitMenus")
    call("TEInit")
    a.li(3, 0)
    call("InitDialogs")
    call("InitCursor")
    step(1)

    a.lwz(12, imp("DSpStartup"), 2)
    a.cmpwi(0, 12, 0)
    a.beq("finish")
    a.li(0, 1)
    a.stw(0, R + R_DSP, 2)
    call("DSpStartup")
    err(0)
    a.cmpwi(0, 3, 0)
    a.bne("finish")
    step(3)

    # The main display, and every context on it
    call("GetMainDevice")
    a.addi(4, 2, R + R_DISPLAY)
    a.li(5, 0)
    call("DMGetDisplayIDByGDevice")
    err(1)
    a.lwz(3, R + R_DISPLAY, 2)
    a.addi(4, 2, D_CTX)
    call("DSpGetFirstContext")
    err(2)
    a.li(31, 0)
    a.cmpwi(0, 3, 0)
    a.bne("list_done")
    a.label("list_loop")
    a.lwz(3, D_CTX, 2)
    a.addi(4, 2, D_ATTR)
    call("DSpContext_GetAttributes")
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
    call("DSpGetNextContext")
    a.cmpwi(0, 3, 0)
    a.beq("list_loop")
    a.label("list_done")
    a.stw(31, R + R_COUNT, 2)
    step(4)

    # The best contexts for 640x480 and 1024x768
    for k in range(2):
        a.addi(3, 2, D_WANT + ATTR_SIZE * k)
        a.addi(4, 2, R + R_CTX + 4 * k)
        call("DSpFindBestContext")
        err(3 + 2 * k)
        a.cmpwi(0, 3, 0)
        a.bne("found%d" % k)
        a.lwz(3, R + R_CTX + 4 * k, 2)
        a.addi(4, 2, R + R_FOUND + ATTR_SIZE * k)
        call("DSpContext_GetAttributes")
        err(4 + 2 * k)
        a.label("found%d" % k)
    step(10)
    wait_go(1, 36000, "wait1")

    # Switch to 640x480, draw, read the pointer, switch back
    a.lwz(3, R + R_CTX, 2)
    a.cmpwi(0, 3, 0)
    a.beq("shutdown")
    call("TickCount")
    a.stw(3, R + R_TICKS, 2)
    a.lwz(3, R + R_CTX, 2)
    a.addi(4, 2, D_WANT)
    call("DSpContext_Reserve")
    err(7)
    a.cmpwi(0, 3, 0)
    a.bne("shutdown")
    a.lwz(3, R + R_CTX, 2)
    a.li(4, kDSpContextState_Active)
    call("DSpContext_SetState")
    err(8)
    a.cmpwi(0, 3, 0)
    a.bne("release")
    call("TickCount")
    a.stw(3, R + R_TICKS + 4, 2)
    a.lwz(3, R + R_CTX, 2)
    a.addi(4, 2, R + R_ACTIVE)
    call("DSpContext_GetAttributes")
    err(10)
    a.lwz(3, R + R_CTX, 2)
    a.addi(4, 2, R + R_PORT)
    call("DSpContext_GetFrontBuffer")
    err(9)
    a.cmpwi(0, 3, 0)
    a.bne("drawn")

    # A checkerboard of 64-pixel squares, all bits set or clear, at any depth
    a.lwz(3, R + R_PORT, 2)
    a.lwz(4, 2, 3)              # portPixMap
    a.lwz(4, 0, 4)
    a.lwz(5, 0, 4)              # baseAddr
    a.stw(5, R + R_BASE, 2)
    lhz(6, 4, 4)                # rowBytes
    a.andi_(6, 6, 0x3fff)
    a.stw(6, R + R_ROWBYTES, 2)
    a.lwz(7, 6, 4)              # bounds
    a.stw(7, R + R_BOUNDS, 2)
    a.lwz(7, 10, 4)
    a.stw(7, R + R_BOUNDS + 4, 2)
    lhz(8, 32, 4)               # pixelSize
    a.stw(8, R + R_PIXSIZE, 2)
    lhz(9, 6, 4)
    lhz(10, 10, 4)
    a.subf(10, 9, 10)           # rows
    cntlzw(11, 8)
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
    slw(18, 17, 11)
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
    step(20)

    # The pointer, as a game reads it, until go 2 or a minute
    call("TickCount")
    a.mr(30, 3)
    a.label("mouse")
    a.addi(3, 2, R + R_MOUSE)
    call("DSpGetMouse")
    err(14)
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
    call("WaitNextEvent")
    call("TickCount")
    a.subf(3, 30, 3)
    a.cmplwi(0, 3, 3600)
    a.blt("mouse")
    a.label("mouse_done")

    a.lwz(3, R + R_CTX, 2)
    a.li(4, kDSpContextState_Inactive)
    call("DSpContext_SetState")
    err(11)
    a.label("release")
    a.lwz(3, R + R_CTX, 2)
    call("DSpContext_Release")
    err(12)
    call("TickCount")
    a.stw(3, R + R_TICKS + 8, 2)
    a.label("shutdown")
    call("DSpShutdown")
    err(13)

    a.label("finish")
    step(30)
    wait_go(3, 600, "wait3")
    a.li(0, 0)
    a.stw(0, APPL_SCRATCH, 0)
    a.stw(0, APPL_SCRATCH + 4, 0)
    call("ExitToShell")
    a.addi(1, 1, 160)
    a.lwz(0, 8, 1)
    a.mtlr(0)
    a.blr()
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
    data = bytes(data)

    strings, libs, syms = b"", b"", b""
    first = 0
    for lib, weak, names in LIBS:
        off = len(strings); strings += lib + b"\0"
        libs += struct.pack(">5I2BH", off, 0, 0, len(names), first, 0x40 if weak else 0, 0, 0)
        for n in names:
            off = len(strings); strings += n.encode() + b"\0"
            syms += struct.pack(">I", ((0x82 if weak else 0x02) << 24) | off)   # class 2: TVECT; 0x80 weak
        first += len(names)

    relocs = struct.pack(">2H",
        0x4600,                         # main's TVECT: code address, data address
        0x4a00 | (len(IMPORTS) - 1))    # then every import, in order
    reloc_hdr = struct.pack(">2H2I", 1, 0, len(relocs) // 2, 0)      # for section 1

    reloc_off = 56 + len(libs) + len(syms) + len(reloc_hdr)
    strings_off = reloc_off + len(pad(relocs, 4))
    hash_off = strings_off + len(pad(strings, 4))
    header = struct.pack(">iIiIiI8I",
        1, D_MAIN,
        -1, 0,
        -1, 0,
        len(LIBS), len(IMPORTS), 1, reloc_off, strings_off, hash_off,
        0, 0)
    loader = header + libs + syms + reloc_hdr + pad(relocs, 4) + pad(strings, 4) + bytes(4)

    sections = [
        (0, 4, len(text), len(text), text),
        (1, 1, DATA_SIZE, len(data), data),
        (4, 4, 0, 0, loader),
    ]
    offset = 40 + 28 * len(sections)
    heads, body = b"", b""
    for kind, share, total, unpacked, content in sections:
        body = pad(body, 16)
        heads += struct.pack(">iIIIII4B", -1, 0, total, unpacked, len(content),
                             offset + len(body), kind, share, 4, 0)
        body += content
    container = struct.pack(">4s4s4s5I2HI", b"Joy!", b"peff", b"pwpc", 1,
                            0, 0, 0, 0, len(sections), 2, 0)
    return container + heads + body


def resource_fork():
    head = struct.pack(">4sHBBIIIHBBIIIHH", b"pwpc", 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 0)
    size = len(pad(head + bytes(2) + bytes([len(NAME)]) + NAME, 4))
    member = pad(head + struct.pack(">H", size) + bytes([len(NAME)]) + NAME, 4)
    cfrg = struct.pack(">8I", 0, 0, 1, 0, 0, 0, 0, 1) + member
    size_res = struct.pack(">HII", 0x0080, 4 << 20, 4 << 20)     # 32-bit clean, 4 MB
    resources = [(b"SIZE", -1, size_res), (b"cfrg", 0, cfrg)]
    data, offsets = b"", []
    for _, _, body in resources:
        offsets.append(len(data))
        data += struct.pack(">I", len(body)) + body
    type_list = struct.pack(">H", len(resources) - 1)
    ref_list = b""
    for i, (rtype, rid, _) in enumerate(resources):
        type_list += struct.pack(">4sHH", rtype, 0, 2 + 8 * len(resources) + 12 * i)
        ref_list += struct.pack(">hHI", rid, 0xffff, offsets[i]) + bytes(4)
    map_len = 28 + len(type_list) + len(ref_list)
    head = struct.pack(">4I", 256, 256 + len(data), len(data), map_len)
    rmap = head + bytes(8) + struct.pack(">2H", 28, map_len) + type_list + ref_list
    return head + bytes(240) + data + rmap


def macbinary(data, rsrc):
    stamp = int(time.time()) + 2082844800
    h = bytearray(128)
    h[1] = len(NAME); h[2:2 + len(NAME)] = NAME
    h[65:69] = b"APPL"; h[69:73] = b"SRmd"
    struct.pack_into(">II", h, 83, len(data), len(rsrc))
    struct.pack_into(">II", h, 91, stamp & 0xffffffff, stamp & 0xffffffff)
    h[122] = 129; h[123] = 129
    struct.pack_into(">H", h, 124, crc16(bytes(h[:124])))
    return bytes(h) + pad(data, 128) + pad(rsrc, 128)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("-o", "--output", default="SRModes.bin")
    p = ap.parse_args()
    with open(p.output, "wb") as f:
        f.write(macbinary(pef(), resource_fork()))
    print("wrote", p.output)


if __name__ == "__main__":
    main()
