#!/usr/bin/env python3
"""tools/guestwin/hostcheck.py without a guest or host windows.

Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.

A pretend emulator answers the test channel from one of the captured
window trees (tools/guestwin/fixtures) laid out as guest memory
(fixture_mem.py), and the window server's list is given by hand. Checked:
the normal case (host windows on screen); the hidden case of a run started
with SEAMLESS_DEBUG=space, where the emulator keeps every host window but
shows none, which the check used to fail every time; and the faults the
hidden case must still find: a window missing, misplaced, out of order,
held back but on the screen, or said to be shown and not there.

Usage: test_hostcheck.py FIXTURE.json...
"""
import json
import os
import subprocess
import sys

here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(here, "../../tools/guestwin"))
import guestwin
import hostcheck

fails = 0
checks = 0


def check(cond, what):
    global fails, checks
    checks += 1
    if not cond:
        fails += 1
        print("FAIL:", what)


class FakeGuest:
    """The test channel of a pretend emulator: guest memory from a fixture,
    and the three "seamless" replies as set by the test."""

    def __init__(self, fixture, displays, space=0, desktop=0, kept=None, old=False):
        out = subprocess.check_output([sys.executable, os.path.join(here, "fixture_mem.py"), fixture], text=True)
        self.mem = {}
        for line in out.splitlines():
            v = line.split()
            if len(v) == 3 and v[0] == "m":
                a = int(v[1])
                for i, b in enumerate(bytes.fromhex(v[2])):
                    self.mem[a + i] = b
        self.displays, self.space, self.desktop, self.kept, self.old = displays, space, desktop, kept, old

    def state(self):
        return f"ok win 0 0 guest 0 0 opaque 0 desktop {self.desktop} button 0 menu 0 space {self.space} auto 2"

    def cmd(self, c):
        if c.startswith("peek "):
            a, n = int(c.split()[1], 0), int(c.split()[2])
            return "ok " + bytes(self.mem.get(a + i, 0) for i in range(n)).hex()
        if c == "seamless displays":
            return "ok origin 0 0" + "".join(" display %d %d %d %d %d %d" % d for d in self.displays)
        if c == "seamless windows" and not self.old:
            return "ok %d" % len(self.kept) + "".join(" | %08x %d %d %d %d %d %s" % k for k in self.kept)
        return self.state()        # "seamless", and what an older emulator answers to "seamless windows"

    peek = guestwin.Guest.peek
    u8 = guestwin.Guest.u8
    u16 = guestwin.Guest.u16
    s16 = guestwin.Guest.s16
    u32 = guestwin.Guest.u32
    pstr = guestwin.Guest.pstr


def run(g, onscreen):
    """hostcheck's verdict, as its main() works it out"""
    info = g.cmd("seamless").split()
    fields = dict(zip(info[7::2], info[8::2]))
    ox, oy, ds = hostcheck.displays(g, int(info[2]), int(info[3]))
    held = hostcheck.held_back(fields)
    want = hostcheck.pieces(hostcheck.guest_windows(g), ox, oy, ds)
    kept = hostcheck.kept_windows(g) if held else None
    return hostcheck.compare(want, onscreen, kept, ds, held)


