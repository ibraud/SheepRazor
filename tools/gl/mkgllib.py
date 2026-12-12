#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make the OpenGL library that the guest loads in place of Apple's.

    mkgllib.py [functions.txt] [out.bin] [gl_functions.inc]
    mkgllib.py --check-hash PEF     compare our export hashing with a real library's

The library is a PowerPC code fragment named "OpenGLLibrary", exporting
every gl and agl call of Mac OS 9's OpenGL. Each export is a stub that puts
its number in r12 and jumps to the address the emulator keeps at
XLM_OPENGL_ENTRY; the emulator does the work (SheepRazor/src/opengl) and
returns to the caller. Without the emulator's entry the library refuses to
load, as if OpenGL were not installed.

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


def pad(b, n):
    return b + bytes(-len(b) % n)


def hash_word(name):
    # PEFComputeHashWord from the PEF documentation
    h = 0
    for c in name:
        h = ((h << 1) - (h >> 16)) ^ c
        h = (h + 0x80000000) % 0x100000000 - 0x80000000     # keep it a signed 32-bit value
    return (len(name) << 16) | ((h ^ (h >> 16)) & 0xffff)


def hash_index(word, power):
    return (word ^ (word >> power)) & ((1 << power) - 1)


def read_functions(path):
    funcs = []
    for line in open(path):
        f = line.split()
        if f:
            funcs.append((f[0], f[1], "" if f[2] == "-" else f[2]))
    return funcs


def branch(frm, to):
    return 0x48000000 | ((to - frm) & 0x03fffffc)


EXTENSIONS = (["glBlendColorEXT", "glBlendEquationEXT", "glLockArraysEXT", "glUnlockArraysEXT",
               "glClientActiveTextureARB", "glActiveTextureARB"] +
              ["glMultiTexCoord%d%sARB" % (n, t) for n in (1, 2, 3, 4)
               for t in ("d", "dv", "f", "fv", "i", "iv", "s", "sv")])


def record_slots(funcs):
    # The context record's calls: each is a number of FUNCS, or None
    names = [name for name, _, _ in funcs]
    core = sorted(n for n in names if n.startswith("gl") and not n.endswith(("ARB", "EXT")))
    assert len(core) == 336 and core.index("glBegin") == 4 and core.index("glFrustum") == 96
    assert core.index("glVertex3f") == 320 and core.index("glTranslated") == 308
    return [names.index(n) for n in core] + [None] + [names.index(n) for n in EXTENSIONS]


