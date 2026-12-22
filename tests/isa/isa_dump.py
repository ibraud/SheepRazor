# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Reads the instruction test's dump (tests/isa/run.sh dump), for the
checkers beside it (altivec_fp.py, fp_estimate.py), and prints their tables.

A case in the dump is a head line, its inputs and each leg's changes:

    ISA-DUMP: KEY CLASS SHAPE IMM #k op XXXXXXXX
    ISA-DUMP:    in cr XXXXXXXX ... fpscr XXXXXXXX vscr XXXXXXXX
    ISA-DUMP:    in f1 XXXXXXXXXXXXXXXX          (or: in v2 X X X X)
    ISA-DUMP:    out interp: f1=... cr=...       (or: (no change))

The checkers run with python3 -I, which leaves the script's folder off the
path; each adds it before importing this.
"""

import os
import subprocess

MARK = "ISA-DUMP:"


def parse_changes(s):
    """A leg's changes, {name: text}; a value of several words keeps its spaces"""
    s = s.strip()
    if s == "(no change)":
        return {}
    out = {}
    cur = None
    for t in s.split(" "):
        if "=" in t:
            cur, v = t.split("=", 1)
            out[cur] = v
        elif cur:
            out[cur] += " " + t
    return out


def read_dump(lines, prefix, status, value):
    """The cases: [{key, where, op, reg {n: value}, cr, status, out {leg: changes}}].
    prefix: the letter of the registers to keep ("f" or "v"). status: the
    name of the status register to keep from the cr line ("fpscr" or
    "vscr"). value: makes a register's value from the words after its name."""
    cases = []
    cur = None
    for line in lines:
        if not line.startswith(MARK):
            continue
        body = line[len(MARK):].rstrip("\n")
        t = body.split()
        if body.startswith("   out "):
            leg, rest = body[len("   out "):].split(":", 1)
            cur["out"][leg] = parse_changes(rest)
        elif body.startswith("   in "):
            if t[1] == "cr":
                cur["cr"] = int(t[2], 16)
                if status in t:
                    cur["status"] = int(t[t.index(status) + 1], 16)
            elif t[1].startswith(prefix) and t[1][1:].isdigit():
                cur["reg"][int(t[1][1:])] = value(t[2:])
        else:
            cur = {"key": t[0] + " " + t[1], "where": " ".join(t[2:5]),
                   "op": int(t[6], 16), "reg": {}, "cr": None, "status": None, "out": {}}
            cases.append(cur)
    return cases


def dump_lines(argv, run_args):
    """The dump's lines: from the file argv[1] names, or from run.sh with
    run_args, after any options argv gives behind "--"."""
    if len(argv) > 1 and argv[1] != "--":
        with open(argv[1]) as f:
            return f.readlines()
    here = os.path.dirname(os.path.abspath(__file__))
    cmd = ["sh", os.path.join(here, "run.sh")] + run_args[0] + argv[2:] + run_args[1]
    p = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    return p.stderr.splitlines(True)


def instruction(case):
    """The case's instruction name, without the mark of a record form"""
    return case["key"].split()[0].replace("[.]", "")


def leg_order(legs):
    return sorted(legs, key=lambda l: (l != "interp", l))


def print_table(rows, legs, width, extra, note):
    """A line a row with its cases and each leg's count of good results, the
    totals, and one line of each leg's count under rows' extra key."""
    head = "%%-%ds %%6s  %%s" % width
    line = "%%-%ds %%6d  %%s" % width

    def counts(pick):
        return "  ".join("%-10d" % pick(l) for l in legs)
    print(head % ("row", "cases", "  ".join("%-10s" % l for l in legs)))
    for key in sorted(rows):
        r = rows[key]
        print(line % (key, r["cases"], counts(lambda l: r["ok"].get(l, 0))))
    print(line % ("total", sum(r["cases"] for r in rows.values()),
                  counts(lambda l: sum(r["ok"].get(l, 0) for r in rows.values()))))
    print("%s: %s" % (note, ", ".join(
        "%s %d" % (l, sum(r[extra].get(l, 0) for r in rows.values())) for l in legs)))
