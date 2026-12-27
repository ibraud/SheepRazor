#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make the guest program that times each call of an OpenGLLibrary.

    mkglbench.py [options] [out.bin]     make "SheepRazor GL Bench"
    mkglbench.py --list [options]        print the cases
    mkglbench.py --coverage              check that every call has a case

    --window WxH    the window's content (640x480)
    --budget MS     a case's last batch runs at least this long (100)
    --seconds N     how long the program waits to be read when done (600)
    --only GLOBS    only the cases whose "name variant" matches one of these
    --skip GLOBS    not those (comma lists; a glob without a space is
                    matched against the name alone, with "_" for the
                    spaces of a variant; "cat:fill" is a whole category)

The cases are in glbench_cases.py: for each export of the library one or
more, each with its set-up, the calls that are timed, and a check that
the work was done. The program opens a window at the top left of the
guest's screen and a context as mkgltest.py's programs do, then for each
case:
- makes sure every call the case needs is there (see below), and puts
  the context back into a known state (the "reset" list);
- runs the set-up;
- runs the timed calls N times between two readings of Microseconds, with
  N from 1 up (times 8 while the batch takes under an eighth of the
  budget, then times 2) until one batch takes the budget or more. A case
  that draws ends its batch with glFinish and a glReadPixels of one
  pixel, inside the time, so that a library that only queues its work
  has to do it;
- keeps N and the microseconds of that last batch, a check word (a pixel
  read back after the batch, or a word a call wrote) and glGetError.
Everything is kept in its own memory; the low-memory global ApplScratch
(0x0A78) holds the address of the header, and tools/gl/glbench.py reads
it through the emulator's testctl channel (peek) while the program waits,
as mkglprobe.py does. The header says which case is running, so a case
that hangs can be named.

The program is the same on every branch: it imports every OpenGLLibrary
name weakly, and a case whose calls the library in the guest does not
export is left out at run time (glbench.py prints it as absent). So it
runs with our library of any commit and with Apple's (with "opengl
false"). The argument types of a call come from functions.txt; those of
names that the first table lacked are in EXTRA below.

