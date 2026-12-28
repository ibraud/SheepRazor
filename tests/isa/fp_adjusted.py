#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#
# A check of the scalar FP arithmetic and frsp with FPSCR[OE] or FPSCR[UE]
# set, against the rules of "PowerPC Microprocessor Family: The Programming
# Environments for 32-Bit Microprocessors" (the PEM), applied to run.sh's
# dump. Exact arithmetic (fractions); it shares no code with the emulator.
# The baseline pins the emulator's results; this says that those whose
# result overflows with OE set, or is tiny with UE set, are the PEM's.
#
#   python3 -I fp_adjusted.py DUMP     check a saved dump: run.sh's standard
#                                      error from run.sh dump with the
#                                      instructions below
#   python3 -I fp_adjusted.py          make the dump with run.sh first: the
#                                      interp leg, or more with run.sh's
#                                      options after a -- (-- --legs jit)
#   python3 -I fp_adjusted.py --rows [FILE]
#                                      check the results and FPSCRs that the
#                                      fp-adjusted set of isa_test.inc (or
#                                      FILE) wants, row by row; no emulator
#
# Every leg in the dump is checked. Exit 0: every checked result is the
# PEM's; 1: one is not; 2: no dump or nothing to check.
#
# A result that is not the PEM's on a line that tests/isa/exceptions.txt
# (or the file SS_ISA_EXCEPTIONS names, as for run.sh) excepts for the
# host and leg is counted as excepted, with the exception's reason, not as
# a fault: the same open faults as run.sh check. The host is the one the
# dump's "ISA-TEST: dump on HOST" line names; a dump without it is
# checked with no exceptions.
#
# The rules, by the PEM's section and page (paraphrased):
# - The instructions: fadd, fsub, fmul, fdiv, fmadd, fmsub, fnmadd and
#   fnmsub, their single-precision forms, and frsp. The intermediate result
#   is the exact one (frsp: frB); fnmadd and fnmsub negate the rounded one.
# - Overflow with OE set (Table 3-14, p. 3-41; Figure 3-24, p. 3-40): the
#   intermediate result rounded with an unbounded exponent is above the
#   format's largest number. frD is the intermediate result with its
#   exponent less 1536 (double) or 192 (single and frsp), rounded; OX and
#   FEX are set.
# - Underflow with UE set (3.3.6.2.2 and Table 3-16, pp. 3-42, 3-43): the
#   intermediate result is not zero and below the format's least normal
#   number, before rounding, exact or not. frD is the intermediate result
#   with its exponent plus 1536 or 192, rounded; UX and FEX are set.
# - frsp whose adjusted result is still outside a single's normal range
#   (D.4.1, pp. D-9 to D-13): frD is frB rounded to 24 bits, its exponent
#   less or plus 192, in double format with no range check.
# - Inexact (3.3.6.2.3, p. 3-43): XX, FI and FR say how the adjusted result
#   was rounded. FPRF is a normal number of frD's sign. FX is set when an
#   exception bit goes from 0 to 1; VX and FEX are the summaries (Table
#   2-4, from p. 2-8). The record forms copy FPSCR[0-3] into CR1.
# - Not checked, and counted apart:
#   - a case with neither: no overflow with OE set, no tiny result with UE
#     set, a NaN or infinite operand, an invalid operation or zero divide;
#   - a single-precision form with an operand that is not a single (2-4,
#     3-24: the result is undefined);
#   - an arithmetic instruction's adjusted result still outside the
#     format's normal range, for which the PEM gives none.
import os
import re
import sys
from fractions import Fraction as F

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))     # python3 -I leaves it out
import isa_dump     # noqa: E402  (the dump's reader and the table)

SIGN = 1 << 63
INF = 0x7ff0000000000000
FX, FEX, VX, OX, UX, ZX, XX = 1 << 31, 1 << 30, 1 << 29, 1 << 28, 1 << 27, 1 << 26, 1 << 25
VXALL = 0x01f80700
STICKY = OX | UX | ZX | XX | VXALL
FR, FI = 1 << 18, 1 << 17
FPRF = 0x1f << 12
VE, OE, UE, ZE, XE = 0x80, 0x40, 0x20, 0x10, 0x08
DBL = (53, 1536, (2 - F(1, 2 ** 52)) * F(2) ** 1023, F(1, 2 ** 1022))
SGL = (24, 192, (2 - F(1, 2 ** 23)) * F(2) ** 127, F(1, 2 ** 126))

