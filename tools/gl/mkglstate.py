#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Make a guest program that asks an OpenGLLibrary how it draws, and read its answers.

    mkglstate.py [--suite NAME] [out.bin] [seconds]     make the program
    mkglstate.py --read PORT [--suite NAME]             print what a running one found
    mkglstate.py --suites                               list the suites

"SheepRazor GL State" opens a window and a context as tools/gl/mkgltest.py's
programs do, and runs one suite: a fixed list of OpenGL calls. Between
them it keeps, in its own memory:
- what glGetError says after a call;
- what glGetIntegerv, glGetFloatv, glGetTexEnviv and their kin wrote;
- the colour of one pixel of the back buffer after a quad was drawn in
  some state (glReadPixels, GL_RGBA and GL_UNSIGNED_BYTE).
It then puts the address in the low-memory global ApplScratch (0x0A78), as
mkglprobe.py's program does, and waits SECONDS (60 by default) for
"--read PORT" to fetch the answers through the emulator's testctl channel.
Each answer prints as one line, so two runs compare with diff: one with
Apple's OpenGLLibrary ("opengl false") and one with ours.

Suites: "answers" (errors and glGet values of blend equations, texture
environments, wrap modes, hints, logic ops, point and line sizes), "env"
(every texture environment on every base format, on unit 0 and on unit 1),
"draw" (blend equations, logic ops, wrap modes, mipmap levels and the LOD
bias, fog, flat shading, points, normals and the specular vector), "units"
(two texture units, each texture made on its own unit), "shapes" (points
and lines of several sizes, plain and smooth, and mipmap levels with a
bias).

