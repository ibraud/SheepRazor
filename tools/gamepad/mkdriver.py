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
SheepRazor/src/gamepad/gamepad.cpp, and the probe gamepad_probe.cpp beside
it. The numbers and the data layout come from
SheepRazor/src/include/gamepad_stub.h, read here; the import lists here are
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

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "..", "..", "SheepRazor", "src")
sys.path.insert(0, os.path.join(HERE, "..", "common"))
import macfile     # noqa: E402  (PEF container, resource fork, MacBinary)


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


def branch(frm, to):
    return 0x48000000 | ((to - frm) & 0x03fffffc)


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
    relocs = (macfile.tvect_relocs(2) + macfile.import_relocs(len(DRIVER_IMPORTS[0][1])) +
              macfile.tvect_relocs(CALL_COUNT - 2))
    exports = [(name, DATA_TVECTS + 8 * (call - 2)) for call, name in DRIVER_EXPORTS]
    return macfile.container(code, data, DATA_SIZE, relocs, DRIVER_IMPORTS, exports,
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
    relocs = macfile.tvect_relocs(1) + macfile.import_relocs(PROBE_IMPORT_COUNT)
    return macfile.container(code, data, PROBE_DATA_SIZE, relocs, PROBE_IMPORTS, [], main=PROBE_DATA_MAIN_TVECT)


def fingerprint(fragments):
    return hashlib.sha256(b"".join(fragments)).hexdigest()[:16]


def stamp_now():
    """The local time, in seconds since 1904, for the files' dates"""
    return calendar.timegm(time.localtime()) + macfile.MAC_EPOCH


def check_fingerprint(fragments):
    """Stops if the stubs changed while GAMEPAD_STUB_LAYOUT stayed the same"""
    fp = fingerprint(fragments)
    if LAYOUT_FINGERPRINTS.get(STUB_LAYOUT) != fp:
        sys.exit("mkdriver.py: the stubs of layout %d have fingerprint %s, not %s. If they changed, give "
                 "GAMEPAD_STUB_LAYOUT in gamepad_stub.h a new number and record this fingerprint for it in "
                 "LAYOUT_FINGERPRINTS." % (STUB_LAYOUT, fp, LAYOUT_FINGERPRINTS.get(STUB_LAYOUT)))
    return fp


def files(stamp):
    """The two MacBinary files, [(file name, bytes)], and the stubs' fingerprint"""
    check_imports()
    drv, prb = driver(), probe()
    fp = check_fingerprint([drv, prb])
    forks = [
        ("SheepRazor Gamepad", b"shlb", b"insp", drv,
         [(b"cfrg", 0, macfile.cfrg(b"SheepRazor Gamepad", macfile.CFRG_LIBRARY))]),
        ("Gamepad Probe", b"APPL", b"SRpb", prb,
         [(b"SIZE", -1, macfile.size_resource(0x0080, 6 << 20, 4 << 20)),   # 32-bit clean; ISp and its drivers load into it
          (b"cfrg", 0, macfile.cfrg(b"Gamepad Probe", macfile.CFRG_APPLICATION))]),
    ]
    out = [(name + ".bin", macfile.macbinary(name.encode("mac_roman"), ftype, creator, data,
                                             macfile.resource_fork(resources), stamp))
           for name, ftype, creator, data, resources in forks]
    return out, fp


def main(argv):
    outdir = argv[1] if len(argv) > 1 else "."
    made, fp = files(stamp_now())
    for name, content in made:
        path = os.path.join(outdir, name)
        with open(path, "wb") as f:
            f.write(content)
        sys.stdout.write("wrote %s\n" % path)
    sys.stdout.write("stub layout %d, fingerprint %s\n" % (STUB_LAYOUT, fp))


if __name__ == "__main__":
    main(sys.argv)
