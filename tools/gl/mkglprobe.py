#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make a guest program that asks an OpenGLLibrary what it is, and read its answers.

    mkglprobe.py [--v12] [out.bin] [seconds]     make the program
    mkglprobe.py --read PORT [--v12]             print what a running one found

"SheepRazor GL Probe" opens a window and a context as tools/gl/mkgltest.py's
programs do, then:
- copies the four glGetString strings (vendor, renderer, version, extensions);
- asks some limits with glGetIntegerv;
- makes calls that are errors in OpenGL 1.1 and valid in OpenGL 1.2 or with
  an extension (a wrap mode, a packed pixel type, a blend equation and so
  on), and keeps what glGetError says after each. One call with an
  enumerant that no OpenGL has checks that errors are reported at all.
It keeps everything in its own memory, puts the address in the low-memory
global ApplScratch (0x0A78), and waits SECONDS (60 by default) without
giving time to other programs, so that the emulator's testctl channel can
read it: "--read PORT" does that with peek, while the program waits.

It imports only InterfaceLib and calls that every OpenGLLibrary of Mac OS
8.6 to 9.2.2 exports, so it runs with Apple's library or ours. With Apple's
it shows what a renderer of that system says (run it with "opengl false"
and Apple's OpenGLLibrary in Extensions).

--v12 makes "SheepRazor GL Probe 12", which also imports calls that only
the library of Apple's OpenGL 1.2 exports (glDrawRangeElements,
glTexImage3D, glBlendColor, glBlendEquation, glColorTable, glHistogram).
With a library that lacks them the system refuses to start it, with a
dialog that names the first missing one: that is what a program built
for OpenGL 1.2 meets.

