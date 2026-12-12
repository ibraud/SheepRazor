#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#
# A model of the AltiVec floating-point instructions, written from the
# AltiVec Technology Programming Environments Manual (Rev. 3), checked
# against the results of every leg in run.sh's dump. Exact arithmetic
# (fractions), so it shares no code with the emulator.
#
#   python3 -I altivec_fp.py DUMP     check a saved dump: run.sh's standard
#                                     error from run.sh --legs jit,jit-block
#                                     dump 'v*fp*' 'vrfi*'
#   python3 -I altivec_fp.py          make the dump with run.sh first
#                                     (run.sh's options may follow a --)
#
# Each case's vD, CR6 (the record forms), the rest of CR and VSCR are
# checked for every leg in the dump. vctsxs and vctuxs are left out.
# Exit 0: every case matches the model, apart from the one documented
# ambiguity below; 1: a case does not; 2: no dump or nothing to check.
#
# The rules, by the manual's section and page:
# - VSCR[NJ] = 1 (3.2.1.2, p. 3-11): a denormal source is taken as a zero
#   of its sign, and a denormal result is delivered as a zero of its sign.
#   Underflow is judged before rounding (3.2.4.6, p. 3-14), so the model
#   gives a zero for a tiny exact result that rounds up to the smallest
#   normal number. The emulator flushes after rounding and keeps that
#   normal number; either is accepted, and counted as "ambiguous".
# - Arithmetic rounds to nearest, ties to even (3.2.3, p. 3-12).
# - A NaN source (3.2.4.1, p. 3-12; 3.2.5.1 and 3.2.5.2, p. 3-15) gives the
#   first NaN of vA, vB and vC, in that order, made quiet, never negated.
# - An invalid operation (3.2.4.2, p. 3-13; 3.2.5.5, p. 3-15) gives the
#   default NaN, 0x7FC00000.
# - Compares (3.2.4.1, p. 3-13): a NaN compares false; vcmpbfp gives both
#   out-of-bounds bits for it. The record forms set CR6 as Table 2-3
#   (p. 2-7) has it.
# - vrfin rounds ties to even (Table 6-2, p. 6-4); vrfiz, vrfip and vrfim
#   round toward zero, +infinity and -infinity.
# - vnmsubfp is the negation of the rounded vA*vC - vB (4.2.2.3, p. 4-16,
#   and its page, p. 6-109), so an exact zero comes out -0.
# - The estimates are checked against the error bounds on their pages and
#   the special values in their tables: vexptefp (p. 6-67, Table 6-5),
#   vlogefp (p. 6-69, Table 6-6), vrefp (p. 6-123, Table 6-7) and
#   vrsqrtefp (p. 6-132, Table 6-8).
import math
import os
import subprocess
import sys
from fractions import Fraction as F

SIGN = 0x80000000
QUIET = 0x00400000
DNAN = 0x7fc00000
TWO126 = F(1, 2 ** 126)

NAMES = {
    "vaddfp", "vsubfp", "vmaxfp", "vminfp", "vmaddfp", "vnmsubfp",
    "vrefp", "vrsqrtefp", "vexptefp", "vlogefp",
    "vrfin", "vrfiz", "vrfip", "vrfim",
    "vcmpeqfp", "vcmpgefp", "vcmpgtfp", "vcmpbfp",
}
ESTIMATES = {"vrefp", "vrsqrtefp", "vexptefp", "vlogefp"}


def isnan(x):
    return (x & 0x7fffffff) > 0x7f800000


def isinf(x):
    return (x & 0x7fffffff) == 0x7f800000


def isden(x):
    return (x & 0x7f800000) == 0 and (x & 0x7fffff) != 0


def iszero(x):
    return (x & 0x7fffffff) == 0


def val(x):
    """The exact value of a finite single."""
    e = (x >> 23) & 0xff
    m = x & 0x7fffff
    v = F(m, 2 ** 149) if e == 0 else F(m | 0x800000) * (F(2) ** (e - 150))
    return -v if x & SIGN else v


def flush(x, nj):
    return (x & SIGN) if nj and isden(x) else x


