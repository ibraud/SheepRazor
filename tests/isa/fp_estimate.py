#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#
# A check of fres and frsqrte against the rules of "PowerPC Microprocessor
# Family: The Programming Environments for 32-Bit Microprocessors" (the
# PEM), applied to run.sh's dump. Exact arithmetic (fractions); it shares
# no code with the emulator. The baseline pins the emulator's own
# estimate; this says that estimate is one the architecture allows.
#
#   python3 -I fp_estimate.py DUMP     check a saved dump: run.sh's standard
#                                      error from run.sh dump 'fres*' 'frsqrte*'
#   python3 -I fp_estimate.py          make the dump with run.sh first: the
#                                      interp leg, or more with run.sh's
#                                      options after a -- (-- --legs jit)
#
# Every leg in the dump is checked. Exit 0: every result is allowed; 1: one
# is not; 2: no dump or nothing to check.
#
# The rules, by the PEM's section and page (paraphrased):
# - fres (pp. 8-88, 8-89): a single-precision estimate of 1/frB whose
#   error is at most 1/256 of 1/frB. Taken here as |est - 1/b| <= |1/b|/256,
#   est a single (3.3.4, p. 3-24: single-precision results have the low 29
#   fraction bits clear) with frB's sign. Where 1/b is below the normal
#   single range, the denormalized result may be one more 2^-149 step off.
# - frsqrte (pp. 8-91, 8-92): a double-precision estimate of 1/sqrt(frB)
#   whose error is at most 1/32 of it: (31/32)^2 <= est^2 * b <= (33/32)^2,
#   tested exactly.
# - Special values, from both pages' tables: -0 and +0 give -inf and +inf
#   with ZX; +inf gives +0, and for fres -inf gives -0; for frsqrte any
#   value below zero (not -0) is an invalid square root, VXSQRT; a signaling
#   NaN sets VXSNAN.
# - NaN results (3.3.1.7, pp. 3-21, 3-22): frB's NaN made quiet; for fres
#   its low 29 bits may also be cleared (3.3.4). A generated NaN is the
#   default one, 0x7FF8000000000000.
# - With VE set, an invalid operation (Table 3-12, p. 3-38), and with ZE
#   set, a zero divide (Table 3-13, p. 3-39), leave frD and FPRF as they
#   were; the exception bits are still set.
# - Overflow with OE clear (3.3.6.2.1, Tables 3-14 and 3-15, pp. 3-41,
#   3-42): by the rounding mode and the sign, an infinity or the largest
#   single; OX is set. Underflow with UE clear (3.3.6.2.2, pp. 3-42,
#   3-43) is tiny before rounding and inexact, which an estimate leaves
#   open, so UX is allowed only where 1/b may be tiny.
# - Status bits: those listed on each instruction's page (fres: OX, UX, ZX,
#   VXSNAN; frsqrte: ZX, VXSNAN, VXSQRT), FX when one goes from 0 to 1, and
#   the summaries VX and FEX (Table 2-4, from p. 2-8). XX is not in fres's
#   list; it is allowed only with an OX or UX this instruction raised
#   (Table 3-14). FR and FI are left undefined (p. 3-27; both pages) and
#   not checked. No other FPSCR bit may change.
# - FPRF (Table 2-5, p. 2-10): the class of the result, of a single for fres.
# - The record forms copy FPSCR's FX, FEX, VX and OX into CR1; the rest of
#   CR is unchanged.
# - Not checked, and counted apart: an overflow with OE set, or an
#   underflow with UE set. The PEM scales those results by an exponent
#   bias (Tables 3-14 and 3-16), which the emulator does not do.
import os
import subprocess
import sys
from fractions import Fraction as F

SIGN = 1 << 63
QUIET = 1 << 51
DNAN = 0x7ff8000000000000
LOW29 = (1 << 29) - 1
INF = 0x7ff0000000000000
FLT_MAX = F(2 ** 128 - 2 ** 104)
FLT_MAX_BITS = 0x47efffffe0000000
FLT_MIN = F(1, 2 ** 126)
DBL_MIN = F(1, 2 ** 1022)
STEP = F(1, 2 ** 149)

