#!/usr/bin/env python3
"""Compile the RAVE engine's shaders for every kind of GPU.

Reads shaders/rave.vert.hlsl and shaders/rave.frag.hlsl and writes
SheepShaver/src/rave/rave_shaders.h, which is checked in, so building
the emulator needs none of the tools used here.

  SPIR-V (Vulkan)        glslangValidator, or dxc when --dxc is given
  Metal source           spirv-cross, from the SPIR-V
  DXIL (Direct3D 12)     dxc, only when --dxc is given

    tools/rave/mkshaders.py [--dxc /path/to/dxc]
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


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dxc", help="DirectX shader compiler, for DXIL (and then also for the SPIR-V)")
    args = ap.parse_args()

    parts = []
    with tempfile.TemporaryDirectory() as tmp:
        for stage, short, profile in STAGES:
            src = os.path.join(HERE, "shaders", "rave.%s.hlsl" % short)
            spv = os.path.join(tmp, short + ".spv")
            msl = os.path.join(tmp, short + ".metal")
            if args.dxc:
                run(args.dxc, "-spirv", "-T", profile, "-E", "main", "-Fo", spv, src)
            else:
                run("glslangValidator", "-D", "-V", "-S", short, "-e", "main", "-o", spv, src)
            run("spirv-cross", spv, "--msl", "--output", msl)
            parts.append(c_bytes("%s_spirv" % stage, open(spv, "rb").read()))
            parts.append(c_string("%s_msl" % stage, open(msl).read()))
            if args.dxc:
                dxil = os.path.join(tmp, short + ".dxil")
                run(args.dxc, "-T", profile, "-E", "main", "-Fo", dxil, src)
                parts.append(c_bytes("%s_dxil" % stage, open(dxil, "rb").read()))

    with open(OUT, "w") as f:
        f.write("// Made by tools/rave/mkshaders.py from tools/rave/shaders/*.hlsl. Do not edit.\n\n")
        f.write("#define RAVE_SHADERS_HAVE_DXIL %d\n\n" % (1 if args.dxc else 0))
        f.write("\n".join(parts))
    print("wrote", os.path.normpath(OUT))


if __name__ == "__main__":
    main()
