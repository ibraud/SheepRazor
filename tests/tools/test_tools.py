# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Tests of the Python tools: the Mac file formats they share (tools/common/
macfile.py), the generators' output byte for byte (tools/gamepad/mkdriver.py,
tools/srmodes/mksrmodes.py, tools/rave/mkplugin.py, tools/gl/mkgllib.py and
mkgltest.py, tools/qd/mkqdtest.py, tools/dsp/mkdsptest.py,
tools/jitbench/mkbench.py, tools/timer/mktmtest.py) and the instruction checkers' verdicts on a
saved dump (tests/isa/altivec_fp.py, fp_estimate.py, fp_adjusted.py), and
fp_adjusted.py's on the rows of isa_test.inc's fp-adjusted set.

    python3 -I tests/tools/test_tools.py

The generators' files are compared by SHA-256 with a fixed time stamp. A
change that is meant to alter a file records its new digest in GOLDEN here,
and the commit says why. The dump in fixtures/ is part of one made by
tests/isa/run.sh dump on macOS on Apple silicon; the .out files beside it
are the checkers' output for it.
"""

import argparse
import contextlib
import hashlib
import io
import os
import struct
import subprocess
import sys
import tempfile
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
for folder in ("tools/common", "tools/gamepad", "tools/srmodes", "tools/rave", "tools/gl", "tools/qd", "tools/dsp",
               "tools/jitbench", "tools/timer", "tests/isa"):
    sys.path.insert(0, os.path.join(ROOT, *folder.split("/")))
sys.dont_write_bytecode = True

import macfile      # noqa: E402
import isa_dump     # noqa: E402
import altivec_fp   # noqa: E402
import fp_estimate  # noqa: E402
import fp_adjusted  # noqa: E402
import mkdriver     # noqa: E402
import mksrmodes    # noqa: E402
import mkplugin     # noqa: E402
import mkgllib      # noqa: E402
import mkgltest     # noqa: E402
import mkglprobe    # noqa: E402
import mkqdtest     # noqa: E402
import mkdsptest    # noqa: E402
import mkbench      # noqa: E402
import mktmtest     # noqa: E402

STAMP = 0xE0000000      # 2023 in seconds since 1904

GOLDEN = {
    "SheepRazor Gamepad.bin": "ed78f8091dfd3f7a94290bcd1a0c25fcf933f68df4d9d198a6eb7dcf7c7a677a",
    "Gamepad Probe.bin": "b39eddb4ffbd8e92c31444b6dc265761e1aad56321983af06f379bc5c367add5",
    "SRModes.bin": "d2c5ad7577505638a45a3c403d6e622b5350ec797d69d723e677d3c20f131ed0",
    # These are the files as the tools made them before they used macfile.py
    # (at 8ed54191), the stamped ones with OLD_STAMP and the others (the GL,
    # QD and DSp programs, which were not dated then) with stamp 0
    "SheepRazor RAVE.bin": "85acabc19606c3c6dcf31ce9d31503cf1cd869af7c14d703f580d54f01b86c34",
    "SheepRazor OpenGL.bin": "d79e8d622e54a8e9ee45c42fad6f9d9d36cbfe87cb2d21eae19dd11e74ff4b46",
    "SRBench.bin": "8fafacc53451434cb4a8b9256073ee87f745079b72675b1242b495b48ca2b006",
    "SRBench.bin, short": "9513d292c1aff73ecaf4958ffaad7718107ef449c50b2f693ea042fc082daef0",
    "SheepRazor GL Test.bin": "ff21c6a711736604cab8037c1a960ecbd8f71c7f66bcdcd324f4e7b0531db5f2",
    "SheepRazor GL Test.bin, 5 s": "8f5403641de6e0ae453aaa17b22ccc55e72d2ee3479f1e21860663ded0c92951",
    "SheepRazor GLU Test.bin": "bbfed625f3fa2776c501519e83c672268d512bb76273ac48565cce73fdf3b0ab",
    "SheepRazor GL Aux.bin": "306bcabb1d607c7e002e728241dc611e4372720950c04aa372ce007e333cecb5",
    "SheepRazor GL Overlay.bin": "fb59f751654024d30c8451f8ba72374412066702ce18fc76986132e141b2cb90",
    "SheepRazor GL Still.bin": "b1d27a5b707bf92b1997b38f79f5a4ec1fe308da1d4f3dee379d36b6b1fbfede",
    "SheepRazor GL Stop.bin": "9638a0663a140cf255940cc5400cad3dd534dd215915bd58b85296f17ce015d2",
    "SheepRazor GL Paint.bin": "08a4de8a7cc599523532ecd9e4a2f2d84d310ea881deeb410bcbd7638039eb5e",
    "SheepRazor GL Dispose.bin": "5dc6e5626a89093c23d617243bd878ea1f18a5e236ca687e2e2db0efc2027bcf",
    "SheepRazor GL Once.bin": "593b50118e773bfcd2e2f637efea02119446d617f0ac5f6ab350a1b3823aea34",
    "SheepRazor GL Swap Rect.bin": "48b586f7ba9df88af8f41c14387b3d8ce3ec13f8c28c6589a79d67ffef7243a7",
    "SheepRazor GL Buffer Rect.bin": "7c71ef94de4a89f8fcf60384223201214a83c5657d9dcb0e93d3d140336fd979",
    "QD Check.bin": "6a05979aa60416ecce7a5c01fdd5a38a55199cbb907f6e5e27a3f70e3c32cada",
    "QD Bench.bin": "520ec9d64fbd41d0618e8c3dbc846899821d7a2dbfb50f84d56ac5d17524a647",
    "DSp Test.bin": "f47404677223e902e44e15064f37f4bae15d65c48411e06a39e1d7ac129cd27e",
    "DSp Test.bin, 16 bits": "7ce2ecae8cb7e0240253ec003d9f366df9033ca07a9ab4187188c202e2daf208",
    "DSp Test.bin, 8 bits": "cfe5fc19ddaee78673bc27fb25fd03aedd08c9d6ec2521ef360b76ae0b15b840",
    # As mktmtest.py made them when it came in (a0111856), with its own copy of the builders
    "SheepRazor TM Test.bin": "6e330a7bbe7624cbeff862583a997387767611091eac6e3d45547cb817826562",
    "SheepRazor TM Test.bin, 5 s": "7d163a1b6b81128f3453712b70d2fdde35fd82d85a80edf155d8e70a37d020d3",
}
OLD_STAMP = 1800000000 + macfile.MAC_EPOCH


def sha(b):
    return hashlib.sha256(b).hexdigest()


class MacFile(unittest.TestCase):
    def test_pad(self):
        self.assertEqual(macfile.pad(b"", 4), b"")
        self.assertEqual(macfile.pad(b"abc", 4), b"abc\0")
        self.assertEqual(macfile.pad(b"abcd", 4), b"abcd")
        self.assertEqual(len(macfile.pad(bytes(129), 128)), 256)

    def test_crc16(self):
        self.assertEqual(macfile.crc16(b"123456789"), 0x31c3)       # CRC-16/XMODEM's check value
        self.assertEqual(macfile.crc16(b""), 0)

    def test_hash_word(self):
        # The length in the high half, and a hash that tells the names apart
        words = [macfile.hash_word(n) for n in (b"ISpDriver_CheckConfiguration", b"ISpDriver_Tickle", b"a", b"b")]
        self.assertEqual([w >> 16 for w in words], [28, 16, 1, 1])
        self.assertEqual(len(set(words)), 4)
        self.assertEqual(macfile.hash_word(b"a") & 0xffff, ord("a"))
        self.assertEqual(macfile.hash_word(b""), 0)

    def test_relocs(self):
        self.assertEqual(macfile.tvect_relocs(1), b"\x46\x00")
        self.assertEqual(macfile.tvect_relocs(25), b"\x46\x18")
        self.assertEqual(macfile.tvect_relocs(513), b"\x47\xff\x46\x00")
        self.assertEqual(macfile.tvect_relocs(0), b"")
        self.assertEqual(macfile.import_relocs(10), b"\x4a\x09")

    def test_macbinary(self):
        f = macfile.macbinary(b"Name", b"APPL", b"SRmd", b"d" * 5, b"r" * 130, STAMP)
        self.assertEqual(len(f), 128 + 128 + 256)
        self.assertEqual((f[0], f[1], f[2:6], f[74]), (0, 4, b"Name", 0))
        self.assertEqual(f[65:73], b"APPLSRmd")
        self.assertEqual(struct.unpack_from(">4I", f, 83), (5, 130, STAMP, STAMP))
        self.assertEqual((f[122], f[123]), (129, 129))
        self.assertEqual(struct.unpack_from(">H", f, 124)[0], macfile.crc16(f[:124]))
        self.assertEqual(f[128:133], b"ddddd")
        self.assertEqual(f[256:386], b"r" * 130)

    def test_resource_fork(self):
        fork = macfile.resource_fork([(b"SIZE", -1, b"0123456789"), (b"cfrg", 0, b"abc")])
        data_off, map_off, data_len, map_len = struct.unpack_from(">4I", fork)
        self.assertEqual((data_off, map_off, len(fork)), (256, 256 + data_len, 256 + data_len + map_len))
        self.assertEqual(fork[map_off:map_off + 16], fork[:16])
        type_off, name_off = struct.unpack_from(">2H", fork, map_off + 24)
        self.assertEqual(name_off, map_len)
        types = map_off + type_off
        self.assertEqual(struct.unpack_from(">H", fork, types)[0], 1)      # two types, less one
        found = {}
        for i in range(2):
            rtype, count, refs = struct.unpack_from(">4sHH", fork, types + 2 + 8 * i)
            rid, name, at = struct.unpack_from(">hHI", fork, types + refs)
            size = struct.unpack_from(">I", fork, data_off + (at & 0xffffff))[0]
            found[rtype] = (count, rid, name, fork[data_off + at + 4:data_off + at + 4 + size])
        self.assertEqual(found, {b"SIZE": (0, -1, 0xffff, b"0123456789"), b"cfrg": (0, 0, 0xffff, b"abc")})

    def test_cfrg(self):
        c = macfile.cfrg(b"Gamepad Probe", macfile.CFRG_APPLICATION)
        self.assertEqual(struct.unpack_from(">8I", c), (0, 0, 1, 0, 0, 0, 0, 1))
        self.assertEqual(c[32:36], b"pwpc")
        self.assertEqual((c[54], c[55]), (macfile.CFRG_APPLICATION, 1))    # usage; in the data fork
        self.assertEqual(struct.unpack_from(">H", c, 72)[0], len(c) - 32)    # the member's size
        self.assertEqual(c[74:88], b"\x0dGamepad Probe")
        self.assertEqual(len(c) % 4, 0)

    def test_container(self):
        code, data = b"\x4e\x80\x00\x20" * 3, bytes(range(16))
        exports = [(b"alpha", 0), (b"beta", 8), (b"gamma", 8)]
        pef = macfile.container(code, data, 64, macfile.tvect_relocs(2), [(b"Lib", [b"one", b"two"]), (b"Weak", [b"w"], True)],
                                exports, init=0, term=8)
        self.assertEqual(pef[:12], b"Joy!peffpwpc")
        self.assertEqual(struct.unpack_from(">2H", pef, 32), (3, 2))
        heads = [struct.unpack_from(">iIIIII4B", pef, 40 + 28 * i) for i in range(3)]
        self.assertEqual([h[6] for h in heads], [0, 1, 4])                  # code, data, loader
        self.assertEqual([(h[2], h[3], h[4]) for h in heads[:2]], [(12, 12, 12), (64, 16, 16)])
        self.assertTrue(all(h[5] % 4 == 0 and h[8] == 4 for h in heads))    # aligned as their headers say
        self.assertEqual(pef[heads[0][5]:heads[0][5] + 12], code)
        self.assertEqual(pef[heads[1][5]:heads[1][5] + 16], data)
        loader = pef[heads[2][5]:heads[2][5] + heads[2][4]]
        (main_s, main_o, init_s, init_o, term_s, term_o, libs, syms, reloc_sections, reloc_off, strings_off,
         hash_off, power, exported) = struct.unpack_from(">iIiIiI8I", loader)
        self.assertEqual((main_s, init_s, init_o, term_s, term_o), (-1, 1, 0, 1, 8))
        self.assertEqual((libs, syms, reloc_sections, exported), (2, 3, 1, 3))
        self.assertEqual(loader[reloc_off:reloc_off + 2], b"\x46\x01")
        strings = loader[strings_off:hash_off]
        self.assertTrue(strings.startswith(b"Lib\0one\0two\0Weak\0w\0"))
        self.assertEqual(len(strings.rstrip(b"\0")), 19 + len(b"alphabetagamma"))     # exports' names have no end mark
        lib2 = struct.unpack_from(">5I2BH", loader, 56 + 24)
        self.assertEqual((lib2[3], lib2[4], lib2[5]), (1, 2, macfile.WEAK_LIBRARY))
        self.assertEqual(struct.unpack_from(">I", loader, 56 + 48 + 8)[0] >> 24, macfile.SYMBOL_TVECT | macfile.WEAK_SYMBOL)
        # Every export is found through the hash table, as the Code Fragment Manager looks
        keys = hash_off + 4 * (1 << power)
        table = keys + 4 * exported
        for name, value in exports:
            word = macfile.hash_word(name)
            slot = struct.unpack_from(">I", loader, hash_off + 4 * macfile.hash_index(word, power))[0]
            hits = []
            for i in range(slot & 0x3ffff, (slot & 0x3ffff) + (slot >> 18)):
                if struct.unpack_from(">I", loader, keys + 4 * i)[0] == word:
                    info, at, section = struct.unpack_from(">IIh", loader, table + 10 * i)
                    if strings[info & 0xffffff:].startswith(name):
                        hits.append((info >> 24, at, section))
            self.assertEqual(hits, [(macfile.SYMBOL_TVECT, value, 1)], name)


class MacFileLayouts(unittest.TestCase):
    """What the generators ask of a container beyond the plain one"""

    code, data = b"\x4e\x80\x00\x20" * 3, bytes(24)

    def loader(self, pef):
        at, size = struct.unpack_from(">iIIIII", pef, 40 + 28 * 2)[5:3:-1]
        return pef[at:at + size]

    def test_reloc_words(self):
        self.assertEqual(macfile.data_relocs(3), b"\x42\x02")
        self.assertEqual(macfile.data_relocs(513), b"\x43\xff\x42\x00")
        self.assertEqual(macfile.skip_relocs(4), b"\x80\x03")
        self.assertEqual(macfile.skip_relocs(64), b"\x80\x3f")
        self.assertEqual(macfile.tvect_relocs(513), b"\x47\xff\x46\x00")

    def test_versions(self):
        plain = macfile.container(self.code, self.data, 24, b"", [], [])
        pef = macfile.container(self.code, self.data, 24, b"", [], [], current_version=0x01028000, old_def_version=7)
        self.assertEqual(struct.unpack_from(">4I", pef, 16), (0, 7, 0, 0x01028000))    # stamp, old definition, old implementation, current
        self.assertEqual(struct.unpack_from(">4I", plain, 16), (0, 0, 0, 0))
        self.assertEqual(pef[32:], plain[32:])
        c = macfile.cfrg(b"Lib", macfile.CFRG_LIBRARY, 0x01028000, 7)
        self.assertEqual(struct.unpack_from(">II", c, 40), (0x01028000, 7))
        self.assertEqual(c[:40] + bytes(8) + c[48:], macfile.cfrg(b"Lib", macfile.CFRG_LIBRARY))

    def test_data_export(self):
        exports = [(b"routine", 8), (b"word", 16, macfile.SYMBOL_DATA)]
        loader = self.loader(macfile.container(self.code, self.data, 24, b"", [], exports))
        strings_off, hash_off, power, count = struct.unpack_from(">4I", loader, 40)
        table = hash_off + 4 * (1 << power) + 4 * count
        found = {}
        for i in range(count):
            info, at, section = struct.unpack_from(">IIh", loader, table + 10 * i)
            found[loader[strings_off + (info & 0xffffff):][:4]] = (info >> 24, at, section)
        self.assertEqual(found, {b"rout": (macfile.SYMBOL_TVECT, 8, 1), b"word": (macfile.SYMBOL_DATA, 16, 1)})

    def test_library_versions_and_names_first(self):
        imports = [macfile.Library(b"One", [b"a", b"b"], current=5, old_imp=3), (b"Two", [b"c"])]
        for names_first, strings in ((False, b"One\0a\0b\0Two\0c\0"), (True, b"One\0Two\0a\0b\0c\0")):
            loader = self.loader(macfile.container(self.code, self.data, 24, macfile.import_relocs(3), imports, [],
                                                   names_first=names_first))
            strings_off, hash_off = struct.unpack_from(">2I", loader, 40)
            self.assertEqual(loader[strings_off:hash_off].rstrip(b"\0") + b"\0", strings)
            libs = [struct.unpack_from(">5I2BH", loader, 56 + 24 * i) for i in range(2)]
            self.assertEqual([strings[lib[0]:].split(b"\0")[0] for lib in libs], [b"One", b"Two"])
            self.assertEqual([lib[1:5] for lib in libs], [(3, 5, 2, 0), (0, 0, 1, 2)])    # old, current, count, first
            syms = [struct.unpack_from(">I", loader, 56 + 48 + 4 * i)[0] for i in range(3)]
            self.assertEqual([strings[s & 0xffffff:].split(b"\0")[0] for s in syms], [b"a", b"b", b"c"])

    def test_file_aligned(self):
        def offsets(**how):
            pef = macfile.container(self.code, self.data, 24, b"", [], [], **how)
            return [struct.unpack_from(">iIIIII", pef, 40 + 28 * i)[5] for i in range(3)], pef
        (plain, a), (aligned, b) = offsets(), offsets(file_aligned=True)
        self.assertEqual([at % 16 for at in aligned], [0, 0, 0])
        self.assertEqual([(at - 124) % 16 for at in plain], [0, 0, 0])       # from the end of the headers
        for (pa, pb), size in zip(zip(plain, aligned), (12, 24)):
            self.assertEqual(a[pa:pa + size], b[pb:pb + size])


class Generators(unittest.TestCase):
    def test_gamepad_files(self):
        made, fingerprint = mkdriver.files(STAMP)
        self.assertEqual([name for name, _ in made], ["SheepRazor Gamepad.bin", "Gamepad Probe.bin"])
        for name, content in made:
            self.assertEqual(sha(content), GOLDEN[name], name)
        self.assertEqual(fingerprint, mkdriver.LAYOUT_FINGERPRINTS[mkdriver.STUB_LAYOUT])

    def test_gamepad_fingerprint_guards_the_layout(self):
        drv, prb = mkdriver.driver(), mkdriver.probe()
        self.assertEqual(mkdriver.check_fingerprint([drv, prb]), mkdriver.fingerprint([drv, prb]))
        with self.assertRaises(SystemExit) as stop:
            mkdriver.check_fingerprint([drv, prb + b"\0"])
        self.assertIn("GAMEPAD_STUB_LAYOUT", str(stop.exception))

    def test_gamepad_stubs_carry_the_layout(self):
        self.assertEqual(mkdriver.r12(3), mkdriver.STUB_LAYOUT << mkdriver.H["GAMEPAD_STUB_LAYOUT_SHIFT"] | 3)
        header = struct.pack(">2I", mkdriver.STUB_MAGIC, mkdriver.STUB_LAYOUT)
        self.assertEqual(mkdriver.driver().count(header), 1)
        self.assertEqual(mkdriver.probe().count(header), 1)

    def test_srmodes(self):
        self.assertEqual(sha(mksrmodes.build(STAMP)), GOLDEN["SRModes.bin"])

    def test_rave_plugin(self):
        self.assertEqual(sha(mkplugin.build(OLD_STAMP)), GOLDEN["SheepRazor RAVE.bin"])

    def test_opengl_library(self):
        funcs = mkgllib.read_functions(os.path.join(ROOT, "tools", "gl", "functions.txt"))
        self.assertEqual(sha(mkgllib.build(funcs, OLD_STAMP)), GOLDEN["SheepRazor OpenGL.bin"])
        with open(os.path.join(ROOT, "SheepRazor", "src", "opengl", "gl_functions.inc")) as f:
            self.assertEqual(mkgllib.inc(funcs), f.read())      # the checked-in list is the one it writes

    def test_opengl_library_routines(self):
        # The loader calls the library's initialisation and termination
        # routines through the TVECTs its header names. Each must lead to
        # the code that gives the emulator its call: lis r12 with the top
        # bits 10 (it loads) and 11 (it unloads). A header that named
        # another place sent the loader into the data at every unload.
        funcs = mkgllib.read_functions(os.path.join(ROOT, "tools", "gl", "functions.txt"))
        pef = mkgllib.pef(funcs)
        count = struct.unpack_from(">H", pef, 32)[0]
        heads = [struct.unpack_from(">iIIIII4B", pef, 40 + 28 * i) for i in range(count)]
        at = {h[6]: h[5] for h in heads}                        # kind: where its contents are
        code, data, loader = at[0], at[1], at[4]
        main_s, _, init_s, init_o, term_s, term_o = struct.unpack_from(">iIiIiI", pef, loader)
        self.assertEqual((main_s, init_s, term_s), (-1, 1, 1))
        for offset, top in ((init_o, 2), (term_o, 3)):
            routine = struct.unpack_from(">I", pef, data + offset)[0]
            word = struct.unpack_from(">I", pef, code + routine)[0]
            self.assertEqual(word >> 16, 0x3d80)               # lis r12
            self.assertEqual((word & 0xffff) >> 14, top)

    def test_srbench(self):
        def made(**sizes):
            return sha(mkbench.build(argparse.Namespace(**sizes), OLD_STAMP))
        self.assertEqual(made(fib=38, dispatch=60000000, mandel=180, crc=4000), GOLDEN["SRBench.bin"])
        self.assertEqual(made(fib=20, dispatch=1000, mandel=2, crc=3), GOLDEN["SRBench.bin, short"])

    def application(self, name, program, partition):
        binary, count = mkgltest.application(program, partition, 0)
        self.assertEqual(sha(binary), GOLDEN[name], name)
        self.assertEqual(count, len(program.code.assemble()) // 4)

    def test_gl_tests(self):
        self.application("SheepRazor GL Test.bin", mkgltest.triangle(20), 1 << 20)
        self.application("SheepRazor GL Test.bin, 5 s", mkgltest.triangle(5), 1 << 20)
        self.application("SheepRazor GLU Test.bin", mkgltest.glu(20), 1 << 20)
        self.application("SheepRazor GL Aux.bin", mkgltest.aux(20), 1 << 20)
        for variant, (name, _) in mkgltest.VARIANTS.items():
            if variant:
                self.application(name.decode() + ".bin", mkgltest.triangle(20, variant), 1 << 20)

    def test_gl_probe(self):
        # Both variants are made into programs: the second imports the names of OpenGL 1.2
        for v12 in (False, True):
            program = mkglprobe.probe(60, v12)
            binary, count = mkgltest.application(program, 1 << 20)
            self.assertEqual(len(binary) % 128, 0)
            self.assertEqual(binary[1], len(program.name))
            self.assertEqual(count, len(program.code.assemble()) // 4)
            self.assertEqual(b"glDrawRangeElements" in binary, v12)

    def test_qd_tests(self):
        self.application("QD Check.bin", mkqdtest.build("check")[0], 8 << 20)
        self.application("QD Bench.bin", mkqdtest.build("bench")[0], 8 << 20)

    def test_dsp_tests(self):
        self.application("DSp Test.bin", mkdsptest.program(32, 640, 480, False, 10, 8), 40 << 20)
        self.application("DSp Test.bin, 16 bits", mkdsptest.program(16, 800, 600, True, 3, 2, 15), 40 << 20)
        self.application("DSp Test.bin, 8 bits", mkdsptest.program(8, 640, 480, False, 10, 8), 40 << 20)

    def test_timer_test(self):
        self.application("SheepRazor TM Test.bin", mktmtest.program(20, 5), 1 << 20)
        self.application("SheepRazor TM Test.bin, 5 s", mktmtest.program(5, 0), 1 << 20)

    def test_srmodes_code(self):
        text, main = mksrmodes.code()
        self.assertEqual((len(text) % 4, main), (0, 0))
        self.assertEqual(text[-4:], b"\x4e\x80\x00\x20")       # blr


def run_checker(module, argv):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        status = module.main(argv)
    return status, out.getvalue(), err.getvalue()


class Dates(unittest.TestCase):
    """The programs the generators write are dated when they are made, in
    the Mac's local time (macfile.mac_time()), not 1904"""

    def made(self, script, *args):
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, "out.bin")
            before = macfile.mac_time(time.time())
            subprocess.run([sys.executable, "-I", "-B", os.path.join(ROOT, "tools", *script.split("/"))]
                           + list(args) + [out], check=True, stdout=subprocess.DEVNULL)
            after = macfile.mac_time(time.time())
            with open(out, "rb") as f:
                head = f.read(128)
        created, modified = struct.unpack_from(">II", head, 91)
        self.assertEqual(created, modified, script)
        self.assertTrue(before <= created <= after + 1, "%s: %d not in %d..%d" % (script, created, before, after))

    def test_programs_are_dated_now(self):
        self.made("gl/mkgltest.py")
        self.made("gl/mkglbench.py")
        self.made("gl/mkgloracle.py")
        self.made("qd/mkqdtest.py", "check")
        self.made("dsp/mkdsptest.py")

    def test_stamp_given(self):
        binary, _ = mkgltest.application(mkgltest.triangle(20), 1 << 20, STAMP)
        self.assertEqual(struct.unpack_from(">II", binary, 91), (STAMP, STAMP))


