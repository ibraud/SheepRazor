#!/usr/bin/env python3
"""Unit tests for tools/deps (the include-graph checker).

Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.

Run by tests/deps/run.sh, or: python3 -I tests/deps/test_deps.py
"""
import os
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools", "deps"))

from deplib import checks, externs, graph, layout, report, source, tree as trees  # noqa: E402


class StripComments(unittest.TestCase):
    def test_line_numbers_are_kept(self):
        text = "a /* one\ntwo */ b\n// c\nd\n"
        self.assertEqual(source.strip_comments(text).count("\n"), text.count("\n"))

    def test_comment_marks_inside_a_string_stay(self):
        self.assertEqual(source.strip_comments('x = "/* not */ // one";'),
                         'x = "/* not */ // one";')

    def test_strings_can_be_blanked(self):
        self.assertEqual(source.strip_comments('f("a{b", \'}\');', strings=True),
                         "f(\"\", '');")

    def test_an_apostrophe_does_not_swallow_the_next_line(self):
        text = "#error don't\n#include \"a.h\"\n"
        self.assertEqual([i.name for i in source.scan_includes(text)], ["a.h"])

    def test_a_line_comment_continued_with_a_backslash(self):
        text = "// one \\\n#include \"hidden.h\"\n#include \"seen.h\"\n"
        self.assertEqual([(i.name, i.line) for i in source.scan_includes(text)],
                         [("seen.h", 3)])


class ScanIncludes(unittest.TestCase):
    def names(self, text):
        return [i.name for i in source.scan_includes(text)]

    def test_quoted_angled_and_import(self):
        found = source.scan_includes(
            '#include "a.h"\n # include <b/c.h>\n#import "d.h"\n')
        self.assertEqual([(i.name, i.quoted, i.line) for i in found],
                         [("a.h", True, 1), ("b/c.h", False, 2), ("d.h", True, 3)])

    def test_comments_and_strings_are_not_includes(self):
        text = ('// #include "a.h"\n/* #include "b.h" */\n'
                'const char *s = "#include \\"c.h\\"";\n#include "d.h"\n')
        self.assertEqual(self.names(text), ["d.h"])

    def test_if_0_is_dropped_and_its_else_is_kept(self):
        text = '#if 0\n#include "a.h"\n#else\n#include "b.h"\n#endif\n'
        found = source.scan_includes(text)
        self.assertEqual([i.name for i in found], ["b.h"])
        self.assertEqual(found[0].conditions, ("!(0)",))

    def test_conditions_are_recorded_outermost_first(self):
        text = ('#ifdef A\n#if B > 1\n#include "a.h"\n#elif C\n#include "c.h"\n'
                '#endif\n#endif\n#include "z.h"\n')
        found = {i.name: i.conditions for i in source.scan_includes(text)}
        self.assertEqual(found["a.h"], ("defined(A)", "B > 1"))
        self.assertEqual(found["c.h"], ("defined(A)", "!(B > 1) && C"))
        self.assertEqual(found["z.h"], ())

    def test_the_include_guard_is_not_a_condition(self):
        for opening in ("#ifndef X_H", "#if !defined(X_H)"):
            text = opening + '\n#define X_H\n#include "a.h"\n#endif\n'
            self.assertEqual(source.scan_includes(text)[0].conditions, ())

    def test_an_ifndef_that_is_no_guard_is_a_condition(self):
        text = '#ifndef X\n#include "a.h"\n#endif\n'
        self.assertEqual(source.scan_includes(text)[0].conditions, ("!defined(X)",))

    def test_a_computed_include_is_left_out(self):
        self.assertEqual(self.names('#include CONFIG_FILE\n#include "a.h"\n'), ["a.h"])


class Globs(unittest.TestCase):
    def match(self, glob, path):
        return bool(layout.glob_to_regex(glob).match(path))

    def test_star_stays_in_one_folder(self):
        self.assertTrue(self.match("src/*.cpp", "src/a.cpp"))
        self.assertFalse(self.match("src/*.cpp", "src/x/a.cpp"))
        self.assertFalse(self.match("src/*.cpp", "src/a.cpp.orig"))

    def test_double_star_crosses_folders(self):
        self.assertTrue(self.match("src/**", "src/x/y/a.cpp"))
        self.assertTrue(self.match("**/tiny.*", "src/x/tiny.h"))
        self.assertTrue(self.match("**/tiny.*", "tiny.h"))
        self.assertFalse(self.match("src/**", "other/src/a.cpp"))

    def test_dots_are_plain(self):
        self.assertFalse(self.match("a.h", "aXh"))


