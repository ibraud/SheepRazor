#!/usr/bin/env python3
"""Check which way the tree's includes point.

Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.

Reads every source file under the layer map's roots, resolves each
#include as the builds do (the including file's folder, then each host's
-I folders), and checks the include graph against the layer map
(tools/deps/layers.json): layers run from types at the bottom to main at
the top, and an include may point down or sideways, never up.

It reports
  - files that include a file of a higher layer (upward);
  - files that include an implementation file (include-cpp);
  - rings of files, and of modules, that include each other (cycles);
  - globals defined in one module and used in another (extern), and
    functions of another module that an implementation file declares for
    itself instead of including a header (local-decl); both are passes
    with regular expressions, approximate: see deplib/externs.py;
  - a host's own headers (SDL, Win32, Mach) included below the host layer
    (host-api);
  - with --headers, headers that do not compile alone;
  - source files that no module of the layer map takes (unmapped).

Violations listed in the allow files (tools/deps/allow.txt and
externs.txt, format in deplib/checks.py) are known. Exit status 0 means
there is no other; 1 means there is a new one, and each is printed.

By default an include counts whatever #if it sits in (`#if 0` apart), so
one run covers every host; --no-conditional counts only includes outside
every #if. System headers and files the layer map skips are left out.

Usage: python3 -I tools/deps/depcheck.py [--headers] [--strict] [--list WHAT]
  --root DIR          another tree; its layers.json and allow.txt are used
  --layers FILE       the layer map
  --allow FILE        an allow file (may be given more than once)
  --headers           also compile each header alone (needs the host's
                      compiler and SDL 3; settings in the layer map)
  --host NAME         the host --headers checks for (default: this one)
  --no-conditional    leave out includes inside an #if
  --strict            also fail when an allow entry allows nothing any more
  --list WHAT         print and exit 0: modules (numbers per module, a
                      Markdown table), arrows (the module graph), dot (the
                      same for Graphviz), edges (every include), loose
                      (includes that name no file of the tree), externs,
                      violations (all of them, known ones too)
  --write-externs FILE  write the extern and local-decl entries found as an
                      allow file
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from deplib import checks, externs, headers, layout, report, tree as trees  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
LISTS = ("modules", "arrows", "dot", "edges", "loose", "externs", "violations")


def this_host():
    if sys.platform == "darwin":
        return "macos"
    return "windows" if sys.platform.startswith(("win", "cygwin", "msys")) else "linux"


def parse_args(argv):
    p = argparse.ArgumentParser(usage=__doc__.split("Usage:")[1])
    p.add_argument("--root")
    p.add_argument("--layers")
    p.add_argument("--allow", action="append")
    p.add_argument("--headers", action="store_true")
    p.add_argument("--host", default=this_host())
    p.add_argument("--no-conditional", action="store_true")
    p.add_argument("--strict", action="store_true")
    p.add_argument("--list", choices=LISTS)
    p.add_argument("--write-externs")
    args = p.parse_args(argv)
    if args.root is None:
        args.root = os.path.dirname(os.path.dirname(HERE))
        folder = HERE
    else:
        folder = args.root
    if args.layers is None:
        args.layers = os.path.join(folder, "layers.json")
    if args.allow is None:
        names = [os.path.join(folder, n) for n in ("allow.txt", "externs.txt")]
        args.allow = [n for n in names if os.path.exists(n)]
    return args


def gather(tree, args):
    """(violations, reaches, the kinds that were checked)."""
    plain = args.no_conditional
    reaches = externs.find_reaches(tree)
    decls = externs.find_local_decls(tree)
    found = (checks.find_unmapped(tree) + checks.find_upward(tree, plain)
             + checks.find_include_cpp(tree) + checks.find_cycles(tree, plain)
             + checks.find_host_api(tree) + checks.find_externs(reaches)
             + checks.find_local_decls(decls))
    kinds = [k for k in checks.KINDS if not k.startswith("header-")]
    if args.headers:
        if args.host not in tree.layout.header_check:
            sys.exit("depcheck: the layer map has no header_check for host %s"
                     % args.host)
        found += checks.find_headers(headers.check(tree, args.host))
        kinds += ["header-alone", "header-broken"]
    return found, reaches, decls, kinds


def print_list(what, tree, found, reaches, decls):
    if what == "modules":
        print(report.module_table(report.module_rows(tree, found, reaches, decls)))
    elif what == "arrows":
        print(report.module_arrows(tree))
    elif what == "dot":
        print(report.dot(tree))
    elif what == "edges":
        for e in tree.edges:
            print("%s:%d -> %s  [%s]%s" % (
                e.src, e.line, e.dst, " ".join(e.hosts),
                "  if " + e.conditions if e.conditions else ""))
    elif what == "loose":
        for l in tree.loose:
            print("%s:%d  %s  %s" % (l.src, l.line, l.kind, l.name))
    elif what == "externs":
        for r in reaches:
            print("%s  %s -> %s  %s  (%s)" % (r.name, r.owner, r.user, r.via,
                                               ", ".join(r.users)))
    elif what == "violations":
        for v in found:
            print("%s %s\n    %s" % (v.kind, v.key, v.detail))


def print_result(tree, found, new, kinds, stale):
    modules = {m for m in tree.module.values()}
    print("deps: %d files in %d modules, %d includes between them"
          % (len(tree.files), len(modules), len(tree.edges)))
    print("  %-14s %6s %6s %6s" % ("kind", "found", "known", "new"))
    for kind in kinds:
        n_found = sum(1 for v in found if v.kind == kind)
        n_new = sum(1 for v in new if v.kind == kind)
        print("  %-14s %6d %6d %6d" % (kind, n_found, n_found - n_new, n_new))
    for v in new:
        print("NEW %s %s\n    %s" % (v.kind, v.key, v.detail))
    if stale:
        print("allow entries that allow nothing any more (%d); remove them:" % len(stale))
        for kind, key in stale:
            print("  %s %s" % (kind, key))


def main(argv):
    args = parse_args(argv)
    try:
        tree = trees.Tree(args.root, layout.Layout.load(args.layers))
        allowed = checks.Allowed()
        for path in args.allow:
            allowed.read(path)
    except (layout.LayoutError, checks.AllowError, OSError) as e:
        sys.exit("depcheck: %s" % e)

    found, reaches, decls, kinds = gather(tree, args)
    if args.write_externs:
        checks.write_allow_file(
            args.write_externs,
            "as found when the check was added; each is to become an interface, "
            "a context structure or a declaration in a header (tools/deps/REPORT.md)",
            [v for v in found if v.kind in ("extern", "local-decl")],
            "# Globals defined in one module and used in another (extern), and\n"
            "# functions of another module that a file declares for itself\n"
            "# instead of including a header (local-decl).\n"
            "# Written by: python3 -I tools/deps/depcheck.py --write-externs FILE\n"
            "# Remove lines as they are fixed. Do not add any.")
    if args.list:
        print_list(args.list, tree, found, reaches, decls)
        return 0
    new, _ = checks.split(found, allowed)
    stale = allowed.unused(kinds)
    print_result(tree, found, new, kinds, stale)
    if new:
        print("deps: FAIL, %d new" % len(new))
        return 1
    if stale and args.strict:
        print("deps: FAIL, allow entries to remove: %d (--strict)" % len(stale))
        return 1
    print("deps: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
