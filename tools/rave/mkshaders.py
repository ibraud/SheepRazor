#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Compile the RAVE engine's shaders for every kind of GPU.

Reads shaders/rave.vert.hlsl and shaders/rave.frag.hlsl and writes
SheepShaver/src/rave/rave_shaders.h, which is checked in, so building
the emulator needs none of the tools used here.

  SPIR-V (Vulkan)        glslangValidator
  Metal source           spirv-cross, from the SPIR-V
  DXIL (Direct3D 12)     dxc, only when --dxc is given; without it the
                         DXIL already in the header is kept

    tools/rave/mkshaders.py [--dxc /path/to/dxc]

dxc must be one that signs its output (Microsoft's Windows build, which
has dxil.dll beside it); Direct3D refuses unsigned DXIL.
"""

import argparse
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "..", "SheepShaver", "src", "rave", "rave_shaders.h")
STAGES = (("vertex", "vert", "vs_6_0"), ("fragment", "frag", "ps_6_0"))


def run(*cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit("%s failed:\n%s%s" % (cmd[0], r.stdout, r.stderr))


def c_bytes(name, data):
    lines = ["const unsigned char %s[] = {" % name]
    for i in range(0, len(data), 16):
        lines.append("\t" + " ".join("0x%02x," % b for b in data[i:i + 16]))
    lines.append("};")
    return "\n".join(lines) + "\n"


def c_string(name, text):
    lines = ["const char %s[] =" % name]
    for line in text.split("\n"):
        if line.strip():
            lines.append('\t"%s\\n"' % line.replace("\\", "\\\\").replace('"', '\\"'))
    return "\n".join(lines) + ";\n"


def old_dxil(stage):
    """The DXIL array for a stage as the header has it now, or nothing"""
    try:
        text = open(OUT).read()
    except OSError:
        return ""
    start = text.find("const unsigned char %s_dxil[] = {" % stage)
    if start < 0:
        return ""
    return text[start:text.index("};", start) + 2] + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dxc", help="DirectX shader compiler, for DXIL")
    args = ap.parse_args()

    parts = []
    with tempfile.TemporaryDirectory() as tmp:
        for stage, short, profile in STAGES:
            src = os.path.join(HERE, "shaders", "rave.%s.hlsl" % short)
            spv = os.path.join(tmp, short + ".spv")
            msl = os.path.join(tmp, short + ".metal")
            run("glslangValidator", "-D", "-V", "-S", short, "-e", "main", "-o", spv, src)
            run("spirv-cross", spv, "--msl", "--output", msl)
            parts.append(c_bytes("%s_spirv" % stage, open(spv, "rb").read()))
            parts.append(c_string("%s_msl" % stage, open(msl).read()))
            if args.dxc:
                dxil = os.path.join(tmp, short + ".dxil")
                run(args.dxc, "-T", profile, "-E", "main", "-Fo", dxil, src)
                parts.append(c_bytes("%s_dxil" % stage, open(dxil, "rb").read()))
            else:
                parts.append(old_dxil(stage))

    with open(OUT, "w") as f:
        f.write("// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.\n")
        f.write("// Made by tools/rave/mkshaders.py from tools/rave/shaders/*.hlsl. Do not edit.\n\n")
        f.write("#define RAVE_SHADERS_HAVE_DXIL %d\n\n" % (1 if "_dxil[]" in "".join(parts) else 0))
        f.write("\n".join(parts))
    print("wrote", os.path.normpath(OUT))
    if not args.dxc:
        print("DXIL was not compiled: what the header had is kept. If a shader changed, run again with --dxc.")


if __name__ == "__main__":
    main()