FX, FEX, VX, OX, UX, ZX, XX = 1 << 31, 1 << 30, 1 << 29, 1 << 28, 1 << 27, 1 << 26, 1 << 25
VXSNAN, VXSQRT = 1 << 24, 1 << 9
VXALL = 0x01f80700                       # VXSNAN to VXVC, VXSOFT, VXSQRT, VXCVI
STICKY = OX | UX | ZX | XX | VXALL
FR_FI = (1 << 18) | (1 << 17)
FPRF = 0x1f << 12
VE, OE, UE, ZE, XE = 0x80, 0x40, 0x20, 0x10, 0x08
NAMES = {"fres", "frsqrte"}
CLASS = {"qnan": 0x11, "-inf": 0x09, "-norm": 0x08, "-den": 0x18, "-zero": 0x12,
         "+zero": 0x02, "+den": 0x14, "+norm": 0x04, "+inf": 0x05}


def isnan(u):
    return (u & ~SIGN) > INF


def issnan(u):
    return isnan(u) and not u & QUIET


def isinf(u):
    return (u & ~SIGN) == INF


def iszero(u):
    return (u & ~SIGN) == 0


def value(u):
    """The exact value of a finite double."""
    e = (u >> 52) & 0x7ff
    m = u & ((1 << 52) - 1)
    v = F(m, 2 ** 1074) if e == 0 else F(m | 1 << 52) * F(2) ** (e - 1075)
    return -v if u & SIGN else v


def exponent(a):
    e = a.numerator.bit_length() - a.denominator.bit_length()
    return e - 1 if F(2) ** e > a else e


def is_single(u):
    if isnan(u):
        return not u & LOW29
    if isinf(u) or iszero(u):
        return True
    a = abs(value(u))
    if a > FLT_MAX:
        return False
    return (a / F(2) ** (max(exponent(a), -126) - 23)).denominator == 1


def classify(u, single):
    s = "-" if u & SIGN else "+"
    if isnan(u):
        return "qnan"
    if isinf(u):
        return s + "inf"
    if iszero(u):
        return s + "zero"
    return s + ("den" if abs(value(u)) < (FLT_MIN if single else DBL_MIN) else "norm")


def overflow_result(neg, rn):
    """Table 3-15: an infinity, or the largest single, by RN and the sign."""
    to_inf = rn == 0 or (rn == 2 and not neg) or (rn == 3 and neg)
    return (SIGN if neg else 0) | (INF if to_inf else FLT_MAX_BITS)


def expect(name, b, fin):
    """What the PEM allows for frB = b under FPSCR fin, as a dict:
    exc: bits that must be set; may: bits that may be set;
    result: None (frD and FPRF unchanged), or (allowed words, class),
    or (a test of the word, single); scaled: not checked."""
    fres = name == "fres"
    e = {"exc": 0, "may": 0, "result": None, "scaled": None}
    neg = bool(b & SIGN)
    if isnan(b):
        q = b | QUIET
        if issnan(b):
            e["exc"] = VXSNAN
            if fin & VE:
                return e
        e["result"] = ({q, q & ~LOW29} if fres else {q}, "qnan")
        return e
    if iszero(b):
        e["exc"] = ZX
        if not fin & ZE:
            e["result"] = ({(b & SIGN) | INF}, "-inf" if neg else "+inf")
        return e
    if not fres and neg:
        e["exc"] = VXSQRT
        if not fin & VE:
            e["result"] = ({DNAN}, "qnan")
        return e
    if isinf(b):
        e["result"] = ({b & SIGN}, "-zero" if neg else "+zero")
        return e
    x = value(b)
    if not fres:
        lo, hi = F(31, 32) ** 2, F(33, 32) ** 2

        def ok(u):
            if u & SIGN or isnan(u) or isinf(u) or iszero(u):
                return False
            return lo <= value(u) ** 2 * x <= hi
        e["result"] = (ok, False)
        return e
    r = 1 / x
    ar = abs(r)
    ox_must = ar * F(255, 256) >= F(2) ** 128
    ox_may = ar * F(257, 256) > FLT_MAX
    tiny_may = ar * F(255, 256) < FLT_MIN
    if ox_may and fin & OE:
        e["scaled"] = "an overflow with OE set"
        return e
    if tiny_may and fin & UE:
        e["scaled"] = "an underflow with UE set"
        return e
    over = overflow_result(neg, fin & 3)
    slack = STEP if tiny_may else 0

    def ok(u):
        if isnan(u) or bool(u & SIGN) != neg or not is_single(u):
            return False
        if ox_must or isinf(u):
            return u == over
        return abs(value(u) - r) <= ar / 256 + slack
    e["result"] = (ok, True)
    if ox_must:
        e["exc"] |= OX
    if ox_may:
        e["may"] |= OX
    if tiny_may:
        e["may"] |= UX
    return e


