#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make SRBench, a CPU-bound PowerPC application for timing the JIT.

The application runs four kernels, one after the other, and times each
with the time base (mftb):

    0 fib       recursive Fibonacci: bl, blr, stack frames, as compiled C
    1 dispatch  a byte-code loop calling eight handlers through a table
                (mtctr, bctrl, blr), as an interpreter or a virtual call
    2 mandel    a Mandelbrot set in double precision (fmul, fadd, fsub,
                fmadd, fcmpu)
    3 crc       a table-driven CRC-32 over a 64 KB buffer (lbzx, lwzx,
                rlwinm, xor)

It makes no Toolbox calls until it is done. Results are in its data
section: the word 'SRBM', the number of kernels done, then for each kernel
the time base ticks it took and its checksum. While it runs, the low-memory
ApplScratch (0x0A78) holds 'SRBM' and the address of those results, for
benchread.py to read over the testctl channel. When the last kernel is
done it waits three seconds, so that they can be read, clears ApplScratch
and calls ExitToShell.

The checksums printed by --expect are computed here in Python; a run whose
checksums differ has been miscomputed.

Output is a MacBinary II file:
    hcopy -m SRBench.bin ":System Folder:Startup Items:"
"""

import argparse
import math
import struct
import sys
import time
import zlib

NAME = b"SRBench"

# Data section layout
D_EXIT = 0         # imported TVECT pointer: ExitToShell
D_MAIN = 4         # our main TVECT: code address, data address
D_CONST = 16       # doubles: 4.0, x0, y0, dx, dy, 0.0
D_PROG = 64        # 256 opcode bytes for the dispatch kernel
D_RES = 320        # results: magic, kernels done, then (ticks, checksum) x 4
D_INIT = 384       # initialised data ends here; the rest is zero-filled
D_HTAB = 384       # eight handler addresses, filled in at run time
D_ARR = 512        # 256 words used by one handler
D_CRCTAB = 2048    # 256 words
D_BUF = 4096       # 64 KB
BUF_SIZE = 65536
DATA_SIZE = D_BUF + BUF_SIZE

MAGIC = 0x5352424d             # 'SRBM'
APPL_SCRATCH = 0x0a78
HOLD_TICKS = 75000000          # 3 s of the 25 MHz time base

MANDEL_W, MANDEL_H, MANDEL_IT = 128, 128, 256
X0, Y0, SPAN = -2.0, -1.25, 2.5


# ---------------------------------------------------------------- assembler

class Asm:
    def __init__(self):
        self.items = []        # (kind, value)
        self.labels = {}

    def pc(self):
        return 4 * sum(1 for k, _ in self.items if k == "w")

    def label(self, name):
        assert name not in self.labels, name
        self.labels[name] = self.pc()

    def w(self, word):
        self.items.append(("w", lambda here: word))

    def wl(self, fn):
        self.items.append(("w", fn))

    def assemble(self):
        out, here = [], 0
        for _, fn in self.items:
            out.append(fn(here) & 0xffffffff)
            here += 4
        return struct.pack(">%dI" % len(out), *out)

    # --- encodings
    @staticmethod
    def D(op, rt, ra, d):
        return (op << 26) | (rt << 21) | (ra << 16) | (d & 0xffff)

    @staticmethod
    def X(op, rt, ra, rb, xo, rc=0):
        return (op << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (xo << 1) | rc

    def addi(self, rt, ra, v): self.w(self.D(14, rt, ra, v))
    def li(self, rt, v): self.addi(rt, 0, v)
    def lis(self, rt, v): self.w(self.D(15, rt, 0, v))
    def addic_(self, rt, ra, v): self.w(self.D(13, rt, ra, v))
    def ori(self, ra, rs, v): self.w(self.D(24, rs, ra, v))
    def xori(self, ra, rs, v): self.w(self.D(26, rs, ra, v))
    def andi_(self, ra, rs, v): self.w(self.D(28, rs, ra, v))
    def cmpwi(self, crf, ra, v): self.w(self.D(11, crf << 2, ra, v))
    def cmplwi(self, crf, ra, v): self.w(self.D(10, crf << 2, ra, v))
    def lwz(self, rt, d, ra): self.w(self.D(32, rt, ra, d))
    def lbz(self, rt, d, ra): self.w(self.D(34, rt, ra, d))
    def stw(self, rs, d, ra): self.w(self.D(36, rs, ra, d))
    def stwu(self, rs, d, ra): self.w(self.D(37, rs, ra, d))
    def lfd(self, ft, d, ra): self.w(self.D(50, ft, ra, d))
    def lwzx(self, rt, ra, rb): self.w(self.X(31, rt, ra, rb, 23))
    def lbzx(self, rt, ra, rb): self.w(self.X(31, rt, ra, rb, 87))
    def stwx(self, rs, ra, rb): self.w(self.X(31, rs, ra, rb, 151))
    def add(self, rt, ra, rb): self.w(self.X(31, rt, ra, rb, 266))
    def subf(self, rt, ra, rb): self.w(self.X(31, rt, ra, rb, 40))
    def mullw(self, rt, ra, rb): self.w(self.X(31, rt, ra, rb, 235))
    def neg(self, rt, ra): self.w(self.X(31, rt, ra, 0, 104))
    def xor(self, ra, rs, rb): self.w(self.X(31, rs, ra, rb, 316))
    def or_(self, ra, rs, rb): self.w(self.X(31, rs, ra, rb, 444))
    def nor(self, ra, rs, rb): self.w(self.X(31, rs, ra, rb, 124))
    def mr(self, ra, rs): self.or_(ra, rs, rs)
    def cmpw(self, crf, ra, rb): self.w(self.X(31, crf << 2, ra, rb, 0))
    def cmplw(self, crf, ra, rb): self.w(self.X(31, crf << 2, ra, rb, 32))

    def rlwinm(self, ra, rs, sh, mb, me):
        self.w((21 << 26) | (rs << 21) | (ra << 16) | (sh << 11) | (mb << 6) | (me << 1))

    def slwi(self, ra, rs, n): self.rlwinm(ra, rs, n, 0, 31 - n)
    def srwi(self, ra, rs, n): self.rlwinm(ra, rs, 32 - n, n, 31)
    def rotlwi(self, ra, rs, n): self.rlwinm(ra, rs, n, 0, 31)

    def spr(self, xo, r, n):
        self.w((31 << 26) | (r << 21) | ((n & 31) << 16) | ((n >> 5) << 11) | (xo << 1))

    def mflr(self, rt): self.spr(339, rt, 8)
    def mtlr(self, rs): self.spr(467, rs, 8)
    def mtctr(self, rs): self.spr(467, rs, 9)
    def mftb(self, rt): self.spr(371, rt, 268)

    def blr(self): self.w(0x4e800020)
    def bctrl(self): self.w(0x4e800421)

    def b(self, target, lk=0):
        self.wl(lambda here: (18 << 26) | ((self.labels[target] - here) & 0x3fffffc) | lk)

    def bl(self, target): self.b(target, 1)

    def bc(self, bo, bi, target):
        self.wl(lambda here: (16 << 26) | (bo << 21) | (bi << 16) | ((self.labels[target] - here) & 0xfffc))

    def blt(self, target, crf=0): self.bc(12, 4 * crf + 0, target)
    def bgt(self, target, crf=0): self.bc(12, 4 * crf + 1, target)
    def beq(self, target, crf=0): self.bc(12, 4 * crf + 2, target)
    def bne(self, target, crf=0): self.bc(4, 4 * crf + 2, target)

    def fa(self, xo, ft, fa_, fb, fc):
        self.w((63 << 26) | (ft << 21) | (fa_ << 16) | (fb << 11) | (fc << 6) | (xo << 1))

    def fadd(self, ft, fa_, fb): self.fa(21, ft, fa_, fb, 0)
    def fsub(self, ft, fa_, fb): self.fa(20, ft, fa_, fb, 0)
    def fmul(self, ft, fa_, fc): self.fa(25, ft, fa_, 0, fc)
    def fmadd(self, ft, fa_, fc, fb): self.fa(29, ft, fa_, fb, fc)   # ft = fa * fc + fb
    def fmr(self, ft, fb): self.w(self.X(63, ft, 0, fb, 72))
    def fcmpu(self, crf, fa_, fb): self.w(self.X(63, crf << 2, fa_, fb, 0))

    def li32(self, rt, v):
        self.lis(rt, (v >> 16) & 0xffff)
        self.ori(rt, rt, v & 0xffff)


# ---------------------------------------------------------------- program

def program_bytes():
    """The dispatch kernel's 256 opcodes, 0 to 7, from a fixed LCG"""
    x, out = 1, bytearray()
    for _ in range(256):
        x = (x * 1103515245 + 12345) & 0x7fffffff
        out.append((x >> 16) & 7)
    return bytes(out)


