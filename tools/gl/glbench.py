#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Time each call of the guest's OpenGL library, and compare two timings.

    glbench.py run     [options]         run "SheepRazor GL Bench" in a hidden guest, print and keep the result
    glbench.py check   [options]         the same, compared with tests/opengl/bench/baseline-KEY.txt
    glbench.py prepare [options] OUT     only make the disk copy that "run --prepared" starts from
    glbench.py read PORT [options]       fetch the result of a bench that runs in a guest started by hand
    glbench.py show FILE...              print result files side by side (--slowest N, --only GLOBS)
    glbench.py compare A B               what got slower or faster from A to B

A run copies a guest disk, puts the bench (tools/gl/mkglbench.py) into
its Startup Items and, for our library, a fresh "SheepRazor OpenGL" into
Extensions (Apple's OpenGLLibrary moves out; with --library apple ours is
taken out and Apple's put back), starts the emulator on the copy without
showing anything on the host, reads the bench's memory through the test
channel while it runs, and stops the emulator it started. The copy is
removed. It needs hfsutils (hmount, hcopy, hdel, hrename) for a Mac OS
Standard disk; where that is missing, make the copy on another machine
with "prepare" and give it to "run --prepared".

Options of run, check and prepare:
    --vm FOLDER        a folder whose prefs file names the ROM and the disk (they are only read)
    --rom PATH, --disk PATH   or name them here
    --prepared         the disk has the bench and the library already: start a copy of it as it is
    --library ours|apple      which OpenGLLibrary the guest gets (ours); apple also sets "opengl false"
    --bin PATH         the emulator (this host's usual build)
    --jit on|off       (on)
    --runs N           boot and run N times; the result is each case's median, with its spread (1)
    --window WxH, --budget MS, --only GLOBS, --skip GLOBS    as mkglbench.py (the budget is 25 for windows-x86)
    --screen MODE      the prefs' screen line (seamless on macOS, with every host window held back; win/W/H elsewhere)
    --port N           the test channel's port (9230)
    --pref LINE, --env NAME=VALUE    one more prefs line, one more environment variable (may be repeated)
    --key KEY          the platform key (this host's: macos-arm64, linux-x64, linux-arm64, windows-x64, windows-x86)
    --out FILE         where the result goes (glbench-KEY.txt in the current folder)
    --stall S          seconds one case may take before it counts as hung (180); a hung case is left out and
                       the run starts again
    --logs DIR         keep the emulator's output of each run there
    --baseline FILE    check: the file to compare with
    --tolerance PCT    check and compare: how much slower counts, before the case's own spread is added

A result file has "# name value" lines (the library's strings, the
window, the clock) and a line for each case:

    category name variant unit count ns empty turns flag spread check

ns is nanoseconds for one unit, with the empty loop's time (empty) taken
off; count is how many units one turn of the timed calls is, turns how
many turns the last batch made; flag is ok, absent (the library lacks a
call of the case), BAD (the check failed: the work was not done),
err=XXXX (glGetError after the case) or hung; spread is (slowest -
fastest) / median over the runs, in percent.

The numbers of two machines compare only as ratios: a file says how the
calls of one library on one host relate to each other and to another
library or commit on the same host. Run nothing else on the host
meanwhile, and take the host's lock if other tests share it.
"""

import fnmatch
import os
import platform
import shutil
import socket
import statistics
import struct
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
sys.path.insert(0, HERE)
sys.dont_write_bytecode = True
import mkglbench as mk                                        # noqa: E402
import mkgllib                                                # noqa: E402

FORMAT = 1
# How much slower counts as slower, in percent, by category, before the case's own spread is added.
# From five runs on each of four hosts (2026-12-23): the median spread of a case was 1 to 4%, and nine cases in
# ten were within 3 to 8%; cases that upload, read back or swap, within 11 to 18%.
TOLERANCE = {"": 5.0, "arrays": 10.0, "texture": 10.0, "pixels": 10.0, "frame": 10.0}
ERRORS = {0x500: "INVALID_ENUM", 0x501: "INVALID_VALUE", 0x502: "INVALID_OPERATION", 0x503: "STACK_OVERFLOW",
          0x504: "STACK_UNDERFLOW", 0x505: "OUT_OF_MEMORY"}
OURS = ("SheepRazor OpenGL", "SheepShaver OpenGL")
APPLE_ELSEWHERE = (":OpenGLLibrary (Apple)", ":Apple OpenGL (disabled):OpenGLLibrary")


def die(text, status=2):
    sys.stderr.write("glbench: %s\n" % text)
    sys.exit(status)


# ----------------------------------------------------------- the host side

def host_kind():
    s = platform.system()
    return "macos" if s == "Darwin" else "windows" if s == "Windows" or s.startswith(("MSYS", "MINGW", "CYGWIN")) else "unix"


def platform_key(binary):
    kind = host_kind()
    machine = platform.machine().lower()
    arch = "arm64" if machine in ("arm64", "aarch64") else "x64" if machine in ("x86_64", "amd64") else "x86"
    if kind == "windows":
        try:                            # the emulator's own kind, from its header
            with open(binary, "rb") as f:
                head = f.read(4096)
            at = struct.unpack_from("<I", head, 0x3c)[0]
            arch = {0x14c: "x86", 0x8664: "x64", 0xaa64: "arm64"}.get(struct.unpack_from("<H", head, at + 4)[0], arch)
        except (OSError, struct.error):
            pass
    return "%s-%s" % ({"unix": "linux"}.get(kind, kind), arch)


def default_binary():
    src = os.path.join(ROOT, "SheepRazor", "src")
    return {"macos": os.path.join(src, "MacOSX", "build", "Build", "Products", "Release", "SheepRazor.app", "Contents", "MacOS", "SheepRazor"),
            "windows": os.path.join(src, "Windows", "SheepRazor.exe"), "unix": os.path.join(src, "Unix", "SheepRazor")}[host_kind()]


def native(path):
    """A path as the emulator takes it"""
    if host_kind() == "windows" and sys.platform in ("msys", "cygwin"):
        return subprocess.check_output(["cygpath", "-m", path]).decode().strip()
    return path


def copy(src, dst):
    kind = host_kind()
    if kind == "macos" and subprocess.call(["cp", "-c", src, dst], stderr=subprocess.DEVNULL) == 0:
        return
    if kind == "unix" and subprocess.call(["cp", "--reflink=auto", "--sparse=always", src, dst], stderr=subprocess.DEVNULL) == 0:
        return
    shutil.copyfile(src, dst)


class Hfs:
    """hfsutils on one image, with its own record of the mounted volume"""

    def __init__(self, image, home):
        self.env = dict(os.environ, HOME=home)
        if not shutil.which("hmount"):
            die("hfsutils (hmount) is not installed: make the disk elsewhere with \"prepare\" and use --prepared")
        self.run("hmount", image)

    def run(self, *args, check=True):
        r = subprocess.run(args, env=self.env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if check and r.returncode:
            die("%s: %s" % (" ".join(args), r.stdout.decode("mac_roman", "replace").strip()))
        return r.returncode == 0, r.stdout.decode("mac_roman", "replace")

    def names(self, folder):
        ok, out = self.run("hls", "-1", folder, check=False)
        return out.split("\n") if ok else []

    def close(self):
        self.run("humount")


def prepare(opts, image, work):
    """Make image, a copy of the disk with the bench in Startup Items and the library asked for"""
    cases, builder = mk.make(opts.width, opts.height, opts.budget, 3600, opts.only, opts.skip)
    binary, _ = builder.application()
    copy(opts.disk, image)
    bench = os.path.join(work, "SheepRazor GL Bench.bin")
    with open(bench, "wb") as f:
        f.write(binary)
    hfs = Hfs(image, work)
    try:
        ext = ":System Folder:Extensions:"
        there = hfs.names(ext)
        for name in OURS:
            if name in there:
                hfs.run("hdel", ext + name)
        if opts.library == "ours":
            if "OpenGLLibrary" in there:
                hfs.run("hrename", ext + "OpenGLLibrary", APPLE_ELSEWHERE[0])
            lib = os.path.join(work, "SheepRazor OpenGL.bin")
            with open(lib, "wb") as f:
                f.write(mkgllib.build(mkgllib.read_functions(os.path.join(HERE, "functions.txt")), 0))
            hfs.run("hcopy", "-m", lib, ext)
        elif "OpenGLLibrary" not in there:
            for path in APPLE_ELSEWHERE:
                if hfs.run("hrename", path, ext + "OpenGLLibrary", check=False)[0]:
                    break
            else:
                die("the disk has no Apple OpenGLLibrary in Extensions, nor where it is usually moved to")
        if "SheepRazor GL Bench" in hfs.names(":System Folder:Startup Items:"):
            hfs.run("hdel", ":System Folder:Startup Items:SheepRazor GL Bench")
        hfs.run("hcopy", "-m", bench, ":System Folder:Startup Items:")
    finally:
        hfs.close()
    return cases


class Channel:
    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.sock.settimeout(30)
        self.f = self.sock.makefile("rwb")

    def ask(self, line):
        self.f.write(line.encode() + b"\n")
        self.f.flush()
        reply = self.f.readline()
        if not reply:
            raise OSError("the test channel closed")
        return reply.decode("latin-1").strip()

    def peek(self, addr, size):
        out = b""
        while size:
            k = min(size, 1024)
            r = self.ask("peek 0x%x %d" % (addr, k)).split()
            if len(r) < 2 or r[0] != "ok":
                raise OSError("peek: " + " ".join(r))
            out += bytes.fromhex(r[1])
            addr += k
            size -= k
        return out

    def close(self):
        try:
            self.f.write(b"quit\n")
            self.f.flush()
        except OSError:
            pass
        self.sock.close()


def port_free(port):
    try:
        socket.create_connection(("127.0.0.1", port), timeout=2).close()
    except OSError:
        return True
    return False


def header(ch):
    """The bench's header in the guest, or None while there is none"""
    base = struct.unpack(">I", ch.peek(mk.APPL_SCRATCH, 4))[0]
    if base in (0, 0xffffffff) or base & 3:
        return None
    b = ch.peek(base, mk.HEADER_SIZE)
    if b[:8] != mk.MAGIC:
        return None
    names = ("stage", "heap", "case", "count", "digest", "budget", "width", "height", "clock_step", "clock_cost", "quit",
             "attribs", "version")
    return dict(zip(names, struct.unpack(">2Ii10I", b[8:60])))


def fetch(ch, head, cases):
    """One run's result: (the "# name value" pairs, a record for each case)"""
    heap = head["heap"]
    strings = ch.peek(heap + mk.STRINGS, 4 * mk.STRING_ROOM)
    text = [strings[i * mk.STRING_ROOM:(i + 1) * mk.STRING_ROOM].split(b"\0")[0].decode("mac_roman", "replace") for i in range(4)]
    raw = ch.peek(heap + mk.RECORDS, mk.RECORD * len(cases))
    records = [struct.unpack_from(">5I", raw, mk.RECORD * k) for k in range(len(cases))]
    info = [("vendor", text[0]), ("renderer", text[1]), ("version", text[2]), ("extensions", "%d names" % len(text[3].split())),
            ("program", "%d table %08x" % (head["version"], head["digest"])), ("budget", "%d ms" % head["budget"]),
            ("window", "%dx%d" % (head["width"], head["height"])),
            ("buffers", ("", "depth, stencil, accumulation, 1 auxiliary", "depth, stencil, accumulation", "depth, stencil", "depth")[min(head["attribs"], 4)]),
            ("clock", "step %d us, %d ns a reading" % (head["clock_step"], head["clock_cost"] * 1000 // mk.CLOCK_CALLS))]
    return info, records


def checked(case, word):
    """Whether a case's check word says the work was done"""
    e = case.expect
    if e is None:
        return True
    rgb = (word >> 24, (word >> 16) & 255, (word >> 8) & 255)
    if e == "drawn":
        return any(abs(a - b) > 24 for a, b in zip(rgb, glbench_clear()))
    if e == "written":
        return word != 0xeeeeeeee
    if e == "nonzero":
        return word != 0
    if isinstance(e, tuple):
        return all(abs(a - b) <= 12 for a, b in zip(rgb, e))
    return word == e


def glbench_clear():
    return mk.glbench_cases.CLEAR_COLOUR


def reduce_runs(cases, runs, hung):
    """The lines of a result file from the records of one or more runs"""
    lines = []
    empty = statistics.median(r[0][1] * 1000.0 / r[0][0] for r in runs if r[0][0])
    for k, case in enumerate(cases):
        recs = [r[k] for r in runs]
        variant = case.variant.replace(" ", "_") or "-"
        if case.key in hung:
            lines.append([case.cat, case.name, variant, case.unit, case.per, None, empty, 0, "hung", None, 0])
            continue
        ran = [r for r in recs if r[4] & mk.RAN and r[0]]
        if not ran:
            lines.append([case.cat, case.name, variant, case.unit, case.per, None, empty, 0, "absent", None, 0])
            continue
        own = 0.0 if case.name == "empty" else empty * case.loops()
        ns = [(r[1] * 1000.0 / r[0] - own) / case.per for r in ran]
        mid = statistics.median(ns)
        spread = (max(ns) - min(ns)) / mid * 100.0 if len(ns) > 1 and mid > 0 else None
        last = ran[-1]
        flag = "ok"
        if not all(checked(case, r[2]) for r in ran):
            flag = "BAD"
        elif last[3]:
            flag = "err=" + ERRORS.get(last[3], "%x" % last[3])
        lines.append([case.cat, case.name, variant, case.unit, case.per, mid, empty, last[0], flag, spread, last[2]])
    return lines


def write_result(path, info, lines):
    with open(path, "w") as f:
        f.write("# glbench %d\n" % FORMAT)
        for name, value in info:
            f.write("# %s %s\n" % (name, value))
        f.write("# category name variant unit count ns empty turns flag spread check\n")
        for cat, name, variant, unit, per, ns, empty, turns, flag, spread, check in lines:
            f.write("%s %s %s %s %d %s %.2f %d %s %s %08x\n" % (
                cat, name, variant, unit, per, "-" if ns is None else "%.6g" % ns, empty, turns, flag,
                "-" if spread is None else "%.1f" % spread, check))


def read_result(path):
    """(info as a dict, {key: record}) of a result file; the key is "name variant\""""
    info, cases = {}, {}
    with open(path) as f:
        for line in f:
            w = line.split()
            if not w:
                continue
            if w[0] == "#":
                if len(w) > 2:
                    info[w[1]] = " ".join(w[2:])
                continue
            if len(w) < 11:
                die("%s: not a result line: %s" % (path, line.strip()))
            cases[w[1] + " " + w[2]] = dict(cat=w[0], name=w[1], variant=w[2], unit=w[3], per=int(w[4]),
                                            ns=None if w[5] == "-" else float(w[5]), turns=int(w[7]), flag=w[8],
                                            spread=None if w[9] == "-" else float(w[9]))
    return info, cases


# ---------------------------------------------------------------- running

class Options:
    def __init__(self, args):
        self.vm = self.rom = self.disk = self.bin = self.key = self.out = self.screen = self.baseline = self.logs = None
        self.prepared = False
        self.library, self.jit, self.runs, self.port, self.stall = "ours", "on", 1, 9230, 180
        self.width, self.height, self.budget, self.only, self.skip = 640, 480, None, (), ()
        self.prefs, self.env, self.tolerance, self.slowest, self.rest = [], [], None, 0, []
        args = list(args)
        while args:
            a = args.pop(0)
            if a == "--prepared":
                self.prepared = True
            elif a == "--window":
                self.width, self.height = (int(v) for v in args.pop(0).split("x"))
            elif a in ("--only", "--skip"):
                setattr(self, a[2:], tuple(args.pop(0).split(",")))
            elif a in ("--runs", "--port", "--stall", "--budget", "--slowest"):
                setattr(self, a[2:], int(args.pop(0)))
            elif a == "--tolerance":
                self.tolerance = float(args.pop(0))
            elif a == "--pref":
                self.prefs.append(args.pop(0))
            elif a == "--env":
                self.env.append(args.pop(0))
            elif a in ("--vm", "--rom", "--disk", "--bin", "--key", "--out", "--screen", "--baseline", "--library", "--jit", "--logs"):
                setattr(self, a[2:], args.pop(0))
            elif a.startswith("--"):
                die("unknown option %s" % a)
            else:
                self.rest.append(a)
        if self.library not in ("ours", "apple") or self.jit not in ("on", "off"):
            die("--library ours or apple, --jit on or off")

    def guest(self):
        """Find the ROM, the disk and the emulator"""
        if self.vm:
            with open(os.path.join(self.vm, "prefs")) as f:
                for line in f:
                    w = line.split(None, 1)
                    if len(w) == 2 and w[0] in ("rom", "disk") and not getattr(self, w[0]):
                        path = w[1].strip()
                        setattr(self, w[0], path if os.path.isabs(path) else os.path.join(self.vm, path))
        self.bin = self.bin or default_binary()
        for what, path in (("ROM (--rom or --vm)", self.rom), ("disk (--disk or --vm)", self.disk), ("emulator (--bin)", self.bin)):
            if not path or not os.path.isfile(path):
                die("no %s%s" % (what, " at " + path if path else ""))
        self.key = self.key or platform_key(self.bin)
        if self.budget is None:
            # A 32-bit host has no memory for the million vertices that 100 ms of the largest draw case make in one frame
            self.budget = 25 if self.key == "windows-x86" else 100


def start(opts, work, image, log):
    """Start the emulator on a copy of image; returns the process"""
    vm = os.path.join(work, "vm.sheepvm")
    shutil.rmtree(vm, ignore_errors=True)
    os.makedirs(vm)
    disk = os.path.join(vm, "disk.img")
    copy(image, disk)
    rom = os.path.join(vm, "ROM")
    shutil.copyfile(opts.rom, rom)
    kind = host_kind()
    screen = opts.screen or ("seamless" if kind == "macos" else "win/%d/%d" % (max(640, opts.width), max(480, opts.height)))
    prefs = ["rom " + native(rom), "disk " + native(disk), "ramsize 268435456", "screen " + screen, "frameskip 1",
             "gfxaccel true", "nonet true", "nogui true", "nosound true", "idlewait true", "keyboardtype 5", "displays 1",
             "jit " + ("true" if opts.jit == "on" else "false"), "testctl %d" % opts.port,
             "opengl " + ("true" if opts.library == "ours" else "false"), "rave false",
             "ignoresegv false", "ignoreillegal false"] + opts.prefs
    with open(os.path.join(vm, "prefs"), "w") as f:
        f.write("\n".join(prefs) + "\n")
    env = dict(os.environ, SDL_AUDIO_DRIVER="dummy", SEAMLESS_DEBUG="space,nooverlay", SDL_WINDOW_ACTIVATE_WHEN_SHOWN="0",
               SDL_JOYSTICK_HIDAPI="0", SDL_JOYSTICK_IOKIT="0", SDL_JOYSTICK_MFI="0")
    if kind == "macos":
        env["SDL_MAC_BACKGROUND_APP"] = "1"
    elif kind == "unix":
        env["SDL_VIDEO_DRIVER"] = "offscreen"
    for e in opts.env:
        name, _, value = e.partition("=")
        env[name] = value
    cmd = [opts.bin, "--config", native(os.path.join(vm, "prefs"))] if kind == "windows" else [opts.bin, vm]
    return subprocess.Popen(cmd, cwd=vm, env=env, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT)


def stop(proc):
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(10)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()


def one_run(opts, work, image, cases, n):
    """Boot, wait for the bench, fetch. Returns (info, records) or the key of the case that hung, or dies"""
    if not port_free(opts.port):
        die("something listens on 127.0.0.1:%d already (--port)" % opts.port)
    log_path = os.path.join(work, "emulator-%d.log" % n)
    with open(log_path, "wb") as log:
        proc = start(opts, work, image, log)
        try:
            t0 = time.time()
            head, last, since = None, None, time.time()
            while True:
                time.sleep(2)
                if proc.poll() is not None:
                    where = cases[head["case"]].key if head and 0 <= head["case"] < len(cases) else "before the first case"
                    tail = open(log_path, "rb").read()[-600:].decode("latin-1")
                    sys.stderr.write("glbench: the emulator left with status %s at %s\n%s\n" % (proc.returncode, where, tail))
                    return cases[head["case"]].key if head and 0 <= head["case"] < len(cases) else die("no result")
                try:
                    ch = Channel(opts.port)
                except OSError:
                    if time.time() - t0 > 120:
                        die("no test channel on port %d after 120 s (see %s)" % (opts.port, log_path))
                    continue
                try:
                    head = header(ch) or head
                    if head and head["count"] != len(cases):
                        die("the bench in the guest has %d cases, this table %d" % (head["count"], len(cases)))
                    if head and head["digest"] != mk.digest(cases, opts.width, opts.height, opts.budget):
                        die("the bench in the guest was made from another table or with other options")
                    if head and head["stage"] == 4:
                        return fetch(ch, head, cases)
                    at = (head["stage"], head["case"]) if head else None
                    if at != last:
                        last, since = at, time.time()
                    limit = opts.stall if head and head["stage"] == 3 else 300
                    if time.time() - since > limit:
                        if head and head["stage"] == 3 and 0 <= head["case"] < len(cases):
                            sys.stderr.write("glbench: %s made no progress in %d s\n" % (cases[head["case"]].key, limit))
                            return cases[head["case"]].key
                        try:
                            ch.ask("shot " + native(os.path.join(work, "stuck.bmp")))
                        except OSError:
                            pass
                        die("the bench did not start within %d s (stage %s; the screen is in %s)" % (
                            limit, head["stage"] if head else "none", os.path.join(work, "stuck.bmp")))
                except OSError:
                    pass
                finally:
                    ch.close()
        finally:
            stop(proc)


def run(opts, keep_work=False):
    """Runs as the options say; returns (info, lines, the result file's path)"""
    opts.guest()
    work = tempfile.mkdtemp(prefix="glbench.")
    try:
        hung, runs, info = [], [], None
        while True:
            opts_skip = opts.skip
            opts.skip = tuple(opts_skip) + tuple(k for k in hung)
            image = os.path.join(work, "prepared.img")
            if opts.prepared:
                cases, _ = mk.make(opts.width, opts.height, opts.budget, 3600, opts.only, opts.skip)
                image = opts.disk
            else:
                cases = prepare(opts, image, work)
            opts.skip = opts_skip
            again = False
            while len(runs) < opts.runs:
                got = one_run(opts, work, image, cases, len(runs))
                if isinstance(got, str):
                    if opts.prepared:
                        die("%s hung or crashed: make the prepared disk again with --skip" % got, 3)
                    hung.append(got)
                    runs, again = [], True
                    break
                info, records = got
                runs.append(records)
                sys.stderr.write("glbench: run %d of %d done\n" % (len(runs), opts.runs))
            if not again:
                break
        table = mk.glbench_cases.Table(opts.width, opts.height)
        every = mk.select(table.cases, opts.only, opts.skip)
        by_key = {c.key: i for i, c in enumerate(cases)}
        full = [[r[by_key[c.key]] if c.key in by_key else (0, 0, 0, 0, 0) for c in every] for r in runs]
        lines = reduce_runs(every, full, set(hung))
        load = "%.2f" % os.getloadavg()[0] if hasattr(os, "getloadavg") else "-"
        info = [("key", opts.key), ("library", opts.library), ("jit", opts.jit), ("runs", str(opts.runs)),
                ("load", load)] + info + [("env", " ".join(sorted(opts.env)) or "-")]
        out = opts.out or "glbench-%s.txt" % opts.key
        write_result(out, info, lines)
        return info, lines, out
    finally:
        if opts.logs:
            os.makedirs(opts.logs, exist_ok=True)
            for name in os.listdir(work):
                if name.startswith("emulator-"):
                    shutil.copyfile(os.path.join(work, name), os.path.join(opts.logs, name))
        if not keep_work:
            shutil.rmtree(work, ignore_errors=True)


# ------------------------------------------------------------- reporting

def rate(ns, unit):
    if ns is None:
        return "-"
    if ns <= 0:
        return "0"
    per_s = 1e9 / ns
    if unit == "byte":
        return "%.1f MB/s" % (per_s / 1e6)
    if unit == "pixel":
        return "%.1f Mpixel/s" % (per_s / 1e6)
    for scale, letter in ((1e6, "M"), (1e3, "k")):
        if per_s >= scale:
            return "%.1f %s %s/s" % (per_s / scale, letter, unit)
    return "%.1f %s/s" % (per_s, unit)


def show(paths, only=(), slowest=0):
    files = [read_result(p) for p in paths]
    for path, (info, _) in zip(paths, files):
        print("%s: %s, %s library (%s; %s; %s), JIT %s, window %s, %s run(s), clock %s" % (
            path, info.get("key"), info.get("library"), info.get("vendor"), info.get("renderer"), info.get("version"),
            info.get("jit"), info.get("window"), info.get("runs"), info.get("clock")))
    first = files[0][1]
    keys = [k for k in first if not only or any(fnmatch.fnmatchcase(k if " " in g else first[k]["name"], g) for g in only)]
    if slowest:
        keys = sorted((k for k in keys if first[k]["ns"] is not None and first[k]["unit"] in ("call", "pair")),
                      key=lambda k: -first[k]["ns"])[:slowest]
    head = "%-9s %-72s %-9s %12s %18s %-8s %6s" % ("category", "case", "unit", "ns/unit", "rate", "flag", "spread")
    for path in paths[1:]:
        head += " %12s %7s" % ("ns/unit", "ratio")
    print(head)
    for k in keys:
        c = first[k]
        line = "%-9s %-72s %-9s %12s %18s %-8s %6s" % (
            c["cat"], k if c["variant"] != "-" else c["name"], c["unit"], "-" if c["ns"] is None else "%.4g" % c["ns"],
            rate(c["ns"], c["unit"]), c["flag"], "-" if c["spread"] is None else "%.1f%%" % c["spread"])
        for _, other in files[1:]:
            o = other.get(k)
            if not o or o["ns"] is None:
                line += " %12s %7s" % (o["flag"] if o else "-", "-")
            else:
                line += " %12.4g %7s" % (o["ns"], "%.2f" % (o["ns"] / c["ns"]) if c["ns"] and c["ns"] > 0 else "-")
        print(line)


def tolerance_of(cat, given):
    return given if given is not None else TOLERANCE.get(cat, TOLERANCE[""])


def compare(path_a, path_b, given=None, quiet=False):
    """Prints what differs from A to B beyond each case's tolerance; returns how many cases got slower or went bad"""
    (ia, a), (ib, b) = read_result(path_a), read_result(path_b)
    for name in ("program", "window", "budget"):
        if ia.get(name) != ib.get(name):
            print("note: %s differs: %s | %s" % (name, ia.get(name), ib.get(name)))
    slower, faster, same, gone, bad = [], [], 0, [], []
    for k, ca in a.items():
        cb = b.get(k)
        if cb is None:
            continue
        if cb["flag"] != ca["flag"]:
            (bad if cb["flag"] in ("BAD", "hung") or cb["flag"].startswith("err") else gone).append((k, ca["flag"], cb["flag"]))
        if ca["ns"] is None or cb["ns"] is None or ca["name"] in ("empty", "null"):
            continue
        spread = max(ca["spread"] or 0.0, cb["spread"] or 0.0)
        tol = tolerance_of(ca["cat"], given) + spread
        # Under a nanosecond the clock's step and the empty loop are all there is
        if max(ca["ns"], cb["ns"]) * ca["per"] < 2.0:
            same += 1
            continue
        ratio = cb["ns"] / ca["ns"] if ca["ns"] > 0 else float("inf")
        row = (ratio, k, ca, cb, spread, tol)
        if ratio > 1 + tol / 100.0:
            slower.append(row)
        elif ratio < 1 / (1 + tol / 100.0):
            faster.append(row)
        else:
            same += 1
    for title, rows in (("slower", sorted(slower, reverse=True)), ("faster", sorted(faster))):
        if rows and not quiet:
            print("%s (%d):" % (title, len(rows)))
            for ratio, k, ca, cb, spread, tol in rows:
                print("  %-9s %-72s %10.1f -> %10.1f ns/%s  x%.2f  (spread %.1f%%, tolerance %.1f%%)" % (
                    ca["cat"], k if ca["variant"] != "-" else ca["name"], ca["ns"], cb["ns"], ca["unit"], ratio, spread, tol))
    for k, fa, fb in bad + gone:
        print("  %s: %s -> %s" % (k, fa, fb))
    print("%d slower, %d faster, %d the same within tolerance, %d with another flag" % (len(slower), len(faster), same, len(bad) + len(gone)))
    return len(slower) + len(bad)


def main(args):
    if not args or args[0] in ("-h", "--help"):
        sys.stdout.write(__doc__)
        return 0
    cmd, opts = args[0], Options(args[1:])
    if cmd == "show" and opts.rest:
        show(opts.rest, opts.only, opts.slowest)
        return 0
    if cmd == "compare" and len(opts.rest) == 2:
        return 1 if compare(opts.rest[0], opts.rest[1], opts.tolerance) else 0
    if cmd == "prepare" and len(opts.rest) == 1:
        opts.guest()
        work = tempfile.mkdtemp(prefix="glbench.")
        try:
            prepare(opts, opts.rest[0], work)
        finally:
            shutil.rmtree(work, ignore_errors=True)
        print("made", opts.rest[0])
        return 0
    if cmd == "read" and len(opts.rest) == 1:
        opts.budget = opts.budget or 100
        cases, _ = mk.make(opts.width, opts.height, opts.budget, 3600, opts.only, opts.skip)
        ch = Channel(int(opts.rest[0]))
        head = header(ch)
        if not head:
            die("no bench in the guest")
        if head["stage"] != 4:
            at = head["case"]
            die("the bench is at stage %d, case %d of %d (%s)" % (head["stage"], at, head["count"],
                                                                 cases[at].key if 0 <= at < len(cases) else "-"), 1)
        if head["digest"] != mk.digest(cases, opts.width, opts.height, opts.budget):
            die("the bench in the guest was made from another table or with other options")
        info, records = fetch(ch, head, cases)
        ch.close()
        out = opts.out or "glbench-read.txt"
        write_result(out, [("key", opts.key or "-"), ("library", opts.library), ("jit", opts.jit), ("runs", "1")] + info,
                     reduce_runs(cases, [records], set()))
        show([out])
        return 0
    if cmd in ("run", "check") and not opts.rest:
        if cmd == "check":
            opts.guest()
            base = opts.baseline or os.path.join(ROOT, "tests", "opengl", "bench", "baseline-%s.txt" % opts.key)
            if not os.path.isfile(base):
                die("no baseline at %s" % base)
        info, lines, out = run(opts)
        if cmd == "run":
            show([out])
            bad = [line for line in lines if line[8] in ("BAD", "hung")]
            for line in bad:
                print("%s %s: %s" % (line[1], line[2], line[8]))
            print("wrote", out)
            return 1 if bad else 0
        return 1 if compare(base, out, opts.tolerance) else 0
    sys.stderr.write(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
