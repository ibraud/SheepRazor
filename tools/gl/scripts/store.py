# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Pixel storage, pixel transfer and maps, zoom, the raster position and glBitmap"""

import struct
from glenum import *    # noqa: F403

X, Y = 40, 40                          # Where pictures are drawn and read


def clear(s):
    s.glClear(COLOR_BUFFER_BIT)


def geti(s, name, pname, n=1):
    s.glGetIntegerv(pname, s.out(name, 4 * n))


def getf(s, name, pname, n=1, kind="f", tol=1):
    s.glGetFloatv(pname, s.out(name, 4 * n, kind, tol))


def build(s):
    setup(s)
    ramp = bytes((i * 16 + i) & 0xff for i in range(16)) * 12          # 00 11 22 ...
    rgba4 = s.data(bytes([0x20, 0x60, 0xa0, 0xe0, 0xf0, 0x90, 0x50, 0x10, 0x00, 0xff, 0x80, 0x40, 0xc0, 0x30, 0x70, 0xb0]))
    grid = s.data(bytes((17 * i + 3) & 0xff for i in range(160)))

    # --- glPixelStore: what it takes, and what glGet answers ---
    for side, table in (("unpack", UNPACK), ("pack", PACK)):
        for pn, p in list(table.items()) + [("NO_SUCH", 0x0bad)]:
            n = "store.%s.%s" % (side, pn)
            geti(s, n + ".start", p)
            for v in (1, 3, 8, -1, 0):
                s.glPixelStorei(p, v)
                geti(s, n + ".%d" % v if v >= 0 else n + ".m1", p)
            s.glPixelStoref(p, 2.6)
            geti(s, n + ".f", p)
            s.glPixelStorei(p, 4 if pn == "ALIGNMENT" else 0)

    # --- Unpacking ---
    def draw(name, w, h, format_, type_, data, rw=None, rh=None):
        clear(s)
        s.glRasterPos2i(X, Y)
        s.glDrawPixels(w, h, format_, type_, data)
        read(s, name, X - 1, Y - 1, (rw or w) + 2, (rh or h) + 2)

    for name, sets in (("rowlength", [("ROW_LENGTH", 5)]), ("skip", [("SKIP_PIXELS", 2), ("SKIP_ROWS", 1)]),
                       ("align1", [("ALIGNMENT", 1)]), ("align2", [("ALIGNMENT", 2)]), ("align8", [("ALIGNMENT", 8)]),
                       ("all", [("ROW_LENGTH", 6), ("SKIP_PIXELS", 1), ("SKIP_ROWS", 2), ("ALIGNMENT", 8)]),
                       ("swap", [("SWAP_BYTES", 1)]), ("lsb", [("LSB_FIRST", 1)])):
        for pn, v in sets:
            s.glPixelStorei(UNPACK[pn], v)
        draw("unpack.%s.rgb" % name, 3, 3, RGB, UNSIGNED_BYTE, grid)
        draw("unpack.%s.l" % name, 3, 3, LUMINANCE, UNSIGNED_BYTE, grid)
        draw("unpack.%s.rgba16" % name, 3, 2, RGBA, UNSIGNED_SHORT, grid)
        draw("unpack.%s.565" % name, 3, 3, RGB, TYPES["UNSIGNED_SHORT_5_6_5"], grid)
        draw("unpack.%s.8888" % name, 3, 3, RGBA, TYPES["UNSIGNED_INT_8_8_8_8"], grid)
        draw("unpack.%s.332" % name, 3, 3, RGB, TYPES["UNSIGNED_BYTE_3_3_2"], grid)
        s.glTexImage2D(TEXTURE_2D, 0, RGBA, 2, 2, 0, RGB, UNSIGNED_BYTE, grid)
        s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("unpack.%s.tex" % name, 16, "p", 1))
        s.glTexImage2D(TEXTURE_2D, 0, RGBA, 2, 2, 0, RGBA, UNSIGNED_SHORT, grid)
        s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("unpack.%s.tex16" % name, 16, "p", 1))
        clear(s)
        s.glRasterPos2i(X, Y)
        s.glColor3f(1.0, 1.0, 1.0)
        s.glBitmap(11, 3, 0.0, 0.0, 0.0, 0.0, grid)
        read(s, "unpack.%s.bitmap" % name, X, Y, 12, 3)
        for pn, v in sets:
            s.glPixelStorei(UNPACK[pn], 4 if pn == "ALIGNMENT" else 0)
    fl = s.data(struct.pack(">16f", 0.25, 0.5, 0.75, 1.0, 1.0, 0.0, 0.5, 0.25, 0.0, 1.0, 0.125, 0.5, 0.875, 0.625, 0.375, 1.0))
    s.glPixelStorei(UNPACK["SWAP_BYTES"], 1)
    draw("unpack.swap.float", 2, 2, RGBA, FLOAT, s.data(struct.pack("<16f", 0.25, 0.5, 0.75, 1.0, 1.0, 0.0, 0.5, 0.25, 0.0, 1.0, 0.125, 0.5, 0.875, 0.625, 0.375, 1.0)))
    s.glPixelStorei(UNPACK["SWAP_BYTES"], 0)
    draw("unpack.float", 2, 2, RGBA, FLOAT, fl)

    # --- Packing: the same 3x3 picture read in every way ---
    clear(s)
    s.glRasterPos2i(X, Y)
    s.glDrawPixels(3, 3, RGB, UNSIGNED_BYTE, grid)
    for name, sets in (("plain", []), ("rowlength", [("ROW_LENGTH", 5)]), ("skip", [("SKIP_PIXELS", 2), ("SKIP_ROWS", 1)]),
                       ("align1", [("ALIGNMENT", 1)]), ("align2", [("ALIGNMENT", 2)]), ("align8", [("ALIGNMENT", 8)]),
                       ("all", [("ROW_LENGTH", 6), ("SKIP_PIXELS", 1), ("SKIP_ROWS", 2), ("ALIGNMENT", 8)]),
                       ("swap", [("SWAP_BYTES", 1)]), ("lsb", [("LSB_FIRST", 1)])):
        for pn, v in sets:
            s.glPixelStorei(PACK[pn], v)
        for tn, format_, type_ in (("rgb", RGB, UNSIGNED_BYTE), ("l", LUMINANCE, UNSIGNED_BYTE),
                                   ("rgba16", RGBA, UNSIGNED_SHORT), ("565", RGB, TYPES["UNSIGNED_SHORT_5_6_5"]),
                                   ("8888", RGBA, TYPES["UNSIGNED_INT_8_8_8_8"]), ("float", RGB, FLOAT),
                                   ("int", RGB, INT), ("byte", RGBA, BYTE), ("short", LUMINANCE_ALPHA, SHORT)):
            s.glReadPixels(X, Y, 3, 3, format_, type_, s.out("pack.%s.%s" % (name, tn), 256, "x" if tn != "float" else "s"))
        s.glTexImage2D(TEXTURE_2D, 0, RGBA, 4, 2, 0, RGBA, UNSIGNED_BYTE, grid)
        s.glGetTexImage(TEXTURE_2D, 0, RGB, UNSIGNED_BYTE, s.out("pack.%s.tex" % name, 128))
        s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_SHORT, s.out("pack.%s.tex16" % name, 256))
        for pn, v in sets:
            s.glPixelStorei(PACK[pn], 4 if pn == "ALIGNMENT" else 0)

    # --- Pixel transfer ---
    for pn, p in TRANSFER.items():
        getf(s, "transfer.start." + pn, p)
    s.glPixelTransferi(0x0bad, 1)
    s.glPixelTransferf(0x0bad, 1.0)
    s.glPixelTransferi(INDEX_SHIFT, 3)
    s.glPixelTransferf(INDEX_OFFSET, 2.7)
    s.glPixelTransferf(MAP_COLOR, 0.5)
    s.glPixelTransferi(MAP_STENCIL, 7)
    for pn in ("INDEX_SHIFT", "INDEX_OFFSET", "MAP_COLOR", "MAP_STENCIL"):
        geti(s, "transfer.set." + pn, TRANSFER[pn])
        s.glPixelTransferi(TRANSFER[pn], 0)
    s.glPixelTransferi(RED_SCALE, 2)
    getf(s, "transfer.set.RED_SCALE", RED_SCALE)
    s.glPixelTransferi(RED_SCALE, 1)

    def transfer(sets, on):
        for pn, v in sets:
            s.glPixelTransferf(TRANSFER[pn], v if on else (1.0 if pn.endswith("SCALE") else 0.0))

    for name, sets in (("scale", [("RED_SCALE", 0.5), ("GREEN_SCALE", 2.0), ("BLUE_SCALE", -1.0), ("ALPHA_SCALE", 0.25)]),
                       ("bias", [("RED_BIAS", 0.5), ("GREEN_BIAS", -0.25), ("BLUE_BIAS", 1.0), ("ALPHA_BIAS", 0.125)]),
                       ("both", [("RED_SCALE", -1.0), ("RED_BIAS", 1.0), ("GREEN_SCALE", 0.5), ("GREEN_BIAS", 0.5)])):
        transfer(sets, True)
        draw("transfer.%s.draw" % name, 2, 2, RGBA, UNSIGNED_BYTE, rgba4)
        draw("transfer.%s.drawl" % name, 2, 2, LUMINANCE, UNSIGNED_BYTE, rgba4)
        s.glTexImage2D(TEXTURE_2D, 0, RGBA, 2, 2, 0, RGBA, UNSIGNED_BYTE, rgba4)
        transfer(sets, False)
        s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("transfer.%s.tex" % name, 16, "p", 1))
        draw("transfer.%s.plain" % name, 2, 2, RGBA, UNSIGNED_BYTE, rgba4)
        s.glTexImage2D(TEXTURE_2D, 0, RGBA, 2, 2, 0, RGBA, UNSIGNED_BYTE, rgba4)
        transfer(sets, True)
        s.glReadPixels(X, Y, 2, 2, RGBA, UNSIGNED_BYTE, s.out("transfer.%s.read" % name, 16, "p", 1))
        s.glReadPixels(X, Y, 2, 2, LUMINANCE, UNSIGNED_BYTE, s.out("transfer.%s.readl" % name, 8, "p", 1))
        s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("transfer.%s.gettex" % name, 16, "p", 1))
        s.glRasterPos2i(X + 8, Y)
        s.glCopyPixels(X, Y, 2, 2, COLOR)
        transfer(sets, False)
        read(s, "transfer.%s.copy" % name, X + 8, Y, 2, 2)

    # --- Pixel maps ---
    geti(s, "map.max", MAX_PIXEL_MAP_TABLE)
    for i, (mn, m) in enumerate(PIXEL_MAPS.items()):
        geti(s, "map.size.start." + mn, 0x0cb0 + i)
        s.glGetPixelMapfv(m, s.out("map.start.fv." + mn, 8, "f", 1))
        s.glGetPixelMapuiv(m, s.out("map.start.uiv." + mn, 8))
        s.glGetPixelMapusv(m, s.out("map.start.usv." + mn, 8))
    fmap = s.data(struct.pack(">8f", 1.0, 0.75, 0.5, 0.25, 0.0, -0.5, 1.5, 0.6))
    uimap = s.data(struct.pack(">8I", 0xffffffff, 0x80000000, 0x40000000, 0, 5, 3, 0xc0000000, 0x20000000))
    usmap = s.data(struct.pack(">8H", 0xffff, 0x8000, 0x4000, 0, 5, 3, 0xc000, 0x2000))
    for mn, m in PIXEL_MAPS.items():
        for size in (0, 1, 3, 4, 8, 65536, -1):
            s.glPixelMapfv(m, size, fmap)
            geti(s, "map.size.%s.%s" % (mn, size if size >= 0 else "m1"), 0x0cb0 + list(PIXEL_MAPS).index(mn))
        s.glPixelMapfv(m, 8, fmap)
        s.glGetPixelMapfv(m, s.out("map.f.fv." + mn, 36, "f", 1))
        s.glGetPixelMapuiv(m, s.out("map.f.uiv." + mn, 36))
        s.glGetPixelMapusv(m, s.out("map.f.usv." + mn, 20))
        s.glPixelMapuiv(m, 8, uimap)
        s.glGetPixelMapfv(m, s.out("map.ui.fv." + mn, 36, "f", 1))
        s.glGetPixelMapuiv(m, s.out("map.ui.uiv." + mn, 36))
        s.glGetPixelMapusv(m, s.out("map.ui.usv." + mn, 20))
        s.glPixelMapusv(m, 8, usmap)
        s.glGetPixelMapfv(m, s.out("map.us.fv." + mn, 36, "f", 1))
        s.glGetPixelMapuiv(m, s.out("map.us.uiv." + mn, 36))
        s.glGetPixelMapusv(m, s.out("map.us.usv." + mn, 20))
    s.glPixelMapfv(0x0bad, 2, fmap)
    s.glGetPixelMapfv(0x0bad, s.room(64))
    # The maps at work: colours to colours
    for mn in ("R_TO_R", "G_TO_G", "B_TO_B", "A_TO_A"):
        s.glPixelMapfv(PIXEL_MAPS[mn], 4, fmap)
    s.glPixelTransferi(MAP_COLOR, 1)
    draw("map.color.draw", 2, 2, RGBA, UNSIGNED_BYTE, rgba4)
    s.glPixelMapfv(PIXEL_MAPS["R_TO_R"], 2, fmap)
    draw("map.color.draw2", 2, 2, RGBA, UNSIGNED_BYTE, rgba4)
    s.glTexImage2D(TEXTURE_2D, 0, RGBA, 2, 2, 0, RGBA, UNSIGNED_BYTE, rgba4)
    s.glPixelTransferi(MAP_COLOR, 0)
    s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("map.color.tex", 16, "p", 1))
    draw("map.color.off", 2, 2, RGBA, UNSIGNED_BYTE, rgba4)
    s.glPixelTransferi(MAP_COLOR, 1)
    s.glReadPixels(X, Y, 2, 2, RGBA, UNSIGNED_BYTE, s.out("map.color.read", 16, "p", 1))
    s.glPixelTransferi(MAP_COLOR, 0)
    # Indices to colours, whether or not GL_MAP_COLOR is on
    index = s.data(bytes([0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 250, 255, 3, 2, 1, 0]))
    index16 = s.data(struct.pack(">8H", 0, 1, 2, 3, 7, 258, 65535, 4))
    indexf = s.data(struct.pack(">8f", 0.0, 1.0, 2.4, 2.6, 3.5, -1.0, 7.0, 100.0))
    bits = s.data(bytes([0xa5, 0, 0, 0, 0x3c, 0, 0, 0]))
    draw("map.index.default", 4, 2, COLOR_INDEX, UNSIGNED_BYTE, index)
    s.glPixelMapfv(PIXEL_MAPS["I_TO_R"], 4, s.data(struct.pack(">4f", 0.0, 1.0, 0.5, 0.25)))
    s.glPixelMapfv(PIXEL_MAPS["I_TO_G"], 2, s.data(struct.pack(">2f", 0.25, 0.75)))
    s.glPixelMapfv(PIXEL_MAPS["I_TO_B"], 8, s.data(struct.pack(">8f", 0.0, 0.125, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875)))
    s.glPixelMapfv(PIXEL_MAPS["I_TO_A"], 1, s.data(struct.pack(">1f", 1.0)))
    draw("map.index.ubyte", 4, 3, COLOR_INDEX, UNSIGNED_BYTE, index)
    draw("map.index.ushort", 4, 2, COLOR_INDEX, UNSIGNED_SHORT, index16)
    draw("map.index.float", 4, 2, COLOR_INDEX, FLOAT, indexf)
    draw("map.index.bitmap", 8, 2, COLOR_INDEX, BITMAP, bits)
    s.glPixelTransferi(INDEX_SHIFT, 1)
    draw("map.index.shift", 4, 2, COLOR_INDEX, UNSIGNED_BYTE, index)
    s.glPixelTransferi(INDEX_SHIFT, -1)
    draw("map.index.shiftdown", 4, 2, COLOR_INDEX, UNSIGNED_BYTE, index)
    s.glPixelTransferi(INDEX_SHIFT, 0)
    s.glPixelTransferi(INDEX_OFFSET, 3)
    draw("map.index.offset", 4, 2, COLOR_INDEX, UNSIGNED_BYTE, index)
    draw("map.index.offsetbitmap", 8, 2, COLOR_INDEX, BITMAP, bits)
    s.glPixelTransferi(INDEX_OFFSET, 0)
    s.glPixelMapfv(PIXEL_MAPS["I_TO_I"], 4, s.data(struct.pack(">4f", 3.0, 2.0, 1.0, 0.0)))
    s.glPixelTransferi(MAP_COLOR, 1)
    draw("map.index.itoi", 4, 2, COLOR_INDEX, UNSIGNED_BYTE, index)
    s.glPixelTransferi(MAP_COLOR, 0)
    s.glTexImage2D(TEXTURE_2D, 0, RGBA, 4, 2, 0, COLOR_INDEX, UNSIGNED_BYTE, index)
    s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("map.index.tex", 32, "p", 1))
    s.glTexImage2D(TEXTURE_2D, 0, RGBA, 8, 2, 0, COLOR_INDEX, BITMAP, bits)
    s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("map.index.texbitmap", 64, "s"))

    # --- glPixelZoom ---
    getf(s, "zoom.start", ZOOM_X)
    for name, zx, zy in (("2", 2.0, 2.0), ("flipx", -1.0, 1.0), ("flipy", 1.0, -2.0), ("15", 1.5, 1.5),
                         ("half", 0.5, 0.5), ("zero", 0.0, 1.0), ("3x1", 3.0, 1.0), ("25", 2.5, 0.75)):
        s.glPixelZoom(zx, zy)
        clear(s)
        s.glRasterPos2i(X, Y)
        s.glDrawPixels(4, 4, RGBA, UNSIGNED_BYTE, grid)
        read(s, "zoom." + name, X - 10, Y - 10, 24, 24)
        clear(s)
        s.glRasterPos2i(X, Y)
        s.glBitmap(8, 4, 0.0, 0.0, 0.0, 0.0, grid)
        read(s, "zoom.bitmap." + name, X - 2, Y - 2, 12, 8)
    getf(s, "zoom.set", ZOOM_X)
    getf(s, "zoom.sety", ZOOM_Y)
    s.glPixelZoom(1.0, 1.0)

    # --- The raster position ---
    def raster(name):
        getf(s, "raster.%s.pos" % name, CURRENT_RASTER_POSITION, 4, "f", 2)
        geti(s, "raster.%s.valid" % name, CURRENT_RASTER_POSITION_VALID)
        getf(s, "raster.%s.color" % name, CURRENT_RASTER_COLOR, 4, "f", 5)
        getf(s, "raster.%s.tex" % name, CURRENT_RASTER_TEXTURE_COORDS, 4)
        getf(s, "raster.%s.distance" % name, CURRENT_RASTER_DISTANCE, 1)
        getf(s, "raster.%s.index" % name, CURRENT_RASTER_INDEX, 1)

    raster("start")
    s.glColor4f(0.25, 0.5, 0.75, 1.0)
    s.glTexCoord4f(0.5, 0.25, 0.125, 2.0)
    s.glRasterPos2i(10, 20)
    s.glColor4f(1.0, 1.0, 1.0, 1.0)
    s.glTexCoord4f(0.0, 0.0, 0.0, 1.0)
    raster("in")
    s.glRasterPos3f(10.5, 20.25, -0.5)
    raster("3f")
    s.glRasterPos4f(100.0, 50.0, 0.0, 2.0)
    raster("4f")
    s.glRasterPos2i(-5, 20)
    raster("left")
    clear(s)
    s.glDrawPixels(2, 2, RGBA, UNSIGNED_BYTE, rgba4)
    s.glBitmap(8, 2, 0.0, 0.0, 30.0, 5.0, grid)
    raster("left.moved")
    read(s, "raster.left.drawn", 0, 18, 32, 12)
    s.glRasterPos3f(10.0, 20.0, 2.0)
    raster("far")
    s.glRasterPos2i(320, 240)
    raster("corner")
    s.glRasterPos2i(321, 240)
    raster("past")
    # Valid, then moved out of the window: the picture is cut at the edge
    s.glRasterPos2i(0, 30)
    s.glBitmap(0, 0, 0.0, 0.0, -2.0, -0.0, 0)
    raster("moved")
    clear(s)
    s.glDrawPixels(4, 4, RGBA, UNSIGNED_BYTE, grid)
    read(s, "raster.moved.drawn", 0, 29, 6, 6)
    s.glBitmap(0, 0, 0.0, 0.0, 2.5, 0.25, 0)
    raster("moved.frac")
    s.glBitmap(-1, 2, 0.0, 0.0, 0.0, 0.0, grid)
    s.glBitmap(2, -1, 0.0, 0.0, 0.0, 0.0, grid)
    s.glDrawPixels(-1, 2, RGBA, UNSIGNED_BYTE, grid)
    s.glDrawPixels(2, -1, RGBA, UNSIGNED_BYTE, grid)
    s.glDrawPixels(2, 2, 0x0bad, UNSIGNED_BYTE, grid)
    s.glDrawPixels(2, 2, RGBA, 0x0bad, grid)
    s.glDrawPixels(2, 2, RGBA, DOUBLE, grid)
    s.glReadPixels(0, 0, -1, 2, RGBA, UNSIGNED_BYTE, s.room(64))
    s.glReadPixels(0, 0, 2, 2, 0x0bad, UNSIGNED_BYTE, s.room(64))
    s.glReadPixels(0, 0, 2, 2, RGBA, 0x0bad, s.room(64))
    s.glReadPixels(0, 0, 2, 2, RGBA, DOUBLE, s.room(64))
    s.glRasterPos2f(10.4, 20.6)
    clear(s)
    s.glDrawPixels(2, 2, RGBA, UNSIGNED_BYTE, rgba4)
    read(s, "raster.frac.drawn", 9, 19, 5, 5)
    s.glRasterPos2f(10.5, 20.5)
    clear(s)
    s.glDrawPixels(2, 2, RGBA, UNSIGNED_BYTE, rgba4)
    read(s, "raster.half.drawn", 9, 19, 5, 5, 255)

    # --- glBitmap ---
    glyph = s.data(bytes([0xff, 0x81, 0xbd, 0xa5, 0xa1, 0xbd, 0x81, 0x7e]))
    glyph4 = s.data(bytes([0xff, 0, 0, 0, 0x81, 0, 0, 0, 0xbd, 0, 0, 0, 0xa5, 0, 0, 0, 0xa1, 0, 0, 0, 0xbd, 0, 0, 0,
                           0x81, 0, 0, 0, 0x7e, 0, 0, 0]))

    def bitmap(name, xo=0.0, yo=0.0, before=None, after=None):
        clear(s)
        s.glColor4f(1.0, 0.5, 0.25, 0.5)
        s.glRasterPos2i(X, Y)
        if before:
            before()
        s.glBitmap(8, 8, xo, yo, 10.0, 1.0, glyph4)
        if after:
            after()
        read(s, "bitmap." + name, X - 4, Y - 4, 16, 16)

    bitmap("plain")
    getf(s, "bitmap.plain.pos", CURRENT_RASTER_POSITION, 4, "f", 2)
    bitmap("origin", 2.0, 3.0)
    bitmap("originfrac", 2.5, -1.25)
    bitmap("blend", 0.0, 0.0, lambda: (s.glEnable(BLEND), s.glBlendFunc(SRC_ALPHA, ONE)), lambda: s.glDisable(BLEND))
    bitmap("alphatest", 0.0, 0.0, lambda: (s.glEnable(ALPHA_TEST), s.glAlphaFunc(GREATER, 0.75)),
           lambda: s.glDisable(ALPHA_TEST))
    bitmap("scissor", 0.0, 0.0, lambda: (s.glEnable(SCISSOR_TEST), s.glScissor(X + 2, Y + 2, 4, 3)),
           lambda: s.glDisable(SCISSOR_TEST))
    bitmap("mask", 0.0, 0.0, lambda: s.glColorMask(1, 0, 1, 1), lambda: s.glColorMask(1, 1, 1, 1))
    bitmap("latecolor", 0.0, 0.0, lambda: s.glColor4f(0.0, 1.0, 0.0, 1.0))
    # A texture is on: fragments of bitmaps and pictures are textured with the raster position's coordinates
    s.glTexImage2D(TEXTURE_2D, 0, RGBA, 2, 2, 0, RGBA, UNSIGNED_BYTE, rgba4)
    s.glTexParameteri(TEXTURE_2D, TEXTURE_MIN_FILTER, NEAREST)
    s.glTexParameteri(TEXTURE_2D, TEXTURE_MAG_FILTER, NEAREST)
    s.glTexEnvi(TEXTURE_ENV, TEXTURE_ENV_MODE, REPLACE)
    bitmap("textured", 0.0, 0.0, lambda: s.glEnable(TEXTURE_2D), lambda: s.glDisable(TEXTURE_2D))
    s.glEnable(TEXTURE_2D)
    draw("draw.textured", 2, 2, RGBA, UNSIGNED_BYTE, grid)
    s.glDisable(TEXTURE_2D)
    # glDrawPixels with the fragment tests
    s.glEnable(BLEND)
    s.glBlendFunc(SRC_ALPHA, ONE_MINUS_SRC_ALPHA)
    s.glClearColor(0.5, 0.5, 0.5, 0.5)
    draw("draw.blend", 2, 2, RGBA, UNSIGNED_BYTE, rgba4)
    s.glDisable(BLEND)
    s.glEnable(ALPHA_TEST)
    s.glAlphaFunc(GREATER, 0.5)
    draw("draw.alphatest", 2, 2, RGBA, UNSIGNED_BYTE, rgba4)
    s.glDisable(ALPHA_TEST)
    s.glEnable(SCISSOR_TEST)
    s.glScissor(X + 1, Y, 4, 1)
    draw("draw.scissor", 3, 3, RGB, UNSIGNED_BYTE, grid)
    s.glDisable(SCISSOR_TEST)
    s.glColorMask(0, 1, 0, 1)
    draw("draw.mask", 2, 2, RGBA, UNSIGNED_BYTE, rgba4)
    s.glColorMask(1, 1, 1, 1)
    s.glClearColor(0.0, 0.0, 0.0, 0.0)
    s.glEnable(DEPTH_TEST)
    s.glClear(DEPTH_BUFFER_BIT)
    s.glRasterPos3f(float(X), float(Y), 0.5)
    s.glDrawPixels(2, 2, RGBA, UNSIGNED_BYTE, rgba4)
    s.glRasterPos3f(float(X + 1), float(Y), 0.0)
    s.glDrawPixels(2, 2, RGB, UNSIGNED_BYTE, grid)
    read(s, "draw.depth", X - 1, Y - 1, 5, 4)
    s.glDisable(DEPTH_TEST)