# By the extended opcode (bits 26-30) of primary opcodes 59 and 63: the
# intermediate result of frA, frB, frC, and whether it is negated after
# rounding
ARITH = {
    18: ("fdiv", lambda a, b, c: None if b == 0 else a / b, False),
    20: ("fsub", lambda a, b, c: a - b, False),
    21: ("fadd", lambda a, b, c: a + b, False),
    25: ("fmul", lambda a, b, c: a * c, False),
    28: ("fmsub", lambda a, b, c: a * c - b, False),
    29: ("fmadd", lambda a, b, c: a * c + b, False),
    30: ("fnmsub", lambda a, b, c: a * c - b, True),
    31: ("fnmadd", lambda a, b, c: a * c + b, True),
}
NAMES = {n for n, _, _ in ARITH.values()} | {n + "s" for n, _, _ in ARITH.values()} | {"frsp"}


def finite(u):
    return (u & ~SIGN) < INF


def value(u):
    """The exact value of a finite double."""
    e = (u >> 52) & 0x7ff
    m = u & ((1 << 52) - 1)
    v = F(m, 2 ** 1074) if e == 0 else F(m | 1 << 52) * F(2) ** (e - 1075)
    return -v if u & SIGN else v


def exponent(a):
    """floor(log2(a)) for a > 0"""
    e = a.numerator.bit_length() - a.denominator.bit_length()
    return e - 1 if F(2) ** e > a else e


def is_single(u):
    a = abs(value(u))
    if a == 0:
        return True
    if a > SGL[2]:
        return False
    return (a / F(2) ** (max(exponent(a), -126) - 23)).denominator == 1


def round_to(x, p, rn):
    """x rounded to p significant bits with an unbounded exponent, in the
    mode RN; and whether that was inexact, and whether the magnitude grew"""
    if x == 0:
        return x, False, False
    q = F(2) ** (exponent(abs(x)) - (p - 1))
    t = x / q
    lo = t.numerator // t.denominator       # floor
    frac = t - lo
    if frac == 0:
        return x, False, False
    if rn == 0:
        r = lo + 1 if frac > F(1, 2) or (frac == F(1, 2) and lo % 2) else lo
    elif rn == 1:
        r = lo + 1 if x < 0 else lo         # toward zero
    elif rn == 2:
        r = lo + 1                          # toward +infinity
    else:
        r = lo                              # toward -infinity
    v = r * q
    return v, True, abs(v) > abs(x)


def bits(v):
    """The double of a normal value"""
    a = abs(v)
    e = exponent(a)
    m = (a / F(2) ** e - 1) * (1 << 52)
    assert m.denominator == 1 and -1022 <= e <= 1023
    return (SIGN if v < 0 else 0) | ((e + 1023) << 52) | int(m)


def decode(op):
    """(name, rd, ra, rb, rc, single) of an instruction checked here, or None"""
    prim, rd, ra, rb, rc = op >> 26, (op >> 21) & 31, (op >> 16) & 31, (op >> 11) & 31, (op >> 6) & 31
    if prim == 63 and (op >> 1) & 0x3ff == 12:
        return "frsp", rd, ra, rb, rc, True
    if prim in (59, 63) and (op >> 1) & 31 in ARITH:
        name = ARITH[(op >> 1) & 31][0]
        return name + ("s" if prim == 59 else ""), rd, ra, rb, rc, prim == 59
    return None


def expect(cs):
    """(frD, the bits the operation sets) by the PEM, or a reason it is not checked"""
    op, fin = cs["op"], cs["fpscr"]
    name, rd, ra, rb, rc, single = decode(op)
    fr = cs["fr"]
    if name == "frsp":
        used = (1,)
    else:
        used = {"fmul": (0, 2), "fadd": (0, 1), "fsub": (0, 1), "fdiv": (0, 1)}.get(name.rstrip("s"), (0, 1, 2))
    regs = [fr.get(r) for r in (ra, rb, rc)]
    if any(regs[i] is None for i in used):
        return "no operand in the dump"
    if not all(finite(regs[i]) for i in used):
        return "neither"
    a, b, c = (value(u) if i in used else F(0) for i, u in enumerate(regs))
    if name == "frsp":
        x, negate = b, False
    else:
        _, f, negate = ARITH[(op >> 1) & 31]
        if single and not all(is_single(regs[i]) for i in used):
            return "undefined"
        x = f(a, b, c)
        if x is None:
            return "neither"                # a zero divide or 0/0
    p, k, largest, least = SGL if single else DBL
    rn = fin & 3
    over, _, _ = round_to(x, p, rn)
    if fin & OE and abs(over) > largest:
        adj, raised = x / F(2) ** k, OX
    elif fin & UE and x != 0 and abs(x) < least:
        adj, raised = x * F(2) ** k, UX
    else:
        return "neither"
    r, inexact, grew = round_to(adj, p, rn)
    if name != "frsp" and not least <= abs(r) <= largest:
        return "out of range"
    if negate:
        r = -r
    return bits(r), raised | (XX | FI if inexact else 0) | (FR if grew else 0)


