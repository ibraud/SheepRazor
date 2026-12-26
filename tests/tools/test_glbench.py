# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Tests of the guest OpenGL bench's host side (tools/gl/mkglbench.py,
glbench_cases.py, glbench.py), with no guest:
- the program byte for byte (its SHA-256: a change that is meant to alter
  it records the new digest in GOLDEN here, and the commit says why);
- every name in tools/gl/functions.txt has a case or a reason for none,
  and every call of a case agrees with the name's argument letters;
- a result file written and read back, medians and spreads of several
  runs, the checks' verdicts, and what "compare" calls slower.

    python3 -I tests/tools/test_glbench.py
"""

import contextlib
import hashlib
import io
import os
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
sys.path.insert(0, os.path.join(ROOT, "tools", "common"))
sys.path.insert(0, os.path.join(ROOT, "tools", "gl"))
sys.dont_write_bytecode = True

import glbench          # noqa: E402
import glbench_cases    # noqa: E402
import mkglbench        # noqa: E402

GOLDEN = {
    "SheepRazor GL Bench.bin": "54ad4897cae86141271f92a44d075a0dde2b0f7b13e282394dfb1f4e96ed9ac8",
    "SheepRazor GL Bench.bin, 1024x768": "1148d37dd2f14d870e05a84d3b4f325f800bcaaa40adad70e1ab3552222722ee",
}


class Program(unittest.TestCase):
    def test_bytes(self):
        for name, kw in (("SheepRazor GL Bench.bin", {}), ("SheepRazor GL Bench.bin, 1024x768", dict(width=1024, height=768))):
            cases, builder = mkglbench.make(**kw)
            binary, count = builder.application(0)          # the golden files are not dated
            self.assertEqual(hashlib.sha256(binary).hexdigest(), GOLDEN[name], name)
            self.assertEqual(binary[65:73], b"APPLSRgB")
            self.assertGreater(count, 100000)

    def test_same_on_every_table(self):
        # The program does not depend on which names functions.txt has: a table without the newer names gives the same
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "functions.txt")
            with open(path, "w") as f:
                f.write("glBegin v e\nglEnd v -\n")
            full = mkglbench.signatures()
            short = mkglbench.signatures(path)
            self.assertEqual(short["glBegin"], "e")
            self.assertEqual(short["glEnd"], "")
            for name, letters in short.items():
                self.assertEqual(full[name], letters, name)
        # ...so every call of every case must find its letters in EXTRA or in the first table's names
        table = glbench_cases.Table(640, 480)
        for c in table.cases:
            for call in glbench_cases.calls_of(c.ops()):
                if call[0] != "null":
                    self.assertIn(call[0], full, c.key)
                    self.assertEqual(len(full[call[0]]), len(call) - 1, "%s: %s" % (c.key, call[0]))

    def test_coverage(self):
        self.assertEqual(mkglbench.coverage(), [])
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "functions.txt")
            with open(path, "w") as f:
                f.write("glBegin v e\nglNoSuchCall v e\naglResetLibrary v -\n")
            self.assertEqual(mkglbench.coverage(path), ["glNoSuchCall has neither a case nor a reason for none"])

    def test_cases(self):
        table = glbench_cases.Table(640, 480)
        keys = [c.key for c in table.cases]
        self.assertEqual(len(keys), len(set(keys)))
        self.assertEqual(keys[:2], ["empty", "null"])
        for c in table.cases:
            self.assertNotIn(" ", c.key.split(" ", 1)[1] if " " in c.key else "")
            self.assertGreater(c.per, 0, c.key)
            self.assertTrue(c.body or c.name == "empty", c.key)
            self.assertEqual(c.expect is not None, c.check is not None and c.expect is not None, c.key)
            if c.expect is not None:
                self.assertIsNotNone(c.check, c.key)
        for name, reason in glbench_cases.NOT_TIMED.items():
            self.assertGreater(len(reason), 20, name)

    def test_select(self):
        table = glbench_cases.Table(640, 480)
        some = mkglbench.select(table.cases, ("glClear", "glEnable DEPTH*"), ("glClear depth",))
        names = set(c.name for c in some)
        self.assertEqual(names, {"empty", "null", "glClear", "glEnable"})
        self.assertNotIn("glClear depth", [c.key for c in some])
        self.assertIn("glClear colour", [c.key for c in some])
        fill = mkglbench.select(table.cases, ("cat:fill",), ())
        self.assertEqual(set(c.cat for c in fill), {"base", "fill"})
        a = mkglbench.digest(table.cases, 640, 480, 100)
        self.assertNotEqual(a, mkglbench.digest(some, 640, 480, 100))
        self.assertNotEqual(a, mkglbench.digest(table.cases, 640, 480, 50))

    def test_family(self):
        call = glbench_cases.family_call
        self.assertEqual(call("glColor4ub", (1.0, 0.5, 0.0, 1.0), None), ("glColor4ub", 255, 128, 0, 255))
        self.assertEqual(call("glColor3fv", (1.0, 0.5, 0.0, 1.0), None), ("glColor3fv", b"\x3f\x80\0\0\x3f\0\0\0\0\0\0\0"))
        self.assertEqual(call("glMultiTexCoord2sARB", (0.25, 0.5), (1, 2)), ("glMultiTexCoord2sARB", 0x84c0, 1, 2))
        self.assertEqual(call("glRectsv", (1, 2, 3, 4), (1, 2, 3, 4)), ("glRectsv", b"\0\x01\0\x02", b"\0\x03\0\x04"))
        self.assertEqual(call("glIndexub", (1.0,), (1,)), ("glIndexub", 1))
        self.assertEqual(len(glbench_cases.family_names()), 32 + 10 + 32 + 10 + 24 + 8 + 16 + 32 + 24)


class Results(unittest.TestCase):
    def cases(self):
        table = glbench_cases.Table(640, 480)
        return mkglbench.select(table.cases, ("glClear colour", "glEnable DEPTH_TEST,_on_already", "glVertex3f", "glBlendColor"), ())

    def records(self, cases, scale=1.0, pixel=0x8040bfff):
        out = []
        for c in cases:
            if c.name == "empty":
                out.append((1 << 20, int(2097 * scale), 0, 0, 1))             # 2 ns a turn
            elif c.name == "glBlendColor":
                out.append((0, 0, 0, 0, 0))                                   # the library has no such call
            elif c.name == "glClear":
                out.append((1000, int(100000 * scale), pixel, 0, 1))          # 100 us a turn
            else:
                out.append((1000, int(150000 * scale), 0, 0x502 if c.name == "glEnable" else 0, 1))
        return out

    def test_reduce(self):
        cases = self.cases()
        lines = glbench.reduce_runs(cases, [self.records(cases), self.records(cases, 1.1), self.records(cases, 1.3)], set())
        by = {(line[1], line[2]): line for line in lines}
        clear = by["glClear", "colour"]
        self.assertAlmostEqual(clear[5], (110000.0 - 2.2) / 307200, places=3)   # the median run, less the empty loop
        self.assertAlmostEqual(clear[9], 100.0 * (130000.0 - 100000.0 - 0.6) / (110000.0 - 2.2), places=1)
        self.assertEqual(clear[8], "ok")
        self.assertEqual(by["glBlendColor", "-"][8], "absent")
        self.assertEqual(by["glEnable", "DEPTH_TEST,_on_already"][8], "err=INVALID_OPERATION")
        vertex = by["glVertex3f", "300_in_glBegin(GL_TRIANGLES),_no_area"]
        self.assertAlmostEqual(vertex[5], (165000.0 - 2.2 * 301) / 300, places=2)   # 301 loop turns in one turn
        # A clear that left the buffer as it was: the check fails
        bad = glbench.reduce_runs(cases, [self.records(cases, pixel=0x204060ff)], set())
        self.assertEqual({(line[1], line[8]) for line in bad if line[1] == "glClear"}, {("glClear", "BAD")})
        hung = glbench.reduce_runs(cases, [self.records(cases)], {"glClear colour"})
        self.assertEqual([line[8] for line in hung if line[1] == "glClear"], ["hung"])

    def test_checked(self):
        case = glbench_cases.Case("fill", "x", "", [], check=glbench_cases.Pixel(0, 0), expect="drawn")
        self.assertFalse(glbench.checked(case, 0x204060ff))
        self.assertFalse(glbench.checked(case, 0x2a4a58ff))
        self.assertTrue(glbench.checked(case, 0xffc040ff))
        case.expect = (128, 64, 191)
        self.assertTrue(glbench.checked(case, 0x8040bfff))
        self.assertTrue(glbench.checked(case, 0x7b46c2ff))
        self.assertFalse(glbench.checked(case, 0x8040a0ff))
        case.expect = "written"
        self.assertFalse(glbench.checked(case, 0xeeeeeeee))
        self.assertTrue(glbench.checked(case, 0))
        case.expect = 16
        self.assertTrue(glbench.checked(case, 16))
        self.assertFalse(glbench.checked(case, 0))

    def test_files_and_compare(self):
        cases = self.cases()
        with tempfile.TemporaryDirectory() as d:
            paths = []
            for name, scales in (("a", (1.0, 1.02, 1.01)), ("b", (1.04, 1.03, 1.05)), ("c", (1.5, 1.52, 1.48)), ("d", (0.5, 0.5, 0.5))):
                lines = glbench.reduce_runs(cases, [self.records(cases, s) for s in scales], set())
                path = os.path.join(d, name)
                glbench.write_result(path, [("key", "test-key"), ("window", "640x480")], lines)
                paths.append(path)
            info, read = glbench.read_result(paths[0])
            self.assertEqual((info["key"], info["window"]), ("test-key", "640x480"))
            self.assertEqual(read["glClear colour"]["unit"], "pixel")
            self.assertEqual(read["glClear colour"]["per"], 307200)
            self.assertAlmostEqual(read["glClear colour"]["ns"], (101000.0 - 2.1) / 307200, places=4)
            self.assertEqual(read["glBlendColor -"]["ns"], None)

            def compare(a, b, **kw):
                with contextlib.redirect_stdout(io.StringIO()) as out:
                    n = glbench.compare(a, b, **kw)
                return n, out.getvalue()
            self.assertEqual(compare(paths[0], paths[0])[0], 0)
            n, text = compare(paths[0], paths[1])                # 3% slower: within 5% and the spread
            self.assertEqual(n, 0, text)
            n, text = compare(paths[0], paths[1], given=0.5)     # ...but not within half a percent and the spread of 2%
            self.assertEqual(n, 3, text)
            n, text = compare(paths[0], paths[2])
            self.assertEqual(n, 3, text)
            self.assertIn("glClear colour", text)
            self.assertIn("x1.49", text)
            n, text = compare(paths[0], paths[3])
            self.assertEqual(n, 0, text)
            self.assertIn("faster (3)", text)
            with contextlib.redirect_stdout(io.StringIO()) as out:
                glbench.show(paths[:2])
            self.assertIn("glVertex3f", out.getvalue())

    def test_platform_key(self):
        self.assertRegex(glbench.platform_key("no such file"), r"^(macos|linux|windows)-(arm64|x64|x86)$")
        self.assertEqual(glbench.rate(1000.0, "call"), "1.0 M call/s")
        self.assertEqual(glbench.rate(2.0, "byte"), "500.0 MB/s")
        self.assertEqual(glbench.rate(None, "call"), "-")


if __name__ == "__main__":
    unittest.main()
