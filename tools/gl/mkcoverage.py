#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make gl_spec.inc, the list of what OpenGL 1.0 to 1.2 has, for tests/opengl.

    mkcoverage.py GL_XML > tests/opengl/gl_spec.inc

GL_XML is gl.xml from Khronos' OpenGL registry (github.com/KhronosGroup/
OpenGL-Registry, xml/gl.xml, Apache 2.0). Only names, values and the
registry's groups are taken from it:

    SPEC_COMMAND(name, where)
    SPEC_ENUM(name, value, where, groups)

'where' is "1.0", "1.1" or "1.2" for the core of that version, or the name
of one of the extensions in EXTENSIONS below: the imaging subset, which
OpenGL 1.2 makes optional, and the extensions Apple's OpenGL for Mac OS 9
names or whose calls its library exports. tests/opengl/test_coverage.cpp
asks the state machine about each one.
"""

import sys
import xml.etree.ElementTree as ET

VERSIONS = ("1.0", "1.1", "1.2")
EXTENSIONS = ("GL_ARB_imaging", "GL_ARB_multitexture", "GL_EXT_compiled_vertex_array", "GL_EXT_blend_color",
              "GL_EXT_blend_minmax", "GL_EXT_blend_subtract", "GL_EXT_texture_env_add", "GL_ARB_texture_env_add",
              "GL_EXT_texture_env_combine", "GL_EXT_texture_lod_bias", "GL_EXT_texture_filter_anisotropic",
              "GL_EXT_abgr", "GL_EXT_bgra", "GL_APPLE_packed_pixels", "GL_EXT_rescale_normal",
              "GL_SGIS_texture_edge_clamp", "GL_EXT_clip_volume_hint", "GL_NV_texgen_reflection",
              "GL_APPLE_specular_vector", "GL_APPLE_transform_hint", "GL_ARB_transpose_matrix",
              "GL_ARB_texture_compression", "GL_EXT_secondary_color")


def main():
    root = ET.parse(sys.argv[1]).getroot()
    value, groups = {}, {}
    for block in root.findall("enums"):
        for e in block.findall("enum"):
            if e.get("api") in (None, "gl"):
                value.setdefault(e.get("name"), e.get("value"))
                groups.setdefault(e.get("name"), e.get("group") or "")
    sets = []
    for f in root.findall("feature"):
        if f.get("api") == "gl" and f.get("number") in VERSIONS:
            sets.append((f.get("number"), f))
    found = {e.get("name"): e for e in root.find("extensions")}
    for name in EXTENSIONS:
        if name in found:
            sets.append((name, found[name]))
        else:
            sys.stderr.write("not in the registry: %s\n" % name)
    print("// Made by tools/gl/mkcoverage.py from Khronos' gl.xml: names, values and groups only")
    seen = set()
    for where, node in sets:
        for req in node.findall("require"):
            for c in req.findall("command"):
                if ("c", c.get("name")) not in seen:
                    seen.add(("c", c.get("name")))
                    print('SPEC_COMMAND(%s, "%s")' % (c.get("name"), where))
    for where, node in sets:
        for req in node.findall("require"):
            for e in req.findall("enum"):
                n = e.get("name")
                if ("e", n) not in seen and int(value[n], 0) <= 0xffffffff:
                    seen.add(("e", n))
                    print('SPEC_ENUM(%s, %s, "%s", "%s")' % (n, value[n], where, groups[n]))


if __name__ == "__main__":
    main()
