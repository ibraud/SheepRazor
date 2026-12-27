#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Ask an OpenGLLibrary what a list of calls gives, to compare ours with Apple's.

    mkgloracle.py [out.bin] [seconds]    make the guest program
    mkgloracle.py --read PORT            print what a running one found
    mkgloracle.py --inc FILE             write the steps for tests/opengl/test_oracle.cpp
    mkgloracle.py --list                 print the steps

The calls are in oracle_cases.py: a few hundred of them, made one after
the other in one context. For each the program keeps what it returned,
what glGetError said after it, and the memory it was given to write
into. "SheepRazor GL Oracle" is that list as a guest program, made like
mkglprobe.py's: it runs once, keeps the answers in its own memory, puts
the address in the low-memory global ApplScratch (0x0A78) and waits
SECONDS (90 by default) for "--read PORT" to fetch them through the
emulator's testctl channel (peek).

Run it with Apple's library (a Mac OS 9.2.2 guest with "opengl false" and
Apple's OpenGLLibrary in Extensions) and the lines are what Apple's OpenGL
1.2.4 does: tests/opengl/oracle_apple.txt is such a run. Run it with ours
and the lines should be the same, but for those tests/opengl/
oracle_exceptions.txt names with a reason.

tests/opengl/test_oracle.cpp makes the same calls (oracle_steps.inc, which
run.sh makes with "--inc") on the state machine alone, with no guest, and compares them
with oracle_apple.txt in tests/opengl/run.sh. The agl calls and
glGetString are opengl.cpp's and are compared only in a guest.

