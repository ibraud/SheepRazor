#!/usr/bin/env python3
"""Check that host windows match guest windows in per-window seamless mode.

Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.

Compares the guest's visible windows (read through testctl) with the
emulator's host windows as the window server reports them: position, size
and front-to-back order. A guest window is cut to each display it shows on,
as the emulator cuts it, and the order is compared display by display.
On macOS it lists the host windows itself (it needs the Swift compiler
once). On other hosts, --hostlist names a shell command that prints them,
front to back, one per line as "LAYER X Y W H [...]", LAYER 0 for ordinary
windows.

On macOS only the windows of the emulator that listens on the port are
counted (found with lsof; --pid gives it), so that other emulators running
at the same time do not count. With --hostlist the command chooses the
windows. The reply also says whether desktop mode is on: the guest screen
is then in a window of its own.

Held-back windows. In desktop mode, and in a test run started with
SEAMLESS_DEBUG=space so that nothing of the guest shows on the host, the
emulator keeps the main display's host windows but does not show them, and
the window server lists none. The check then takes the emulator's own list
(testctl "seamless windows": every host window kept, with its place, size
and whether it is shown or held back) and compares that with the guest's
windows, piece by piece and in order. The window server's list is still
read: a window held back must not be on it, and one the emulator says is
shown must be. So a hidden run checks that the emulator makes, cuts, places
and orders the host windows as the guest has them; only a run that shows
them also checks what the window server did with them. An emulator without
the command (before 2026-12-22) cannot be checked while its windows are
held back, and the check says so.

Usage: hostcheck.py [--port N] [--pid N] [--label TEXT] [--hostlist CMD]     exit status 0 = match
"""
import argparse
import hashlib
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import guestwin

SWIFT = r'''
import CoreGraphics
import Foundation
let l = CGWindowListCopyWindowInfo([.optionOnScreenOnly], kCGNullWindowID) as! [[String: Any]]
for w in l {
    let o = w["kCGWindowOwnerName"] as? String ?? ""
    let b = w["kCGWindowBounds"] as! [String: Any]
    if o == "SheepRazor" {
        print(w["kCGWindowLayer"]!, b["X"]!, b["Y"]!, b["Width"]!, b["Height"]!, w["kCGWindowNumber"]!, w["kCGWindowOwnerPID"]!)
    }
}
'''


def host_windows(pid=None, hostlist=None):
    if hostlist:
        wins = []
        for line in subprocess.check_output(hostlist, shell=True, text=True).splitlines():
            v = line.split()
            if len(v) >= 5:
                wins.append(tuple(int(float(x)) for x in v[:5]))
        return wins
    # Named after its source, so a change to SWIFT gets a fresh build
    tag = hashlib.sha256(SWIFT.encode()).hexdigest()[:12]
    exe = os.path.join(tempfile.gettempdir(), "seamless_hostwin_" + tag)
    if not os.path.exists(exe):
        src = exe + ".swift"
        open(src, "w").write(SWIFT)
        subprocess.check_call(["swiftc", "-O", "-o", exe, src])
    out = subprocess.check_output([exe], text=True)
    wins = []
    for line in out.splitlines():
        layer, x, y, w, h, num, owner = [int(float(v)) for v in line.split()]
        if pid is not None and owner != pid:
            continue
        wins.append((layer, x, y, w, h))
        WINDOW_NUMBERS[(x, y, w, h)] = num
    return wins          # front to back


WINDOW_NUMBERS = {}


def pixel_check(g, rect, origin, tolerance=16):
    """Compare one host window's pixels with the guest frame.

    rect is the window in host coordinates (x, y, w, h); it must be one the
    guest shows unobscured. Returns the fraction of the window's opaque
    pixels that agree with the guest frame. The capture goes through the
    display's colour profile, so values are not compared directly: each
    guest colour is taken to map to the host colour it has most often, and
    a pixel agrees if its host colour is within the tolerance of that.
    Needs Pillow and the Screen Recording permission.
    """
    from PIL import Image
    num = WINDOW_NUMBERS.get(rect)
    if num is None:
        return 0.0
    tmp = tempfile.gettempdir()
    host_png, guest_bmp = os.path.join(tmp, "seamless_host.png"), os.path.join(tmp, "seamless_guest.bmp")
    subprocess.check_call(["screencapture", "-x", "-o", "-l", str(num), host_png])
    if not g.cmd(f"shot {guest_bmp}").startswith("ok"):
        return 0.0
    x, y, w, h = rect
    host = Image.open(host_png).convert("RGBA")
    if host.size != (w, h):
        host = host.resize((w, h), Image.NEAREST)        # Retina capture
    frame = Image.open(guest_bmp).convert("RGB")
    gx, gy = x - origin[0], y - origin[1]
    pairs = []
    hp, fp = host.load(), frame.load()
    for py in range(h):
        fy = gy + py
        if fy < 0 or fy >= frame.size[1]:
            continue
        for px in range(w):
            fx = gx + px
            if fx < 0 or fx >= frame.size[0]:
                continue
            r, gr, b, a = hp[px, py]
            if a < 128:
                continue
            pairs.append((fp[fx, fy], (r, gr, b)))
    counts = {}
    for gc, hc in pairs:
        counts.setdefault(gc, {})
        counts[gc][hc] = counts[gc].get(hc, 0) + 1
    usual = {gc: max(d, key=d.get) for gc, d in counts.items()}
    total = len(pairs)
    same = sum(1 for gc, hc in pairs if all(abs(hc[i] - usual[gc][i]) <= tolerance for i in range(3)))
    return same / total if total else 0.0


