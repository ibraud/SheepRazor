#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""The test channel's client for tests/boot/run.sh.

  ctl.py PORT free            exit 0 when nothing listens on 127.0.0.1:PORT
  ctl.py PORT app             print the guest's current program (CurApName)
  ctl.py PORT ticks           print the guest's tick count (Ticks), in decimal
  ctl.py PORT send LINE...    send each LINE, print each reply
  ctl.py PORT lit PATH        save the screen to PATH (a BMP file) and print
                              how many of its bytes are not zero
  ctl.py PORT shutdown SECS   shut the guest down: the power key, then Return
                              (the dialog's default button is Shut Down),
                              again every 10 s; in between ask for the tick
                              count and the current program without a
                              pause, until the channel closes or SECS pass

Exit 0 when every reply began with "ok", 1 when one did not, 2 when the
channel could not be reached. It talks to 127.0.0.1 only.
"""
import socket
import sys
import time


def ask(port, lines):
    try:
        s = socket.create_connection(("127.0.0.1", port), timeout=5)
    except OSError:
        sys.exit(2)
    out = []
    try:
        s.settimeout(30)
        f = s.makefile("rwb")
        for line in lines:
            f.write(line.encode() + b"\n")
            f.flush()
            reply = f.readline()
            if not reply:
                sys.exit(2)
            out.append(reply.decode("latin-1").strip())
        f.write(b"quit\n")
        f.flush()
    except OSError:
        sys.exit(2)
    finally:
        s.close()
    return out


def peek(port, addr, size):
    r = ask(port, ["peek 0x%x %d" % (addr, size)])[0].split()
    if len(r) < 2 or r[0] != "ok":
        sys.exit(1)
    return bytes.fromhex(r[1])


def main():
    if len(sys.argv) < 3:
        sys.stderr.write(__doc__)
        return 2
    port, cmd, args = int(sys.argv[1]), sys.argv[2], sys.argv[3:]
    if cmd == "free":
        try:
            socket.create_connection(("127.0.0.1", port), timeout=2).close()
        except OSError:
            return 0
        return 1
    if cmd == "app":
        b = peek(port, 0x910, 32)	# CurApName, a Pascal string
        print(b[1:1 + b[0]].decode("mac_roman", "replace") if b[0] < 32 else "")
        return 0
    if cmd == "ticks":
        print(int.from_bytes(peek(port, 0x16a, 4), "big"))
        return 0
    if cmd == "shutdown" and args:
        # The questions in between are those of a script that watches the
        # guest while it shuts down: the emulator must answer or refuse
        # each, whatever it has torn down by then. The channel serves one
        # client at a time, so the keys go over the same connection.
        end = time.time() + float(args[0])
        try:
            s = socket.create_connection(("127.0.0.1", port), timeout=5)
            s.settimeout(10)
            f = s.makefile("rwb")

            def say(line):
                f.write(line + b"\n")
                f.flush()
                return f.readline()

            while time.time() < end:
                if not say(b"key 0x7f"):
                    break
                time.sleep(3)
                if not say(b"key 0x24"):
                    break
                again = time.time() + 10
                while time.time() < min(again, end):
                    if not say(b"peek 0x16a 4") or not say(b"peek 0x910 32"):
                        return 0
        except OSError:
            pass
        return 0
    if cmd == "send":
        replies = ask(port, args)
        for r in replies:
            print(r)
        return 0 if all(r.startswith("ok") for r in replies) else 1
    if cmd == "lit" and args:
        if not ask(port, ["shot " + args[0]])[0].startswith("ok"):
            return 1
        with open(args[0], "rb") as f:
            data = f.read()
        start = int.from_bytes(data[10:14], "little")
        print(len(data) - start - data.count(0, start))
        return 0
    sys.stderr.write(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main())