A line reads: number, the call, "->", then "ret=" what it returned,
"err=" what glGetError said after it (left out for a step that does not
ask), and each output buffer's values ("-" for one not written).
"""

import os
import re
import socket
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import mkgltest as t                                          # noqa: E402
from mkgltest import li, addi, lwz, stw, mr, cmpwi, cmplw, lbz, BEQ, BNE, BLT   # noqa: E402

APPL_SCRATCH = 0x0a78
MAGIC = b"GLORACL1"
STRING_ROOM = 512                      # bytes kept of a string a call returns
FILL = 0xee                            # what the memory for answers starts as


def stb(s, off, a): return (38 << 26) | (s << 21) | (a << 16) | (off & 0xffff)
def ori(a, s, v): return (24 << 26) | (s << 21) | (a << 16) | (v & 0xffff)
def lis(d, v): return (15 << 26) | (d << 21) | (v & 0xffff)
def addis(d, a, v): return (15 << 26) | (d << 21) | (a << 16) | (v & 0xffff)
def lfs(d, off, a): return (48 << 26) | (d << 21) | (a << 16) | (off & 0xffff)
def lfd(d, off, a): return (50 << 26) | (d << 21) | (a << 16) | (off & 0xffff)


def num(reg, v):
    """Words that load a 32-bit number"""
    v &= 0xffffffff
    s = v - (1 << 32) if v & 0x80000000 else v
    if -0x8000 <= s < 0x8000:
        return [li(reg, s)]
    return [lis(reg, v >> 16), ori(reg, reg, v & 0xffff)]


# --- Names ---

class E(int):
    """An enumerant: a number that prints as its name"""
    def __new__(cls, value, name):
        e = int.__new__(cls, value)
        e.name = name
        return e


class Names:
    def __init__(self):
        self._v, self._groups, self._order = {}, {}, []
        path = os.path.join(HERE, "..", "..", "tests", "opengl", "gl_spec.inc")
        for m in re.finditer(r'SPEC_ENUM\((\w+), (0x[0-9a-fA-F]+|\d+), "([^"]*)", "([^"]*)"\)', open(path).read()):
            name = m.group(1)[3:]
            if name not in self._v:
                self._v[name] = int(m.group(2), 0)
                self._groups[name] = m.group(4).split(",")
                self._order.append(name)
        for name, v in EXTRA_NAMES.items():
            if name not in self._v:
                self._v[name] = v
                self._groups[name] = []
                self._order.append(name)

    def __getattr__(self, name):
        if name.startswith("_"):
            raise AttributeError(name)
        if name.startswith("GL_"):                       # GL.GL_2D: a name that starts with a digit
            name = name[3:]
        return E(self._v[name], "GL_" + name)

    def __call__(self, value):
        """A number that is no enumerant, shown in hexadecimal"""
        return E(value, "0x%04X" % value)

    def group(self, group):
        """The enumerants of one of the registry's groups, in the file's order"""
        return [getattr(self, n) for n in self._order if group in self._groups[n]]

    def every(self):
        """One name for each value above 255 (the small ones are primitive types, bits and the like)"""
        seen, out = set(), []
        for n in self._order:
            if self._v[n] > 0xff and self._v[n] not in seen:
                seen.add(self._v[n])
                out.append(getattr(self, n))
        return out


# Not in OpenGL 1.0 to 1.2 or the extensions gl_spec.inc was made with
EXTRA_NAMES = dict(
    LIGHT_MODEL_SPECULAR_VECTOR_APPLE=0x85b0, TRANSFORM_HINT_APPLE=0x85b1, CLIP_VOLUME_CLIPPING_HINT_EXT=0x80f0,
    TRANSPOSE_MODELVIEW_MATRIX_ARB=0x84e3, TRANSPOSE_PROJECTION_MATRIX_ARB=0x84e4,
    TRANSPOSE_TEXTURE_MATRIX_ARB=0x84e5, TRANSPOSE_COLOR_MATRIX_ARB=0x84e6,
    COLOR_SUM_EXT=0x8458, CURRENT_SECONDARY_COLOR_EXT=0x8459, SECONDARY_COLOR_ARRAY_EXT=0x845e,
    SECONDARY_COLOR_ARRAY_SIZE_EXT=0x845a, SECONDARY_COLOR_ARRAY_TYPE_EXT=0x845b,
    SECONDARY_COLOR_ARRAY_STRIDE_EXT=0x845c, SECONDARY_COLOR_ARRAY_POINTER_EXT=0x845d,
    TEXTURE_FILTER_CONTROL_EXT=0x8500, TEXTURE_LOD_BIAS_EXT=0x8501, MAX_TEXTURE_LOD_BIAS_EXT=0x84fd,
    COMPRESSED_RGB_ARB=0x84ed, COMPRESSED_RGBA_ARB=0x84ee, TEXTURE_COMPRESSION_HINT_ARB=0x84ef,
    NUM_COMPRESSED_TEXTURE_FORMATS_ARB=0x86a2, COMPRESSED_TEXTURE_FORMATS_ARB=0x86a3,
    TEXTURE_COMPRESSED_ARB=0x86a1, TEXTURE_IMAGE_SIZE_ARB=0x86a0,
    ARRAY_ELEMENT_LOCK_FIRST_EXT=0x81a8, ARRAY_ELEMENT_LOCK_COUNT_EXT=0x81a9,
    NORMAL_MAP_NV=0x8511, REFLECTION_MAP_NV=0x8512, COMBINE_EXT=0x8570,
    TEXTURE0_ARB=0x84c0, TEXTURE1_ARB=0x84c1, TEXTURE2_ARB=0x84c2, ACTIVE_TEXTURE_ARB=0x84e0,
    CLIENT_ACTIVE_TEXTURE_ARB=0x84e1, MAX_TEXTURE_UNITS_ARB=0x84e2,
)


class In:
    """Memory a call reads: bytes, and how to show them"""
    def __init__(self, blob, shown):
        self.blob, self.shown = bytes(blob), shown


def floats(*v): return In(struct.pack(">%df" % len(v), *v), "{%s}" % ", ".join("%g" % x for x in v))
def doubles(*v): return In(struct.pack(">%dd" % len(v), *v), "{%s}" % ", ".join("%g" % x for x in v))
def ints(*v): return In(struct.pack(">%di" % len(v), *[x - (1 << 32) if x >= 1 << 31 else x for x in v]),
                        "{%s}" % ", ".join(getattr(x, "name", str(x)) for x in v))
def shorts(*v): return In(struct.pack(">%dH" % len(v), *v), "{%s}" % ", ".join(str(x) for x in v))
def data(b, shown="data"): return In(b, shown)


class Out:
    """Memory a call writes: how many values, and of what kind: i (32-bit
    integers), f (floats), d (doubles), b (bytes), h (16-bit), x (32-bit, shown
    in hexadecimal), p (pointers, shown as 0 or "set")"""
    SIZE = dict(i=4, f=4, d=8, b=1, h=2, x=4, p=4)

    def __init__(self, count, kind="i"):
        self.count, self.kind = count, kind
        self.bytes = (count * self.SIZE[kind] + 3) & ~3


class Ref:
    """The memory an earlier call was given to write into, for a call to read"""
    def __init__(self, out):
        self.out = out


class Kept:
    """What an earlier call returned (keep=True), for a call's argument. Guest program only."""