def want_fpscr(fin, want_d, set_):
    """The FPSCR after an adjusted result WANT_D that sets the bits SET_,
    from FIN before"""
    want = (fin & ~(FR | FI | FPRF)) | set_
    want = (want & ~FPRF) | ((0x08 if want_d & SIGN else 0x04) << 12)
    if (want ^ fin) & STICKY & ~fin:
        want |= FX
    want &= ~(VX | FEX)
    if want & VXALL:
        want |= VX
    if (want & VX and want & VE) or (want & OX and want & OE) or (want & UX and want & UE) \
            or (want & ZX and want & ZE) or (want & XX and want & XE):
        want |= FEX
    return want


def check_case(cs, ch, e):
    """The faults of one leg's result against the PEM's"""
    op = cs["op"]
    rd, rc = (op >> 21) & 31, op & 1
    fin, crin = cs["fpscr"], cs["cr"]
    d = int(ch["f%d" % rd], 16) if "f%d" % rd in ch else cs["fr"].get(rd)
    fout = int(ch["fpscr"], 16) if "fpscr" in ch else fin
    crout = int(ch["cr"], 16) if "cr" in ch else crin
    want_d, set_ = e
    bad = []
    if d != want_d:
        bad.append("frD %s, want %016x" % ("unknown" if d is None else "%016x" % d, want_d))
    want = want_fpscr(fin, want_d, set_)
    if fout != want:
        bad.append("fpscr %08x, want %08x" % (fout, want))
    want_cr = (crin & ~0x0f000000) | ((want >> 28) << 24) if rc else crin
    if crout != want_cr:
        bad.append("cr %08x, want %08x" % (crout, want_cr))
    for k in ch:
        if k not in ("f%d" % rd, "fpscr", "cr"):
            bad.append("%s changed" % k)
    return bad


def glob(pattern, s):
    """run.sh check's globs (isa_glob_list in isa_test.inc): '*' and '?'
    only, so that "fmadd[.]" is itself; a comma separates alternatives"""
    for p in pattern.split(","):
        expr = "".join(".*" if c == "*" else "." if c == "?" else re.escape(c) for c in p)
        if re.fullmatch(expr, s, re.S):
            return True
    return False


def read_exceptions(lines):
    """[(ROW, CLASS, ENGINE, REASON)] of an exceptions file's lines"""
    out = []
    for line in lines:
        if line.startswith("#") or not line.strip():
            continue
        t = line.split(None, 3)
        if len(t) >= 3:
            out.append((t[0], t[1], t[2], t[3].strip() if len(t) > 3 else ""))
    return out


def find_exception(exceptions, key, engine):
    """The reason of the first exception for the row KEY ("ROW CLASS") on
    ENGINE ("HOST/LEG"), or None"""
    row, cls = key.split(" ", 1)
    for e_row, e_cls, e_eng, reason in exceptions:
        if glob(e_row, row) and glob(e_cls, cls) and glob(e_eng, engine):
            return reason
    return None


def read_host(lines):
    """The host the dump was made on ("macos-arm64"), or None"""
    for line in lines:
        m = re.match(r"ISA-TEST: dump on (\S+?);", line)
        if m:
            return m.group(1)
    return None


def check_dump(cases, host=None, exceptions=()):
    """The table's rows, the number of faulty leg results, and the first 40
    of them as lines. A faulty result on a line excepted for HOST and its
    leg counts under the row's "excepted", with the reason in "reasons"."""
    rows = {}
    mismatches = []
    for cs in cases:
        d = decode(cs["op"])
        if d is None or d[0] not in NAMES or cs["fpscr"] is None or not cs["fpscr"] & (OE | UE):
            continue
        row = rows.setdefault(cs["key"], {"cases": 0, "ok": {}, "unchecked": {}, "excepted": {}, "reasons": set()})
        row["cases"] += 1
        e = expect(cs)
        for leg, ch in cs["out"].items():
            if isinstance(e, str):
                row["unchecked"][leg] = row["unchecked"].get(leg, 0) + 1
                continue
            bad = check_case(cs, ch, e)
            row["ok"][leg] = row["ok"].get(leg, 0) + (not bad)
            if not bad:
                continue
            reason = find_exception(exceptions, cs["key"], "%s/%s" % (host, leg)) if host else None
            if reason is not None:
                row["excepted"][leg] = row["excepted"].get(leg, 0) + 1
                row["reasons"].add(reason)
                continue
            mismatches.append("MISMATCH %s %s op %08x %s: fpscr %08x: %s" % (
                cs["key"], cs["where"], cs["op"], leg, cs["fpscr"], "; ".join(bad)))
    return rows, len(mismatches), mismatches[:40]


def read_cases(lines):
    cases = isa_dump.read_dump(lines, "f", "fpscr", lambda words: int(words[0], 16))
    for cs in cases:
        cs["fr"], cs["fpscr"] = cs["reg"], cs["status"]
    return cases


