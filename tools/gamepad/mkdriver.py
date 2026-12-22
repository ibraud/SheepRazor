#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make the InputSprocket driver that shows the host's game controllers to
the guest, and a small application that tests it.

    mkdriver.py [OUTDIR]

writes into OUTDIR (default: here)

  "SheepRazor Gamepad.bin"  the driver: a file of type 'shlb', creator
                            'insp', which InputSprocket finds in the
                            Extensions folder and loads. Its code fragment,
                            "SheepRazor Gamepad", exports the four
                            ISpDriver_ routines and imports what it needs
                            from InputSprocketLib.
  "Gamepad Probe.bin"       a test application. Opened by hand, it lists
                            InputSprocket's devices and shows the host
                            controllers' sticks, triggers and buttons live
                            in a window, until a key or File > Quit. With
                            GAMEPAD_PROBE=test in the emulator's
                            environment it instead runs InputSprocket as a
                            game would, with a virtual controller, writes
                            what it sees to GAMEPAD_LOG and quits; put it
                            in Startup Items for that.

Both hold only stubs: each puts its layout and number in r12 and jumps to
the address the emulator keeps at XLM_GAMEPAD_ENTRY. The driver itself is
SheepRazor/src/gamepad/gamepad.cpp. The numbers and the data layout come
from SheepRazor/src/include/gamepad_stub.h, read here; the import lists here are
checked against its ISP_ list and against gamepad_probe.cpp's P_ list. The
emulator refuses stubs of another layout (gamepad_stub.h says how). Without the
emulator's entry (the "gamepad" pref off) the driver fails to load and the
probe quits at once.

Both are MacBinary II files. Put them into a disk image with
    hcopy -m "SheepRazor Gamepad.bin" ":System Folder:Extensions:"
    hcopy -m "Gamepad Probe.bin" ":"
