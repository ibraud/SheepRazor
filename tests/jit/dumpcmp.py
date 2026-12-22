#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Compares two SS_JIT_DUMP files of the AArch64 JIT.

    dumpcmp.py BEFORE AFTER

A dump is, for each block compiled: the guest PC and the byte count
(two 32-bit words), the host address of the code (64 bits) and the
code. The two runs must have compiled the same blocks in the same
order, as tests/isa/run.sh and the self-tests do. Host addresses that
the code loads (MOVZ and MOVK runs whose value is above 4 GB: helpers
and tables) differ from run to run, and are compared only as being
there. Exit 0 when every block's code is otherwise the same.
"""
import struct
import sys


def blocks(path):
    data = open(path, "rb").read()
    at = 0
    out = []
    while at + 16 <= len(data):
        pc, size, host = struct.unpack_from("<IIQ", data, at)
        at += 16
        out.append((pc, struct.unpack_from("<%dI" % (size // 4), data, at)))
        at += size
    return out


def normal(words):
    """The words, with each load of a host address replaced by a mark."""
    out = []
    i = 0
    while i < len(words):
        w = words[i]
        run = 1
        if w & 0xFF800000 == 0xD2800000:
            rd = w & 31
            value = ((w >> 5) & 0xFFFF) << (16 * ((w >> 21) & 3))
            while i + run < len(words) and words[i + run] & 0xFF80001F == 0xF2800000 | rd:
                k = words[i + run]
                sh = 16 * ((k >> 21) & 3)
                value = (value & ~(0xFFFF << sh)) | (((k >> 5) & 0xFFFF) << sh)
                run += 1
            # Guest memory's base is a fixed number with zero low words
            if value >= 1 << 32 and value & 0xFFFFFFFF:
                out.append("address -> x%d" % rd)
                i += run
                continue
        if run > 1:
            out.extend("%08x" % k for k in words[i:i + run])
            i += run
            continue
        if w & 0xFF800000 == 0xF2800000 and (w >> 21) & 3:
            # A MOVK alone: the rest of an address whose first word a
            # chained exit replaced with its branch
            out.append("part of an address -> x%d" % (w & 31))
        else:
            out.append("%08x" % w)
        i += 1
    return out


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    a, b = blocks(sys.argv[1]), blocks(sys.argv[2])
    bad = 0
    if len(a) != len(b):
        print("blocks: %d and %d" % (len(a), len(b)))
        bad += 1
    for n, ((pa, wa), (pb, wb)) in enumerate(zip(a, b)):
        if pa != pb:
            print("block %d: at %08x and %08x" % (n, pa, pb))
            bad += 1
            break
        na, nb = normal(wa), normal(wb)
        if na != nb:
            bad += 1
            if bad <= 10:
                first = next((i for i, (x, y) in enumerate(zip(na, nb)) if x != y), min(len(na), len(nb)))
                print("block %d at %08x: %d and %d words, first difference at word %d: %s and %s" % (
                    n, pa, len(na), len(nb), first,
                    na[first] if first < len(na) else "end", nb[first] if first < len(nb) else "end"))
    print("%d blocks, %d differ" % (min(len(a), len(b)), bad))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
