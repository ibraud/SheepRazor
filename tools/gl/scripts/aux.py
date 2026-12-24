# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""The auxiliary buffers: GL_AUX0 to GL_AUX3 drawn to, read, copied between, and what goes with them"""

from glenum import *    # noqa: F403

AUX0, AUX1, AUX2, AUX3, BACK, FRONT, NONE = 0x409, 0x40a, 0x40b, 0x40c, 0x405, 0x404, 0
AGL_AUX_BUFFERS = 7
PIXEL_MODE_BIT, TEXTURE_2D, EQUAL, KEEP = 0x20, 0x0de1, 0x0202, 0x1e00
COLORS = ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0), (1.0, 1.0, 0.0))


def build(s):
    setup(s)
    # The usual buffers, and four auxiliary ones asked for
    s.attribs = ATTRIBS[:-1] + (AGL_AUX_BUFFERS, 4, AGL_NONE)
    rgba4 = s.data(bytes([0x20, 0x60, 0xa0, 0xe0, 0xf0, 0x90, 0x50, 0x10, 0x00, 0xff, 0x80, 0x40, 0xc0, 0x30, 0x70, 0xb0]))
    geti = lambda name, p, n=1: s.glGetIntegerv(p, s.out(name, 4 * n))    # noqa: E731

    def quad(x0, y0, x1, y1, z=0.0):
        s.glBegin(QUADS)
        s.glVertex3f(x0, y0, z)
        s.glVertex3f(x1, y0, z)
        s.glVertex3f(x1, y1, z)
        s.glVertex3f(x0, y1, z)
        s.glEnd()

    geti("aux.count", AUX_BUFFERS)
    geti("aux.draw.start", DRAW_BUFFER)
    geti("aux.read.start", READ_BUFFER)

    # The back buffer gets a picture; then an auxiliary buffer is read before anything was drawn to it
    s.glClearColor(0.25, 0.5, 0.75, 1.0)
    s.glClear(COLOR_BUFFER_BIT)
    read(s, "aux.back.first", 64, 64, 2, 2)
    s.glReadBuffer(AUX0)
    geti("aux.read.AUX0", READ_BUFFER)
    read(s, "aux.fresh", 64, 64, 2, 2)                    # Undefined by OpenGL: listed, whatever it is
    s.glDrawBuffer(AUX0)
    geti("aux.draw.AUX0", DRAW_BUFFER)

    # Each buffer cleared to its own colour, then all read back
    for i, (r, g, b) in enumerate(COLORS):
        s.glDrawBuffer(AUX0 + i)
        geti("aux.draw.%d" % i, DRAW_BUFFER)
        s.glClearColor(r, g, b, 1.0)
        s.glClear(COLOR_BUFFER_BIT)
    for i in range(4):
        s.glReadBuffer(AUX0 + i)
        geti("aux.read.%d" % i, READ_BUFFER)
        read(s, "aux.clear.%d" % i, 64, 64, 2, 2)
    s.glReadBuffer(BACK)
    read(s, "aux.back.kept", 64, 64, 2, 2)

    # Names past the four, and what the buffers are after them
    s.glDrawBuffer(AUX3 + 1)
    s.glReadBuffer(AUX3 + 1)
    geti("aux.draw.past", DRAW_BUFFER)
    geti("aux.read.past", READ_BUFFER)

    # Primitives, glDrawPixels and glBitmap into buffer 1
    s.glDrawBuffer(AUX1)
    s.glReadBuffer(AUX1)
    s.glColor4f(1.0, 0.0, 1.0, 1.0)
    quad(100.0, 100.0, 108.0, 108.0)
    read(s, "aux.quad", 99, 99, 4, 4)
    s.glRasterPos2i(120, 100)
    s.glDrawPixels(2, 2, RGBA, UNSIGNED_BYTE, rgba4)
    read(s, "aux.drawpixels", 119, 99, 4, 4)
    s.glColor4f(0.0, 1.0, 1.0, 1.0)
    s.glRasterPos2i(140, 100)
    s.glBitmap(8, 2, 0.0, 0.0, 0.0, 0.0, s.data(bytes([0xf0, 0, 0, 0, 0x0f, 0, 0, 0])))
    read(s, "aux.bitmap", 140, 100, 8, 2)
    s.glReadBuffer(BACK)
    read(s, "aux.back.untouched", 99, 99, 4, 4)

    # Blending is with what the buffer holds (green, in buffer 1)
    s.glReadBuffer(AUX1)
    s.glEnable(BLEND)
    s.glBlendFunc(SRC_ALPHA, ONE_MINUS_SRC_ALPHA)
    s.glColor4f(1.0, 0.0, 0.0, 0.5)
    quad(160.0, 100.0, 168.0, 108.0)
    s.glDisable(BLEND)
    read(s, "aux.blend", 162, 102, 2, 2, 2)

    # A clear under the scissor box and a colour mask (buffer 2 is blue)
    s.glDrawBuffer(AUX2)
    s.glReadBuffer(AUX2)
    s.glEnable(SCISSOR_TEST)
    s.glScissor(32, 32, 2, 2)
    s.glColorMask(1, 0, 0, 1)
    s.glClearColor(1.0, 1.0, 0.0, 1.0)
    s.glClear(COLOR_BUFFER_BIT)
    s.glColorMask(1, 1, 1, 1)
    s.glDisable(SCISSOR_TEST)
    read(s, "aux.scissor", 31, 31, 4, 4)

    # The depth buffer is one: the back buffer's quad hides the far one drawn into buffer 2
    s.glDrawBuffer(BACK)
    s.glEnable(DEPTH_TEST)
    s.glDepthFunc(LESS)
    s.glClear(DEPTH_BUFFER_BIT)
    s.glColor4f(1.0, 1.0, 1.0, 1.0)
    quad(200.0, 100.0, 204.0, 108.0, 0.5)                 # Near
    s.glDrawBuffer(AUX2)
    s.glColor4f(0.0, 1.0, 0.0, 1.0)
    quad(200.0, 100.0, 208.0, 108.0, 0.0)                 # Farther, and wider
    read(s, "aux.depth.hidden", 202, 104, 1, 1)
    read(s, "aux.depth.drawn", 206, 104, 1, 1)
    s.glClear(DEPTH_BUFFER_BIT)                           # Through the auxiliary buffer: the one depth buffer
    s.glDrawBuffer(BACK)
    s.glReadBuffer(BACK)
    s.glColor4f(1.0, 0.0, 0.0, 1.0)
    quad(200.0, 100.0, 208.0, 108.0, -0.5)                # Farther still: drawn only if the depth was cleared
    read(s, "aux.depth.cleared", 202, 104, 1, 1)
    s.glDisable(DEPTH_TEST)

    # And the stencil buffer
    s.glClearStencil(0)
    s.glClear(STENCIL_BUFFER_BIT)
    s.glEnable(STENCIL_TEST)
    s.glStencilFunc(ALWAYS, 1, 0xff)
    s.glStencilOp(KEEP, KEEP, REPLACE)
    quad(220.0, 100.0, 224.0, 108.0)                      # Stencil 1 here, through the back buffer
    s.glDrawBuffer(AUX2)
    s.glReadBuffer(AUX2)
    s.glStencilFunc(EQUAL, 1, 0xff)
    s.glStencilOp(KEEP, KEEP, KEEP)
    s.glColor4f(1.0, 1.0, 1.0, 1.0)
    quad(220.0, 100.0, 228.0, 108.0)
    s.glDisable(STENCIL_TEST)
    read(s, "aux.stencil.passed", 222, 104, 1, 1)
    read(s, "aux.stencil.stopped", 226, 104, 1, 1)

    # glCopyPixels from the read buffer to the draw buffer
    s.glReadBuffer(AUX1)
    s.glDrawBuffer(AUX3)
    s.glRasterPos2i(40, 40)
    s.glCopyPixels(119, 99, 4, 4, COLOR)
    s.glReadBuffer(AUX3)
    read(s, "aux.copy.1to3", 39, 39, 6, 6)
    s.glDrawBuffer(BACK)
    s.glRasterPos2i(40, 40)
    s.glCopyPixels(39, 39, 6, 6, COLOR)
    s.glReadBuffer(BACK)
    read(s, "aux.copy.3toback", 39, 39, 8, 8)
    s.glReadBuffer(BACK)
    s.glDrawBuffer(AUX0)
    s.glRasterPos2i(40, 40)
    s.glCopyPixels(40, 40, 4, 4, COLOR)
    s.glReadBuffer(AUX0)
    read(s, "aux.copy.backto0", 39, 39, 6, 6)

    # glAccum loads from the read buffer and returns to the draw buffer
    s.glReadBuffer(AUX1)
    s.glDrawBuffer(AUX3)
    s.glAccum(LOAD, 1.0)
    s.glAccum(RETURN, 0.5)
    s.glReadBuffer(AUX3)
    read(s, "aux.accum", 119, 99, 4, 4, 2)

    # glCopyTexImage2D takes the read buffer's picture
    s.glReadBuffer(AUX1)
    s.glCopyTexImage2D(TEXTURE_2D, 0, RGBA, 119, 99, 4, 4, 0)
    s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("aux.copytex", 64, "p", 1))
    s.glCopyTexSubImage2D(TEXTURE_2D, 0, 0, 0, 100, 100, 2, 2)
    s.glGetTexImage(TEXTURE_2D, 0, RGBA, UNSIGNED_BYTE, s.out("aux.copytexsub", 64, "p", 1))

    # The attribute stack
    s.glDrawBuffer(AUX1)
    s.glReadBuffer(AUX2)
    s.glPushAttrib(COLOR_BUFFER_BIT | PIXEL_MODE_BIT)
    s.glDrawBuffer(BACK)
    s.glReadBuffer(BACK)
    s.glPopAttrib()
    geti("aux.pop.draw", DRAW_BUFFER)
    geti("aux.pop.read", READ_BUFFER)
    read(s, "aux.pop.reads", 64, 64, 2, 2)
    s.glClearColor(0.0, 1.0, 1.0, 1.0)
    s.glClear(COLOR_BUFFER_BIT)
    s.glReadBuffer(AUX1)
    read(s, "aux.pop.draws", 64, 64, 2, 2)

    # No colour buffer: nothing is drawn
    s.glDrawBuffer(NONE)
    s.glClearColor(1.0, 1.0, 1.0, 1.0)
    s.glClear(COLOR_BUFFER_BIT)
    read(s, "aux.none", 64, 64, 2, 2)

    # The back buffer at the end: still its own
    s.glDrawBuffer(BACK)
    s.glReadBuffer(BACK)
    read(s, "aux.back.last", 64, 64, 2, 2)