class Special:
    def __init__(self, name, reg):
        self.name, self.reg = name, reg


CTX, PIX, WIN = Special("ctx", 29), Special("pixelformat", 30), Special("window", 31)


class Step:
    pass


class Script:
    def __init__(self):
        self.sigs = {}
        for line in open(os.path.join(HERE, "functions.txt")):
            f = line.split()
            if f:
                self.sigs[f[0]] = (f[1], "" if f[2] == "-" else f[2])
        self.steps = []

    def call(self, fn, *args, err=True, ret=None, note=None, keep=False):
        """One call. err: ask glGetError after it. ret: how to show what it
        returns, when the signature's letter will not do ("s": a C string)."""
        r, sig = self.sigs[fn]
        assert len(sig) == len(args), "%s takes %d arguments (%s)" % (fn, len(sig), sig)
        st = Step()
        st.fn, st.args, st.sig, st.err, st.note = fn, args, sig, err, note
        st.ret = ret or r
        st.guest_only = fn.startswith("agl") or fn == "glGetString"
        st.kept = Kept() if keep else None
        assert st.guest_only or not any(isinstance(a, Kept) for a in args)
        if fn.startswith("agl"):
            st.err = False                               # They report through aglGetError
        shown = []
        for letter, a in zip(sig, args):
            if isinstance(a, In):
                shown.append(a.shown)
            elif isinstance(a, Out):
                shown.append("&%s%d" % (a.kind, a.count))
            elif isinstance(a, Ref):
                shown.append("that")
            elif isinstance(a, Kept):
                shown.append("it")
            elif isinstance(a, Special):
                shown.append(a.name)
            elif letter in "fd":
                assert isinstance(a, (int, float)), (fn, a)
                shown.append("%g" % a)
            elif isinstance(a, E):
                shown.append(a.name)
            else:
                assert isinstance(a, int), (fn, a)
                shown.append("0x%x" % a if letter == "x" or a > 0xffff else str(a))
        st.label = "%s(%s)" % (fn, ", ".join(shown)) + (" [%s]" % note if note else "")
        # Its answers: the return value, the error, the outputs
        st.ret_bytes = 0 if st.ret == "v" else STRING_ROOM if st.ret == "s" else 4
        st.total = st.ret_bytes + (4 if st.err else 0) + sum(a.bytes for a in args if isinstance(a, Out))
        # Where its answers and each output are, from the start of them all
        st.at = self.steps[-1].at + self.steps[-1].total if self.steps else 0
        k = st.at + st.ret_bytes + (4 if st.err else 0)
        for a in args:
            if isinstance(a, Out):
                assert not hasattr(a, "at"), "an Out is one call's"
                a.at = k
                k += a.bytes
        self.steps.append(st)
        return st

    def digest(self):
        h = 2166136261
        for st in self.steps:
            for b in (st.label + "|%s%d|" % (st.ret, st.err)).encode() + b"".join(
                    a.blob for a in st.args if isinstance(a, In)):
                h = ((h ^ b) * 16777619) & 0xffffffff
        return h

    def size(self):
        return sum(st.total for st in self.steps)


def script():
    import oracle_cases
    s = Script()
    oracle_cases.cases(s, Names())
    return s


# --- The guest program ---