def single(a, s):
    """|a| rounded to a single, nearest-even, with gradual underflow."""
    e = a.numerator.bit_length() - a.denominator.bit_length()
    if F(2) ** e > a:
        e -= 1
    q = F(2) ** (max(e, -126) - 23)
    n = a / q
    i = n.numerator // n.denominator
    r = n - i
    if r > F(1, 2) or (r == F(1, 2) and i & 1):
        i += 1
    res = i * q
    if res >= F(2) ** 128:
        return s | 0x7f800000
    if res < TWO126:
        return s | int(res / F(1, 2 ** 149))
    ee = res.numerator.bit_length() - res.denominator.bit_length()
    if F(2) ** ee > res:
        ee -= 1
    m = res / F(2) ** (ee - 23)
    return s | ((ee + 127) << 23) | (int(m) & 0x7fffff)


def rnd(v, nj, zsign=0):
    """An exact value as the instruction delivers it: (word, alternative).
    alternative is the other accepted word for the ambiguous NJ case."""
    if v == 0:
        return zsign, None
    s = SIGN if v < 0 else 0
    a = -v if v < 0 else v
    w = single(a, s)
    if nj and a < TWO126:
        # Tiny before rounding: a zero; the emulator's rounded result
        # is accepted when it is the smallest normal number.
        return s, (w if (w & 0x7fffffff) == 0x00800000 else None)
    return w, None


def first_nan(*xs):
    for x in xs:
        if isnan(x):
            return x | QUIET
    return None


def add(a, b, nj, sub):
    n = first_nan(a, b)
    if n is not None:
        return n, None
    a, b = flush(a, nj), flush(b, nj)
    if sub:
        b ^= SIGN
    if isinf(a) or isinf(b):
        if isinf(a) and isinf(b) and (a ^ b) & SIGN:
            return DNAN, None
        return (a if isinf(a) else b), None
    z = a & b & SIGN if iszero(a) and iszero(b) else 0
    return rnd(val(a) + val(b), nj, z)


def fma(a, b, c, nj, neg):
    """vA*vC + vB, or for vnmsubfp -(vA*vC - vB)."""
    n = first_nan(a, b, c)
    if n is not None:
        return n, None
    a, b, c = flush(a, nj), flush(b, nj), flush(c, nj)
    if neg:
        b ^= SIGN
    ps = (a ^ c) & SIGN
    if (isinf(a) and iszero(c)) or (iszero(a) and isinf(c)):
        return DNAN, None
    alt = None
    if isinf(a) or isinf(c):
        if isinf(b) and (b & SIGN) != ps:
            return DNAN, None
        r = ps | 0x7f800000
    elif isinf(b):
        r = b
    else:
        p = val(a) * val(c)
        z = ps if (p == 0 and iszero(b) and (b & SIGN) == ps) else 0
        r, alt = rnd(p + val(b), nj, z)
    if neg:
        r ^= SIGN
        alt = None if alt is None else alt ^ SIGN
    return r, alt


def order(x):
    if isinf(x):
        return (1 if not x & SIGN else -1, F(0))
    return (0, val(x))


def maxmin(a, b, nj, ismax):
    n = first_nan(a, b)
    if n is not None:
        return n, None
    a, b = flush(a, nj), flush(b, nj)
    if iszero(a) and iszero(b):
        return ((a & b) if ismax else (a | b)) & SIGN, None
    if ismax:
        return (a if order(a) >= order(b) else b), None
    return (a if order(a) < order(b) else b), None


def compare(name, a, b, nj):
    if name == "vcmpbfp":
        if isnan(a) or isnan(b):
            return 0xc0000000
        a, b = flush(a, nj), flush(b, nj)
        le = order(a) <= order(b)
        ge = order(a) >= order(b ^ SIGN)
        return (0 if le else 0x80000000) | (0 if ge else 0x40000000)
    if isnan(a) or isnan(b):
        return 0
    oa, ob = order(flush(a, nj)), order(flush(b, nj))
    t = {"vcmpeqfp": oa == ob, "vcmpgefp": oa >= ob, "vcmpgtfp": oa > ob}[name]
    return 0xffffffff if t else 0


def round_int(name, b, nj):
    if isnan(b):
        return b | QUIET
    b = flush(b, nj)
    if isinf(b) or iszero(b):
        return b
    v = val(b)
    fl = v.numerator // v.denominator
    if name == "vrfim":
        i = fl
    elif name == "vrfip":
        i = fl if fl == v else fl + 1
    elif name == "vrfiz":
        i = fl if v >= 0 or fl == v else fl + 1
    else:
        r = v - fl
        i = fl + 1 if (r > F(1, 2) or (r == F(1, 2) and fl & 1)) else fl
    if i == 0:
        return b & SIGN
    return rnd(F(i), nj)[0]


