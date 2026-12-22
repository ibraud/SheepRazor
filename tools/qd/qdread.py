#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Read what a mkqdtest.py program left, through the testctl channel, and
compare two dumps of QD Check.

    qdread.py --port N --names FILE [--dump OUT] [--wait SECONDS] [--quit]
    qdread.py --compare A B --names FILE

With --port: waits for the program to finish (300 seconds by default),
prints each row's name, iterations, microseconds and microseconds a call,
and with --dump writes every pixel of the three offscreens and of the
window's content to OUT. --quit then clicks in the window, so that the
program quits. Only send that to a guest you started.

With --compare: exit 0 when the two dumps are the same byte for byte;
otherwise the rows whose destination holds pixels that differ, and exit 1.
A row that draws over another's cell is named with it.
"""
import socket
import struct
import sys
import time

SIZES = (512, 512, 512, 560)            # rows of the 32-, 8- and 16-bit offscreens and the window's copy
BYTES = (4, 1, 2, 4)                    # a pixel's
NAMES = ("32-bit offscreen", "8-bit offscreen", "16-bit offscreen", "window")
DEST = (1, 2, 3, 0)                     # the destination number (flags bits 2 and 3) of each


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
    raw = b""
    for off in range(0, n, 1024):
        r = command(c, "peek 0x%x %d" % (addr + off, min(1024, n - off))).split()
        if r[0] != "ok":
            sys.exit("peek failed at 0x%x" % (addr + off))
        raw += bytes.fromhex(r[1])
    return raw


def read_names(path):
    return [l.rstrip("\n").split("\t") for l in open(path)]


def read(port, names, dump, wait, quit_it):
    c = socket.create_connection(("127.0.0.1", port), timeout=10)
    c.settimeout(60)
    end = time.time() + wait
    while True:
        at = peek(c, 0xa78, 8)
        if at[4:] == b"QDBN":
            break
        if time.time() > end:
            sys.exit("no results: is the program running, and in front?")
        time.sleep(1)
    info = struct.unpack(">11I", peek(c, struct.unpack(">I", at[:4])[0], 44))
    us = struct.unpack(">%dI" % len(names), peek(c, info[0], 4 * len(names)))
    for row, t in zip(names, us):
        print("%s\t%s\t%d\t%.3f" % (row[0], row[1], t, t / float(row[1])))
    if dump:
        with open(dump, "wb") as f:
            f.write(struct.pack(">11I", *info))
            for i in range(3):
                f.write(peek(c, info[1 + 2 * i], info[2 + 2 * i] * SIZES[i]))
            f.write(peek(c, info[9], info[10] * SIZES[3]))
    if quit_it:
        command(c, "click 300 300")


def compare(a_path, b_path, names):
    a, b = open(a_path, "rb").read(), open(b_path, "rb").read()
    ia, ib = struct.unpack(">11I", a[:44]), struct.unpack(">11I", b[:44])
    row_bytes = (ia[2], ia[4], ia[6], ia[10])
    if (ib[2], ib[4], ib[6], ib[10]) != row_bytes or len(a) != len(b):
        sys.exit("the dumps are not of the same layout")
    off, total = 44, 0
    for i in range(4):
        n = row_bytes[i] * SIZES[i]
        x, y = a[off:off + n], b[off:off + n]
        off += n
        if x == y:
            continue
        bad = set((k // row_bytes[i], (k % row_bytes[i]) // BYTES[i]) for k in range(n) if x[k] != y[k])
        total += len(bad)
        print("%s: %d pixels differ" % (NAMES[i], len(bad)))
        for row in names:
            if (int(row[4]) >> 2) & 3 != DEST[i]:
                continue
            top, left, bottom, right = [int(v) for v in row[6].split()]
            count = sum(1 for (py, px) in bad if top <= py < bottom and left <= px < right)
            if count:
                print("   %-40s %d" % (row[0], count))
    print("%d pixels differ" % total if total else "identical")
    return 1 if total else 0


if __name__ == "__main__":
    args = sys.argv[1:]
    opt = {"--wait": "300"}
    files = []
    while args:
        x = args.pop(0)
        if x in ("--port", "--names", "--dump", "--wait"):
            opt[x] = args.pop(0)
        elif x in ("--quit", "--compare"):
            opt[x] = True
        else:
            files.append(x)
    if "--names" not in opt or ("--compare" in opt) == ("--port" in opt):
        sys.exit(__doc__)
    rows = read_names(opt["--names"])
    if "--compare" in opt:
        if len(files) != 2:
            sys.exit(__doc__)
        sys.exit(compare(files[0], files[1], rows))
    read(int(opt["--port"]), rows, opt.get("--dump"), float(opt["--wait"]), "--quit" in opt)
