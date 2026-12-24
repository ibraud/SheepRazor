#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Run a list of OpenGL calls in a guest and keep what the library answers.

    mkglscript.py make NAME [out.bin] [seconds]   the guest program of script NAME
    mkglscript.py read NAME PORT                  print what a running one found
    mkglscript.py text NAME                       print the script for tests/opengl
    mkglscript.py compare NAME A B                compare two files that "read" printed

A script is a Python file in tools/gl/scripts: NAME.py defines build(s),
which fills a Script (below) with calls, the bytes they read ("data") and
the room they write into ("out", in named regions). The guest program
"SheepRazor GL Script" opens a window and a context as mkgltest.py's
programs do, makes the calls in order, and keeps the result of each and
what glGetError says after it. Everything is in its own memory; the
low-memory global ApplScratch (0x0A78) holds the address, and the program
then waits SECONDS (60 by default) so that the emulator's testctl channel
can read it: "read" does that with peek.

It imports only InterfaceLib and the calls the script names, so with the
calls of OpenGL 1.1 it runs with Apple's OpenGLLibrary (with "opengl
false") or ours. Apple's answers are what ours are measured against: keep
a "read" of each and "compare" them. A region's kind says how: "x" byte
for byte, "p" bytes within its tolerance (pictures: a software renderer
and a GPU do not round alike), "f" big-endian floats within its tolerance
times 1/1000, "s" not compared (printed only).

"text" prints the script in the form tests/opengl/test_script.cpp reads:
that test makes the same calls to the state machine with a small software
GPU, and compares with a kept "read" of Apple's library, without a guest.

Output of "make" is a MacBinary II application; put it in Startup Items
of a disk copy with hcopy -m, as mkgltest.py says.
"""

import importlib.util
import os
import socket
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "scripts"))
import mkgltest as t                                          # noqa: E402
from mkgltest import li, addi, lwz, stw, stwu, mr, cmpwi, cmplw, BEQ, BNE, BLT  # noqa: E402

APPL_SCRATCH = 0x0a78
MAGIC = b"GLSCRPT1"
STAGE, HEAP = 8, 12                    # in the header: 1 started, 2 has a context, 4 done; the results
FILL = 0xee                            # what "out" room holds before the calls


def stb(s, off, a): return (38 << 26) | (s << 21) | (a << 16) | (off & 0xffff)
def ori(a, s, v): return (24 << 26) | (s << 21) | (a << 16) | (v & 0xffff)
def addis(d, a, v): return (15 << 26) | (d << 21) | (a << 16) | (v & 0xffff)


MTLR_R0, BLR = 0x7c0803a6, 0x4e800020


def signatures():
    sigs = {}
    with open(os.path.join(HERE, "functions.txt")) as f:
        for line in f:
            w = line.split()
            if len(w) >= 2 and not line.startswith("#"):
                sigs[w[0]] = (w[1], w[2] if len(w) > 2 and w[2] != "-" else "")
    return sigs


class In:
    """An address in the script's data"""
    def __init__(self, off): self.off = off
    def __add__(self, n): return In(self.off + n)


class Out:
    """An address in the room the calls write into"""
    def __init__(self, off): self.off = off
    def __add__(self, n): return Out(self.off + n)


class Script:
    def __init__(self):
        self.sigs = signatures()
        self.indata = bytearray()
        self.outsize = 0
        self.calls = []                # (name, [arguments])
        self.regions = []              # (name, offset, length, kind, tolerance)
        self.names = set()
        self.attribs = None            # aglChoosePixelFormat's list, or None for the usual one

    def data(self, b):
        self.indata += bytes(-len(self.indata) % 4)
        at = len(self.indata)
        self.indata += bytes(b)
        return In(at)

    def room(self, n):
        """Room no region shows"""
        self.outsize += -self.outsize % 4
        at = self.outsize
        self.outsize += n
        return Out(at)

    def out(self, name, n, kind="x", tol=0):
        assert name not in self.names and " " not in name, name
        self.names.add(name)
        o = self.room(n)
        self.regions.append((name, o.off, n, kind, tol))
        return o

    def call(self, name, *args):
        ret, sig = self.sigs[name]
        assert len(sig) == len(args), (name, sig, args)
        self.calls.append((name, list(args)))

    def __getattr__(self, name):
        if name.startswith("gl") and name in self.sigs:
            return lambda *args: self.call(name, *args)
        raise AttributeError(name)

    # What a "read" prints, and "text"
    def text(self):
        lines = ["glscript 1", "data " + bytes(self.indata).hex(), "out %d" % self.outsize]
        if self.attribs:        # aglChoosePixelFormat's list, when it is not the usual one (4 5 12 16 0)
            lines.append("attribs " + " ".join("%d" % a for a in self.attribs))
        for name, args in self.calls:
            sig = self.sigs[name][1]
            w = ["c", name]
            for s, a in zip(sig, args):
                if isinstance(a, In): w.append("in:%d" % a.off)
                elif isinstance(a, Out): w.append("out:%d" % a.off)
                elif s in "fd": w.append("%s:%r" % (s, float(a)))
                else: w.append("i:%d" % (a & 0xffffffff))
            lines.append(" ".join(w))
        for r in self.regions:
            lines.append("r %s %d %d %s %d" % r)
        return "\n".join(lines) + "\n"


