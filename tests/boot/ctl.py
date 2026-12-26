#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""The test channel's client for tests/boot/run.sh.

  ctl.py PORT free            exit 0 when nothing listens on 127.0.0.1:PORT
  ctl.py PORT app             print the guest's current program (CurApName)
  ctl.py PORT ticks           print the guest's tick count (Ticks), in decimal
  ctl.py PORT send LINE...    send each LINE, print each reply
  ctl.py PORT lit PATH        save the screen to PATH (a BMP file) and print
                              how many of its bytes are not zero
  ctl.py PORT shutdown SECS [RECORD]
                              shut the guest down: the power key, then Return
                              (the dialog's default button is Shut Down),
                              again every 10 s; in between ask for the tick
                              count and the current program five times a
                              second, until the channel closes or SECS pass.
                              With RECORD, write there a line "SECONDS TICKS
                              PROGRAM" (seconds since the first power key; the
                              program "-" when none is named) at each change
                              of program and at least once a second, for
                              classify.py

Exit 0 when every reply began with "ok", 1 when one did not, 2 when the
channel could not be reached. It talks to 127.0.0.1 only.
"""
import socket
import sys
import time

POLL_PAUSE = 0.2	# seconds between the shut-down's questions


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


def decode(ticks_reply, app_reply):
    """The tick count and the program from two peek replies ("?" when
    a reply is not one)"""
    ticks, name = "?", "?"
    try:
        k = ticks_reply.decode("latin-1").split()
        if len(k) == 2 and k[0] == "ok" and len(k[1]) == 8:
            ticks = str(int(k[1], 16))
        a = app_reply.decode("latin-1").split()
        if len(a) == 2 and a[0] == "ok":
            b = bytes.fromhex(a[1])
            if b and b[0] < 32:
                name = b[1:1 + b[0]].decode("mac_roman", "replace") or "-"
    except ValueError:
        pass
    return ticks, name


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
        # client at a time, so the keys go over the same connection. The
        # pause between them keeps the client from asking as fast as the
        # channel answers, which kept a host processor busy for the whole
        # shut-down; five a second is still more than the record's one.
        start = time.time()
        end = start + float(args[0])
        record = open(args[1], "w", encoding="utf-8") if len(args) > 1 else None
        last = [None, 0.0]

        def note(ticks, name):
            # The program as the test channel gives it (CurApName)
            if record is None:
                return
            t = time.time() - start
            if name != last[0] or t - last[1] >= 1:
                record.write("%.1f %s %s\n" % (t, ticks, name))
                record.flush()
                last[0], last[1] = name, t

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
                    k = say(b"peek 0x16a 4")
                    if not k:
                        return 0
                    a = say(b"peek 0x910 32")
                    if not a:
                        return 0
                    note(*decode(k, a))
                    time.sleep(POLL_PAUSE)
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
