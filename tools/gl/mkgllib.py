#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make the OpenGL library that the guest loads in place of Apple's.

    mkgllib.py [functions.txt] [out.bin] [gl_functions.inc]
    mkgllib.py --check-hash PEF     compare our export hashing with a real library's

The library is a PowerPC code fragment named "OpenGLLibrary", exporting
every gl and agl call of Mac OS 9.2.2's OpenGL (Apple's 1.2.4: 473 calls and
glc_cc). Each export is a stub that puts its number in r12 and jumps to the
address the emulator keeps at XLM_OPENGL_ENTRY; the emulator does the work
(SheepRazor/src/opengl) and returns to the caller. Without the emulator's
entry the library refuses to load, as if OpenGL were not installed.

The library and the emulator must be made from the same functions.txt. The
library's initialisation routine gives the emulator a number worked out
from the list (layout() below); an emulator with another list refuses the
library, which then fails to load, and says so on standard error.

Output is a MacBinary II file. Put it into a disk image with
    hcopy -m "SheepRazor OpenGL.bin" ":System Folder:Extensions:"
and take Apple's OpenGLLibrary out of the Extensions folder.

The emulator's list of calls, gl_functions.inc, is written from the same
functions.txt, so the numbers agree.

Apple's library also exports a data word, glc_cc, which Apple's
OpenGLUtility (GLU) imports: it points to the current context's record,
whose first word is passed as the first argument of every call, and from
the fifth byte a pointer to a TVECT for each call. GLU calls gluPerspective's
glFrustum and the quadrics' drawing through these. Ours points to such a
record too: the first word is 0, and the stubs behind it add TABLE_CALL to
the number, so that the emulator drops that first argument. The order is
Apple's: the OpenGL 1.1 calls sorted by name, one slot that no export uses,
then the extensions as EXTENSIONS lists them. Both Apple's 1.0 (Mac OS 8.6)
and 9.0.4's libraries call through the same slots.
"""

import os
import struct
import sys
import time

XLM_OPENGL_ENTRY = 0x28e0
TABLE_CALL = 0x1000                   # in r12 with the number: a call through the table (below)
NAME = b"SheepRazor OpenGL"
FRAGMENT = b"OpenGLLibrary"
CURRENT_VERSION = 1                   # As Apple's 1.x library: apps linked against it accept us
OLD_DEF_VERSION = 0
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "common"))
import macfile      # noqa: E402  (PEF container, resource fork, MacBinary)


def read_functions(path):
    funcs = []
    with open(path) as f:
        lines = f.readlines()
    for line in lines:
        f = line.split()
        if f:
            funcs.append((f[0], f[1], "" if f[2] == "-" else f[2]))
    return funcs


def layout(funcs):
    """A number for the list of calls: the library gives it to the emulator
    when it loads, and the emulator, which works it out from its own list
    (gl_functions.inc) the same way, refuses a library with another one"""
    h = 2166136261
    for name, ret, args in funcs:
        for b in ("%s %s %s\n" % (name, ret, args)).encode():
            h = ((h ^ b) * 16777619) & 0xffffffff
    return h & 0x3fffffff


INIT_CALL, TERM_CALL = 0x80000000, 0xc0000000     # in r12 with the layout number


def branch(frm, to):
    return 0x48000000 | ((to - frm) & 0x03fffffc)


EXTENSIONS = (["glBlendColorEXT", "glBlendEquationEXT", "glLockArraysEXT", "glUnlockArraysEXT",
               "glClientActiveTextureARB", "glActiveTextureARB"] +
              ["glMultiTexCoord%d%sARB" % (n, t) for n in (1, 2, 3, 4)
               for t in ("d", "dv", "f", "fv", "i", "iv", "s", "sv")])


def record_slots(funcs):
    # The context record's calls: each is a number of FUNCS, or None
    # The calls that Apple's 1.2.4 added are listed after the agl ones; where
    # its record has them is not known, and nothing known calls them through it
    names = [name for name, _, _ in funcs]
    first = max(i for i, n in enumerate(names) if n.startswith("agl")) + 1
    core = sorted(n for n in names[:first] if n.startswith("gl") and not n.endswith(("ARB", "EXT")))
    assert len(core) == 336 and core.index("glBegin") == 4 and core.index("glFrustum") == 96
    assert core.index("glVertex3f") == 320 and core.index("glTranslated") == 308
    return [names.index(n) for n in core] + [None] + [names.index(n) for n in EXTENSIONS]


def pef(funcs):
    n = len(funcs)
    record = record_slots(funcs)
    INIT, TERM, CHECK, STUBS = 0, 12, 24, 52
    TSTUBS = STUBS + 8 * n
    assert n < TABLE_CALL
    init, term = INIT_CALL | layout(funcs), TERM_CALL | layout(funcs)
    code = [
        0x3d800000 | (init >> 16), 0x618c0000 | (init & 0xffff),   # init:  lis r12; ori r12,r12  (INIT_CALL | layout)
        branch(8, CHECK),                                          #        b check
        0x3d800000 | (term >> 16), 0x618c0000 | (term & 0xffff),   # term:  the same with TERM_CALL
        branch(20, CHECK),
        0x81600000 | XLM_OPENGL_ENTRY,                   # check: lwz r11,XLM_OPENGL_ENTRY(0)
        0x280b0000,                                      #        cmplwi r11,0
        0x4182000c,                                      #        beq fail
        0x7d6903a6,                                      #        mtctr r11
        0x4e800420,                                      #        bctr   (the emulator returns to our caller)
        0x3860ffff,                                      # fail:  li r3,-1
        0x4e800020,                                      #        blr
    ]
    assert len(code) * 4 == STUBS
    for i in range(n):                                   # stub i: li r12,i; b check
        at = STUBS + 8 * i
        code += [0x39800000 | i, branch(at + 4, CHECK)]
    for j, f in enumerate(record):                       # through the record: li r12,TABLE_CALL+f; b check
        at = TSTUBS + 8 * j
        if f is None:
            code += [0x38600000, 0x4e800020]             # the unused slot: li r3,0; blr
        else:
            code += [0x39800000 | TABLE_CALL | f, branch(at + 4, CHECK)]
    code = struct.pack(">%dI" % len(code), *code)

    # Data: TVECTs of init and term, glc_cc, a TVECT per call, then the
    # context record that glc_cc points to (with a spare 64 bytes, as
    # Apple's has more fields) and the TVECTs of its slots
    # INIT_TV and TERM_TV are what the loader is given: it calls through
    # the TVECTs there, not to INIT and TERM in the code
    INIT_TV, TERM_TV, GLC_CC, TVECTS = 0, 8, 16, 24
    RECORD = TVECTS + 8 * n
    SPARE = RECORD + 4 + 4 * len(record)
    TTVECTS = SPARE + 64
    data = struct.pack(">5I", INIT, 0, TERM, 0, RECORD) + bytes(4)
    data += b"".join(struct.pack(">2I", STUBS + 8 * i, 0) for i in range(n))
    data += bytes(4) + b"".join(struct.pack(">I", TTVECTS + 8 * j) for j in range(len(record)))
    data += bytes(64)
    data += b"".join(struct.pack(">2I", TSTUBS + 8 * j, 0) for j in range(len(record)))

    relocs = (macfile.tvect_relocs(2)                         # init and term: code address, data address
              + macfile.data_relocs(1)                        # glc_cc: a data address
              + macfile.skip_relocs(TVECTS - GLC_CC - 4)      # its padding
              + macfile.tvect_relocs(n)
              + macfile.skip_relocs(4)                        # the record's first word
              + macfile.data_relocs(len(record))              # its slots: data addresses
              + macfile.skip_relocs(64)                       # the spare bytes
              + macfile.tvect_relocs(len(record)))

    exports = [(name.encode(), TVECTS + 8 * i) for i, (name, _, _) in enumerate(funcs)]
    exports.append((b"glc_cc", GLC_CC, macfile.SYMBOL_DATA))
    return macfile.container(code, data, len(data), relocs, [], exports, init=INIT_TV, term=TERM_TV,
                             current_version=CURRENT_VERSION, old_def_version=OLD_DEF_VERSION)


def resource_fork():
    return macfile.resource_fork([(b"cfrg", 0, macfile.cfrg(FRAGMENT, macfile.CFRG_LIBRARY,
                                                            CURRENT_VERSION, OLD_DEF_VERSION))])


def build(funcs, stamp):
    """The MacBinary file; stamp is its time in seconds since 1904"""
    return macfile.macbinary(NAME, b"shlb", b"????", pef(funcs), resource_fork(), stamp)


def inc(funcs):
    out = ["// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.",
           "// Made by tools/gl/mkgllib.py from tools/gl/functions.txt: do not edit.",
           "// GL_FUNCTION(number, name, return type, argument types); the letters are",
           "// explained in tools/gl/mkfunctions.py.", ""]
    for i, (name, ret, args) in enumerate(funcs):
        out.append("GL_FUNCTION(%d, %s, '%s', \"%s\")" % (i, name, ret, args))
    return "\n".join(out) + "\n"


def check_hash(path):
    # Every export key word of a real library must equal our hash of its name
    b = open(path, "rb").read(); o = b.index(b"Joy!peff")
    secn, = struct.unpack(">H", b[o + 32:o + 34])
    for i in range(secn):
        f = struct.unpack(">iIIIIIB", b[o + 40 + 28 * i:o + 65 + 28 * i])
        if f[6] == 4:
            L = o + f[5]
    h = struct.unpack(">iIiIiIIIIIIIII", b[L:L + 56])
    stro, hoff, power, nexp = h[10], h[11], h[12], h[13]
    keyo = L + hoff + 4 * (1 << power); symo = keyo + 4 * nexp
    bad = 0
    for k in range(nexp):
        word, = struct.unpack(">I", b[keyo + 4 * k:keyo + 4 * k + 4])
        cn, = struct.unpack(">I", b[symo + 10 * k:symo + 10 * k + 4])
        p = L + stro + (cn & 0xffffff)
        name = b[p:p + (word >> 16)]
        if macfile.hash_word(name) != word:
            bad += 1
            print("mismatch", name, hex(word), hex(macfile.hash_word(name)))
    print("%d exports, %d mismatches" % (nexp, bad))
    return bad == 0


if __name__ == "__main__":
    if len(sys.argv) > 2 and sys.argv[1] == "--check-hash":
        sys.exit(0 if check_hash(sys.argv[2]) else 1)
    src = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "functions.txt")
    out = sys.argv[2] if len(sys.argv) > 2 else "SheepRazor OpenGL.bin"
    inc_out = sys.argv[3] if len(sys.argv) > 3 else os.path.join(HERE, "..", "..", "SheepRazor", "src", "opengl", "gl_functions.inc")
    funcs = read_functions(src)
    with open(out, "wb") as f:
        f.write(build(funcs, int(time.time()) + macfile.MAC_EPOCH))
    with open(inc_out, "w") as f:
        f.write(inc(funcs))
    print("wrote", out, "and", os.path.normpath(inc_out), "with", len(funcs), "calls, layout 0x%08x" % layout(funcs))