def load(name):
    path = name if name.endswith(".py") else os.path.join(HERE, "scripts", name + ".py")
    spec = importlib.util.spec_from_file_location("glscript_" + os.path.basename(path)[:-3], path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    s = Script()
    m.build(s)
    return s


def num(reg, v):
    v &= 0xffffffff
    if v < 0x8000 or v >= 0xffff8000:
        return [li(reg, v & 0xffff)]
    return [addis(reg, 0, v >> 16), ori(reg, reg, v & 0xffff)]


def program(s, seconds):
    gl = []
    for name, _ in s.calls:
        if name not in gl:
            gl.append(name)
    if "glGetError" not in gl:
        gl.append("glGetError")
    p = t.Program(b"SheepRazor GL Script", b"SRgS", [
        (b"InterfaceLib", 0, 0, t.TOOLBOX + ["NewPtrClear"]),
        (b"OpenGLLibrary", 1, 0, t.AGL + gl),
    ])
    c, data = p.code, p.data
    ncalls = len(s.calls)
    assert 8 * ncalls < 0x7ff0, "too many calls for one script"
    head = data.add(MAGIC + bytes(8))
    indata = data.add(bytes(s.indata))
    total = 8 * ncalls + s.outsize

    c(addi(11, 2, head), stw(11, APPL_SCRATCH, 0), li(0, 1), stw(0, STAGE, 11))
    attribs = s.attribs or (t.AGL_RGBA, t.AGL_DOUBLEBUFFER, t.AGL_DEPTH_SIZE, 16, t.AGL_NONE)
    # r31 window, r30 pixel format, r29 context, r28 the results, r27 the tick to quit at
    t.start(c, attribs, 26)
    c(addi(26, 2, head), li(0, 2), stw(0, STAGE, 26))
    c.call("NewPtrClear", *num(3, total))
    c(mr(28, 3), cmpwi(3, 0)); c.bc(BEQ, "end")
    c(stw(28, HEAP, 26))
    # The room the calls write into starts as FILL
    c(*num(4, total - 8 * ncalls), addi(5, 28, 8 * ncalls), li(0, FILL), cmpwi(4, 0)); c.bc(BEQ, "filled")
    c.label("fill")
    c(stb(0, 0, 5), addi(5, 5, 1), addi(4, 4, -1), cmpwi(4, 0)); c.bc(BNE, "fill")
    c.label("filled")
    bl_at = len(c.words)
    c(0)                                                  # bl body, set below
    c(li(0, 4), stw(0, STAGE, 26))
    c.call("TickCount")
    c(addi(27, 3, 60 * seconds))
    c.label("wait")
    c.call("TickCount")
    c(cmplw(3, 27)); c.bc(BLT, "wait")
    t.finish(c)

    # The calls, as a routine with a frame of its own (they are too many
    # for the conditional branches above to reach across)
    body = len(c.words)
    c.words[bl_at] = (18 << 26) | ((4 * (body - bl_at)) & 0x3fffffc) | 1
    c(t.MFLR_R0, stw(0, 8, 1), stwu(1, -128, 1))
    inside = False
    for k, (name, args) in enumerate(s.calls):
        ret, sig = s.sigs[name]
        words, w, fp = [], 0, 0
        for kind, a in zip(sig, args):
            if kind in "fd":
                fp += 1
                at = data.const(">f" if kind == "f" else ">d", float(a))
                words.append((t.lfs if kind == "f" else t.lfd)(fp, at, 2))
                w += 2 if kind == "d" else 1
                continue
            reg = 3 + w if w < 8 else 11
            if isinstance(a, In):
                assert indata + a.off < 0x8000
                words.append(addi(reg, 2, indata + a.off))
            elif isinstance(a, Out):
                off = 8 * ncalls + a.off
                words += [addis(reg, 28, (off + 0x8000) >> 16), addi(reg, reg, off & 0xffff)]
            else:
                words += num(reg, a)
            if w >= 8:
                words.append(stw(11, 24 + 4 * w, 1))
            w += 1
        assert w <= 16
        c.call(name, *words)
        c(stw(3, 8 * k, 28) if ret != "v" else li(0, 0))
        if ret == "v":
            c(stw(0, 8 * k, 28))
        # Between glBegin and glEnd glGetError is itself an error: none is asked for there
        if name == "glBegin":
            inside = True
        elif name == "glEnd":
            inside = False
        if inside:
            c(li(0, 0), stw(0, 8 * k + 4, 28))
        else:
            c.call("glGetError")
            c(stw(3, 8 * k + 4, 28))
    c(addi(1, 1, 128), lwz(0, 8, 1), MTLR_R0, BLR)
    return p


ERRORS = {0: "ok", 0x500: "INVALID_ENUM", 0x501: "INVALID_VALUE", 0x502: "INVALID_OPERATION",
          0x503: "STACK_OVERFLOW", 0x504: "STACK_UNDERFLOW", 0x505: "OUT_OF_MEMORY"}


def read(s, port):
    sock = socket.create_connection(("127.0.0.1", port), timeout=10)
    f = sock.makefile("rw")

    def peek(addr, n):
        out = b""
        while n:
            k = min(n, 1024)
            f.write("peek 0x%x %d\n" % (addr, k)); f.flush()
            reply = f.readline().split()
            if reply[0] != "ok":
                sys.exit("peek failed: " + " ".join(reply))
            out += bytes.fromhex(reply[1])
            addr += k
            n -= k
        return out

    base = struct.unpack(">I", peek(APPL_SCRATCH, 4))[0]
    if base == 0 or base == 0xffffffff:
        sys.exit("no script program: ApplScratch holds 0x%x" % base)
    head = peek(base, 16)
    if head[:8] != MAGIC:
        sys.exit("no script program at 0x%x (another program is in front?)" % base)
    stage, heap = struct.unpack(">II", head[8:16])
    if stage != 4:
        sys.exit("stage %d: %s" % (stage, {1: "no window, pixel format or context", 2: "has a context, not done"}.get(stage, "?")))
    n = len(s.calls)
    b = peek(heap, 8 * n + s.outsize)
    for k, (name, _) in enumerate(s.calls):
        ret, err = struct.unpack(">II", b[8 * k:8 * k + 8])
        print("c %d %s %x %s" % (k, name, ret, ERRORS.get(err, "%x" % err)))
    for name, off, size, kind, tol in s.regions:
        print("r %s %s" % (name, b[8 * n + off:8 * n + off + size].hex()))


def parse(path):
    calls, regions = {}, {}
    with open(path) as f:
        for line in f:
            w = line.split()
            if not w or w[0] == "#":
                continue
            if w[0] == "c":
                calls[int(w[1])] = (w[2], w[3], w[4])
            elif w[0] == "r":
                regions[w[1]] = bytes.fromhex(w[2]) if len(w) > 2 else b""
    return calls, regions


def describe(s, k):
    name, args = s.calls[k]
    sig = s.sigs[name][1]
    out = []
    for kind, a in zip(sig, args):
        if isinstance(a, In): out.append("data+%d" % a.off)
        elif isinstance(a, Out): out.append("out+%d" % a.off)
        elif kind in "fd": out.append("%g" % a)
        else: out.append("0x%x" % (a & 0xffffffff) if abs(a) > 255 else "%d" % a)
    return "%s(%s)" % (name, ", ".join(out))


def region_differs(a, b, kind, tol):
    if kind == "s":
        return False
    if len(a) != len(b):
        return True
    if kind == "x":
        return a != b
    if kind == "p":
        return any(abs(x - y) > tol for x, y in zip(a, b))
    fa = struct.unpack(">%df" % (len(a) // 4), a[:len(a) // 4 * 4])
    fb = struct.unpack(">%df" % (len(b) // 4), b[:len(b) // 4 * 4])
    return any(abs(x - y) > tol / 1000.0 * max(1.0, abs(x)) for x, y in zip(fa, fb)) if a != b else False


def compare(s, pa, pb):
    ca, ra = parse(pa)
    cb, rb = parse(pb)
    bad = 0
    for k in range(len(s.calls)):
        if ca.get(k) != cb.get(k):
            bad += 1
            print("call %d %s: %s | %s" % (k, describe(s, k), " ".join(ca.get(k, ("?",))[1:]), " ".join(cb.get(k, ("?",))[1:])))
    for name, off, size, kind, tol in s.regions:
        a, b = ra.get(name, b""), rb.get(name, b"")
        if region_differs(a, b, kind, tol):
            bad += 1
            print("region %s (%s %d):\n  %s\n  %s" % (name, kind, tol, a.hex(), b.hex()))
    print("%d calls, %d regions, %d differ" % (len(s.calls), len(s.regions), bad))
    return bad


if __name__ == "__main__":
    args = sys.argv[1:]
    if len(args) < 2 or args[0] not in ("make", "read", "text", "compare"):
        sys.exit(__doc__)
    s = load(args[1])
    if args[0] == "text":
        sys.stdout.write(s.text())
    elif args[0] == "read":
        read(s, int(args[2]))
    elif args[0] == "compare":
        sys.exit(1 if compare(s, args[2], args[3]) else 0)
    else:
        seconds = int(args[3]) if len(args) > 3 else 60
        assert 1 <= seconds <= 500
        p = program(s, seconds)
        out = args[2] if len(args) > 2 else p.name.decode() + ".bin"
        binary, count = t.application(p, 6 << 20)
        with open(out, "wb") as f:
            f.write(binary)
        print("wrote", out, "with", count, "instructions,", len(s.calls), "calls")