def small_layout(**extra):
    data = {
        "roots": ["src"], "extensions": [".h", ".cpp"],
        "hosts": {"one": ["src/include", "src/one"], "two": ["src/include", "src/two"]},
        "layers": ["low", "high"],
        "modules": [
            {"name": "low", "layer": 1, "files": ["src/include/**", "src/low/**"]},
            {"name": "one", "layer": 2, "hosts": ["one"], "files": ["src/one/**"]},
            {"name": "two", "layer": 2, "hosts": ["two"], "files": ["src/two/**"]},
            {"name": "high", "layer": 2, "files": ["src/high/**"]},
        ],
    }
    data.update(extra)
    return layout.Layout(data)


class LayoutRules(unittest.TestCase):
    def test_first_module_that_matches_wins(self):
        lay = small_layout()
        self.assertEqual(lay.module_of("src/include/a.h").name, "low")
        self.assertIsNone(lay.module_of("src/elsewhere/a.h"))

    def test_bad_maps_are_refused(self):
        with self.assertRaises(layout.LayoutError):
            layout.Layout({"roots": []})
        with self.assertRaises(layout.LayoutError):
            small_layout(modules=[{"name": "a", "layer": 3, "files": []}])
        with self.assertRaises(layout.LayoutError):
            small_layout(modules=[{"name": "a", "layer": 1, "files": []},
                                  {"name": "a", "layer": 1, "files": []}])
        with self.assertRaises(layout.LayoutError):
            small_layout(modules=[{"name": "a", "layer": 1, "files": [],
                                   "hosts": ["three"]}])


def write_tree(root, files):
    for path, text in files.items():
        full = os.path.join(root, path)
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "w", encoding="utf-8") as f:
            f.write(text)