def one(fixture):
    screen = json.load(open(fixture))["screen"]
    one_display = [(0, 0, screen[0], screen[1], 100, 50)]
    g = FakeGuest(fixture, one_display)
    wins = hostcheck.guest_windows(g)
    check(len(wins) >= 1, f"{fixture}: the fixture has visible windows")
    rects = hostcheck.pieces(wins, 0, 0, one_display)[0]
    check(len(rects) == len(wins), "every window is on the one display")
    name = os.path.basename(fixture)

    # Shown, as a run on the user's screen: the window server has them all
    ok, counts, lines = run(g, rects)
    check(ok and not lines, f"{name}: shown, all on screen")
    check(counts == f"{len(rects)} guest window pieces, {len(rects)} host windows", f"{name}: the counts line: {counts}")
    ok, _, lines = run(g, rects[1:])
    check(not ok and lines, f"{name}: shown, one missing on screen is a fault")
    if len(rects) > 1:
        ok, _, _ = run(g, rects[::-1])
        check(not ok, f"{name}: shown, the wrong order is a fault")

    # Hidden (SEAMLESS_DEBUG=space: space 2): kept, none on screen. This is
    # the case that failed every time: 0 host windows against the guest's
    def kept(rs, state="held"):
        return [(0x10000000 + 16 * i, 1) + r + (state,) for i, r in enumerate(rs)]
    g = FakeGuest(fixture, one_display, space=2, kept=kept(rects))
    ok, counts, lines = run(g, [])
    check(ok and not lines, f"{name}: hidden, every window kept and held back: {lines}")
    check(counts == f"{len(rects)} guest window pieces, {len(rects)} host windows kept ({len(rects)} held back), 0 on the host's screen",
          f"{name}: the hidden counts line: {counts}")
    # Desktop mode proper: the guest screen's own window is on the list
    g.space, g.desktop = 1, 1
    ok, _, lines = run(g, [(100, 50, screen[0], screen[1])])
    check(ok, f"{name}: desktop mode, the guest screen's window is not a guest window: {lines}")
    g.space, g.desktop = 2, 0

    # Faults a hidden run must find
    g.kept = kept(rects[1:])
    check(not run(g, [])[0], f"{name}: hidden, a window the emulator does not keep")
    moved = [(rects[0][0] + 1,) + rects[0][1:]] + rects[1:]
    g.kept = kept(moved)
    check(not run(g, [])[0], f"{name}: hidden, a window kept one pixel off")
    g.kept = kept(rects + [(5, 5, 10, 10)])
    check(not run(g, [])[0], f"{name}: hidden, a host window the guest has no window for")
    if len(rects) > 1:
        g.kept = kept(rects[::-1])
        check(not run(g, [])[0], f"{name}: hidden, kept in the wrong order")
    g.kept = kept(rects)
    check(not run(g, [rects[0]])[0], f"{name}: hidden, a held-back window is on the screen")
    g.kept = kept(rects, "shown")
    check(not run(g, [])[0], f"{name}: hidden, a window said to be shown is not on the screen")
    check(run(g, rects)[0], f"{name}: space switch on, all shown and all on the screen")
    g.kept = kept(rects[:1], "new") + kept(rects)[1:]
    check(run(g, [])[0], f"{name}: hidden, a window not drawn yet counts as kept")

    # An emulator from before the command cannot be checked hidden, and says so
    g = FakeGuest(fixture, one_display, space=2, old=True)
    ok, counts, lines = run(g, [])
    check(not ok and "cannot list" in " ".join(lines), f"{name}: hidden, an emulator without the list")
    g = FakeGuest(fixture, one_display, old=True)
    check(run(g, rects)[0], f"{name}: shown, an emulator without the list is checked as before")

    # Two displays side by side: a window across the edge is two pieces,
    # held on the first display and shown on the second (as HoldPiece has it)
    half = screen[0] // 2
    two = [(0, 0, half, screen[1], 100, 50), (half, 0, screen[0] - half, screen[1], 3000, 0)]
    g = FakeGuest(fixture, two, space=2, kept=[])
    want = hostcheck.pieces(wins, 0, 0, two)
    g.kept = [(0x10000000, 1) + r + ("held",) for r in want[0]] + [(0x10000000, 2) + r + ("shown",) for r in want[1]]
    ok, _, lines = run(g, want[1])
    check(ok, f"{name}: two displays, the first held back and the second shown: {lines}")
    check(sum(len(p) for p in want) >= len(wins), f"{name}: two displays, at least a piece a window")
    if want[1]:
        check(not run(g, [])[0], f"{name}: two displays, the second display's windows missing on the screen")


def main():
    for f in sys.argv[1:]:
        one(f)
    print(f"hostcheck: {checks} checks, {fails} failed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