(or ":System Folder:Startup Items:" for the scripted test).
"""

import calendar
import hashlib
import os
import re
import struct
import sys
import time

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "SheepRazor", "src")


def read_source(*path):
    with open(os.path.join(SRC, *path), encoding="utf-8") as f:
        text = f.read()
    return re.sub(r"//[^\n]*", "", re.sub(r"/\*.*?\*/", "", text, flags=re.S))


def c_enums(text, having=None):
    """The anonymous enums of C source without comments, or only those that
    name having: a list of [(name, value)] each, and a dictionary of all the
    names."""
    enums, names = [], {}
    for body in re.findall(r"\benum\s*\{([^}]*)\}", text):
        if having and having not in re.findall(r"\w+", body):
            continue
        members, value = [], 0
        for item in body.split(","):
            name, _, expr = (s.strip() for s in item.partition("="))
            if not name:
                continue
            if expr:
                value = eval(expr, {"__builtins__": {}}, dict(names))     # C's + - * ( ) and numbers
            names[name] = value
            members.append((name, value))
            value += 1
        enums.append(members)
    return enums, names


def enum_with(enums, name):
    return next(e for e in enums if any(n == name for n, _ in e))


HEADER_ENUMS, H = c_enums(read_source("include", "gamepad_stub.h"))
XLM_GAMEPAD_ENTRY = int(re.search(r"#define\s+XLM_GAMEPAD_ENTRY\s+(\w+)",
                                  read_source("include", "xlowmem.h")).group(1), 0)
STUB_MAGIC = H["GAMEPAD_STUB_MAGIC"]
STUB_LAYOUT = H["GAMEPAD_STUB_LAYOUT"]

# The fingerprint of each layout's stubs. The emulator tells layouts apart by
# GAMEPAD_STUB_LAYOUT alone, so any change to the stubs below must come with
# a new number there and its fingerprint here.
LAYOUT_FINGERPRINTS = {
    1: "ef7a2f22925b8fcb",
}


def r12(call):
    """What a stub puts in r12: its layout and its number"""
    v = (STUB_LAYOUT << H["GAMEPAD_STUB_LAYOUT_SHIFT"]) | call
    assert call < 1 << H["GAMEPAD_STUB_LAYOUT_SHIFT"] and v < 0x8000     # for li
    return v


def same_name(symbol, constant):
    # ISpDevice_GetDefinition and ISP_DEVICE_GET_DEFINITION
    return symbol.decode().replace("_", "").upper() == constant.replace("_", "")


# The driver
CALL_INIT = H["GAMEPAD_INIT"]
CALL_TERM = H["GAMEPAD_TERM"]
CALL_COUNT = H["GAMEPAD_CALL_COUNT"]
DRIVER_EXPORTS = [                        # call, name
    (H["GAMEPAD_CHECK_CONFIGURATION"], b"ISpDriver_CheckConfiguration"),
    (H["GAMEPAD_FIND_AND_LOAD_DEVICES"], b"ISpDriver_FindAndLoadDevices"),
    (H["GAMEPAD_DISPOSE_DEVICES"], b"ISpDriver_DisposeDevices"),
    (H["GAMEPAD_TICKLE"], b"ISpDriver_Tickle"),
]
DRIVER_IMPORTS = [(b"InputSprocketLib", [
    b"ISpDevice_New", b"ISpDevice_Dispose", b"ISpElement_New", b"ISpElement_Dispose",
    b"ISpElement_PushSimpleData", b"ISpElement_PushComplexData", b"ISpUptime", b"ISpGetVersion",
    b"ISpDevice_GetDefinition", b"ISpElement_GetInfo", b"ISpDevice_IsActive", b"ISpDevice_GetElementList",
])]
DATA_INIT_TVECT = H["GAMEPAD_DATA_INIT_TVECT"]
DATA_TERM_TVECT = H["GAMEPAD_DATA_TERM_TVECT"]
DATA_IMPORTS = H["GAMEPAD_DATA_IMPORTS"]
DATA_TVECTS = H["GAMEPAD_DATA_TVECTS"]
DATA_STUB_HEADER = H["GAMEPAD_DATA_STUB_HEADER"]
DATA_SCRATCH = H["GAMEPAD_DATA_SCRATCH"]
DATA_SIZE = H["GAMEPAD_DATA_SIZE"]

# The probe
PROBE_MAIN = H["GAMEPAD_PROBE_MAIN"]
PROBE_IMPORTS = [
    (b"InterfaceLib", [b"InitGraf", b"InitFonts", b"InitWindows", b"InitMenus", b"TEInit",
                       b"InitDialogs", b"InitCursor", b"Delay", b"ExitToShell",
                       b"NewCWindow", b"DisposeWindow", b"SetPort", b"TextFont", b"TextSize",
                       b"MoveTo", b"DrawString", b"EraseRect", b"WaitNextEvent", b"BeginUpdate",
                       b"EndUpdate", b"FindWindow", b"DragWindow", b"TrackGoAway", b"NewMenu",
                       b"AppendMenu", b"InsertMenu", b"DrawMenuBar", b"MenuSelect", b"HiliteMenu"]),
    (b"InputSprocketLib", [b"ISpGetVersion", b"ISpStartup", b"ISpShutdown", b"ISpDevices_Extract",
                           b"ISpDevice_GetDefinition", b"ISpDevice_GetElementList",
                           b"ISpElementList_Extract", b"ISpElement_GetInfo",
                           b"ISpElement_NewVirtualFromNeeds", b"ISpElement_DisposeVirtual", b"ISpInit",
                           b"ISpStop", b"ISpElement_GetSimpleState", b"ISpTickle",
                           b"ISpDevices_ActivateClass"]),
]
PROBE_LIST = [n for n, _ in c_enums(read_source("gamepad", "gamepad_probe.cpp"), "P_IMPORT_COUNT")[0][0]]
PROBE_EXIT_TO_SHELL = PROBE_LIST.index("P_EXIT_TO_SHELL")   # Its place among the imports
PROBE_IMPORT_COUNT = H["GAMEPAD_PROBE_IMPORT_COUNT"]
PROBE_DATA_MAIN_TVECT = H["GAMEPAD_PROBE_MAIN_TVECT"]
PROBE_DATA_IMPORTS = H["GAMEPAD_PROBE_IMPORTS"]
PROBE_DATA_STUB_HEADER = H["GAMEPAD_PROBE_STUB_HEADER"]
PROBE_DATA_QD = H["GAMEPAD_PROBE_QD"]     # QuickDraw's globals, kept by the emulator
PROBE_DATA_SIZE = H["GAMEPAD_PROBE_DATA_SIZE"]


def check_imports():
    """The import lists here against gamepad_stub.h's ISP_ list and gamepad_probe.cpp's P_ list"""
    driver = [s for _, names in DRIVER_IMPORTS for s in names]
    isp = [n for n, _ in enum_with(HEADER_ENUMS, "ISP_DEVICE_NEW")]
    assert len(driver) == len(isp) == H["GAMEPAD_IMPORT_COUNT"], "the driver's imports"
    for s, n in zip(driver, isp):
        assert same_name(s, n), "driver import %s is %s in gamepad_stub.h" % (s.decode(), n)
    probe = [s for _, names in PROBE_IMPORTS for s in names]
    assert PROBE_LIST[-1] == "P_IMPORT_COUNT"
    assert len(probe) == len(PROBE_LIST) - 1 == PROBE_IMPORT_COUNT, "the probe's imports"
    for s, n in zip(probe, PROBE_LIST):
        assert same_name(s, n[2:]), "probe import %s is %s in gamepad_probe.cpp" % (s.decode(), n)


def pad(b, n):
    return b + bytes(-len(b) % n)


def hash_word(name):
    # PEFComputeHashWord from the PEF documentation
    h = 0
    for c in name:
        h = ((h << 1) - (h >> 16)) ^ c
        h = (h + 0x80000000) % 0x100000000 - 0x80000000     # keep it a signed 32-bit value
    return (len(name) << 16) | ((h ^ (h >> 16)) & 0xffff)


def hash_index(word, power):
    return (word ^ (word >> power)) & ((1 << power) - 1)


def branch(frm, to):
    return 0x48000000 | ((to - frm) & 0x03fffffc)


def tvect_relocs(n):
    out = b""
    while n:
        run = min(n, 512)
        out += struct.pack(">H", 0x4600 | (run - 1))     # TVECTs: code address, data address
        n -= run
    return out


def container(code, data, data_total, relocs, imports, exports, main=-1, init=-1, term=-1):
    """A PEF container: code (section 0), data (section 1), loader.
    imports: [(library, [symbol, ...])], in the order of the data section's
    import words. exports: [(name, data offset of a TVECT)]. main, init and
    term: data offsets of TVECTs, or -1."""
    strings = b""
    libs, syms = b"", b""
    first = 0
    for lib, names in imports:
        off = len(strings); strings += lib + b"\0"
        libs += struct.pack(">5I2BH", off, 0, 0, len(names), first, 0, 0, 0)
        for n in names:
            syms += struct.pack(">I", (2 << 24) | len(strings))     # class 2: a TVECT
            strings += n + b"\0"
        first += len(names)

    power = max(1, (len(exports) // 2).bit_length() - 1) if exports else 0
    keyed = sorted(exports, key=lambda e: hash_index(hash_word(e[0]), power))
    keys, esyms = b"", b""
    for name, value in keyed:
        off = len(strings); strings += name
        keys += struct.pack(">I", hash_word(name))
        esyms += struct.pack(">IIh", (2 << 24) | off, value, 1)
    slots = [hash_index(hash_word(e[0]), power) for e in keyed]
    table = b""
    for s in range(1 << power):
        count = slots.count(s)
        table += struct.pack(">I", (count << 18) | (slots.index(s) if count else 0))

    reloc_hdr = struct.pack(">2H2I", 1, 0, len(relocs) // 2, 0)     # all in section 1
    reloc_off = 56 + len(libs) + len(syms) + len(reloc_hdr)
    strings_off = reloc_off + len(pad(relocs, 4))
    hash_off = strings_off + len(pad(strings, 4))

    def where(at):
        return (1, at) if at >= 0 else (-1, 0)
    header = struct.pack(">iIiIiI8I", *where(main), *where(init), *where(term),
                         len(imports), first, 1, reloc_off, strings_off, hash_off, power, len(keyed))
    loader = header + libs + syms + reloc_hdr + pad(relocs, 4) + pad(strings, 4) + table + keys + esyms

    sections = [
        # kind, sharing, total, unpacked, contents
        (0, 4, len(code), len(code), code),          # code, shared
        (1, 1, data_total, len(data), data),         # data, one copy per connection; zeros past the end
        (4, 4, 0, 0, loader),
    ]
    offset = 40 + 28 * len(sections)
    heads, body = b"", b""
    for kind, share, total, unpacked, content in sections:
        body = pad(body, 16)
        heads += struct.pack(">iIIIII4B", -1, 0, total, unpacked, len(content),
                             offset + len(body), kind, share, 4, 0)
        body += content
    return struct.pack(">4s4s4s5I2HI", b"Joy!", b"peff", b"pwpc", 1,
                       0, 0, 0, 0, len(sections), 2, 0) + heads + body


CHECK = [
    0x81600000 | XLM_GAMEPAD_ENTRY,   # check: lwz r11,XLM_GAMEPAD_ENTRY(0)
    0x280b0000,                       #        cmplwi r11,0
    0x4182000c,                       #        beq fail
    0x7d6903a6,                       #        mtctr r11
    0x4e800420,                       #        bctr   (the emulator returns to our caller)
    0x3860ffff,                       # fail:  li r3,-1
    0x4e800020,                       #        blr
]


def driver():
    stubs = 4 * len(CHECK)
    code = list(CHECK)
    for i in range(CALL_COUNT):                          # stub i: li r12,r12(i); b check
        code += [0x39800000 | r12(i), branch(stubs + 8 * i + 4, 0)]
    code = struct.pack(">%dI" % len(code), *code)

    # Data: TVECTs of init and term, the imports, a TVECT per call from 2 on,
    # then the stub header. The loader relocates all but the header.
    assert (DATA_INIT_TVECT, DATA_TERM_TVECT, DATA_IMPORTS) == (0, 8, 16)
    data = struct.pack(">4I", stubs + 8 * CALL_INIT, 0, stubs + 8 * CALL_TERM, 0)
    data += bytes(4 * len(DRIVER_IMPORTS[0][1]))
    assert len(data) == DATA_TVECTS
    for call in range(2, CALL_COUNT):
        data += struct.pack(">2I", stubs + 8 * call, 0)
    assert len(data) == DATA_STUB_HEADER
    data += struct.pack(">2I", STUB_MAGIC, STUB_LAYOUT)
    assert len(data) == DATA_SCRATCH
    relocs = (tvect_relocs(2) + struct.pack(">H", 0x4a00 | (len(DRIVER_IMPORTS[0][1]) - 1)) +
              tvect_relocs(CALL_COUNT - 2))
    exports = [(name, DATA_TVECTS + 8 * (call - 2)) for call, name in DRIVER_EXPORTS]
    return container(code, data, DATA_SIZE, relocs, DRIVER_IMPORTS, exports,
                     init=DATA_INIT_TVECT, term=DATA_TERM_TVECT)


def probe():
    exit_import = PROBE_DATA_IMPORTS + 4 * PROBE_EXIT_TO_SHELL
    assert PROBE_IMPORTS[0][1][PROBE_EXIT_TO_SHELL] == b"ExitToShell"
    code = struct.pack(">11I",
        0x39800000 | r12(PROBE_MAIN),     # main: li r12,r12(PROBE_MAIN)
        0x81600000 | XLM_GAMEPAD_ENTRY,   #       lwz r11,XLM_GAMEPAD_ENTRY(0)
        0x280b0000,                       #       cmplwi r11,0
        0x4182000c,                       #       beq quit
        0x7d6903a6,                       #       mtctr r11
        0x4e800421,                       #       bctrl  (the emulator runs the probe and returns here)
        0x81820000 | exit_import,         # quit: lwz r12,ExitToShell(r2)
        0x800c0000,                       #       lwz r0,0(r12)
        0x804c0004,                       #       lwz r2,4(r12)
        0x7c0903a6,                       #       mtctr r0
        0x4e800420)                       #       bctr   (no return)

    # Data: the main TVECT, the imports, then the stub header. The loader
    # relocates all but the header.
    assert (PROBE_DATA_MAIN_TVECT, PROBE_DATA_IMPORTS) == (0, 8)
    data = struct.pack(">2I", 0, 0) + bytes(4 * PROBE_IMPORT_COUNT)
    assert len(data) == PROBE_DATA_STUB_HEADER and PROBE_DATA_STUB_HEADER + 8 <= PROBE_DATA_QD
    data += struct.pack(">2I", STUB_MAGIC, STUB_LAYOUT)
    relocs = tvect_relocs(1) + struct.pack(">H", 0x4a00 | (PROBE_IMPORT_COUNT - 1))
    return container(code, data, PROBE_DATA_SIZE, relocs, PROBE_IMPORTS, [], main=PROBE_DATA_MAIN_TVECT)


def fingerprint(fragments):
    return hashlib.sha256(b"".join(fragments)).hexdigest()[:16]


def cfrg(name, usage):
    # architecture, reserved, update level, current and oldest compatible
    # versions, two usage words, usage (0 library, 1 application), where
    # (data fork), offset and length (0: the whole fork), two where words,
    # extension count, member size, name
    head = struct.pack(">4sHBBIIIHBBIIIHH", b"pwpc", 0, 0, 0, 0, 0, 0, 0, usage, 1, 0, 0, 0, 0, 0)
    size = len(pad(head + bytes(2) + bytes([len(name)]) + name, 4))
    member = pad(head + struct.pack(">H", size) + bytes([len(name)]) + name, 4)
    return struct.pack(">8I", 0, 0, 1, 0, 0, 0, 0, 1) + member


def resource_fork(resources):
    """resources: [(type, id, bytes)], at most one of each type."""
    data = b""
    type_list = struct.pack(">H", len(resources) - 1)
    ref_list = b""
    for i, (rtype, rid, body) in enumerate(resources):
        type_list += struct.pack(">4sHH", rtype, 0, 2 + 8 * len(resources) + 12 * i)
        ref_list += struct.pack(">hHI", rid, 0xffff, len(data)) + bytes(4)
        data += struct.pack(">I", len(body)) + body
    map_len = 28 + len(type_list) + len(ref_list)
    head = struct.pack(">4I", 256, 256 + len(data), len(data), map_len)
    rmap = head + bytes(8) + struct.pack(">2H", 28, map_len) + type_list + ref_list
    return head + bytes(240) + data + rmap


def crc16(b):
    crc = 0
    for byte in b:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021 if crc & 0x8000 else crc << 1) & 0xffff
    return crc


def macbinary(name, ftype, creator, data, rsrc):
    stamp = calendar.timegm(time.localtime()) + 2082844800     # local seconds since 1904
    h = bytearray(128)
    h[1] = len(name); h[2:2 + len(name)] = name
    h[65:69] = ftype; h[69:73] = creator
    struct.pack_into(">II", h, 83, len(data), len(rsrc))
    struct.pack_into(">II", h, 91, stamp & 0xffffffff, stamp & 0xffffffff)
    h[122] = 129; h[123] = 129
    struct.pack_into(">H", h, 124, crc16(bytes(h[:124])))
    return bytes(h) + pad(data, 128) + pad(rsrc, 128)


if __name__ == "__main__":
    outdir = sys.argv[1] if len(sys.argv) > 1 else "."
    check_imports()
    drv, prb = driver(), probe()
    fp = fingerprint([drv, prb])
    if LAYOUT_FINGERPRINTS.get(STUB_LAYOUT) != fp:
        sys.exit("mkdriver.py: the stubs of layout %d have fingerprint %s, not %s. If they changed, give "
                 "GAMEPAD_STUB_LAYOUT in gamepad_stub.h a new number and record this fingerprint for it in "
                 "LAYOUT_FINGERPRINTS." % (STUB_LAYOUT, fp, LAYOUT_FINGERPRINTS.get(STUB_LAYOUT)))
    files = [
        ("SheepRazor Gamepad", b"shlb", b"insp", drv,
         [(b"cfrg", 0, cfrg(b"SheepRazor Gamepad", 0))]),
        ("Gamepad Probe", b"APPL", b"SRpb", prb,
         [(b"SIZE", -1, struct.pack(">HII", 0x0080, 6 << 20, 4 << 20)),   # 32-bit clean; ISp and its drivers load into it
          (b"cfrg", 0, cfrg(b"Gamepad Probe", 1))]),
    ]
    for name, ftype, creator, data, resources in files:
        path = os.path.join(outdir, name + ".bin")
        with open(path, "wb") as f:
            f.write(macbinary(name.encode("mac_roman"), ftype, creator, data, resource_fork(resources)))
        sys.stdout.write("wrote %s\n" % path)
    sys.stdout.write("stub layout %d, fingerprint %s\n" % (STUB_LAYOUT, fp))
