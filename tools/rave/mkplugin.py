#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make the RAVE engine plug-in that the guest loads.

The guest's RAVE library loads every file of type 'shlb', creator 'tnsl' in
the Extensions folder as a PowerPC code fragment. This one holds seven
instructions: its initialisation routine jumps to the address the emulator
keeps at XLM_RAVE_ENTRY, and the engine itself is in the emulator
(SheepShaver/src/rave/rave.cpp). Without the emulator's entry the routine
fails and the guest ignores the file.

Output is a MacBinary II file. Put it into a disk image with
    hcopy -m "SheepRazor RAVE.bin" ":System Folder:Extensions:"

The layout of the data section must match include/rave.h.
"""

import struct
import sys
import time

XLM_RAVE_ENTRY = 0x28dc
METHOD_COUNT = 64
DATA_INIT = 16                        # Two imports and the init routine's TVECT
DATA_SIZE = DATA_INIT + 8 * METHOD_COUNT
NAME = b"SheepRazor RAVE"
LIBRARY = "QuickDraw™ 3D Accelerator".encode("mac_roman")
IMPORTS = [b"QARegisterEngine", b"QARegisterDrawMethod"]


def pad(b, n):
    return b + bytes(-len(b) % n)


def pef():
    code = struct.pack(">7I",
        0x81800000 | XLM_RAVE_ENTRY,   # lwz    r12,XLM_RAVE_ENTRY(0)
        0x280c0000,                    # cmplwi r12,0
        0x4182000c,                    # beq    fail
        0x7d8903a6,                    # mtctr  r12
        0x4e800420,                    # bctr          (the emulator returns to our caller)
        0x3860ffff,                    # fail: li r3,-1
        0x4e800020)                    # blr

    # Data: the two imported TVECT addresses, then our init routine's TVECT
    # (code offset 0, data offset 0), both filled in by relocations
    data = bytes(DATA_INIT)

    strings = b""
    lib_name = len(strings); strings += LIBRARY + b"\0"
    sym_names = []
    for s in IMPORTS:
        sym_names.append(len(strings)); strings += s + b"\0"

    relocs = struct.pack(">2H",
        0x4a00 | (len(IMPORTS) - 1),   # the next words are the imports, in order
        0x4600)                        # then one TVECT: code address, data address

    libs = struct.pack(">5I2BH", lib_name, 0, 0, len(IMPORTS), 0, 0, 0, 0)
    syms = b"".join(struct.pack(">I", (2 << 24) | n) for n in sym_names)   # class 2: TVECT
    reloc_hdr = struct.pack(">2H2I", 1, 0, len(relocs) // 2, 0)            # for section 1

    reloc_off = 56 + len(libs) + len(syms) + len(reloc_hdr)
    strings_off = reloc_off + len(pad(relocs, 4))
    hash_off = strings_off + len(pad(strings, 4))
    header = struct.pack(">iIiIiI8I",
        -1, 0,                         # no main routine
        1, 8,                          # init: the TVECT at data offset 8
        -1, 0,                         # no termination routine
        1, len(IMPORTS), 1, reloc_off, strings_off, hash_off,
        0, 0)                          # export hash table of one empty slot, no exports
    loader = header + libs + syms + reloc_hdr + pad(relocs, 4) + pad(strings, 4) + bytes(4)

    sections = [
        # kind, sharing, total, unpacked, contents
        (0, 4, len(code), len(code), code),          # code, shared
        (1, 1, DATA_SIZE, len(data), data),          # data, one copy per application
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
    # One 'cfrg' 0: a single PowerPC library, the whole data fork
    # architecture, reserved, update level, current and oldest compatible
    # versions, two usage words, usage (import library), where (data fork),
    # offset and length (0: the whole fork), two where words, extension count
    head = struct.pack(">4sHBBIIIHBBIIIHH", b"pwpc", 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0)
    size = len(pad(head + bytes(2) + bytes([len(NAME)]) + NAME, 4))
    member = pad(head + struct.pack(">H", size) + bytes([len(NAME)]) + NAME, 4)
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
    h[65:69] = b"shlb"; h[69:73] = b"tnsl"
    struct.pack_into(">II", h, 83, len(data), len(rsrc))
    struct.pack_into(">II", h, 91, stamp & 0xffffffff, stamp & 0xffffffff)
    h[122] = 129; h[123] = 129
    struct.pack_into(">H", h, 124, crc16(bytes(h[:124])))
    return bytes(h) + pad(data, 128) + pad(rsrc, 128)


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "SheepRazor RAVE.bin"
    with open(out, "wb") as f:
        f.write(macbinary(pef(), resource_fork()))
    print("wrote", out)
