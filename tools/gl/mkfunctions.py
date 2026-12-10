#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make functions.txt, the list of calls the guest's OpenGL library offers.

    mkfunctions.py NAMES GL_H GLEXT_H > functions.txt

NAMES has one function name per line: those exported by the OpenGLLibrary
of Mac OS 9 (OpenGL 1.1 with ARB_multitexture, EXT_compiled_vertex_array
and EXT_blend_color/minmax). GL_H and GLEXT_H are Mesa's include/GL/gl.h and
glext.h, read for the argument types of the gl calls. The agl calls are
written out below.

Each line of the output is: name, the return type, then one letter per
argument. The letters say how the argument is passed and how to print it:
    e GLenum   x GLbitfield   b GLboolean   i signed integer   u unsigned
    p pointer  f float (one word)   d double (two words)   v nothing
"""

import re
import sys

AGL = """
aglChoosePixelFormat p pip
aglDestroyPixelFormat v p
aglNextPixelFormat p p
aglDescribePixelFormat b pep
aglDevicesOfPixelFormat p pp
aglQueryRendererInfo p pi
aglDestroyRendererInfo v p
aglNextRendererInfo p p
aglDescribeRenderer b pep
aglCreateContext p pp
aglDestroyContext b p
aglCopyContext b ppx
aglUpdateContext b p
aglSetCurrentContext b p
aglGetCurrentContext p
aglSetDrawable b pp
aglSetOffScreen b piiip
aglSetFullScreen b piiii
aglGetDrawable p p
aglSetVirtualScreen b pi
aglGetVirtualScreen i p
aglGetVersion v pp
aglConfigure b eu
aglSwapBuffers v p
aglEnable b pe
aglDisable b pe
aglIsEnabled b pe
aglSetInteger b pep
aglGetInteger b pep
aglUseFont b piiiiii
aglGetError e
aglErrorString p e
aglResetLibrary v
"""

TYPES = {
    "GLenum": "e", "GLbitfield": "x", "GLboolean": "b",
    "GLbyte": "i", "GLshort": "i", "GLint": "i", "GLsizei": "i",
    "GLubyte": "u", "GLushort": "u", "GLuint": "u",
    "GLfloat": "f", "GLclampf": "f", "GLdouble": "d", "GLclampd": "d",
    "void": "v", "GLvoid": "v",
}


def letter(decl):
    decl = decl.replace("const", " ").strip()
    if "*" in decl or "[" in decl:
        return "p"
    t = decl.split()[0]
    if t not in TYPES:
        raise ValueError("unknown type in %r" % decl)
    return TYPES[t]


def prototypes(paths, wanted):
    found = {}
    proto = re.compile(r"GLAPI\s+(.+?)\s*(?:GLAPIENTRY|APIENTRY)\s+(gl\w+)\s*\(([^)]*)\)\s*;", re.S)
    for path in paths:
        text = open(path, encoding="latin-1").read()
        for ret, name, args in proto.findall(text):
            if name not in wanted:
                continue
            args = " ".join(args.split())
            sig = "" if args in ("void", "") else "".join(letter(a) for a in args.split(","))
            found.setdefault(name, (letter(ret), sig))
    return found


def main():
    names = [l.split()[0] for l in open(sys.argv[1]) if l.strip()]
    known = prototypes(sys.argv[2:4], set(names))
    agl = {}
    for line in AGL.strip().splitlines():
        f = line.split()
        agl[f[0]] = (f[1], f[2] if len(f) > 2 else "")
    missing = []
    for name in sorted(n for n in names if n.startswith("gl")) + sorted(n for n in names if n.startswith("agl")):
        sig = known.get(name) or agl.get(name)
        if sig is None:
            missing.append(name)
            continue
        print(name, sig[0], sig[1] or "-")
    if missing:
        sys.exit("no prototype for: " + " ".join(missing))


if __name__ == "__main__":
    main()
