#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Checks the guest stubs tools/gamepad/mkdriver.py makes against the
emulator: that the script reads gamepad.h's constants as the compiler does,
and that the driver and the probe carry this build's stub layout, in r12 and
in a data-section header the loader leaves alone."""

import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.join(HERE, "..", "..", "tools", "gamepad")
INCLUDE = os.path.join(HERE, "..", "..", "SheepRazor", "src", "include")
sys.path.insert(0, TOOLS)
import mkdriver as m  # noqa: E402

failures = 0


def check(ok, what):
    global failures
    print(("ok    " if ok else "FAIL  ") + what)
    failures += not ok


def compiler_constants(tmp):
    """gamepad.h's constants as the C++ compiler sees them"""
    src = os.path.join(tmp, "constants.cpp")
    exe = os.path.join(tmp, "constants")
    with open(src, "w") as f:
        f.write("#include <stdio.h>\ntypedef unsigned int uint32;\n#include \"gamepad.h\"\nint main() {\n")
        for name in m.H:
            f.write('\tprintf("%%s %%ld\\n", "%s", (long)%s);\n' % (name, name))
        f.write("\treturn 0;\n}\n")
    subprocess.check_call(["c++", "-std=c++11", "-I", INCLUDE, "-o", exe, src])
    out = subprocess.check_output([exe], text=True)
    return {name: int(value) for name, value in (line.split() for line in out.splitlines())}


def pef_sections(fork):
    """The PEF container's sections: [(kind, contents)]"""
    assert fork[:8] == b"Joy!peff"
    count = struct.unpack_from(">H", fork, 32)[0]
    out = []
    for i in range(count):
        _, _, _, unpacked, packed, offset, kind = struct.unpack_from(">iIIIIIB", fork, 40 + 28 * i)
        out.append((kind, fork[offset:offset + packed]))
    return out


def relocated_bytes(loader):
    """How far into the data section the loader's relocations reach"""
    reloc_sections, reloc_off = struct.unpack_from(">II", loader, 32)
    import_libs, import_syms = struct.unpack_from(">II", loader, 24)
    head = 56 + 24 * import_libs + 4 * import_syms
    assert reloc_sections == 1
    section, _, words, first = struct.unpack_from(">HHII", loader, head)
    at = 0
    for k in range(words):
        op = struct.unpack_from(">H", loader, reloc_off + first + 2 * k)[0]
        if op & 0xfe00 == 0x4600:        # TVECTs: code, data
            at += 8 * ((op & 0x1ff) + 1)
        elif op & 0xfe00 == 0x4a00:      # imports
            at += 4 * ((op & 0x1ff) + 1)
        else:
            raise AssertionError("relocation %#06x not checked here" % op)
    return at


def check_stub(path, header_at, what):
    with open(path, "rb") as f:
        mb = f.read()
    fork = mb[128:128 + struct.unpack_from(">I", mb, 83)[0]]
    sections = pef_sections(fork)
    code = next(c for k, c in sections if k == 0)
    data = next(c for k, c in sections if k == 1)
    loader = next(c for k, c in sections if k == 4)
    magic, layout = struct.unpack_from(">II", data, header_at)
    check(magic == m.H["GAMEPAD_STUB_MAGIC"] and layout == m.H["GAMEPAD_STUB_LAYOUT"],
          "%s: data offset %d holds the magic and layout %d" % (what, header_at, layout))
    reach = relocated_bytes(loader)
    check(reach <= header_at, "%s: relocations end at %d, before the header" % (what, reach))
    shift = m.H["GAMEPAD_STUB_LAYOUT_SHIFT"]
    lis = [w & 0xffff for w in struct.unpack(">%dI" % (len(code) // 4), code) if w >> 16 == 0x3980]
    check(lis and all(v >> shift == m.H["GAMEPAD_STUB_LAYOUT"] for v in lis),
          "%s: all %d stubs put layout %d in r12" % (what, len(lis), m.H["GAMEPAD_STUB_LAYOUT"]))
    return lis


def main():
    with tempfile.TemporaryDirectory() as tmp:
        cc = compiler_constants(tmp)
        bad = [n for n in m.H if cc[n] != m.H[n]]
        check(not bad, "mkdriver.py reads gamepad.h's %d constants as the compiler does%s"
              % (len(m.H), (": not " + ", ".join(bad)) if bad else ""))
        out = subprocess.run([sys.executable, os.path.join(TOOLS, "mkdriver.py"), tmp],
                             capture_output=True, text=True)
        check(out.returncode == 0, "mkdriver.py runs: import lists and the layout's fingerprint check out"
              + ("" if out.returncode == 0 else "\n" + out.stderr.strip()))
        if out.returncode:
            return
        calls = check_stub(os.path.join(tmp, "SheepRazor Gamepad.bin"), m.H["GAMEPAD_DATA_STUB_HEADER"], "driver")
        mask = (1 << m.H["GAMEPAD_STUB_LAYOUT_SHIFT"]) - 1
        check([v & mask for v in calls] == list(range(m.H["GAMEPAD_CALL_COUNT"])), "driver: calls 0 to %d in order"
              % (m.H["GAMEPAD_CALL_COUNT"] - 1))
        calls = check_stub(os.path.join(tmp, "Gamepad Probe.bin"), m.H["GAMEPAD_PROBE_STUB_HEADER"], "probe")
        check([v & mask for v in calls] == [m.H["GAMEPAD_PROBE_MAIN"]], "probe: one stub, the main routine")


main()
print("%d failed" % failures)
sys.exit(1 if failures else 0)
