#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make small guest programs that draw through the guest's OpenGLLibrary.

    mkgltest.py [--glu | --aux | --overlay | --once | --still | --stop |
                 --paint | --dispose | --swaprect | --bufferrect]
                [out.bin] [seconds]

Each program opens a 320x240 window at (80, 80) on the guest's screen,
draws for SECONDS (20 by default), then closes everything and quits by
itself. If a step fails it quits at once: GL_LOG shows which.

The plain test draws a turning triangle on a blue clear. It imports only
InterfaceLib and OpenGLLibrary, so it runs on Mac OS 8.6 and 9, with
Apple's OpenGL or ours. While it runs, the window's content is blue,
(0, 64, 128), at its edges, and grey where the triangle's red, green and
blue corners meet at its centre, guest point (240, 200).

The GLU test (--glu) also imports Apple's OpenGLUtility, so install it only
where that library is. It calls gluErrorString, gluNewQuadric,
gluBuild2DMipmaps, gluPerspective and gluLookAt, then draws a turning
sphere (gluSphere) with a red and yellow checked texture, on the same blue.
The sphere's outline is a circle of about 70 pixels' radius round guest
point (240, 200); points 100 pixels left and right of that stay blue.
Before each stage it calls glClearStencil(1), (2) and so on, and before
quitting on a failed check glClearStencil(100 + the stage), so that GL_LOG
shows how far it went. It also logs what gluErrorString returned, with
glClearStencil(address) and glClearStencil(first character), and
gluBuild2DMipmaps's result.

The auxiliary buffer test (--aux, "SheepRazor GL Aux") asks for a pixel
format with four auxiliary buffers and clears GL_AUX0 to GL_AUX3 to red,
green, blue and yellow. It copies the bottom left quarter of buffer 1 into
buffer 0 with glCopyPixels. Then, each frame, it clears the back buffer to
the blue of the plain test, copies an 80 by 60 piece of each auxiliary
buffer into it side by side (from (120, 90) of each, so that buffer 0's
piece has the corner that came from buffer 1), reads one pixel of buffer 3
back with glReadPixels and, if that is yellow, clears the bottom 40 rows of
the back buffer to white; then it swaps. While it runs the window shows,
at guest points: (140, 155) red and (100, 185) green (buffer 0's piece and
its corner), (200, 170) green, (280, 170) blue, (360, 170) yellow (buffers
1 to 3), (240, 300) white (the pixel read back was yellow), and the blue
(0, 64, 128) elsewhere, as at (240, 100). It runs with Apple's OpenGL or
ours.

Variants of the plain test check how a swap's picture reaches the window
when the swap does not wait for it. The black rectangle below is at window
rows 10 to 50 and columns 10 to 90 (guest points (90, 90) to (170, 130)).
- --overlay ("SheepRazor GL Overlay") paints the black rectangle with
  QuickDraw after each swap. Drawn after the swap, it stays over the
  picture.
- --once ("SheepRazor GL Once") paints the black rectangle once, after
  the first swap 3 seconds in, and draws on: the next frame covers it.
  Its swaps should wait for a while after that, and GL_LOG should count
  one return to waiting and one stop.
- --still ("SheepRazor GL Still") draws one frame, swaps, and then makes
  no further call into the library until it quits: the triangle shows
  all the same.
The last three draw for SECONDS, then do one thing more and make no call
into the library for 8 seconds:
- --stop ("SheepRazor GL Stop") draws a last frame on red, without the
  triangle: the window turns red.
- --paint ("SheepRazor GL Paint") paints the black rectangle once, after
  the last swap: it stays over the last frame, as with GL_SWAP_WAIT=1.
- --dispose ("SheepRazor GL Dispose") closes its window, and calls
  aglSetDrawable when the 8 seconds are up: the last picture must not
  appear on what was behind the window.

Two variants set an AGL rectangle of x 40, y 30, 120 wide and 90 high,
counted from the window's bottom left: window columns 40 to 159 and rows
120 to 209 (guest points (120, 200) to (240, 290)). They run with Apple's
OpenGL too, which shows the same.
- --swaprect ("SheepRazor GL Swap Rect") swaps one red frame, then
  enables AGL_SWAP_RECT: the window stays red, and that part of the
  turning triangle's picture shows in the rectangle.
