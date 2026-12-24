# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""A context made with the fewest attributes: which buffers it has all the same, and what glAccum does there"""

from glenum import *    # noqa: F403


def build(s):
    setup(s)
    s.attribs = None           # AGL_RGBA, AGL_DOUBLEBUFFER and a depth buffer: no alpha, stencil or accumulation asked for
    s.glClearColor(0.5, 0.25, 1.0, 0.5)
    s.glClear(COLOR_BUFFER_BIT)
    s.glAccum(0x0101, 1.0)     # GL_LOAD
    s.glClearColor(0.0, 0.0, 0.0, 0.0)
    s.glClear(COLOR_BUFFER_BIT)
    s.glAccum(0x0102, 0.5)     # GL_RETURN
    read(s, "plain.accum", 64, 64, 2, 2, 2)
    s.glClearStencil(5)
    s.glClear(STENCIL_BUFFER_BIT)
    s.glReadPixels(64, 64, 2, 2, STENCIL_INDEX, UNSIGNED_BYTE, s.out("plain.stencil", 4))
    s.glClearColor(0.5, 0.25, 1.0, 0.5)
    s.glClear(COLOR_BUFFER_BIT)
    read(s, "plain.alpha", 64, 64, 2, 2)