NUM = r"(0x[0-9a-fA-F]+|0)(?:ULL)?"


def read_rows(text):
    """The rows of the fp-adjusted set in isa_test.inc's TEXT, as (name, op,
    FPSCR before, f1, f2, f3, f0 wanted, FPSCR wanted): the plain rows, and
    the zero-addend rows with +0 and -0 in f2 in each rounding mode"""
    start = text.find("int isa_tester::check_fp_adjusted(")
    if start < 0:
        return []
    body = text[start:text.index("\n}\n", start)]
    out = []
    plain = r"\{ %s, \"([^\"]*)\" \}" % ", ".join([NUM] * 7)
    for m in re.finditer(plain, body):
        v = [int(x, 16) if x != "0" else 0 for x in m.groups()[:7]]
        out.append((m.group(8), v[0], v[1], v[2], v[3], v[4], v[5], v[6]))
    four = r"\{ %s \}" % ", ".join([NUM] * 4)
    zero = r"\{ %s,\s*%s,\s*%s, \"([^\"]*)\" \}" % (", ".join([NUM] * 4), four, four)
    for m in re.finditer(zero, body):
        v = [int(x, 16) if x != "0" else 0 for x in m.groups()[:12]]
        for z in (0, SIGN):
            for rn in range(4):
                out.append(("%s, frB %s0" % (m.group(13), "-" if z else "+"), v[0], v[1] | rn, v[2], z, v[3],
                            v[4 + rn], v[8 + rn]))
    return out


def check_rows(rows):
    """The faults of the rows' wanted results against the PEM's, as lines"""
    bad = []
    for name, op, fin, a, b, c, want_d, want in rows:
        e = expect({"op": op, "fpscr": fin, "fr": {1: a, 2: b, 3: c}})
        if isinstance(e, str):
            bad.append("ROW %s, fpscr %08x: wants an adjusted result, the PEM gives none (%s)" % (name, fin, e))
            continue
        faults = []
        if want_d != e[0]:
            faults.append("f0 %016x, the PEM's %016x" % (want_d, e[0]))
        if want != want_fpscr(fin, e[0], e[1]):
            faults.append("fpscr %08x, the PEM's %08x" % (want, want_fpscr(fin, e[0], e[1])))
        if faults:
            bad.append("ROW %s, fpscr %08x: %s" % (name, fin, "; ".join(faults)))
    return bad


def main_rows(argv):
    path = argv[0] if argv else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "SheepRazor",
                                             "src", "kpx_cpu", "isa_test.inc")
    with open(path) as f:
        rows = read_rows(f.read())
    if not rows:
        print("fp_adjusted.py: no fp-adjusted rows in %s" % path, file=sys.stderr)
        return 2
    bad = check_rows(rows)
    for line in bad:
        print(line)
    if bad:
        print("fp_adjusted.py: %d of %d rows want what the PEM does not give" % (len(bad), len(rows)))
        return 1
    print("fp_adjusted.py: %d rows, each wants the PEM's result and FPSCR" % len(rows))
    return 0


def main(argv):
    if argv[1:2] == ["--rows"]:
        return main_rows(argv[2:])
    globs = sorted(n + "*" for n in NAMES)
    lines = isa_dump.dump_lines(argv, ([], ["dump"] + globs))
    host = read_host(lines)
    exceptions = []
    if host:
        path = os.environ.get("SS_ISA_EXCEPTIONS") or os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                                   "exceptions.txt")
        with open(path) as f:
            exceptions = read_exceptions(f)
    rows, faults, shown = check_dump(read_cases(lines), host, exceptions)
    for line in shown:
        print(line)
    if not rows:
        print("fp_adjusted.py: no case with OE or UE set in the dump", file=sys.stderr)
        return 2
    legs = isa_dump.leg_order({l for r in rows.values() for l in list(r["ok"]) + list(r["unchecked"])})
    isa_dump.print_table(rows, legs, 18, "unchecked",
                         "not checked (no adjusted result, or one the PEM leaves undefined)")
    excepted = {l: sum(r["excepted"].get(l, 0) for r in rows.values()) for l in legs}
    if any(excepted.values()):
        print("not the PEM's, but excepted on %s: %s" % (host, ", ".join("%s %d" % (l, excepted[l]) for l in legs)))
        for key in sorted(k for k in rows if rows[k]["reasons"]):
            for reason in sorted(rows[key]["reasons"]):
                print("  %s: %s" % (key, reason))
    if faults:
        print("fp_adjusted.py: %d leg results break the PEM's rules" % faults)
        return 1
    print("fp_adjusted.py: every adjusted result is the PEM's%s" % (
        ", but for those excepted" if any(excepted.values()) else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