def estimate(name, b, got, nj):
    """None when got meets the instruction page's rules for b, else why."""
    if isnan(b):
        return None if got == b | QUIET else "want the quieted NaN %08x" % (b | QUIET)
    b = flush(b, nj)
    if nj and isden(got):
        return "a denormal result under NJ"
    special = {
        "vrefp": {0x00000000: 0x7f800000, 0x80000000: 0xff800000,
                  0x7f800000: 0x00000000, 0xff800000: 0x80000000},
        "vrsqrtefp": {0x00000000: 0x7f800000, 0x80000000: 0xff800000,
                      0x7f800000: 0x00000000, 0xff800000: DNAN},
        "vlogefp": {0x00000000: 0xff800000, 0x80000000: 0xff800000,
                    0x7f800000: 0x7f800000, 0xff800000: DNAN},
        "vexptefp": {0x00000000: 0x3f800000, 0x80000000: 0x3f800000,
                     0x7f800000: 0x7f800000, 0xff800000: 0x00000000},
    }[name]
    if b in special:
        return None if got == special[b] else "want %08x" % special[b]
    x = float(val(b))
    if name in ("vrsqrtefp", "vlogefp") and x < 0:
        return None if got == DNAN else "want the default NaN"
    if isnan(got):
        return "a NaN for a number"
    if name == "vrefp":
        t = 1.0 / x
        tol = abs(t) / 4096
    elif name == "vrsqrtefp":
        t = 1.0 / math.sqrt(x)
        tol = abs(t) / 4096
    elif name == "vlogefp":
        t = math.log2(x)
        tol = 2.0 ** -5
        if abs(x - 1) > 0.125 and t != 0:
            tol = min(tol, abs(t) / 8)
    else:
        t = math.inf if x > 200 else 0.0 if x < -200 else 2.0 ** x
        tol = t / 16
        if x == int(x) and 2.0 ** -149 <= t < 2.0 ** 128:
            tol = 0.0
    big = 3.4028234663852886e38
    if math.isinf(t) or abs(t) > big:
        want = SIGN if t < 0 else 0
        return None if isinf(got) and (got & SIGN) == want else "want an infinity"
    if isinf(got):
        return None if abs(t) + tol > big else "an infinity for %g" % t
    gv = float(val(got))
    lo = 2.0 ** -126
    if abs(t) < lo:
        if nj:
            return None if iszero(got) or abs(t) + tol >= lo else "want a zero under NJ"
        tol = max(tol, 2.0 ** -149)
    if abs(gv - t) <= tol * (1 + 1e-12):
        return None
    return "error %.3g over %.3g (exact %.6g)" % (abs(gv - t), tol, t)


def expect(name, op, va, vb, vc, nj):
    """Per lane: (word, alternative) or None for an estimate."""
    out = []
    for w in range(4):
        a, b, c = va[w], vb[w], vc[w]
        if name in ("vaddfp", "vsubfp"):
            out.append(add(a, b, nj, name == "vsubfp"))
        elif name in ("vmaxfp", "vminfp"):
            out.append(maxmin(a, b, nj, name == "vmaxfp"))
        elif name in ("vmaddfp", "vnmsubfp"):
            out.append(fma(a, b, c, nj, name == "vnmsubfp"))
        elif name.startswith("vcmp"):
            out.append((compare(name, a, b, nj), None))
        elif name.startswith("vrfi"):
            out.append((round_int(name, b, nj), None))
        else:
            out.append(None)
    return out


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
        else:
            out[cur] += " " + t
    return out


def read_dump(lines):
    """The cases: [{key, where, op, vr {n: words}, cr, vscr, out {leg: changes}}]."""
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
                if "vscr" in t:
                    cur["vscr"] = int(t[t.index("vscr") + 1], 16)
            elif t[1].startswith("v") and t[1][1:].isdigit():
                cur["vr"][int(t[1][1:])] = [int(x, 16) for x in t[2:6]]
        else:
            # KEY CLASS SHAPE IMM #k op XXXXXXXX
            cur = {"key": t[0] + " " + t[1], "where": " ".join(t[2:5]),
                   "op": int(t[6], 16), "vr": {}, "cr": None, "vscr": None, "out": {}}
            cases.append(cur)
    return cases


