#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Tells a known fault apart among the shut-downs that do not end.

  classify.py RECORD [SECONDS]   print "update" or "other" and the reason
  classify.py --self-test        check the rule on made-up records

RECORD is what `ctl.py PORT shutdown SECS RECORD` wrote while
tests/boot/run.sh waited for the emulator to leave: lines of "SECONDS
TICKS PROGRAM", seconds since the first power key, the guest's tick
count, and its current program (CurApName).

"update" is the shut-down stall of Mac OS 9.2.2 (PLAN.md, Open faults):
at shut-down the Software Update Engine asks its server, and in a few
starts in 100 it never closes its connection, so the shut-down never
ends. The guest goes on: its clock runs and the current program keeps
changing, the Engine among them. A shut-down that has not ended is
"update" when, in the record's last SECONDS (default 30), the Software
Update Engine was the current program at least once and the tick count
went up. Anything else is "other": a guest whose clock stood still, a
shut-down where the Engine had finished (a slow Software Update
Scheduler, say), or a record too short to say.

Exit 0 when a record was read or the self-test passed, 1 when the
self-test failed, 2 when no record could be read.
"""
import sys

ENGINE = "Software Update Engine"


def read_record(lines):
    """[(seconds, ticks or None, program)] from the record's lines"""
    out = []
    for line in lines:
        parts = line.rstrip("\r\n").split(" ", 2)
        if len(parts) < 3:
            continue
        try:
            t = float(parts[0])
        except ValueError:
            continue
        ticks = int(parts[1]) if parts[1].isdigit() else None
        out.append((t, ticks, parts[2]))
    return out


def classify(samples, window=30.0):
    """("update" or "other", reason) for a shut-down that did not end"""
    if not samples:
        return "other", "nothing recorded"
    end = samples[-1][0]
    if end < window:
        return "other", "recorded %.0f s only, less than %.0f s" % (end, window)
    last = [s for s in samples if s[0] >= end - window]
    ticks = [s[1] for s in last if s[1] is not None]
    if len(ticks) < 2 or max(ticks) <= min(ticks):
        return "other", "the guest's clock stood still in the last %.0f s" % window
    if not any(s[2] == ENGINE for s in last):
        progs = sorted(set(s[2] for s in last))
        return "other", "no %s in the last %.0f s, only %s" % (ENGINE, window, ", ".join(progs))
    return "update", "the %s still ran in the last %.0f s, clock running" % (ENGINE, window)


def self_test():
    def rec(*rows):
        return ["%.1f %s %s" % r for r in rows]

    # The stall as seen on Linux x86-64: the programs take turns, the
    # Engine among them, for the whole wait
    stall = []
    progs = ["Finder", "Control Strip Extension", ENGINE]
    for i in range(90):
        stall.append((float(i), 5000 + 60 * i, progs[i % 3]))
    cases = [
        ("stall", rec(*stall), "update"),
        ("empty", [], "other"),
        ("short", rec((0.0, 100, ENGINE), (12.0, 820, ENGINE)), "other"),
        # The clock stood still: a hang, not this stall
        ("frozen", rec(*[(float(i), 5000, ENGINE) for i in range(90)]), "other"),
        # The Engine ran early and finished; a slow Scheduler went on
        ("slow-scheduler", rec(*[(float(i), 5000 + 60 * i,
                                  ENGINE if i < 20 else "Software Update Scheduler")
                                 for i in range(90)]), "other"),
        # Once in the window is enough
        ("once", rec(*[(float(i), 5000 + 60 * i, ENGINE if i == 75 else "Finder")
                       for i in range(90)]), "update"),
        # Replies the watcher could not read are "?"
        ("unread-ticks", rec(*[(float(i), "?", ENGINE) for i in range(90)]), "other"),
        # Garbage lines are skipped
        ("garbage", ["", "x y", "1.0"] + rec(*stall), "update"),
    ]
    bad = 0
    for name, lines, want in cases:
        got, why = classify(read_record(lines))
        if got != want:
            bad += 1
            print("FAIL %s: %s (%s), expected %s" % (name, got, why, want))
    # A record as ctl.py writes it: program names with spaces, read back whole
    r = read_record(["3.5 4100 Control Strip Extension"])
    if r != [(3.5, 4100, "Control Strip Extension")]:
        bad += 1
        print("FAIL read: %r" % (r,))
    print("classify.py self-test: %d of %d cases right" % (len(cases) + 1 - bad, len(cases) + 1))
    return 0 if bad == 0 else 1


def main():
    args = sys.argv[1:]
    if args == ["--self-test"]:
        return self_test()
    if not args or len(args) > 2:
        sys.stderr.write(__doc__)
        return 2
    try:
        with open(args[0], encoding="utf-8", errors="replace") as f:
            samples = read_record(f)
        window = float(args[1]) if len(args) > 1 else 30.0
    except (OSError, ValueError):
        print("other could not read the record")
        return 2
    kind, why = classify(samples, window)
    print(kind, why)
    return 0


if __name__ == "__main__":
    sys.exit(main())