- --bufferrect ("SheepRazor GL Buffer Rect") enables AGL_BUFFER_RECT:
  only the rectangle is drawn, blue, and the rest of the window stays as
  the system left it. The viewport is still the window's 320 by 240 from
  the rectangle's bottom left, so a corner of the triangle passes through
  the rectangle's top right.

Output is a MacBinary II application. To run it at start:
    hcopy -m "SheepRazor GL Test.bin" ":System Folder:Startup Items:"
"""

import os
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "common"))
import macfile      # noqa: E402  (PEF container, resource fork, MacBinary)

BOUNDS = (80, 80, 320, 400)            # top, left, bottom, right
AGL_NONE, AGL_RGBA, AGL_DOUBLEBUFFER, AGL_DEPTH_SIZE = 0, 4, 5, 12
GL_TRIANGLES, GL_COLOR_BUFFER_BIT, GL_DEPTH_BUFFER_BIT = 4, 0x4000, 0x100
GL_INVALID_ENUM, GL_DEPTH_TEST, GL_TEXTURE_2D = 0x500, 0xb71, 0xde1
GL_UNSIGNED_BYTE, GL_RGB = 0x1401, 0x1907
GL_MODELVIEW, GL_PROJECTION, GL_TEXTURE = 0x1700, 0x1701, 0x1702
GL_LINEAR, GL_LINEAR_MIPMAP_LINEAR = 0x2601, 0x2703
GL_TEXTURE_MAG_FILTER, GL_TEXTURE_MIN_FILTER = 0x2800, 0x2801

TOOLBOX = ["InitGraf", "InitFonts", "InitWindows", "InitMenus", "TEInit", "InitDialogs",
           "InitCursor", "NewCWindow", "SetPort", "DisposeWindow", "TickCount", "ExitToShell"]
AGL = ["aglChoosePixelFormat", "aglCreateContext", "aglSetDrawable", "aglSetCurrentContext",
       "aglSwapBuffers", "aglDestroyContext", "aglDestroyPixelFormat"]


# PowerPC instructions
def _d(op, d, a, imm):
    return (op << 26) | (d << 21) | (a << 16) | (imm & 0xffff)


def li(d, v): return _d(14, d, 0, v)
def addi(d, a, v): return _d(14, d, a, v)
def lwz(d, off, a): return _d(32, d, a, off)
def lbz(d, off, a): return _d(34, d, a, off)
def stw(s, off, a): return _d(36, s, a, off)
def stwu(s, off, a): return _d(37, s, a, off)
def lfs(d, off, a): return _d(48, d, a, off)
def lfd(d, off, a): return _d(50, d, a, off)
def stfd(s, off, a): return _d(54, s, a, off)
def cmpwi(a, v): return _d(11, 0, a, v)
def mr(a, s): return (31 << 26) | (s << 21) | (a << 16) | (s << 11) | (444 << 1)
def cmplw(a, b): return (31 << 26) | (a << 16) | (b << 11) | (32 << 1)
def fadds(d, a, b): return (59 << 26) | (d << 21) | (a << 16) | (b << 11) | (21 << 1)
def fmr(d, b): return (63 << 26) | (d << 21) | (b << 11) | (72 << 1)


MFLR_R0, MTCTR_R0, BCTRL = 0x7c0802a6, 0x7c0903a6, 0x4e800421
BEQ, BNE, BLT, ALWAYS = (12, 2), (4, 2), (12, 0), (20, 0)      # BO, BI of bc


class Data:
    """The data section, addressed from r2: import pointers first, then the rest."""

    def __init__(self, symbols):
        self.symbols = symbols
        self.b = bytearray(4 * len(symbols))
        self.consts = {}

    def add(self, blob, align=4):
        self.b += bytes(-len(self.b) % align)
        at = len(self.b)
        self.b += blob
        assert len(self.b) < 0x8000            # within reach of a 16-bit offset from r2
        return at

    def const(self, fmt, v):
        if (fmt, v) not in self.consts:
            self.consts[fmt, v] = self.add(struct.pack(fmt, v), struct.calcsize(fmt))
        return self.consts[fmt, v]


class Code:
    def __init__(self, data):
        self.words, self.labels, self.data = [], {}, data

    def __call__(self, *words):
        self.words += words

    def label(self, name):
        self.labels[name] = 4 * len(self.words)

    def bc(self, cond, label):
        self.words.append((cond, label, 4 * len(self.words)))

    def call(self, name, *words):
        # The words first (arguments), then through the import's transition
        # vector, keeping our TOC (r2) across
        self(*words)
        self(lwz(12, 4 * self.data.symbols.index(name), 2), lwz(0, 0, 12), stw(2, 20, 1),
             MTCTR_R0, lwz(2, 4, 12), BCTRL, lwz(2, 20, 1))

    def floats(self, *values):
        # Into f1, f2, ...
        for i, v in enumerate(values):
            self(lfs(1 + i, self.data.const(">f", v), 2))

    def doubles(self, *values):
        for i, v in enumerate(values):
            self(lfd(1 + i, self.data.const(">d", v), 2))

    def assemble(self):
        out = []
        for w in self.words:
            if isinstance(w, tuple):
                (bo, bi), label, at = w
                w = (16 << 26) | (bo << 21) | (bi << 16) | ((self.labels[label] - at) & 0xfffc)
            out.append(w)
        return struct.pack(">%dI" % len(out), *out)


def symbols(imports):
    return [s for _, _, _, names in imports for s in names]


def start(c, attribs, regs):
    """Prologue, the Toolbox, the window (r31) and an AGL context (r29, its
    pixel format r30) made current; branches to "close" or "free" on failure.
    REGS: the first of the non-volatile registers to keep (up to r31)."""
    data = c.data
    qd = data.add(bytes(206))                            # QDGlobals; thePort is its last field
    bounds = data.add(struct.pack(">4h", *BOUNDS))
    attribs = data.add(struct.pack(">%di" % len(attribs), *attribs))
    title = data.add(bytes([len(c.name)]) + c.name)
    # 160 bytes: the linkage area and 72 of parameters (nine doubles), the
    # general registers from 160 - 4 * (32 - REGS), f31 at 128
    c(MFLR_R0, stw(0, 8, 1), stwu(1, -160, 1))
    c(*[stw(r, 160 - 4 * (32 - r), 1) for r in range(regs, 32)])
    c(stfd(31, 128, 1))
    c.call("InitGraf", addi(3, 2, qd + 202))
    for f in ("InitFonts", "InitWindows", "InitMenus", "TEInit"):
        c.call(f)
    c.call("InitDialogs", li(3, 0))
    c.call("InitCursor")
    # NewCWindow(nil, &bounds, title, visible, documentProc, in front, no go-away box, 0)
    c.call("NewCWindow", li(3, 0), addi(4, 2, bounds), addi(5, 2, title), li(6, 1), li(7, 0),
           li(8, -1), li(9, 0), li(10, 0))
    c(mr(31, 3), cmpwi(3, 0)); c.bc(BEQ, "quit")
    c.call("SetPort", mr(3, 31))
    c.call("aglChoosePixelFormat", li(3, 0), li(4, 0), addi(5, 2, attribs))
    c(mr(30, 3), cmpwi(3, 0)); c.bc(BEQ, "close")
    c.call("aglCreateContext", mr(3, 30), li(4, 0))
    c(mr(29, 3), cmpwi(3, 0)); c.bc(BEQ, "free")
    c.call("aglSetDrawable", mr(3, 29), mr(4, 31))
    c.call("aglSetCurrentContext", mr(3, 29))


def finish(c, window=True):
    """Labels "end" (context current), "free" and "close": tear down and quit.
    WINDOW false: the window has gone already."""
    c.label("end")
    c.call("aglSetCurrentContext", li(3, 0))
    c.call("aglSetDrawable", mr(3, 29), li(4, 0))
    c.call("aglDestroyContext", mr(3, 29))
    c.label("free")
    c.call("aglDestroyPixelFormat", mr(3, 30))
    c.label("close")
    if window:
        c.call("DisposeWindow", mr(3, 31))
    c.label("quit")
    c.call("ExitToShell")                                # does not return


class Program:
    def __init__(self, name, creator, imports):
        self.name, self.creator, self.imports = name, creator, imports
        self.data = Data(symbols(imports))
        self.main_tv = self.data.add(bytes(8))
        self.code = Code(self.data)
        self.code.name = name


VARIANTS = {                           # name, creator
    None: (b"SheepRazor GL Test", b"SRgt"),
    "overlay": (b"SheepRazor GL Overlay", b"SRgo"),
    "still": (b"SheepRazor GL Still", b"SRgs"),
    "stop": (b"SheepRazor GL Stop", b"SRgp"),
    "paint": (b"SheepRazor GL Paint", b"SRgq"),
    "dispose": (b"SheepRazor GL Dispose", b"SRgd"),
    "once": (b"SheepRazor GL Once", b"SRg1"),
    "swaprect": (b"SheepRazor GL Swap Rect", b"SRgw"),
    "bufferrect": (b"SheepRazor GL Buffer Rect", b"SRgb"),
}
RECT = (40, 30, 120, 90)               # x, y, width, height of --swaprect and --bufferrect
AGL_SWAP_RECT, AGL_BUFFER_RECT = 200, 202
ONCE = 3                               # seconds into drawing that --once paints at
IDLE = 8                               # seconds the last three wait after drawing


def triangle(seconds, variant=None):
    name, creator = VARIANTS[variant]
    toolbox = TOOLBOX + ["PaintRect"] if variant in ("overlay", "paint", "once") else TOOLBOX
    agl = AGL + ["aglSetInteger", "aglEnable", "aglUpdateContext"] if variant in ("swaprect", "bufferrect") else AGL
    p = Program(name, creator, [
        # library, its linked (current) and oldest-implementation versions, symbols
        (b"InterfaceLib", 0, 0, toolbox),
        (b"OpenGLLibrary", 1, 0, agl + ["glClearColor", "glClear", "glLoadIdentity",
                                        "glRotatef", "glBegin", "glEnd", "glColor3f",
                                        "glVertex2f"]),
    ])
    c, data = p.code, p.data
    black = data.add(struct.pack(">4h", 10, 10, 50, 90))
    # r31 window, r30 pixel format, r29 context, r28 the tick to stop drawing
    # at, r27 the tick to quit at, r26 (--once) the tick to paint at or 0
    # once painted, f31 the angle
    start(c, (AGL_RGBA, AGL_DOUBLEBUFFER, AGL_NONE), 26)
    if variant == "swaprect":
        # A whole red frame first, then only the rectangle is swapped
        rect = data.add(struct.pack(">4i", *RECT))
        c.floats(1.0, 0.0, 0.0, 1.0); c.call("glClearColor")
        c.call("glClear", li(3, GL_COLOR_BUFFER_BIT))
        c.call("aglSwapBuffers", mr(3, 29))
        c.call("aglSetInteger", mr(3, 29), li(4, AGL_SWAP_RECT), addi(5, 2, rect))
        c.call("aglEnable", mr(3, 29), li(4, AGL_SWAP_RECT))
    elif variant == "bufferrect":
        # The drawable is the rectangle of the window, not all of it
        rect = data.add(struct.pack(">4i", *RECT))
        c.call("aglSetInteger", mr(3, 29), li(4, AGL_BUFFER_RECT), addi(5, 2, rect))
        c.call("aglEnable", mr(3, 29), li(4, AGL_BUFFER_RECT))
        c.call("aglUpdateContext", mr(3, 29))
    c.floats(0.0, 0.25, 0.5, 1.0); c.call("glClearColor")
    c(lfs(31, data.const(">f", 0.0), 2))
    c.call("TickCount")
    c(addi(28, 3, 60 * seconds), addi(27, 3, 60 * (seconds + IDLE)), addi(26, 3, 60 * ONCE))

    c.label("frame")
    c.call("glClear", li(3, GL_COLOR_BUFFER_BIT))
    c.call("glLoadIdentity")
    c(fmr(1, 31), *[lfs(2 + i, data.const(">f", v), 2) for i, v in enumerate((0.0, 0.0, 1.0))])
    c.call("glRotatef")                                  # about z
    c.call("glBegin", li(3, GL_TRIANGLES))
    for colour, (x, y) in (((1.0, 0.0, 0.0), (0.0, 0.7)),          # corners on a circle round
                           ((0.0, 1.0, 0.0), (-0.606, -0.35)),     # the centre, so the centre
                           ((0.0, 0.0, 1.0), (0.606, -0.35))):     # stays grey as it turns
        c.floats(*colour); c.call("glColor3f")
        c.floats(x, y); c.call("glVertex2f")
    c.call("glEnd")
    c.call("aglSwapBuffers", mr(3, 29))
    if variant == "overlay":
        c.call("PaintRect", addi(3, 2, black))
    elif variant == "once":
        c(cmpwi(26, 0)); c.bc(BEQ, "painted")
        c.call("TickCount")
        c(cmplw(3, 26)); c.bc(BLT, "painted")
        c.call("PaintRect", addi(3, 2, black))
        c(li(26, 0))
        c.label("painted")
    c(lfs(0, data.const(">f", 3.0), 2), fadds(31, 31, 0))
    if variant == "still":
        c.label("wait")
        c.call("TickCount")
        c(cmplw(3, 28)); c.bc(BLT, "wait")
        finish(c)
        return p
    c.call("TickCount")
    c(cmplw(3, 28)); c.bc(BLT, "frame")
    if variant == "stop":
        # One last frame on red, then no call until it quits
        c.floats(1.0, 0.0, 0.0, 1.0); c.call("glClearColor")
        c.call("glClear", li(3, GL_COLOR_BUFFER_BIT))
        c.call("aglSwapBuffers", mr(3, 29))
    elif variant == "paint":
        c.call("PaintRect", addi(3, 2, black))
    elif variant == "dispose":
        # The window goes, VBLs come, then a call: the last picture must not
        # land on what was behind the window
        c.call("DisposeWindow", mr(3, 31))
    if variant in ("stop", "paint", "dispose"):
        c.label("wait")
        c.call("TickCount")
        c(cmplw(3, 27)); c.bc(BLT, "wait")
    if variant == "dispose":
        c.call("aglSetDrawable", mr(3, 29), li(4, 0))
    finish(c, window=variant != "dispose")
    return p


def checker(size, square):
    out = bytearray()
    for y in range(size):
        for x in range(size):
            out += b"\xff\x00\x00" if (x // square + y // square) % 2 else b"\xff\xff\x00"
    return bytes(out)


def glu(seconds):
    p = Program(b"SheepRazor GLU Test", b"SRgu", [
        (b"InterfaceLib", 0, 0, TOOLBOX),
        (b"OpenGLLibrary", 1, 0, AGL + ["glClearColor", "glClear", "glClearStencil", "glEnable",
                                        "glMatrixMode", "glLoadIdentity", "glScalef",
                                        "glRotatef", "glPushMatrix", "glPopMatrix",
                                        "glTexParameteri"]),
        (b"OpenGLUtility", 1, 0, ["gluErrorString", "gluNewQuadric", "gluQuadricTexture",
                                  "gluBuild2DMipmaps", "gluPerspective", "gluLookAt",
                                  "gluSphere", "gluDeleteQuadric"]),
    ])
    c, data = p.code, p.data
    texture = data.add(checker(64, 8))

    def stage(n):
        c.call("glClearStencil", li(3, n))

    # r31 window, r30 pixel format, r29 context, r28 the tick to stop at,
    # r27 the quadric, f31 the angle
    start(c, (AGL_RGBA, AGL_DOUBLEBUFFER, AGL_DEPTH_SIZE, 16, AGL_NONE), 27)
    c(li(27, 0))

    stage(1)                                             # gluErrorString: "invalid enumerant"
    c.call("gluErrorString", li(3, GL_INVALID_ENUM))
    c(mr(28, 3))
    c.call("glClearStencil", mr(3, 28))
    c(cmpwi(28, 0)); c.bc(BEQ, "fail1")
    c.call("glClearStencil", lbz(3, 0, 28))
    c(lbz(3, 0, 28), cmpwi(3, ord("i"))); c.bc(BNE, "fail1")

    stage(2)                                             # a quadric, textured
    c.call("gluNewQuadric")
    c(mr(27, 3), cmpwi(3, 0)); c.bc(BEQ, "fail2")
    c.call("gluQuadricTexture", mr(3, 27), li(4, 1))

    stage(3)                                             # mipmaps of a 64x64 checker
    c.call("gluBuild2DMipmaps", li(3, GL_TEXTURE_2D), li(4, 3), li(5, 64), li(6, 64),
           li(7, GL_RGB), li(8, GL_UNSIGNED_BYTE), addi(9, 2, texture))
    c(mr(28, 3))
    c.call("glClearStencil", mr(3, 28))
    c(cmpwi(28, 0)); c.bc(BNE, "fail3")
    c.call("glTexParameteri", li(3, GL_TEXTURE_2D), li(4, GL_TEXTURE_MIN_FILTER),
           li(5, GL_LINEAR_MIPMAP_LINEAR))
    c.call("glTexParameteri", li(3, GL_TEXTURE_2D), li(4, GL_TEXTURE_MAG_FILTER),
           li(5, GL_LINEAR))
    c.call("glEnable", li(3, GL_TEXTURE_2D))
    c.call("glEnable", li(3, GL_DEPTH_TEST))
    c.call("glMatrixMode", li(3, GL_TEXTURE))            # repeat it, so the smaller levels show
    c.call("glLoadIdentity")
    c.floats(8.0, 4.0, 1.0); c.call("glScalef")

    stage(4)                                             # gluPerspective: glFrustum
    c.call("glMatrixMode", li(3, GL_PROJECTION))
    c.call("glLoadIdentity")
    c.doubles(45.0, 4.0 / 3.0, 1.0, 10.0); c.call("gluPerspective")

    stage(5)                                             # gluLookAt: glMultMatrixd, glTranslated
    c.call("glMatrixMode", li(3, GL_MODELVIEW))
    c.call("glLoadIdentity")
    c.doubles(0.0, 1.5, 4.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0); c.call("gluLookAt")

    stage(6)                                             # drawing
    c.floats(0.0, 0.25, 0.5, 1.0); c.call("glClearColor")
    c(lfs(31, data.const(">f", 0.0), 2))
    c.call("TickCount")
    c(addi(28, 3, 60 * seconds))

    c.label("frame")
    c.call("glClear", li(3, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT))
    c.call("glPushMatrix")
    c(fmr(1, 31), *[lfs(2 + i, data.const(">f", v), 2) for i, v in enumerate((0.0, 1.0, 0.0))])
    c.call("glRotatef")                                  # about y
    # gluSphere(quadric, radius, slices, stacks): the double takes r4 and r5's words
    c.doubles(1.0); c.call("gluSphere", mr(3, 27), li(6, 24), li(7, 16))
    c.call("glPopMatrix")
    c.call("aglSwapBuffers", mr(3, 29))
    c(lfs(0, data.const(">f", 3.0), 2), fadds(31, 31, 0))
    c.call("TickCount")
    c(cmplw(3, 28)); c.bc(BLT, "frame")
    c.bc(ALWAYS, "done")

    for n in (1, 2, 3):
        c.label("fail%d" % n)
        stage(100 + n)
        c.bc(ALWAYS, "done")
    c.label("done")
    c(cmpwi(27, 0)); c.bc(BEQ, "end")
    c.call("gluDeleteQuadric", mr(3, 27))
    finish(c)
    return p


GL_AUX0, GL_BACK, GL_COLOR, GL_SCISSOR_TEST, AGL_AUX_BUFFERS = 0x409, 0x405, 0x1800, 0xc11, 7


def aux(seconds):
    p = Program(b"SheepRazor GL Aux", b"SRga", [
        (b"InterfaceLib", 0, 0, TOOLBOX),
        (b"OpenGLLibrary", 1, 0, AGL + ["glClearColor", "glClear", "glDrawBuffer", "glReadBuffer",
                                        "glRasterPos2f", "glCopyPixels", "glReadPixels", "glEnable",
                                        "glDisable", "glScissor"]),
    ])
    c, data = p.code, p.data
    pixel = data.add(bytes(4))
    colours = ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0), (1.0, 1.0, 0.0))
    # r31 window, r30 pixel format, r29 context, r28 the tick to stop at
    start(c, (AGL_RGBA, AGL_DOUBLEBUFFER, AGL_AUX_BUFFERS, 4, AGL_NONE), 26)
    for i, (r, g, b) in enumerate(colours):
        c.call("glDrawBuffer", li(3, GL_AUX0 + i))
        c.floats(r, g, b, 1.0); c.call("glClearColor")
        c.call("glClear", li(3, GL_COLOR_BUFFER_BIT))
    # The bottom left quarter of buffer 1 into buffer 0
    c.call("glReadBuffer", li(3, GL_AUX0 + 1))
    c.call("glDrawBuffer", li(3, GL_AUX0))
    c.floats(-1.0, -1.0); c.call("glRasterPos2f")
    c.call("glCopyPixels", li(3, 0), li(4, 0), li(5, 160), li(6, 120), li(7, GL_COLOR))
    c.call("glDrawBuffer", li(3, GL_BACK))
    c.call("TickCount")
    c(addi(28, 3, 60 * seconds))

    c.label("frame")
    c.floats(0.0, 0.25, 0.5, 1.0); c.call("glClearColor")
    c.call("glClear", li(3, GL_COLOR_BUFFER_BIT))
    for i in range(4):
        c.call("glReadBuffer", li(3, GL_AUX0 + i))
        c.floats(-1.0 + 0.5 * i, 0.0); c.call("glRasterPos2f")
        c.call("glCopyPixels", li(3, 120), li(4, 90), li(5, 80), li(6, 60), li(7, GL_COLOR))
    # Buffer 3 is still the read buffer: one pixel of it, as bytes of red, green and blue
    c.call("glReadPixels", li(3, 10), li(4, 10), li(5, 1), li(6, 1), li(7, GL_RGB), li(8, GL_UNSIGNED_BYTE),
           addi(9, 2, pixel))
    c(lbz(3, pixel, 2), cmpwi(3, 255)); c.bc(BNE, "shown")
    c(lbz(3, pixel + 1, 2), cmpwi(3, 255)); c.bc(BNE, "shown")
    c(lbz(3, pixel + 2, 2), cmpwi(3, 0)); c.bc(BNE, "shown")
    c.call("glEnable", li(3, GL_SCISSOR_TEST))
    c.call("glScissor", li(3, 0), li(4, 0), li(5, 320), li(6, 40))
    c.floats(1.0, 1.0, 1.0, 1.0); c.call("glClearColor")
    c.call("glClear", li(3, GL_COLOR_BUFFER_BIT))
    c.call("glDisable", li(3, GL_SCISSOR_TEST))
    c.label("shown")
    c.call("glReadBuffer", li(3, GL_BACK))
    c.call("aglSwapBuffers", mr(3, 29))
    c.call("TickCount")
    c(cmplw(3, 28)); c.bc(BLT, "frame")
    finish(c)
    return p


def pef(p, code):
    """The code fragment of program p: the import pointers, in order, are the
    start of its data section, and main's transition vector comes after"""
    imports = [macfile.Library(name, [s.encode() for s in names], current=current, old_imp=oldimp)
               for name, current, oldimp, names in p.imports]
    n = len(symbols(p.imports))
    assert p.main_tv == 4 * n
    relocs = macfile.import_relocs(n) + macfile.tvect_relocs(1)
    data = bytearray(p.data.b)
    struct.pack_into(">2I", data, p.main_tv, 0, 0)    # code offset 0; r2 = the data section
    return macfile.container(code, bytes(data), len(data), relocs, imports, [], main=p.main_tv,
                             names_first=True, file_aligned=True)