def program(s, seconds):
    gl = []
    for st in s.steps:
        if st.fn not in gl and st.fn not in t.AGL:
            gl.append(st.fn)
    if "glGetError" not in gl:
        gl.append("glGetError")
    p = t.Program(b"SheepRazor GL Oracle", b"SRgO", [
        (b"InterfaceLib", 0, 0, t.TOOLBOX + ["NewPtr"]),
        (b"OpenGLLibrary", 1, 0, t.AGL + gl),
    ])
    c, d = p.code, p.data
    size = s.size()
    header = d.add(MAGIC + struct.pack(">4I", 0, 0, size, s.digest()))
    blobs = {}

    def blob(b):
        if b not in blobs:
            blobs[b] = d.add(b, 8)
        return blobs[b]

    def far(label):                                      # A branch that reaches the whole program
        c.words.append(("far", label, 4 * len(c.words), None))

    # Before anything else, with no frame yet: where the header is
    c(addi(11, 2, header), stw(11, APPL_SCRATCH, 0), li(0, 1), stw(0, 8, 11))
    # r31 window, r30 pixel format, r29 context, r28 the header, r27 the tick
    # to quit at, r26 where the next answer goes
    t.start(c, (t.AGL_RGBA, t.AGL_DOUBLEBUFFER, t.AGL_DEPTH_SIZE, 16, t.AGL_NONE), 26)
    far("body")
    t.finish(c)                                          # Close by, for start's branches
    c.label("body")
    c(addi(28, 2, header), li(0, 2), stw(0, 8, 28))
    c.call("NewPtr", *num(3, size + 16))
    c(mr(26, 3), cmpwi(3, 0)); c.bc(BNE, "mem")
    far("nomem")
    c.label("mem")
    c(stw(26, 12, 28))
    c(*num(4, size + 16), li(0, FILL), mr(5, 26))
    c.label("fill")
    c(stb(0, 0, 5), addi(5, 5, 1), addi(4, 4, -1), cmpwi(4, 0)); c.bc(BNE, "fill")
    c(li(0, 3), stw(0, 8, 28))

    for n, st in enumerate(s.steps):
        words, fp, w = [], 0, 0
        out_at = st.ret_bytes + (4 if st.err else 0)
        for letter, a in zip(st.sig, st.args):
            reg = 3 + w if w < 8 else 0
            if letter in "fd":
                fp += 1
                assert fp <= 13
                if letter == "f":
                    words.append(lfs(fp, d.const(">f", float(a)), 2))
                else:
                    words.append(lfd(fp, d.const(">d", float(a)), 2))
                w += 2 if letter == "d" else 1
                continue
            if isinstance(a, In):
                words.append(addi(reg, 2, blob(a.blob)))
            elif isinstance(a, Out):
                words.append(addi(reg, 26, out_at))
                out_at += a.bytes
            elif isinstance(a, Ref):
                assert -0x8000 <= a.out.at - st.at < 0x8000
                words.append(addi(reg, 26, a.out.at - st.at))
            elif isinstance(a, Special):
                words.append(mr(reg, a.reg))
            elif isinstance(a, Kept):
                words.append(lwz(reg, a.slot, 2))
            else:
                words += num(reg, int(a))
            if w >= 8:
                words.append(stw(0, 24 + 4 * w, 1))
            w += 1
        assert w <= 18 and out_at < 0x8000
        c.call(st.fn, *words)
        if st.kept:
            st.kept.slot = d.add(bytes(4))
            c(stw(3, st.kept.slot, 2))
        if st.ret == "s":
            c(mr(4, 3), mr(5, 26), li(6, STRING_ROOM - 1), cmpwi(3, 0)); c.bc(BEQ, "s%d" % n)
            c.label("c%d" % n)
            c(lbz(0, 0, 4), stb(0, 0, 5), cmpwi(0, 0)); c.bc(BEQ, "s%d" % n)
            c(addi(4, 4, 1), addi(5, 5, 1), addi(6, 6, -1), cmpwi(6, 0)); c.bc(BNE, "c%d" % n)
            c(li(0, 0), stb(0, 0, 5))
            c.label("s%d" % n)
        elif st.ret != "v":
            c(stw(3, 0, 26))
        if st.err:
            c.call("glGetError")
            c(stw(3, st.ret_bytes, 26))
        if st.total:
            c(addi(26, 26, st.total))
    c(li(0, 4), stw(0, 8, 28))

    c.label("nomem")
    c.call("TickCount")
    c(addi(27, 3, 60 * seconds))
    c.label("wait")
    c.call("TickCount")
    c(cmplw(3, 27)); c.bc(BLT, "wait")
    far("end")
    return p