Output is a MacBinary II application; put it in Startup Items of a disk
copy with hcopy -m, as mkgltest.py says.
"""

import os
import socket
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import mkgltest as t                                          # noqa: E402
from mkgltest import li, addi, lwz, stw, mr, cmpwi, cmplw, lbz, BEQ, BNE, BLT  # noqa: E402

APPL_SCRATCH = 0x0a78
MAGIC = b"GLPROBE1"
STRING_ROOM = 480                      # bytes kept of each string
STRINGS, RESULTS = 64, 64 + 4 * STRING_ROOM
STAGE = 8                              # 1 started, 2 has a context, 3 has the strings, 4 done


def stb(s, off, a): return (38 << 26) | (s << 21) | (a << 16) | (off & 0xffff)
def ori(a, s, v): return (24 << 26) | (s << 21) | (a << 16) | (v & 0xffff)


def num(reg, v):
    """Words that load a 16-bit unsigned number"""
    return [li(reg, v)] if v < 0x8000 else [li(reg, 0), ori(reg, reg, v)]


GL = dict(
    TEXTURE_2D=0x0de1, TEXTURE_3D=0x806f, RGB=0x1907, RGBA=0x1908, BGRA=0x80e1, ABGR_EXT=0x8000,
    UNSIGNED_BYTE=0x1401, UNSIGNED_SHORT_4_4_4_4=0x8033, UNSIGNED_SHORT_5_6_5=0x8363,
    UNSIGNED_INT_8_8_8_8_REV=0x8367, TEXTURE_WRAP_S=0x2802, CLAMP_TO_EDGE=0x812f,
    TEXTURE_BASE_LEVEL=0x813c, TEXTURE_MAX_LEVEL=0x813d, TEXTURE_MIN_LOD=0x813a,
    RESCALE_NORMAL=0x803a, LIGHT_MODEL_COLOR_CONTROL=0x81f8, SEPARATE_SPECULAR_COLOR=0x81fa,
    FUNC_SUBTRACT=0x800a, CONSTANT_COLOR=0x8001, ZERO=0, COLOR_TABLE=0x80d0, CONVOLUTION_2D=0x8011,
    HISTOGRAM=0x8024, TEXTURE_ENV=0x2300, TEXTURE_ENV_MODE=0x2200, COMBINE_EXT=0x8570, ADD=0x0104,
    S=0x2000, TEXTURE_GEN_MODE=0x2500, REFLECTION_MAP=0x8512, NO_SUCH=0x0bad,
    MAX_TEXTURE_SIZE=0x0d33, MAX_TEXTURE_UNITS_ARB=0x84e2, MAX_3D_TEXTURE_SIZE=0x8073,
    MAX_ELEMENTS_VERTICES=0x80e8, ALIASED_POINT_SIZE_RANGE=0x846d, STENCIL_BITS=0x0d57,
    DEPTH_BITS=0x0d56, TEXTURE_BINDING_3D=0x806a, TRIANGLES=4,
)

# name, the call, its integer arguments (names of GL, numbers, or "image"
# for the address of a 2x2x2 image), its float arguments
GETS = ["MAX_TEXTURE_SIZE", "MAX_TEXTURE_UNITS_ARB", "DEPTH_BITS", "STENCIL_BITS", "MAX_3D_TEXTURE_SIZE",
        "MAX_ELEMENTS_VERTICES", "LIGHT_MODEL_COLOR_CONTROL", "ALIASED_POINT_SIZE_RANGE", "NO_SUCH"]
TEX = ("TEXTURE_2D", 0, "RGBA", 2, 2, 0)
CALLS = [
    ("glEnable(0x0BAD), which no OpenGL has", "glEnable", ("NO_SUCH",), ()),
    ("glTexParameteri GL_TEXTURE_WRAP_S GL_CLAMP_TO_EDGE (1.2)", "glTexParameteri",
     ("TEXTURE_2D", "TEXTURE_WRAP_S", "CLAMP_TO_EDGE"), ()),
    ("glTexParameteri GL_TEXTURE_MAX_LEVEL 2 (1.2)", "glTexParameteri", ("TEXTURE_2D", "TEXTURE_MAX_LEVEL", 2), ()),
    ("glTexParameteri GL_TEXTURE_BASE_LEVEL 0 (1.2)", "glTexParameteri", ("TEXTURE_2D", "TEXTURE_BASE_LEVEL", 0), ()),
    ("glTexParameterf GL_TEXTURE_MIN_LOD 0 (1.2)", "glTexParameterf", ("TEXTURE_2D", "TEXTURE_MIN_LOD"), (0.0,)),
    ("glEnable GL_RESCALE_NORMAL (1.2)", "glEnable", ("RESCALE_NORMAL",), ()),
    ("glLightModeli GL_LIGHT_MODEL_COLOR_CONTROL GL_SEPARATE_SPECULAR_COLOR (1.2)", "glLightModeli",
     ("LIGHT_MODEL_COLOR_CONTROL", "SEPARATE_SPECULAR_COLOR"), ()),
    ("glTexImage2D GL_RGBA GL_UNSIGNED_BYTE (1.0)", "glTexImage2D", TEX + ("RGBA", "UNSIGNED_BYTE", "image"), ()),
    ("glTexImage2D GL_BGRA GL_UNSIGNED_BYTE (1.2, EXT_bgra)", "glTexImage2D", TEX + ("BGRA", "UNSIGNED_BYTE", "image"), ()),
    ("glTexImage2D GL_RGBA GL_UNSIGNED_SHORT_4_4_4_4 (1.2)", "glTexImage2D",
     TEX + ("RGBA", "UNSIGNED_SHORT_4_4_4_4", "image"), ()),
    ("glTexImage2D GL_RGB GL_UNSIGNED_SHORT_5_6_5 (1.2)", "glTexImage2D",
     TEX + ("RGB", "UNSIGNED_SHORT_5_6_5", "image"), ()),
    ("glTexImage2D GL_BGRA GL_UNSIGNED_INT_8_8_8_8_REV (1.2)", "glTexImage2D",
     TEX + ("BGRA", "UNSIGNED_INT_8_8_8_8_REV", "image"), ()),
    ("glTexImage2D GL_ABGR_EXT GL_UNSIGNED_BYTE (EXT_abgr)", "glTexImage2D",
     TEX + ("ABGR_EXT", "UNSIGNED_BYTE", "image"), ()),
    ("glBlendEquationEXT GL_FUNC_SUBTRACT (EXT_blend_subtract, imaging)", "glBlendEquationEXT", ("FUNC_SUBTRACT",), ()),
    ("glBlendFunc GL_CONSTANT_COLOR, GL_ZERO (EXT_blend_color, imaging)", "glBlendFunc", ("CONSTANT_COLOR", "ZERO"), ()),
    ("glEnable GL_TEXTURE_3D (1.2)", "glEnable", ("TEXTURE_3D",), ()),
    ("glBindTexture GL_TEXTURE_3D (1.2)", "glBindTexture", ("TEXTURE_3D", 7), ()),
    ("glEnable GL_COLOR_TABLE (imaging)", "glEnable", ("COLOR_TABLE",), ()),
    ("glEnable GL_CONVOLUTION_2D (imaging)", "glEnable", ("CONVOLUTION_2D",), ()),
    ("glEnable GL_HISTOGRAM (imaging)", "glEnable", ("HISTOGRAM",), ()),
    ("glTexEnvi GL_ADD (EXT_texture_env_add)", "glTexEnvi", ("TEXTURE_ENV", "TEXTURE_ENV_MODE", "ADD"), ()),
    ("glTexEnvi GL_COMBINE_EXT (EXT_texture_env_combine)", "glTexEnvi", ("TEXTURE_ENV", "TEXTURE_ENV_MODE", "COMBINE_EXT"), ()),
    ("glTexGeni GL_REFLECTION_MAP (NV_texgen_reflection, 1.3)", "glTexGeni", ("S", "TEXTURE_GEN_MODE", "REFLECTION_MAP"), ()),
]
CALLS12 = [
    ("glDrawRangeElements (1.2), no arrays enabled", "glDrawRangeElements",
     ("TRIANGLES", 0, 2, 3, "UNSIGNED_BYTE", "image"), ()),
    ("glTexImage3D 2x2x2 GL_RGBA (1.2)", "glTexImage3D",
     ("TEXTURE_3D", 0, "RGBA", 2, 2, 2, 0, "RGBA", "UNSIGNED_BYTE", "image"), ()),
    ("glBlendColor (imaging)", "glBlendColor", (), (0.5, 0.5, 0.5, 0.5)),
    ("glBlendEquation GL_FUNC_SUBTRACT (imaging)", "glBlendEquation", ("FUNC_SUBTRACT",), ()),
    ("glColorTable GL_COLOR_TABLE 2 entries (imaging)", "glColorTable",
     ("COLOR_TABLE", "RGB", 2, "RGB", "UNSIGNED_BYTE", "image"), ()),
    ("glHistogram 16 wide (imaging)", "glHistogram", ("HISTOGRAM", 16, "RGB", 0), ()),
]
GETS12 = ["TEXTURE_BINDING_3D"]


def lists(v12):
    return (GETS + GETS12, CALLS + CALLS12) if v12 else (GETS, CALLS)


def probe(seconds, v12):
    gets, calls = lists(v12)
    gl = ["glGetString", "glGetIntegerv", "glGetError"]
    for _, f, _, _ in calls:
        if f not in gl:
            gl.append(f)
    name = b"SheepRazor GL Probe 12" if v12 else b"SheepRazor GL Probe"
    p = t.Program(name, b"SRg2" if v12 else b"SRgb", [
        (b"InterfaceLib", 0, 0, t.TOOLBOX),
        (b"OpenGLLibrary", 1, 0, t.AGL + gl),
    ])
    c, data = p.code, p.data
    # What is found: the magic, the stage, the strings' addresses and
    # text, then two words for each glGet (its first value, the error) and
    # one for each call (the error). 0xeeeeeeee: not reached.
    room = 8 * len(gets) + 4 * len(calls)
    buf = data.add(MAGIC + bytes(RESULTS - len(MAGIC)) + b"\xee" * room)
    image = data.add(bytes([0x40, 0x80, 0xc0, 0xff] * 8))

    # Before anything else, with no frame yet: where the answers are
    c(addi(11, 2, buf), stw(11, APPL_SCRATCH, 0), li(0, 1), stw(0, STAGE, 11))
    # r31 window, r30 pixel format, r29 context, r28 the answers, r27 the tick to quit at
    t.start(c, (t.AGL_RGBA, t.AGL_DOUBLEBUFFER, t.AGL_DEPTH_SIZE, 16, t.AGL_NONE), 27)
    c(addi(28, 2, buf), li(0, 2), stw(0, STAGE, 28))

    for i in range(4):
        c.call("glGetString", li(3, 0x1f00 + i))
        c(stw(3, 16 + 4 * i, 28), cmpwi(3, 0)); c.bc(BEQ, "s%d" % i)
        c(mr(4, 3), addi(5, 28, STRINGS + STRING_ROOM * i), li(6, STRING_ROOM - 1))
        c.label("c%d" % i)
        c(lbz(0, 0, 4), stb(0, 0, 5), cmpwi(0, 0)); c.bc(BEQ, "s%d" % i)
        c(addi(4, 4, 1), addi(5, 5, 1), addi(6, 6, -1), cmpwi(6, 0)); c.bc(BNE, "c%d" % i)
        c.label("s%d" % i)
    c(li(0, 3), stw(0, STAGE, 28))

    at = RESULTS
    c.call("glGetError")
    for g in gets:
        c.call("glGetIntegerv", *num(3, GL[g]), addi(4, 28, at))
        c.call("glGetError")
        c(stw(3, at + 4, 28))
        at += 8
    for _, f, ints, floats in calls:
        words = []
        for k, a in enumerate(ints):
            v = [addi(3 + k if k < 8 else 0, 2, image)] if a == "image" else num(3 + k if k < 8 else 0, GL.get(a, a))
            words += v
            if k >= 8:                           # The ninth and tenth words go to the stack
                words.append(stw(0, 56 + 4 * (k - 8), 1))
        c.floats(*floats)
        c.call(f, *words)
        c.call("glGetError")
        c(stw(3, at, 28))
        at += 4
    c(li(0, 4), stw(0, STAGE, 28))

    c.call("TickCount")
    c(addi(27, 3, 60 * seconds))
    c.label("wait")
    c.call("TickCount")
    c(cmplw(3, 27)); c.bc(BLT, "wait")
    t.finish(c)
    return p


ERRORS = {0: "no error", 0x500: "GL_INVALID_ENUM", 0x501: "GL_INVALID_VALUE", 0x502: "GL_INVALID_OPERATION",
          0x503: "GL_STACK_OVERFLOW", 0x504: "GL_STACK_UNDERFLOW", 0x505: "GL_OUT_OF_MEMORY",
          0xeeeeeeee: "not reached"}


def read(port, v12):
    gets, calls = lists(v12)
    s = socket.create_connection(("127.0.0.1", port), timeout=10)
    f = s.makefile("rw")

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
        sys.exit("no probe: ApplScratch holds 0x%x" % base)
    size = RESULTS + 8 * len(gets) + 4 * len(calls)
    b = peek(base, size)
    if b[:8] != MAGIC:
        sys.exit("no probe at 0x%x (another program is in front?)" % base)
    stage = struct.unpack(">I", b[STAGE:STAGE + 4])[0]
    print("stage %d (%s)" % (stage, {1: "started: no window, pixel format or context", 2: "has a context",
                                    3: "has the strings", 4: "done"}.get(stage, "?")))
    for i, what in enumerate(("GL_VENDOR", "GL_RENDERER", "GL_VERSION", "GL_EXTENSIONS")):
        text = b[STRINGS + STRING_ROOM * i:STRINGS + STRING_ROOM * (i + 1)].split(b"\0")[0]
        addr = struct.unpack(">I", b[16 + 4 * i:20 + 4 * i])[0]
        print("%s: %s" % (what, '"%s"' % text.decode("mac_roman") if addr else "NULL"))
    at = RESULTS
    for g in gets:
        value, err = struct.unpack(">iI", b[at:at + 8])
        shown = "not written" if value == -0x11111112 else "%d (0x%x)" % (value, value & 0xffffffff)
        print("glGetIntegerv GL_%s: %s, %s" % (g, shown, ERRORS.get(err, hex(err))))
        at += 8
    for what, _, _, _ in calls:
        err = struct.unpack(">I", b[at:at + 4])[0]
        print("%s: %s" % (what, ERRORS.get(err, hex(err))))
        at += 4


if __name__ == "__main__":
    args = sys.argv[1:]
    v12 = "--v12" in args
    args = [a for a in args if a != "--v12"]
    if args and args[0] == "--read":
        read(int(args[1]), v12)
        sys.exit(0)
    seconds = int(args[1]) if len(args) > 1 else 60
    assert 1 <= seconds <= 500
    p = probe(seconds, v12)
    out = args[0] if args else p.name.decode() + ".bin"
    code = p.code.assemble()
    size = struct.pack(">HII", 0x0080, 1 << 20, 1 << 20)   # 32-bit clean; 1 MB partition
    rsrc = t.resource_fork([(b"cfrg", 0, t.cfrg_app(p.name)), (b"SIZE", -1, size)])
    with open(out, "wb") as f:
        f.write(t.macbinary(p.name, p.creator, t.pef(p, code), rsrc))
    print("wrote", out, "with", len(code) // 4, "instructions")