def check_case(cs, name, leg, ch):
    """The faults of one leg's result, and whether it took the ambiguous case."""
    op = cs["op"]
    vd, ra, rb, rc = (op >> 21) & 31, (op >> 16) & 31, (op >> 11) & 31, (op >> 6) & 31
    record = name.startswith("vcmp") and (op >> 10) & 1
    nj = (cs["vscr"] >> 16) & 1
    vr = cs["vr"]
    zero = [0, 0, 0, 0]
    va, vb, vc = vr.get(ra, zero), vr.get(rb, zero), vr.get(rc, zero)
    got = [int(x, 16) for x in ch["v%d" % vd].split()] if "v%d" % vd in ch else vr[vd]
    want = expect(name, op, va, vb, vc, nj)
    bad = []
    ambiguous = False
    for w in range(4):
        if want[w] is None:
            why = estimate(name, vb[w], got[w], nj)
            if why:
                bad.append("lane %d (vB %08x): got %08x, %s" % (w, vb[w], got[w], why))
            continue
        word, alt = want[w]
        if got[w] == word:
            continue
        if alt is not None and got[w] == alt:
            ambiguous = True
            continue
        srcs = "%08x %08x %08x" % (va[w], vb[w], vc[w])
        bad.append("lane %d (vA vB vC %s): want %08x got %08x" % (w, srcs, word, got[w]))
    cr = int(ch["cr"], 16) if "cr" in ch else cs["cr"]
    if record:
        words = [x[0] for x in want]
        if name == "vcmpbfp":
            cr6 = 0x2 if all(x == 0 for x in words) else 0
        else:
            cr6 = (0x8 if all(x == 0xffffffff for x in words) else 0) | (0x2 if all(x == 0 for x in words) else 0)
        if (cr >> 4) & 0xf != cr6:
            bad.append("CR6: want %x got %x" % (cr6, (cr >> 4) & 0xf))
        if cr & ~0xf0 != cs["cr"] & ~0xf0:
            bad.append("CR outside CR6 changed")
    elif cr != cs["cr"]:
        bad.append("CR changed")
    for k in ch:
        if k not in ("v%d" % vd, "cr"):
            bad.append("%s changed" % k)
    return bad, ambiguous


def main(argv):
    if len(argv) > 1 and argv[1] != "--":
        with open(argv[1]) as f:
            lines = f.readlines()
    else:
        here = os.path.dirname(os.path.abspath(__file__))
        legs = ["--legs", "jit,jit-block"] if os.uname().machine in ("arm64", "aarch64") else []
        cmd = ["sh", os.path.join(here, "run.sh")] + legs + argv[2:] + ["dump", "v*fp*", "vrfi*"]
        p = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        lines = p.stderr.splitlines(True)
    cases = read_dump(lines)
    rows = {}
    faults = 0
    shown = 0
    for cs in cases:
        name = cs["key"].split()[0].replace("[.]", "")
        if name not in NAMES or cs["vscr"] is None:
            continue
        row = rows.setdefault(cs["key"], {"cases": 0, "ok": {}, "ambiguous": {}})
        row["cases"] += 1
        for leg, ch in cs["out"].items():
            bad, amb = check_case(cs, name, leg, ch)
            row["ok"][leg] = row["ok"].get(leg, 0) + (not bad)
            row["ambiguous"][leg] = row["ambiguous"].get(leg, 0) + amb
            if bad:
                faults += 1
                if shown < 40:
                    shown += 1
                    print("MISMATCH %s %s op %08x nj=%d %s: %s" % (
                        cs["key"], cs["where"], cs["op"], (cs["vscr"] >> 16) & 1, leg, "; ".join(bad)))
    if not rows:
        print("altivec_fp.py: no AltiVec floating-point cases in the dump", file=sys.stderr)
        return 2
    legs = sorted({l for r in rows.values() for l in r["ok"]}, key=lambda l: (l != "interp", l))
    total = sum(r["cases"] for r in rows.values())
    print("%-22s %6s  %s" % ("row", "cases", "  ".join("%-10s" % l for l in legs)))
    for key in sorted(rows):
        r = rows[key]
        print("%-22s %6d  %s" % (key, r["cases"], "  ".join("%-10d" % r["ok"].get(l, 0) for l in legs)))
    print("%-22s %6d  %s" % ("total", total, "  ".join(
        "%-10d" % sum(r["ok"].get(l, 0) for r in rows.values()) for l in legs)))
    print("ambiguous (NJ, a tiny result rounded up to the smallest normal): %s" % ", ".join(
        "%s %d" % (l, sum(r["ambiguous"].get(l, 0) for r in rows.values())) for l in legs))
    if faults:
        print("altivec_fp.py: %d leg results do not match the model" % faults)
        return 1
    print("altivec_fp.py: every leg matches the model")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
