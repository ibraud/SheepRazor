# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Tests of the Python tools: the Mac file formats they share (tools/common/
macfile.py), the generators' output byte for byte (tools/gamepad/mkdriver.py,
tools/srmodes/mksrmodes.py) and the instruction checkers' verdicts on a
saved dump (tests/isa/altivec_fp.py, fp_estimate.py).

    python3 -I tests/tools/test_tools.py

The generators' files are compared by SHA-256 with a fixed time stamp. A
change that is meant to alter a file records its new digest in GOLDEN here,
and the commit says why. The dump in fixtures/ is part of one made by
tests/isa/run.sh dump on macOS on Apple silicon; the .out files beside it
are the checkers' output for it.
"""

import contextlib
import hashlib
import io
import os
import struct
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
for folder in ("tools/common", "tools/gamepad", "tools/srmodes", "tests/isa"):
    sys.path.insert(0, os.path.join(ROOT, *folder.split("/")))
sys.dont_write_bytecode = True

import macfile      # noqa: E402
import isa_dump     # noqa: E402
import altivec_fp   # noqa: E402
import fp_estimate  # noqa: E402
import mkdriver     # noqa: E402
import mksrmodes    # noqa: E402

STAMP = 0xE0000000      # 2023 in seconds since 1904

GOLDEN = {
    "SheepRazor Gamepad.bin": "ed78f8091dfd3f7a94290bcd1a0c25fcf933f68df4d9d198a6eb7dcf7c7a677a",
    "Gamepad Probe.bin": "b39eddb4ffbd8e92c31444b6dc265761e1aad56321983af06f379bc5c367add5",
    "SRModes.bin": "d2c5ad7577505638a45a3c403d6e622b5350ec797d69d723e677d3c20f131ed0",
}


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

    def test_srmodes_code(self):
        text, main = mksrmodes.code()
        self.assertEqual((len(text) % 4, main), (0, 0))
        self.assertEqual(text[-4:], b"\x4e\x80\x00\x20")       # blr


def run_checker(module, argv):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        status = module.main(argv)
    return status, out.getvalue(), err.getvalue()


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
        for module, name in ((altivec_fp, "altivec_fp"), (fp_estimate, "fp_estimate")):
            status, out, err = run_checker(module, [name, empty])
            self.assertEqual((status, out), (2, ""), name)
            self.assertIn(name + ".py: no ", err)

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
