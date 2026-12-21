#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make guest programs that draw through QuickDraw, to check and to time
the Native QuickDraw hooks (SheepRazor/src/gfxaccel.cpp, the prefs item
gfxaccel).

    mkqdtest.py check [out.bin]
    mkqdtest.py bench [out.bin]
    mkqdtest.py one "ROW NAME" ITERATIONS [out.bin]

"QD Check" draws once in every transfer mode, pixel depth, clip and overlap
of its table. "QD Bench" times its table's calls at 16, 64, 256 and 512
pixels square; "one" makes a QD Bench of a single row, to profile it. Each
opens a 720x560 window at (8, 44) and three 512x512 offscreens of 32, 8
and 16 bits filled with fixed noise (with bands of white and black, with
and without the bits above the colour), runs its table, stores the
microseconds each row took, then waits for the mouse button (10 minutes at
most) and quits. The rows are listed in OUT.names.

Put one in Startup Items on a copy of a disk:
    hcopy -m "QD Check.bin" ":System Folder:Startup Items:"
and read it with qdread.py through the testctl channel while it waits. To
find a difference between the hooks and QuickDraw itself, run QD Check
with gfxaccel true and with gfxaccel false and compare the two dumps:
    qdread.py --port N --names "QD Check.bin.names" --dump on.bin
    qdread.py --compare on.bin off.bin --names "QD Check.bin.names"
The dumps hold every pixel of the offscreens and of the window, whole, so
the bits above the colour are compared too.

When it has finished, a program writes the address of an information block
at 0xA78 (ApplScratch) and 'QDBN' at 0xA7C. The block: the address of the
results, then the base address and row bytes of the 32-, 8- and 16-bit
offscreens, of the screen, and of a 32-bit copy of the window's content.