def check_case(cs, name, ch):
    """The faults of one leg's result, or None for a case not checked."""
    op = cs["op"]
    rd, rb, rc = (op >> 21) & 31, (op >> 11) & 31, op & 1
    b = cs["fr"][rb]
    fin, crin = cs["fpscr"], cs["cr"]
    dold = cs["fr"][rd]
    d = int(ch["f%d" % rd], 16) if "f%d" % rd in ch else dold
    fout = int(ch["fpscr"], 16) if "fpscr" in ch else fin
    crout = int(ch["cr"], 16) if "cr" in ch else crin
    e = expect(name, b, fin)
    if e["scaled"]:
        return None
    bad = []
    res = e["result"]
    exc, may = e["exc"], e["may"]
    if res is None:
        if d != dold:
            bad.append("frD %016x, want it unchanged" % d)
        if (fout ^ fin) & FPRF:
            bad.append("FPRF changed, want it unchanged")
    else:
        words, cls = res
        if isinstance(words, set):
            if d not in words:
                bad.append("frD %016x, want %s" % (d, " or ".join("%016x" % w for w in sorted(words))))
            want = CLASS[cls]
        else:
            if not words(d):
                bad.append("frD %016x outside the bound" % d)
            want = CLASS[classify(d, cls)]
            if name == "fres" and isinf(d):
                exc |= OX
        if (fout & FPRF) >> 12 != want:
            bad.append("FPRF %02x, want %02x" % ((fout & FPRF) >> 12, want))
    raised = fout & ~fin
    if name == "fres" and raised & (OX | UX):
        may |= XX
    must = (fin | exc) & STICKY
    got = fout & STICKY
    if got & ~(must | may):
        bad.append("bits %08x set" % (got & ~(must | may)))
    if must & ~got:
        bad.append("bits %08x not set" % (must & ~got))
    if bool(fout & FX) != bool(fin & FX or got & ~fin):
        bad.append("FX %d" % bool(fout & FX))
    if bool(fout & VX) != bool(fout & VXALL):
        bad.append("VX %d" % bool(fout & VX))
    enabled = ((fout & VX and fout & VE) or (fout & OX and fout & OE) or (fout & UX and fout & UE)
               or (fout & ZX and fout & ZE) or (fout & XX and fout & XE))
    if bool(fout & FEX) != bool(enabled):
        bad.append("FEX %d" % bool(fout & FEX))
    others = ~(STICKY | FX | FEX | VX | FR_FI | FPRF) & 0xffffffff
    if (fout ^ fin) & others:
        bad.append("FPSCR bits %08x changed" % ((fout ^ fin) & others))
    if rc:
        want_cr = (crin & ~0x0f000000) | ((fout >> 28) << 24)
        if crout != want_cr:
            bad.append("CR %08x, want %08x" % (crout, want_cr))
    elif crout != crin:
        bad.append("CR changed")
    for k in ch:
        if k not in ("f%d" % rd, "fpscr", "cr"):
            bad.append("%s changed" % k)
    return bad