def assemble(c):
    out = []
    for w in c.words:
        if isinstance(w, tuple) and w[0] == "far":
            _, label, at, _ = w
            w = 0x48000000 | ((c.labels[label] - at) & 0x03fffffc)
        elif isinstance(w, tuple):
            (bo, bi), label, at = w
            delta = c.labels[label] - at
            assert -0x8000 <= delta < 0x8000, label
            w = (16 << 26) | (bo << 21) | (bi << 16) | (delta & 0xfffc)
        out.append(w)
    return struct.pack(">%dI" % len(out), *out)


# --- The answers ---

ERRORS = {0: "0", 0x500: "INVALID_ENUM", 0x501: "INVALID_VALUE", 0x502: "INVALID_OPERATION",
          0x503: "STACK_OVERFLOW", 0x504: "STACK_UNDERFLOW", 0x505: "OUT_OF_MEMORY"}
UNWRITTEN = bytes([FILL]) * 8


def show_values(b, kind, count):
    size = Out.SIZE[kind]
    out = []
    for i in range(count):
        v = b[i * size:(i + 1) * size]
        if v == UNWRITTEN[:size]:
            out.append("-")
        elif kind == "i":
            out.append("%d" % struct.unpack(">i", v))
        elif kind == "x":
            out.append("0x%x" % struct.unpack(">I", v))
        elif kind == "p":
            out.append("set" if struct.unpack(">I", v)[0] else "0")
        elif kind == "f":
            out.append("%.6g" % struct.unpack(">f", v))
        elif kind == "d":
            out.append("%.10g" % struct.unpack(">d", v))
        elif kind == "h":
            out.append("%d" % struct.unpack(">H", v))
        else:
            out.append("%d" % v[0])
    # Runs of one value, shortly
    short, i = [], 0
    while i < len(out):
        j = i
        while j < len(out) and out[j] == out[i]:
            j += 1
        short.append(out[i] if j - i < 4 else "%s x%d" % (out[i], j - i))
        i = j if j - i >= 4 else i + 1
    return "[%s]" % " ".join(short)


def lines(s, record):
    out, at = [], 0
    for n, st in enumerate(s.steps):
        parts = []
        b = record[at:at + st.total]
        at += st.total
        k = 0
        if st.ret == "s":
            text = b[:STRING_ROOM]
            parts.append("ret=-" if text[:4] == UNWRITTEN[:4] else 'ret="%s"' % text.split(b"\0")[0].decode("mac_roman"))
        elif st.ret != "v":
            v, = struct.unpack(">I", b[:4])
            if b[:4] == UNWRITTEN[:4]:
                parts.append("ret=not reached")
            elif st.ret == "b":
                parts.append("ret=%d" % (v & 0xff))
            elif st.ret == "p":
                parts.append("ret=%s" % ("set" if v else "0"))
            elif st.ret == "i":
                parts.append("ret=%d" % (v - (1 << 32) if v & 0x80000000 else v))
            else:
                parts.append("ret=%s" % ERRORS.get(v, "0x%x" % v) if st.fn.endswith("GetError") else "ret=0x%x" % v)
        k = st.ret_bytes
        if st.err:
            v, = struct.unpack(">I", b[k:k + 4])
            parts.append("err=%s" % ("not reached" if b[k:k + 4] == UNWRITTEN[:4] else ERRORS.get(v, "0x%x" % v)))
            k += 4
        for a in st.args:
            if isinstance(a, Out):
                parts.append(show_values(b[k:k + a.bytes], a.kind, a.count))
                k += a.bytes
        out.append("%04d %s -> %s" % (n, st.label, "; ".join(parts)))
    return out


