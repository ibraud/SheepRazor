#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make the RAVE engine plug-in that the guest loads.

The guest's RAVE library loads every file of type 'shlb', creator 'tnsl' in
the Extensions folder as a PowerPC code fragment. This one holds seven
instructions: its initialisation routine jumps to the address the emulator
keeps at XLM_RAVE_ENTRY, and the engine itself is in the emulator
(SheepRazor/src/rave/rave.cpp). Without the emulator's entry the routine
fails and the guest ignores the file.

Output is a MacBinary II file. Put it into a disk image with
    hcopy -m "SheepRazor RAVE.bin" ":System Folder:Extensions:"

The layout of the data section must match include/rave.h.
"""

import os
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "common"))
import macfile      # noqa: E402  (PEF container, resource fork, MacBinary)

XLM_RAVE_ENTRY = 0x28dc
METHOD_COUNT = 64
DATA_INIT = 16                        # Two imports and the init routine's TVECT
DATA_SIZE = DATA_INIT + 8 * METHOD_COUNT
NAME = b"SheepRazor RAVE"
LIBRARY = "QuickDraw™ 3D Accelerator".encode("mac_roman")
IMPORTS = [b"QARegisterEngine", b"QARegisterDrawMethod"]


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

    relocs = macfile.import_relocs(len(IMPORTS)) + macfile.tvect_relocs(1)
    return macfile.container(code, data, DATA_SIZE, relocs, [(LIBRARY, IMPORTS)], [], init=DATA_INIT - 8)


def resource_fork():
    return macfile.resource_fork([(b"cfrg", 0, macfile.cfrg(NAME, macfile.CFRG_LIBRARY))])


def build(stamp):
    """The MacBinary file; stamp is its time in seconds since 1904"""
    return macfile.macbinary(NAME, b"shlb", b"tnsl", pef(), resource_fork(), stamp)


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "SheepRazor RAVE.bin"
    with open(out, "wb") as f:
        f.write(build(int(time.time()) + macfile.MAC_EPOCH))
    print("wrote", out)