def parse_changes(s):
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


def read_dump(lines):
    """The cases: [{key, where, op, fr {n: bits}, cr, fpscr, out {leg: changes}}]."""
    cases = []
    cur = None
    for line in lines:
        if not line.startswith("ISA-DUMP:"):
            continue
        body = line[len("ISA-DUMP:"):].rstrip("\n")
        t = body.split()
        if body.startswith("   out "):
            leg, rest = body[len("   out "):].split(":", 1)
            cur["out"][leg] = parse_changes(rest)
        elif body.startswith("   in "):
            if t[1] == "cr":
                cur["cr"] = int(t[2], 16)
                if "fpscr" in t:
                    cur["fpscr"] = int(t[t.index("fpscr") + 1], 16)
            elif t[1].startswith("f") and t[1][1:].isdigit():
                cur["fr"][int(t[1][1:])] = int(t[2], 16)
        else:
            # KEY CLASS SHAPE IMM #k op XXXXXXXX
            cur = {"key": t[0] + " " + t[1], "where": " ".join(t[2:5]),
                   "op": int(t[6], 16), "fr": {}, "cr": None, "fpscr": None, "out": {}}
            cases.append(cur)
    return cases


def main(argv):
    if len(argv) > 1 and argv[1] != "--":
        with open(argv[1]) as f:
            lines = f.readlines()
    else:
        here = os.path.dirname(os.path.abspath(__file__))
        cmd = ["sh", os.path.join(here, "run.sh")] + argv[2:] + ["dump", "fres*", "frsqrte*"]
        p = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        lines = p.stderr.splitlines(True)
    rows = {}
    faults = 0
    shown = 0
    for cs in read_dump(lines):
        name = cs["key"].split()[0].replace("[.]", "")
        if name not in NAMES or cs["fpscr"] is None:
            continue
        row = rows.setdefault(cs["key"], {"cases": 0, "ok": {}, "unchecked": {}})
        row["cases"] += 1
        for leg, ch in cs["out"].items():
            bad = check_case(cs, name, ch)
            if bad is None:
                row["unchecked"][leg] = row["unchecked"].get(leg, 0) + 1
                continue
            row["ok"][leg] = row["ok"].get(leg, 0) + (not bad)
            if bad:
                faults += 1
                if shown < 40:
                    shown += 1
                    print("MISMATCH %s %s op %08x %s: frB %016x fpscr %08x: %s" % (
                        cs["key"], cs["where"], cs["op"], leg, cs["fr"][(cs["op"] >> 11) & 31],
                        cs["fpscr"], "; ".join(bad)))
    if not rows:
        print("fp_estimate.py: no fres or frsqrte cases in the dump", file=sys.stderr)
        return 2
    legs = sorted({l for r in rows.values() for l in list(r["ok"]) + list(r["unchecked"])},
                  key=lambda l: (l != "interp", l))
    print("%-18s %6s  %s" % ("row", "cases", "  ".join("%-10s" % l for l in legs)))
    for key in sorted(rows):
        r = rows[key]
        print("%-18s %6d  %s" % (key, r["cases"], "  ".join("%-10d" % r["ok"].get(l, 0) for l in legs)))
    print("%-18s %6d  %s" % ("total", sum(r["cases"] for r in rows.values()), "  ".join(
        "%-10d" % sum(r["ok"].get(l, 0) for r in rows.values()) for l in legs)))
    print("not checked (OE or UE set, a scaled result): %s" % ", ".join(
        "%s %d" % (l, sum(r["unchecked"].get(l, 0) for r in rows.values())) for l in legs))
    if faults:
        print("fp_estimate.py: %d leg results break the PEM's rules" % faults)
        return 1
    print("fp_estimate.py: every leg's result is one the PEM allows")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