class TreeResolution(unittest.TestCase):
    def build(self, files, **extra):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        write_tree(self.folder.name, files)
        return trees.Tree(self.folder.name, small_layout(**extra))

    def edges(self, tree):
        return {(e.src, e.dst): e.hosts for e in tree.edges}

    def test_the_including_folder_comes_before_the_include_paths(self):
        tree = self.build({
            "src/high/a.cpp": '#include "x.h"\n',
            "src/high/x.h": "", "src/include/x.h": ""})
        self.assertEqual(list(self.edges(tree)), [("src/high/a.cpp", "src/high/x.h")])

    def test_an_angled_include_skips_the_including_folder(self):
        tree = self.build({
            "src/high/a.cpp": "#include <x.h>\n",
            "src/high/x.h": "", "src/include/x.h": ""})
        self.assertEqual(list(self.edges(tree)), [("src/high/a.cpp", "src/include/x.h")])

    def test_each_host_resolves_with_its_own_paths(self):
        tree = self.build({
            "src/high/a.cpp": '#include "sysdeps.h"\n',
            "src/one/sysdeps.h": "", "src/two/sysdeps.h": ""})
        self.assertEqual(self.edges(tree), {
            ("src/high/a.cpp", "src/one/sysdeps.h"): ("one",),
            ("src/high/a.cpp", "src/two/sysdeps.h"): ("two",)})

    def test_a_host_module_resolves_only_on_its_hosts(self):
        tree = self.build({
            "src/low/b.cpp": '#include "only.h"\n',
            "src/one/a.cpp": '#include "only.h"\n',
            "src/two/only.h": ""})
        self.assertEqual(list(self.edges(tree)), [("src/low/b.cpp", "src/two/only.h")])
        self.assertEqual([(l.src, l.kind) for l in tree.loose],
                         [("src/one/a.cpp", "system")])

    def test_skipped_and_outside_files_are_loose(self):
        tree = self.build({
            "src/high/a.cpp": '#include "gen.h"\n#include "../../other/o.h"\n'
                              '#include <stdio.h>\n',
            "src/include/gen.h": "", "other/o.h": ""},
            skip=["src/include/gen.h"])
        self.assertEqual(tree.edges, [])
        self.assertEqual([(l.name, l.kind) for l in tree.loose],
                         [("gen.h", "outside"), ("../../other/o.h", "outside"),
                          ("stdio.h", "system")])

    def test_a_symbolic_link_is_the_file_it_points_to(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        root = self.folder.name
        write_tree(root, {
            "shared/s.cpp": '#include "x.h"\n#include "../include/y.h"\n',
            "shared/dir/d.cpp": '#include "../include/y.h"\n',
            "src/low/x.h": "", "src/include/x.h": "", "src/include/y.h": "",
            "shared/include/y.h": ""})
        try:
            os.symlink("../../shared/s.cpp", os.path.join(root, "src/low/s.cpp"))
            os.symlink("../../shared/dir", os.path.join(root, "src/low/dir"))
            os.symlink("../include/y.h", os.path.join(root, "src/low/again.h"))
        except (OSError, NotImplementedError):
            self.skipTest("no symbolic links here")
        tree = trees.Tree(root, small_layout())
        # A linked file is found from the folder of the link, as compilers
        # do; `..` out of a linked folder is the real parent folder.
        self.assertEqual(sorted(self.edges(tree)), [
            ("src/low/s.cpp", "src/include/y.h"),
            ("src/low/s.cpp", "src/low/x.h")])
        self.assertEqual([l.kind for l in tree.loose], ["outside"])
        # src/low/again.h is src/include/y.h, reached first by that name.
        self.assertNotIn("src/low/again.h", tree.files)

    def test_unmapped_files_are_listed(self):
        tree = self.build({"src/stray.cpp": ""})
        self.assertEqual(tree.unmapped, ["src/stray.cpp"])
        self.assertEqual([v.key for v in checks.find_unmapped(tree)], ["src/stray.cpp"])


class Components(unittest.TestCase):
    def test_rings_are_found_and_chains_are_not(self):
        g = {"a": ["b"], "b": ["c"], "c": ["a", "d"], "d": ["e"], "e": [],
             "f": ["g"], "g": ["f"], "h": ["h"]}
        self.assertEqual(graph.strong_components(g), [["a", "b", "c"], ["f", "g"]])

    def test_a_long_chain_does_not_overflow(self):
        n = 5000
        g = {i: [i + 1] for i in range(n)}
        g[n] = [0]
        self.assertEqual(len(graph.strong_components(g)[0]), n + 1)

    def test_shortest_ring(self):
        g = {"a": ["b", "c"], "b": ["c"], "c": ["a"]}
        self.assertEqual(graph.shortest_cycle(g, ["a", "b", "c"]), ["a", "c", "a"])

    def test_reachable_leaves_the_start_out(self):
        g = {"a": ["b"], "b": ["c", "a"], "c": []}
        self.assertEqual(graph.reachable(g, "a"), {"b", "c"})

    def test_fan_counts(self):
        g = {"top": {"mid": 2, "low": 1}, "mid": {"low": 5}, "low": {}, "alone": {}}
        fans = graph.fan_counts(g)
        self.assertEqual(fans["top"], (0, 2, 1.0))
        self.assertEqual(fans["mid"], (1, 1, 0.5))
        self.assertEqual(fans["low"], (2, 0, 0.0))
        self.assertEqual(fans["alone"], (0, 0, 0.0))


class Globals(unittest.TestCase):
    def test_declared(self):
        text = ('extern int a;\n  extern const uint8 *b_ptr;\nextern uint8 c[256];\n'
                'extern void f(int);\nextern "C" int g;\nextern int (*fp)(void);\n')
        self.assertEqual(externs.declared(text), {"a", "b_ptr", "c"})

    def test_defined(self):
        text = ('int a;\nuint32 b = 5;\nstatic int hidden;\nextern int other;\n'
                'const uint8 table[] = {\n\t1, 2\n};\n'
                'void f(void)\n{\n\tint local;\n\tlocal = 1;\n}\n'
                'struct S { int member; };\nstd::atomic<bool> flag(false);\n'
                'uint8 *ptr = NULL;\ntypedef int word;\nint g(int x);\n')
        self.assertEqual(externs.defined(text), {"a", "b", "table", "ptr"})

    def test_functions(self):
        text = ('void one(int a)\n{\n\tcall(a);\n}\n'
                'int two(void) { return 2; }\nint three(void);\n'
                'bool Class::four() const\n{\n}\n')
        self.assertEqual(externs.defined_functions(text), {"one", "two", "four"})
        decl = 'extern void one(int a);\n\textern int two(void);\nextern int v;\nint three(void);\n'
        self.assertEqual(externs.declared_functions(decl), {"one", "two"})

    def test_a_brace_in_the_first_column_sets_the_depth_right(self):
        text = ('void f(void)\n{\n#ifdef A\n\tif (a) {\n#else\n\tif (b) {\n#endif\n'
                '\t}\n}\nint after;\n')
        self.assertEqual(externs.defined(text), {"after"})


class GlobalsInATree(unittest.TestCase):
    def build(self, files):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        write_tree(folder.name, files)
        return trees.Tree(folder.name, small_layout())

    def test_reaches(self):
        tree = self.build({
            "src/include/state.h": "extern int state;\nextern int unused;\n",
            "src/low/state.cpp": '#include "state.h"\nint state;\nint unused;\n'
                                 'int low_only;\n',
            "src/low/same.cpp": '#include "state.h"\nint f(void) { return state; }\n',
            "src/high/user.cpp": '#include "state.h"\nint g(void) { return state; }\n',
            "src/high/local.cpp": 'extern int low_only;\nint h(void) { return low_only; }\n',
            "src/high/blind.cpp": "int k(void) { int state = 1; return state; }\n"})
        found = [(r.name, r.owner, r.user, r.via, r.users)
                 for r in externs.find_reaches(tree)]
        self.assertEqual(found, [
            ("low_only", "low", "high", "local", ("src/high/local.cpp",)),
            ("state", "low", "high", "header", ("src/high/user.cpp",))])

    def test_a_global_each_host_defines_is_not_reached_between_hosts(self):
        tree = self.build({
            "src/include/host.h": "extern int host_value;\n",
            "src/one/a.cpp": '#include "host.h"\nint host_value;\nint f(void) { return host_value; }\n',
            "src/two/a.cpp": '#include "host.h"\nint host_value;\nint f(void) { return host_value; }\n',
            "src/high/user.cpp": '#include "host.h"\nint g(void) { return host_value; }\n'})
        self.assertEqual([(r.name, r.owner, r.user) for r in externs.find_reaches(tree)],
                         [("host_value", "one|two", "high")])

    def test_local_declarations(self):
        tree = self.build({
            "src/high/impl.cpp": "void HighCall(void)\n{\n}\nvoid Real(void)\n{\n}\n",
            "src/low/impl.cpp": "void LowCall(void)\n{\n}\nvoid LowOther(void)\n{\n}\n",
            "src/low/up.cpp": "extern void HighCall(void);\nextern void LowOther(void);\n"
                              "extern void Real(void);\nvoid Real(void) {}\n",
            "src/high/down.cpp": "void f(void)\n{\n\textern void LowCall(void);\n\tLowCall();\n}\n"})
        found = [(d.name, d.file, d.owner, d.upward) for d in externs.find_local_decls(tree)]
        self.assertEqual(found, [
            ("LowCall", "src/high/down.cpp", "low", False),
            ("HighCall", "src/low/up.cpp", "high", True),
            # up.cpp's own Real is a stand-in; the real one is in `high`.
            ("Real", "src/low/up.cpp", "high", True)])


class AllowFiles(unittest.TestCase):
    def allowed(self, text):
        f = tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False)
        self.addCleanup(os.unlink, f.name)
        f.write(text)
        f.close()
        return checks.Allowed().read(f.name)

    def test_an_entry_allows_its_own_violation_only(self):
        a = self.allowed("# c\nreason: r\nupward  a.cpp ->  b.h\n")
        self.assertTrue(a.allows(checks.Violation("upward", "a.cpp -> b.h", "")))
        self.assertFalse(a.allows(checks.Violation("upward", "a.cpp -> c.h", "")))
        self.assertFalse(a.allows(checks.Violation("include-cpp", "a.cpp -> b.h", "")))

    def test_a_cycle_may_shrink_but_not_grow(self):
        a = self.allowed("reason: r\nmodule-cycle a b c\n")
        self.assertTrue(a.allows(checks.Violation("module-cycle", "a c", "")))
        self.assertFalse(a.allows(checks.Violation("module-cycle", "a b c d", "")))
        self.assertFalse(a.allows(checks.Violation("file-cycle", "a c", "")))

    def test_unused_entries_of_checked_kinds(self):
        a = self.allowed("reason: r\nupward a -> b\nupward c -> d\nheader-alone x.h\n")
        a.allows(checks.Violation("upward", "a -> b", ""))
        self.assertEqual(a.unused(["upward"]), [("upward", "c -> d")])
        self.assertEqual(a.unused(["upward", "header-alone"]),
                         [("header-alone", "x.h"), ("upward", "c -> d")])

    def test_an_entry_needs_a_reason_and_a_known_kind(self):
        with self.assertRaises(checks.AllowError):
            self.allowed("upward a -> b\n")
        with self.assertRaises(checks.AllowError):
            self.allowed("reason: r\nsideways a -> b\n")
        with self.assertRaises(checks.AllowError):
            self.allowed("reason:\nupward a -> b\n")

    def test_a_written_file_reads_back(self):
        f = tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False)
        f.close()
        self.addCleanup(os.unlink, f.name)
        v = [checks.Violation("extern", "x low -> high", "d")]
        checks.write_allow_file(f.name, "why", v, "# head")
        a = checks.Allowed().read(f.name)
        self.assertEqual(checks.split(v, a), ([], v))


class Tables(unittest.TestCase):
    def test_numbers_are_right_aligned(self):
        text = report.table(("name", "n", "share"), [("a", 1, 0.5), ("b", 20, 1.0)])
        self.assertEqual(text.split("\n"), [
            "| name | n | share |", "|---|--:|--:|",
            "| a | 1 | 0.50 |", "| b | 20 | 1.00 |"])


if __name__ == "__main__":
    unittest.main()
