#!/usr/bin/env python3
"""Drive a running per-window seamless guest through window operations and
check after each one that the host windows match the guest windows.

Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.

Needs: macOS, the emulator running a freshly booted Mac OS 9.0.4 with
'screen seamless' and 'testctl 5911'. Input goes through testctl, so the
host pointer is not touched. Exit status 0 = every check passed.
"""
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../tools/guestwin"))
import guestwin
import hostcheck

g = guestwin.Guest(5911)
fails = 0


def windows():
    def flat(nodes, vis=True):
        for n in nodes:
            v = vis and n["visible"]
            if n["layer"]:
                yield from flat(n["children"], v)
            elif v and n["struc"] and n["struc"]["bounds"][2] > n["struc"]["bounds"][0]:
                yield n
    return list(flat(guestwin.walk(g, guestwin.root_layer(g), [guestwin.MAX_NODES])))


def find(title):
    for w in windows():
        if w["title"] == title:
            return w["struc"]["bounds"]      # top, left, bottom, right
    return None


def wait(cond, what, timeout=40):
    end = time.time() + timeout
    while time.time() < end:
        try:
            if cond():
                return True
        except RuntimeError:
            pass
        time.sleep(0.5)
    print("TIMEOUT waiting for", what)
    return False


def check(label, settle=1.5):
    global fails
    time.sleep(settle)
    ox, oy = [int(v) for v in g.cmd("seamless").split()[2:4]]
    want = [(x + ox, y + oy, w, h) for (x, y, w, h) in hostcheck.guest_windows(g)]
    have = [(x, y, w, h) for (layer, x, y, w, h) in hostcheck.host_windows() if layer == 0]
    ok = want == have
    # Pixels of the front application window (the first one is the Control Strip)
    note = ""
    if ok and len(want) > 1:
        frac = hostcheck.pixel_check(g, want[1], (ox, oy))
        note = f", front window pixels {frac * 100:.1f}% equal"
        ok = frac >= 0.98
    print(f"{'ok  ' if ok else 'FAIL'} {label}: {len(want)} windows{note}")
    if not ok:
        fails += 1
        print("  guest:", want)
        print("  host: ", have)


def menu(mx, item_y, item_x=None):
    g.cmd(f"mouse {mx} 9"); time.sleep(0.5)
    g.cmd("down"); time.sleep(1.2)
    g.cmd(f"mouse {item_x if item_x is not None else mx + 40} {item_y}"); time.sleep(0.7)
    g.cmd("up")


W = int(g.cmd("size").split()[1])
wait(lambda: any(w["title"] == "" and w["kind"] == 5 for w in windows()), "Control Strip", 120)
time.sleep(6)
check("after boot")

for attempt in range(4):
    g.cmd(f"dclick {W - 48} 55")
    if wait(lambda: find("untitled"), "disk window", 8):
        break
check("Finder window opened")

menu(22, 248, 70)                                     # Apple menu > Stickies
wait(lambda: len(windows()) >= 6, "Stickies notes")
check("second application launched", 3)

t, l, b, r = find("untitled")
g.cmd(f"click {l + 150} {b - 12}")                   # Finder window, behind Stickies
wait(lambda: windows()[1]["title"] == "untitled", "Finder in front")
check("application switched by a click on a back window")

g.cmd(f"drag {l + 150} {t + 9} {l + 450} {t + 209}")
wait(lambda: find("untitled")[1] != l, "window moved")
check("window moved")

t, l, b, r = find("untitled")
g.cmd(f"drag {r - 10} {b - 10} {r + 150} {b + 120}")
wait(lambda: find("untitled")[3] != r, "window resized")
check("window resized")

t, l, b, r = find("untitled")
g.cmd(f"click {r - 28} {t + 9}")                     # Zoom box
wait(lambda: find("untitled") != [t, l, b, r], "window zoomed")
check("window zoomed")

t, l, b, r = find("untitled")
g.cmd(f"click {r - 12} {t + 9}")                     # Collapse box
wait(lambda: find("untitled")[2] != b, "window collapsed")
check("window collapsed")
t2, l2, b2, r2 = find("untitled")
g.cmd(f"click {r2 - 12} {t2 + 9}")
wait(lambda: find("untitled")[2] == b, "window expanded")
check("window expanded")

menu(W - 40, 44, W - 70)                              # Application menu > Hide Others
wait(lambda: len(windows()) <= 3, "Stickies hidden")
check("other application hidden")
menu(W - 40, 60, W - 70)                              # Show All
wait(lambda: len(windows()) >= 6, "Stickies shown")
check("all applications shown")

t, l, b, r = find("untitled")
g.cmd(f"click {l + 10} {t + 9}")                     # Close box
wait(lambda: find("untitled") is None, "window closed")
check("window closed")

print("FAILED" if fails else "all checks passed")
sys.exit(1 if fails else 0)