def guest_windows(g):
    def flat(nodes):
        for n in nodes:
            if not n["visible"]:
                continue
            if n["layer"]:
                yield from flat(n["children"])
            elif n["struc"]:
                t, l, b, r = n["struc"]["bounds"]
                if b > t and r > l:
                    yield (l, t, r - l, b - t)
    return list(flat(guestwin.walk(g, guestwin.root_layer(g), [guestwin.MAX_NODES])))


def displays(g, ox, oy):
    """The displays the host windows are cut to, main first, as
    (origin_x, origin_y, [(x, y, w, h, host_x, host_y), ...]): the canvas
    origin in guest coordinates, and each display's rectangle on the canvas
    with the host position of its top left corner. An emulator without the
    command gives the plain 'seamless' reply instead: then one display
    without edges, at the overlay window's place, as this script assumed
    before."""
    r = g.cmd("seamless displays").split()
    if len(r) < 4 or r[0] != "ok" or r[1] != "origin":
        big = 1 << 20
        return 0, 0, [(-big, -big, 2 * big, 2 * big, ox - big, oy - big)]
    ox, oy = int(r[2]), int(r[3])
    ds = []
    i = 4
    while i + 6 < len(r) and r[i] == "display":
        ds.append(tuple(int(v) for v in r[i + 1:i + 7]))
        i += 7
    return ox, oy, ds


def pieces(wins, origin_x, origin_y, ds):
    """Where the host windows should be, display by display, front to back.

    As the emulator does it (seamless_host.cpp, visible_part): a guest
    window gets a host window on each display it shows on, cut to that
    display, and none on a display it does not reach."""
    out = [[] for _ in ds]
    for (l, t, w, h) in wins:
        l, t = l - origin_x, t - origin_y            # guest to canvas
        for k, (dx, dy, dw, dh, hx, hy) in enumerate(ds):
            x0, y0 = max(l, dx), max(t, dy)
            x1, y1 = min(l + w, dx + dw), min(t + h, dy + dh)
            if x1 > x0 and y1 > y0:
                out[k].append((hx + x0 - dx, hy + y0 - dy, x1 - x0, y1 - y0))
    return out


def by_display(rects, ds):
    """Host windows sorted to the display whose host rectangle holds them,
    keeping their order; the last list holds those on none."""
    out = [[] for _ in range(len(ds) + 1)]
    for (x, y, w, h) in rects:
        for k, (dx, dy, dw, dh, hx, hy) in enumerate(ds):
            if hx <= x and hy <= y and x + w <= hx + dw and y + h <= hy + dh:
                out[k].append((x, y, w, h))
                break
        else:
            out[-1].append((x, y, w, h))
    return out


def listener_pid(port):
    """The process listening on the testctl port, or None."""
    try:
        out = subprocess.check_output(["lsof", "-nP", f"-iTCP:{port}", "-sTCP:LISTEN", "-t"], text=True)
        return int(out.split()[0])
    except (subprocess.CalledProcessError, FileNotFoundError, IndexError, ValueError):
        return None


def kept_windows(g):
    """The host windows the emulator keeps (testctl "seamless windows"),
    front to back, as (display, x, y, w, h, state): display counts from 0,
    state is "shown", "held" or "new". None from an emulator without the
    command, which answers with the plain "seamless" reply."""
    parts = g.cmd("seamless windows").split(" | ")
    head = parts[0].split()
    if len(head) != 2 or head[0] != "ok" or not head[1].isdigit():
        return None
    kept = []
    for part in parts[1:]:
        v = part.split()
        if len(v) != 7:
            return None
        kept.append((int(v[1]) - 1, int(v[2]), int(v[3]), int(v[4]), int(v[5]), v[6]))
    return kept if len(kept) == int(head[1]) else None