def read(port, partial=False):
    s = script()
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
        sys.exit("no oracle: ApplScratch holds 0x%x" % base)
    h = peek(base, 24)
    if h[:8] != MAGIC:
        sys.exit("no oracle at 0x%x (another program is in front?)" % base)
    stage, record, size, digest = struct.unpack(">4I", h[8:24])
    if digest != s.digest() or size != s.size():
        sys.exit("the program running was made from another oracle_cases.py")
    if stage != 4 and not partial:
        sys.exit("stage %d: %s" % (stage, {1: "started: no window, pixel format or context", 2: "no memory",
                                           3: "the calls have not all returned"}.get(stage, "?")))
    print("# %d steps, oracle_cases.py digest %08x" % (len(s.steps), digest))
    for line in lines(s, peek(record, size)):
        print(line)


# --- The same calls for tests/opengl/test_oracle.cpp ---

def inc(s):
    out = ["// Made by tools/gl/mkgloracle.py --inc from tools/gl/oracle_cases.py: do not edit.",
           "// ORACLE_DIGEST(digest of the cases); ORACLE_BLOB(number, bytes);",
           "// ORACLE_STEP(label, call, return kind, whether glGetError is asked, arguments)",
           "// with arguments I(integer), F(floating point), B(blob number), O(count, kind)",
           "// and R(where an earlier output is in the answers).",
           "ORACLE_DIGEST(0x%08x)" % s.digest()]
    blobs = {}
    for st in s.steps:
        for a in st.args:
            if isinstance(a, In) and a.blob not in blobs:
                blobs[a.blob] = len(blobs)
                out.append("ORACLE_BLOB(%d, {%s})" % (blobs[a.blob], ",".join("%d" % x for x in a.blob)))
    for st in s.steps:
        if st.guest_only:
            out.append("ORACLE_SKIP(%d)" % st.total)
            continue
        args = []
        for letter, a in zip(st.sig, st.args):
            if letter in "fd":
                args.append("F(%r)" % float(a))
            elif isinstance(a, In):
                args.append("B(%d)" % blobs[a.blob])
            elif isinstance(a, Out):
                args.append("O(%d, '%s')" % (a.count, a.kind))
            elif isinstance(a, Ref):
                args.append("R(%d)" % a.out.at)
            else:
                args.append("I(0x%xu)" % (int(a) & 0xffffffff))
        out.append('ORACLE_STEP("%s", %s, \'%s\', %d, {%s})' % (
            st.label.replace("\\", "\\\\").replace('"', '\\"'), st.fn, st.ret, st.err, ", ".join(args)))
    return "\n".join(out) + "\n"


def main():
    args = sys.argv[1:]
    if args and args[0] == "--read":
        read(int(args[1]), "--partial" in args)
        sys.exit(0)
    s = script()
    if args and args[0] == "--list":
        for n, st in enumerate(s.steps):
            print("%04d %s" % (n, st.label))
        sys.exit(0)
    if args and args[0] == "--inc":
        with open(args[1], "w") as f:
            f.write(inc(s))
        print("wrote", args[1], "with", len(s.steps), "steps")
        sys.exit(0)
    seconds = int(args[1]) if len(args) > 1 else 90
    assert 1 <= seconds <= 500
    p = program(s, seconds)
    out = args[0] if args else p.name.decode() + ".bin"
    code = assemble(p.code)
    rsrc = t.macfile.resource_fork([
        (b"cfrg", 0, t.macfile.cfrg(p.name, t.macfile.CFRG_APPLICATION)),
        (b"SIZE", -1, t.macfile.size_resource(0x0080, 4 << 20, 4 << 20)),      # 32-bit clean; 4 MB
    ])
    with open(out, "wb") as f:
        f.write(t.macfile.macbinary(p.name, b"APPL", p.creator, t.pef(p, code), rsrc,
                                    t.macfile.mac_time(time.time())))
    print("wrote", out, "with", len(code) // 4, "instructions,", len(s.steps), "steps,", s.size(), "bytes of answers")

if __name__ == "__main__":
    import mkgloracle                # The classes oracle_cases.py imports must be these
    mkgloracle.main()
