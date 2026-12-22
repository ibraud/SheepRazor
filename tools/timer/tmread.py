#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Read and check what "SheepRazor TM Test" (mktmtest.py) left, through
the testctl channel.

    tmread.py --port N [--wait SECONDS]

Waits for the program to finish (120 seconds by default; it holds its
results for 5 seconds before it quits), prints them, and checks:

  - no tmCount out of range after RmvTime;
  - the elapsed time by tmCount within 30 ms of Microseconds';
  - the continued delay 80 to 400 ms further on (6 ticks are 100 ms);
  - the drift-free tasks (P1, P2, S0, S1) called once per period over
    stage 3, to 2% and 3 calls;
  - the others that prime themselves (P0, R0, R1) called at least 3 times
    in 10 periods, and no more than once per period;
  - V0 and V1 called at least half as often as R0 and R1 primed them;
  - 59 to 61 ticks a second over stage 3.

Exit 0 when all hold, 1 when not, 2 when the program did not finish.
"""
import argparse
import socket
import struct
import sys
import time

NAMES = ["P0", "P1", "P2", "R0", "R1", "V0", "V1", "S0", "S1"] + ["M%d" % j for j in range(8)] + ["E"]
PERIOD_US = {"P0": 500, "P1": 2000, "P2": 1500, "R0": 1000, "R1": 700, "S0": 1000, "S1": 900}
DRIFT_FREE = ("P1", "P2", "S0", "S1")


def command(c, line):
    c.sendall((line + "\n").encode())
    buf = b""
    while not buf.endswith(b"\n"):
        d = c.recv(65536)
        if not d:
            break
        buf += d
    return buf.decode().strip()


def peek(c, addr, n):
    r = command(c, "peek 0x%x %d" % (addr, n)).split()
    if r[0] != "ok":
        return None
    return bytes.fromhex(r[1])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, required=True)
    ap.add_argument("--wait", type=int, default=120)
    a = ap.parse_args()
    c = socket.create_connection(("127.0.0.1", a.port), timeout=10)
    c.settimeout(60)
    end = time.time() + a.wait
    res = None
    while True:
        at = peek(c, 0xa78, 8)
        if at and at[:4] == b"TMsT":
            raw = peek(c, struct.unpack(">I", at[4:])[0], 64 + 40 * len(NAMES))
            if raw and raw[:4] == b"TMsT":
                res = struct.unpack(">16i", raw[:64])
                if res[1] == 10:
                    break
        if time.time() > end:
            print("no results: stage %s" % (res[1] if res else "none"))
            return 2
        time.sleep(0.5)
    calls = {}
    for i, name in enumerate(NAMES):
        calls[name] = struct.unpack(">i", raw[64 + 40 * i + 24:64 + 40 * i + 28])[0]
    us = res[6] & 0xffffffff
    ticks = res[5] - res[4]
    bad = []

    def check(ok, text):
        print("%s %s" % ("ok  " if ok else "FAIL", text))
        if not ok:
            bad.append(text)

    check(res[2] == 0, "%d tmCount out of range in %d passes%s" % (
        res[2], res[3], "" if res[2] == 0 else " (last: %d, task M%d)" % (res[12], res[13])))
    check(abs(res[7] - res[8]) <= 30000, "elapsed time %d us by tmCount, %d us by Microseconds" % (res[7], res[8]))
    further = res[9] - res[10]
    check(80000 <= further <= 400000, "continued delay: %d us left, then %d us, %d us further on" % (
        res[9], res[10], further))
    for name in ("P0", "P1", "P2", "R0", "R1", "S0", "S1"):
        want = us / PERIOD_US[name]
        if name in DRIFT_FREE:
            ok = abs(calls[name] - want) <= 0.02 * want + 3
            text = "%s: %d calls, %.0f periods (drift-free)" % (name, calls[name], want)
        else:
            ok = 0.3 * want <= calls[name] <= want + 3
            text = "%s: %d calls, %.0f periods" % (name, calls[name], want)
        check(ok, text)
    for v, r in (("V0", "R0"), ("V1", "R1")):
        check(0.5 * calls[r] <= calls[v] <= calls[r] + 1, "%s: %d calls, primed %d times by %s" % (
            v, calls[v], calls[r], r))
    rate = ticks / (us / 1e6) if us else 0
    check(59 <= rate <= 61, "%d ticks in %.3f s: %.2f a second" % (ticks, us / 1e6, rate))
    print("     calls of M0 to M7: %s" % " ".join(str(calls["M%d" % j]) for j in range(8)))
    print("PASS" if not bad else "FAIL: %d check(s)" % len(bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