def application(p, partition, stamp=None):
    """Program p as a MacBinary file, and how many instructions it has.
    partition: its memory partition in bytes. stamp: the file's dates, in
    local seconds since 1904 (macfile.mac_time()); by default, now."""
    code = p.code.assemble()
    rsrc = macfile.resource_fork([
        (b"cfrg", 0, macfile.cfrg(p.name, macfile.CFRG_APPLICATION)),
        (b"SIZE", -1, macfile.size_resource(0x0080, partition, partition)),    # 32-bit clean
    ])
    if stamp is None:
        stamp = macfile.mac_time(time.time())
    return macfile.macbinary(p.name, b"APPL", p.creator, pef(p, code), rsrc, stamp), len(code) // 4


if __name__ == "__main__":
    args = sys.argv[1:]
    make = triangle
    if args and args[0] == "--glu":
        make = glu
        args = args[1:]
    elif args and args[0] == "--aux":
        make = aux
        args = args[1:]
    elif args and args[0][2:] in VARIANTS:
        variant = args[0][2:]
        make = lambda seconds: triangle(seconds, variant)
        args = args[1:]
    seconds = int(args[1]) if len(args) > 1 else 20
    assert 1 <= seconds <= 500
    p = make(seconds)
    out = args[0] if args else p.name.decode() + ".bin"
    binary, count = application(p, 1 << 20)                # 1 MB partition
    with open(out, "wb") as f:
        f.write(binary)
    print("wrote", out, "with", count, "instructions")
