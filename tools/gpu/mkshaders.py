#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Compile the GPU module's shaders (RAVE's and OpenGL's) for every kind of GPU.

Reads shaders/rave.vert.hlsl and shaders/rave.frag.hlsl and writes
SheepRazor/src/gpu/gpu_shaders.h, which is checked in, so building
the emulator needs none of the tools used here.

  SPIR-V (Vulkan)        glslangValidator
  Metal source           spirv-cross, from the SPIR-V
  DXIL (Direct3D 12)     dxc, only when --dxc is given; without it the
                         DXIL already in the header is kept

    tools/gpu/mkshaders.py [--dxc /path/to/dxc]

dxc must be one that signs its output (Microsoft's Windows build, which
has dxil.dll beside it); Direct3D refuses unsigned DXIL.

The header also says, in RAVE_SHADERS_DXIL_RQ, whether its DXIL reads the
vertex's rq: 1 once dxc has compiled it from these sources, which do.
Until then the DXIL is older, and gpu_sdl.cpp leaves rq out of what it
declares to Direct3D.

RAVE_SHADERS_DXIL_UNITS says the same of texture unit 1: 1 once dxc has
compiled DXIL with its second sampler and attributes. Until then Direct3D
gets the one-unit layout the old DXIL reads, and gpu_sdl.cpp draws only
unit 0 there.

