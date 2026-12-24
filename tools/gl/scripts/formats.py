# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Every pixel format with every type, in glTexImage2D, glDrawPixels and glReadPixels"""

import struct
from glenum import *    # noqa: F403


def image(type_):
    """Two rows of room for two pixels of four values each, of a type"""
    if type_ == FLOAT:
        v = [0.25, 0.5, 0.75, 1.0, 1.5, -0.5, 0.125, 0.0] * 2 + [1.0, 0.0, 0.375, 0.625, 0.875, 0.2, 0.4, 0.6] * 2
        return struct.pack(">32f", *v)
    if type_ == BITMAP:
        return bytes([0x5a, 0xc3, 0x3c, 0xa5] * 8)
    # Bytes that tell the values and their order apart, some of them negative as signed values
    return bytes((37 + 59 * i) & 0xff for i in range(64))


def build(s):
    setup(s)
    # Something of every channel to read back
    known = s.data(bytes([0x20, 0x60, 0xa0, 0xe0, 0xf0, 0x90, 0x50, 0x10, 0x00, 0xff, 0x80, 0x40, 0xc0, 0x30, 0x70, 0xb0]))
    s.glRasterPos2i(8, 8)
    s.glDrawPixels(2, 2, RGBA, UNSIGNED_BYTE, known)
    read(s, "known", 8, 8, 2, 2)
    images = {}
    for tn, type_ in TYPES.items():
        images[type_] = s.data(image(type_))
    for fn, format_ in FORMATS.items():
        for tn, type_ in TYPES.items():
            n = "%s.%s" % (fn, tn)
            s.glTexImage2D(TEXTURE_2D, 0, RGBA, 2, 2, 0, RGBA, UNSIGNED_BYTE, known)
            s.glTexImage2D(TEXTURE_2D, 0, RGBA, 2, 2, 0, format_, type_, images[type_])
            s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("tex." + n, 16, "p", 1))
            s.glRasterPos2i(16, 8)
            s.glDrawPixels(2, 2, format_, type_, images[type_])
            read(s, "draw." + n, 16, 8, 2, 2)
            s.glClear(COLOR_BUFFER_BIT)
            s.glRasterPos2i(8, 8)
            s.glDrawPixels(2, 2, RGBA, UNSIGNED_BYTE, known)
            s.glReadPixels(8, 8, 2, 2, format_, type_, s.out("read." + n, 40, "p" if TYPE_SIZE[type_] == 1 else "x"))
