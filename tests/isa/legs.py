#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Each JIT leg against the interpreter's leg, case by case.

    python3 -I tests/isa/legs.py [--bin PATH] [GLOB...]
    python3 -I tests/isa/legs.py --dump FILE

run.sh check compares each leg with the baseline, and an exception hides a
whole row on a host: there the JIT may differ from the interpreter unseen.
This runs run.sh dump with the JIT legs for the instructions named (by
default the scalar floating-point arithmetic, loads, stores and moves, which
the dyngen JIT compiles itself) and compares every case's results on the jit
and jit-block legs with the interpreter's on the same host. It prints the
first differing case of each row and leg. Exit 0 when none differs, 1 when
some do, 2 when no JIT leg ran (a build without a JIT, or one whose JIT legs
the test skips).
"""
import collections
import os
import subprocess
import sys

DEFAULT = ["fadd*", "fsub*", "fmul*", "fdiv*", "fmadd*", "fmsub*", "fnm*",
           "lfs*", "lfd*", "stfs*", "stfd*", "fabs*", "fneg*", "fnabs*", "fmr*", "fsel*"]


def compare(lines):
    total = collections.Counter()
    bad = collections.Counter()
    first = {}
    row = head = interp = None
    ins = []
    for line in lines:
        if not line.startswith("ISA-DUMP:"):
            continue
        t = line[len("ISA-DUMP:"):].rstrip("\r\n")
        if not t.startswith("   "):
            p = t.split()
            row, head, interp, ins = (p[0], p[1]), t.strip(), None, []
        elif " out interp" in t:
            interp = t.split(":", 1)[1].strip()
        elif " out " in t:
            leg = t.split(":", 1)[0].split()[-1]
            value = t.split(":", 1)[1].strip()
            total[(row, leg)] += 1
            if value != interp:
                bad[(row, leg)] += 1
                first.setdefault((row, leg), (head, ins[:], interp, value))
        else:
            ins.append(t.strip())
    return total, bad, first


def main():
    args = sys.argv[1:]
    here = os.path.dirname(os.path.abspath(__file__))
    if args[:1] == ["--dump"]:
        with open(args[1], errors="replace") as f:
            lines = f.readlines()
    else:
        cmd = ["sh", os.path.join(here, "run.sh")]
        if args[:1] == ["--bin"]:
            cmd += args[:2]
            args = args[2:]
        cmd += ["--legs", "jit,jit-block", "dump"] + (args or DEFAULT)
        out = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        lines = out.stdout.decode(errors="replace").splitlines(True)
    total, bad, first = compare(lines)
    if not total:
        print("legs: no JIT leg ran")
        return 2
    for key in sorted(bad):
        (name, cls), leg = key
        head, ins, interp, value = first[key]
        print("legs: %s %s on %s: %d of %d cases differ; the first:" % (name, cls, leg, bad[key], total[key]))
        print("    " + head)
        for i in ins:
            print("      " + i)
        print("      interp: " + str(interp))
        print("      %s: %s" % (leg, value))
    rows = len(set(k[0] for k in total))
    print("legs: %d rows, %d cases on the JIT legs, %d differ from the interpreter's" %
          (rows, sum(total.values()), sum(bad.values())))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