class Checkers(unittest.TestCase):
    dump = os.path.join(HERE, "fixtures", "isa-dump.txt")

    def expected(self, name):
        with open(os.path.join(HERE, "fixtures", name + ".out")) as f:
            return f.read()

    def changed(self, old, new):
        """A copy of the dump with old replaced by new in the first line that has it"""
        with open(self.dump) as f:
            text = f.read()
        self.assertIn(old, text)
        tmp = tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False)
        self.addCleanup(os.unlink, tmp.name)
        tmp.write(text.replace(old, new, 1))
        tmp.close()
        return tmp.name

    def test_verdicts(self):
        for module, name in ((altivec_fp, "altivec_fp"), (fp_estimate, "fp_estimate")):
            status, out, err = run_checker(module, [name, self.dump])
            self.assertEqual((status, err), (0, ""), name)
            self.assertEqual(out, self.expected(name), name)

    def test_altivec_fault(self):
        with open(self.dump) as f:
            line = next(l for l in f if l.startswith("ISA-DUMP:   out jit: v"))
        wrong = line.rstrip("\n")
        wrong = wrong[:-1] + ("0" if wrong[-1] != "0" else "1") + "\n"
        status, out, err = run_checker(altivec_fp, ["altivec_fp", self.changed(line, wrong)])
        self.assertEqual(status, 1)
        self.assertEqual(out.count("MISMATCH "), 1)
        self.assertIn(" jit: lane 3 ", out)
        self.assertIn("altivec_fp.py: 1 leg results do not match the model", out)

    def test_estimate_fault(self):
        with open(self.dump) as f:
            line = next(l for l in f if l.startswith("ISA-DUMP:   out interp: f") and "fpscr=" in l)
        wrong = line.replace("fpscr=", "cr=00000000 fpscr=")
        status, out, err = run_checker(fp_estimate, ["fp_estimate", self.changed(line, wrong)])
        self.assertEqual(status, 1)
        self.assertEqual(out.count("MISMATCH "), 1)
        self.assertIn(" interp: ", out)
        self.assertIn("CR changed", out)

    def test_nothing_to_check(self):
        empty = self.changed("ISA-DUMP:", "ISA-DUMP:")
        with open(empty, "w") as f:
            f.write("ISA-TEST: dump\nISA-DUMP: addi int distinct 0 #0 op 38610001\nISA-DUMP:   in cr 0 xer 0\n")
        for module, name in ((altivec_fp, "altivec_fp"), (fp_estimate, "fp_estimate"), (fp_adjusted, "fp_adjusted")):
            status, out, err = run_checker(module, [name, empty])
            self.assertEqual((status, out), (2, ""), name)
            self.assertIn(name + ".py: no ", err)

    def test_adjusted(self):
        """fp_adjusted.py on two cases made here: fmul. overflowing with OE
        set and fmul tiny with UE set (the PEM's results, worked out by hand),
        one fdiv by zero it leaves alone, and the same with a wrong result"""
        def case(op, fpscr, regs, out):
            return (["ISA-DUMP: fmul[.] fp distinct 0 #0 op %08x\n" % op]
                    + ["ISA-DUMP:   in f%d    %016x\n" % r for r in regs]
                    + ["ISA-DUMP:   in cr 00000000 xer 00000000 fpscr %08x\n" % fpscr,
                       "ISA-DUMP:   out interp: %s\n" % out, "ISA-DUMP:   out jit: %s\n" % out])
        right = (case(0xfc0100f3, 0x40, ((0, 0), (1, 0x7e70000000000000), (3, 0x4630000000000000)),
                      "f0=24b0000000000000 cr=0d000000 fpscr=d0004040")
                 + case(0xfc0100f2, 0x20, ((0, 0), (1, 0x0170000000000000), (3, 0x39b0000000000000)),
                        "f0=5b30000000000000 fpscr=c8004020")
                 + case(0xfc011024, 0x40, ((0, 0), (1, 0x3ff0000000000000), (2, 0)), "(no change)"))
        cases = fp_adjusted.read_cases(right)
        rows, faults, shown = fp_adjusted.check_dump(cases)
        self.assertEqual((faults, shown), (0, []))
        self.assertEqual(rows["fmul[.] fp"]["ok"], {"interp": 2, "jit": 2})
        self.assertEqual(rows["fmul[.] fp"]["unchecked"], {"interp": 1, "jit": 1})
        for old, new, why in (("f0=24b0000000000000", "f0=7ff0000000000000", "frD 7ff0000000000000"),
                              ("fpscr=c8004020", "fpscr=ca024020", "fpscr ca024020"),
                              ("cr=0d000000 ", "", "cr 00000000")):
            wrong = [l.replace(old, new) if "out jit" in l else l for l in right]
            rows, faults, shown = fp_adjusted.check_dump(fp_adjusted.read_cases(wrong))
            self.assertEqual(faults, 1, old)
            self.assertIn(" jit: ", shown[0])
            self.assertIn(why, shown[0])

    def test_adjusted_frsp_out_of_range(self):
        """frsp whose adjusted result is still outside a single's range is
        checked (D.4.1: in double format), in each rounding mode; a leg that
        gives the result as with OE or UE clear, a single's largest number,
        or a single's denormal or zero, is a fault"""
        def case(fpscr, frb, out):
            return ["ISA-DUMP: frsp[.] fp distinct 0 #0 op fc001018\n",
                    "ISA-DUMP:   in f0    0000000000000000\n", "ISA-DUMP:   in f2    %016x\n" % frb,
                    "ISA-DUMP:   in cr 00000000 xer 00000000 fpscr %08x\n" % fpscr,
                    "ISA-DUMP:   out interp: %s\n" % out, "ISA-DUMP:   out jit: %s\n" % out]
        right = (case(0x40, 0x7e70000000000000, "f0=7270000000000000 fpscr=d0004040")
                 + case(0x41, 0x7e70000000000000, "f0=7270000000000000 fpscr=d0004041")
                 + case(0x40, 0x7e7fffffffffffff, "f0=7280000000000000 fpscr=d2064040")
                 + case(0x20, 0x0170000000000000, "f0=0d70000000000000 fpscr=c8004020")
                 + case(0x20, 0x0000000000000003, "f0=08e8000000000000 fpscr=c8004020"))
        rows, faults, shown = fp_adjusted.check_dump(fp_adjusted.read_cases(right))
        self.assertEqual((faults, shown), (0, []))
        self.assertEqual(rows["frsp[.] fp"]["ok"], {"interp": 5, "jit": 5})
        for old, new in (("f0=7270000000000000 fpscr=d0004040", "f0=7ff0000000000000 fpscr=d2025040"),
                         ("f0=7270000000000000 fpscr=d0004041", "f0=47efffffe0000000 fpscr=d2024041"),
                         ("f0=7280000000000000", "f0=7270000000000000"),
                         ("f0=0d70000000000000", "f0=0000000000000000"),
                         ("f0=08e8000000000000", "f0=3ff0000000000000")):
            wrong = [l.replace(old, new) if "out jit" in l else l for l in right]
            rows, faults, shown = fp_adjusted.check_dump(fp_adjusted.read_cases(wrong))
            self.assertEqual(faults, 1, old)
            self.assertIn(" jit: ", shown[0])

    def test_adjusted_rows(self):
        """fp_adjusted.py --rows: every row of isa_test.inc's fp-adjusted set
        wants the PEM's result and FPSCR; a row of each table with its FPSCR
        changed is a fault (a zero-addend row twice, for +0 and -0 in frB)"""
        path = os.path.join(ROOT, "SheepRazor", "src", "kpx_cpu", "isa_test.inc")
        with open(path) as f:
            text = f.read()
        rows = fp_adjusted.read_rows(text)
        self.assertGreater(len(rows), 200)
        self.assertEqual(fp_adjusted.check_rows(rows), [])
        self.assertTrue(any(r[0].endswith(", frB -0") and r[4] == fp_adjusted.SIGN for r in rows))
        status, out, err = run_checker(fp_adjusted, ["fp_adjusted", "--rows", path])
        self.assertEqual((status, err), (0, ""))
        for old, new, faults in (("0x24b0000000000000ULL, 0xd0004040, \"fmul 2^1100\"",
                                  "0x24b0000000000000ULL, 0xd0024040, \"fmul 2^1100\"", 1),
                                 ("{ 0xd0004040, 0xd0004041, 0xd0004042, 0xd0004043 }, \"fmadd 2^1000*2^100, exact\"",
                                  "{ 0xd2024040, 0xd0004041, 0xd0004042, 0xd0004043 }, \"fmadd 2^1000*2^100, exact\"", 2)):
            self.assertEqual(text.count(old), 1, old)
            bad = fp_adjusted.check_rows(fp_adjusted.read_rows(text.replace(old, new)))
            self.assertEqual(len(bad), faults, old)

    def test_adjusted_exceptions(self):
        """A wrong result on a line exceptions.txt excepts for the dump's host
        and leg is counted as excepted, not as a fault; on another host or
        leg it is a fault. The globs are run.sh's: "[.]" is itself."""
        head = "ISA-TEST: dump on macos-x86_64; legs: interp jit\n"
        case = ["ISA-DUMP: fmul[.] fp distinct 0 #0 op fc0100f3\n",
                "ISA-DUMP:   in f0    0000000000000000\n", "ISA-DUMP:   in f1    7e70000000000000\n",
                "ISA-DUMP:   in f3    4630000000000000\n",
                "ISA-DUMP:   in cr 00000000 xer 00000000 fpscr 00000040\n",
                "ISA-DUMP:   out interp: f0=24b0000000000000 cr=0d000000 fpscr=d0004040\n",
                "ISA-DUMP:   out jit: f0=24b0000000000001 cr=0d000000 fpscr=d0004040\n"]
        exc = fp_adjusted.read_exceptions(["# a comment\n", "\n",
                                           "fmul[.],fadd* fp macos-x86_64/jit,linux-* The last bit\n"])
        self.assertEqual(exc, [("fmul[.],fadd*", "fp", "macos-x86_64/jit,linux-*", "The last bit")])
        lines = [head] + case
        host = fp_adjusted.read_host(lines)
        self.assertEqual(host, "macos-x86_64")
        rows, faults, shown = fp_adjusted.check_dump(fp_adjusted.read_cases(lines), host, exc)
        self.assertEqual((faults, shown), (0, []))
        self.assertEqual(rows["fmul[.] fp"]["ok"], {"interp": 1, "jit": 0})
        self.assertEqual(rows["fmul[.] fp"]["excepted"], {"jit": 1})
        self.assertEqual(rows["fmul[.] fp"]["reasons"], {"The last bit"})
        for other_host, other_exc in (("macos-arm64", exc), (None, exc),
                                      ("macos-x86_64", fp_adjusted.read_exceptions(["fmul.* fp * x\n"])),
                                      ("macos-x86_64", fp_adjusted.read_exceptions(["fmul[.] fpx * x\n"]))):
            rows, faults, shown = fp_adjusted.check_dump(fp_adjusted.read_cases(lines), other_host, other_exc)
            self.assertEqual(faults, 1, (other_host, other_exc))
            self.assertIn(" jit: ", shown[0])
        self.assertIsNone(fp_adjusted.read_host(case))

    def test_parse_changes(self):
        self.assertEqual(isa_dump.parse_changes(" (no change)\n"), {})
        self.assertEqual(isa_dump.parse_changes(" f5=4008000000000000 fpscr=a1e84502"),
                         {"f5": "4008000000000000", "fpscr": "a1e84502"})
        self.assertEqual(isa_dump.parse_changes("v3=00000001 00000002 00000003 00000004 cr=00000020"),
                         {"v3": "00000001 00000002 00000003 00000004", "cr": "00000020"})

    def test_read_dump(self):
        lines = [
            "noise\n",
            "ISA-DUMP: fres fp distinct 0 #7 op eca02030\n",
            "ISA-DUMP:   in f4    3fd5555560000000\n",
            "ISA-DUMP:   in f5    f8e966939e22fca2 (the old value)\n",
            "ISA-DUMP:   in v2    00000001 00000002 00000003 00000004\n",
            "ISA-DUMP:   in cr 4783840a xer 2000006f fpscr a1ee4502 lr 10304d41 ctr 84beac5d\n",
            "ISA-DUMP:   out interp: f5=4008000000000000 fpscr=a1e84502\n",
            "ISA-DUMP:   out jit: (no change)\n",
            "ISA-DUMP: vaddfp fp same 0 #0 op 10000000\n",
        ]
        cases = isa_dump.read_dump(lines, "f", "fpscr", lambda words: int(words[0], 16))
        self.assertEqual(len(cases), 2)
        self.assertEqual(cases[0], {
            "key": "fres fp", "where": "distinct 0 #7", "op": 0xeca02030,
            "reg": {4: 0x3fd5555560000000, 5: 0xf8e966939e22fca2}, "cr": 0x4783840a, "status": 0xa1ee4502,
            "out": {"interp": {"f5": "4008000000000000", "fpscr": "a1e84502"}, "jit": {}}})
        self.assertEqual((cases[1]["key"], cases[1]["status"], cases[1]["reg"]), ("vaddfp fp", None, {}))
        vectors = isa_dump.read_dump(lines, "v", "vscr", lambda words: [int(x, 16) for x in words[:4]])
        self.assertEqual((vectors[0]["reg"], vectors[0]["status"]), ({2: [1, 2, 3, 4]}, None))
        self.assertEqual(isa_dump.instruction({"key": "vcmpbfp[.] fp"}), "vcmpbfp")
        self.assertEqual(isa_dump.leg_order({"jit", "interp", "jit-block"}), ["interp", "jit", "jit-block"])


if __name__ == "__main__":
    unittest.main()