def code(p):
    a = Asm()
    RES = D_RES

    def record(k):
        a.mftb(16)
        a.subf(16, 15, 16)
        a.stw(16, RES + 8 + 8 * k, 2)
        a.stw(3, RES + 12 + 8 * k, 2)
        a.li(0, k + 1)
        a.stw(0, RES + 4, 2)

    a.label("main")
    a.mflr(0)
    a.stw(0, 8, 1)
    a.stwu(1, -128, 1)
    a.li32(0, MAGIC)
    a.stw(0, RES, 2)
    a.li(5, 0)
    a.stw(5, RES + 4, 2)
    a.addi(6, 2, RES)
    a.stw(6, APPL_SCRATCH + 4, 0)
    a.stw(0, APPL_SCRATCH, 0)

    # 0: fib
    a.mftb(15)
    a.li(3, p.fib)
    a.bl("fib")
    record(0)

    # 1: dispatch. Handler addresses go into the table at run time.
    a.bl("getpc")
    a.label("getpc")
    a.mflr(4)
    a.addi(23, 2, D_HTAB)
    for k in range(8):
        a.wl(lambda here, k=k: Asm.D(14, 5, 4, a.labels["h%d" % k] - a.labels["getpc"]))
        a.stw(5, 4 * k, 23)
    a.addi(22, 2, D_PROG)
    a.li(3, 0)
    a.li(4, 0x1234)
    a.li32(20, p.dispatch)
    a.li(21, 0)
    a.mftb(15)
    a.label("d_loop")
    a.lbzx(5, 22, 21)
    a.slwi(5, 5, 2)
    a.lwzx(12, 23, 5)
    a.mtctr(12)
    a.bctrl()
    a.addi(21, 21, 1)
    a.rlwinm(21, 21, 0, 24, 31)
    a.addic_(20, 20, -1)
    a.bne("d_loop")
    a.xor(3, 3, 4)
    record(1)

    # 2: mandel
    a.lfd(1, D_CONST + 0, 2)
    a.lfd(3, D_CONST + 8, 2)
    a.lfd(4, D_CONST + 16, 2)
    a.lfd(5, D_CONST + 24, 2)
    a.lfd(6, D_CONST + 32, 2)
    a.lfd(7, D_CONST + 40, 2)
    a.li(3, 0)
    a.li(24, p.mandel)
    a.mftb(15)
    a.label("m_pass")
    a.fmr(9, 4)
    a.li(25, MANDEL_H)
    a.label("m_row")
    a.fmr(8, 3)
    a.li(26, MANDEL_W)
    a.label("m_col")
    a.fmr(10, 7)
    a.fmr(11, 7)
    a.li(27, MANDEL_IT)
    a.label("m_it")
    a.fmul(12, 10, 10)
    a.fmul(13, 11, 11)
    a.fadd(0, 12, 13)
    a.fcmpu(1, 0, 1)
    a.bgt("m_esc", 1)
    a.fadd(0, 10, 10)
    a.fmadd(11, 0, 11, 9)
    a.fsub(10, 12, 13)
    a.fadd(10, 10, 8)
    a.addic_(27, 27, -1)
    a.bne("m_it")
    a.label("m_esc")
    a.add(3, 3, 27)
    a.fadd(8, 8, 5)
    a.addic_(26, 26, -1)
    a.bne("m_col")
    a.fadd(9, 9, 6)
    a.addic_(25, 25, -1)
    a.bne("m_row")
    a.addic_(24, 24, -1)
    a.bne("m_pass")
    record(2)

    # 3: crc
    a.mftb(15)
    a.addi(28, 2, D_CRCTAB)
    a.addi(29, 2, D_BUF)
    a.lis(30, BUF_SIZE >> 16)
    a.li32(9, 0xedb88320)
    a.li(5, 0)
    a.label("c_tab")
    a.mr(6, 5)
    a.li(7, 8)
    a.label("c_bit")
    a.andi_(8, 6, 1)
    a.srwi(6, 6, 1)
    a.beq("c_nox")
    a.xor(6, 6, 9)
    a.label("c_nox")
    a.addic_(7, 7, -1)
    a.bne("c_bit")
    a.slwi(8, 5, 2)
    a.stwx(6, 28, 8)
    a.addi(5, 5, 1)
    a.cmpwi(0, 5, 256)
    a.blt("c_tab")
    a.li32(10, 1664525)
    a.li32(11, 1013904223)
    a.li(6, 12345)
    a.li(5, 0)
    a.label("c_fill")
    a.mullw(6, 6, 10)
    a.add(6, 6, 11)
    a.stwx(6, 29, 5)
    a.addi(5, 5, 4)
    a.cmplw(0, 5, 30)
    a.blt("c_fill")
    a.li(3, -1)
    a.li(24, p.crc)
    a.label("c_pass")
    a.li(5, 0)
    a.label("c_byte")
    a.lbzx(6, 29, 5)
    a.xor(6, 6, 3)
    a.rlwinm(6, 6, 2, 22, 29)
    a.lwzx(6, 28, 6)
    a.srwi(3, 3, 8)
    a.xor(3, 3, 6)
    a.addi(5, 5, 1)
    a.cmplw(0, 5, 30)
    a.blt("c_byte")
    a.addic_(24, 24, -1)
    a.bne("c_pass")
    a.nor(3, 3, 3)
    record(3)

    # Hold for the reader, clear ApplScratch, ExitToShell
    a.mftb(15)
    a.li32(17, HOLD_TICKS)
    a.label("hold")
    a.mftb(16)
    a.subf(16, 15, 16)
    a.cmplw(0, 16, 17)
    a.blt("hold")
    a.li(0, 0)
    a.stw(0, APPL_SCRATCH, 0)
    a.stw(0, APPL_SCRATCH + 4, 0)
    a.lwz(12, D_EXIT, 2)
    a.lwz(0, 0, 12)
    a.stw(2, 20, 1)
    a.mtctr(0)
    a.lwz(2, 4, 12)
    a.bctrl()
    a.lwz(2, 20, 1)
    a.addi(1, 1, 128)
    a.lwz(0, 8, 1)
    a.mtlr(0)
    a.blr()

    # fib(r3), as a C compiler lays it out
    a.label("fib")
    a.cmpwi(0, 3, 2)
    a.blt("fib_ret")
    a.mflr(0)
    a.stw(0, 8, 1)
    a.stwu(1, -32, 1)
    a.stw(31, 28, 1)
    a.stw(30, 24, 1)
    a.mr(31, 3)
    a.addi(3, 3, -1)
    a.bl("fib")
    a.mr(30, 3)
    a.addi(3, 31, -2)
    a.bl("fib")
    a.add(3, 3, 30)
    a.lwz(30, 24, 1)
    a.lwz(31, 28, 1)
    a.addi(1, 1, 32)
    a.lwz(0, 8, 1)
    a.mtlr(0)
    a.label("fib_ret")
    a.blr()

    # Dispatch handlers: r3, r4 the state, r5-r8 and r0 scratch
    a.label("h0")
    a.add(3, 3, 4)
    a.blr()
    a.label("h1")
    a.xor(3, 3, 4)
    a.rotlwi(4, 4, 5)
    a.blr()
    a.label("h2")
    a.mullw(4, 4, 3)
    a.addi(4, 4, 7)
    a.blr()
    a.label("h3")
    a.srwi(6, 3, 3)
    a.add(4, 4, 6)
    a.blr()
    a.label("h4")
    a.rlwinm(6, 3, 0, 22, 29)
    a.addi(7, 2, D_ARR)
    a.lwzx(8, 7, 6)
    a.add(8, 8, 4)
    a.stwx(8, 7, 6)
    a.mr(3, 8)
    a.blr()
    a.label("h5")
    a.cmpw(0, 3, 4)
    a.blt("h5_lt")
    a.subf(3, 4, 3)
    a.blr()
    a.label("h5_lt")
    a.subf(4, 3, 4)
    a.blr()
    a.label("h6")
    a.mflr(0)
    a.stw(0, 8, 1)
    a.stwu(1, -32, 1)
    a.addi(3, 3, 1)
    a.bl("h0")
    a.addi(1, 1, 32)
    a.lwz(0, 8, 1)
    a.mtlr(0)
    a.blr()
    a.label("h7")
    a.neg(3, 3)
    a.xori(4, 4, 0x5a5a)
    a.blr()

    return a.assemble(), a.labels["main"]