Apple's OpenGL 1.2.4 (Mac OS 9.2.2, its software renderer) and ours give
the same lines but these (2026-12-22): a blend subtraction below 0 (Apple's
draws 255), GL_MIN and GL_MAX (Apple's applies the blend factors), GL_CLAMP
with GL_LINEAR (Apple's mixes in the border colour), GL_POLYGON_SMOOTH
(Apple's fades the edge), a smooth point drawn without blending (Apple's
fills its bounding pixels), GL_COMBINE_EXT on textures without colour, and
all of a second texture unit, which Apple's did not draw as
GL_ARB_multitexture says.

Output is a MacBinary II application; put it in Startup Items of a disk
copy with hcopy -m, as mkgltest.py says.
"""

import os
import socket
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import mkgltest as t                                          # noqa: E402
from mkgltest import li, addi, lwz, stw, mr, cmplw, BLT, ALWAYS  # noqa: E402

APPL_SCRATCH = 0x0a78
MAGIC = b"GLSTATE1"
STAGE, RESULTS = 8, 16
W, H = 320, 240

GL = dict(
    ZERO=0, ONE=1, POINTS=0, LINES=1, TRIANGLES=4, QUADS=7, POLYGON=9,
    SRC_COLOR=0x300, SRC_ALPHA=0x302, SRC_ALPHA_SATURATE=0x308, ONE_MINUS_SRC_ALPHA=0x303, DST_COLOR=0x306,
    CONSTANT_COLOR=0x8001, ONE_MINUS_CONSTANT_COLOR=0x8002, CONSTANT_ALPHA=0x8003, ONE_MINUS_CONSTANT_ALPHA=0x8004,
    BLEND_COLOR=0x8005, FUNC_ADD=0x8006, MIN=0x8007, MAX=0x8008, BLEND_EQUATION=0x8009,
    FUNC_SUBTRACT=0x800a, FUNC_REVERSE_SUBTRACT=0x800b, LOGIC_OP=0x0bf1,
    BLEND=0x0be2, COLOR_LOGIC_OP=0x0bf2, INDEX_LOGIC_OP=0x0bf1, LOGIC_OP_MODE=0x0bf0, DITHER=0x0bd0,
    TEXTURE_2D=0x0de1, TEXTURE_ENV=0x2300, TEXTURE_ENV_MODE=0x2200, TEXTURE_ENV_COLOR=0x2201,
    MODULATE=0x2100, DECAL=0x2101, REPLACE=0x1e01, ADD=0x0104, COMBINE=0x8570,
    TEXTURE_FILTER_CONTROL=0x8500, TEXTURE_LOD_BIAS=0x8501, MAX_TEXTURE_LOD_BIAS=0x84fd,
    TEXTURE_MAG_FILTER=0x2800, TEXTURE_MIN_FILTER=0x2801, TEXTURE_WRAP_S=0x2802, TEXTURE_WRAP_T=0x2803,
    TEXTURE_BORDER_COLOR=0x1004, TEXTURE_PRIORITY=0x8066, TEXTURE_MAX_LOD=0x813b,
    TEXTURE_MAX_ANISOTROPY=0x84fe, GENERATE_MIPMAP=0x8191,
    NEAREST=0x2600, LINEAR=0x2601, NEAREST_MIPMAP_NEAREST=0x2700, LINEAR_MIPMAP_NEAREST=0x2701,
    NEAREST_MIPMAP_LINEAR=0x2702, LINEAR_MIPMAP_LINEAR=0x2703,
    CLAMP=0x2900, REPEAT=0x2901, CLAMP_TO_EDGE=0x812f, CLAMP_TO_BORDER=0x812d, MIRRORED_REPEAT=0x8370,
    PERSPECTIVE_CORRECTION_HINT=0x0c50, POINT_SMOOTH_HINT=0x0c51, LINE_SMOOTH_HINT=0x0c52,
    POLYGON_SMOOTH_HINT=0x0c53, FOG_HINT=0x0c54, TRANSFORM_HINT=0x85b1, CLIP_VOLUME_CLIPPING_HINT=0x80f0,
    DONT_CARE=0x1100, FASTEST=0x1101, NICEST=0x1102,
    LIGHT_MODEL_SPECULAR_VECTOR=0x85b0, LIGHT_MODEL_LOCAL_VIEWER=0x0b51, LIGHT_MODEL_AMBIENT=0x0b53,
    RESCALE_NORMAL=0x803a, NORMALIZE=0x0ba1, LIGHTING=0x0b50, LIGHT0=0x4000,
    POINT_SMOOTH=0x0b10, LINE_SMOOTH=0x0b20, POLYGON_SMOOTH=0x0b41,
    POINT_SIZE_RANGE=0x0b12, POINT_SIZE_GRANULARITY=0x0b13, LINE_WIDTH_RANGE=0x0b22, LINE_WIDTH_GRANULARITY=0x0b23,
    MAX_TEXTURE_UNITS=0x84e2, TEXTURE0=0x84c0, TEXTURE1=0x84c1, ACTIVE_TEXTURE=0x84e0,
    TEXTURE_BINDING_2D=0x8069, TEXTURE_WIDTH=0x1000,
    CLEAR=0x1500, AND=0x1501, AND_REVERSE=0x1502, COPY=0x1503, AND_INVERTED=0x1504, NOOP=0x1505,
    XOR=0x1506, OR=0x1507, NOR=0x1508, EQUIV=0x1509, INVERT=0x150a, OR_REVERSE=0x150b,
    COPY_INVERTED=0x150c, OR_INVERTED=0x150d, NAND=0x150e, SET=0x150f,
    RGB=0x1907, RGBA=0x1908, LUMINANCE=0x1909, LUMINANCE_ALPHA=0x190a, ALPHA=0x1906, INTENSITY=0x8049,
    UNSIGNED_BYTE=0x1401, COLOR_BUFFER_BIT=0x4000, DEPTH_BUFFER_BIT=0x100,
    COMBINE_RGB=0x8571, RGB_SCALE=0x8573, SOURCE0_RGB=0x8580, TEXTURE=0x1702,
    FOG=0x0b60, FOG_MODE=0x0b65, FOG_DENSITY=0x0b62, FOG_START=0x0b63, FOG_END=0x0b64, FOG_COLOR=0x0b66,
    EXP=0x0800, EXP2=0x0801, FLAT=0x1d00, SMOOTH=0x1d01,
    FRONT=0x0404, FRONT_AND_BACK=0x0408, AMBIENT=0x1200, DIFFUSE=0x1201, SPECULAR=0x1202, POSITION=0x1203,
    SHININESS=0x1601, MODELVIEW=0x1700, NO_SUCH=0x0bad,
)
ERRORS = {0: "no error", 0x500: "GL_INVALID_ENUM", 0x501: "GL_INVALID_VALUE", 0x502: "GL_INVALID_OPERATION",
          0x503: "GL_STACK_OVERFLOW", 0x504: "GL_STACK_UNDERFLOW", 0x505: "GL_OUT_OF_MEMORY"}


class Script:
    """A suite as it is written: calls, and the answers kept between them.
    An argument of a call is a number or a GL name (a general register), a
    Python float (a single, in a float register), ("d", x) (a double),
    ("data", bytes) (the address of those bytes) or ("out", n) (the address
    of the next n answer words)."""

    def __init__(self):
        self.steps = []                # (function, arguments)
        self.answers = []              # (label, kind, words)
        self.words = 0

    def call(self, f, *args):
        self.steps.append((f, args))

    def keep(self, label, kind, n):
        self.answers.append((label, kind, n))
        at = self.words
        self.words += n
        return at

    def err(self, label):
        self.steps.append(("glGetError", ("keep", self.keep(label, "err", 1))))

    def get(self, label, f, *args, n=1, kind="int"):
        """A query that writes n words through its last argument, then its error"""
        self.call(f, *args, ("out", self.keep(label, kind, n)))
        self.err(label + ", error")

    def quad(self, colour=None, st=(0.0, 0.0, 1.0, 1.0), box=(-1.0, -1.0, 1.0, 1.0), z=(0.0, 0.0), units=1):
        """A rectangle in the identity's coordinates; z is that of its left and right edges"""
        if colour:
            self.call("glColor4f", *colour)
        x0, y0, x1, y1 = box
        s0, t0, s1, t1 = st
        self.call("glBegin", "QUADS")
        for x, y, s, tt, zz in ((x0, y0, s0, t0, z[0]), (x1, y0, s1, t0, z[1]), (x1, y1, s1, t1, z[1]),
                                (x0, y1, s0, t1, z[0])):
            self.call("glTexCoord2f", s, tt)
            if units > 1:
                self.call("glMultiTexCoord2fARB", "TEXTURE1", s, tt)
            self.call("glVertex3f", x, y, zz)
        self.call("glEnd")

    def clear(self, r=0.0, g=0.0, b=0.0, a=0.0):
        self.call("glClearColor", r, g, b, a)
        self.call("glClear", GL["COLOR_BUFFER_BIT"] | GL["DEPTH_BUFFER_BIT"])

    def pixel(self, label, x=W // 2, y=H // 2):
        self.call("glReadPixels", x, y, 1, 1, "RGBA", "UNSIGNED_BYTE", ("out", self.keep(label, "rgba", 1)))


def texture(s, name, internal, rgba, size=2, level=0):
    s.call("glBindTexture", "TEXTURE_2D", name)
    s.call("glTexImage2D", "TEXTURE_2D", level, internal, size, size, 0, "RGBA", "UNSIGNED_BYTE",
           ("data", bytes(rgba) * (size * size)))


def nearest(s, mag="NEAREST", mini="NEAREST"):
    s.call("glTexParameteri", "TEXTURE_2D", "TEXTURE_MIN_FILTER", mini)
    s.call("glTexParameteri", "TEXTURE_2D", "TEXTURE_MAG_FILTER", mag)


def fv(*values):
    return ("data", struct.pack(">%df" % len(values), *values))


# --- The suites ---

def suite_answers(s):
    s.get("GL_MAX_TEXTURE_UNITS_ARB", "glGetIntegerv", "MAX_TEXTURE_UNITS")
    s.get("GL_MAX_TEXTURE_LOD_BIAS_EXT", "glGetFloatv", "MAX_TEXTURE_LOD_BIAS", kind="float")
    s.get("GL_BLEND_COLOR_EXT at start", "glGetFloatv", "BLEND_COLOR", n=4, kind="float")
    s.call("glBlendColorEXT", 0.125, 0.25, 0.5, 0.75)
    s.err("glBlendColorEXT(0.125, 0.25, 0.5, 0.75)")
    s.get("GL_BLEND_COLOR_EXT", "glGetFloatv", "BLEND_COLOR", n=4, kind="float")
    s.call("glBlendColorEXT", -1.0, 2.0, 0.5, 0.5)
    s.get("GL_BLEND_COLOR_EXT after (-1, 2, 0.5, 0.5)", "glGetFloatv", "BLEND_COLOR", n=4, kind="float")
    s.get("GL_BLEND_EQUATION_EXT at start", "glGetIntegerv", "BLEND_EQUATION")
    for e in ("FUNC_SUBTRACT", "FUNC_REVERSE_SUBTRACT", "MIN", "MAX", "LOGIC_OP", "NO_SUCH", "FUNC_ADD"):
        s.call("glBlendEquationEXT", e)
        s.err("glBlendEquationEXT GL_%s" % e)
        s.get("GL_BLEND_EQUATION_EXT after GL_%s" % e, "glGetIntegerv", "BLEND_EQUATION")
    for f in ("CONSTANT_COLOR", "ONE_MINUS_CONSTANT_COLOR", "CONSTANT_ALPHA", "ONE_MINUS_CONSTANT_ALPHA"):
        s.call("glBlendFunc", f, "ZERO")
        s.err("glBlendFunc GL_%s, GL_ZERO" % f)
        s.call("glBlendFunc", "ONE", f)
        s.err("glBlendFunc GL_ONE, GL_%s" % f)
    for funcs in (("SRC_COLOR", "ZERO"), ("ONE", "DST_COLOR"), ("ONE", "SRC_ALPHA_SATURATE"), ("NO_SUCH", "ZERO")):
        s.call("glBlendFunc", *funcs)
        s.err("glBlendFunc GL_%s, GL_%s" % funcs)
    s.call("glBlendFunc", "ONE", "ZERO")

    for m in ("DECAL", "BLEND", "REPLACE", "ADD", "COMBINE", "NO_SUCH", "MODULATE"):
        s.call("glTexEnvi", "TEXTURE_ENV", "TEXTURE_ENV_MODE", m)
        s.err("glTexEnvi GL_TEXTURE_ENV_MODE GL_%s" % m)
        s.get("GL_TEXTURE_ENV_MODE after GL_%s" % m, "glGetTexEnviv", "TEXTURE_ENV", "TEXTURE_ENV_MODE")
    s.call("glTexEnvfv", "TEXTURE_ENV", "TEXTURE_ENV_COLOR", fv(0.25, 0.5, 2.0, -1.0))
    s.get("GL_TEXTURE_ENV_COLOR after (0.25, 0.5, 2, -1)", "glGetTexEnvfv", "TEXTURE_ENV", "TEXTURE_ENV_COLOR",
          n=4, kind="float")
    s.get("GL_TEXTURE_LOD_BIAS_EXT at start", "glGetTexEnvfv", "TEXTURE_FILTER_CONTROL", "TEXTURE_LOD_BIAS",
          kind="float")
    for bias in (1.5, -2.0, 100.0, -100.0, 0.0):
        s.call("glTexEnvf", "TEXTURE_FILTER_CONTROL", "TEXTURE_LOD_BIAS", bias)
        s.err("glTexEnvf GL_TEXTURE_LOD_BIAS_EXT %g" % bias)
        s.get("GL_TEXTURE_LOD_BIAS_EXT after %g" % bias, "glGetTexEnvfv", "TEXTURE_FILTER_CONTROL",
              "TEXTURE_LOD_BIAS", kind="float")
    for p, v in (("COMBINE_RGB", "MODULATE"), ("RGB_SCALE", 2), ("SOURCE0_RGB", "TEXTURE")):
        s.call("glTexEnvi", "TEXTURE_ENV", p, v)
        s.err("glTexEnvi GL_%s_EXT (EXT_texture_env_combine)" % p)
    s.call("glTexEnvi", "TEXTURE_FILTER_CONTROL", "TEXTURE_ENV_MODE", "MODULATE")
    s.err("glTexEnvi GL_TEXTURE_FILTER_CONTROL_EXT GL_TEXTURE_ENV_MODE")

    for w in ("CLAMP", "CLAMP_TO_EDGE", "CLAMP_TO_BORDER", "MIRRORED_REPEAT", "NO_SUCH", "REPEAT"):
        s.call("glTexParameteri", "TEXTURE_2D", "TEXTURE_WRAP_S", w)
        s.err("glTexParameteri GL_TEXTURE_WRAP_S GL_%s" % w)
        s.get("GL_TEXTURE_WRAP_S after GL_%s" % w, "glGetTexParameteriv", "TEXTURE_2D", "TEXTURE_WRAP_S")
    for p, v in (("TEXTURE_MIN_FILTER", "NO_SUCH"), ("TEXTURE_MAG_FILTER", "NEAREST_MIPMAP_NEAREST"),
                 ("TEXTURE_MAX_LOD", 2), ("TEXTURE_MAX_ANISOTROPY", 2), ("GENERATE_MIPMAP", 1)):
        s.call("glTexParameteri", "TEXTURE_2D", p, v)
        s.err("glTexParameteri GL_%s %s" % (p, v))
    s.call("glTexParameterf", "TEXTURE_2D", "TEXTURE_PRIORITY", 0.25)
    s.get("GL_TEXTURE_PRIORITY after 0.25", "glGetTexParameterfv", "TEXTURE_2D", "TEXTURE_PRIORITY", kind="float")
    s.call("glTexParameterf", "TEXTURE_2D", "TEXTURE_PRIORITY", 3.0)
    s.get("GL_TEXTURE_PRIORITY after 3", "glGetTexParameterfv", "TEXTURE_2D", "TEXTURE_PRIORITY", kind="float")
    s.call("glTexParameterfv", "TEXTURE_2D", "TEXTURE_BORDER_COLOR", fv(0.25, 0.5, 2.0, -1.0))
    s.get("GL_TEXTURE_BORDER_COLOR after (0.25, 0.5, 2, -1)", "glGetTexParameterfv", "TEXTURE_2D",
          "TEXTURE_BORDER_COLOR", n=4, kind="float")
    s.call("glBindTexture", "TEXTURE_2D", 5)
    s.call("glPrioritizeTextures", 1, ("data", struct.pack(">I", 5)), fv(0.5))
    s.err("glPrioritizeTextures")
    s.get("GL_TEXTURE_PRIORITY after glPrioritizeTextures 0.5", "glGetTexParameterfv", "TEXTURE_2D",
          "TEXTURE_PRIORITY", kind="float")
    s.call("glBindTexture", "TEXTURE_2D", 0)

    hints = ("PERSPECTIVE_CORRECTION_HINT", "POINT_SMOOTH_HINT", "LINE_SMOOTH_HINT", "POLYGON_SMOOTH_HINT",
             "FOG_HINT", "TRANSFORM_HINT", "CLIP_VOLUME_CLIPPING_HINT", "NO_SUCH")
    for h in hints:
        s.get("GL_%s at start" % h, "glGetIntegerv", h)
        s.call("glHint", h, "NICEST")
        s.err("glHint GL_%s GL_NICEST" % h)
        s.get("GL_%s after GL_NICEST" % h, "glGetIntegerv", h)
    s.call("glHint", "FOG_HINT", "NO_SUCH")
    s.err("glHint GL_FOG_HINT 0x0BAD")

    s.get("GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE at start", "glGetIntegerv", "LIGHT_MODEL_SPECULAR_VECTOR")
    s.call("glLightModeli", "LIGHT_MODEL_SPECULAR_VECTOR", 1)
    s.err("glLightModeli GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE 1")
    s.get("GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE after 1", "glGetIntegerv", "LIGHT_MODEL_SPECULAR_VECTOR")
    s.call("glLightModeli", "LIGHT_MODEL_SPECULAR_VECTOR", 0)

    for cap in ("DITHER", "RESCALE_NORMAL", "COLOR_LOGIC_OP", "INDEX_LOGIC_OP", "POINT_SMOOTH", "LINE_SMOOTH",
                "POLYGON_SMOOTH"):
        s.get("GL_%s at start" % cap, "glGetIntegerv", cap)
        s.call("glEnable", cap)
        s.err("glEnable GL_%s" % cap)
        s.get("GL_%s after glEnable" % cap, "glGetIntegerv", cap)
        if cap != "DITHER":
            s.call("glDisable", cap)
    s.get("GL_LOGIC_OP_MODE at start", "glGetIntegerv", "LOGIC_OP_MODE")
    for op in ("CLEAR", "SET", "NO_SUCH", "XOR", "COPY"):
        s.call("glLogicOp", op)
        s.err("glLogicOp GL_%s" % op)
        s.get("GL_LOGIC_OP_MODE after GL_%s" % op, "glGetIntegerv", "LOGIC_OP_MODE")

    for p in ("POINT_SIZE_RANGE", "LINE_WIDTH_RANGE"):
        s.get("GL_" + p, "glGetFloatv", p, n=2, kind="float")
    for p in ("POINT_SIZE_GRANULARITY", "LINE_WIDTH_GRANULARITY"):
        s.get("GL_" + p, "glGetFloatv", p, kind="float")
    for f, v in (("glPointSize", 0.0), ("glPointSize", 1000.0), ("glLineWidth", 0.0), ("glLineWidth", -1.0)):
        s.call(f, v)
        s.err("%s %g" % (f, v))
    s.call("glPointSize", 1.0)
    s.call("glLineWidth", 1.0)


FORMATS = ("RGB", "RGBA", "LUMINANCE", "LUMINANCE_ALPHA", "ALPHA", "INTENSITY")
MODES = ("MODULATE", "DECAL", "BLEND", "REPLACE", "ADD", "COMBINE")
TEXEL = (102, 153, 204, 128)
FRAGMENT = (0.8, 0.6, 0.4, 0.6)
ENV_COLOUR = (0.2, 1.0, 0.6, 0.4)


def env_cases(s, unit):
    """Every environment on every base format, the texture on this unit
    alone. Each is drawn twice on black: as it is, and times its alpha."""
    for i, fmt in enumerate(FORMATS):
        texture(s, 10 + i, fmt, TEXEL)
        nearest(s)
        for m in MODES:
            s.call("glTexEnvi", "TEXTURE_ENV", "TEXTURE_ENV_MODE", m)
            for blend in (False, True):
                s.clear()
                if blend:
                    s.call("glEnable", "BLEND")
                    s.call("glBlendFunc", "SRC_ALPHA", "ZERO")
                s.quad(FRAGMENT, units=2)
                s.pixel("unit %d GL_%s GL_%s%s" % (unit, fmt, m, ", times alpha" if blend else ""))
                if blend:
                    s.call("glDisable", "BLEND")


def suite_env(s):
    s.call("glEnable", "TEXTURE_2D")
    s.call("glTexEnvfv", "TEXTURE_ENV", "TEXTURE_ENV_COLOR", fv(*ENV_COLOUR))
    env_cases(s, 0)
    s.call("glDisable", "TEXTURE_2D")
    s.call("glActiveTextureARB", "TEXTURE1")
    s.err("glActiveTextureARB GL_TEXTURE1_ARB")
    s.call("glEnable", "TEXTURE_2D")
    s.call("glTexEnvfv", "TEXTURE_ENV", "TEXTURE_ENV_COLOR", fv(*ENV_COLOUR))
    env_cases(s, 1)
    # Both units: unit 0 modulates with an RGBA texture, unit 1 does each
    texture(s, 11, "RGBA", TEXEL)
    s.call("glActiveTextureARB", "TEXTURE0")
    s.call("glEnable", "TEXTURE_2D")
    texture(s, 20, "RGBA", (255, 128, 64, 200))
    nearest(s)
    s.call("glTexEnvi", "TEXTURE_ENV", "TEXTURE_ENV_MODE", "MODULATE")
    s.call("glActiveTextureARB", "TEXTURE1")
    for m in MODES:
        s.call("glTexEnvi", "TEXTURE_ENV", "TEXTURE_ENV_MODE", m)
        for blend in (False, True):
            s.clear()
            if blend:
                s.call("glEnable", "BLEND")
                s.call("glBlendFunc", "SRC_ALPHA", "ZERO")
            s.quad(FRAGMENT, units=2)
            s.pixel("units 0 and 1, GL_%s on unit 1%s" % (m, ", times alpha" if blend else ""))
            if blend:
                s.call("glDisable", "BLEND")


LOGIC_OPS = ("CLEAR", "AND", "AND_REVERSE", "COPY", "AND_INVERTED", "NOOP", "XOR", "OR", "NOR", "EQUIV", "INVERT",
             "OR_REVERSE", "COPY_INVERTED", "OR_INVERTED", "NAND", "SET")


def suite_draw(s):
    # Blend equations, on (0.2, 0.4, 0.6)
    src = (0.6, 0.5, 0.1, 0.5)
    s.call("glEnable", "BLEND")
    for funcs in (("ONE", "ONE"), ("SRC_ALPHA", "ONE_MINUS_SRC_ALPHA"), ("DST_COLOR", "SRC_COLOR")):
        s.call("glBlendFunc", *funcs)
        for e in ("FUNC_ADD", "FUNC_SUBTRACT", "FUNC_REVERSE_SUBTRACT", "MIN", "MAX", "LOGIC_OP"):
            s.call("glBlendEquationEXT", e)
            s.clear(0.2, 0.4, 0.6)
            s.quad(src)
            s.pixel("blend GL_%s, GL_%s, equation GL_%s" % (funcs + (e,)))
    s.call("glBlendEquationEXT", "FUNC_ADD")
    s.call("glBlendColorEXT", 0.5, 0.25, 1.0, 0.5)
    s.call("glBlendFunc", "ONE", "ZERO")
    for funcs in (("CONSTANT_COLOR", "ZERO"), ("ZERO", "ONE_MINUS_CONSTANT_COLOR"), ("CONSTANT_ALPHA", "ZERO")):
        s.call("glBlendFunc", *funcs)
        s.clear(0.2, 0.4, 0.6)
        s.quad(src)
        s.pixel("blend GL_%s, GL_%s" % funcs)
    s.call("glBlendFunc", "ONE", "ZERO")
    s.call("glDisable", "BLEND")

    # Logic ops on (0x33, 0x66, 0xCC), with a mixed source and a white one
    for name, colour in (("0xF00FAA", (240 / 255.0, 15 / 255.0, 170 / 255.0, 1.0)), ("white", (1.0, 1.0, 1.0, 1.0))):
        s.call("glEnable", "COLOR_LOGIC_OP")
        for op in LOGIC_OPS:
            s.call("glLogicOp", op)
            s.call("glDisable", "COLOR_LOGIC_OP")
            s.clear(0.2, 0.4, 0.8)
            s.call("glEnable", "COLOR_LOGIC_OP")
            s.quad(colour)
            s.pixel("logic op GL_%s, source %s" % (op, name))
        s.call("glLogicOp", "COPY")
        s.call("glDisable", "COLOR_LOGIC_OP")
    # With blending on as well, the logic op wins
    s.call("glEnable", "BLEND")
    s.call("glBlendFunc", "ONE", "ONE")
    s.call("glEnable", "COLOR_LOGIC_OP")
    s.call("glLogicOp", "INVERT")
    s.call("glDisable", "COLOR_LOGIC_OP")
    s.clear(0.2, 0.4, 0.8)
    s.call("glEnable", "COLOR_LOGIC_OP")
    s.quad((0.2, 0.2, 0.2, 1.0))
    s.pixel("logic op GL_INVERT with GL_BLEND on")
    s.call("glLogicOp", "COPY")
    s.call("glDisable", "COLOR_LOGIC_OP")
    s.call("glDisable", "BLEND")

    # Wrap modes: a red texture with a green border colour, read where s is -0.25
    s.call("glEnable", "TEXTURE_2D")
    s.call("glTexEnvi", "TEXTURE_ENV", "TEXTURE_ENV_MODE", "REPLACE")
    texture(s, 30, "RGB", (255, 0, 0, 255))
    s.call("glTexParameterfv", "TEXTURE_2D", "TEXTURE_BORDER_COLOR", fv(0.0, 1.0, 0.0, 1.0))
    for filt in ("NEAREST", "LINEAR"):
        nearest(s, filt, filt)
        for w in ("REPEAT", "CLAMP", "CLAMP_TO_EDGE"):
            s.call("glTexParameteri", "TEXTURE_2D", "TEXTURE_WRAP_S", w)
            s.call("glTexParameteri", "TEXTURE_2D", "TEXTURE_WRAP_T", w)
            s.clear()
            s.quad((1.0, 1.0, 1.0, 1.0), st=(-0.5, -0.5, 1.5, 1.5))
            # s is -0.5 + 2 * (x + 0.5) / 320
            s.pixel("wrap GL_%s, GL_%s, s -0.25 t 0.5" % (w, filt), 39, 119)
            s.pixel("wrap GL_%s, GL_%s, s 0.003 t 0.5" % (w, filt), 80, 119)
            s.pixel("wrap GL_%s, GL_%s, s 0.25 t 0.5" % (w, filt), 119, 119)

    # A texture with level 0 alone, and the default filter that wants mipmaps
    texture(s, 31, "RGB", (255, 0, 0, 255), 4)
    s.clear()
    s.quad((0.0, 0.0, 1.0, 1.0))
    s.pixel("level 0 alone, GL_NEAREST_MIPMAP_LINEAR (blue: texturing is off)")
    # Levels in red, green and blue, each texel half a pixel wide (level 1 fits)
    texture(s, 32, "RGB", (255, 0, 0, 255), 4, 0)
    texture(s, 32, "RGB", (0, 255, 0, 255), 2, 1)
    texture(s, 32, "RGB", (0, 0, 255, 255), 1, 2)
    st = (0.0, 0.0, W / 2.0 / 4, H / 2.0 / 4)
    for f in ("NEAREST", "LINEAR", "NEAREST_MIPMAP_NEAREST", "LINEAR_MIPMAP_NEAREST", "NEAREST_MIPMAP_LINEAR",
              "LINEAR_MIPMAP_LINEAR"):
        nearest(s, "NEAREST", f)
        s.clear()
        s.quad((1.0, 1.0, 1.0, 1.0), st=st, box=(-1.0, -1.0, 0.0, 0.0))
        s.pixel("levels red, green, blue at half a pixel a texel, GL_%s" % f, 80, 60)
    nearest(s, "NEAREST", "NEAREST_MIPMAP_NEAREST")
    for bias in (-1.0, 1.0, 0.4, 0.6, -0.4, -0.6, 0.0):
        s.call("glTexEnvf", "TEXTURE_FILTER_CONTROL", "TEXTURE_LOD_BIAS", bias)
        s.clear()
        s.quad((1.0, 1.0, 1.0, 1.0), st=st, box=(-1.0, -1.0, 0.0, 0.0))
        s.pixel("the same, GL_NEAREST_MIPMAP_NEAREST, LOD bias %g" % bias, 80, 60)
    # Magnified: the filter changes where a texel is as wide as a pixel
    s.call("glDisable", "TEXTURE_2D")

    # Fog from z 0 to z -1: per vertex or per pixel
    s.call("glEnable", "FOG")
    s.call("glFogfv", "FOG_COLOR", fv(0.0, 0.0, 0.0, 1.0))
    for mode, density in (("EXP", 2.0), ("EXP2", 2.0), ("LINEAR", 1.0)):
        s.call("glFogi", "FOG_MODE", mode)
        s.call("glFogf", "FOG_DENSITY", density)
        s.call("glFogf", "FOG_START", 0.25)
        s.call("glFogf", "FOG_END", 0.5)
        s.clear(0.0, 0.0, 1.0)
        s.quad((1.0, 1.0, 1.0, 1.0), z=(0.0, -1.0))
        for x in (40, 110, 160, 280):
            s.pixel("fog GL_%s, x %d" % (mode, x), x, 120)
    s.call("glDisable", "FOG")

    # Flat shading: whose colour
    s.call("glShadeModel", "FLAT")
    for prim, n in (("TRIANGLES", 3), ("QUADS", 4), ("POLYGON", 4)):
        s.clear()
        s.call("glBegin", prim)
        pts = ((-1.0, -1.0), (1.0, -1.0), (1.0, 1.0), (-1.0, 1.0))
        cols = ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0), (1.0, 1.0, 0.0))
        for k in range(n):
            s.call("glColor3f", *cols[k])
            s.call("glVertex3f", pts[k][0], pts[k][1], 0.0)
        s.call("glEnd")
        s.pixel("flat GL_%s (red, green, blue, yellow in order)" % prim, 200, 60)
    s.call("glShadeModel", "SMOOTH")

    # A point of size 8 at pixel (100, 100)'s corner, plain and smooth
    for smooth in (False, True):
        s.call("glPointSize", 8.0)
        if smooth:
            s.call("glEnable", "POINT_SMOOTH")
        s.clear()
        s.call("glColor4f", 1.0, 1.0, 1.0, 1.0)
        s.call("glBegin", "POINTS")
        s.call("glVertex3f", 100 * 2.0 / W - 1, 100 * 2.0 / H - 1, 0.0)
        s.call("glEnd")
        for dx, dy in ((0, 0), (3, 0), (3, 3), (-4, -4), (4, 0), (-5, 0)):
            s.pixel("point size 8%s, pixel %+d %+d" % (", smooth" if smooth else "", dx, dy), 100 + dx, 100 + dy)
        s.call("glDisable", "POINT_SMOOTH")
    s.call("glPointSize", 1.0)
    # A line of width 4 along y = 100
    s.call("glLineWidth", 4.0)
    s.clear()
    s.call("glBegin", "LINES")
    s.call("glVertex3f", -0.5, 100 * 2.0 / H - 1, 0.0)
    s.call("glVertex3f", 0.5, 100 * 2.0 / H - 1, 0.0)
    s.call("glEnd")
    for dy in (-3, -2, -1, 0, 1, 2):
        s.pixel("line width 4, row %+d" % dy, 160, 100 + dy)
    s.call("glLineWidth", 1.0)

    # Lighting: a light along z on a normal along z, under a modelview scaled by 2
    s.call("glEnable", "LIGHTING")
    s.call("glEnable", "LIGHT0")
    s.call("glLightfv", "LIGHT0", "POSITION", fv(0.0, 0.0, 1.0, 0.0))
    s.call("glMatrixMode", "MODELVIEW")
    s.call("glScalef", 2.0, 2.0, 2.0)
    s.call("glNormal3f", 0.0, 0.0, 1.0)
    for cap in (None, "RESCALE_NORMAL", "NORMALIZE"):
        if cap:
            s.call("glEnable", cap)
        s.clear()
        s.quad(box=(-0.5, -0.5, 0.5, 0.5))
        s.pixel("lit under glScalef 2, %s" % ("GL_" + cap if cap else "plain"))
        if cap:
            s.call("glDisable", cap)
    # A non-uniform scale: rescale is not normalize
    s.call("glLoadIdentity")
    s.call("glScalef", 1.0, 1.0, 4.0)
    s.call("glEnable", "RESCALE_NORMAL")
    s.clear()
    s.quad(box=(-1.0, -1.0, 1.0, 1.0))
    s.pixel("lit under glScalef 1 1 4, GL_RESCALE_NORMAL")
    s.call("glDisable", "RESCALE_NORMAL")
    s.call("glLoadIdentity")
    # The highlight alone, the light 36.87 degrees off the normal: by the half vector or the reflection
    s.call("glLightfv", "LIGHT0", "POSITION", fv(0.6, 0.0, 0.8, 0.0))
    s.call("glLightModelfv", "LIGHT_MODEL_AMBIENT", fv(0.0, 0.0, 0.0, 1.0))
    s.call("glMaterialfv", "FRONT_AND_BACK", "DIFFUSE", fv(0.0, 0.0, 0.0, 1.0))
    s.call("glMaterialfv", "FRONT_AND_BACK", "AMBIENT", fv(0.0, 0.0, 0.0, 1.0))
    s.call("glMaterialfv", "FRONT_AND_BACK", "SPECULAR", fv(1.0, 1.0, 1.0, 1.0))
    s.call("glMaterialf", "FRONT_AND_BACK", "SHININESS", 4.0)
    for on in (0, 1):
        s.call("glLightModeli", "LIGHT_MODEL_SPECULAR_VECTOR", on)
        for local in (0, 1):
            s.call("glLightModeli", "LIGHT_MODEL_LOCAL_VIEWER", local)
            s.clear()
            s.quad()
            s.pixel("highlight, specular vector %d, local viewer %d, centre" % (on, local))
            s.pixel("highlight, specular vector %d, local viewer %d, x 280" % (on, local), 280, 120)
    s.call("glDisable", "LIGHTING")


def suite_units(s):
    """Two units, each texture made on its own unit, coordinates by
    glMultiTexCoord2fARB alone; then unit 1 alone"""
    s.call("glActiveTextureARB", "TEXTURE1")
    s.call("glEnable", "TEXTURE_2D")
    texture(s, 41, "RGBA", TEXEL)
    nearest(s)
    s.call("glTexEnvfv", "TEXTURE_ENV", "TEXTURE_ENV_COLOR", fv(*ENV_COLOUR))
    s.call("glActiveTextureARB", "TEXTURE0")
    s.call("glEnable", "TEXTURE_2D")
    texture(s, 40, "RGBA", (255, 128, 64, 200))
    nearest(s)
    s.call("glTexEnvi", "TEXTURE_ENV", "TEXTURE_ENV_MODE", "MODULATE")

    def quad():
        s.call("glColor4f", *FRAGMENT)
        s.call("glBegin", "QUADS")
        for x, y in ((-1.0, -1.0), (1.0, -1.0), (1.0, 1.0), (-1.0, 1.0)):
            s.call("glMultiTexCoord2fARB", "TEXTURE0", 0.25, 0.25)
            s.call("glMultiTexCoord2fARB", "TEXTURE1", 0.25, 0.25)
            s.call("glVertex3f", x, y, 0.0)
        s.call("glEnd")

    for both in (True, False):
        if not both:
            s.call("glActiveTextureARB", "TEXTURE0")
            s.call("glDisable", "TEXTURE_2D")
        s.call("glActiveTextureARB", "TEXTURE1")
        for m in MODES:
            s.call("glTexEnvi", "TEXTURE_ENV", "TEXTURE_ENV_MODE", m)
            for blend in (False, True):
                s.clear()
                if blend:
                    s.call("glEnable", "BLEND")
                    s.call("glBlendFunc", "SRC_ALPHA", "ZERO")
                quad()
                s.pixel("%s, GL_%s on unit 1%s" % ("units 0 and 1" if both else "unit 1 alone", m,
                                                  ", times alpha" if blend else ""))
                if blend:
                    s.call("glDisable", "BLEND")
    s.get("GL_MAX_TEXTURE_UNITS_ARB", "glGetIntegerv", "MAX_TEXTURE_UNITS")


def suite_shapes(s):
    """Points and lines, plain and smooth, blended onto black so that coverage shows"""
    s.call("glBlendFunc", "SRC_ALPHA", "ONE_MINUS_SRC_ALPHA")

    def point(x, y, size, smooth, blend, what, pixels):
        s.call("glPointSize", size)
        s.call("glEnable" if smooth else "glDisable", "POINT_SMOOTH")
        s.call("glEnable" if blend else "glDisable", "BLEND")
        s.clear()
        s.call("glColor4f", 1.0, 1.0, 1.0, 1.0)
        s.call("glBegin", "POINTS")
        s.call("glVertex3f", x * 2.0 / W - 1, y * 2.0 / H - 1, 0.0)
        s.call("glEnd")
        for dx, dy in pixels:
            s.pixel("%s, pixel %+d %+d" % (what, dx, dy), 100 + dx, 100 + dy)

    row = [(d, 0) for d in range(-6, 6)]
    point(100.0, 100.0, 8.0, True, True, "smooth point size 8 at (100, 100), blended", row + [(3, 3), (2, 3), (-4, -4), (-3, -4)])
    point(100.5, 100.5, 8.0, True, True, "smooth point size 8 at (100.5, 100.5), blended", row)
    point(100.5, 100.5, 1.0, True, True, "smooth point size 1 at (100.5, 100.5), blended", [(-1, 0), (0, 0), (1, 0), (0, 1)])
    point(100.5, 100.5, 3.0, False, False, "point size 3 at (100.5, 100.5)", [(-2, 0), (-1, 0), (0, 0), (1, 0), (2, 0)])
    point(100.0, 100.0, 3.0, False, False, "point size 3 at (100, 100)", [(-2, 0), (-1, 0), (0, 0), (1, 0), (2, 0)])
    point(100.5, 100.5, 2.5, False, False, "point size 2.5 at (100.5, 100.5)", [(-2, 0), (-1, 0), (0, 0), (1, 0), (2, 0)])
    point(100.5, 100.5, 2.4, False, False, "point size 2.4 at (100.5, 100.5)", [(-2, 0), (-1, 0), (0, 0), (1, 0), (2, 0)])
    point(100.5, 100.5, 0.2, False, False, "point size 0.2 at (100.5, 100.5)", [(-1, 0), (0, 0), (1, 0)])
    point(100.5, 100.5, 60.0, False, False, "point size 60 at (100.5, 100.5)", [(-31, 0), (-30, 0), (-26, 0), (-25, 0), (-24, 0), (24, 0), (25, 0), (29, 0), (30, 0)])
    s.call("glDisable", "POINT_SMOOTH")
    s.call("glPointSize", 1.0)

    def line(y, width, smooth, blend, what, rows):
        s.call("glLineWidth", width)
        s.call("glEnable" if smooth else "glDisable", "LINE_SMOOTH")
        s.call("glEnable" if blend else "glDisable", "BLEND")
        s.clear()
        s.call("glColor4f", 1.0, 1.0, 1.0, 1.0)
        s.call("glBegin", "LINES")
        s.call("glVertex3f", -0.5, y * 2.0 / H - 1, 0.0)
        s.call("glVertex3f", 0.5, y * 2.0 / H - 1, 0.0)
        s.call("glEnd")
        for dy in rows:
            s.pixel("%s, row %+d" % (what, dy), 160, 100 + dy)

    rows = list(range(-4, 4))
    line(100.0, 1.0, False, False, "line width 1 at y 100", rows[2:6])
    line(100.5, 1.0, False, False, "line width 1 at y 100.5", rows[2:6])
    line(100.5, 2.0, False, False, "line width 2 at y 100.5", rows)
    line(100.5, 3.0, False, False, "line width 3 at y 100.5", rows)
    line(100.5, 4.0, False, False, "line width 4 at y 100.5", rows)
    line(100.5, 2.5, False, False, "line width 2.5 at y 100.5", rows)
    line(100.5, 20.0, False, False, "line width 20 at y 100.5", [-11, -10, -6, -5, -4, 4, 5, 9, 10])
    line(100.5, 1.0, True, True, "smooth line width 1 at y 100.5, blended", rows)
    line(100.0, 1.0, True, True, "smooth line width 1 at y 100, blended", rows)
    line(100.0, 4.0, True, True, "smooth line width 4 at y 100, blended", rows)
    s.call("glDisable", "LINE_SMOOTH")
    s.call("glLineWidth", 1.0)
    # A smooth polygon's edge, blended: a quad whose top edge is at y 100.5
    s.call("glEnable", "POLYGON_SMOOTH")
    s.clear()
    s.quad((1.0, 1.0, 1.0, 1.0), box=(-0.5, -0.5, 0.5, 100.5 * 2.0 / H - 1))
    for dy in (-1, 0, 1):
        s.pixel("smooth polygon, top edge at y 100.5, blended, row %+d" % dy, 160, 100 + dy)
    s.call("glDisable", "POLYGON_SMOOTH")
    s.call("glDisable", "BLEND")

    # Mipmap levels in red, green and blue, two texels to a pixel (level 1 fits)
    s.call("glEnable", "TEXTURE_2D")
    s.call("glTexEnvi", "TEXTURE_ENV", "TEXTURE_ENV_MODE", "REPLACE")
    texture(s, 32, "RGB", (255, 0, 0, 255), 4, 0)
    texture(s, 32, "RGB", (0, 255, 0, 255), 2, 1)
    texture(s, 32, "RGB", (0, 0, 255, 255), 1, 2)
    st = (0.0, 0.0, W / 2.0 / 2, H / 2.0 / 2)
    for f in ("NEAREST", "LINEAR", "NEAREST_MIPMAP_NEAREST", "LINEAR_MIPMAP_NEAREST", "NEAREST_MIPMAP_LINEAR",
              "LINEAR_MIPMAP_LINEAR"):
        nearest(s, "NEAREST", f)
        for bias in (0.0, -1.0, 1.0, -0.25, 0.25):
            s.call("glTexEnvf", "TEXTURE_FILTER_CONTROL", "TEXTURE_LOD_BIAS", bias)
            s.clear()
            s.quad((1.0, 1.0, 1.0, 1.0), st=st, box=(-1.0, -1.0, 0.0, 0.0))
            s.pixel("levels red, green, blue at two texels a pixel, GL_%s, bias %g" % (f, bias), 80, 60)
    s.call("glTexEnvf", "TEXTURE_FILTER_CONTROL", "TEXTURE_LOD_BIAS", 0.0)
    s.call("glDisable", "TEXTURE_2D")


def units_probe(s, unit1_first):
    """What the second unit is made of, to tell a fault of the "units" suite
    from the library's own way: each unit's state read back, then draws in
    white with GL_REPLACE on both units, so that the pixel is the texel of
    the unit that had the last word, with the coordinates given three ways"""
    texel = {0: (255, 128, 64, 255), 1: (102, 153, 204, 255)}

    def active(n):
        s.call("glActiveTextureARB", "TEXTURE%d" % n)

    for n in ((1, 0) if unit1_first else (0, 1)):
        active(n)
        s.err("glActiveTextureARB GL_TEXTURE%d_ARB" % n)
        s.get("GL_ACTIVE_TEXTURE_ARB then", "glGetIntegerv", "ACTIVE_TEXTURE") if n == 1 else None
        s.call("glEnable", "TEXTURE_2D")
        texture(s, 50 + n, "RGBA", texel[n])
        nearest(s)
        s.call("glTexEnvi", "TEXTURE_ENV", "TEXTURE_ENV_MODE", "REPLACE")
    for n in (0, 1):
        active(n)
        u = "unit %d: " % n
        s.get(u + "GL_TEXTURE_2D", "glGetIntegerv", "TEXTURE_2D")
        s.get(u + "GL_TEXTURE_BINDING_2D", "glGetIntegerv", "TEXTURE_BINDING_2D")
        s.get(u + "GL_TEXTURE_ENV_MODE", "glGetTexEnviv", "TEXTURE_ENV", "TEXTURE_ENV_MODE")
        s.get(u + "level 0's width", "glGetTexLevelParameteriv", "TEXTURE_2D", 0, "TEXTURE_WIDTH")
        s.call("glGetTexImage", "TEXTURE_2D", 0, "RGBA", "UNSIGNED_BYTE", ("out", s.keep(u + "the image", "bytes", 4)))

    WAYS = (("glTexCoord2f and glMultiTexCoord2fARB(1)", True, False, True),
            ("glMultiTexCoord2fARB(0) and (1)", False, True, True),
            ("glTexCoord2f alone", True, False, False))

    def quad(way, st1=None):
        """Coordinates 0 to 1 over the window on unit 0; on unit 1 the same, or st1 at every vertex"""
        _, plain, multi0, multi1 = way
        s.call("glColor4f", 1.0, 1.0, 1.0, 1.0)
        s.call("glBegin", "QUADS")
        for x, y, u, v in ((-1.0, -1.0, 0.0, 0.0), (1.0, -1.0, 1.0, 0.0), (1.0, 1.0, 1.0, 1.0), (-1.0, 1.0, 0.0, 1.0)):
            if plain:
                s.call("glTexCoord2f", u, v)
            if multi0:
                s.call("glMultiTexCoord2fARB", "TEXTURE0", u, v)
            if multi1:
                s.call("glMultiTexCoord2fARB", "TEXTURE1", *(st1 or (u, v)))
            s.call("glVertex3f", x, y, 0.0)
        s.call("glEnd")

    def draws(what):
        for way in WAYS:
            s.clear()
            quad(way)
            s.pixel("%s, coordinates by %s" % (what, way[0]))

    draws("units 0 and 1, GL_REPLACE on both")
    s.call("glTexEnvi", "TEXTURE_ENV", "TEXTURE_ENV_MODE", "MODULATE")
    draws("units 0 and 1, GL_MODULATE on unit 1")
    s.call("glTexEnvi", "TEXTURE_ENV", "TEXTURE_ENV_MODE", "REPLACE")

    # Whose coordinates unit 1 draws with: a texture of four colours on it
    s.call("glBindTexture", "TEXTURE_2D", 52)
    s.call("glTexImage2D", "TEXTURE_2D", 0, "RGBA", 2, 2, 0, "RGBA", "UNSIGNED_BYTE",
           ("data", bytes((255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255))))
    nearest(s)
    corners = (("bottom left", W // 4, H // 4), ("bottom right", 3 * W // 4, H // 4),
               ("top left", W // 4, 3 * H // 4), ("top right", 3 * W // 4, 3 * H // 4))
    for what, st1 in (("its own coordinates, 0 to 1", None), ("its own coordinates, (0.75, 0.25) everywhere", (0.75, 0.25))):
        s.clear()
        quad(WAYS[0], st1)
        for where, x, y in corners:
            s.pixel("red, green, blue, white on unit 1, %s: %s" % (what, where), x, y)
    s.clear()
    quad(WAYS[2])
    for where, x, y in corners:
        s.pixel("red, green, blue, white on unit 1, glTexCoord2f alone: %s" % where, x, y)
    s.call("glBindTexture", "TEXTURE_2D", 51)

    active(0)
    s.call("glDisable", "TEXTURE_2D")
    draws("unit 1 alone, GL_REPLACE")
    s.call("glEnable", "TEXTURE_2D")
    active(1)
    s.call("glDisable", "TEXTURE_2D")
    draws("unit 0 alone, GL_REPLACE")
    s.get("unit 1 active, off: GL_TEXTURE_2D", "glGetIntegerv", "TEXTURE_2D")
    active(0)
    s.get("unit 0 active, on: GL_TEXTURE_2D", "glGetIntegerv", "TEXTURE_2D")


def suite_units2(s):
    """The second unit looked into, unit 0 set up first"""
    units_probe(s, False)


def suite_units3(s):
    """The same with unit 1 set up first, as the "units" suite does"""
    units_probe(s, True)


SUITES = {"answers": suite_answers, "env": suite_env, "draw": suite_draw, "units": suite_units, "shapes": suite_shapes,
          "units2": suite_units2, "units3": suite_units3}
CREATORS = {"answers": b"SRx1", "env": b"SRx2", "draw": b"SRx3", "units": b"SRx4", "shapes": b"SRx5",
            "units2": b"SRx6", "units3": b"SRx7"}


def script(suite):
    s = Script()
    SUITES[suite](s)
    return s


# --- The program ---

def emit_call(c, data, f, args, out_base):
    words, gpr, fpr = [], 0, 1

    def into(make):
        # A general argument: the registers r3 to r10, then the stack
        nonlocal gpr
        if gpr < 8:
            words.extend(make(3 + gpr))
        else:
            words.extend(make(0))
            words.append(stw(0, 24 + 4 * gpr, 1))
        gpr += 1

    def num(reg, v):
        v &= 0xffffffff
        if v < 0x8000:
            return [li(reg, v)]
        hi, lo = v >> 16, v & 0xffff
        return [(15 << 26) | (reg << 21) | hi, (24 << 26) | (reg << 21) | (reg << 16) | lo]   # lis, ori

    for a in args:
        if isinstance(a, float):
            words.append(t.lfs(fpr, data.const(">f", a), 2))
            fpr += 1
            gpr += 1
        elif isinstance(a, tuple) and a[0] == "d":
            words.append(t.lfd(fpr, data.const(">d", a[1]), 2))
            fpr += 1
            gpr += 2
        elif isinstance(a, tuple) and a[0] == "data":
            at = data.blob(a[1])
            into(lambda r: [addi(r, 2, at)])
        elif isinstance(a, tuple) and a[0] == "out":
            into(lambda r, a=a: [addi(r, 28, out_base + 4 * a[1])])
        else:
            into(lambda r, a=a: num(r, GL[a] if isinstance(a, str) else a))
    assert fpr <= 14 and gpr <= 12
    c.call(f, *words)


def program(suite, seconds):
    s = script(suite)
    names = ["glGetError"]
    for f, _ in s.steps:
        if f not in names:
            names.append(f)
    name = b"SheepRazor GL State " + suite.encode()
    p = t.Program(name, CREATORS[suite], [
        (b"InterfaceLib", 0, 0, t.TOOLBOX),
        (b"OpenGLLibrary", 1, 0, t.AGL + names),
    ])
    c, data = p.code, p.data
    blobs = {}

    def blob(b):
        if b not in blobs:
            blobs[b] = data.add(b)
        return blobs[b]
    data.blob = blob
    buf = data.add(MAGIC + bytes(RESULTS - len(MAGIC)) + b"\xee" * (4 * s.words))

    c(addi(11, 2, buf), stw(11, APPL_SCRATCH, 0), li(0, 1), stw(0, STAGE, 11))
    # r31 window, r30 pixel format, r29 context, r28 the answers, r27 the tick to quit at
    t.start(c, (t.AGL_RGBA, t.AGL_DOUBLEBUFFER, t.AGL_DEPTH_SIZE, 16, t.AGL_NONE), 27)
    c(addi(28, 2, buf), li(0, 2), stw(0, STAGE, 28))
    c.bc(ALWAYS, "body")
    t.finish(c)                         # Near the start, where start()'s short branches reach it
    c.label("body")
    c.call("glGetError")
    for f, args in s.steps:
        if f == "glGetError":
            c.call(f)
            c(stw(3, RESULTS + 4 * args[1], 28))
        else:
            emit_call(c, data, f, args, RESULTS)
    c(li(0, 4), stw(0, STAGE, 28))
    c.call("aglSwapBuffers", mr(3, 29))
    c.call("TickCount")
    c(addi(27, 3, 60 * seconds))
    c.label("wait")
    c.call("TickCount")
    c(cmplw(3, 27)); c.bc(BLT, "wait")
    here = 4 * len(c.words)
    c((18 << 26) | ((c.labels["end"] - here) & 0x03fffffc))     # b end: further than bc reaches
    return p


def read(port, suite):
    s = script(suite)
    sock = socket.create_connection(("127.0.0.1", port), timeout=10)
    f = sock.makefile("rw")

    def peek(addr, n):
        out = b""
        while n:
            k = min(n, 1024)
            f.write("peek 0x%x %d\n" % (addr, k)); f.flush()
            reply = f.readline().split()
            if reply[0] != "ok":
                sys.exit("peek failed: " + " ".join(reply))
            out += bytes.fromhex(reply[1])
            addr += k
            n -= k
        return out

    base = struct.unpack(">I", peek(APPL_SCRATCH, 4))[0]
    if base == 0 or base == 0xffffffff:
        sys.exit("no program: ApplScratch holds 0x%x" % base)
    b = peek(base, RESULTS + 4 * s.words)
    if b[:8] != MAGIC:
        sys.exit("no GL State program at 0x%x (another program is in front?)" % base)
    stage = struct.unpack(">I", b[STAGE:STAGE + 4])[0]
    print("stage %d (%s)" % (stage, {1: "started: no window, pixel format or context", 2: "has a context",
                                    4: "done"}.get(stage, "?")))
    at = RESULTS
    for label, kind, n in s.answers:
        raw = b[at:at + 4 * n]
        at += 4 * n
        if raw == b"\xee" * (4 * n):
            text = "not written"
        elif kind == "err":
            v = struct.unpack(">I", raw)[0]
            text = ERRORS.get(v, hex(v))
        elif kind == "rgba":
            text = "%d %d %d %d" % tuple(raw)
        elif kind == "bytes":
            text = raw.hex()
        elif kind == "float":
            text = " ".join("%g" % v for v in struct.unpack(">%df" % n, raw))
        else:
            text = " ".join("%d (0x%x)" % (v, v & 0xffffffff) for v in struct.unpack(">%di" % n, raw))
        print("%s: %s" % (label, text))


if __name__ == "__main__":
    args = sys.argv[1:]
    if "--suites" in args:
        print("\n".join(sorted(SUITES)))
        sys.exit(0)
    suite = "answers"
    if "--suite" in args:
        i = args.index("--suite")
        suite = args[i + 1]
        del args[i:i + 2]
    if suite not in SUITES:
        sys.exit("no suite %r: one of %s" % (suite, ", ".join(sorted(SUITES))))
    if args and args[0] == "--read":
        read(int(args[1]), suite)
        sys.exit(0)
    seconds = int(args[1]) if len(args) > 1 else 60
    assert 1 <= seconds <= 500
    p = program(suite, seconds)
    out = args[0] if args else p.name.decode() + ".bin"
    binary, count = t.application(p, 1 << 20)             # 1 MB partition
    with open(out, "wb") as f:
        f.write(binary)
    print("wrote", out, "with", count, "instructions and", script(suite).words, "answer words")
