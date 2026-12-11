#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make a small guest program that draws through the guest's OpenGLLibrary.

    mkgltest.py [out.bin] [seconds]

The program opens a 320x240 window at (80, 80) on the guest's screen,
chooses an RGBA double-buffered pixel format, and draws a turning
triangle on a blue clear for SECONDS (20 by default). Then it closes
everything and quits by itself. It imports only InterfaceLib and
OpenGLLibrary, so it runs on Mac OS 8.6 and 9, with Apple's OpenGL or
ours.

What the guest's screen should show while it runs: the window's content
is blue, (0, 64, 128), at its edges, and grey where the triangle's red,
green and blue corners meet at its centre, guest point (240, 200). If a
step fails the program quits at once: GL_LOG shows which.

Output is a MacBinary II application. To run it at start:
    hcopy -m "SheepRazor GL Test.bin" ":System Folder:Startup Items:"
"""

import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from mkgllib import crc16, pad                                  # noqa: E402

NAME = b"SheepRazor GL Test"
CREATOR = b"SRgt"
BOUNDS = (80, 80, 320, 400)            # top, left, bottom, right
AGL_RGBA, AGL_DOUBLEBUFFER, AGL_NONE = 4, 5, 0
GL_COLOR_BUFFER_BIT, GL_TRIANGLES = 0x4000, 4

IMPORTS = [
    # library, its linked (current) and oldest-implementation versions, symbols
    (b"InterfaceLib", 0, 0, ["InitGraf", "InitFonts", "InitWindows", "InitMenus", "TEInit",
                             "InitDialogs", "InitCursor", "NewCWindow", "SetPort",
                             "DisposeWindow", "TickCount", "ExitToShell"]),
    (b"OpenGLLibrary", 1, 0, ["aglChoosePixelFormat", "aglCreateContext", "aglSetDrawable",
                              "aglSetCurrentContext", "aglSwapBuffers", "aglDestroyContext",
                              "aglDestroyPixelFormat", "glClearColor", "glClear",
                              "glLoadIdentity", "glRotatef", "glBegin", "glEnd", "glColor3f",
                              "glVertex2f"]),
]
SYMBOLS = [s for _, _, _, names in IMPORTS for s in names]


# PowerPC instructions
def _d(op, d, a, imm):
    return (op << 26) | (d << 21) | (a << 16) | (imm & 0xffff)


def li(d, v): return _d(14, d, 0, v)
def addi(d, a, v): return _d(14, d, a, v)
def lwz(d, off, a): return _d(32, d, a, off)
def stw(s, off, a): return _d(36, s, a, off)
def stwu(s, off, a): return _d(37, s, a, off)
def lfs(d, off, a): return _d(48, d, a, off)
def stfd(s, off, a): return _d(54, s, a, off)
def cmpwi(a, v): return _d(11, 0, a, v)
def mr(a, s): return (31 << 26) | (s << 21) | (a << 16) | (s << 11) | (444 << 1)
def cmplw(a, b): return (31 << 26) | (a << 16) | (b << 11) | (32 << 1)
def fadds(d, a, b): return (59 << 26) | (d << 21) | (a << 16) | (b << 11) | (21 << 1)
def fmr(d, b): return (63 << 26) | (d << 21) | (b << 11) | (72 << 1)


MFLR_R0, MTCTR_R0, BCTRL = 0x7c0802a6, 0x7c0903a6, 0x4e800421
BEQ, BLT = (12, 2), (12, 0)            # BO, BI of bc


class Data:
    """The data section, addressed from r2: import pointers first, then the rest."""

    def __init__(self):
        self.b = bytearray(4 * len(SYMBOLS))
        self.floats = {}

    def add(self, blob, align=4):
        self.b += bytes(-len(self.b) % align)
        at = len(self.b)
        self.b += blob
        return at

    def float(self, v):
        if v not in self.floats:
            self.floats[v] = self.add(struct.pack(">f", v))
        return self.floats[v]


class Code:
    def __init__(self, data):
        self.words, self.labels, self.data = [], {}, data

    def __call__(self, *words):
        self.words += words

    def label(self, name):
        self.labels[name] = 4 * len(self.words)

    def bc(self, cond, label):
        self.words.append((cond, label, 4 * len(self.words)))

    def call(self, name):
        # Through the import's transition vector, keeping our TOC (r2) across
        self(lwz(12, 4 * SYMBOLS.index(name), 2), lwz(0, 0, 12), stw(2, 20, 1), MTCTR_R0,
             lwz(2, 4, 12), BCTRL, lwz(2, 20, 1))

    def floats(self, *values):
        # Into f1, f2, ...
        for i, v in enumerate(values):
            self(lfs(1 + i, self.data.float(v), 2))

    def assemble(self):
        out = []
        for w in self.words:
            if isinstance(w, tuple):
                (bo, bi), label, at = w
                w = (16 << 26) | (bo << 21) | (bi << 16) | ((self.labels[label] - at) & 0xfffc)
            out.append(w)
        return struct.pack(">%dI" % len(out), *out)


def program(seconds):
    data = Data()
    main_tv = data.add(bytes(8))
    qd = data.add(bytes(206), 4)                         # QDGlobals; thePort is its last field
    bounds = data.add(struct.pack(">4h", *BOUNDS))
    attribs = data.add(struct.pack(">3i", AGL_RGBA, AGL_DOUBLEBUFFER, AGL_NONE))
    title = data.add(bytes([len(NAME)]) + NAME)
    c = Code(data)

    # r31 window, r30 pixel format, r29 context, r28 the tick to stop at, f31 the angle
    c(MFLR_R0, stw(0, 8, 1), stwu(1, -160, 1),
      stw(28, 144, 1), stw(29, 148, 1), stw(30, 152, 1), stw(31, 156, 1), stfd(31, 128, 1))
    c(addi(3, 2, qd + 202)); c.call("InitGraf")
    for f in ("InitFonts", "InitWindows", "InitMenus", "TEInit"):
        c.call(f)
    c(li(3, 0)); c.call("InitDialogs")
    c.call("InitCursor")

    # NewCWindow(nil, &bounds, title, visible, documentProc, in front, no go-away box, 0)
    c(li(3, 0), addi(4, 2, bounds), addi(5, 2, title), li(6, 1), li(7, 0), li(8, -1), li(9, 0),
      li(10, 0))
    c.call("NewCWindow")
    c(mr(31, 3), cmpwi(3, 0)); c.bc(BEQ, "quit")
    c(mr(3, 31)); c.call("SetPort")

    c(li(3, 0), li(4, 0), addi(5, 2, attribs)); c.call("aglChoosePixelFormat")
    c(mr(30, 3), cmpwi(3, 0)); c.bc(BEQ, "close")
    c(mr(3, 30), li(4, 0)); c.call("aglCreateContext")
    c(mr(29, 3), cmpwi(3, 0)); c.bc(BEQ, "free")
    c(mr(3, 29), mr(4, 31)); c.call("aglSetDrawable")
    c(mr(3, 29)); c.call("aglSetCurrentContext")
    c.floats(0.0, 0.25, 0.5, 1.0); c.call("glClearColor")
    c(lfs(31, data.float(0.0), 2))
    c.call("TickCount")
    c(addi(28, 3, 60 * seconds))

    c.label("frame")
    c(li(3, GL_COLOR_BUFFER_BIT)); c.call("glClear")
    c.call("glLoadIdentity")
    c(fmr(1, 31), lfs(2, data.float(0.0), 2), lfs(3, data.float(0.0), 2),
      lfs(4, data.float(1.0), 2))
    c.call("glRotatef")                                  # about z
    c(li(3, GL_TRIANGLES)); c.call("glBegin")
    for colour, (x, y) in (((1.0, 0.0, 0.0), (0.0, 0.7)),          # corners on a circle round
                           ((0.0, 1.0, 0.0), (-0.606, -0.35)),     # the centre, so the centre
                           ((0.0, 0.0, 1.0), (0.606, -0.35))):     # stays grey as it turns
        c.floats(*colour); c.call("glColor3f")
        c.floats(x, y); c.call("glVertex2f")
    c.call("glEnd")
    c(mr(3, 29)); c.call("aglSwapBuffers")
    c(lfs(0, data.float(3.0), 2), fadds(31, 31, 0))
    c.call("TickCount")
    c(cmplw(3, 28)); c.bc(BLT, "frame")

    c(li(3, 0)); c.call("aglSetCurrentContext")
    c(mr(3, 29), li(4, 0)); c.call("aglSetDrawable")
    c(mr(3, 29)); c.call("aglDestroyContext")
    c.label("free")
    c(mr(3, 30)); c.call("aglDestroyPixelFormat")
    c.label("close")
    c(mr(3, 31)); c.call("DisposeWindow")
    c.label("quit")
    c.call("ExitToShell")                                # does not return
    return c.assemble(), bytes(data.b), main_tv


def pef(code, data, main_tv):
    strings = b""
    libs, syms = b"", b""
    first = 0
    for name, current, oldimp, names in IMPORTS:
        libs += struct.pack(">5IBBH", len(strings), oldimp, current, len(names), first, 0, 0, 0)
        strings += name + b"\0"
        first += len(names)
    for s in SYMBOLS:
        syms += struct.pack(">I", (2 << 24) | len(strings))      # class 2: transition vector
        strings += s.encode() + b"\0"
    n = len(SYMBOLS)
    assert n <= 512
    relocs = struct.pack(">2H", 0x4a00 | (n - 1),     # the import pointers, in order
                         0x4600)                      # main's transition vector: code, data
    reloc_hdr = struct.pack(">2H2I", 1, 0, len(relocs) // 2, 0)  # for section 1
    reloc_off = 56 + len(libs) + len(syms) + len(reloc_hdr)
    strings_off = reloc_off + len(pad(relocs, 4))
    hash_off = strings_off + len(pad(strings, 4))
    header = struct.pack(">iIiIiI8I",
                         1, main_tv,                  # main: transition vector in section 1
                         -1, 0, -1, 0,                # no init or term routine
                         len(IMPORTS), n, 1, reloc_off, strings_off, hash_off, 0, 0)
    loader = header + libs + syms + reloc_hdr + pad(relocs, 4) + pad(strings, 4) + bytes(4)

    data = bytearray(data)
    struct.pack_into(">2I", data, main_tv, 0, 0)      # code offset 0; r2 = the data section
    sections = [(0, 4, code), (1, 1, bytes(data)), (4, 4, loader)]
    offset = 40 + 28 * len(sections)
    heads, body = b"", b""
    for kind, share, content in sections:
        body += bytes(-(offset + len(body)) % 16)    # each section on 16 bytes in the file
        size = 0 if kind == 4 else len(content)
        heads += struct.pack(">iIIIII4B", -1, 0, size, size, len(content),
                             offset + len(body), kind, share, 4, 0)
        body += content
    container = struct.pack(">4s4s4s5I2HI", b"Joy!", b"peff", b"pwpc", 1, 0, 0, 0, 0,
                            len(sections), 2, 0)
    return container + heads + body


def resource_fork(resources):
    # resources: (type, id, body), one of each type
    data, refs, types = b"", b"", b""
    tl = 2 + 8 * len(resources)
    for i, (rtype, rid, body) in enumerate(resources):
        types += struct.pack(">4sHH", rtype, 0, tl + 12 * i)
        refs += struct.pack(">hHI", rid, 0xffff, len(data)) + bytes(4)
        data += struct.pack(">I", len(body)) + body
    type_list = struct.pack(">H", len(resources) - 1) + types + refs
    map_len = 28 + len(type_list)
    head = struct.pack(">4I", 256, 256 + len(data), len(data), map_len)
    rmap = head + bytes(8) + struct.pack(">2H", 28, map_len) + type_list
    return head + bytes(240) + data + rmap


def cfrg_app():
    # One member: a PowerPC application, the whole data fork
    head = struct.pack(">4sHBBIIIHBBIIIHH", b"pwpc", 0, 0, 0, 0, 0, 0, 0,
                       1, 1, 0, 0, 0, 0, 0)          # usage 1: application; where 1: data fork
    member = head + struct.pack(">H", 0) + bytes([len(NAME)]) + NAME
    member = pad(member, 4)
    member = member[:40] + struct.pack(">H", len(member)) + member[42:]
    return struct.pack(">8I", 0, 0, 1, 0, 0, 0, 0, 1) + member


def macbinary(data, rsrc):
    h = bytearray(128)
    h[1] = len(NAME); h[2:2 + len(NAME)] = NAME
    h[65:69] = b"APPL"; h[69:73] = CREATOR
    struct.pack_into(">II", h, 83, len(data), len(rsrc))
    h[122] = 129; h[123] = 129
    struct.pack_into(">H", h, 124, crc16(bytes(h[:124])))
    return bytes(h) + pad(data, 128) + pad(rsrc, 128)


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "SheepRazor GL Test.bin"
    seconds = int(sys.argv[2]) if len(sys.argv) > 2 else 20
    assert 1 <= seconds <= 500
    code, data, main_tv = program(seconds)
    size = struct.pack(">HII", 0x0080, 1 << 20, 1 << 20)   # 32-bit clean; 1 MB partition
    with open(out, "wb") as f:
        f.write(macbinary(pef(code, data, main_tv), resource_fork([(b"cfrg", 0, cfrg_app()),
                                                                   (b"SIZE", -1, size)])))
    print("wrote", out, "with", len(code) // 4, "instructions")
