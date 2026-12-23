#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Read "SheepRazor Vector Test"'s results over the testctl channel.

    vecread.py --port N [--wait S]

It waits up to --wait seconds (default 120) for the program to reach its
last stage, prints what it counted, and exits 0 when the main program
looked at its registers, its Time Manager task ran, and no register was
found changed; 1 when one was; 2 when the program was not seen or did
not finish. mkvectest.py says what the program does.
"""

import argparse
import socket
import struct
import sys
import time

APPL_SCRATCH = 0x0a78
MAGIC = 0x53527654              # 'SRvT'


def peek(port, addr, n):
    s = socket.create_connection(("127.0.0.1", port), timeout=20)
    f = s.makefile("rw")
    f.write("peek 0x%x %d\n" % (addr, n)); f.flush()
    r = f.readline().split()
    f.write("quit\n"); f.flush()
    s.close()
    if len(r) < 2 or r[0] != "ok":
        raise IOError("peek: %s" % " ".join(r))
    return bytes.fromhex(r[1])


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, required=True)
    ap.add_argument("--wait", type=int, default=120)
    a = ap.parse_args()
    end = time.time() + a.wait
    last = None
    while time.time() < end:
        try:
            magic, addr = struct.unpack(">II", peek(a.port, APPL_SCRATCH, 8))
            if magic == MAGIC:
                last = struct.unpack(">6I", peek(a.port, addr, 24))
                if last[0] == MAGIC and last[1] == 10:
                    break
        except (OSError, ValueError, struct.error):
            pass
        time.sleep(0.5)
    if last is None or last[0] != MAGIC:
        print("vecread: the program was not seen")
        sys.exit(2)
    magic, stage, looks, changed, calls, mask = last
    print("vecread: stage %d, looked %d times, the task ran %d times, %d registers changed (mask %08x)"
          % (stage, looks, calls, changed, mask))
    if stage != 10:
        sys.exit(2)
    sys.exit(0 if looks > 0 and calls > 0 and changed == 0 else 1)