Before the cases it measures: the smallest step it can see between two
Microseconds readings and what a reading costs; the empty loop (the
loop's own instructions, which glbench.py takes off each case); and a
call through a transition vector to an empty routine of its own (what
crossing into any library costs, for reference).

Output is a MacBinary II application; put it in Startup Items of a disk
copy with hcopy -m, as mkgltest.py says. glbench.py does all of it.
"""

import fnmatch
import os
import struct
import sys
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "common"))
import macfile                                                # noqa: E402
import mkgltest as t                                          # noqa: E402
from mkgltest import li, addi, lwz, lbz, stw, stwu, mr, cmpwi, cmplw, lfs, lfd, BEQ, BNE, BLT  # noqa: E402
import glbench_cases                                          # noqa: E402
from glbench_cases import Big, H, P, I, R, Ld, St, Loop, Tile, Pixel, Word, calls_of     # noqa: E402

VERSION = 1                            # of the program and of the meaning of its cases
APPL_SCRATCH = 0x0a78
MAGIC = b"GLBENCH1"
# The header, in the data section
(H_STAGE, H_HEAP, H_CASE, H_COUNT, H_DIGEST, H_BUDGET, H_WIDTH, H_HEIGHT, H_CLOCK_STEP, H_CLOCK_COST,
 H_QUIT, H_ATTRIBS, H_VERSION) = range(8, 60, 4)
HEADER_SIZE = 64
CLOCK_CALLS = 4096                     # Microseconds readings for the two clock numbers
# The memory from NewPtrClear (r28): words the cases keep, the four strings, a record for each case
SLOTS, STRINGS, STRING_ROOM, RECORDS = 0, 256, 256, 256 + 4 * 256
RECORD = 20                            # N, microseconds, the check word, glGetError, flags
RAN = 1
MAX_N = 1 << 26
ATTRIB_LISTS = (                       # tried in turn: with an auxiliary, a stencil and an accumulation buffer; without the auxiliary one; with a stencil; plain
    (4, 5, 7, 1, 12, 16, 13, 8, 14, 8, 15, 8, 16, 8, 17, 8, 0),
    (4, 5, 12, 16, 13, 8, 14, 8, 15, 8, 16, 8, 17, 8, 0),
    (4, 5, 12, 16, 13, 8, 0),
    (4, 5, 12, 16, 0),
)

# The argument letters of the names that tools/gl/functions.txt had not at
# first (2ab26aba); see functions.txt for what the letters mean
EXTRA = """
glBlendColor ffff
glBlendEquation e
glColorSubTable eiieep
glColorTable eeieep
glColorTableParameterfv eep
glColorTableParameteriv eep
glCompressedTexImage1DARB eieiiip
glCompressedTexImage2DARB eieiiiip
glCompressedTexImage3DARB eieiiiiip
glCompressedTexSubImage1DARB eiiieip
glCompressedTexSubImage2DARB eiiiiieip
glCompressedTexSubImage3DARB eiiiiiiieip
glConvolutionFilter1D eeieep
glConvolutionFilter2D eeiieep
glConvolutionParameterf eef
glConvolutionParameterfv eep
glConvolutionParameteri eei
glConvolutionParameteriv eep
glCopyColorSubTable eiiii
glCopyColorTable eeiii
glCopyConvolutionFilter1D eeiii
glCopyConvolutionFilter2D eeiiii
glCopyTexSubImage3D eiiiiiiii
glCopyTexSubImage3DEXT eiiiiiiii
glDrawRangeElements euuiep
glDrawRangeElementsEXT euuiep
glGetColorTable eeep
glGetColorTableParameterfv eep
glGetColorTableParameteriv eep
glGetCompressedTexImageARB eip
glGetConvolutionFilter eeep
glGetConvolutionParameterfv eep
glGetConvolutionParameteriv eep
glGetHistogram ebeep
glGetHistogramParameterfv eep
glGetHistogramParameteriv eep
glGetMinmax ebeep
glGetMinmaxParameterfv eep
glGetMinmaxParameteriv eep
glGetSeparableFilter eeeppp
glHistogram eieb
glLoadTransposeMatrixdARB p
glLoadTransposeMatrixfARB p
glMinmax eeb
glMultTransposeMatrixdARB p
glMultTransposeMatrixfARB p
glResetHistogram e
glResetMinmax e
glSecondaryColor3bEXT iii
glSecondaryColor3bvEXT p
glSecondaryColor3dEXT ddd
glSecondaryColor3dvEXT p
glSecondaryColor3fEXT fff
glSecondaryColor3fvEXT p
glSecondaryColor3iEXT iii
glSecondaryColor3ivEXT p
glSecondaryColor3sEXT iii
glSecondaryColor3svEXT p
glSecondaryColor3ubEXT uuu
glSecondaryColor3ubvEXT p
glSecondaryColor3uiEXT uuu
glSecondaryColor3uivEXT p
glSecondaryColor3usEXT uuu
glSecondaryColor3usvEXT p
glSecondaryColorPointerEXT ieip
glSeparableFilter2D eeiieepp
glTexImage3D eiiiiiieep
glTexImage3DEXT eiiiiiieep
glTexSubImage3D eiiiiiiieep
glTexSubImage3DEXT eiiiiiiieep
"""
TOOLBOX = ["InitGraf", "InitFonts", "InitWindows", "InitMenus", "TEInit", "InitDialogs", "InitCursor",
           "NewCWindow", "SetPort", "DisposeWindow", "TickCount", "ExitToShell", "NewPtrClear", "Microseconds"]


def table_names(path=None):
    """The names in functions.txt, in its order"""
    with open(path or os.path.join(HERE, "functions.txt")) as f:
        return [line.split()[0] for line in f if line.strip() and not line.startswith("#")]


def signatures(path=None):
    """name: argument letters, of functions.txt and EXTRA"""
    sigs = {}
    for line in EXTRA.split("\n"):
        if line:
            sigs[line.split()[0]] = line.split()[1]
    with open(path or os.path.join(HERE, "functions.txt")) as f:
        for line in f:
            w = line.split()
            if len(w) >= 2 and not line.startswith("#"):
                sigs[w[0]] = w[2] if len(w) > 2 and w[2] != "-" else ""
    return sigs


def select(cases, only, skip):
    def hit(c, globs):
        return any(c.cat == g[4:] if g.startswith("cat:") else fnmatch.fnmatchcase(c.key if " " in g else c.name, g)
                   for g in globs)
    return [c for c in cases if c.cat == "base" or ((not only or hit(c, only)) and not hit(c, skip))]


def digest(cases, width, height, budget):
    text = "%d %d %d %d\n" % (VERSION, width, height, budget)
    text += "".join("%s|%s|%d|%d\n" % (c.key, c.unit, c.per, c.loops()) for c in cases)
    return zlib.crc32(text.encode())


# ------------------------------------------------------------ instructions

def stb(s, off, a): return (38 << 26) | (s << 21) | (a << 16) | (off & 0xffff)
def ori(a, s, v): return (24 << 26) | (s << 21) | (a << 16) | (v & 0xffff)
def addis(d, a, v): return (15 << 26) | (d << 21) | (a << 16) | (v & 0xffff)
def addic_(d, a, v): return (13 << 26) | (d << 21) | (a << 16) | (v & 0xffff)      # addic., sets cr0
def subf(d, a, b): return (31 << 26) | (d << 21) | (a << 16) | (b << 11) | (40 << 1)   # d = b - a
def slwi(a, s, n): return (21 << 26) | (s << 21) | (a << 16) | (n << 11) | ((31 - n) << 1)
def add(d, a, b): return (31 << 26) | (d << 21) | (a << 16) | (b << 11) | (266 << 1)


MTLR_R0, BLR = 0x7c0803a6, 0x4e800020
SKIP_IF_NE, SKIP_IF_EQ, SKIP_IF_LT = 0x40820008, 0x41820008, 0x41800008    # bne, beq, blt over the next word
BGE = (4, 0)


def num(reg, v):
    v &= 0xffffffff
    if v < 0x8000 or v >= 0xffff8000:
        return [li(reg, v & 0xffff)]
    return [addis(reg, 0, v >> 16), ori(reg, reg, v & 0xffff)]


def far(reg, base, off):
    """reg = base + off, for any off"""
    if -0x8000 <= off < 0x8000:
        return [addi(reg, base, off)]
    return [addis(reg, base, (off + 0x8000) >> 16), addi(reg, reg, off & 0xffff)]


class Code(t.Code):
    """mkgltest's, with branches that reach anywhere"""

    def b(self, label, link=False):
        self.words.append(("b", label, 4 * len(self.words), link))

    def assemble(self):
        out = []
        for w in self.words:
            if isinstance(w, tuple) and w[0] == "b":
                _, label, at, link = w
                w = (18 << 26) | ((self.labels[label] - at) & 0x3fffffc) | (1 if link else 0)
            elif isinstance(w, tuple):
                (bo, bi), label, at = w
                assert -0x8000 <= self.labels[label] - at < 0x8000, label
                w = (16 << 26) | (bo << 21) | (bi << 16) | ((self.labels[label] - at) & 0xfffc)
            out.append(w)
        return struct.pack(">%dI" % len(out), *out)


class Builder:
    """The program for a list of cases"""

    BIG_BASE = 0x7ff0                  # the big data starts here in the data section

    def __init__(self, cases, table, budget, seconds):
        self.cases, self.reset, self.prepare = cases, table.reset, table.prepare
        blobs, buffers = table.blobs, table.buffers
        self.width, self.height, self.budget, self.seconds = table.w, table.h, budget, seconds
        self.sigs = signatures()
        used = []
        for c in cases:
            for call in calls_of(c.ops()):
                if call[0] not in used:
                    used.append(call[0])
        for call in self.reset:
            if call[0] not in used:
                used.append(call[0])
        gl = sorted(set(used) | {"glGetString", "glGetError", "glReadPixels", "glFinish"} | set(t.AGL))
        self.program = p = t.Program(b"SheepRazor GL Bench", b"SRgB", [
            (b"InterfaceLib", 0, 0, TOOLBOX),
            (b"OpenGLLibrary", 1, 0, gl),
        ])
        p.code = self.c = Code(p.data)
        p.code.name = p.name
        self.data = p.data
        # After main's transition vector: one for the empty routine, and a word that points to it as an import's does
        self.null_tv = self.data.add(bytes(8))
        self.null_ptr = self.data.add(bytes(4))
        assert self.null_ptr == p.main_tv + 16
        self.small = {}
        self.big, self.big_at = bytearray(), {}
        for key, blob in blobs.items():
            self.big += bytes(-len(self.big) % 8)
            self.big_at[key] = len(self.big)
            self.big += blob
        # The program's memory: the slots, the strings, the records, then the buffers
        at = RECORDS + RECORD * len(cases)
        self.buf_at = {}
        for key, size in buffers.items():
            at += -at % 16
            self.buf_at[key] = at
            at += size
        self.heap_size = at
        self.unique = 0

    # -- calls

    def symbol(self, name):
        return self.null_ptr if name == "null" else 4 * self.data.symbols.index(name)

    def blob(self, b):
        if b not in self.small:
            self.small[b] = self.data.add(b, 8)
        return self.small[b]

    def argument(self, reg, a, loops):
        if isinstance(a, bool):
            return [li(reg, int(a))]
        if isinstance(a, int):
            return num(reg, a)
        if isinstance(a, (bytes, bytearray)):
            return [addi(reg, 2, self.blob(bytes(a)))]
        if isinstance(a, Big):
            return far(reg, 2, self.BIG_BASE + self.big_at[a.key] + a.off)
        if isinstance(a, H):
            return far(reg, 28, self.buf_at[a.key] + a.off)
        if isinstance(a, P):
            ptrs = [p for _, p in loops if p]
            return [addi(reg, ptrs[-1], a.off)]
        if isinstance(a, I):
            return [mr(reg, loops[-1][0])]
        if isinstance(a, R):
            return [mr(reg, a.reg)]
        if isinstance(a, Ld):
            return [lwz(reg, SLOTS + 4 * a.slot, 28)]
        raise TypeError(repr(a))

    def call(self, op, loops=()):
        name, args = op[0], op[1:]
        sig = "" if name == "null" else self.sigs[name]
        assert len(sig) == len(args), (name, sig, args)
        c, words, w, fp = self.c, [], 0, 0
        for kind, a in zip(sig, args):
            if kind in "fd":
                assert isinstance(a, (int, float)) and not isinstance(a, bool), (name, a)
                fp += 1
                at = self.data.const(">f" if kind == "f" else ">d", float(a))
                words.append((lfs if kind == "f" else lfd)(fp, at, 2))
                w += 2 if kind == "d" else 1
                continue
            assert not isinstance(a, float), (name, a)
            words += self.argument(3 + w if w < 8 else 11, a, loops)
            if w >= 8:                 # past the eighth word: on the stack
                words.append(stw(11, 24 + 4 * w, 1))
            w += 1
        assert w <= 16 and fp <= 13, name
        c(*words)
        c(lwz(12, self.symbol(name), 2), lwz(0, 0, 12), stw(2, 20, 1), t.MTCTR_R0, lwz(2, 4, 12), t.BCTRL,
          lwz(2, 20, 1))

    def tile(self, o):
        c = self.c
        assert len(o.seed) % 4 == 0 and o.size % 4 == 0
        c(*self.argument(3, o.dst, ()), addi(4, 2, self.blob(o.seed)), li(5, len(o.seed) // 4), *num(6, o.size // 4))
        c.b("tile", link=True)

    def ops(self, ops, loops=()):
        c = self.c
        for o in ops:
            if isinstance(o, Loop):
                depth = len(loops)
                assert depth < 2
                count, ptr = (24, 22) if depth == 0 else (23, 21)
                if o.ptr:
                    c(*self.argument(ptr, o.ptr[0], loops))
                self.unique += 1
                top = "loop%d" % self.unique
                c(*num(count, o.n))
                c.label(top)
                self.ops(o.ops, loops + ((count, ptr if o.ptr else None),))
                if o.ptr:
                    c(*far(ptr, ptr, o.ptr[1]))
                c(addic_(count, count, -1), SKIP_IF_EQ); c.b(top)
            elif isinstance(o, St):
                c(stw(3, SLOTS + 4 * o.slot, 28))
            elif isinstance(o, Tile):
                self.tile(o)
            else:
                self.call(o, loops)

    def microseconds(self, at):
        self.c.call("Microseconds", addi(3, 1, at))

    def batch(self, k, body, finish):
        """Batches of body until one takes the budget: r26 its turns, r3 its microseconds"""
        c = self.c
        c(li(26, 1))
        c.label("again%d" % k)
        self.microseconds(96)
        c(mr(25, 26))
        c.label("turn%d" % k)
        self.ops(body)
        c(addic_(25, 25, -1), SKIP_IF_EQ); c.b("turn%d" % k)
        if finish:
            self.call(("glFinish",))
            self.call(("glReadPixels", 0, 0, 1, 1, 0x1908, 0x1401, H("pixel")))
        self.microseconds(104)
        c(lwz(4, 100, 1), lwz(3, 108, 1), subf(3, 4, 3))
        c(*num(5, 1000 * self.budget), cmplw(3, 5)); c.bc(BGE, "done%d" % k)
        c(addis(0, 0, MAX_N >> 16), cmplw(26, 0)); c.bc(BGE, "done%d" % k)
        # Times 8 while a batch takes under an eighth of the budget, then times 2
        c(slwi(4, 3, 3), cmplw(4, 5), slwi(26, 26, 1), SKIP_IF_LT); c.b("again%d" % k)
        c(slwi(26, 26, 2)); c.b("again%d" % k)
        c.label("done%d" % k)

    def case(self, k, case):
        c = self.c
        skip = "skip%d" % k
        for name in sorted(set(call[0] for call in calls_of(case.ops()))):
            if name != "null":
                c(lwz(12, self.symbol(name), 2), cmpwi(12, 0), SKIP_IF_NE); c.b(skip)
        c(li(0, k), stw(0, H_CASE, 20))
        c.b("reset", link=True)
        self.ops(case.setup)
        self.batch(k, case.body, case.finish)
        c(stw(26, 0, 27), stw(3, 4, 27))
        self.ops(case.after)
        if isinstance(case.check, Pixel):
            c(*num(3, case.check.x), *num(4, case.check.y), li(5, 1), li(6, 1), *num(7, 0x1908), *num(8, 0x1401),
              addi(9, 27, 8))
            c.call("glReadPixels")
        elif isinstance(case.check, Word):
            at = case.check.at
            if isinstance(at, Ld):
                c(lwz(0, SLOTS + 4 * at.slot, 28))
            else:
                c(*self.argument(3, at, ()), lwz(0, 0, 3))
            c(stw(0, 8, 27))
        c.call("glGetError")
        c(stw(3, 12, 27), li(0, RAN), stw(0, 16, 27))
        c.label(skip)
        c(addi(27, 27, RECORD))

    # -- the whole program

    def build(self):
        c, data = self.c, self.data
        head = data.add(MAGIC + bytes(HEADER_SIZE - len(MAGIC)))
        qd = data.add(bytes(206))                            # QDGlobals; thePort is its last field
        bounds = data.add(struct.pack(">4h", 0, 0, self.height, self.width))
        title = data.add(bytes([len(c.name)]) + c.name)
        lists = [data.add(struct.pack(">%di" % len(a), *a)) for a in ATTRIB_LISTS]

        # r31 window, r30 pixel format, r29 context, r28 the program's memory, r27 the case's record, r26 and
        # r25 a batch's turns, r24 to r21 the loops, r20 the header. A frame of 256 bytes: the linkage area,
        # 72 bytes of arguments, the clock's two readings at 96 and 104. This routine does not return.
        c(t.MFLR_R0, stw(0, 8, 1), stwu(1, -256, 1))
        c(addi(20, 2, head), stw(20, APPL_SCRATCH, 0), li(0, 1), stw(0, H_STAGE, 20))
        c(*num(0, len(self.cases)), stw(0, H_COUNT, 20), *num(0, digest(self.cases, self.width, self.height, self.budget)),
          stw(0, H_DIGEST, 20), *num(0, self.budget), stw(0, H_BUDGET, 20), *num(0, self.width), stw(0, H_WIDTH, 20),
          *num(0, self.height), stw(0, H_HEIGHT, 20), li(0, VERSION), stw(0, H_VERSION, 20), li(0, -1), stw(0, H_CASE, 20))
        c.call("InitGraf", addi(3, 2, qd + 202))
        for f in ("InitFonts", "InitWindows", "InitMenus", "TEInit"):
            c.call(f)
        c.call("InitDialogs", li(3, 0))
        c.call("InitCursor")
        c.call("NewPtrClear", *num(3, self.heap_size))
        c(mr(28, 3), cmpwi(3, 0), SKIP_IF_NE); c.b("quit")
        c(stw(28, H_HEAP, 20))
        # NewCWindow(nil, &bounds, title, visible, plainDBox, in front, no go-away box, 0)
        c.call("NewCWindow", li(3, 0), addi(4, 2, bounds), addi(5, 2, title), li(6, 1), li(7, 2),
               li(8, -1), li(9, 0), li(10, 0))
        c(mr(31, 3), cmpwi(3, 0), SKIP_IF_NE); c.b("quit")
        c.call("SetPort", mr(3, 31))
        c(lwz(12, self.symbol("aglChoosePixelFormat"), 2), cmpwi(12, 0), SKIP_IF_NE); c.b("close")
        for i, at in enumerate(lists):
            c(li(0, i + 1), stw(0, H_ATTRIBS, 20))
            c.call("aglChoosePixelFormat", li(3, 0), li(4, 0), addi(5, 2, at))
            c(mr(30, 3), cmpwi(3, 0)); c.bc(BNE, "chosen")
        c.b("close")
        c.label("chosen")
        c.call("aglCreateContext", mr(3, 30), li(4, 0))
        c(mr(29, 3), cmpwi(3, 0), SKIP_IF_NE); c.b("free")
        c.call("aglSetDrawable", mr(3, 29), mr(4, 31))
        c.call("aglSetCurrentContext", mr(3, 29))
        c(li(0, 2), stw(0, H_STAGE, 20))

        for i in range(4):                                   # the strings
            c.call("glGetString", li(3, 0x1f00 + i))
            c(cmpwi(3, 0)); c.bc(BEQ, "s%d" % i)
            c(mr(4, 3), addi(5, 28, STRINGS + STRING_ROOM * i), li(6, STRING_ROOM - 1))
            c.label("c%d" % i)
            c(lbz(0, 0, 4), stb(0, 0, 5), cmpwi(0, 0)); c.bc(BEQ, "s%d" % i)
            c(addi(4, 4, 1), addi(5, 5, 1), addi(6, 6, -1), cmpwi(6, 0)); c.bc(BNE, "c%d" % i)
            c.label("s%d" % i)

        # The clock: the smallest step between two readings (r25), and the time of all the readings
        self.microseconds(96)
        c(lwz(26, 100, 1), mr(23, 26), li(25, -1), *num(24, CLOCK_CALLS))
        c.label("clock")
        self.microseconds(104)
        c(lwz(3, 108, 1), subf(4, 23, 3), mr(23, 3), cmpwi(4, 0)); c.bc(BEQ, "same")
        c(cmplw(4, 25)); c.bc(BGE, "same")
        c(mr(25, 4))
        c.label("same")
        c(addic_(24, 24, -1)); c.bc(BNE, "clock")
        c(subf(3, 26, 23), stw(3, H_CLOCK_COST, 20), stw(25, H_CLOCK_STEP, 20))
        self.ops(self.prepare)
        c(li(0, 3), stw(0, H_STAGE, 20))

        c(*far(27, 28, RECORDS))
        for k, case in enumerate(self.cases):
            self.case(k, case)
        c(*num(0, len(self.cases)), stw(0, H_CASE, 20), li(0, 4), stw(0, H_STAGE, 20))

        c.call("TickCount")
        c(*far(27, 3, 60 * self.seconds))
        c.label("wait")
        c(lwz(0, H_QUIT, 20), cmpwi(0, 0)); c.bc(BNE, "end")
        c.call("TickCount")
        c(cmplw(3, 27)); c.bc(BLT, "wait")
        t.finish(c)

        # The empty routine
        self.null_code = 4 * len(c.words)
        c(BLR)
        # tile(r3 to, r4 seed, r5 the seed's words, r6 words to write)
        c.label("tile")
        c(mr(7, 4), mr(8, 5))
        c.label("tile1")
        c(lwz(0, 0, 7), stw(0, 0, 3), addi(7, 7, 4), addi(3, 3, 4), addic_(6, 6, -1)); c.bc(BEQ, "tile2")
        c(addic_(8, 8, -1)); c.bc(BNE, "tile1")
        c.bc(t.ALWAYS, "tile")
        c.label("tile2")
        c(BLR)
        # reset: the context as the cases expect it
        c.label("reset")
        c(t.MFLR_R0, stw(0, 8, 1), stwu(1, -128, 1))
        for i, op in enumerate(self.reset):
            c(lwz(12, self.symbol(op[0]), 2), cmpwi(12, 0)); c.bc(BEQ, "reset%d" % i)
            self.call(op)
            c.label("reset%d" % i)
        c(addi(1, 1, 128), lwz(0, 8, 1), MTLR_R0, BLR)
        return self.program

    def application(self, stamp=None):
        """The MacBinary file, and how many instructions the program has.
        stamp: the file's dates, in local seconds since 1904
        (macfile.mac_time()); by default, now."""
        p = self.program
        code = self.c.assemble()
        imports = [macfile.Library(name, [s.encode() for s in names], weak=name == b"OpenGLLibrary",
                                   current=current, old_imp=oldimp) for name, current, oldimp, names in p.imports]
        n = len(t.symbols(p.imports))
        assert p.main_tv == 4 * n and len(p.data.b) <= self.BIG_BASE
        relocs = b"".join(macfile.import_relocs(min(512, n - i)) for i in range(0, n, 512))
        relocs += macfile.tvect_relocs(2) + macfile.data_relocs(1)
        data = bytearray(p.data.b) + bytes(self.BIG_BASE - len(p.data.b)) + self.big
        struct.pack_into(">5I", data, p.main_tv, 0, 0, self.null_code, 0, self.null_tv)
        pef = macfile.container(code, bytes(data), len(data), relocs, imports, [], main=p.main_tv,
                                names_first=True, file_aligned=True)
        partition = self.heap_size + (24 << 20)
        rsrc = macfile.resource_fork([
            (b"cfrg", 0, macfile.cfrg(p.name, macfile.CFRG_APPLICATION)),
            (b"SIZE", -1, macfile.size_resource(0x0080, partition, partition)),    # 32-bit clean
        ])
        if stamp is None:
            stamp = macfile.mac_time(time.time())
        return macfile.macbinary(p.name, b"APPL", p.creator, pef, rsrc, stamp), len(code) // 4


def make(width=640, height=480, budget=100, seconds=600, only=(), skip=()):
    """The cases and the Builder of the program that runs them"""
    table = glbench_cases.Table(width, height)
    cases = select(table.cases, only, skip)
    builder = Builder(cases, table, budget, seconds)
    builder.build()
    return cases, builder


def coverage(path=None):
    """What is wrong between the cases, the reasons and the names in functions.txt: a list of lines"""
    table = glbench_cases.Table(640, 480)
    sigs = signatures()
    covered = set()
    bad = []
    keys = set()
    for c in table.cases:
        covered.add(c.name)
        covered.update(c.covers)
        if c.key in keys:
            bad.append("two cases are named %s" % c.key)
        keys.add(c.key)
        for call in calls_of(c.ops()):
            if call[0] != "null" and call[0] not in sigs:
                bad.append("%s: %s has no argument letters" % (c.key, call[0]))
    for name in table_names(path):
        if name in covered and name in glbench_cases.NOT_TIMED:
            bad.append("%s has a case and a reason for none" % name)
        elif name not in covered and name not in glbench_cases.NOT_TIMED:
            bad.append("%s has neither a case nor a reason for none" % name)
    return bad


def main(args):
    opts = dict(width=640, height=480, budget=100, seconds=600, only=(), skip=())
    out, listing = None, False
    while args:
        a = args.pop(0)
        if a == "--coverage":
            bad = coverage()
            print("\n".join(bad) if bad else "every name in functions.txt has a case or a reason")
            return 1 if bad else 0
        if a == "--list":
            listing = True
        elif a == "--window":
            opts["width"], opts["height"] = (int(v) for v in args.pop(0).split("x"))
        elif a in ("--budget", "--seconds"):
            opts[a[2:]] = int(args.pop(0))
        elif a in ("--only", "--skip"):
            opts[a[2:]] = tuple(args.pop(0).split(","))
        elif a.startswith("--"):
            sys.exit(__doc__)
        else:
            out = a
    cases, builder = make(**opts)
    if listing:
        for c in cases:
            print("%-10s %-44s %8d %s" % (c.cat, c.key, c.per, c.unit))
        print(len(cases), "cases")
        return 0
    binary, count = builder.application()
    out = out or builder.program.name.decode() + ".bin"
    with open(out, "wb") as f:
        f.write(binary)
    print("wrote %s with %d instructions, %d cases, table %08x" % (
        out, count, len(cases), digest(cases, opts["width"], opts["height"], opts["budget"])))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
