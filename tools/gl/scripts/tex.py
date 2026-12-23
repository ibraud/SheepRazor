# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Texture images: internal formats, conversions, 1D, borders, proxies, glGetTexImage and the glCopyTex calls"""

import struct
from glenum import *    # noqa: F403

LEVEL = (TEXTURE_WIDTH, TEXTURE_HEIGHT, TEXTURE_INTERNAL_FORMAT, TEXTURE_BORDER, TEXTURE_RED_SIZE,
         TEXTURE_GREEN_SIZE, TEXTURE_BLUE_SIZE, TEXTURE_ALPHA_SIZE, TEXTURE_LUMINANCE_SIZE, TEXTURE_INTENSITY_SIZE)


def level(s, name, target=TEXTURE_2D, lvl=0):
    o = s.out(name, 4 * len(LEVEL))
    for i, p in enumerate(LEVEL):
        s.glGetTexLevelParameteriv(target, lvl, p, o + 4 * i)


def build(s):
    setup(s)
    rgba4 = s.data(bytes([0x20, 0x60, 0xa0, 0xe0, 0xf0, 0x90, 0x50, 0x10, 0x00, 0xff, 0x80, 0x40, 0xc0, 0x30, 0x70, 0xb0]))
    grid = s.data(bytes((17 * i + 3) & 0xff for i in range(400)))
    level(s, "level.start")
    level(s, "level.start.1d", TEXTURE_1D)
    s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("getteximage.start", 16))

    # --- Internal formats: what each keeps and says ---
    for fn, internal in INTERNAL.items():
        s.glTexImage2D(TEXTURE_2D, 0, RGBA, 1, 1, 0, RGBA, UNSIGNED_BYTE, rgba4)
        s.glTexImage2D(TEXTURE_2D, 0, internal, 2, 2, 0, RGBA, UNSIGNED_BYTE, rgba4)
        level(s, "internal.%s.level" % fn)
        s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("internal.%s.rgba" % fn, 16, "p", 40))
    s.glGetTexLevelParameteriv(TEXTURE_2D, 0, 0x0bad, s.room(16))
    s.glGetTexLevelParameteriv(0x0bad, 0, TEXTURE_WIDTH, s.room(16))
    s.glGetTexLevelParameteriv(TEXTURE_2D, -1, TEXTURE_WIDTH, s.room(16))
    s.glGetTexLevelParameteriv(TEXTURE_2D, 40, TEXTURE_WIDTH, s.out("level.40", 4))
    s.glGetTexLevelParameteriv(TEXTURE_2D, 5, TEXTURE_WIDTH, s.out("level.5", 4))
    s.glGetTexLevelParameterfv(TEXTURE_2D, 0, TEXTURE_WIDTH, s.out("level.f", 4, "f", 1))

    # --- Conversions: each format of image into each base format, and out again in each format ---
    bases = dict(ALPHA=ALPHA, LUMINANCE=LUMINANCE, LUMINANCE_ALPHA=LUMINANCE_ALPHA, INTENSITY=INTERNAL["INTENSITY"],
                 RGB=RGB, RGBA=RGBA)
    sources = dict(RED=RED, GREEN=GREEN, BLUE=BLUE, ALPHA=ALPHA, LUMINANCE=LUMINANCE, LUMINANCE_ALPHA=LUMINANCE_ALPHA,
                   RGB=RGB, RGBA=RGBA, BGRA=BGRA, ABGR_EXT=ABGR_EXT)
    s.glPixelStorei(UNPACK["ALIGNMENT"], 1)
    s.glPixelStorei(PACK["ALIGNMENT"], 1)
    for bn, base in bases.items():
        for sn, source in sources.items():
            s.glTexImage2D(TEXTURE_2D, 0, base, 2, 2, 0, source, UNSIGNED_BYTE, rgba4)
            s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("convert.%s.%s" % (bn, sn), 16, "p", 1))
        s.glTexImage2D(TEXTURE_2D, 0, base, 2, 2, 0, RGBA, UNSIGNED_BYTE, rgba4)
        for sn, source in list(sources.items()) + [("BGR", BGR), ("COLOR_INDEX", COLOR_INDEX), ("DEPTH_COMPONENT", DEPTH_COMPONENT),
                                                   ("STENCIL_INDEX", STENCIL_INDEX)]:
            s.glGetTexImage(TEXTURE_2D, 0, source, UNSIGNED_BYTE, s.out("get.%s.%s" % (bn, sn), 16, "p", 1))
    s.glTexImage2D(TEXTURE_2D, 0, RGBA, 2, 2, 0, RGBA, UNSIGNED_BYTE, rgba4)
    for tn, type_ in TYPES.items():
        s.glGetTexImage(TEXTURE_2D, 0, RGBA, type_, s.out("get.type." + tn, 64, "s" if type_ == FLOAT else "x"))
    s.glGetTexImage(TEXTURE_2D, 0, RGB, TYPES["UNSIGNED_SHORT_5_6_5"], s.out("get.type.rgb565", 16))
    s.glGetTexImage(TEXTURE_2D, 0, RGBA, FLOAT, s.out("get.float", 64, "f", 5))
    s.glGetTexImage(TEXTURE_2D, 1, RGBA, UNSIGNED_BYTE, s.out("get.level1", 16))
    s.glGetTexImage(TEXTURE_2D, -1, RGBA, UNSIGNED_BYTE, s.room(16))
    s.glGetTexImage(TEXTURE_2D, 40, RGBA, UNSIGNED_BYTE, s.room(16))
    s.glGetTexImage(0x0bad, 0, RGBA, UNSIGNED_BYTE, s.room(16))
    s.glGetTexImage(PROXY_TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.room(16))
    s.glGetTexImage(TEXTURE_2D, 0, 0x0bad, UNSIGNED_BYTE, s.room(16))
    s.glGetTexImage(TEXTURE_2D, 0, RGBA, 0x0bad, s.room(16))

    # --- Sizes, levels and errors of glTexImage2D and glTexSubImage2D ---
    for name, args in (("w3", (0, RGBA, 3, 2, 0)), ("h3", (0, RGBA, 2, 3, 0)), ("neg", (0, RGBA, -1, 2, 0)),
                       ("w0", (0, RGBA, 0, 2, 0)), ("h0", (0, RGBA, 2, 0, 0)), ("big", (0, RGBA, 2048, 2, 0)),
                       ("max", (0, RGBA, 1024, 1, 0)), ("levelneg", (-1, RGBA, 2, 2, 0)), ("level11", (11, RGBA, 1, 1, 0)),
                       ("level10", (10, RGBA, 1, 1, 0)), ("level1", (1, RGBA, 4, 4, 0)), ("border2", (0, RGBA, 4, 4, 2)),
                       ("borderneg", (0, RGBA, 4, 4, -1)), ("border1bad", (0, RGBA, 4, 4, 1)),
                       ("border1", (0, RGBA, 6, 6, 1)), ("null", (0, RGBA, 4, 4, 0))):
        s.glTexImage2D(TEXTURE_2D, 0, RGBA, 2, 2, 0, RGBA, UNSIGNED_BYTE, rgba4)
        s.glTexImage2D(TEXTURE_2D, args[0], args[1], args[2], args[3], args[4], RGBA, UNSIGNED_BYTE,
                       0 if name == "null" else grid)
        level(s, "size.%s.level" % name, TEXTURE_2D, max(args[0], 0) if args[0] < 11 else 0)
    s.glTexImage2D(0x0bad, 0, RGBA, 2, 2, 0, RGBA, UNSIGNED_BYTE, rgba4)
    s.glTexImage2D(TEXTURE_1D, 0, RGBA, 2, 2, 0, RGBA, UNSIGNED_BYTE, rgba4)
    s.glTexImage2D(TEXTURE_2D, 0, RGBA, 4, 4, 0, RGBA, UNSIGNED_BYTE, grid)
    for name, args in (("in", (0, 1, 1, 2, 2)), ("edge", (0, 2, 2, 2, 2)), ("over", (0, 3, 3, 2, 2)), ("negx", (0, -1, 0, 2, 2)),
                       ("negw", (0, 0, 0, -1, 2)), ("zero", (0, 0, 0, 0, 0)), ("level1", (1, 0, 0, 1, 1)),
                       ("levelneg", (-1, 0, 0, 1, 1))):
        s.glTexSubImage2D(TEXTURE_2D, args[0], args[1], args[2], args[3], args[4], RGBA, UNSIGNED_BYTE, rgba4)
        s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("sub.%s" % name, 64))
    s.glTexSubImage2D(TEXTURE_2D, 0, 0, 0, 2, 2, LUMINANCE, UNSIGNED_BYTE, rgba4)
    s.glTexSubImage2D(TEXTURE_2D, 0, 2, 0, 2, 2, RGB, TYPES["UNSIGNED_SHORT_5_6_5"], rgba4)
    s.glTexSubImage2D(TEXTURE_2D, 0, 0, 2, 2, 2, COLOR_INDEX, UNSIGNED_BYTE, rgba4)
    s.glTexSubImage2D(TEXTURE_2D, 0, 2, 2, 2, 2, 0x0bad, UNSIGNED_BYTE, rgba4)
    s.glTexSubImage2D(TEXTURE_2D, 0, 2, 2, 2, 2, RGB, TYPES["UNSIGNED_SHORT_4_4_4_4"], rgba4)
    s.glTexSubImage2D(TEXTURE_2D, 0, 2, 2, 2, 2, DEPTH_COMPONENT, UNSIGNED_BYTE, rgba4)
    s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("sub.formats", 64, "p", 1))
    s.glTexSubImage2D(0x0bad, 0, 0, 0, 2, 2, RGBA, UNSIGNED_BYTE, rgba4)
    # A border: the image with it, its size, and the part glTexSubImage2D reaches
    s.glTexImage2D(TEXTURE_2D, 0, RGBA, 6, 6, 1, RGBA, UNSIGNED_BYTE, grid)
    s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("border.get", 180, "s"))
    s.glTexSubImage2D(TEXTURE_2D, 0, -1, -1, 2, 2, RGBA, UNSIGNED_BYTE, rgba4)
    s.glTexSubImage2D(TEXTURE_2D, 0, -2, 0, 2, 2, RGBA, UNSIGNED_BYTE, rgba4)
    s.glTexSubImage2D(TEXTURE_2D, 0, 4, 4, 1, 1, RGBA, UNSIGNED_BYTE, rgba4)
    s.glTexSubImage2D(TEXTURE_2D, 0, 4, 4, 2, 2, RGBA, UNSIGNED_BYTE, rgba4)
    s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("border.sub", 180, "s"))

    # --- Proxies ---
    for name, target, args in (("ok", PROXY_TEXTURE_2D, (0, RGBA, 64, 32, 0)), ("big", PROXY_TEXTURE_2D, (0, RGBA, 4096, 4096, 0)),
                               ("max", PROXY_TEXTURE_2D, (0, RGBA, 1024, 1024, 0)), ("w3", PROXY_TEXTURE_2D, (0, RGBA, 3, 2, 0)),
                               ("neg", PROXY_TEXTURE_2D, (0, RGBA, -1, 2, 0)), ("border", PROXY_TEXTURE_2D, (0, RGBA, 6, 6, 1)),
                               ("border2", PROXY_TEXTURE_2D, (0, RGBA, 4, 4, 2)), ("level1", PROXY_TEXTURE_2D, (1, RGBA, 16, 16, 0)),
                               ("level11", PROXY_TEXTURE_2D, (11, RGBA, 1, 1, 0)), ("badinternal", PROXY_TEXTURE_2D, (0, 0x0bad, 4, 4, 0)),
                               ("l8", PROXY_TEXTURE_2D, (0, INTERNAL["LUMINANCE8"], 8, 8, 0)),
                               ("rgb5", PROXY_TEXTURE_2D, (0, INTERNAL["RGB5"], 8, 8, 0))):
        s.glTexImage2D(target, args[0], args[1], args[2], args[3], args[4], RGBA, UNSIGNED_BYTE, 0)
        level(s, "proxy.%s.level" % name, target, args[0] if 0 <= args[0] < 11 else 0)
    s.glTexImage2D(PROXY_TEXTURE_2D, 0, RGBA, 4, 4, 0, 0x0bad, UNSIGNED_BYTE, 0)
    s.glTexImage2D(PROXY_TEXTURE_2D, 0, RGBA, 4, 4, 0, RGB, TYPES["UNSIGNED_SHORT_4_4_4_4"], 0)
    level(s, "proxy.badformat.level", PROXY_TEXTURE_2D)
    s.glTexImage1D(PROXY_TEXTURE_1D, 0, RGB, 64, 0, RGBA, UNSIGNED_BYTE, 0)
    level(s, "proxy.1d.level", PROXY_TEXTURE_1D)
    s.glTexImage1D(PROXY_TEXTURE_1D, 0, RGB, 4096, 0, RGBA, UNSIGNED_BYTE, 0)
    level(s, "proxy.1d.big.level", PROXY_TEXTURE_1D)
    s.glTexImage1D(PROXY_TEXTURE_2D, 0, RGB, 64, 0, RGBA, UNSIGNED_BYTE, 0)
    s.glTexSubImage2D(PROXY_TEXTURE_2D, 0, 0, 0, 2, 2, RGBA, UNSIGNED_BYTE, rgba4)
    s.glBindTexture(PROXY_TEXTURE_2D, 3)
    s.glTexParameteri(PROXY_TEXTURE_2D, TEXTURE_MIN_FILTER, NEAREST)

    # --- 1D textures ---
    def tex1d(name):
        s.glGetTexImage(TEXTURE_1D, 0, RGBA, UNSIGNED_BYTE, s.out(name, 32, "p", 1))

    geti = lambda name, p: s.glGetIntegerv(p, s.out(name, 4))    # noqa: E731
    geti("1d.binding.start", TEXTURE_BINDING_1D)
    s.glTexImage1D(TEXTURE_1D, 0, RGBA, 4, 0, RGBA, UNSIGNED_BYTE, rgba4)
    level(s, "1d.level")
    level(s, "1d.level.1d", TEXTURE_1D)
    tex1d("1d.get")
    s.glTexSubImage1D(TEXTURE_1D, 0, 1, 2, RGBA, UNSIGNED_BYTE, grid)
    tex1d("1d.sub")
    s.glTexSubImage1D(TEXTURE_1D, 0, 3, 2, RGBA, UNSIGNED_BYTE, grid)
    s.glTexSubImage1D(TEXTURE_1D, 0, -1, 2, RGBA, UNSIGNED_BYTE, grid)
    s.glTexSubImage1D(TEXTURE_1D, 1, 0, 1, RGBA, UNSIGNED_BYTE, grid)
    s.glTexSubImage1D(TEXTURE_2D, 0, 0, 1, RGBA, UNSIGNED_BYTE, grid)
    for name, args in (("w3", (0, RGBA, 3, 0)), ("neg", (0, RGBA, -1, 0)), ("big", (0, RGBA, 2048, 0)), ("border", (0, RGBA, 6, 1)),
                       ("border2", (0, RGBA, 4, 2)), ("level1", (1, RGBA, 2, 0)), ("badinternal", (0, 0x0bad, 4, 0)),
                       ("lum", (0, LUMINANCE, 4, 0)), ("w0", (0, RGBA, 0, 0))):
        s.glTexImage1D(TEXTURE_1D, args[0], args[1], args[2], args[3], RGBA, UNSIGNED_BYTE, grid)
        level(s, "1d.%s.level" % name, TEXTURE_1D, args[0])
        tex1d("1d.%s.get" % name)
    s.glTexImage1D(TEXTURE_2D, 0, RGBA, 4, 0, RGBA, UNSIGNED_BYTE, rgba4)
    s.glTexImage1D(TEXTURE_1D, 0, RGBA, 4, 0, RGB, TYPES["UNSIGNED_SHORT_4_4_4_4"], rgba4)
    s.glTexImage1D(TEXTURE_1D, 0, RGBA, 4, 0, RGBA, TYPES["UNSIGNED_SHORT_4_4_4_4"], rgba4)
    tex1d("1d.4444.get")
    s.glGenTextures(2, s.out("1d.names", 8, "s"))
    s.glBindTexture(TEXTURE_1D, 21)
    geti("1d.binding", TEXTURE_BINDING_1D)
    geti("1d.binding2d", TEXTURE_BINDING_2D)
    s.glIsTexture(21)
    s.glBindTexture(TEXTURE_2D, 21)
    s.glBindTexture(TEXTURE_2D, 22)
    s.glBindTexture(TEXTURE_1D, 22)
    geti("1d.binding.after", TEXTURE_BINDING_1D)
    geti("1d.binding2d.after", TEXTURE_BINDING_2D)
    s.glBindTexture(TEXTURE_2D, 0)
    s.glBindTexture(TEXTURE_1D, 0)
    params = (TEXTURE_MAG_FILTER, TEXTURE_MIN_FILTER, TEXTURE_WRAP_S, TEXTURE_WRAP_T, TEXTURE_PRIORITY, TEXTURE_RESIDENT)
    o = s.out("1d.params.start", 4 * len(params))
    for i, p in enumerate(params):
        s.glGetTexParameteriv(TEXTURE_1D, p, o + 4 * i)
    s.glTexParameteri(TEXTURE_1D, TEXTURE_MIN_FILTER, NEAREST)
    s.glTexParameteri(TEXTURE_1D, TEXTURE_MAG_FILTER, NEAREST)
    s.glTexParameteri(TEXTURE_1D, TEXTURE_WRAP_S, CLAMP)
    s.glTexParameteri(TEXTURE_1D, TEXTURE_WRAP_T, CLAMP)
    s.glTexParameteri(TEXTURE_1D, 0x0bad, CLAMP)
    s.glTexParameteri(TEXTURE_1D, TEXTURE_MIN_FILTER, 0x0bad)
    o = s.out("1d.params.set", 4 * len(params))
    for i, p in enumerate(params):
        s.glGetTexParameteriv(TEXTURE_1D, p, o + 4 * i)
    s.glGetTexParameterfv(TEXTURE_1D, TEXTURE_BORDER_COLOR, s.out("1d.bordercolor", 16, "f", 1))
    o = s.out("2d.params", 4 * len(params))
    for i, p in enumerate(params):
        s.glGetTexParameteriv(TEXTURE_2D, p, o + 4 * i)
    # Drawn: a quad with the 1D texture; then with a 2D texture on as well, which wins
    s.glTexImage1D(TEXTURE_1D, 0, RGBA, 4, 0, RGBA, UNSIGNED_BYTE, rgba4)
    s.glTexImage2D(TEXTURE_2D, 0, RGBA, 2, 2, 0, RGBA, UNSIGNED_BYTE, grid)
    s.glTexParameteri(TEXTURE_2D, TEXTURE_MIN_FILTER, NEAREST)
    s.glTexParameteri(TEXTURE_2D, TEXTURE_MAG_FILTER, NEAREST)
    s.glTexEnvi(TEXTURE_ENV, TEXTURE_ENV_MODE, REPLACE)

    def quad(name, s0=0.0, s1=1.0, t0=0.0, t1=1.0):
        s.glClear(COLOR_BUFFER_BIT)
        s.glBegin(QUADS)
        for x, y, u, v in ((40, 40, s0, t0), (48, 40, s1, t0), (48, 44, s1, t1), (40, 44, s0, t1)):
            s.glTexCoord2f(u, v)
            s.glVertex2i(x, y)
        s.glEnd()
        read(s, name, 39, 39, 10, 6)

    s.glEnable(TEXTURE_1D)
    s.glIsEnabled(TEXTURE_1D)
    quad("1d.quad")
    quad("1d.quad.t", 0.0, 1.0, 5.25, 9.5)
    quad("1d.quad.clamp", -0.5, 1.5)
    s.glEnable(TEXTURE_2D)
    quad("1d.quad.both")
    s.glDisable(TEXTURE_1D)
    s.glIsEnabled(TEXTURE_1D)
    quad("2d.quad")
    s.glDisable(TEXTURE_2D)
    quad("none.quad")

    # --- A bordered texture drawn: GL_CLAMP with nearest and linear sampling ---
    s.glEnable(TEXTURE_2D)
    s.glTexImage2D(TEXTURE_2D, 0, RGBA, 4, 4, 1, RGBA, UNSIGNED_BYTE, grid)
    s.glTexParameteri(TEXTURE_2D, TEXTURE_WRAP_S, CLAMP)
    s.glTexParameteri(TEXTURE_2D, TEXTURE_WRAP_T, CLAMP)
    quad("border.quad.nearest", -0.5, 1.5)
    s.glTexParameteri(TEXTURE_2D, TEXTURE_MAG_FILTER, LINEAR)
    s.glTexParameteri(TEXTURE_2D, TEXTURE_MIN_FILTER, LINEAR)
    quad("border.quad.linear", -0.5, 1.5)
    s.glTexImage2D(TEXTURE_2D, 0, RGBA, 2, 2, 0, RGBA, UNSIGNED_BYTE, grid)
    s.glTexParameterfv(TEXTURE_2D, TEXTURE_BORDER_COLOR, s.data(struct.pack(">4f", 1.0, 0.0, 1.0, 1.0)))
    quad("bordercolor.quad.linear", -0.5, 1.5)
    s.glTexParameteri(TEXTURE_2D, TEXTURE_MAG_FILTER, NEAREST)
    s.glTexParameteri(TEXTURE_2D, TEXTURE_MIN_FILTER, NEAREST)
    quad("bordercolor.quad.nearest", -0.5, 1.5)
    s.glTexParameteri(TEXTURE_2D, TEXTURE_WRAP_S, REPEAT)
    s.glTexParameteri(TEXTURE_2D, TEXTURE_WRAP_T, REPEAT)
    s.glDisable(TEXTURE_2D)

    # --- glCopyTexImage and glCopyTexSubImage: from a known picture at (64, 64) ---
    s.glClearColor(0.25, 0.5, 0.75, 1.0)
    s.glClear(COLOR_BUFFER_BIT)
    s.glRasterPos2i(64, 64)
    s.glDrawPixels(8, 8, RGBA, UNSIGNED_BYTE, grid)
    for bn, base in list(bases.items()) + [("ONE", 1), ("THREE", 3), ("FOUR", 4), ("RGB5", INTERNAL["RGB5"]),
                                           ("NO_SUCH", 0x0bad), ("ZERO", 0), ("BGRA", BGRA)]:
        s.glTexImage2D(TEXTURE_2D, 0, RGBA, 2, 2, 0, RGBA, UNSIGNED_BYTE, rgba4)
        s.glCopyTexImage2D(TEXTURE_2D, 0, base, 64, 64, 4, 2, 0)
        level(s, "copy.%s.level" % bn)
        s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("copy.%s.get" % bn, 64, "p", 1))
    for name, args in (("w3", (0, RGBA, 64, 64, 3, 2, 0)), ("neg", (0, RGBA, 64, 64, -1, 2, 0)), ("border", (0, RGBA, 63, 63, 6, 6, 1)),
                       ("border2", (0, RGBA, 64, 64, 4, 4, 2)), ("level1", (1, RGBA, 64, 64, 1, 1, 0)),
                       ("levelneg", (-1, RGBA, 64, 64, 2, 2, 0)), ("big", (0, RGBA, 0, 0, 2048, 2, 0))):
        s.glTexImage2D(TEXTURE_2D, 0, RGBA, 2, 2, 0, RGBA, UNSIGNED_BYTE, rgba4)
        s.glCopyTexImage2D(TEXTURE_2D, *args)
        level(s, "copy.%s.level" % name, TEXTURE_2D, max(args[0], 0))
    s.glCopyTexImage2D(0x0bad, 0, RGBA, 64, 64, 4, 4, 0)
    s.glCopyTexImage2D(PROXY_TEXTURE_2D, 0, RGBA, 64, 64, 4, 4, 0)
    s.glCopyTexImage2D(TEXTURE_1D, 0, RGBA, 64, 64, 4, 4, 0)
    s.glTexImage2D(TEXTURE_2D, 0, RGBA, 4, 4, 0, RGBA, UNSIGNED_BYTE, 0)
    s.glTexImage2D(TEXTURE_2D, 0, RGBA, 4, 4, 0, RGBA, UNSIGNED_BYTE, grid)
    for name, args in (("in", (0, 1, 1, 64, 64, 2, 2)), ("edge", (0, 2, 2, 66, 66, 2, 2)), ("over", (0, 3, 3, 64, 64, 2, 2)),
                       ("negx", (0, -1, 0, 64, 64, 2, 2)), ("negw", (0, 0, 0, 64, 64, -1, 2)), ("zero", (0, 0, 0, 64, 64, 0, 0)),
                       ("level1", (1, 0, 0, 64, 64, 1, 1))):
        s.glCopyTexSubImage2D(TEXTURE_2D, *args)
        s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("copysub.%s" % name, 64, "p", 1))
    s.glCopyTexSubImage2D(0x0bad, 0, 0, 0, 64, 64, 2, 2)
    s.glCopyTexSubImage2D(TEXTURE_1D, 0, 0, 0, 64, 64, 2, 2)
    s.glBindTexture(TEXTURE_2D, 30)
    s.glCopyTexSubImage2D(TEXTURE_2D, 0, 0, 0, 64, 64, 2, 2)
    s.glTexSubImage2D(TEXTURE_2D, 0, 0, 0, 2, 2, RGBA, UNSIGNED_BYTE, rgba4)
    s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("undefined.get", 16))
    level(s, "undefined.level")
    s.glBindTexture(TEXTURE_2D, 0)
    s.glCopyTexImage1D(TEXTURE_1D, 0, RGBA, 64, 65, 8, 0)
    level(s, "copy1d.level", TEXTURE_1D)
    tex1d("copy1d.get")
    s.glCopyTexSubImage1D(TEXTURE_1D, 0, 2, 66, 67, 4)
    tex1d("copy1d.sub")
    s.glCopyTexSubImage1D(TEXTURE_1D, 0, 6, 64, 64, 4)
    s.glCopyTexSubImage1D(TEXTURE_2D, 0, 0, 64, 64, 4)
    s.glCopyTexImage1D(TEXTURE_2D, 0, RGBA, 64, 64, 8, 0)
    s.glCopyTexImage1D(TEXTURE_1D, 0, RGBA, 64, 64, 6, 0)
    s.glCopyTexImage1D(TEXTURE_1D, 0, LUMINANCE, 64, 64, 4, 0)
    tex1d("copy1d.lum")
    # With pixel transfer: the copy goes through it
    s.glPixelTransferf(RED_SCALE, 0.5)
    s.glPixelTransferf(GREEN_BIAS, 0.5)
    s.glCopyTexImage2D(TEXTURE_2D, 0, RGBA, 64, 64, 2, 2, 0)
    s.glPixelTransferf(RED_SCALE, 1.0)
    s.glPixelTransferf(GREEN_BIAS, 0.0)
    s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("copy.transfer.get", 16, "p", 1))
    # The copy takes the read buffer; a part outside the window is undefined
    s.glCopyTexImage2D(TEXTURE_2D, 0, RGBA, -1, 64, 2, 2, 0)
    s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("copy.outside.get", 16, "s"))