Built with mkgltest.py's assembler and PEF writer (tools/gl).
"""
import os, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "gl"))
import mkgltest as m
from mkgltest import li, addi, lwz, stw, stwu, cmpwi, mr, cmplw, MFLR_R0, BEQ, BNE, BLT, ALWAYS

def lhz(d, off, a): return m._d(40, d, a, off)
def lis(d, v): return m._d(15, d, 0, v)
def ori(a, s, v): return m._d(24, s, a, v)
def andi_(a, s, v): return m._d(28, s, a, v)
def mulli(d, a, v): return m._d(7, d, a, v)
def addic_(d, a, v): return m._d(13, d, a, v)
def add(d, a, b): return (31 << 26) | (d << 21) | (a << 16) | (b << 11) | (266 << 1)
def subf(d, a, b): return (31 << 26) | (d << 21) | (a << 16) | (b << 11) | (40 << 1)   # d = b - a
def mullw(d, a, b): return (31 << 26) | (d << 21) | (a << 16) | (b << 11) | (235 << 1)
def and_(a, s, b): return (31 << 26) | (s << 21) | (a << 16) | (b << 11) | (28 << 1)
def or_(a, s, b): return (31 << 26) | (s << 21) | (a << 16) | (b << 11) | (444 << 1)
def slwi(a, s, n): return (21 << 26) | (s << 21) | (a << 16) | (n << 11) | (0 << 6) | ((31 - n) << 1)
def lha(d, off, a): return m._d(42, d, a, off)
def li32(d, v): return [lis(d, (v >> 16) & 0xffff), ori(d, d, v & 0xffff)]

W, H = 720, 560
BOUNDS = (44, 8, 44 + H, 8 + W)
OFF = 512                                   # the offscreens are OFF x OFF
DEPTHS = (32, 8, 16)
K_COPY, K_PAINT, K_INVERT, K_OVAL, K_ERASE, K_FRAME, K_SCROLL, K_LINE = range(8)
S32, S8, S16, SWIN = 0, 1, 2, 3             # source: index into the surfaces
DWIN, D32, D8, D16 = 0 << 2, 1 << 2, 2 << 2, 3 << 2
F_CLIP, F_RRCLIP, F_PORT = 16, 32, 64   # F_PORT: draw with the destination offscreen as the port
srcCopy, srcOr, srcXor, srcBic, notSrcCopy, notSrcOr, notSrcXor, notSrcBic = range(8)
patCopy, patOr, patXor, patBic = 8, 9, 10, 11
blend, addPin, addOver, subPin, transparent, adMax, subOver, adMin = range(32, 40)
hilite = 50
BLACK, WHITE = (0, 0, 0), (0xffff, 0xffff, 0xffff)
# Bands of the offscreens' noise, rows [a, b): each word becomes (word | OR) & AND
BANDS = {32: ((60, 70, 0x00ffffff, 0xffffffff), (70, 80, 0, 0xff000000), (80, 90, 0x00ffffff, 0x00ffffff), (90, 100, 0, 0)),
         16: ((60, 70, 0x7fff7fff, 0xffffffff), (70, 80, 0, 0x80008000), (80, 90, 0x7fff7fff, 0x7fff7fff), (90, 100, 0, 0)),
         8: ((60, 70, 0, 0), (70, 80, 0xffffffff, 0xffffffff), (80, 90, 0, 0), (90, 100, 0xffffffff, 0xffffffff))}
SEED = {32: 0x12345678 + 32, 8: 0x12345678 + 8, 16: 0x12345678 + 16}

def row(name, kind, mode, n, src, dst, flags=0, fg=BLACK, bg=WHITE):
    return name, struct.pack(">HhI4h4hH3H3H2x", kind, mode, n, *src, *dst, flags, *fg, *bg)

def R(x, y, w, h): return (y, x, y + h, x + w)      # top, left, bottom, right

def bench_table():
    t = []
    for sz, n in ((16, 20000), (64, 10000), (256, 1000), (512, 300)):
        s, d = R(0, 0, sz, sz), R(10, 10, sz, sz)
        # inside an offscreen: two areas that do not overlap (at 512, two halves)
        os_, od = (R(0, 0, sz, sz), R(256, 256, sz, sz)) if sz <= 256 else (R(0, 0, 512, 256), R(0, 256, 512, 256))
        for mode, name in ((srcCopy, "srcCopy"), (srcOr, "srcOr"), (srcXor, "srcXor"), (srcBic, "srcBic"),
                           (notSrcCopy, "notSrcCopy"), (transparent, "transparent")):
            t.append(row("copy 32>win %s %d" % (name, sz), K_COPY, mode, n, s, d))
        t.append(row("copy 32>win blend %d" % sz, K_COPY, blend, n // 2, s, d))
        t.append(row("copy 32>win addOver %d" % sz, K_COPY, addOver, n // 2, s, d))
        t.append(row("copy 8>win srcCopy %d" % sz, K_COPY, srcCopy, n, s, d, S8))
        t.append(row("copy 16>win srcCopy %d" % sz, K_COPY, srcCopy, n, s, d, S16))
        t.append(row("copy 32>win srcCopy ovalclip %d" % sz, K_COPY, srcCopy, n, s, d, F_CLIP))
        t.append(row("copy 32>win srcCopy rrectclip %d" % sz, K_COPY, srcCopy, n, s, d, F_RRCLIP))
        t.append(row("copy 32>win srcCopy x2 %d" % sz, K_COPY, srcCopy, n // 4, R(0, 0, sz // 2, sz // 2), d))
        t.append(row("copy 32>32 srcCopy %d" % sz, K_COPY, srcCopy, n, os_, od, D32))
        t.append(row("copy 32>32 transparent %d" % sz, K_COPY, transparent, n, os_, od, D32))
        t.append(row("copy 16>16 srcCopy %d" % sz, K_COPY, srcCopy, n, os_, od, S16 | D16))
        t.append(row("copy 16>16 transparent %d" % sz, K_COPY, transparent, n, os_, od, S16 | D16))
        t.append(row("copy 8>8 srcCopy %d" % sz, K_COPY, srcCopy, n, os_, od, S8 | D8))
        t.append(row("copy 8>8 transparent %d" % sz, K_COPY, transparent, n, os_, od, S8 | D8))
        t.append(row("copy 8>8 srcOr %d" % sz, K_COPY, srcOr, n, os_, od, S8 | D8))
        t.append(row("copy 16>16 srcXor %d" % sz, K_COPY, srcXor, n, os_, od, S16 | D16))
        t.append(row("copy win>win srcCopy %d" % sz, K_COPY, srcCopy, n, s, R(40, 30, sz, sz), SWIN))
        t.append(row("paint patCopy %d" % sz, K_PAINT, patCopy, n, s, d, 0, (0x2222, 0x8888, 0xdddd)))
        t.append(row("paint patXor %d" % sz, K_PAINT, patXor, n, s, d))
        t.append(row("paint patCopy ovalclip %d" % sz, K_PAINT, patCopy, n, s, d, F_CLIP, (0xdddd, 0x2222, 0x8888)))
        t.append(row("invert %d" % sz, K_INVERT, 0, n, s, d))
        t.append(row("invert hilite %d" % sz, K_INVERT, hilite, n, s, d))
        t.append(row("paintoval %d" % sz, K_OVAL, patCopy, n, s, d, 0, (0x8888, 0xdddd, 0x2222)))
        t.append(row("framerect %d" % sz, K_FRAME, patCopy, n, s, d))
        t.append(row("line %d" % sz, K_LINE, patCopy, n, s, d))
        t.append(row("scroll %d" % sz, K_SCROLL, 0, n // 2, s, d))
    return t

CW, CH = 77, 67                                   # a check cell (odd on purpose)
SRC = R(37, 41, CW, CH)                           # rows 41..107: across the bands
def cells():
    out = [(264 + 82 * i, 4 + 72 * j) for j in range(3) for i in range(3)]
    out += [(4 + 82 * i, 264 + 72 * j) for j in range(3) for i in range(6)]
    return out

RED, CREAM, GREY = (0xffff, 0x1111, 0x2222), (0xeeee, 0xdddd, 0x8888), (0x8000, 0x8000, 0x8000)
def check_table():
    t = [row("prefill window", K_COPY, srcCopy, 1, R(0, 0, OFF, OFF), R(0, 0, OFF, OFF))]
    for sname, sflag, dname, dflag in (("32", S32, "win", DWIN), ("32", S32, "32", D32), ("16", S16, "16", D16), ("8", S8, "8", D8)):
        it = iter(cells())
        def cell():
            x, y = next(it); return R(x, y, CW, CH)
        f = sflag | dflag
        for mode in (srcCopy, srcOr, srcXor, srcBic, notSrcCopy, notSrcOr, notSrcXor, notSrcBic,
                     blend, addPin, addOver, subPin, transparent, adMax, subOver, adMin):
            t.append(row("%s>%s mode %d" % (sname, dname, mode), K_COPY, mode, 1, SRC, cell(), f))
        for mode in (srcCopy, srcOr, srcXor, transparent):
            t.append(row("%s>%s mode %d fg red bg cream" % (sname, dname, mode), K_COPY, mode, 1, SRC, cell(), f, RED, CREAM))
        t.append(row("%s>%s mode 36 bg black" % (sname, dname), K_COPY, transparent, 1, SRC, cell(), f, BLACK, BLACK))
        # overlapping copies inside the destination, both directions
        x, y = next(it)
        t.append(row("%s>%s overlap down-right" % (dname, dname), K_COPY, srcCopy, 1, R(x, y, 60, 50), R(x + 9, y + 7, 60, 50), (SWIN if dname == "win" else sflag) | dflag))
        x, y = next(it)
        t.append(row("%s>%s overlap up-left" % (dname, dname), K_COPY, srcCopy, 1, R(x + 9, y + 7, 60, 50), R(x, y, 60, 50), (SWIN if dname == "win" else sflag) | dflag))
        x, y = next(it)
        t.append(row("%s>%s overlap xor right" % (dname, dname), K_COPY, srcXor, 1, R(x, y, 60, 50), R(x + 5, y, 60, 50), (SWIN if dname == "win" else sflag) | dflag))
        x, y = next(it)
        t.append(row("%s>%s overlap transparent up" % (dname, dname), K_COPY, transparent, 1, R(x, y + 6, 60, 50), R(x, y, 60, 50), (SWIN if dname == "win" else sflag) | dflag))
        x, y = next(it)
        t.append(row("%s>%s overlap or left" % (dname, dname), K_COPY, srcOr, 1, R(x + 5, y, 60, 50), R(x, y, 60, 50), (SWIN if dname == "win" else sflag) | dflag))
        x, y = next(it)
        t.append(row("%s>%s overlap xor down" % (dname, dname), K_COPY, srcXor, 1, R(x, y, 60, 50), R(x, y + 6, 60, 50), (SWIN if dname == "win" else sflag) | dflag))
        if dname != "win":
            # fills with the offscreen as the port, in the unused part of the source block
            pc = iter([(4 + 82 * i, 120 + 68 * j) for j in range(2) for i in range(3)])
            def pcell():
                x, y = next(pc); return R(x, y, CW, 63)
            t.append(row("%s port paint" % dname, K_PAINT, patCopy, 1, SRC, pcell(), dflag | F_PORT, (0x2222, 0x8888, 0xdddd)))
            t.append(row("%s port paint xor" % dname, K_PAINT, patXor, 1, SRC, pcell(), dflag | F_PORT))
            t.append(row("%s port invert" % dname, K_INVERT, 0, 1, SRC, pcell(), dflag | F_PORT))
            t.append(row("%s port erase" % dname, K_ERASE, 0, 1, SRC, pcell(), dflag | F_PORT, BLACK, (0xdddd, 0x2222, 0x8888)))
            t.append(row("%s port paint xor red" % dname, K_PAINT, patXor, 1, SRC, pcell(), dflag | F_PORT, RED, CREAM))
            t.append(row("%s port paint bic" % dname, K_PAINT, patBic, 1, SRC, pcell(), dflag | F_PORT))
    # window only, below the offscreen-sized area and to its right: clips, fills, depth changes
    extra = [(520 + 98 * i, 4 + 72 * j) for j in range(7) for i in range(2)] + [(4 + 82 * i, 484) for i in range(6)]
    it = iter(extra)
    def cell():
        x, y = next(it); return R(x, y, CW, CH)
    for mode in (srcCopy, srcOr, transparent):
        t.append(row("32>win oval mode %d" % mode, K_COPY, mode, 1, SRC, cell(), F_CLIP))
        t.append(row("32>win rrect mode %d" % mode, K_COPY, mode, 1, SRC, cell(), F_RRCLIP))
    for mode in (srcCopy, srcOr, transparent):
        t.append(row("8>win mode %d" % mode, K_COPY, mode, 1, SRC, cell(), S8))
        t.append(row("16>win mode %d" % mode, K_COPY, mode, 1, SRC, cell(), S16))
    t.append(row("paint", K_PAINT, patCopy, 1, SRC, cell(), 0, (0x2222, 0x8888, 0xdddd)))
    t.append(row("paint xor", K_PAINT, patXor, 1, SRC, cell()))
    t.append(row("invert", K_INVERT, 0, 1, SRC, cell()))
    t.append(row("invert hilite", K_INVERT, hilite, 1, SRC, cell()))
    t.append(row("paint xor red", K_PAINT, patXor, 1, SRC, cell(), 0, RED, CREAM))
    t.append(row("paint oval clip", K_PAINT, patCopy, 1, SRC, cell(), F_CLIP, (0xdddd, 0x2222, 0x8888)))
    t.append(row("32>win x2", K_COPY, srcCopy, 1, R(37, 41, 38, 33), cell()))
    t.append(row("scroll", K_SCROLL, 0, 3, SRC, cell()))
    return t

TOOLBOX = ["InitGraf", "InitFonts", "InitWindows", "InitMenus", "TEInit", "InitDialogs", "InitCursor",
           "NewCWindow", "SetPort", "TickCount", "ExitToShell", "NewGWorld", "GetGWorldPixMap", "LockPixels",
           "GetPixBaseAddr", "GetGWorld", "SetGWorld", "CopyBits", "PaintRect", "InvertRect", "PaintOval",
           "EraseRect", "FrameRect", "ScrollRect", "MoveTo", "LineTo", "RGBForeColor", "RGBBackColor", "PenMode", "PenNormal",
           "NewRgn", "OpenRgn", "CloseRgn", "FrameOval", "FrameRoundRect", "SetClip", "ClipRect", "Microseconds", "Button",
           "ObscureCursor"]

def build(which):
    table = bench_table() if which != "check" else check_table()
    if which == "one":
        table = [(n, r[:4] + struct.pack(">I", ONE_N) + r[8:]) for n, r in table if n == ONE_NAME]
        if len(table) != 1:
            sys.exit("no row named %r; the rows are in QD Bench.bin.names" % ONE_NAME)
    name = b"QD Check" if which == "check" else b"QD Bench"
    p = m.Program(name, b"SRqc" if which == "check" else b"SRqb", [(b"InterfaceLib", 0, 0, TOOLBOX)])
    c, d = p.code, p.data
    qd = d.add(bytes(206))
    bounds = d.add(struct.pack(">4h", *BOUNDS))
    title = d.add(bytes([len(name)]) + name)
    offrect = d.add(struct.pack(">4h", 0, 0, OFF, OFF))
    bigrect = d.add(struct.pack(">4h", -32000, -32000, 32000, 32000))
    winrect = d.add(struct.pack(">4h", 0, 0, H, W))
    black, white = d.add(struct.pack(">3H", *BLACK)), d.add(struct.pack(">3H", *WHITE))
    v_gw = [d.add(bytes(4)) for _ in range(3)]          # 32, 8, 16
    v_port, v_gd = d.add(bytes(4)), d.add(bytes(4))
    t0, t1 = d.add(bytes(8)), d.add(bytes(8))
    info = d.add(bytes(4 + 8 * 5))                      # results; base, row bytes of 32, 8, 16, screen, capture
    v_cap = d.add(bytes(4))
    surf = d.add(bytes(16))                             # portBits of 32, 8, 16, window
    dsurf = d.add(bytes(16))                            # portBits of window, 32, 8, 16
    results = d.add(bytes(4 * (len(table) + 1)))
    tab = d.add(b"".join(r for _, r in table) + struct.pack(">H", 0xffff) + bytes(38))

    # r31 window, r30 table entry, r29 results, r28 counter, r27 scratch offscreen, r24 the region,
    # r23 kind, r22 source bits, r21 destination bits, r20 flags
    c(MFLR_R0, stw(0, 8, 1), stwu(1, -128, 1))
    c(*[stw(r, 128 - 4 * (32 - r), 1) for r in range(20, 32)])
    c.call("InitGraf", addi(3, 2, qd + 202))
    for f in ("InitFonts", "InitWindows", "InitMenus", "TEInit"):
        c.call(f)
    c.call("InitDialogs", li(3, 0))
    c.call("InitCursor")
    c.call("NewCWindow", li(3, 0), addi(4, 2, bounds), addi(5, 2, title), li(6, 1), li(7, 0),
           li(8, -1), li(9, 0), li(10, 0))
    c(mr(31, 3), cmpwi(3, 0)); c.bc(BEQ, "quit")
    c.call("SetPort", mr(3, 31))
    c.call("ObscureCursor")
    c.call("GetGWorld", addi(3, 2, v_port), addi(4, 2, v_gd))
    c.call("NewRgn"); c(mr(24, 3))
    c(addi(9, 31, 2), stw(9, surf + 12, 2), stw(9, dsurf, 2))
    # the screen's pixel map: the window's portPixMap handle is at 2
    c(lwz(9, 2, 31), lwz(9, 0, 9), lwz(10, 0, 9), stw(10, info + 28, 2), lhz(10, 4, 9), andi_(10, 10, 0x3fff), stw(10, info + 32, 2))
    for i, depth in enumerate(DEPTHS):
        reg = 27
        c.call("NewGWorld", addi(3, 2, v_gw[i]), li(4, depth), addi(5, 2, offrect), li(6, 0), li(7, 0), li(8, 0))
        c(cmpwi(3, 0)); c.bc(BNE, "quit")
        c(lwz(reg, v_gw[i], 2))
        c(addi(9, reg, 2), stw(9, surf + 4 * i, 2), stw(9, dsurf + 4 + 4 * i, 2))
        c.call("GetGWorldPixMap", mr(3, reg)); c(mr(28, 3))
        c.call("LockPixels", mr(3, 28))
        c.call("GetPixBaseAddr", mr(3, 28))
        c(mr(7, 3), stw(3, info + 4 + 8 * i, 2))
        # noise over the whole pixel map: rowBytes * OFF bytes, a word at a time
        c(lwz(9, 0, 28), lhz(6, 4, 9), andi_(6, 6, 0x3fff), stw(6, info + 8 + 8 * i, 2), mulli(10, 6, OFF // 4))
        c(*li32(11, SEED[depth]), *li32(12, 1664525), *li32(8, 1013904223))
        c.label("noise%d" % i)
        c(mullw(11, 11, 12), add(11, 11, 8), stw(11, 0, 3), addi(3, 3, 4), addic_(10, 10, -1))
        c.bc(BNE, "noise%d" % i)
        # the bands (r7 base, r6 row bytes)
        for b, (ra, rb, orm, andm) in enumerate(BANDS[depth]):
            c(mulli(3, 6, ra), add(3, 3, 7), mulli(10, 6, (rb - ra)))
            c((21 << 26) | (10 << 21) | (10 << 16) | (30 << 11) | (2 << 6) | (31 << 1))     # srwi r10,r10,2
            c(*li32(11, orm), *li32(12, andm))
            c.label("band%d_%d" % (i, b))
            c(lwz(9, 0, 3), or_(9, 9, 11), and_(9, 9, 12), stw(9, 0, 3), addi(3, 3, 4), addic_(10, 10, -1))
            c.bc(BNE, "band%d_%d" % (i, b))
    # a 32-bit offscreen the size of the window, to keep what the window shows at the end
    c.call("NewGWorld", addi(3, 2, v_cap), li(4, 32), addi(5, 2, winrect), li(6, 0), li(7, 0), li(8, 0))
    c(cmpwi(3, 0)); c.bc(BNE, "quit")
    c(lwz(27, v_cap, 2))
    c.call("GetGWorldPixMap", mr(3, 27)); c(mr(28, 3))
    c.call("LockPixels", mr(3, 28))
    c.call("GetPixBaseAddr", mr(3, 28))
    c(stw(3, info + 36, 2), lwz(9, 0, 28), lhz(6, 4, 9), andi_(6, 6, 0x3fff), stw(6, info + 40, 2))
    c.call("EraseRect", addi(3, 2, winrect))
    c(addi(30, 2, tab), addi(29, 2, results), stw(29, info, 2))

    c.label("entry")
    c(lhz(23, 0, 30), lhz(20, 24, 30))
    c(li(9, 0), ori(9, 9, 0xffff), cmplw(23, 9)); c.bc(BEQ, "done")
    c(andi_(9, 20, 3), slwi(9, 9, 2), add(9, 9, 2), lwz(22, surf, 9))
    c(andi_(9, 20, 12), add(9, 9, 2), lwz(21, dsurf, 9))
    c(andi_(9, 20, F_PORT)); c.bc(BEQ, "noport")
    c.call("SetGWorld", addi(3, 21, -2), li(4, 0))
    c.label("noport")
    c.call("RGBForeColor", addi(3, 30, 26))
    c.call("RGBBackColor", addi(3, 30, 32))
    c(andi_(9, 20, F_CLIP | F_RRCLIP)); c.bc(BEQ, "noclip")
    c.call("OpenRgn")
    c(andi_(9, 20, F_CLIP)); c.bc(BEQ, "rr")
    c.call("FrameOval", addi(3, 30, 16))
    c.bc(ALWAYS, "rgn_made")
    c.label("rr")
    c.call("FrameRoundRect", addi(3, 30, 16), li(4, 16), li(5, 16))
    c.label("rgn_made")
    c.call("CloseRgn", mr(3, 24))
    c.call("SetClip", mr(3, 24))
    c.label("noclip")
    c(cmpwi(23, K_COPY)); c.bc(BEQ, "nopen")
    c(cmpwi(23, K_INVERT)); c.bc(BEQ, "nopen")
    c.call("PenMode", lha(3, 2, 30))
    c.label("nopen")
    c.call("Microseconds", addi(3, 2, t0))
    c(lwz(28, 4, 30))

    c.label("loop")
    for k in range(8):
        c(cmpwi(23, k)); c.bc(BEQ, "k%d" % k)
    c.bc(ALWAYS, "next")
    c.label("k%d" % K_COPY)
    c.call("CopyBits", mr(3, 22), mr(4, 21), addi(5, 30, 8), addi(6, 30, 16), lha(7, 2, 30), li(8, 0))
    c.bc(ALWAYS, "next")
    c.label("k%d" % K_PAINT)
    c.call("PaintRect", addi(3, 30, 16)); c.bc(ALWAYS, "next")
    c.label("k%d" % K_INVERT)
    # with the highlight bit clear (HiliteMode, 0x938, bit 7) when the row's mode is hilite
    c(lha(9, 2, 30), cmpwi(9, hilite)); c.bc(BNE, "inv")
    c(li(9, 0x938), m.lbz(10, 0, 9), andi_(10, 10, 0x7f), m._d(38, 10, 9, 0))      # stb
    c.label("inv")
    c.call("InvertRect", addi(3, 30, 16)); c.bc(ALWAYS, "next")
    c.label("k%d" % K_OVAL)
    c.call("PaintOval", addi(3, 30, 16)); c.bc(ALWAYS, "next")
    c.label("k%d" % K_ERASE)
    c.call("EraseRect", addi(3, 30, 16)); c.bc(ALWAYS, "next")
    c.label("k%d" % K_FRAME)
    c.call("FrameRect", addi(3, 30, 16)); c.bc(ALWAYS, "next")
    c.label("k%d" % K_SCROLL)
    c.call("ScrollRect", addi(3, 30, 16), li(4, 1), li(5, 1), mr(6, 24)); c.bc(ALWAYS, "next")
    c.label("k%d" % K_LINE)
    c.call("MoveTo", lha(3, 18, 30), lha(4, 16, 30))
    c.call("LineTo", lha(3, 22, 30), lha(4, 20, 30))
    c.label("next")
    c(addic_(28, 28, -1)); c.bc(BNE, "loop")

    c.call("Microseconds", addi(3, 2, t1))
    c(lwz(9, t0 + 4, 2), lwz(10, t1 + 4, 2), subf(9, 9, 10), stw(9, 0, 29), addi(29, 29, 4))
    c.call("PenNormal")
    c.call("ClipRect", addi(3, 2, bigrect))
    c(andi_(9, 20, F_PORT)); c.bc(BEQ, "noport2")
    c.call("RGBForeColor", addi(3, 2, black))
    c.call("RGBBackColor", addi(3, 2, white))
    c.call("SetGWorld", lwz(3, v_port, 2), lwz(4, v_gd, 2))
    c.label("noport2")
    c(addi(30, 30, 40)); c.bc(ALWAYS, "entry")

    c.label("done")
    c.call("RGBForeColor", addi(3, 2, black))
    c.call("RGBBackColor", addi(3, 2, white))
    c(lwz(4, v_cap, 2), addi(4, 4, 2))
    c.call("CopyBits", addi(3, 31, 2), addi(5, 2, winrect), addi(6, 2, winrect), li(7, 0), li(8, 0))
    c(li(9, 0xa78), addi(10, 2, info), stw(10, 0, 9), *li32(10, 0x5144424e), stw(10, 4, 9))
    c.call("TickCount"); c(addi(28, 3, 0), *li32(9, 36000), add(28, 28, 9))
    c.label("wait")
    c.call("Button"); c(andi_(3, 3, 0xff)); c.bc(BNE, "quit")
    c.call("TickCount"); c(cmplw(3, 28)); c.bc(BLT, "wait")
    c.label("quit")
    c(li(9, 0xa78), li(10, 0), stw(10, 4, 9))
    c.call("ExitToShell")
    return p, table

if __name__ == "__main__":
    args = sys.argv[1:]
    if not args or args[0] not in ("check", "bench", "one"):
        sys.exit(__doc__)
    which = args.pop(0)
    if which == "one":
        ONE_NAME, ONE_N = args.pop(0), int(args.pop(0))
    p, table = build(which)
    out = args[0] if args else p.name.decode() + ".bin"
    code = p.code.assemble()
    size = struct.pack(">HII", 0x0080, 8 << 20, 8 << 20)   # 32-bit clean; 8 MB partition
    rsrc = m.resource_fork([(b"cfrg", 0, m.cfrg_app(p.name)), (b"SIZE", -1, size)])
    with open(out, "wb") as f:
        f.write(m.macbinary(p.name, p.creator, m.pef(p, code), rsrc))
    # name, iterations, kind, mode, flags, source and destination rectangles, colours
    with open(out + ".names", "w") as f:
        for n, r in table:
            k, mode, it, s0, s1, s2, s3, d0, d1, d2, d3, fl = struct.unpack(">HhI4h4hH", r[:26])
            f.write("%s\t%d\t%d\t%d\t%d\t%d %d %d %d\t%d %d %d %d\t%s\n"
                    % (n, it, k, mode, fl, s0, s1, s2, s3, d0, d1, d2, d3, r[26:38].hex()))
    print("wrote", out, "with", len(code) // 4, "instructions and", len(table), "rows")