def initial_data():
    d = bytearray(D_INIT)
    struct.pack_into(">6d", d, D_CONST, 4.0, X0, Y0,
                     SPAN / MANDEL_W, SPAN / MANDEL_H, 0.0)
    d[D_PROG:D_PROG + 256] = program_bytes()
    return bytes(d)


# ---------------------------------------------------------------- reference

M32 = 0xffffffff


def expect(p):
    """The checksums each kernel should leave in r3"""
    def fib(n):
        a, b = 0, 1
        for _ in range(n):
            a, b = b, a + b
        return a & M32

    def dispatch():
        prog = program_bytes()
        arr = [0] * 256
        r3, r4 = 0, 0x1234
        for i in range(p.dispatch):
            op = prog[i & 255]
            if op == 0 or op == 6:
                if op == 6:
                    r3 = (r3 + 1) & M32
                r3 = (r3 + r4) & M32
            elif op == 1:
                r3 ^= r4
                r4 = ((r4 << 5) | (r4 >> 27)) & M32
            elif op == 2:
                r4 = (r4 * r3 + 7) & M32
            elif op == 3:
                r4 = (r4 + (r3 >> 3)) & M32
            elif op == 4:
                k = (r3 & 0x3fc) >> 2
                arr[k] = (arr[k] + r4) & M32
                r3 = arr[k]
            elif op == 5:
                if (r3 ^ 0x80000000) < (r4 ^ 0x80000000):
                    r4 = (r4 - r3) & M32
                else:
                    r3 = (r3 - r4) & M32
            else:
                r3 = (-r3) & M32
                r4 ^= 0x5a5a
        return r3 ^ r4

    def mandel():
        dx, dy = SPAN / MANDEL_W, SPAN / MANDEL_H
        total = 0
        ci = Y0
        for _ in range(MANDEL_H):
            cr = X0
            for _ in range(MANDEL_W):
                zr = zi = 0.0
                n = MANDEL_IT
                while True:
                    zr2, zi2 = zr * zr, zi * zi
                    if zr2 + zi2 > 4.0:
                        break
                    zi = math.fma(zr + zr, zi, ci)
                    zr = (zr2 - zi2) + cr
                    n -= 1
                    if n == 0:
                        break
                total += n
                cr += dx
            ci += dy
        return (total * p.mandel) & M32

    def crc():
        tab = []
        for n in range(256):
            c = n
            for _ in range(8):
                c = (c >> 1) ^ 0xedb88320 if c & 1 else c >> 1
            tab.append(c)
        buf = bytearray()
        x = 12345
        for _ in range(BUF_SIZE // 4):
            x = (x * 1664525 + 1013904223) & M32
            buf += struct.pack(">I", x)
        c = M32
        for byte in buf:
            c = tab[(c ^ byte) & 0xff] ^ (c >> 8)
        if (c ^ M32) != zlib.crc32(buf):
            raise AssertionError("CRC table")
        c = 0
        for _ in range(p.crc):
            c = zlib.crc32(buf, c)       # the same CRC, carried on
        return c

    return [fib(p.fib), dispatch(), mandel(), crc()]


# ---------------------------------------------------------------- containers

def pad(b, n):
    return b + bytes(-len(b) % n)


def pef(p):
    text, main = code(p)
    data = initial_data()

    strings = b""
    lib_name = len(strings); strings += b"InterfaceLib\0"
    sym_name = len(strings); strings += b"ExitToShell\0"

    relocs = struct.pack(">2H",
        0x4a00,                        # the next word is the import, ExitToShell
        0x4600)                        # then main's TVECT: code address, data address

    libs = struct.pack(">5I2BH", lib_name, 0, 0, 1, 0, 0, 0, 0)
    syms = struct.pack(">I", (2 << 24) | sym_name)                   # class 2: TVECT
    reloc_hdr = struct.pack(">2H2I", 1, 0, len(relocs) // 2, 0)      # for section 1

    reloc_off = 56 + len(libs) + len(syms) + len(reloc_hdr)
    strings_off = reloc_off + len(pad(relocs, 4))
    hash_off = strings_off + len(pad(strings, 4))
    header = struct.pack(">iIiIiI8I",
        1, D_MAIN,                     # main: the TVECT at data offset 4
        -1, 0,                         # no initialisation routine
        -1, 0,                         # no termination routine
        1, 1, 1, reloc_off, strings_off, hash_off,
        0, 0)                          # export hash table of one empty slot, no exports
    loader = header + libs + syms + reloc_hdr + pad(relocs, 4) + pad(strings, 4) + bytes(4)

    # main's TVECT holds the code offset of main before relocation
    data = bytearray(data)
    struct.pack_into(">I", data, D_MAIN, main)
    data = bytes(data)

    sections = [
        (0, 4, len(text), len(text), text),       # code, shared
        (1, 1, DATA_SIZE, len(data), data),       # data, one copy per process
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
    # 'cfrg' 0: one PowerPC application, the whole data fork (see mkplugin.py)
    head = struct.pack(">4sHBBIIIHBBIIIHH", b"pwpc", 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 0)
    size = len(pad(head + bytes(2) + bytes([len(NAME)]) + NAME, 4))
    member = pad(head + struct.pack(">H", size) + bytes([len(NAME)]) + NAME, 4)
    cfrg = struct.pack(">8I", 0, 0, 1, 0, 0, 0, 0, 1) + member
    # 'SIZE' -1: 32-bit clean, 2 MB preferred and minimum
    size_res = struct.pack(">HII", 0x0080, 2 << 20, 2 << 20)

    resources = [(b"SIZE", -1, size_res), (b"cfrg", 0, cfrg)]
    data, offsets = b"", []
    for _, _, body in resources:
        offsets.append(len(data))
        data += struct.pack(">I", len(body)) + body
    type_list = struct.pack(">H", len(resources) - 1)
    ref_list = b""
    for i, (rtype, rid, _) in enumerate(resources):
        type_list += struct.pack(">4sHH", rtype, 0, 2 + 8 * len(resources) + 12 * i)
        ref_list += struct.pack(">hHI", rid, 0xffff, offsets[i]) + bytes(4)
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
    h[65:69] = b"APPL"; h[69:73] = b"SRbm"
    struct.pack_into(">II", h, 83, len(data), len(rsrc))
    struct.pack_into(">II", h, 91, stamp & 0xffffffff, stamp & 0xffffffff)
    h[122] = 129; h[123] = 129
    struct.pack_into(">H", h, 124, crc16(bytes(h[:124])))
    return bytes(h) + pad(data, 128) + pad(rsrc, 128)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("-o", "--output", default="SRBench.bin")
    ap.add_argument("--fib", type=int, default=38, help="n of fib(n)")
    ap.add_argument("--dispatch", type=int, default=60000000, help="handler calls")
    ap.add_argument("--mandel", type=int, default=180, help="passes over the 128x128 set")
    ap.add_argument("--crc", type=int, default=4000, help="passes over the 64 KB buffer")
    ap.add_argument("--expect", action="store_true", help="print the expected checksums and stop")
    p = ap.parse_args()
    if p.expect:
        print(" ".join("%08x" % c for c in expect(p)))
        return
    with open(p.output, "wb") as f:
        f.write(macbinary(pef(p), resource_fork()))
    print("wrote", p.output)


if __name__ == "__main__":
    main()