RAVE_SHADERS_DXIL_MORE says the same of all that came after: the 3D
samplers and the second vertex buffer (gpu_draw.h's VertexMore), the copy
of the target that logic ops read, the picture over the pixels, sampling
by hand and the coverage inputs (gpu_draw.h's Cover). Until it is 1,
Direct3D draws none of 3D textures, the secondary colour, logic ops that
read the target, antialiased shapes, GL_CLAMP's border and textured
pixel rectangles.

fragment_volume is the fragment shader compiled with VOLUME_BY_HAND: it
also samples 3D textures by hand, for their borders. It is a shader of
its own because some drivers take long over it (Mesa's for the Raspberry
Pi, a second a pipeline): only draws that need it pay.
RAVE_SHADERS_DXIL_VOLUME is 1 once dxc has compiled it; until then
Direct3D draws a 3D texture's GL_CLAMP as GL_CLAMP_TO_EDGE.

fragment_combine is the fragment shader compiled with COMBINERS, for the
draws whose texture units are combiners (gpu_draw.h's Combine). Every
other draw uses the first, which is the smaller.
RAVE_SHADERS_DXIL_COMBINE is 1 once dxc has compiled it: until then
Direct3D draws OpenGL's GL_COMBINE as GL_MODULATE, and the combine
extensions are not named.

fragment_combine_volume has both macros, for a combiner draw with a 3D
texture sampled by hand; Direct3D has it when it has both of the others.

fragment_lean is the fragment shader compiled with LEAN: without the
picture over the pixels, sampling by hand, 3D textures, the colour sum,
coverage and logic ops, for the draws that need none of them, which are
most. It gives those draws the same colours at a fraction of the cost a
pixel. RAVE_SHADERS_DXIL_LEAN is 1 once dxc has compiled it: until then
Direct3D draws them with the first shader.

fragment_sampled and fragment_combine_sampled are the first shader and
fragment_combine compiled with SAMPLERS_ONLY: without sampling by hand,
for the draws that need the rest but sample no unit by hand.
RAVE_SHADERS_DXIL_SAMPLED is 1 once dxc has compiled them: until then
Direct3D draws those with the first shader and fragment_combine.
"""

import argparse
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "..", "SheepRazor", "src", "gpu", "gpu_shaders.h")
# The array names' start, the source's and glslang's name for the stage, dxc's
# profile, and the macros the source is compiled with
STAGES = (("vertex", "vert", "vs_6_0", ()), ("fragment", "frag", "ps_6_0", ()),
          ("fragment_volume", "frag", "ps_6_0", ("VOLUME_BY_HAND",)),
          ("fragment_combine", "frag", "ps_6_0", ("COMBINERS",)),
          ("fragment_combine_volume", "frag", "ps_6_0", ("COMBINERS", "VOLUME_BY_HAND")),
          ("fragment_lean", "frag", "ps_6_0", ("LEAN",)),
          ("fragment_sampled", "frag", "ps_6_0", ("SAMPLERS_ONLY",)),
          ("fragment_combine_sampled", "frag", "ps_6_0", ("COMBINERS", "SAMPLERS_ONLY")))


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


def old_define(name):
    """A #define of the header as it has it now; 0 if it has none"""
    try:
        text = open(OUT).read()
    except OSError:
        return 0
    key = "#define %s " % name
    start = text.find(key)
    return int(text[start + len(key):].split()[0]) if start >= 0 else 0


def old_dxil_rq():
    """RAVE_SHADERS_DXIL_RQ as the header has it now; 0 if it has none"""
    return old_define("RAVE_SHADERS_DXIL_RQ")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dxc", help="DirectX shader compiler, for DXIL")
    args = ap.parse_args()

    parts = []
    dxil_rq = 1 if args.dxc else old_dxil_rq()
    dxil_units = 1 if args.dxc else old_define("RAVE_SHADERS_DXIL_UNITS")
    dxil_more = 1 if args.dxc else old_define("RAVE_SHADERS_DXIL_MORE")
    dxil_volume = 1 if args.dxc else old_define("RAVE_SHADERS_DXIL_VOLUME")
    dxil_combine = 1 if args.dxc else old_define("RAVE_SHADERS_DXIL_COMBINE")
    dxil_lean = 1 if args.dxc else old_define("RAVE_SHADERS_DXIL_LEAN")
    dxil_sampled = 1 if args.dxc else old_define("RAVE_SHADERS_DXIL_SAMPLED")
    with tempfile.TemporaryDirectory() as tmp:
        for stage, short, profile, macros in STAGES:
            src = os.path.join(HERE, "shaders", "rave.%s.hlsl" % short)
            spv = os.path.join(tmp, stage + ".spv")
            msl = os.path.join(tmp, stage + ".metal")
            run("glslangValidator", "-D", *["-D" + m for m in macros], "-V", "-S", short, "-e", "main", "-o", spv, src)
            # Textures and samplers at the numbers their registers give them, which is
            # where gpu_sdl.cpp binds them; without the option they come in order of use
            run("spirv-cross", spv, "--msl", "--msl-decoration-binding", "--output", msl)
            parts.append(c_bytes("%s_spirv" % stage, open(spv, "rb").read()))
            parts.append(c_string("%s_msl" % stage, open(msl).read()))
            if args.dxc:
                dxil = os.path.join(tmp, stage + ".dxil")
                defines = [x for m in macros for x in ("-D", m)]
                run(args.dxc, "-T", profile, "-E", "main", "-Fo", dxil, *defines, src)
                parts.append(c_bytes("%s_dxil" % stage, open(dxil, "rb").read()))
            else:
                parts.append(old_dxil(stage))

    with open(OUT, "w") as f:
        f.write("// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.\n")
        # The line names where this script and the sources were until 2026-12-22 (now tools/gpu):
        # it is kept so that the checked-in header, DXIL included, stays byte for byte the same.
        f.write("// Made by tools/gpu/mkshaders.py from tools/gpu/shaders/*.hlsl. Do not edit.\n\n")
        have_dxil = "_dxil[]" in "".join(parts)
        f.write("#define RAVE_SHADERS_HAVE_DXIL %d\n" % (1 if have_dxil else 0))
        f.write("#define RAVE_SHADERS_DXIL_RQ %d\n" % (dxil_rq if have_dxil else 0))
        f.write("#define RAVE_SHADERS_DXIL_UNITS %d\n" % (dxil_units if have_dxil else 0))
        f.write("#define RAVE_SHADERS_DXIL_MORE %d\n" % (dxil_more if have_dxil else 0))
        f.write("#define RAVE_SHADERS_DXIL_VOLUME %d\n" % (dxil_volume if have_dxil else 0))
        f.write("#define RAVE_SHADERS_DXIL_COMBINE %d\n" % (dxil_combine if have_dxil else 0))
        f.write("#define RAVE_SHADERS_DXIL_LEAN %d\n" % (dxil_lean if have_dxil else 0))
        f.write("#define RAVE_SHADERS_DXIL_SAMPLED %d\n\n" % (dxil_sampled if have_dxil else 0))
        f.write("\n".join(parts))
    print("wrote", os.path.normpath(OUT))
    if not args.dxc:
        print("DXIL was not compiled: what the header had is kept. If a shader changed, run again with --dxc.")


if __name__ == "__main__":
    main()