def held_back(fields):
    """Does the "seamless" reply say host windows are held back? (desktop
    mode, or the test switch "space", which is bit 2 of the space field)"""
    return fields.get("space", "0") != "0" or fields.get("desktop", "0") != "0"


def compare(want, onscreen, kept, ds, held):
    """The verdict: (ok, counts, lines).

    want: the guest's window pieces by display (pieces()). onscreen: the
    layer 0 windows the window server lists, front to back, (x, y, w, h).
    kept: kept_windows() or None. ds: displays()[2]. held: held_back().
    lines are the differences, to print."""
    n = len(ds)
    lines = []

    def differ(what, k, a, b):
        where = f"display {k + 1}" if k < n else "on no display"
        lines.append(f"  {where}, guest (front to back, host coordinates):  {a}")
        lines.append(f"  {where}, {what + ' (front to back):':47}{b}")

    n_want = sum(len(p) for p in want)
    if not held:
        have = by_display(onscreen, ds)
        for k in range(n + 1):
            if (want[k] if k < n else []) != have[k]:
                differ("host", k, want[k] if k < n else [], have[k])
        return not lines, f"{n_want} guest window pieces, {len(onscreen)} host windows", lines

    if kept is None:
        lines.append("  the host windows are held back and this emulator cannot list them (no \"seamless windows\"):")
        lines.append("  nothing to compare the guest's windows with")
        return False, f"{n_want} guest window pieces, host windows held back", lines
    kept_by = [[] for _ in range(n + 1)]
    shown = [[] for _ in range(n + 1)]
    held_rects = []
    for (d, x, y, w, h, state) in kept:
        k = d if 0 <= d < n else n
        kept_by[k].append((x, y, w, h))
        if state == "shown":
            shown[k].append((x, y, w, h))
        else:
            held_rects.append((x, y, w, h))
    for k in range(n + 1):
        if (want[k] if k < n else []) != kept_by[k]:
            differ("emulator keeps", k, want[k] if k < n else [], kept_by[k])
    # The window server: what is shown is there, in order; what is held
    # back is not. A window the size of a whole display is the guest
    # screen's own (desktop mode), not a guest window's.
    whole = set((hx, hy, dw, dh) for (dx, dy, dw, dh, hx, hy) in ds)
    seen = [r for r in onscreen if r not in whole]
    have = by_display(seen, ds)
    for k in range(n + 1):
        if shown[k] != have[k]:
            where = f"display {k + 1}" if k < n else "on no display"
            lines.append(f"  {where}, the emulator says it shows:  {shown[k]}")
            lines.append(f"  {where}, the host shows:              {have[k]}")
    n_held = len(held_rects)
    return (not lines, f"{n_want} guest window pieces, {len(kept)} host windows kept "
            f"({n_held} held back), {len(seen)} on the host's screen", lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=5911)
    ap.add_argument("--pid", type=int, default=None)
    ap.add_argument("--label", default="")
    ap.add_argument("--hostlist", help="command printing the host windows (hosts other than macOS)")
    a = ap.parse_args()
    # With --hostlist the command chooses the windows: the port may be a
    # tunnel, whose listener is not the emulator
    pid = None if a.hostlist else a.pid if a.pid is not None else listener_pid(a.port)
    g = guestwin.Guest(a.port)
    info = g.cmd("seamless").split()      # ok win X Y guest X Y opaque N desktop N ...
    ox, oy = int(info[2]), int(info[3])
    fields = dict(zip(info[7::2], info[8::2]))
    orig_x, orig_y, ds = displays(g, ox, oy)
    held = held_back(fields)
    want = pieces(guest_windows(g), orig_x, orig_y, ds)
    kept = kept_windows(g) if held else None
    onscreen = [(x, y, w, h) for (layer, x, y, w, h) in host_windows(pid, a.hostlist) if layer == 0]
    ok, counts, lines = compare(want, onscreen, kept, ds, held)
    note = ""
    if held:
        note = f" (desktop mode: desktop {fields.get('desktop', '?')}, space {fields.get('space', '?')})"
    print(f"{'ok  ' if ok else 'FAIL'} {a.label}: {counts}, "
          f"{len(ds)} display{'s' if len(ds) != 1 else ''}"
          f"{'' if pid is not None or a.hostlist else ' (all emulators: no pid found)'}{note}")
    for line in lines:
        print(line)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