def pef(funcs):
    n = len(funcs)
    record = record_slots(funcs)
    INIT, TERM, CHECK, STUBS = 0, 8, 16, 44
    TSTUBS = STUBS + 8 * n
    code = [
        0x39800000 | n, branch(4, CHECK),                # init:  li r12,n;   b check
        0x39800000 | (n + 1), branch(12, CHECK),         # term:  li r12,n+1; b check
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
    GLC_CC, TVECTS = 16, 24
    RECORD = TVECTS + 8 * n
    SPARE = RECORD + 4 + 4 * len(record)
    TTVECTS = SPARE + 64
    data = struct.pack(">5I", INIT, 0, TERM, 0, RECORD) + bytes(4)
    data += b"".join(struct.pack(">2I", STUBS + 8 * i, 0) for i in range(n))
    data += bytes(4) + b"".join(struct.pack(">I", TTVECTS + 8 * j) for j in range(len(record)))
    data += bytes(64)
    data += b"".join(struct.pack(">2I", TSTUBS + 8 * j, 0) for j in range(len(record)))

    def runs(op, count):
        out = b""
        while count:
            run = min(count, 512)
            out += struct.pack(">H", op | (run - 1))
            count -= run
        return out

    relocs = struct.pack(">3H", 0x4600 | 1,              # two TVECTs: code address, data address
                         0x4200,                         # glc_cc: a data address
                         0x8000 | (TVECTS - GLC_CC - 5)) # its padding
    relocs += runs(0x4600, n)
    relocs += struct.pack(">H", 0x8000 | 3)              # the record's first word
    relocs += runs(0x4200, len(record))                  # its slots: data addresses
    relocs += struct.pack(">H", 0x8000 | 63)             # the spare bytes
    relocs += runs(0x4600, len(record))

    # Exports, ordered by hash slot
    exports = [(name.encode(), 2, TVECTS + 8 * i) for i, (name, _, _) in enumerate(funcs)]
    exports.append((b"glc_cc", 1, GLC_CC))
    power = max(1, (len(exports) // 2).bit_length() - 1)
    keyed = sorted(exports, key=lambda e: hash_index(hash_word(e[0]), power))
    strings = b""
    keys, syms = b"", b""
    for name, cls, value in keyed:
        off = len(strings); strings += name
        keys += struct.pack(">I", hash_word(name))
        syms += struct.pack(">IIh", (cls << 24) | off, value, 1)
    slots = [hash_index(hash_word(e[0]), power) for e in keyed]
    table = b""
    for s in range(1 << power):
        count = slots.count(s)
        first = slots.index(s) if count else 0
        table += struct.pack(">I", (count << 18) | first)

    reloc_hdr = struct.pack(">2H2I", 1, 0, len(relocs) // 2, 0)     # for section 1
    reloc_off = 56 + len(reloc_hdr)
    strings_off = reloc_off + len(pad(relocs, 4))
    hash_off = strings_off + len(pad(strings, 4))
    header = struct.pack(">iIiIiI8I",
        -1, 0,                         # no main routine
        1, INIT,                       # init: TVECT in section 1
        1, TERM,                       # term: likewise
        0, 0, 1, reloc_off, strings_off, hash_off, power, len(keyed))
    loader = header + reloc_hdr + pad(relocs, 4) + pad(strings, 4) + table + keys + syms

    sections = [
        # kind, sharing, total, unpacked, contents
        (0, 4, len(code), len(code), code),          # code, shared
        (1, 1, len(data), len(data), data),          # data, one copy per application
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
                            0, OLD_DEF_VERSION, 0, CURRENT_VERSION, len(sections), 2, 0)
    return container + heads + body


def resource_fork():
    # One 'cfrg' 0: a single PowerPC library, the whole data fork
    # architecture, reserved, update level, current and oldest compatible
    # versions, two usage words, usage (import library), where (data fork),
    # offset and length (0: the whole fork), two where words, extension count
    head = struct.pack(">4sHBBIIIHBBIIIHH", b"pwpc", 0, 0, 0, CURRENT_VERSION, OLD_DEF_VERSION,
                       0, 0, 0, 1, 0, 0, 0, 0, 0)
    size = len(pad(head + bytes(2) + bytes([len(FRAGMENT)]) + FRAGMENT, 4))
    member = pad(head + struct.pack(">H", size) + bytes([len(FRAGMENT)]) + FRAGMENT, 4)
    cfrg = struct.pack(">8I", 0, 0, 1, 0, 0, 0, 0, 1) + member

    data = struct.pack(">I", len(cfrg)) + cfrg
    type_list = struct.pack(">H", 0) + struct.pack(">4sHH", b"cfrg", 0, 10)
    ref_list = struct.pack(">hHI", 0, 0xffff, 0) + bytes(4)
    map_len = 28 + len(type_list) + len(ref_list)
    head = struct.pack(">4I", 256, 256 + len(data), len(data), map_len)
    rmap = head + bytes(8) + struct.pack(">2H", 28, map_len) + type_list + ref_list
    return head + bytes(240) + data + rmap


def crc16(b):
    crc = 0
    for byte in b:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021 if crc & 0x8000 else crc << 1) & 0xffff
    return crc


def macbinary(data, rsrc):
    stamp = int(time.time()) + 2082844800          # seconds since 1904
    h = bytearray(128)
    h[1] = len(NAME); h[2:2 + len(NAME)] = NAME
    h[65:69] = b"shlb"; h[69:73] = b"????"
    struct.pack_into(">II", h, 83, len(data), len(rsrc))
    struct.pack_into(">II", h, 91, stamp & 0xffffffff, stamp & 0xffffffff)
    h[122] = 129; h[123] = 129
    struct.pack_into(">H", h, 124, crc16(bytes(h[:124])))
    return bytes(h) + pad(data, 128) + pad(rsrc, 128)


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
        if hash_word(name) != word:
            bad += 1
            print("mismatch", name, hex(word), hex(hash_word(name)))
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
        f.write(macbinary(pef(funcs), resource_fork()))
    with open(inc_out, "w") as f:
        f.write(inc(funcs))
    print("wrote", out, "and", os.path.normpath(inc_out), "with", len(funcs), "calls")
