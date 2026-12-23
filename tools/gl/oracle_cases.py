# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""The calls tools/gl/mkgloracle.py makes, in order, in one context.

Each part leaves the state as it found it where it can, so that parts can
be added without changing what the others see. New parts go at the end
of cases(): tests/opengl/oracle_apple.txt holds what Apple's library
answered to this list, and has to be measured again when the list changes.
"""

from mkgloracle import In, Out, Ref, CTX, PIX, WIN, floats, doubles, ints, shorts, data


def cases(s, GL):
    c = s.call

    def error():
        c("glGetError", err=False)

    def getf(name, n=16):
        c("glGetFloatv", name, Out(n, "f"))

    def geti(name, n=16):
        c("glGetIntegerv", name, Out(n, "i"))

    # ---- What it is ----
    for name in (GL.VENDOR, GL.RENDERER, GL.VERSION, GL.EXTENSIONS, GL(0x1f04), GL(0)):
        c("glGetString", name, ret="s")

    # ---- Every name, asked of glGet in a new context ----
    every = GL.every()
    for e in every:
        getf(e, 20)
    for e in every:
        geti(e, 20)
    for e in (GL.CURRENT_COLOR, GL.DEPTH_RANGE, GL.DEPTH_CLEAR_VALUE, GL.COLOR_WRITEMASK, GL.MODELVIEW_MATRIX,
              GL.LIGHT_MODEL_AMBIENT, GL.CURRENT_NORMAL, GL.BLEND, GL.MAX_LIGHTS, GL.LINE_WIDTH, GL(0x0bad)):
        c("glGetBooleanv", e, Out(20, "b"))
        c("glGetDoublev", e, Out(17, "d"))

    # ---- Capabilities ----
    caps = GL.group("EnableCap")
    more = [GL.RESCALE_NORMAL_EXT, GL.COLOR_SUM_EXT, GL.TEXTURE_3D, GL(0x0bad), GL(0), GL.LIGHT0 + 8,
            GL.CLIP_PLANE0 + 6, GL.TEXTURE_GEN_MODE, GL.VERTEX_ARRAY, GL.FOG_HINT]
    for e in caps + more:
        e = e if hasattr(e, "name") else GL(e)
        c("glIsEnabled", e)
    for e in caps + more:
        e = e if hasattr(e, "name") else GL(e)
        c("glEnable", e)
        c("glIsEnabled", e)
        c("glDisable", e)
        c("glIsEnabled", e)
    for e in (GL.VERTEX_ARRAY, GL.NORMAL_ARRAY, GL.COLOR_ARRAY, GL.INDEX_ARRAY, GL.TEXTURE_COORD_ARRAY,
              GL.EDGE_FLAG_ARRAY, GL.SECONDARY_COLOR_ARRAY_EXT, GL.LIGHTING, GL(0x0bad)):
        c("glEnableClientState", e)
        c("glIsEnabled", e)
        c("glDisableClientState", e)

    # ---- The error flag ----
    c("glEnable", GL(0x0bad), err=False)
    c("glViewport", 0, 0, -1, 5, err=False)             # A second error while one is kept
    error()
    error()
    c("glViewport", 0, 0, -1, 5, err=False)
    c("glEnable", GL(0x0bad), err=False)
    error()
    error()

    # ---- glBegin and glEnd ----
    c("glEnd")
    c("glBegin", GL(10))
    c("glBegin", GL(0x0bad))
    c("glBegin", GL.TRIANGLES)
    c("glBegin", GL.TRIANGLES, err=False, note="inside glBegin")
    c("glEnd", err=False)
    error()
    c("glEnd", note="after the second glBegin was refused")
    inside = [
        ("glEnable", (GL.FOG,)), ("glDisable", (GL.FOG,)), ("glIsEnabled", (GL.FOG,)),
        ("glGetIntegerv", (GL.MAX_LIGHTS, Out(1, "i"))), ("glGetFloatv", (GL.CURRENT_COLOR, Out(4, "f"))),
        ("glMatrixMode", (GL.PROJECTION,)), ("glLoadIdentity", ()), ("glPushMatrix", ()), ("glPopMatrix", ()),
        ("glClear", (0x4000,)), ("glFlush", ()), ("glFinish", ()), ("glViewport", (0, 0, 10, 10)),
        ("glColor3f", (1.0, 0.5, 0.25)), ("glNormal3f", (0.0, 1.0, 0.0)), ("glTexCoord2f", (0.5, 0.5)),
        ("glEdgeFlag", (0,)), ("glIndexi", (3,)), ("glMaterialf", (GL.FRONT, GL.SHININESS, 5.0)),
        ("glCallList", (9999,)), ("glListBase", (3,)), ("glNewList", (77, GL.COMPILE)), ("glEndList", ()),
        ("glGenLists", (1,)), ("glIsList", (1,)), ("glDeleteLists", (500, 1)),
        ("glBindTexture", (GL.TEXTURE_2D, 0)), ("glIsTexture", (1,)),
        ("glShadeModel", (GL.FLAT,)), ("glPushAttrib", (0x1,)), ("glPopAttrib", ()),
        ("glPushClientAttrib", (0x1,)), ("glPopClientAttrib", ()),
        ("glRectf", (0.0, 0.0, 1.0, 1.0)), ("glRasterPos2f", (0.0, 0.0)), ("glLightf", (GL.LIGHT0, GL.SPOT_EXPONENT, 1.0)),
        ("glLightModeli", (GL.LIGHT_MODEL_TWO_SIDE, 0)), ("glColorMaterial", (GL.FRONT, GL.DIFFUSE)),
        ("glFogf", (GL.FOG_DENSITY, 1.0)), ("glTexEnvi", (GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, GL.MODULATE)),
        ("glTexParameteri", (GL.TEXTURE_2D, GL.TEXTURE_WRAP_S, GL.REPEAT)),
        ("glTexGeni", (GL.S, GL.TEXTURE_GEN_MODE, GL.EYE_LINEAR)),
        ("glEnableClientState", (GL.VERTEX_ARRAY,)), ("glDisableClientState", (GL.VERTEX_ARRAY,)),
        ("glVertexPointer", (3, GL.FLOAT, 0, floats(0, 0, 0))), ("glArrayElement", (0,)),
        ("glDrawArrays", (GL.POINTS, 0, 1)), ("glPixelStorei", (GL.UNPACK_ALIGNMENT, 4)),
        ("glGetString", (GL.VERSION,)), ("glRenderMode", (GL.RENDER,)), ("glInitNames", ()), ("glPassThrough", (1.0,)),
        ("glEvalCoord1f", (0.5,)), ("glEvalPoint1", (0,)), ("glMapGrid1f", (1, 0.0, 1.0)),
        ("glDepthFunc", (GL.LESS,)), ("glBlendFunc", (GL.ONE, GL.ZERO)), ("glHint", (GL.FOG_HINT, GL.DONT_CARE)),
        ("glLineWidth", (1.0,)), ("glPointSize", (1.0,)), ("glActiveTextureARB", (GL.TEXTURE0_ARB,)),
        ("glMultiTexCoord2fARB", (GL.TEXTURE0_ARB, 0.0, 0.0)), ("glClientActiveTextureARB", (GL.TEXTURE0_ARB,)),
        ("glLockArraysEXT", (0, 1)), ("glUnlockArraysEXT", ()),
    ]
    for fn, args in inside:
        c("glBegin", GL.POINTS, err=False)
        if fn == "glGetString":
            c(fn, *args, ret="p", err=False, note="inside glBegin")
        else:
            c(fn, *args, err=False, note="inside glBegin")
        c("glEnd", err=False)
        error()
        error()
    c("glDisableClientState", GL.VERTEX_ARRAY)
    c("glMatrixMode", GL.MODELVIEW)
    c("glLoadIdentity")
    c("glListBase", 0)
    c("glColor4f", 1.0, 1.0, 1.0, 1.0)
    c("glNormal3f", 0.0, 0.0, 1.0)
    c("glTexCoord4f", 0.0, 0.0, 0.0, 1.0)
    c("glEdgeFlag", 1)
    c("glIndexi", 1)
    c("glMaterialf", GL.FRONT, GL.SHININESS, 0.0)
    c("glShadeModel", GL.SMOOTH)

    # ---- Values that are refused ----
    bad = GL(0x0bad)
    refusals = [
        ("glBlendFunc", (bad, GL.ZERO)), ("glBlendFunc", (GL.ONE, bad)), ("glBlendFunc", (GL.SRC_COLOR, GL.ZERO)),
        ("glBlendFunc", (GL.ONE, GL.DST_COLOR)), ("glBlendFunc", (GL.ONE, GL.SRC_ALPHA_SATURATE)),
        ("glBlendFunc", (GL.CONSTANT_COLOR_EXT, GL.ZERO)), ("glBlendFunc", (GL.ONE, GL.ONE_MINUS_CONSTANT_ALPHA_EXT)),
        ("glBlendFunc", (GL.ONE, GL.ZERO)),
        ("glDepthFunc", (bad,)), ("glDepthFunc", (GL.NEVER - 1,)), ("glDepthFunc", (GL.LESS,)),
        ("glAlphaFunc", (bad, 0.5)), ("glAlphaFunc", (GL.ALWAYS, 2.0)), ("glAlphaFunc", (GL.ALWAYS, 0.0)),
        ("glCullFace", (bad,)), ("glCullFace", (GL.FRONT_AND_BACK,)), ("glCullFace", (GL.BACK,)),
        ("glFrontFace", (bad,)), ("glFrontFace", (GL.CCW,)),
        ("glShadeModel", (bad,)),
        ("glPolygonMode", (bad, GL.FILL)), ("glPolygonMode", (GL.FRONT, bad)), ("glPolygonMode", (GL.FRONT_AND_BACK, GL.FILL)),
        ("glMatrixMode", (bad,)), ("glMatrixMode", (GL.COLOR,)), ("glMatrixMode", (GL.MODELVIEW,)),
        ("glDrawBuffer", (bad,)), ("glDrawBuffer", (GL.NONE,)), ("glDrawBuffer", (GL.FRONT,)),
        ("glDrawBuffer", (GL.FRONT_AND_BACK,)), ("glDrawBuffer", (GL.LEFT,)), ("glDrawBuffer", (GL.RIGHT,)),
        ("glDrawBuffer", (GL.FRONT_RIGHT,)), ("glDrawBuffer", (GL.BACK_RIGHT,)), ("glDrawBuffer", (GL.AUX0,)),
        ("glDrawBuffer", (GL.BACK_LEFT,)), ("glDrawBuffer", (GL.BACK,)),
        ("glReadBuffer", (bad,)), ("glReadBuffer", (GL.NONE,)), ("glReadBuffer", (GL.FRONT,)),
        ("glReadBuffer", (GL.FRONT_AND_BACK,)), ("glReadBuffer", (GL.RIGHT,)), ("glReadBuffer", (GL.AUX0,)),
        ("glReadBuffer", (GL.LEFT,)), ("glReadBuffer", (GL.BACK,)),
        ("glHint", (bad, GL.NICEST)), ("glHint", (GL.FOG_HINT, bad)), ("glHint", (GL.FOG_HINT, GL.NICEST)),
        ("glHint", (GL.TRANSFORM_HINT_APPLE, GL.FASTEST)), ("glHint", (GL.CLIP_VOLUME_CLIPPING_HINT_EXT, GL.FASTEST)),
        ("glHint", (GL.TEXTURE_COMPRESSION_HINT_ARB, GL.FASTEST)),
        ("glFogi", (bad, 1)), ("glFogi", (GL.FOG_MODE, bad)), ("glFogi", (GL.FOG_MODE, GL.LINEAR)),
        ("glFogf", (GL.FOG_DENSITY, -1.0)), ("glFogf", (GL.FOG_START, -5.0)), ("glFogf", (GL.FOG_INDEX, 3.0)),
        ("glFogf", (GL.FOG_COLOR, 1.0)), ("glFogfv", (GL.FOG_COLOR, floats(2, -1, 0.5, 0.25))),
        ("glFogiv", (GL.FOG_COLOR, ints(0x7fffffff, 0, 0x40000000, -0x80000000 + (1 << 32)))),
        ("glLineWidth", (0.0,)), ("glLineWidth", (-1.0,)), ("glLineWidth", (2.5,)), ("glLineWidth", (1000.0,)),
        ("glPointSize", (0.0,)), ("glPointSize", (-1.0,)), ("glPointSize", (2.5,)), ("glPointSize", (1000.0,)),
        ("glViewport", (0, 0, -1, 1)), ("glViewport", (-10, -10, 100000, 100000)),
        ("glScissor", (0, 0, 1, -1)), ("glScissor", (5, 6, 7, 8)),
        ("glDepthRange", (-1.0, 2.0)), ("glDepthRange", (0.75, 0.25)),
        ("glClearColor", (2.0, -1.0, 0.5, 0.25)), ("glClearDepth", (2.0,)), ("glClearDepth", (-1.0,)),
        ("glClearStencil", (0x1ff,)), ("glClearIndex", (5.0,)), ("glClearAccum", (2.0, -2.0, 0.5, 0.25)),
        ("glClear", (0x10000000,)), ("glClear", (0x4701,)), ("glClear", (0,)),
        ("glStencilFunc", (bad, 0, 0xff)), ("glStencilFunc", (GL.EQUAL, -5, 0xf)), ("glStencilFunc", (GL.EQUAL, 0x1ff, 0xffffffff)),
        ("glStencilOp", (bad, GL.KEEP, GL.KEEP)), ("glStencilOp", (GL.KEEP, bad, GL.KEEP)), ("glStencilOp", (GL.KEEP, GL.KEEP, bad)),
        ("glStencilOp", (GL.INCR, GL.DECR, GL.INVERT)), ("glStencilMask", (0x1ff,)),
        ("glLogicOp", (bad,)), ("glLogicOp", (GL.XOR,)),
        ("glColorMask", (2, 0, 1, 255)), ("glDepthMask", (2,)), ("glIndexMask", (0x5,)),
        ("glPolygonOffset", (1.5, -2.0)),
        ("glLineStipple", (0, 0x1234)), ("glLineStipple", (300, 0x1ffff)), ("glLineStipple", (3, 0xaaaa)),
        ("glAccum", (bad, 1.0)), ("glAccum", (GL.ACCUM, 1.0)),
        ("glPixelZoom", (-2.0, 0.0)),
        ("glPixelStorei", (bad, 1)), ("glPixelStorei", (GL.UNPACK_ALIGNMENT, 3)), ("glPixelStorei", (GL.UNPACK_ALIGNMENT, 8)),
        ("glPixelStorei", (GL.UNPACK_ROW_LENGTH, -1)), ("glPixelStorei", (GL.PACK_SKIP_ROWS, -1)),
        ("glPixelStorei", (GL.UNPACK_SWAP_BYTES, 5)), ("glPixelStoref", (GL.PACK_ALIGNMENT, 2.4)),
        ("glPixelStorei", (GL.UNPACK_SKIP_IMAGES, 1)), ("glPixelStorei", (GL.PACK_IMAGE_HEIGHT, 1)),
        ("glPixelTransferi", (bad, 1)), ("glPixelTransferi", (GL.MAP_COLOR, 7)), ("glPixelTransferf", (GL.RED_SCALE, -2.5)),
        ("glPixelTransferi", (GL.INDEX_SHIFT, -3)), ("glPixelTransferf", (GL.INDEX_OFFSET, 2.7)),
        ("glPixelTransferf", (GL.DEPTH_BIAS, 0.25)), ("glPixelTransferf", (GL.POST_CONVOLUTION_RED_SCALE, 2.0)),
        ("glPixelTransferf", (GL.POST_COLOR_MATRIX_RED_SCALE, 2.0)),
        ("glRenderMode", (bad,)),
        ("glClipPlane", (bad, doubles(1, 0, 0, 0))), ("glClipPlane", (GL.CLIP_PLANE0 + 6, doubles(1, 0, 0, 0))),
        ("glGetClipPlane", (GL.CLIP_PLANE0 + 6, Out(4, "d"))),
        ("glLightModeli", (bad, 1)), ("glLightModeli", (GL.LIGHT_MODEL_AMBIENT, 1)),
        ("glLightModeli", (GL.LIGHT_MODEL_LOCAL_VIEWER, 5)), ("glLightModeli", (GL.LIGHT_MODEL_TWO_SIDE, 7)),
        ("glLightModeli", (GL.LIGHT_MODEL_COLOR_CONTROL, GL.SEPARATE_SPECULAR_COLOR)),
        ("glLightModeli", (GL.LIGHT_MODEL_SPECULAR_VECTOR_APPLE, 1)),
        ("glLightModelfv", (GL.LIGHT_MODEL_AMBIENT, floats(2, -1, 0.5, 0.25))),
        ("glColorMaterial", (bad, GL.DIFFUSE)), ("glColorMaterial", (GL.FRONT, bad)),
        ("glColorMaterial", (GL.FRONT, GL.SHININESS)), ("glColorMaterial", (GL.BACK, GL.EMISSION)),
        ("glLightf", (GL.LIGHT0 + 8, GL.SPOT_EXPONENT, 1.0)), ("glLightf", (GL.LIGHT0, bad, 1.0)),
        ("glLightf", (GL.LIGHT0, GL.AMBIENT, 1.0)), ("glLightf", (GL.LIGHT0, GL.SPOT_EXPONENT, -1.0)),
        ("glLightf", (GL.LIGHT0, GL.SPOT_EXPONENT, 128.5)), ("glLightf", (GL.LIGHT0, GL.SPOT_EXPONENT, 128.0)),
        ("glLightf", (GL.LIGHT0, GL.SPOT_CUTOFF, 91.0)), ("glLightf", (GL.LIGHT0, GL.SPOT_CUTOFF, -1.0)),
        ("glLightf", (GL.LIGHT0, GL.SPOT_CUTOFF, 90.0)), ("glLightf", (GL.LIGHT0, GL.SPOT_CUTOFF, 180.0)),
        ("glLightf", (GL.LIGHT0, GL.CONSTANT_ATTENUATION, -1.0)), ("glLightf", (GL.LIGHT0, GL.LINEAR_ATTENUATION, -1.0)),
        ("glLightf", (GL.LIGHT0, GL.QUADRATIC_ATTENUATION, -1.0)),
        ("glMaterialf", (bad, GL.SHININESS, 1.0)), ("glMaterialf", (GL.FRONT, bad, 1.0)),
        ("glMaterialf", (GL.FRONT, GL.DIFFUSE, 1.0)), ("glMaterialf", (GL.FRONT, GL.SHININESS, 128.5)),
        ("glMaterialf", (GL.FRONT, GL.SHININESS, -1.0)), ("glMaterialf", (GL.FRONT_AND_BACK, GL.SHININESS, 128.0)),
        ("glMaterialfv", (GL.FRONT, GL.COLOR_INDEXES, floats(1, 2, 3))),
        ("glGetMaterialfv", (GL.FRONT_AND_BACK, GL.DIFFUSE, Out(4, "f"))), ("glGetMaterialfv", (GL.FRONT, bad, Out(4, "f"))),
        ("glGetLightfv", (GL.LIGHT0 + 8, GL.DIFFUSE, Out(4, "f"))), ("glGetLightfv", (GL.LIGHT0, bad, Out(4, "f"))),
        ("glTexEnvi", (bad, GL.TEXTURE_ENV_MODE, GL.MODULATE)), ("glTexEnvi", (GL.TEXTURE_ENV, bad, GL.MODULATE)),
        ("glTexEnvi", (GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, bad)), ("glTexEnvi", (GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, GL.ADD)),
        ("glTexEnvi", (GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, GL.COMBINE_EXT)),
        ("glTexEnvi", (GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, GL.BLEND)),
        ("glTexEnvi", (GL.TEXTURE_ENV, GL.TEXTURE_ENV_COLOR, 1)),
        ("glTexEnvf", (GL.TEXTURE_FILTER_CONTROL_EXT, GL.TEXTURE_LOD_BIAS_EXT, 1.5)),
        ("glTexEnvf", (GL.TEXTURE_FILTER_CONTROL_EXT, GL.TEXTURE_LOD_BIAS_EXT, 100.0)),
        ("glGetTexEnvfv", (GL.TEXTURE_FILTER_CONTROL_EXT, GL.TEXTURE_LOD_BIAS_EXT, Out(4, "f"))),
        ("glTexEnvf", (GL.TEXTURE_FILTER_CONTROL_EXT, GL.TEXTURE_LOD_BIAS_EXT, 0.0)),
        ("glTexEnvi", (GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, GL.MODULATE)),
        ("glTexParameteri", (bad, GL.TEXTURE_WRAP_S, GL.REPEAT)), ("glTexParameteri", (GL.TEXTURE_2D, bad, GL.REPEAT)),
        ("glTexParameteri", (GL.TEXTURE_2D, GL.TEXTURE_WRAP_S, bad)), ("glTexParameteri", (GL.TEXTURE_2D, GL.TEXTURE_MIN_FILTER, bad)),
        ("glTexParameteri", (GL.TEXTURE_2D, GL.TEXTURE_MAG_FILTER, GL.LINEAR_MIPMAP_LINEAR)),
        ("glTexParameteri", (GL.TEXTURE_2D, GL.TEXTURE_BORDER_COLOR, 1)),
        ("glTexParameterf", (GL.TEXTURE_2D, GL.TEXTURE_PRIORITY, 2.5)),
        ("glTexParameteri", (GL.TEXTURE_2D, GL.TEXTURE_RESIDENT, 1)),
        ("glTexParameteri", (GL.TEXTURE_2D, GL.TEXTURE_WRAP_R, GL.REPEAT)),
        ("glTexParameteri", (GL.TEXTURE_2D, GL.TEXTURE_MAX_LOD, 3)),
        ("glTexParameterf", (GL.TEXTURE_2D, GL.TEXTURE_MAX_ANISOTROPY_EXT, 2.0)),
        ("glTexParameterf", (GL.TEXTURE_2D, GL.TEXTURE_LOD_BIAS_EXT, 2.0)),
        ("glTexParameteri", (GL.TEXTURE_3D, GL.TEXTURE_WRAP_S, GL.REPEAT)),
        ("glTexParameteri", (GL.PROXY_TEXTURE_2D, GL.TEXTURE_WRAP_S, GL.REPEAT)),
        ("glTexGeni", (bad, GL.TEXTURE_GEN_MODE, GL.EYE_LINEAR)), ("glTexGeni", (GL.S, bad, GL.EYE_LINEAR)),
        ("glTexGeni", (GL.S, GL.TEXTURE_GEN_MODE, bad)), ("glTexGeni", (GL.R, GL.TEXTURE_GEN_MODE, GL.SPHERE_MAP)),
        ("glTexGeni", (GL.Q, GL.TEXTURE_GEN_MODE, GL.SPHERE_MAP)), ("glTexGeni", (GL.S, GL.TEXTURE_GEN_MODE, GL.NORMAL_MAP_NV)),
        ("glTexGeni", (GL.Q, GL.TEXTURE_GEN_MODE, GL.REFLECTION_MAP_NV)), ("glTexGeni", (GL.S, GL.OBJECT_PLANE, 1)),
        ("glTexGeni", (GL.S, GL.TEXTURE_GEN_MODE, GL.EYE_LINEAR)), ("glTexGeni", (GL.R, GL.TEXTURE_GEN_MODE, GL.EYE_LINEAR)),
        ("glBindTexture", (bad, 1)), ("glBindTexture", (GL.TEXTURE_3D, 1)), ("glBindTexture", (GL.PROXY_TEXTURE_2D, 1)),
        ("glGenTextures", (-1, Out(2, "i"))), ("glDeleteTextures", (-1, ints(1, 2))), ("glDeleteTextures", (2, ints(0, 9999))),
        ("glGenLists", (-1,)), ("glGenLists", (0,)), ("glDeleteLists", (5, -1)), ("glDeleteLists", (0, 1)),
        ("glNewList", (0, GL.COMPILE)), ("glNewList", (5, bad)), ("glEndList", ()), ("glCallList", (0,)),
        ("glCallList", (123456,)), ("glCallLists", (1, bad, ints(1))),
        ("glIsList", (0,)), ("glIsList", (123456,)), ("glIsTexture", (0,)), ("glIsTexture", (123456,)),
        ("glVertexPointer", (1, GL.FLOAT, 0, floats(0))), ("glVertexPointer", (3, GL.UNSIGNED_BYTE, 0, floats(0))),
        ("glVertexPointer", (3, GL.FLOAT, -1, floats(0))), ("glVertexPointer", (5, GL.FLOAT, 0, floats(0))),
        ("glNormalPointer", (GL.UNSIGNED_BYTE, 0, floats(0))), ("glNormalPointer", (GL.FLOAT, -1, floats(0))),
        ("glColorPointer", (2, GL.FLOAT, 0, floats(0))), ("glColorPointer", (4, bad, 0, floats(0))),
        ("glColorPointer", (4, GL.FLOAT, -1, floats(0))),
        ("glTexCoordPointer", (0, GL.FLOAT, 0, floats(0))), ("glTexCoordPointer", (2, GL.UNSIGNED_BYTE, 0, floats(0))),
        ("glTexCoordPointer", (5, GL.FLOAT, 0, floats(0))), ("glTexCoordPointer", (2, GL.FLOAT, -4, floats(0))),
        ("glIndexPointer", (GL.BYTE, 0, floats(0))), ("glIndexPointer", (GL.FLOAT, -1, floats(0))),
        ("glEdgeFlagPointer", (-1, floats(0))),
        ("glInterleavedArrays", (bad, 0, floats(0))), ("glInterleavedArrays", (GL.V3F, -1, floats(0))),
        ("glDrawArrays", (bad, 0, 3)), ("glDrawArrays", (GL.TRIANGLES, 0, -1)), ("glDrawArrays", (GL.TRIANGLES, -1, 3)),
        ("glDrawElements", (bad, 3, GL.UNSIGNED_BYTE, data(bytes(4)))), ("glDrawElements", (GL.TRIANGLES, -1, GL.UNSIGNED_BYTE, data(bytes(4)))),
        ("glDrawElements", (GL.TRIANGLES, 3, GL.FLOAT, data(bytes(4)))), ("glDrawElements", (GL.TRIANGLES, 3, GL.BYTE, data(bytes(4)))),
        ("glArrayElement", (-1,)),
        ("glActiveTextureARB", (bad,)), ("glActiveTextureARB", (GL.TEXTURE2_ARB,)), ("glActiveTextureARB", (GL.TEXTURE1_ARB,)),
        ("glActiveTextureARB", (GL.TEXTURE0_ARB,)),
        ("glClientActiveTextureARB", (GL.TEXTURE2_ARB,)), ("glClientActiveTextureARB", (GL.TEXTURE0_ARB,)),
        ("glMultiTexCoord2fARB", (GL.TEXTURE2_ARB, 0.0, 0.0)), ("glMultiTexCoord2fARB", (bad, 0.0, 0.0)),
        ("glLockArraysEXT", (0, 0)), ("glLockArraysEXT", (-1, 4)), ("glLockArraysEXT", (0, -4)), ("glLockArraysEXT", (2, 6)),
        ("glGetIntegerv", (GL.ARRAY_ELEMENT_LOCK_FIRST_EXT, Out(1, "i"))), ("glGetIntegerv", (GL.ARRAY_ELEMENT_LOCK_COUNT_EXT, Out(1, "i"))),
        ("glLockArraysEXT", (0, 4)), ("glUnlockArraysEXT", ()), ("glUnlockArraysEXT", ()),
        ("glGetIntegerv", (GL.ARRAY_ELEMENT_LOCK_COUNT_EXT, Out(1, "i"))),
        ("glFeedbackBuffer", (-1, GL.GL_2D, Out(4, "f"))), ("glFeedbackBuffer", (4, bad, Out(4, "f"))),
        ("glSelectBuffer", (-1, Out(4, "i"))),
        ("glMap1f", (bad, 0.0, 1.0, 3, 2, floats(0, 0, 0, 1, 1, 1))),
        ("glMap1f", (GL.MAP1_VERTEX_3, 0.0, 0.0, 3, 2, floats(0, 0, 0, 1, 1, 1))),
        ("glMap1f", (GL.MAP1_VERTEX_3, 0.0, 1.0, 2, 2, floats(0, 0, 0, 1, 1, 1))),
        ("glMap1f", (GL.MAP1_VERTEX_3, 0.0, 1.0, 3, 0, floats(0, 0, 0, 1, 1, 1))),
        ("glMap1f", (GL.MAP1_VERTEX_3, 0.0, 1.0, 3, 31, floats(0, 0, 0, 1, 1, 1))),
        ("glMap2f", (GL.MAP2_VERTEX_3, 0.0, 1.0, 3, 1, 0.0, 0.0, 3, 1, floats(0, 0, 0))),
        ("glMap2f", (GL.MAP2_VERTEX_3, 0.0, 1.0, 2, 1, 0.0, 1.0, 3, 1, floats(0, 0, 0))),
        ("glMap2f", (GL.MAP1_VERTEX_3, 0.0, 1.0, 3, 1, 0.0, 1.0, 3, 1, floats(0, 0, 0))),
        ("glMapGrid1f", (0, 0.0, 1.0)), ("glMapGrid1f", (-1, 0.0, 1.0)), ("glMapGrid2f", (0, 0.0, 1.0, 1, 0.0, 1.0)),
        ("glMapGrid2f", (1, 0.0, 1.0, 0, 0.0, 1.0)),
        ("glEvalMesh1", (bad, 0, 1)), ("glEvalMesh2", (bad, 0, 1, 0, 1)),
        ("glGetMapfv", (bad, GL.ORDER, Out(4, "f"))), ("glGetMapfv", (GL.MAP1_VERTEX_3, bad, Out(4, "f"))),
        ("glRectf", (0.0, 0.0, 0.0, 0.0)),
    ]
    for fn, args in refusals:
        c(fn, *args)
    # What those left behind, and back to the defaults
    for e in (GL.BLEND_SRC, GL.BLEND_DST, GL.ALPHA_TEST_REF, GL.CULL_FACE_MODE, GL.DRAW_BUFFER, GL.READ_BUFFER, GL.FOG_HINT,
              GL.FOG_DENSITY, GL.FOG_START, GL.FOG_INDEX, GL.FOG_COLOR, GL.LINE_WIDTH, GL.POINT_SIZE, GL.VIEWPORT,
              GL.SCISSOR_BOX, GL.DEPTH_RANGE, GL.COLOR_CLEAR_VALUE, GL.DEPTH_CLEAR_VALUE, GL.STENCIL_CLEAR_VALUE,
              GL.INDEX_CLEAR_VALUE, GL.ACCUM_CLEAR_VALUE, GL.STENCIL_REF, GL.STENCIL_VALUE_MASK, GL.STENCIL_FAIL,
              GL.STENCIL_WRITEMASK, GL.LOGIC_OP_MODE, GL.COLOR_WRITEMASK, GL.DEPTH_WRITEMASK, GL.INDEX_WRITEMASK,
              GL.POLYGON_OFFSET_FACTOR, GL.POLYGON_OFFSET_UNITS, GL.LINE_STIPPLE_REPEAT, GL.LINE_STIPPLE_PATTERN,
              GL.ZOOM_X, GL.ZOOM_Y, GL.UNPACK_ALIGNMENT, GL.UNPACK_ROW_LENGTH, GL.UNPACK_SWAP_BYTES, GL.PACK_ALIGNMENT,
              GL.PACK_SKIP_ROWS, GL.MAP_COLOR, GL.RED_SCALE, GL.INDEX_SHIFT, GL.INDEX_OFFSET, GL.DEPTH_BIAS,
              GL.LIGHT_MODEL_AMBIENT, GL.LIGHT_MODEL_LOCAL_VIEWER, GL.LIGHT_MODEL_TWO_SIDE, GL.COLOR_MATERIAL_FACE,
              GL.COLOR_MATERIAL_PARAMETER, GL.MAP1_GRID_SEGMENTS, GL.MAP2_GRID_SEGMENTS, GL.TRANSFORM_HINT_APPLE,
              GL.CLIP_VOLUME_CLIPPING_HINT_EXT, GL.LIGHT_MODEL_SPECULAR_VECTOR_APPLE):
        getf(e, 4)
        geti(e, 4)
    for p in (GL.SPOT_EXPONENT, GL.SPOT_CUTOFF, GL.CONSTANT_ATTENUATION):
        c("glGetLightfv", GL.LIGHT0, p, Out(1, "f"))
    c("glGetMaterialfv", GL.FRONT, GL.SHININESS, Out(1, "f"))
    c("glGetMaterialfv", GL.BACK, GL.SHININESS, Out(1, "f"))
    c("glGetTexParameterfv", GL.TEXTURE_2D, GL.TEXTURE_PRIORITY, Out(1, "f"))
    c("glGetTexGeniv", GL.R, GL.TEXTURE_GEN_MODE, Out(1, "i"))
    c("glGetTexGeniv", GL.Q, GL.TEXTURE_GEN_MODE, Out(1, "i"))
    restore = [
        ("glAlphaFunc", (GL.ALWAYS, 0.0)), ("glDrawBuffer", (GL.BACK,)), ("glReadBuffer", (GL.BACK,)),
        ("glHint", (GL.FOG_HINT, GL.DONT_CARE)), ("glHint", (GL.TRANSFORM_HINT_APPLE, GL.DONT_CARE)),
        ("glHint", (GL.CLIP_VOLUME_CLIPPING_HINT_EXT, GL.DONT_CARE)), ("glFogi", (GL.FOG_MODE, GL.EXP)),
        ("glFogf", (GL.FOG_DENSITY, 1.0)), ("glFogf", (GL.FOG_START, 0.0)), ("glFogf", (GL.FOG_INDEX, 0.0)),
        ("glFogfv", (GL.FOG_COLOR, floats(0, 0, 0, 0))), ("glLineWidth", (1.0,)), ("glPointSize", (1.0,)),
        ("glViewport", (0, 0, 320, 240)), ("glScissor", (0, 0, 320, 240)), ("glDepthRange", (0.0, 1.0)),
        ("glClearColor", (0.0, 0.0, 0.0, 0.0)), ("glClearDepth", (1.0,)), ("glClearStencil", (0,)),
        ("glClearIndex", (0.0,)), ("glClearAccum", (0.0, 0.0, 0.0, 0.0)), ("glStencilFunc", (GL.ALWAYS, 0, 0xffffffff)),
        ("glStencilOp", (GL.KEEP, GL.KEEP, GL.KEEP)), ("glStencilMask", (0xffffffff,)), ("glLogicOp", (GL.COPY,)),
        ("glColorMask", (1, 1, 1, 1)), ("glDepthMask", (1,)), ("glIndexMask", (0xffffffff,)),
        ("glPolygonOffset", (0.0, 0.0)), ("glLineStipple", (1, 0xffff)), ("glPixelZoom", (1.0, 1.0)),
        ("glPixelStorei", (GL.UNPACK_ALIGNMENT, 4)), ("glPixelStorei", (GL.UNPACK_SWAP_BYTES, 0)),
        ("glPixelStorei", (GL.PACK_ALIGNMENT, 4)), ("glPixelTransferi", (GL.MAP_COLOR, 0)),
        ("glPixelTransferf", (GL.RED_SCALE, 1.0)), ("glPixelTransferi", (GL.INDEX_SHIFT, 0)),
        ("glPixelTransferi", (GL.INDEX_OFFSET, 0)), ("glPixelTransferf", (GL.DEPTH_BIAS, 0.0)),
        ("glLightModeli", (GL.LIGHT_MODEL_LOCAL_VIEWER, 0)), ("glLightModeli", (GL.LIGHT_MODEL_TWO_SIDE, 0)),
        ("glLightModeli", (GL.LIGHT_MODEL_SPECULAR_VECTOR_APPLE, 0)),
        ("glLightModelfv", (GL.LIGHT_MODEL_AMBIENT, floats(0.2, 0.2, 0.2, 1))),
        ("glColorMaterial", (GL.FRONT_AND_BACK, GL.AMBIENT_AND_DIFFUSE)),
        ("glLightf", (GL.LIGHT0, GL.SPOT_EXPONENT, 0.0)), ("glLightf", (GL.LIGHT0, GL.SPOT_CUTOFF, 180.0)),
        ("glMaterialf", (GL.FRONT_AND_BACK, GL.SHININESS, 0.0)),
        ("glTexParameterf", (GL.TEXTURE_2D, GL.TEXTURE_PRIORITY, 1.0)),
        ("glTexGeni", (GL.Q, GL.TEXTURE_GEN_MODE, GL.EYE_LINEAR)), ("glMapGrid1f", (1, 0.0, 1.0)),
        ("glMapGrid2f", (1, 0.0, 1.0, 1, 0.0, 1.0)),
    ]
    for fn, args in restore:
        c(fn, *args)

    # ---- Matrix, attribute and name stacks ----
    for mode, depth in ((GL.MODELVIEW, GL.MODELVIEW_STACK_DEPTH), (GL.PROJECTION, GL.PROJECTION_STACK_DEPTH),
                        (GL.TEXTURE, GL.TEXTURE_STACK_DEPTH)):
        c("glMatrixMode", mode)
        c("glPopMatrix")
        for i in range(34):
            c("glPushMatrix")
        geti(depth, 1)
        for i in range(34):
            c("glPopMatrix")
        geti(depth, 1)
    c("glMatrixMode", GL.MODELVIEW)
    c("glPopAttrib")
    for i in range(18):
        c("glPushAttrib", 0x1)
    geti(GL.ATTRIB_STACK_DEPTH, 1)
    for i in range(18):
        c("glPopAttrib")
    c("glPopClientAttrib")
    for i in range(18):
        c("glPushClientAttrib", 0x1)
    geti(GL.CLIENT_ATTRIB_STACK_DEPTH, 1)
    for i in range(18):
        c("glPopClientAttrib")
    # The name stack is ignored in render mode
    c("glPushName", 1)
    c("glPopName")
    c("glPopName")
    c("glLoadName", 1)
    geti(GL.NAME_STACK_DEPTH, 1)

    # ---- Transformation ----
    c("glLoadMatrixf", floats(*range(1, 17)))
    getf(GL.MODELVIEW_MATRIX)
    c("glMultMatrixd", doubles(2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 1, 2, 3, 1))
    getf(GL.MODELVIEW_MATRIX)
    c("glLoadIdentity")
    c("glRotatef", 90.0, 0.0, 0.0, 0.0)
    getf(GL.MODELVIEW_MATRIX)
    c("glLoadIdentity")
    c("glRotatef", 30.0, 1.0, 2.0, 3.0)
    getf(GL.MODELVIEW_MATRIX)
    c("glLoadIdentity")
    c("glFrustum", -1.0, 1.0, -1.0, 1.0, 0.0, 10.0)
    c("glFrustum", -1.0, 1.0, -1.0, 1.0, -1.0, 10.0)
    c("glFrustum", -1.0, -1.0, -1.0, 1.0, 1.0, 10.0)
    c("glFrustum", -1.0, 1.0, -1.0, 1.0, 5.0, 5.0)
    getf(GL.MODELVIEW_MATRIX)
    c("glOrtho", -1.0, -1.0, -1.0, 1.0, 1.0, 10.0)
    c("glOrtho", -1.0, 1.0, 2.0, 2.0, 1.0, 10.0)
    c("glOrtho", -1.0, 1.0, -1.0, 1.0, 3.0, 3.0)
    getf(GL.MODELVIEW_MATRIX)
    c("glLoadIdentity")
    c("glFrustum", -1.0, 2.0, -3.0, 4.0, 1.0, 10.0)
    getf(GL.MODELVIEW_MATRIX)
    c("glLoadIdentity")
    c("glOrtho", -1.0, 2.0, -3.0, 4.0, 1.0, 10.0)
    c("glTranslated", 1.0, 2.0, 3.0)
    c("glScalef", 2.0, 3.0, 4.0)
    getf(GL.MODELVIEW_MATRIX)
    c("glLoadIdentity")

    # ---- Lights and materials, set and read back ----
    lights = (GL.AMBIENT, GL.DIFFUSE, GL.SPECULAR, GL.POSITION, GL.SPOT_DIRECTION, GL.SPOT_EXPONENT, GL.SPOT_CUTOFF,
              GL.CONSTANT_ATTENUATION, GL.LINEAR_ATTENUATION, GL.QUADRATIC_ATTENUATION)
    for light in (GL.LIGHT0, GL.LIGHT1, GL.LIGHT0 + 7):
        light = light if hasattr(light, "name") else GL(light)
        for p in lights:
            c("glGetLightfv", light, p, Out(5, "f"))
    c("glTranslatef", 1.0, 2.0, 3.0)
    c("glLightfv", GL.LIGHT1, GL.AMBIENT, floats(0.1, 0.2, 2.0, -1.0))
    c("glLightiv", GL.LIGHT1, GL.DIFFUSE, ints(0x7fffffff, 0, 0x40000000, 0x80000000))
    c("glLightfv", GL.LIGHT1, GL.SPECULAR, floats(0.5, 0.25, 0.125, 1))
    c("glLightfv", GL.LIGHT1, GL.POSITION, floats(1, 1, 1, 1))
    c("glLightiv", GL.LIGHT1, GL.SPOT_DIRECTION, ints(0, 3, 4))
    c("glLighti", GL.LIGHT1, GL.SPOT_EXPONENT, 7)
    c("glLightf", GL.LIGHT1, GL.SPOT_CUTOFF, 45.5)
    c("glLightf", GL.LIGHT1, GL.CONSTANT_ATTENUATION, 2.0)
    c("glLightf", GL.LIGHT1, GL.LINEAR_ATTENUATION, 0.5)
    c("glLightfv", GL.LIGHT1, GL.QUADRATIC_ATTENUATION, floats(0.25))
    c("glLoadIdentity")
    for p in lights:
        c("glGetLightfv", GL.LIGHT1, p, Out(5, "f"))
        c("glGetLightiv", GL.LIGHT1, p, Out(5, "i"))
    mats = (GL.AMBIENT, GL.DIFFUSE, GL.SPECULAR, GL.EMISSION, GL.SHININESS, GL.COLOR_INDEXES, GL.AMBIENT_AND_DIFFUSE)
    for face in (GL.FRONT, GL.BACK):
        for p in mats:
            c("glGetMaterialfv", face, p, Out(5, "f"))
    c("glMaterialfv", GL.FRONT, GL.AMBIENT, floats(0.1, 0.2, 2.0, -1.0))
    c("glMaterialiv", GL.BACK, GL.DIFFUSE, ints(0x7fffffff, 0, 0x40000000, 0x80000000))
    c("glMaterialfv", GL.FRONT_AND_BACK, GL.SPECULAR, floats(0.5, 0.25, 0.125, 1))
    c("glMaterialfv", GL.FRONT, GL.EMISSION, floats(0.3, 0.3, 0.3, 0.3))
    c("glMateriali", GL.BACK, GL.SHININESS, 64)
    c("glMaterialfv", GL.FRONT, GL.AMBIENT_AND_DIFFUSE, floats(0.6, 0.7, 0.8, 0.9))
    c("glMaterialfv", GL.FRONT, GL.COLOR_INDEXES, floats(1, 2, 3))
    for face in (GL.FRONT, GL.BACK):
        for p in mats:
            c("glGetMaterialfv", face, p, Out(5, "f"))
            c("glGetMaterialiv", face, p, Out(5, "i"))
    # Colour material: the current colour goes into the material while it is on
    c("glColorMaterial", GL.FRONT, GL.EMISSION)
    c("glEnable", GL.COLOR_MATERIAL)
    c("glGetMaterialfv", GL.FRONT, GL.EMISSION, Out(4, "f"), note="at glEnable")
    c("glColor4f", 0.25, 0.5, 0.75, 1.0)
    c("glGetMaterialfv", GL.FRONT, GL.EMISSION, Out(4, "f"), note="after glColor")
    c("glMaterialfv", GL.FRONT, GL.EMISSION, floats(1, 1, 1, 1))
    c("glGetMaterialfv", GL.FRONT, GL.EMISSION, Out(4, "f"), note="after glMaterial of the tracked one")
    c("glDisable", GL.COLOR_MATERIAL)
    c("glColorMaterial", GL.FRONT_AND_BACK, GL.AMBIENT_AND_DIFFUSE)
    c("glColor4f", 1.0, 1.0, 1.0, 1.0)
    getf(GL.LIGHT_MODEL_AMBIENT, 4)
    geti(GL.LIGHT_MODEL_AMBIENT, 4)

    # ---- Texture environment, generation and parameters ----
    for target, p, n in ((GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, 1), (GL.TEXTURE_ENV, GL.TEXTURE_ENV_COLOR, 4),
                         (GL.TEXTURE_ENV, bad, 1), (bad, GL.TEXTURE_ENV_MODE, 1)):
        c("glGetTexEnvfv", target, p, Out(5, "f"))
        c("glGetTexEnviv", target, p, Out(5, "i"))
    c("glTexEnvfv", GL.TEXTURE_ENV, GL.TEXTURE_ENV_COLOR, floats(2, -1, 0.5, 0.25))
    c("glTexEnvf", GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, float(GL.DECAL))
    c("glGetTexEnvfv", GL.TEXTURE_ENV, GL.TEXTURE_ENV_COLOR, Out(5, "f"))
    c("glGetTexEnviv", GL.TEXTURE_ENV, GL.TEXTURE_ENV_COLOR, Out(5, "i"))
    c("glGetTexEnviv", GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, Out(2, "i"))
    c("glTexEnvfv", GL.TEXTURE_ENV, GL.TEXTURE_ENV_COLOR, floats(0, 0, 0, 0))
    c("glTexEnvi", GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, GL.MODULATE)
    for coord in (GL.S, GL.T, GL.R, GL.Q):
        for p in (GL.TEXTURE_GEN_MODE, GL.OBJECT_PLANE, GL.EYE_PLANE):
            c("glGetTexGenfv", coord, p, Out(5, "f"))
    c("glTranslatef", 1.0, 2.0, 3.0)
    c("glTexGenfv", GL.S, GL.EYE_PLANE, floats(1, 2, 3, 4))
    c("glTexGendv", GL.T, GL.OBJECT_PLANE, doubles(5, 6, 7, 8))
    c("glTexGeniv", GL.R, GL.EYE_PLANE, ints(1, 0, 0, 0))
    c("glTexGenf", GL.S, GL.TEXTURE_GEN_MODE, float(GL.SPHERE_MAP))
    c("glLoadIdentity")
    for coord in (GL.S, GL.T, GL.R):
        for p in (GL.TEXTURE_GEN_MODE, GL.OBJECT_PLANE, GL.EYE_PLANE):
            c("glGetTexGenfv", coord, p, Out(5, "f"))
            c("glGetTexGendv", coord, p, Out(5, "d"))
            c("glGetTexGeniv", coord, p, Out(5, "i"))
    c("glGetTexGeniv", bad, GL.EYE_PLANE, Out(5, "i"))
    c("glGetTexGeniv", GL.S, bad, Out(5, "i"))
    c("glTexGenfv", GL.S, GL.EYE_PLANE, floats(1, 0, 0, 0))
    c("glTexGenfv", GL.T, GL.OBJECT_PLANE, floats(0, 1, 0, 0))
    c("glTexGenfv", GL.R, GL.EYE_PLANE, floats(0, 0, 0, 0))
    c("glTexGeni", GL.S, GL.TEXTURE_GEN_MODE, GL.EYE_LINEAR)

    tparams = (GL.TEXTURE_MAG_FILTER, GL.TEXTURE_MIN_FILTER, GL.TEXTURE_WRAP_S, GL.TEXTURE_WRAP_T, GL.TEXTURE_BORDER_COLOR,
               GL.TEXTURE_PRIORITY, GL.TEXTURE_RESIDENT, GL.TEXTURE_WRAP_R, GL.TEXTURE_MIN_LOD, GL.TEXTURE_MAX_LOD,
               GL.TEXTURE_BASE_LEVEL, GL.TEXTURE_MAX_LEVEL, GL.TEXTURE_LOD_BIAS_EXT, GL.TEXTURE_MAX_ANISOTROPY_EXT, bad)
    for target in (GL.TEXTURE_2D, GL.TEXTURE_1D, GL.TEXTURE_3D, GL.PROXY_TEXTURE_2D):
        for p in tparams:
            c("glGetTexParameterfv", target, p, Out(5, "f"))
    c("glTexParameterfv", GL.TEXTURE_2D, GL.TEXTURE_BORDER_COLOR, floats(2, -1, 0.5, 0.25))
    c("glTexParameteriv", GL.TEXTURE_1D, GL.TEXTURE_BORDER_COLOR, ints(0x7fffffff, 0, 0x40000000, 0x80000000))
    c("glTexParameterf", GL.TEXTURE_2D, GL.TEXTURE_MIN_FILTER, float(GL.LINEAR))
    c("glTexParameteri", GL.TEXTURE_2D, GL.TEXTURE_WRAP_S, GL.CLAMP)
    c("glTexParameteri", GL.TEXTURE_2D, GL.TEXTURE_WRAP_T, GL.CLAMP_TO_EDGE)
    c("glTexParameterf", GL.TEXTURE_2D, GL.TEXTURE_PRIORITY, 0.5)
    for target in (GL.TEXTURE_2D, GL.TEXTURE_1D):
        for p in tparams[:7]:
            c("glGetTexParameterfv", target, p, Out(5, "f"))
            c("glGetTexParameteriv", target, p, Out(5, "i"))

    # ---- Texture objects ----
    names = Out(3, "i")
    c("glGenTextures", 3, names)
    c("glGenTextures", 0, Out(1, "i"))
    c("glIsTexture", 1, note="named, never bound")
    c("glBindTexture", GL.TEXTURE_2D, 1)
    c("glIsTexture", 1)
    geti(GL.TEXTURE_BINDING_2D, 1)
    c("glGetTexParameteriv", GL.TEXTURE_2D, GL.TEXTURE_WRAP_S, Out(1, "i"), note="a new texture")
    c("glBindTexture", GL.TEXTURE_1D, 1, note="a 2D texture's name")
    c("glBindTexture", GL.TEXTURE_1D, 2)
    c("glBindTexture", GL.TEXTURE_2D, 2, note="a 1D texture's name")
    geti(GL.TEXTURE_BINDING_1D, 1)
    c("glBindTexture", GL.TEXTURE_2D, 777, note="a name glGenTextures did not give")
    c("glIsTexture", 777)
    image = data(bytes([0x40, 0x80, 0xc0, 0xff] * 64), "image")
    c("glTexImage2D", GL.TEXTURE_2D, 0, GL.RGBA, 8, 8, 0, GL.RGBA, GL.UNSIGNED_BYTE, image)
    c("glAreTexturesResident", 2, ints(1, 777), Out(2, "b"))
    c("glAreTexturesResident", 2, ints(1, 555), Out(2, "b"), note="555 is no texture")
    c("glAreTexturesResident", 2, ints(1, 0), Out(2, "b"))
    c("glAreTexturesResident", -1, ints(1, 0), Out(2, "b"))
    c("glAreTexturesResident", 0, ints(1, 0), Out(2, "b"))
    c("glPrioritizeTextures", 3, ints(1, 777, 555), floats(0.25, 2.0, 0.5))
    c("glPrioritizeTextures", -1, ints(1), floats(0.25))
    c("glPrioritizeTextures", 1, ints(0), floats(0.25))
    c("glGetTexParameterfv", GL.TEXTURE_2D, GL.TEXTURE_PRIORITY, Out(1, "f"), note="texture 777")
    c("glBindTexture", GL.TEXTURE_2D, 1)
    c("glGetTexParameterfv", GL.TEXTURE_2D, GL.TEXTURE_PRIORITY, Out(1, "f"), note="texture 1")
    c("glBindTexture", GL.TEXTURE_2D, 777)
    c("glDeleteTextures", 1, ints(777))
    geti(GL.TEXTURE_BINDING_2D, 1)
    c("glIsTexture", 777)
    c("glGenTextures", 2, Out(2, "i"), note="after deleting 777")

    # ---- Texture images: what is refused, and the level parameters ----
    T2 = GL.TEXTURE_2D
    teximages = [
        (bad, 0, GL.RGBA, 8, 8, 0, GL.RGBA, GL.UNSIGNED_BYTE), (T2, -1, GL.RGBA, 8, 8, 0, GL.RGBA, GL.UNSIGNED_BYTE),
        (T2, 11, GL.RGBA, 1, 1, 0, GL.RGBA, GL.UNSIGNED_BYTE), (T2, 20, GL.RGBA, 1, 1, 0, GL.RGBA, GL.UNSIGNED_BYTE),
        (T2, 0, bad, 8, 8, 0, GL.RGBA, GL.UNSIGNED_BYTE), (T2, 0, 0, 8, 8, 0, GL.RGBA, GL.UNSIGNED_BYTE),
        (T2, 0, 5, 8, 8, 0, GL.RGBA, GL.UNSIGNED_BYTE), (T2, 0, 3, 8, 8, 0, GL.RGBA, GL.UNSIGNED_BYTE),
        (T2, 0, GL.RGBA, 7, 8, 0, GL.RGBA, GL.UNSIGNED_BYTE), (T2, 0, GL.RGBA, 8, 6, 0, GL.RGBA, GL.UNSIGNED_BYTE),
        (T2, 0, GL.RGBA, -8, 8, 0, GL.RGBA, GL.UNSIGNED_BYTE), (T2, 0, GL.RGBA, 2048, 8, 0, GL.RGBA, GL.UNSIGNED_BYTE),
        (T2, 0, GL.RGBA, 0, 0, 0, GL.RGBA, GL.UNSIGNED_BYTE), (T2, 0, GL.RGBA, 8, 8, 2, GL.RGBA, GL.UNSIGNED_BYTE),
        (T2, 0, GL.RGBA, 8, 8, -1, GL.RGBA, GL.UNSIGNED_BYTE), (T2, 0, GL.RGBA, 10, 10, 1, GL.RGBA, GL.UNSIGNED_BYTE),
        (T2, 0, GL.RGBA, 8, 8, 0, bad, GL.UNSIGNED_BYTE), (T2, 0, GL.RGBA, 8, 8, 0, GL.RGBA, bad),
        (T2, 0, GL.RGBA, 8, 8, 0, GL.DEPTH_COMPONENT, GL.UNSIGNED_BYTE), (T2, 0, GL.RGBA, 8, 8, 0, GL.STENCIL_INDEX, GL.UNSIGNED_BYTE),
        (T2, 0, GL.RGBA, 8, 8, 0, GL.COLOR_INDEX, GL.BITMAP), (T2, 0, GL.RGBA, 8, 8, 0, GL.RGBA, GL.BITMAP),
        (T2, 0, GL.RGBA, 8, 8, 0, GL.RGB, GL.UNSIGNED_SHORT_4_4_4_4), (T2, 0, GL.RGBA, 8, 8, 0, GL.RGBA, GL.UNSIGNED_SHORT_5_6_5),
        (T2, 0, GL.RGB5_A1, 8, 8, 0, GL.LUMINANCE_ALPHA, GL.UNSIGNED_BYTE), (T2, 0, GL.LUMINANCE8_ALPHA8, 8, 4, 0, GL.RGB, GL.FLOAT),
        (GL.PROXY_TEXTURE_2D, 0, GL.RGBA8, 64, 32, 0, GL.RGBA, GL.UNSIGNED_BYTE),
    ]
    levelp = (GL.TEXTURE_WIDTH, GL.TEXTURE_HEIGHT, GL.TEXTURE_INTERNAL_FORMAT, GL.TEXTURE_BORDER, GL.TEXTURE_RED_SIZE,
              GL.TEXTURE_GREEN_SIZE, GL.TEXTURE_BLUE_SIZE, GL.TEXTURE_ALPHA_SIZE, GL.TEXTURE_LUMINANCE_SIZE,
              GL.TEXTURE_INTENSITY_SIZE)
    c("glBindTexture", T2, 1)
    for a in teximages:
        c("glTexImage2D", *a, image)
        if a[0] == bad:
            continue
        for p in levelp[:4]:
            c("glGetTexLevelParameteriv", a[0], max(a[1], 0) if a[1] < 11 else 0, p, Out(1, "i"), err=False)
        error()
    for fmt in GL.group("InternalFormat"):
        c("glTexImage2D", T2, 0, fmt, 4, 4, 0, GL.RGBA, GL.UNSIGNED_BYTE, image)
        for p in levelp[2:]:
            c("glGetTexLevelParameteriv", T2, 0, p, Out(1, "i"), err=False)
        error()
    c("glTexImage2D", GL.PROXY_TEXTURE_2D, 0, GL.RGBA, 2048, 2048, 0, GL.RGBA, GL.UNSIGNED_BYTE, image, note="too big for a proxy")
    for p in levelp[:4]:
        c("glGetTexLevelParameteriv", GL.PROXY_TEXTURE_2D, 0, p, Out(1, "i"))
    c("glGetTexLevelParameterfv", T2, 0, GL.TEXTURE_WIDTH, Out(2, "f"))
    c("glGetTexLevelParameteriv", T2, 0, bad, Out(1, "i"))
    c("glGetTexLevelParameteriv", bad, 0, GL.TEXTURE_WIDTH, Out(1, "i"))
    c("glGetTexLevelParameteriv", T2, -1, GL.TEXTURE_WIDTH, Out(1, "i"))
    c("glGetTexLevelParameteriv", T2, 30, GL.TEXTURE_WIDTH, Out(1, "i"))
    c("glGetTexLevelParameteriv", T2, 3, GL.TEXTURE_WIDTH, Out(1, "i"), note="a level never given")
    c("glGetTexLevelParameteriv", T2, 0, GL.TEXTURE_COMPRESSED_ARB, Out(1, "i"))
    c("glGetTexLevelParameteriv", T2, 0, GL.TEXTURE_DEPTH, Out(1, "i"))
    c("glTexImage2D", T2, 0, GL.RGBA, 8, 8, 0, GL.RGBA, GL.UNSIGNED_BYTE, image)
    subs = [(T2, 0, 0, 0, 8, 8, GL.RGBA, GL.UNSIGNED_BYTE), (T2, 0, 4, 4, 8, 8, GL.RGBA, GL.UNSIGNED_BYTE),
            (T2, 0, -1, 0, 4, 4, GL.RGBA, GL.UNSIGNED_BYTE), (T2, 1, 0, 0, 4, 4, GL.RGBA, GL.UNSIGNED_BYTE),
            (T2, 0, 0, 0, -4, 4, GL.RGBA, GL.UNSIGNED_BYTE), (T2, 0, 0, 0, 4, 4, bad, GL.UNSIGNED_BYTE),
            (T2, 0, 0, 0, 4, 4, GL.RGBA, bad), (bad, 0, 0, 0, 4, 4, GL.RGBA, GL.UNSIGNED_BYTE),
            (T2, 0, 0, 0, 0, 0, GL.RGBA, GL.UNSIGNED_BYTE)]
    for a in subs:
        c("glTexSubImage2D", *a, image)
    c("glBindTexture", T2, 0)

    # ---- Vertex arrays ----
    arr = floats(*[0.0] * 16)
    c("glVertexPointer", 4, GL.SHORT, 20, arr)
    c("glNormalPointer", GL.BYTE, 8, arr)
    c("glColorPointer", 3, GL.UNSIGNED_SHORT, 12, arr)
    c("glIndexPointer", GL.SHORT, 6, arr)
    c("glTexCoordPointer", 1, GL.DOUBLE, 24, arr)
    c("glEdgeFlagPointer", 3, arr)
    arrays = (GL.VERTEX_ARRAY_SIZE, GL.VERTEX_ARRAY_TYPE, GL.VERTEX_ARRAY_STRIDE, GL.NORMAL_ARRAY_TYPE,
              GL.NORMAL_ARRAY_STRIDE, GL.COLOR_ARRAY_SIZE, GL.COLOR_ARRAY_TYPE, GL.COLOR_ARRAY_STRIDE,
              GL.INDEX_ARRAY_TYPE, GL.INDEX_ARRAY_STRIDE, GL.TEXTURE_COORD_ARRAY_SIZE, GL.TEXTURE_COORD_ARRAY_TYPE,
              GL.TEXTURE_COORD_ARRAY_STRIDE, GL.EDGE_FLAG_ARRAY_STRIDE)
    for e in arrays:
        geti(e, 1)
    pointers = (GL.VERTEX_ARRAY_POINTER, GL.NORMAL_ARRAY_POINTER, GL.COLOR_ARRAY_POINTER, GL.INDEX_ARRAY_POINTER,
                GL.TEXTURE_COORD_ARRAY_POINTER, GL.EDGE_FLAG_ARRAY_POINTER, GL.FEEDBACK_BUFFER_POINTER,
                GL.SELECTION_BUFFER_POINTER, GL.SECONDARY_COLOR_ARRAY_POINTER_EXT, bad)
    for e in pointers:
        c("glGetPointerv", e, Out(1, "p"))
    c("glClientActiveTextureARB", GL.TEXTURE1_ARB)
    geti(GL.TEXTURE_COORD_ARRAY_SIZE, 1)
    c("glGetPointerv", GL.TEXTURE_COORD_ARRAY_POINTER, Out(1, "p"), note="unit 1")
    c("glClientActiveTextureARB", GL.TEXTURE0_ARB)
    states = (GL.VERTEX_ARRAY, GL.NORMAL_ARRAY, GL.COLOR_ARRAY, GL.INDEX_ARRAY, GL.TEXTURE_COORD_ARRAY, GL.EDGE_FLAG_ARRAY)
    for fmt in GL.group("InterleavedArrayFormat"):
        for e in states:
            c("glDisableClientState", e, err=False)
        c("glInterleavedArrays", fmt, 0, arr)
        for e in states:
            c("glIsEnabled", e, err=False)
        for e in arrays:
            c("glGetIntegerv", e, Out(1, "i"), err=False)
        error()
    c("glInterleavedArrays", GL.T2F_C4UB_V3F, 40, arr)
    for e in arrays:
        c("glGetIntegerv", e, Out(1, "i"), err=False)
    for e in states:
        c("glDisableClientState", e, err=False)
    c("glVertexPointer", 4, GL.FLOAT, 0, arr)
    c("glNormalPointer", GL.FLOAT, 0, arr)
    c("glColorPointer", 4, GL.FLOAT, 0, arr)
    c("glIndexPointer", GL.FLOAT, 0, arr)
    c("glTexCoordPointer", 4, GL.FLOAT, 0, arr)
    c("glEdgeFlagPointer", 0, arr)

    # ---- Current values and the raster position ----
    c("glColor3ub", 255, 128, 0)
    getf(GL.CURRENT_COLOR, 4)
    geti(GL.CURRENT_COLOR, 4)
    c("glColor4s", 32767, -32768, 0, 16384)
    getf(GL.CURRENT_COLOR, 4)
    c("glColor4f", 2.0, -1.0, 0.5, 0.25)
    getf(GL.CURRENT_COLOR, 4)
    geti(GL.CURRENT_COLOR, 4)
    c("glNormal3b", 127, -128, 0)
    getf(GL.CURRENT_NORMAL, 3)
    geti(GL.CURRENT_NORMAL, 3)
    c("glNormal3f", 2.0, 3.0, 4.0)
    getf(GL.CURRENT_NORMAL, 3)
    geti(GL.CURRENT_NORMAL, 3)
    c("glTexCoord1f", 0.5)
    getf(GL.CURRENT_TEXTURE_COORDS, 4)
    c("glTexCoord3s", 1, 2, 3)
    getf(GL.CURRENT_TEXTURE_COORDS, 4)
    c("glMultiTexCoord4fARB", GL.TEXTURE1_ARB, 5.0, 6.0, 7.0, 8.0)
    getf(GL.CURRENT_TEXTURE_COORDS, 4)
    c("glActiveTextureARB", GL.TEXTURE1_ARB)
    getf(GL.CURRENT_TEXTURE_COORDS, 4)
    c("glActiveTextureARB", GL.TEXTURE0_ARB)
    c("glIndexf", 2.5)
    getf(GL.CURRENT_INDEX, 1)
    geti(GL.CURRENT_INDEX, 1)
    c("glIndexub", 200)
    getf(GL.CURRENT_INDEX, 1)
    c("glEdgeFlag", 0)
    geti(GL.EDGE_FLAG, 1)
    c("glEdgeFlagv", data(bytes([7, 0, 0, 0]), "{7}"))
    geti(GL.EDGE_FLAG, 1)
    c("glColor4f", 0.25, 0.5, 0.75, 1.0)
    c("glTexCoord4f", 1.0, 2.0, 3.0, 4.0)
    raster = (GL.CURRENT_RASTER_POSITION, GL.CURRENT_RASTER_POSITION_VALID, GL.CURRENT_RASTER_DISTANCE,
              GL.CURRENT_RASTER_COLOR, GL.CURRENT_RASTER_TEXTURE_COORDS, GL.CURRENT_RASTER_INDEX)
    for fn, args in (("glRasterPos2f", (0.5, -0.5)), ("glRasterPos3f", (0.0, 0.0, 0.5)), ("glRasterPos4f", (1.0, 1.0, 1.0, 2.0)),
                     ("glRasterPos2i", (5, 0)), ("glRasterPos3f", (0.0, 0.0, 2.0)), ("glRasterPos2f", (0.25, 0.25))):
        c(fn, *args)
        for e in raster:
            getf(e, 4)
    c("glOrtho", 0.0, 320.0, 0.0, 240.0, -5.0, 5.0)
    c("glRasterPos3s", 10, 20, -3)
    for e in raster:
        getf(e, 4)
    c("glBitmap", 0, 0, 0.0, 0.0, 7.5, -2.25, data(bytes(4), "nothing"))
    getf(GL.CURRENT_RASTER_POSITION, 4)
    c("glBitmap", -1, 0, 0.0, 0.0, 0.0, 0.0, data(bytes(4), "nothing"))
    c("glLoadIdentity")
    c("glColor4f", 1.0, 1.0, 1.0, 1.0)
    c("glTexCoord4f", 0.0, 0.0, 0.0, 1.0)
    c("glMultiTexCoord4fARB", GL.TEXTURE1_ARB, 0.0, 0.0, 0.0, 1.0)
    c("glNormal3f", 0.0, 0.0, 1.0)
    c("glEdgeFlag", 1)
    c("glIndexi", 1)
    c("glRasterPos4f", 0.0, 0.0, 0.0, 1.0)

    # ---- Clip planes, stipples and pixel maps ----
    c("glTranslatef", 1.0, 2.0, 3.0)
    c("glClipPlane", GL.CLIP_PLANE0 + 2, doubles(1, 2, 3, 4))
    c("glLoadIdentity")
    c("glGetClipPlane", GL.CLIP_PLANE0 + 2, Out(4, "d"))
    c("glGetClipPlane", GL.CLIP_PLANE0, Out(4, "d"))
    c("glClipPlane", GL.CLIP_PLANE0 + 2, doubles(0, 0, 0, 0))
    c("glGetPolygonStipple", Out(128, "b"))
    c("glPolygonStipple", data(bytes(range(128)), "0 to 127"))
    c("glGetPolygonStipple", Out(128, "b"))
    c("glPixelStorei", GL.PACK_LSB_FIRST, 1)
    c("glGetPolygonStipple", Out(128, "b"), note="GL_PACK_LSB_FIRST")
    c("glPixelStorei", GL.PACK_LSB_FIRST, 0)
    c("glPixelStorei", GL.UNPACK_LSB_FIRST, 1)
    c("glPolygonStipple", data(bytes(range(128)), "0 to 127"), note="GL_UNPACK_LSB_FIRST")
    c("glPixelStorei", GL.UNPACK_LSB_FIRST, 0)
    c("glGetPolygonStipple", Out(128, "b"))
    c("glPolygonStipple", data(bytes([255] * 128), "all ones"))
    maps = GL.group("PixelMap")
    for m in maps:
        c("glGetPixelMapfv", m, Out(4, "f"))
        c("glGetPixelMapuiv", m, Out(4, "x"))
        c("glGetPixelMapusv", m, Out(4, "h"))
    c("glGetPixelMapfv", bad, Out(4, "f"))
    c("glPixelMapfv", GL.PIXEL_MAP_R_TO_R, 3, floats(0.25, 2.0, -1.0))
    c("glPixelMapuiv", GL.PIXEL_MAP_G_TO_G, 2, ints(0xffffffff, 0x40000000))
    c("glPixelMapusv", GL.PIXEL_MAP_B_TO_B, 2, shorts(0xffff, 0x4000))
    c("glPixelMapfv", GL.PIXEL_MAP_I_TO_I, 4, floats(1.6, 2.4, 300.0, -3.0))
    c("glPixelMapuiv", GL.PIXEL_MAP_S_TO_S, 2, ints(5, 0xffffffff))
    c("glPixelMapfv", GL.PIXEL_MAP_I_TO_R, 2, floats(0.5, 0.75))
    c("glPixelMapfv", GL.PIXEL_MAP_I_TO_I, 3, floats(0, 1, 2), note="not a power of two")
    c("glPixelMapfv", GL.PIXEL_MAP_R_TO_R, 0, floats(0))
    c("glPixelMapfv", GL.PIXEL_MAP_R_TO_R, -1, floats(0))
    c("glPixelMapfv", GL.PIXEL_MAP_R_TO_R, 100000, floats(0))
    c("glPixelMapfv", bad, 1, floats(0))
    for m in maps[:6] + [GL.PIXEL_MAP_R_TO_R, GL.PIXEL_MAP_G_TO_G, GL.PIXEL_MAP_B_TO_B]:
        c("glGetPixelMapfv", m, Out(5, "f"))
        c("glGetPixelMapuiv", m, Out(5, "x"))
        c("glGetPixelMapusv", m, Out(5, "h"))
    for e in (GL.PIXEL_MAP_R_TO_R_SIZE, GL.PIXEL_MAP_I_TO_I_SIZE, GL.PIXEL_MAP_S_TO_S_SIZE, GL.PIXEL_MAP_I_TO_R_SIZE):
        geti(e, 1)
    for m in maps:
        c("glPixelMapfv", m, 1, floats(0))

    # ---- Attribute groups: what each bit of glPushAttrib brings back ----
    def change():
        for fn, args in [
            ("glAccum", None), ("glClearAccum", (0.5, 0.5, 0.5, 0.5)),
            ("glEnable", (GL.ALPHA_TEST,)), ("glAlphaFunc", (GL.GREATER, 0.5)), ("glEnable", (GL.BLEND,)),
            ("glBlendFunc", (GL.SRC_ALPHA, GL.ONE)), ("glBlendEquationEXT", (GL.FUNC_SUBTRACT_EXT,)),
            ("glBlendColorEXT", (0.5, 0.5, 0.5, 0.5)), ("glEnable", (GL.DITHER,)), ("glDrawBuffer", (GL.FRONT,)),
            ("glEnable", (GL.INDEX_LOGIC_OP,)), ("glEnable", (GL.COLOR_LOGIC_OP,)), ("glLogicOp", (GL.XOR,)),
            ("glColorMask", (0, 1, 0, 1)), ("glIndexMask", (5,)), ("glClearColor", (0.5, 0.5, 0.5, 0.5)),
            ("glClearIndex", (2.0,)),
            ("glColor4f", (0.5, 0.5, 0.5, 0.5)), ("glIndexi", (4,)), ("glNormal3f", (1.0, 0.0, 0.0)),
            ("glTexCoord4f", (0.5, 0.5, 0.5, 0.5)), ("glRasterPos4f", (0.5, 0.5, 0.5, 1.0)), ("glEdgeFlag", (0,)),
            ("glEnable", (GL.DEPTH_TEST,)), ("glDepthFunc", (GL.GEQUAL,)), ("glClearDepth", (0.5,)), ("glDepthMask", (0,)),
            ("glEnable", (GL.CLIP_PLANE0,)), ("glEnable", (GL.COLOR_MATERIAL,)), ("glEnable", (GL.CULL_FACE,)),
            ("glEnable", (GL.FOG,)), ("glEnable", (GL.LIGHTING,)), ("glEnable", (GL.LIGHT0,)), ("glEnable", (GL.LINE_SMOOTH,)),
            ("glEnable", (GL.LINE_STIPPLE,)), ("glEnable", (GL.NORMALIZE,)), ("glEnable", (GL.POINT_SMOOTH,)),
            ("glEnable", (GL.POLYGON_OFFSET_FILL,)), ("glEnable", (GL.POLYGON_OFFSET_LINE,)),
            ("glEnable", (GL.POLYGON_OFFSET_POINT,)), ("glEnable", (GL.POLYGON_SMOOTH,)),
            ("glEnable", (GL.POLYGON_STIPPLE,)), ("glEnable", (GL.SCISSOR_TEST,)), ("glEnable", (GL.STENCIL_TEST,)),
            ("glEnable", (GL.TEXTURE_1D,)), ("glEnable", (GL.TEXTURE_2D,)), ("glEnable", (GL.TEXTURE_GEN_S,)),
            ("glEnable", (GL.AUTO_NORMAL,)), ("glEnable", (GL.MAP1_VERTEX_3,)), ("glEnable", (GL.MAP2_VERTEX_3,)),
            ("glEnable", (GL.RESCALE_NORMAL_EXT,)),
            ("glMapGrid1f", (5, 1.0, 2.0)), ("glMapGrid2f", (6, 1.0, 2.0, 7, 3.0, 4.0)),
            ("glFogfv", (GL.FOG_COLOR, floats(0.5, 0.5, 0.5, 0.5))), ("glFogf", (GL.FOG_DENSITY, 0.5)),
            ("glFogf", (GL.FOG_START, 0.5)), ("glFogf", (GL.FOG_END, 0.75)), ("glFogi", (GL.FOG_MODE, GL.LINEAR)),
            ("glHint", (GL.PERSPECTIVE_CORRECTION_HINT, GL.NICEST)), ("glHint", (GL.POINT_SMOOTH_HINT, GL.NICEST)),
            ("glHint", (GL.LINE_SMOOTH_HINT, GL.NICEST)), ("glHint", (GL.POLYGON_SMOOTH_HINT, GL.NICEST)),
            ("glHint", (GL.FOG_HINT, GL.NICEST)), ("glHint", (GL.TRANSFORM_HINT_APPLE, GL.FASTEST)),
            ("glHint", (GL.CLIP_VOLUME_CLIPPING_HINT_EXT, GL.FASTEST)),
            ("glColorMaterial", (GL.BACK, GL.SPECULAR)), ("glMaterialf", (GL.FRONT, GL.SHININESS, 5.0)),
            ("glLightModelfv", (GL.LIGHT_MODEL_AMBIENT, floats(0.5, 0.5, 0.5, 0.5))),
            ("glLightModeli", (GL.LIGHT_MODEL_LOCAL_VIEWER, 1)), ("glLightModeli", (GL.LIGHT_MODEL_TWO_SIDE, 1)),
            ("glLightf", (GL.LIGHT0, GL.SPOT_EXPONENT, 5.0)), ("glShadeModel", (GL.FLAT,)),
            ("glLineWidth", (2.0,)), ("glLineStipple", (3, 0x5555)),
            ("glListBase", (7,)),
            ("glPixelTransferf", (GL.RED_BIAS, 0.5)), ("glPixelTransferi", (GL.MAP_COLOR, 1)), ("glPixelZoom", (2.0, 3.0)),
            ("glReadBuffer", (GL.FRONT,)),
            ("glPointSize", (2.0,)),
            ("glCullFace", (GL.FRONT,)), ("glFrontFace", (GL.CW,)), ("glPolygonMode", (GL.FRONT, GL.LINE)),
            ("glPolygonOffset", (0.5, 0.5)),
            ("glPolygonStipple", (data(bytes([0x55] * 128), "0x55"),)),
            ("glScissor", (1, 2, 3, 4)),
            ("glStencilFunc", (GL.EQUAL, 1, 3)), ("glClearStencil", (1,)), ("glStencilOp", (GL.INCR, GL.INCR, GL.INCR)),
            ("glStencilMask", (3,)),
            ("glBindTexture", (GL.TEXTURE_2D, 1)), ("glTexParameteri", (GL.TEXTURE_2D, GL.TEXTURE_WRAP_S, GL.CLAMP)),
            ("glTexEnvi", (GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, GL.DECAL)),
            ("glTexGeni", (GL.S, GL.TEXTURE_GEN_MODE, GL.OBJECT_LINEAR)), ("glActiveTextureARB", (GL.TEXTURE1_ARB,)),
            ("glMatrixMode", (GL.PROJECTION,)), ("glClipPlane", (GL.CLIP_PLANE0, doubles(1, 1, 1, 1))),
            ("glViewport", (1, 2, 3, 4)), ("glDepthRange", (0.25, 0.75)),
        ]:
            if args is not None:
                c(fn, *args, err=False)

    def unchange():
        for fn, args in [
            ("glClearAccum", (0.0, 0.0, 0.0, 0.0)),
            ("glDisable", (GL.ALPHA_TEST,)), ("glAlphaFunc", (GL.ALWAYS, 0.0)), ("glDisable", (GL.BLEND,)),
            ("glBlendFunc", (GL.ONE, GL.ZERO)), ("glBlendEquationEXT", (GL.FUNC_ADD_EXT,)),
            ("glBlendColorEXT", (0.0, 0.0, 0.0, 0.0)), ("glEnable", (GL.DITHER,)), ("glDrawBuffer", (GL.BACK,)),
            ("glDisable", (GL.INDEX_LOGIC_OP,)), ("glDisable", (GL.COLOR_LOGIC_OP,)), ("glLogicOp", (GL.COPY,)),
            ("glColorMask", (1, 1, 1, 1)), ("glIndexMask", (0xffffffff,)), ("glClearColor", (0.0, 0.0, 0.0, 0.0)),
            ("glClearIndex", (0.0,)),
            ("glColor4f", (1.0, 1.0, 1.0, 1.0)), ("glIndexi", (1,)), ("glNormal3f", (0.0, 0.0, 1.0)),
            ("glActiveTextureARB", (GL.TEXTURE0_ARB,)), ("glMatrixMode", (GL.MODELVIEW,)),
            ("glTexCoord4f", (0.0, 0.0, 0.0, 1.0)), ("glRasterPos4f", (0.0, 0.0, 0.0, 1.0)), ("glEdgeFlag", (1,)),
            ("glDisable", (GL.DEPTH_TEST,)), ("glDepthFunc", (GL.LESS,)), ("glClearDepth", (1.0,)), ("glDepthMask", (1,)),
            ("glDisable", (GL.CLIP_PLANE0,)), ("glDisable", (GL.COLOR_MATERIAL,)), ("glDisable", (GL.CULL_FACE,)),
            ("glDisable", (GL.FOG,)), ("glDisable", (GL.LIGHTING,)), ("glDisable", (GL.LIGHT0,)), ("glDisable", (GL.LINE_SMOOTH,)),
            ("glDisable", (GL.LINE_STIPPLE,)), ("glDisable", (GL.NORMALIZE,)), ("glDisable", (GL.POINT_SMOOTH,)),
            ("glDisable", (GL.POLYGON_OFFSET_FILL,)), ("glDisable", (GL.POLYGON_OFFSET_LINE,)),
            ("glDisable", (GL.POLYGON_OFFSET_POINT,)), ("glDisable", (GL.POLYGON_SMOOTH,)),
            ("glDisable", (GL.POLYGON_STIPPLE,)), ("glDisable", (GL.SCISSOR_TEST,)), ("glDisable", (GL.STENCIL_TEST,)),
            ("glDisable", (GL.TEXTURE_1D,)), ("glDisable", (GL.TEXTURE_2D,)), ("glDisable", (GL.TEXTURE_GEN_S,)),
            ("glDisable", (GL.AUTO_NORMAL,)), ("glDisable", (GL.MAP1_VERTEX_3,)), ("glDisable", (GL.MAP2_VERTEX_3,)),
            ("glDisable", (GL.RESCALE_NORMAL_EXT,)),
            ("glMapGrid1f", (1, 0.0, 1.0)), ("glMapGrid2f", (1, 0.0, 1.0, 1, 0.0, 1.0)),
            ("glFogfv", (GL.FOG_COLOR, floats(0, 0, 0, 0))), ("glFogf", (GL.FOG_DENSITY, 1.0)),
            ("glFogf", (GL.FOG_START, 0.0)), ("glFogf", (GL.FOG_END, 1.0)), ("glFogi", (GL.FOG_MODE, GL.EXP)),
            ("glHint", (GL.PERSPECTIVE_CORRECTION_HINT, GL.DONT_CARE)), ("glHint", (GL.POINT_SMOOTH_HINT, GL.DONT_CARE)),
            ("glHint", (GL.LINE_SMOOTH_HINT, GL.DONT_CARE)), ("glHint", (GL.POLYGON_SMOOTH_HINT, GL.DONT_CARE)),
            ("glHint", (GL.FOG_HINT, GL.DONT_CARE)), ("glHint", (GL.TRANSFORM_HINT_APPLE, GL.DONT_CARE)),
            ("glHint", (GL.CLIP_VOLUME_CLIPPING_HINT_EXT, GL.DONT_CARE)),
            ("glColorMaterial", (GL.FRONT_AND_BACK, GL.AMBIENT_AND_DIFFUSE)), ("glMaterialf", (GL.FRONT, GL.SHININESS, 0.0)),
            ("glLightModelfv", (GL.LIGHT_MODEL_AMBIENT, floats(0.2, 0.2, 0.2, 1))),
            ("glLightModeli", (GL.LIGHT_MODEL_LOCAL_VIEWER, 0)), ("glLightModeli", (GL.LIGHT_MODEL_TWO_SIDE, 0)),
            ("glLightf", (GL.LIGHT0, GL.SPOT_EXPONENT, 0.0)), ("glShadeModel", (GL.SMOOTH,)),
            ("glLineWidth", (1.0,)), ("glLineStipple", (1, 0xffff)),
            ("glListBase", (0,)),
            ("glPixelTransferf", (GL.RED_BIAS, 0.0)), ("glPixelTransferi", (GL.MAP_COLOR, 0)), ("glPixelZoom", (1.0, 1.0)),
            ("glReadBuffer", (GL.BACK,)),
            ("glPointSize", (1.0,)),
            ("glCullFace", (GL.BACK,)), ("glFrontFace", (GL.CCW,)), ("glPolygonMode", (GL.FRONT, GL.FILL)),
            ("glPolygonOffset", (0.0, 0.0)),
            ("glPolygonStipple", (data(bytes([255] * 128), "all ones"),)),
            ("glScissor", (0, 0, 320, 240)),
            ("glStencilFunc", (GL.ALWAYS, 0, 0xffffffff)), ("glClearStencil", (0,)), ("glStencilOp", (GL.KEEP, GL.KEEP, GL.KEEP)),
            ("glStencilMask", (0xffffffff,)),
            ("glBindTexture", (GL.TEXTURE_2D, 1)), ("glTexParameteri", (GL.TEXTURE_2D, GL.TEXTURE_WRAP_S, GL.REPEAT)),
            ("glBindTexture", (GL.TEXTURE_2D, 0)),
            ("glTexEnvi", (GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, GL.MODULATE)),
            ("glTexGeni", (GL.S, GL.TEXTURE_GEN_MODE, GL.EYE_LINEAR)),
            ("glClipPlane", (GL.CLIP_PLANE0, doubles(0, 0, 0, 0))),
            ("glViewport", (0, 0, 320, 240)), ("glDepthRange", (0.0, 1.0)),
        ]:
            c(fn, *args, err=False)

    def look():
        """Each piece of state change() moves, one number where it can be"""
        for e in (GL.ACCUM_CLEAR_VALUE, GL.ALPHA_TEST, GL.ALPHA_TEST_FUNC, GL.ALPHA_TEST_REF, GL.BLEND, GL.BLEND_SRC,
                  GL.BLEND_DST, GL.BLEND_EQUATION_EXT, GL.BLEND_COLOR_EXT, GL.DITHER, GL.DRAW_BUFFER, GL.INDEX_LOGIC_OP,
                  GL.COLOR_LOGIC_OP, GL.LOGIC_OP_MODE, GL.COLOR_WRITEMASK, GL.INDEX_WRITEMASK, GL.COLOR_CLEAR_VALUE,
                  GL.INDEX_CLEAR_VALUE, GL.CURRENT_COLOR, GL.CURRENT_INDEX, GL.CURRENT_NORMAL, GL.CURRENT_TEXTURE_COORDS,
                  GL.CURRENT_RASTER_POSITION, GL.EDGE_FLAG, GL.DEPTH_TEST, GL.DEPTH_FUNC, GL.DEPTH_CLEAR_VALUE,
                  GL.DEPTH_WRITEMASK, GL.CLIP_PLANE0, GL.COLOR_MATERIAL, GL.CULL_FACE, GL.FOG, GL.LIGHTING, GL.LIGHT0,
                  GL.LINE_SMOOTH, GL.LINE_STIPPLE, GL.NORMALIZE, GL.POINT_SMOOTH, GL.POLYGON_OFFSET_FILL,
                  GL.POLYGON_OFFSET_LINE, GL.POLYGON_OFFSET_POINT, GL.POLYGON_SMOOTH, GL.POLYGON_STIPPLE, GL.SCISSOR_TEST,
                  GL.STENCIL_TEST, GL.TEXTURE_1D, GL.TEXTURE_2D, GL.TEXTURE_GEN_S, GL.AUTO_NORMAL, GL.MAP1_VERTEX_3,
                  GL.MAP2_VERTEX_3, GL.RESCALE_NORMAL_EXT, GL.MAP1_GRID_DOMAIN, GL.MAP1_GRID_SEGMENTS, GL.MAP2_GRID_DOMAIN,
                  GL.MAP2_GRID_SEGMENTS, GL.FOG_COLOR, GL.FOG_DENSITY, GL.FOG_START, GL.FOG_END, GL.FOG_MODE,
                  GL.PERSPECTIVE_CORRECTION_HINT, GL.POINT_SMOOTH_HINT, GL.LINE_SMOOTH_HINT, GL.POLYGON_SMOOTH_HINT,
                  GL.FOG_HINT, GL.TRANSFORM_HINT_APPLE, GL.CLIP_VOLUME_CLIPPING_HINT_EXT, GL.COLOR_MATERIAL_FACE,
                  GL.COLOR_MATERIAL_PARAMETER, GL.LIGHT_MODEL_AMBIENT, GL.LIGHT_MODEL_LOCAL_VIEWER,
                  GL.LIGHT_MODEL_TWO_SIDE, GL.SHADE_MODEL, GL.LINE_WIDTH, GL.LINE_STIPPLE_PATTERN, GL.LINE_STIPPLE_REPEAT,
                  GL.LIST_BASE, GL.RED_BIAS, GL.MAP_COLOR, GL.ZOOM_X, GL.ZOOM_Y, GL.READ_BUFFER, GL.POINT_SIZE,
                  GL.CULL_FACE_MODE, GL.FRONT_FACE, GL.POLYGON_MODE, GL.POLYGON_OFFSET_FACTOR, GL.POLYGON_OFFSET_UNITS,
                  GL.SCISSOR_BOX, GL.STENCIL_FUNC, GL.STENCIL_VALUE_MASK, GL.STENCIL_REF, GL.STENCIL_FAIL,
                  GL.STENCIL_PASS_DEPTH_FAIL, GL.STENCIL_PASS_DEPTH_PASS, GL.STENCIL_CLEAR_VALUE, GL.STENCIL_WRITEMASK,
                  GL.TEXTURE_BINDING_2D, GL.ACTIVE_TEXTURE_ARB, GL.MATRIX_MODE, GL.VIEWPORT, GL.DEPTH_RANGE):
            c("glGetFloatv", e, Out(4, "f"), err=False)
        c("glGetMaterialfv", GL.FRONT, GL.SHININESS, Out(1, "f"), err=False)
        c("glGetLightfv", GL.LIGHT0, GL.SPOT_EXPONENT, Out(1, "f"), err=False)
        c("glGetPolygonStipple", Out(128, "b"), err=False)
        c("glGetTexEnviv", GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, Out(1, "i"), err=False)
        c("glGetTexGeniv", GL.S, GL.TEXTURE_GEN_MODE, Out(1, "i"), err=False)
        c("glGetClipPlane", GL.CLIP_PLANE0, Out(4, "d"), err=False)
        # The wrap mode of texture 1, which was bound at the push
        c("glActiveTextureARB", GL.TEXTURE0_ARB, err=False)
        c("glBindTexture", GL.TEXTURE_2D, 1, err=False)
        c("glGetTexParameteriv", GL.TEXTURE_2D, GL.TEXTURE_WRAP_S, Out(1, "i"), err=False)
        error()

    bits = [(GL.CURRENT_BIT, "GL_CURRENT_BIT"), (GL.POINT_BIT, "GL_POINT_BIT"), (GL.LINE_BIT, "GL_LINE_BIT"),
            (GL.POLYGON_BIT, "GL_POLYGON_BIT"), (GL.POLYGON_STIPPLE_BIT, "GL_POLYGON_STIPPLE_BIT"),
            (GL.PIXEL_MODE_BIT, "GL_PIXEL_MODE_BIT"), (GL.LIGHTING_BIT, "GL_LIGHTING_BIT"), (GL.FOG_BIT, "GL_FOG_BIT"),
            (GL.DEPTH_BUFFER_BIT, "GL_DEPTH_BUFFER_BIT"), (GL.ACCUM_BUFFER_BIT, "GL_ACCUM_BUFFER_BIT"),
            (GL.STENCIL_BUFFER_BIT, "GL_STENCIL_BUFFER_BIT"), (GL.VIEWPORT_BIT, "GL_VIEWPORT_BIT"),
            (GL.TRANSFORM_BIT, "GL_TRANSFORM_BIT"), (GL.ENABLE_BIT, "GL_ENABLE_BIT"),
            (GL.COLOR_BUFFER_BIT, "GL_COLOR_BUFFER_BIT"), (GL.HINT_BIT, "GL_HINT_BIT"), (GL.EVAL_BIT, "GL_EVAL_BIT"),
            (GL.LIST_BIT, "GL_LIST_BIT"), (GL.TEXTURE_BIT, "GL_TEXTURE_BIT"), (GL.SCISSOR_BIT, "GL_SCISSOR_BIT"),
            (0x00100000, "0x00100000"), (0xfff00000, "0xfff00000"), (0, "0"), (0xffffffff, "GL_ALL_ATTRIB_BITS")]
    c("glBindTexture", GL.TEXTURE_2D, 1)
    for bit, name in bits:
        c("glPushAttrib", int(bit), note=name)
        change()
        error()
        c("glPopAttrib")
        look()
        unchange()
        error()
    look()

    cbits = [(GL.CLIENT_PIXEL_STORE_BIT, "GL_CLIENT_PIXEL_STORE_BIT"), (GL.CLIENT_VERTEX_ARRAY_BIT, "GL_CLIENT_VERTEX_ARRAY_BIT"),
             (4, "4"), (0xffffffff, "GL_CLIENT_ALL_ATTRIB_BITS"), (0, "0")]
    for bit, name in cbits:
        c("glPushClientAttrib", int(bit), note=name)
        c("glPixelStorei", GL.UNPACK_ALIGNMENT, 2, err=False)
        c("glPixelStorei", GL.PACK_ROW_LENGTH, 9, err=False)
        c("glEnableClientState", GL.NORMAL_ARRAY, err=False)
        c("glVertexPointer", 2, GL.SHORT, 8, arr, err=False)
        c("glClientActiveTextureARB", GL.TEXTURE1_ARB, err=False)
        c("glTexCoordPointer", 3, GL.SHORT, 0, arr, err=False)
        c("glLockArraysEXT", 1, 2, err=False)
        c("glPopClientAttrib")
        for e in (GL.UNPACK_ALIGNMENT, GL.PACK_ROW_LENGTH, GL.NORMAL_ARRAY, GL.VERTEX_ARRAY_SIZE, GL.VERTEX_ARRAY_STRIDE,
                  GL.CLIENT_ACTIVE_TEXTURE_ARB, GL.TEXTURE_COORD_ARRAY_SIZE, GL.ARRAY_ELEMENT_LOCK_COUNT_EXT):
            c("glGetIntegerv", e, Out(1, "i"), err=False)
        c("glUnlockArraysEXT", err=False)
        c("glTexCoordPointer", 4, GL.FLOAT, 0, arr, err=False)
        c("glClientActiveTextureARB", GL.TEXTURE0_ARB, err=False)
        c("glPixelStorei", GL.UNPACK_ALIGNMENT, 4, err=False)
        c("glPixelStorei", GL.PACK_ROW_LENGTH, 0, err=False)
        c("glDisableClientState", GL.NORMAL_ARRAY, err=False)
        c("glVertexPointer", 4, GL.FLOAT, 0, arr, err=False)
        error()
    c("glBindTexture", GL.TEXTURE_2D, 0)

    # ---- Display lists ----
    c("glGenLists", 3)
    c("glGenLists", 2)
    c("glIsList", 1, note="named by glGenLists, not made")
    c("glNewList", 1, GL.COMPILE)
    geti(GL.LIST_INDEX, 1)
    geti(GL.LIST_MODE, 1)
    c("glNewList", 2, GL.COMPILE, note="inside glNewList")
    c("glIsList", 1, note="being made")
    c("glGenLists", 1, note="inside glNewList")
    c("glDeleteLists", 2, 1, note="inside glNewList")
    c("glCallList", 1, note="the list being made")
    c("glColor4f", 0.25, 0.5, 0.75, 1.0)
    c("glEnable", bad, note="recorded")
    getf(GL.CURRENT_COLOR, 4)
    c("glEndList")
    geti(GL.LIST_INDEX, 1)
    c("glIsList", 1)
    c("glCallList", 1, note="with the bad glEnable")
    getf(GL.CURRENT_COLOR, 4)
    c("glNewList", 2, GL.COMPILE_AND_EXECUTE)
    c("glColor4f", 0.5, 0.25, 0.125, 1.0)
    getf(GL.CURRENT_COLOR, 4)
    c("glEndList")
    # A list keeps the values its calls pointed to
    keep = Out(4, "f")
    c("glColor4f", 0.1, 0.2, 0.3, 0.4)
    c("glGetFloatv", GL.CURRENT_COLOR, keep)
    c("glNewList", 3, GL.COMPILE)
    c("glMaterialfv", GL.FRONT, GL.DIFFUSE, Ref(keep))
    c("glLightfv", GL.LIGHT0 + 2, GL.DIFFUSE, Ref(keep))
    c("glLightModelfv", GL.LIGHT_MODEL_AMBIENT, Ref(keep))
    c("glFogfv", GL.FOG_COLOR, Ref(keep))
    c("glTexEnvfv", GL.TEXTURE_ENV, GL.TEXTURE_ENV_COLOR, Ref(keep))
    c("glTexGenfv", GL.T, GL.OBJECT_PLANE, Ref(keep))
    c("glTexParameterfv", GL.TEXTURE_2D, GL.TEXTURE_BORDER_COLOR, Ref(keep))
    c("glColor4fv", Ref(keep))
    c("glNormal3fv", Ref(keep))
    c("glTexCoord4fv", Ref(keep))
    c("glLoadMatrixf", floats(*range(1, 17)))
    c("glMultMatrixf", floats(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1))
    c("glRectfv", Ref(keep), Ref(keep))
    c("glEndList")
    c("glColor4f", 0.9, 0.8, 0.7, 0.6)
    c("glGetFloatv", GL.CURRENT_COLOR, Ref(keep), note="over the values the list's calls pointed to")
    c("glCallList", 3)
    c("glGetMaterialfv", GL.FRONT, GL.DIFFUSE, Out(4, "f"))
    c("glGetLightfv", GL.LIGHT0 + 2, GL.DIFFUSE, Out(4, "f"))
    getf(GL.LIGHT_MODEL_AMBIENT, 4)
    getf(GL.FOG_COLOR, 4)
    c("glGetTexEnvfv", GL.TEXTURE_ENV, GL.TEXTURE_ENV_COLOR, Out(4, "f"))
    c("glGetTexGenfv", GL.T, GL.OBJECT_PLANE, Out(4, "f"))
    c("glGetTexParameterfv", GL.TEXTURE_2D, GL.TEXTURE_BORDER_COLOR, Out(4, "f"))
    getf(GL.CURRENT_COLOR, 4)
    getf(GL.CURRENT_NORMAL, 3)
    getf(GL.CURRENT_TEXTURE_COORDS, 4)
    getf(GL.MODELVIEW_MATRIX)
    c("glLoadIdentity")
    c("glMaterialfv", GL.FRONT, GL.DIFFUSE, floats(0.8, 0.8, 0.8, 1))
    c("glLightfv", GL.LIGHT0 + 2, GL.DIFFUSE, floats(0, 0, 0, 1))
    c("glLightModelfv", GL.LIGHT_MODEL_AMBIENT, floats(0.2, 0.2, 0.2, 1))
    c("glFogfv", GL.FOG_COLOR, floats(0, 0, 0, 0))
    c("glTexEnvfv", GL.TEXTURE_ENV, GL.TEXTURE_ENV_COLOR, floats(0, 0, 0, 0))
    c("glTexGenfv", GL.T, GL.OBJECT_PLANE, floats(0, 1, 0, 0))
    c("glTexParameterfv", GL.TEXTURE_2D, GL.TEXTURE_BORDER_COLOR, floats(0, 0, 0, 0))
    c("glColor4f", 1.0, 1.0, 1.0, 1.0)
    c("glNormal3f", 0.0, 0.0, 1.0)
    c("glTexCoord4f", 0.0, 0.0, 0.0, 1.0)
    # Calls a list does not keep, and lists that call lists
    c("glNewList", 4, GL.COMPILE)
    c("glCallList", 5)
    c("glColor4f", 0.3, 0.3, 0.3, 1.0)
    c("glEndList")
    c("glNewList", 5, GL.COMPILE)
    c("glColor4f", 0.6, 0.6, 0.6, 1.0)
    c("glCallList", 4, note="list 4 calls list 5")
    c("glEndList")
    c("glCallList", 4, note="they call each other")
    getf(GL.CURRENT_COLOR, 4)
    c("glListBase", 2)
    c("glCallLists", 2, GL.UNSIGNED_BYTE, data(bytes([0, 0, 0, 0]), "{0, 0}"), note="lists 2 and 2")
    getf(GL.CURRENT_COLOR, 4)
    c("glCallLists", 1, GL.GL_2_BYTES, data(bytes([0, 1, 0, 0]), "{0, 1}"), note="list 3")
    c("glCallLists", 1, GL.FLOAT, floats(0.9), note="list 2")
    c("glListBase", 0)
    c("glLoadIdentity")
    c("glBegin", GL.POINTS, err=False)
    c("glCallList", 2, err=False, note="inside glBegin")
    c("glEnd", err=False)
    error()
    c("glNewList", 6, GL.COMPILE)
    c("glBegin", GL.TRIANGLES)
    c("glEndList", note="inside glBegin, recording")
    c("glEnd")
    c("glEndList")
    c("glDeleteLists", 1, 6)
    c("glIsList", 2)
    c("glGenLists", 2, note="after the delete")
    c("glColor4f", 1.0, 1.0, 1.0, 1.0)

    # ---- Selection ----
    def tri(x, y, z, size=0.2):
        c("glBegin", GL.TRIANGLES, err=False)
        c("glVertex3f", x - size, y - size, z, err=False)
        c("glVertex3f", x + size, y - size, z, err=False)
        c("glVertex3f", x, y + size, z, err=False)
        c("glEnd", err=False)

    c("glRenderMode", GL.SELECT, note="no buffer")
    c("glRenderMode", GL.RENDER)
    sel = Out(40, "x")
    c("glSelectBuffer", 40, sel)
    c("glRenderMode", GL.SELECT)
    geti(GL.RENDER_MODE, 1)
    c("glSelectBuffer", 4, Out(4, "x"), note="in selection mode")
    c("glLoadName", 5, note="empty stack")
    c("glPopName", note="empty stack")
    c("glInitNames")
    c("glPushName", 11)
    geti(GL.NAME_STACK_DEPTH, 1)
    tri(0.0, 0.0, 0.0)
    c("glLoadName", 12)
    tri(0.0, 0.0, 0.5)
    tri(0.0, 0.0, -0.5)
    c("glPushName", 13)
    tri(5.0, 0.0, 0.0)                                   # Outside: no hit
    c("glPushName", 14)
    c("glBegin", GL.POINTS, err=False)
    c("glVertex3f", 0.5, 0.5, 1.0, err=False)
    c("glEnd", err=False)
    c("glPopName")
    c("glPopName")
    c("glLoadName", 15)
    c("glBegin", GL.LINES, err=False)
    c("glVertex3f", -3.0, 0.0, 0.25, err=False)
    c("glVertex3f", 3.0, 0.0, 0.75, err=False)
    c("glEnd", err=False)
    c("glLoadName", 16)
    c("glEnable", GL.CULL_FACE)
    c("glCullFace", GL.FRONT)
    tri(0.0, 0.0, 0.0)                                   # Culled: no hit
    c("glDisable", GL.CULL_FACE)
    c("glCullFace", GL.BACK)
    c("glLoadName", 17)
    c("glRasterPos3f", 0.0, 0.0, -0.25)
    c("glLoadName", 18)
    c("glRasterPos3f", 0.0, 3.0, 0.0)                    # Not valid: no hit
    c("glLoadName", 19)
    c("glRectf", -0.5, -0.5, 0.5, 0.5)
    for i in range(70):
        c("glPushName", 100 + i, err=(i > 55))
    geti(GL.NAME_STACK_DEPTH, 1)
    geti(GL.MAX_NAME_STACK_DEPTH, 1)
    error()
    tri(0.0, 0.0, 0.0)
    c("glRenderMode", GL.RENDER, note="hits; the last record does not fit")
    sel2 = Out(12, "x")
    c("glSelectBuffer", 12, sel2)
    c("glRenderMode", GL.SELECT)
    c("glInitNames")
    tri(0.0, 0.0, 0.0)                                   # A hit with no names
    c("glPushName", 1)
    c("glDepthRange", 0.25, 0.75)
    tri(0.0, 0.0, 0.0)
    c("glDepthRange", 0.0, 1.0)
    c("glPushName", 2)
    c("glPushName", 3)
    tri(0.0, 0.0, 0.0)
    tri(0.0, 0.0, 0.0)
    c("glPushName", 4)
    tri(0.0, 0.0, 0.0)
    c("glRenderMode", GL.RENDER, note="overflow")
    c("glRenderMode", GL.SELECT)
    c("glRenderMode", GL.RENDER, note="nothing drawn")
    geti(GL.NAME_STACK_DEPTH, 1)

    # ---- Feedback ----
    def feedback(kind, room, draw, note=None):
        fb = Out(room, "f")
        c("glFeedbackBuffer", room, kind, fb)
        c("glRenderMode", GL.FEEDBACK)
        draw()
        c("glRenderMode", GL.RENDER, note=note)

    def shapes():
        c("glColor4f", 0.25, 0.5, 0.75, 1.0, err=False)
        c("glTexCoord4f", 1.0, 2.0, 3.0, 4.0, err=False)
        c("glBegin", GL.POINTS, err=False)
        c("glVertex3f", 0.5, 0.25, 0.5, err=False)
        c("glVertex3f", 2.0, 0.0, 0.0, err=False)       # Clipped away
        c("glEnd", err=False)
        c("glPassThrough", 7.5)
        c("glBegin", GL.LINES, err=False)
        c("glVertex2f", -0.5, 0.0, err=False)
        c("glColor4f", 1.0, 0.0, 0.0, 0.5, err=False)
        c("glVertex2f", 0.5, 0.5, err=False)
        c("glEnd", err=False)
        tri(0.0, 0.0, 0.0, 0.5)

    c("glRenderMode", GL.FEEDBACK, note="no buffer")
    c("glRenderMode", GL.RENDER)
    for kind, n in ((GL.GL_2D, 40), (GL.GL_3D, 40), (GL.GL_3D_COLOR, 64), (GL.GL_3D_COLOR_TEXTURE, 96),
                    (GL.GL_4D_COLOR_TEXTURE, 104)):
        feedback(kind, n, shapes)
    c("glFeedbackBuffer", 8, GL.GL_2D, Out(8, "f"))
    c("glRenderMode", GL.FEEDBACK)
    c("glFeedbackBuffer", 8, GL.GL_2D, Out(8, "f"), note="in feedback mode")
    geti(GL.FEEDBACK_BUFFER_SIZE, 1)
    geti(GL.FEEDBACK_BUFFER_TYPE, 1)
    shapes()
    c("glRenderMode", GL.RENDER, note="overflow")
    c("glColor4f", 1.0, 1.0, 1.0, 1.0)
    c("glTexCoord4f", 0.0, 0.0, 0.0, 1.0)

    def more_shapes():
        # Strips, fans, quads, polygons, clipping, polygon modes, flat shading, culling
        c("glBegin", GL.LINE_STRIP, err=False)
        for x in (-0.5, 0.0, 0.5):
            c("glVertex2f", x, x * x, err=False)
        c("glEnd", err=False)
        c("glBegin", GL.LINE_LOOP, err=False)
        for x, y in ((-0.5, -0.5), (0.5, -0.5), (0.0, 0.5)):
            c("glVertex2f", x, y, err=False)
        c("glEnd", err=False)
        c("glBegin", GL.TRIANGLE_STRIP, err=False)
        for x, y in ((-0.5, -0.5), (-0.5, 0.5), (0.0, -0.5), (0.0, 0.5), (0.5, -0.5)):
            c("glVertex2f", x, y, err=False)
        c("glEnd", err=False)
        c("glBegin", GL.TRIANGLE_FAN, err=False)
        for x, y in ((0.0, 0.0), (0.5, 0.0), (0.5, 0.5), (0.0, 0.5)):
            c("glVertex2f", x, y, err=False)
        c("glEnd", err=False)
        c("glBegin", GL.QUADS, err=False)
        for x, y in ((-0.5, -0.5), (0.5, -0.5), (0.5, 0.5), (-0.5, 0.5)):
            c("glVertex2f", x, y, err=False)
        c("glEnd", err=False)
        c("glBegin", GL.QUAD_STRIP, err=False)
        for x, y in ((-0.5, -0.5), (-0.5, 0.5), (0.0, -0.5), (0.0, 0.5), (0.5, -0.5), (0.5, 0.5)):
            c("glVertex2f", x, y, err=False)
        c("glEnd", err=False)
        c("glBegin", GL.POLYGON, err=False)
        for x, y in ((-0.5, -0.5), (0.5, -0.5), (0.75, 0.0), (0.5, 0.5), (-0.5, 0.5)):
            c("glVertex2f", x, y, err=False)
        c("glEnd", err=False)

    feedback(GL.GL_2D, 400, more_shapes)

    def clipped():
        c("glBegin", GL.TRIANGLES, err=False)            # One corner outside the right side
        c("glVertex2f", 0.0, -0.5, err=False)
        c("glVertex2f", 2.0, 0.0, err=False)
        c("glVertex2f", 0.0, 0.5, err=False)
        c("glEnd", err=False)
        c("glBegin", GL.LINES, err=False)
        c("glVertex2f", 0.0, 0.0, err=False)
        c("glVertex2f", 0.0, 3.0, err=False)
        c("glEnd", err=False)
        c("glBegin", GL.LINES, err=False)                # Behind the near plane at one end
        c("glVertex3f", 0.0, 0.0, 0.0, err=False)
        c("glVertex3f", 0.5, 0.0, 2.0, err=False)
        c("glEnd", err=False)

    feedback(GL.GL_3D, 100, clipped)

    def modes():
        c("glPolygonMode", GL.FRONT_AND_BACK, GL.LINE, err=False)
        tri(0.0, 0.0, 0.0, 0.5)
        c("glEdgeFlag", 0, err=False)
        tri(0.0, 0.0, 0.0, 0.25)
        c("glBegin", GL.TRIANGLES, err=False)
        c("glVertex2f", -0.5, -0.5, err=False)
        c("glEdgeFlag", 1, err=False)
        c("glVertex2f", 0.5, -0.5, err=False)
        c("glEdgeFlag", 0, err=False)
        c("glVertex2f", 0.0, 0.5, err=False)
        c("glEnd", err=False)
        c("glBegin", GL.QUADS, err=False)
        c("glVertex2f", -0.5, -0.5, err=False)
        c("glVertex2f", 0.5, -0.5, err=False)
        c("glEdgeFlag", 1, err=False)
        c("glVertex2f", 0.5, 0.5, err=False)
        c("glVertex2f", -0.5, 0.5, err=False)
        c("glEnd", err=False)
        c("glPolygonMode", GL.FRONT_AND_BACK, GL.POINT, err=False)
        tri(0.0, 0.0, 0.0, 0.5)
        c("glEdgeFlag", 0, err=False)
        tri(0.0, 0.0, 0.0, 0.25)
        c("glEdgeFlag", 1, err=False)
        c("glPolygonMode", GL.FRONT, GL.FILL, err=False)
        c("glPolygonMode", GL.BACK, GL.LINE, err=False)
        tri(0.0, 0.0, 0.0, 0.5)
        c("glBegin", GL.TRIANGLES, err=False)            # Clockwise: a back face
        c("glVertex2f", -0.5, -0.5, err=False)
        c("glVertex2f", 0.0, 0.5, err=False)
        c("glVertex2f", 0.5, -0.5, err=False)
        c("glEnd", err=False)
        c("glPolygonMode", GL.FRONT_AND_BACK, GL.FILL, err=False)
        c("glEnable", GL.CULL_FACE, err=False)
        c("glBegin", GL.TRIANGLES, err=False)            # Culled
        c("glVertex2f", -0.5, -0.5, err=False)
        c("glVertex2f", 0.0, 0.5, err=False)
        c("glVertex2f", 0.5, -0.5, err=False)
        c("glEnd", err=False)
        c("glDisable", GL.CULL_FACE, err=False)
        c("glPassThrough", 1.0, err=False)
        c("glBegin", GL.TRIANGLES, err=False)            # Not enough vertices for a second one
        for i in range(5):
            c("glVertex2f", 0.1 * i, 0.2 * (i % 2), err=False)
        c("glEnd", err=False)

    feedback(GL.GL_2D, 300, modes)

    def shaded():
        c("glShadeModel", GL.FLAT, err=False)
        c("glBegin", GL.TRIANGLES, err=False)
        for i, (x, y) in enumerate(((-0.5, -0.5), (0.5, -0.5), (0.0, 0.5))):
            c("glColor4f", 0.25 * (i + 1), 0.0, 0.0, 1.0, err=False)
            c("glVertex2f", x, y, err=False)
        c("glEnd", err=False)
        c("glBegin", GL.LINES, err=False)
        for i, (x, y) in enumerate(((-0.5, -0.5), (0.5, -0.5))):
            c("glColor4f", 0.0, 0.25 * (i + 1), 0.0, 1.0, err=False)
            c("glVertex2f", x, y, err=False)
        c("glEnd", err=False)
        c("glBegin", GL.QUADS, err=False)
        for i, (x, y) in enumerate(((-0.5, -0.5), (0.5, -0.5), (0.5, 0.5), (-0.5, 0.5))):
            c("glColor4f", 0.0, 0.0, 0.2 * (i + 1), 1.0, err=False)
            c("glVertex2f", x, y, err=False)
        c("glEnd", err=False)
        c("glBegin", GL.POLYGON, err=False)
        for i, (x, y) in enumerate(((-0.5, -0.5), (0.5, -0.5), (0.5, 0.5), (-0.5, 0.5))):
            c("glColor4f", 0.2 * (i + 1), 0.2 * (i + 1), 0.0, 1.0, err=False)
            c("glVertex2f", x, y, err=False)
        c("glEnd", err=False)
        c("glShadeModel", GL.SMOOTH, err=False)
        c("glColor4f", 1.0, 1.0, 1.0, 1.0, err=False)
        # Lit, with a texture matrix and generated coordinates
        c("glEnable", GL.LIGHTING, err=False)
        c("glEnable", GL.LIGHT0, err=False)
        c("glNormal3f", 0.0, 0.6, 0.8, err=False)
        c("glMatrixMode", GL.TEXTURE, err=False)
        c("glScalef", 2.0, 3.0, 1.0, err=False)
        c("glMatrixMode", GL.MODELVIEW, err=False)
        c("glTexCoord2f", 0.5, 0.25, err=False)
        c("glBegin", GL.POINTS, err=False)
        c("glVertex3f", 0.25, 0.25, 0.0, err=False)
        c("glEnd", err=False)
        c("glDisable", GL.LIGHTING, err=False)
        c("glDisable", GL.LIGHT0, err=False)
        c("glTexGeni", GL.S, GL.TEXTURE_GEN_MODE, GL.OBJECT_LINEAR, err=False)
        c("glTexGenfv", GL.S, GL.OBJECT_PLANE, floats(1, 2, 0, 0.5), err=False)
        c("glEnable", GL.TEXTURE_GEN_S, err=False)
        c("glBegin", GL.POINTS, err=False)
        c("glVertex3f", 0.25, 0.25, 0.0, err=False)
        c("glEnd", err=False)
        c("glDisable", GL.TEXTURE_GEN_S, err=False)
        c("glTexGeni", GL.S, GL.TEXTURE_GEN_MODE, GL.EYE_LINEAR, err=False)
        c("glTexGenfv", GL.S, GL.OBJECT_PLANE, floats(1, 0, 0, 0), err=False)
        c("glMatrixMode", GL.TEXTURE, err=False)
        c("glLoadIdentity", err=False)
        c("glMatrixMode", GL.MODELVIEW, err=False)
        c("glNormal3f", 0.0, 0.0, 1.0, err=False)
        c("glTexCoord4f", 0.0, 0.0, 0.0, 1.0, err=False)
        # Fog
        c("glEnable", GL.FOG, err=False)
        c("glFogi", GL.FOG_MODE, GL.LINEAR, err=False)
        c("glFogfv", GL.FOG_COLOR, floats(1, 0, 0, 1), err=False)
        c("glBegin", GL.POINTS, err=False)
        c("glVertex3f", 0.25, 0.25, -0.5, err=False)
        c("glEnd", err=False)
        c("glDisable", GL.FOG, err=False)
        c("glFogi", GL.FOG_MODE, GL.EXP, err=False)
        c("glFogfv", GL.FOG_COLOR, floats(0, 0, 0, 0), err=False)

    feedback(GL.GL_4D_COLOR_TEXTURE, 400, shaded)

    def images():
        c("glRasterPos3f", 0.5, 0.5, 0.5, err=False)
        c("glBitmap", 8, 1, 0.0, 0.0, 3.0, 4.0, data(bytes([0xff, 0, 0, 0]), "a row"), err=False)
        c("glDrawPixels", 1, 1, GL.RGBA, GL.UNSIGNED_BYTE, image, err=False)
        c("glCopyPixels", 0, 0, 1, 1, GL.COLOR, err=False)
        c("glRasterPos3f", 0.5, 5.0, 0.5, err=False)   # Not valid
        c("glBitmap", 8, 1, 0.0, 0.0, 3.0, 4.0, data(bytes([0xff, 0, 0, 0]), "a row"), err=False)
        c("glDrawPixels", 1, 1, GL.RGBA, GL.UNSIGNED_BYTE, image, err=False)
        c("glRectf", -0.25, -0.25, 0.25, 0.25, err=False)
        c("glRectiv", ints(0, 0), ints(1, 1), err=False)
        c("glRectdv", doubles(0.5, 0.5), doubles(-0.5, -0.5), err=False)
        c("glRectsv", shorts(0, 0), shorts(0, 1), err=False)
        c("glRectfv", floats(-1, -1), floats(0, 0), err=False)
        c("glRasterPos4f", 0.0, 0.0, 0.0, 1.0, err=False)

    feedback(GL.GL_3D_COLOR, 300, images)

    # Vertex arrays through feedback
    verts = floats(-0.5, -0.5, 0.5, -0.5, 0.0, 0.5, 0.25, 0.25)
    cols = data(bytes([255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255]), "colours")

    def arrays_draw():
        c("glVertexPointer", 2, GL.FLOAT, 0, verts, err=False)
        c("glColorPointer", 4, GL.UNSIGNED_BYTE, 0, cols, err=False)
        c("glEnableClientState", GL.VERTEX_ARRAY, err=False)
        c("glEnableClientState", GL.COLOR_ARRAY, err=False)
        c("glDrawArrays", GL.TRIANGLES, 0, 3, err=False)
        c("glDrawElements", GL.POINTS, 2, GL.UNSIGNED_SHORT, shorts(3, 0), err=False)
        c("glDrawElements", GL.LINES, 2, GL.UNSIGNED_INT, ints(1, 2), err=False)
        c("glDrawRangeElements", GL.POINTS, 0, 3, 1, GL.UNSIGNED_BYTE, data(bytes([2, 0, 0, 0]), "{2}"), err=False)
        c("glBegin", GL.POINTS, err=False)
        c("glArrayElement", 3, err=False)
        c("glEnd", err=False)
        c("glArrayElement", 1, err=False, note="outside glBegin")
        c("glDisableClientState", GL.VERTEX_ARRAY, err=False)
        c("glBegin", GL.POINTS, err=False)
        c("glArrayElement", 0, err=False, note="no vertex array")
        c("glVertex2f", 0.0, 0.0, err=False)
        c("glEnd", err=False)
        c("glDrawArrays", GL.TRIANGLES, 0, 3, err=False, note="no vertex array")
        c("glDisableClientState", GL.COLOR_ARRAY, err=False)

    feedback(GL.GL_3D_COLOR, 200, arrays_draw)
    getf(GL.CURRENT_COLOR, 4)
    c("glColor4f", 1.0, 1.0, 1.0, 1.0)
    c("glVertexPointer", 4, GL.FLOAT, 0, arr)
    c("glColorPointer", 4, GL.FLOAT, 0, arr)
    c("glDrawRangeElements", GL.POINTS, 3, 0, 1, GL.UNSIGNED_BYTE, data(bytes([2, 0, 0, 0]), "{2}"), note="end before start")
    c("glDrawRangeElements", bad, 0, 3, 1, GL.UNSIGNED_BYTE, data(bytes([2, 0, 0, 0]), "{2}"))
    c("glDrawRangeElements", GL.POINTS, 0, 3, -1, GL.UNSIGNED_BYTE, data(bytes([2, 0, 0, 0]), "{2}"))
    c("glDrawRangeElements", GL.POINTS, 0, 3, 1, GL.FLOAT, data(bytes([2, 0, 0, 0]), "{2}"))

    # ---- Evaluators ----
    line = floats(0, 0, 0, 1, 2, 0, 3, 0, 0)            # Three control points
    c("glMap1f", GL.MAP1_VERTEX_3, 0.0, 2.0, 3, 3, line)
    for q in (GL.ORDER, GL.DOMAIN, GL.COEFF):
        c("glGetMapfv", GL.MAP1_VERTEX_3, q, Out(10, "f"))
        c("glGetMapdv", GL.MAP1_VERTEX_3, q, Out(10, "d"))
        c("glGetMapiv", GL.MAP1_VERTEX_3, q, Out(10, "i"))
    for target in GL.group("MapTarget"):
        for q in (GL.ORDER, GL.DOMAIN, GL.COEFF):
            c("glGetMapfv", target, q, Out(12, "f"))
    patch = floats(*[v for j in range(2) for i in range(3) for v in (i * 0.25, j * 0.5, 0.1 * i * j, 1.0)])
    c("glMap2f", GL.MAP2_VERTEX_4, 0.0, 1.0, 4, 3, 0.0, 2.0, 12, 2, patch)
    for q in (GL.ORDER, GL.DOMAIN, GL.COEFF):
        c("glGetMapfv", GL.MAP2_VERTEX_4, q, Out(26, "f"))
    c("glMap1d", GL.MAP1_COLOR_4, 0.0, 1.0, 4, 2, doubles(1, 0, 0, 1, 0, 0, 1, 0.5))
    c("glMap1f", GL.MAP1_TEXTURE_COORD_2, 0.0, 1.0, 2, 2, floats(0, 0, 4, 8))
    c("glMap1f", GL.MAP1_NORMAL, 0.0, 1.0, 3, 2, floats(1, 0, 0, 0, 1, 0))
    c("glMap1f", GL.MAP1_INDEX, 0.0, 1.0, 1, 2, floats(3, 5))
    c("glGetMapfv", GL.MAP1_COLOR_4, GL.COEFF, Out(9, "f"))
    c("glMapGrid1d", 4, 0.0, 2.0)
    c("glMapGrid2d", 2, 0.0, 1.0, 2, 0.0, 2.0)
    for e in (GL.MAP1_GRID_DOMAIN, GL.MAP1_GRID_SEGMENTS, GL.MAP2_GRID_DOMAIN, GL.MAP2_GRID_SEGMENTS):
        getf(e, 5)
    c("glActiveTextureARB", GL.TEXTURE1_ARB)
    c("glMap1f", GL.MAP1_VERTEX_3, 0.0, 2.0, 3, 3, line, note="with texture unit 1 active")
    c("glActiveTextureARB", GL.TEXTURE0_ARB)

    def eval1():
        c("glEvalCoord1f", 1.0, err=False, note="no map enabled")
        c("glEnable", GL.MAP1_VERTEX_3, err=False)
        c("glBegin", GL.POINTS, err=False)
        c("glEvalCoord1f", 0.0, err=False)
        c("glEvalCoord1d", 1.0, err=False)
        c("glEvalCoord1fv", floats(2.0), err=False)
        c("glEvalCoord1dv", doubles(0.5), err=False)
        c("glEvalCoord1f", 3.0, err=False)
        c("glEnd", err=False)
        c("glEvalCoord1f", 1.0, err=False, note="outside glBegin")
        c("glEnable", GL.MAP1_COLOR_4, err=False)
        c("glEnable", GL.MAP1_TEXTURE_COORD_2, err=False)
        c("glEnable", GL.MAP1_NORMAL, err=False)
        c("glEnable", GL.MAP1_INDEX, err=False)
        c("glColor4f", 0.1, 0.2, 0.3, 0.4, err=False)
        c("glBegin", GL.POINTS, err=False)
        c("glEvalCoord1f", 0.5, err=False)
        c("glVertex2f", 0.0, 0.0, err=False)            # The current colour is not the evaluated one
        c("glEvalPoint1", 1, err=False)
        c("glEvalPoint1", 4, err=False)
        c("glEnd", err=False)
        c("glEvalMesh1", GL.LINE, 0, 4, err=False)
        c("glEvalMesh1", GL.POINT, 1, 3, err=False)
        c("glEvalMesh1", GL.FILL, 1, 3, err=False)
        c("glBegin", GL.POINTS, err=False)
        c("glEvalMesh1", GL.POINT, 1, 3, err=False, note="inside glBegin")
        c("glEnd", err=False)
        for e in (GL.MAP1_COLOR_4, GL.MAP1_TEXTURE_COORD_2, GL.MAP1_NORMAL, GL.MAP1_INDEX, GL.MAP1_VERTEX_3):
            c("glDisable", e, err=False)

    feedback(GL.GL_3D_COLOR_TEXTURE, 400, eval1)
    getf(GL.CURRENT_COLOR, 4)
    getf(GL.CURRENT_NORMAL, 3)
    getf(GL.CURRENT_TEXTURE_COORDS, 4)

    def eval2():
        c("glEnable", GL.MAP2_VERTEX_4, err=False)
        c("glBegin", GL.POINTS, err=False)
        c("glEvalCoord2f", 0.0, 0.0, err=False)
        c("glEvalCoord2d", 0.5, 1.0, err=False)
        c("glEvalCoord2fv", floats(1.0, 2.0), err=False)
        c("glEvalCoord2dv", doubles(0.25, 0.5), err=False)
        c("glEvalPoint2", 1, 1, err=False)
        c("glEnd", err=False)
        c("glEvalMesh2", GL.POINT, 0, 2, 0, 2, err=False)
        c("glPassThrough", 2.0, err=False)
        c("glEvalMesh2", GL.LINE, 0, 1, 0, 1, err=False)
        c("glPassThrough", 3.0, err=False)
        c("glEvalMesh2", GL.FILL, 0, 2, 0, 1, err=False)
        c("glDisable", GL.MAP2_VERTEX_4, err=False)

    feedback(GL.GL_3D, 600, eval2)

    def eval_normals():
        flat = floats(*[v for j in range(2) for i in range(2) for v in (i - 0.5, j - 0.5, 0.25 * i)])
        c("glMap2f", GL.MAP2_VERTEX_3, 0.0, 1.0, 3, 2, 0.0, 1.0, 6, 2, flat, err=False)
        c("glEnable", GL.MAP2_VERTEX_3, err=False)
        c("glEnable", GL.AUTO_NORMAL, err=False)
        c("glEnable", GL.LIGHTING, err=False)
        c("glEnable", GL.LIGHT0, err=False)
        c("glBegin", GL.POINTS, err=False)
        c("glEvalCoord2f", 0.5, 0.5, err=False)
        c("glEnd", err=False)
        c("glDisable", GL.AUTO_NORMAL, err=False)
        c("glBegin", GL.POINTS, err=False)
        c("glEvalCoord2f", 0.5, 0.5, err=False)
        c("glEnd", err=False)
        c("glDisable", GL.LIGHTING, err=False)
        c("glDisable", GL.LIGHT0, err=False)
        c("glDisable", GL.MAP2_VERTEX_3, err=False)

    feedback(GL.GL_3D_COLOR, 60, eval_normals)
    c("glColor4f", 1.0, 1.0, 1.0, 1.0)
    c("glNormal3f", 0.0, 0.0, 1.0)
    c("glTexCoord4f", 0.0, 0.0, 0.0, 1.0)
    c("glIndexi", 1)
    c("glMapGrid1f", 1, 0.0, 1.0)
    c("glMapGrid2f", 1, 0.0, 1.0, 1, 0.0, 1.0)

    # ---- The calls Apple's 1.2.4 added ----
    c("glBlendColor", 0.25, 0.5, 2.0, -1.0)
    getf(GL.BLEND_COLOR_EXT, 4)
    c("glBlendColorEXT", 0.1, 0.2, 0.3, 0.4)
    getf(GL.BLEND_COLOR_EXT, 4)
    for e in (GL.FUNC_SUBTRACT_EXT, GL.FUNC_REVERSE_SUBTRACT_EXT, GL.MIN_EXT, GL.MAX_EXT, GL.LOGIC_OP, bad, GL.FUNC_ADD_EXT):
        c("glBlendEquation", e)
        geti(GL.BLEND_EQUATION_EXT, 1)
    c("glBlendEquationEXT", bad)
    c("glBlendColor", 0.0, 0.0, 0.0, 0.0)
    m = [float(i) for i in range(1, 17)]
    c("glLoadTransposeMatrixfARB", floats(*m))
    getf(GL.MODELVIEW_MATRIX)
    getf(GL.TRANSPOSE_MODELVIEW_MATRIX_ARB)
    geti(GL.TRANSPOSE_MODELVIEW_MATRIX_ARB)
    c("glMultTransposeMatrixdARB", doubles(2, 0, 0, 1, 0, 2, 0, 2, 0, 0, 2, 3, 0, 0, 0, 1))
    getf(GL.MODELVIEW_MATRIX)
    c("glLoadTransposeMatrixdARB", doubles(*m))
    c("glMultTransposeMatrixfARB", floats(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1))
    getf(GL.TRANSPOSE_MODELVIEW_MATRIX_ARB)
    getf(GL.TRANSPOSE_PROJECTION_MATRIX_ARB)
    getf(GL.TRANSPOSE_TEXTURE_MATRIX_ARB)
    getf(GL.TRANSPOSE_COLOR_MATRIX_ARB)
    c("glLoadIdentity")
    for fn, args in (("glSecondaryColor3fEXT", (0.25, 0.5, 2.0)), ("glSecondaryColor3ubEXT", (255, 128, 0)),
                     ("glSecondaryColor3bEXT", (127, -128, 0)), ("glSecondaryColor3dEXT", (0.5, 0.25, 0.125)),
                     ("glSecondaryColor3iEXT", (0x7fffffff, 0, -1)), ("glSecondaryColor3sEXT", (32767, 0, -32768)),
                     ("glSecondaryColor3uiEXT", (0xffffffff, 0, 0x80000000)), ("glSecondaryColor3usEXT", (65535, 0, 32768)),
                     ("glSecondaryColor3fvEXT", (floats(0.1, 0.2, 0.3),)), ("glSecondaryColor3dvEXT", (doubles(0.4, 0.5, 0.6),)),
                     ("glSecondaryColor3bvEXT", (data(bytes([127, 0, 64, 0]), "{127, 0, 64}"),)),
                     ("glSecondaryColor3ubvEXT", (data(bytes([255, 0, 64, 0]), "{255, 0, 64}"),)),
                     ("glSecondaryColor3svEXT", (shorts(32767, 0, 16384, 0),)), ("glSecondaryColor3usvEXT", (shorts(65535, 0, 16384, 0),)),
                     ("glSecondaryColor3ivEXT", (ints(0x7fffffff, 0, 0x40000000),)),
                     ("glSecondaryColor3uivEXT", (ints(0xffffffff, 0, 0x40000000),))):
        c(fn, *args)
        getf(GL.CURRENT_SECONDARY_COLOR_EXT, 4)
    c("glSecondaryColorPointerEXT", 3, GL.FLOAT, 12, arr)
    c("glSecondaryColorPointerEXT", 4, GL.FLOAT, 0, arr)
    c("glSecondaryColorPointerEXT", 3, bad, 0, arr)
    for e in (GL.SECONDARY_COLOR_ARRAY_SIZE_EXT, GL.SECONDARY_COLOR_ARRAY_TYPE_EXT, GL.SECONDARY_COLOR_ARRAY_STRIDE_EXT):
        geti(e, 1)
    c("glGetPointerv", GL.SECONDARY_COLOR_ARRAY_POINTER_EXT, Out(1, "p"))
    c("glEnableClientState", GL.SECONDARY_COLOR_ARRAY_EXT)
    c("glIsEnabled", GL.SECONDARY_COLOR_ARRAY_EXT)
    c("glDisableClientState", GL.SECONDARY_COLOR_ARRAY_EXT)
    c("glSecondaryColor3fEXT", 0.0, 0.0, 0.0)

    T3 = GL.TEXTURE_3D
    c("glTexImage3D", T3, 0, GL.RGBA, 2, 2, 2, 0, GL.RGBA, GL.UNSIGNED_BYTE, image)
    c("glTexImage3D", GL.PROXY_TEXTURE_3D, 0, GL.RGBA, 2, 2, 2, 0, GL.RGBA, GL.UNSIGNED_BYTE, image)
    c("glTexImage3D", bad, 0, GL.RGBA, 2, 2, 2, 0, GL.RGBA, GL.UNSIGNED_BYTE, image)
    c("glTexImage3D", T3, 0, GL.RGBA, 3, 2, 2, 0, GL.RGBA, GL.UNSIGNED_BYTE, image)
    c("glTexSubImage3D", T3, 0, 0, 0, 0, 1, 1, 1, GL.RGBA, GL.UNSIGNED_BYTE, image)
    c("glCopyTexSubImage3D", T3, 0, 0, 0, 0, 0, 0, 1, 1)
    c("glGetTexLevelParameteriv", T3, 0, GL.TEXTURE_WIDTH, Out(1, "i"))
    c("glGetTexLevelParameteriv", GL.PROXY_TEXTURE_3D, 0, GL.TEXTURE_WIDTH, Out(1, "i"))
    c("glGetTexParameteriv", T3, GL.TEXTURE_WRAP_R, Out(1, "i"))
    geti(GL.TEXTURE_BINDING_3D, 1)
    for fn, args in (
        ("glCompressedTexImage1DARB", (GL.TEXTURE_1D, 0, GL.COMPRESSED_RGB_ARB, 4, 0, 4, image)),
        ("glCompressedTexImage2DARB", (T2, 0, GL.COMPRESSED_RGB_ARB, 4, 4, 0, 16, image)),
        ("glCompressedTexImage2DARB", (T2, 0, GL.RGBA, 4, 4, 0, 16, image)),
        ("glCompressedTexImage2DARB", (bad, 0, GL.COMPRESSED_RGB_ARB, 4, 4, 0, 16, image)),
        ("glCompressedTexImage3DARB", (T3, 0, GL.COMPRESSED_RGB_ARB, 2, 2, 2, 0, 16, image)),
        ("glCompressedTexSubImage1DARB", (GL.TEXTURE_1D, 0, 0, 4, GL.COMPRESSED_RGB_ARB, 4, image)),
        ("glCompressedTexSubImage2DARB", (T2, 0, 0, 0, 4, 4, GL.COMPRESSED_RGB_ARB, 16, image)),
        ("glCompressedTexSubImage3DARB", (T3, 0, 0, 0, 0, 2, 2, 2, GL.COMPRESSED_RGB_ARB, 16, image)),
        ("glGetCompressedTexImageARB", (T2, 0, Out(4, "x"))),
        ("glTexImage2D", (T2, 0, GL.COMPRESSED_RGB_ARB, 4, 4, 0, GL.RGBA, GL.UNSIGNED_BYTE, image)),
        ("glGetTexLevelParameteriv", (T2, 0, GL.TEXTURE_INTERNAL_FORMAT, Out(1, "i"))),
        ("glGetTexLevelParameteriv", (T2, 0, GL.TEXTURE_COMPRESSED_ARB, Out(1, "i"))),
        ("glGetTexLevelParameteriv", (T2, 0, GL.TEXTURE_IMAGE_SIZE_ARB, Out(1, "i"))),
        ("glGetIntegerv", (GL.NUM_COMPRESSED_TEXTURE_FORMATS_ARB, Out(1, "i"))),
        ("glGetIntegerv", (GL.COMPRESSED_TEXTURE_FORMATS_ARB, Out(4, "i"))),
        ("glGetIntegerv", (GL.TEXTURE_COMPRESSION_HINT_ARB, Out(1, "i"))),
        ("glTexImage2D", (T2, 0, GL.RGBA, 8, 8, 0, GL.RGBA, GL.UNSIGNED_BYTE, image)),
    ):
        c(fn, *args)
    CT, CV, HI, MM = GL.COLOR_TABLE, GL.CONVOLUTION_2D, GL.HISTOGRAM, GL.MINMAX
    for fn, args in (
        ("glColorTable", (CT, GL.RGBA, 2, GL.RGBA, GL.UNSIGNED_BYTE, image)),
        ("glColorTable", (bad, GL.RGBA, 2, GL.RGBA, GL.UNSIGNED_BYTE, image)),
        ("glColorTable", (CT, GL.RGBA, 3, GL.RGBA, GL.UNSIGNED_BYTE, image)),
        ("glColorTable", (GL.PROXY_COLOR_TABLE, GL.RGBA, 2, GL.RGBA, GL.UNSIGNED_BYTE, image)),
        ("glColorSubTable", (CT, 0, 1, GL.RGBA, GL.UNSIGNED_BYTE, image)),
        ("glColorTableParameterfv", (CT, GL.COLOR_TABLE_SCALE, floats(1, 1, 1, 1))),
        ("glColorTableParameteriv", (CT, GL.COLOR_TABLE_BIAS, ints(0, 0, 0, 0))),
        ("glCopyColorTable", (CT, GL.RGBA, 0, 0, 2)), ("glCopyColorSubTable", (CT, 0, 0, 0, 1)),
        ("glGetColorTable", (CT, GL.RGBA, GL.UNSIGNED_BYTE, Out(4, "x"))),
        ("glGetColorTableParameterfv", (CT, GL.COLOR_TABLE_SCALE, Out(4, "f"))),
        ("glGetColorTableParameteriv", (CT, GL.COLOR_TABLE_WIDTH, Out(1, "i"))),
        ("glGetColorTableParameteriv", (CT, GL.COLOR_TABLE_FORMAT, Out(1, "i"))),
        ("glConvolutionFilter1D", (GL.CONVOLUTION_1D, GL.RGBA, 3, GL.RGBA, GL.UNSIGNED_BYTE, image)),
        ("glConvolutionFilter2D", (CV, GL.RGBA, 3, 3, GL.RGBA, GL.UNSIGNED_BYTE, image)),
        ("glConvolutionFilter2D", (bad, GL.RGBA, 3, 3, GL.RGBA, GL.UNSIGNED_BYTE, image)),
        ("glConvolutionParameterf", (CV, GL.CONVOLUTION_BORDER_MODE, float(GL.REDUCE))),
        ("glConvolutionParameteri", (CV, GL.CONVOLUTION_BORDER_MODE, GL.REDUCE)),
        ("glConvolutionParameterfv", (CV, GL.CONVOLUTION_FILTER_SCALE, floats(1, 1, 1, 1))),
        ("glConvolutionParameteriv", (CV, GL.CONVOLUTION_FILTER_BIAS, ints(0, 0, 0, 0))),
        ("glCopyConvolutionFilter1D", (GL.CONVOLUTION_1D, GL.RGBA, 0, 0, 3)),
        ("glCopyConvolutionFilter2D", (CV, GL.RGBA, 0, 0, 3, 3)),
        ("glGetConvolutionFilter", (CV, GL.RGBA, GL.UNSIGNED_BYTE, Out(9, "x"))),
        ("glGetConvolutionParameterfv", (CV, GL.CONVOLUTION_FILTER_SCALE, Out(4, "f"))),
        ("glGetConvolutionParameteriv", (CV, GL.CONVOLUTION_WIDTH, Out(1, "i"))),
        ("glGetConvolutionParameteriv", (CV, GL.MAX_CONVOLUTION_WIDTH, Out(1, "i"))),
        ("glSeparableFilter2D", (GL.SEPARABLE_2D, GL.RGBA, 3, 3, GL.RGBA, GL.UNSIGNED_BYTE, image, image)),
        ("glGetSeparableFilter", (GL.SEPARABLE_2D, GL.RGBA, GL.UNSIGNED_BYTE, Out(3, "x"), Out(3, "x"), Out(3, "x"))),
        ("glHistogram", (HI, 16, GL.RGBA, 0)), ("glHistogram", (bad, 16, GL.RGBA, 0)), ("glHistogram", (HI, 15, GL.RGBA, 0)),
        ("glHistogram", (GL.PROXY_HISTOGRAM, 16, GL.RGBA, 0)),
        ("glGetHistogram", (HI, 0, GL.RGBA, GL.UNSIGNED_BYTE, Out(16, "x"))),
        ("glGetHistogramParameterfv", (HI, GL.HISTOGRAM_WIDTH, Out(1, "f"))),
        ("glGetHistogramParameteriv", (HI, GL.HISTOGRAM_WIDTH, Out(1, "i"))),
        ("glGetHistogramParameteriv", (HI, GL.HISTOGRAM_FORMAT, Out(1, "i"))),
        ("glResetHistogram", (HI,)), ("glResetHistogram", (bad,)),
        ("glMinmax", (MM, GL.RGBA, 0)), ("glMinmax", (bad, GL.RGBA, 0)),
        ("glGetMinmax", (MM, 0, GL.RGBA, GL.FLOAT, Out(8, "f"))),
        ("glGetMinmaxParameterfv", (MM, GL.MINMAX_FORMAT, Out(1, "f"))),
        ("glGetMinmaxParameteriv", (MM, GL.MINMAX_FORMAT, Out(1, "i"))),
        ("glGetMinmaxParameteriv", (MM, GL.MINMAX_SINK, Out(1, "i"))),
        ("glResetMinmax", (MM,)), ("glResetMinmax", (bad,)),
        ("glMatrixMode", (GL.COLOR,)), ("glMatrixMode", (GL.MODELVIEW,)),
    ):
        c(fn, *args)

    # ---- The last word: nothing is left set ----
    error()

    # ---- AGL ----
    A = dict(NONE=0, ALL_RENDERERS=1, BUFFER_SIZE=2, LEVEL=3, RGBA=4, DOUBLEBUFFER=5, STEREO=6, AUX_BUFFERS=7, RED_SIZE=8,
             GREEN_SIZE=9, BLUE_SIZE=10, ALPHA_SIZE=11, DEPTH_SIZE=12, STENCIL_SIZE=13, ACCUM_RED_SIZE=14,
             ACCUM_GREEN_SIZE=15, ACCUM_BLUE_SIZE=16, ACCUM_ALPHA_SIZE=17, PIXEL_SIZE=50, MINIMUM_POLICY=51,
             MAXIMUM_POLICY=52, OFFSCREEN=53, FULLSCREEN=54, SAMPLE_BUFFERS_ARB=55, SAMPLES_ARB=56, RENDERER_ID=70,
             SINGLE_RENDERER=71, NO_RECOVERY=72, ACCELERATED=73, CLOSEST_POLICY=74, ROBUST=75, BACKING_STORE=76,
             MP_SAFE=78, WINDOW=80, MULTISCREEN=81, VIRTUAL_SCREEN=82, COMPLIANT=83,
             BUFFER_MODES=100, MIN_LEVEL=101, MAX_LEVEL=102, COLOR_MODES=103, ACCUM_MODES=104, DEPTH_MODES=105,
             STENCIL_MODES=106, MAX_AUX_BUFFERS=107, VIDEO_MEMORY=120, TEXTURE_MEMORY=121,
             SWAP_RECT=200, BUFFER_RECT=202, SWAP_LIMIT=203, COLORMAP_TRACKING=210, COLORMAP_ENTRY=212,
             RASTERIZATION=220, SWAP_INTERVAL=222, STATE_VALIDATION=230, BUFFER_NAME=231, ORDER_CONTEXT_TO_FRONT=232,
             CONTEXT_SURFACE_ID=233, CONTEXT_DISPLAY_ID=234, SURFACE_ORDER=235, SURFACE_OPACITY=236,
             CLIP_REGION=254, FS_CAPTURE_SINGLE=255, FORMAT_CACHE_SIZE=501, CLEAR_FORMAT_CACHE=502,
             RETAIN_RENDERERS=503)
    def _agl(k):
        from mkgloracle import E
        return E(A[k], "AGL_" + k)

    def aerr():
        c("aglGetError")

    c("aglGetVersion", Out(1, "i"), Out(1, "i"))
    c("aglGetCurrentContext")
    c("aglGetDrawable", CTX)
    c("aglGetVirtualScreen", CTX)
    aerr()
    for k in sorted(A, key=lambda k: A[k]):
        if 2 <= A[k] <= 83 or A[k] == 1:
            c("aglDescribePixelFormat", PIX, _agl(k), Out(1, "i"))
    c("aglDescribePixelFormat", PIX, GL(999), Out(1, "i"))
    aerr()
    c("aglDescribePixelFormat", 0, _agl("RGBA"), Out(1, "i"))
    aerr()
    c("aglNextPixelFormat", PIX)
    aerr()
    c("aglDevicesOfPixelFormat", PIX, Out(1, "i"))
    aerr()
    for opt in ("SWAP_RECT", "BUFFER_RECT", "SWAP_LIMIT", "COLORMAP_TRACKING", "COLORMAP_ENTRY", "RASTERIZATION",
                "SWAP_INTERVAL", "STATE_VALIDATION", "BUFFER_NAME", "ORDER_CONTEXT_TO_FRONT", "CONTEXT_SURFACE_ID",
                "CONTEXT_DISPLAY_ID", "SURFACE_ORDER", "SURFACE_OPACITY", "CLIP_REGION", "FS_CAPTURE_SINGLE"):
        c("aglIsEnabled", CTX, _agl(opt))
        aerr()
        c("aglGetInteger", CTX, _agl(opt), Out(4, "i"))
        aerr()
    c("aglIsEnabled", CTX, GL(999))
    aerr()
    c("aglGetInteger", CTX, GL(999), Out(4, "i"))
    aerr()
    c("aglSetInteger", CTX, GL(999), ints(1, 2, 3, 4))
    aerr()
    c("aglEnable", CTX, GL(999))
    aerr()
    c("aglDisable", CTX, GL(999))
    aerr()
    c("aglSetInteger", CTX, _agl("SWAP_INTERVAL"), ints(1))
    c("aglGetInteger", CTX, _agl("SWAP_INTERVAL"), Out(4, "i"))
    c("aglSetInteger", CTX, _agl("SWAP_INTERVAL"), ints(5))
    c("aglGetInteger", CTX, _agl("SWAP_INTERVAL"), Out(4, "i"))
    c("aglSetInteger", CTX, _agl("SWAP_INTERVAL"), ints(-1))
    c("aglGetInteger", CTX, _agl("SWAP_INTERVAL"), Out(4, "i"))
    aerr()
    c("aglSetInteger", CTX, _agl("SWAP_INTERVAL"), ints(0))
    c("aglSetInteger", CTX, _agl("SWAP_RECT"), ints(10, 20, 30, 40))
    c("aglGetInteger", CTX, _agl("SWAP_RECT"), Out(4, "i"))
    c("aglEnable", CTX, _agl("SWAP_RECT"))
    c("aglIsEnabled", CTX, _agl("SWAP_RECT"))
    c("aglDisable", CTX, _agl("SWAP_RECT"))
    c("aglIsEnabled", CTX, _agl("SWAP_RECT"))
    aerr()
    c("aglSetInteger", CTX, _agl("BUFFER_RECT"), ints(10, 20, 30, 40))
    c("aglGetInteger", CTX, _agl("BUFFER_RECT"), Out(4, "i"))
    aerr()
    c("aglSetInteger", CTX, _agl("SWAP_LIMIT"), ints(1))
    c("aglGetInteger", CTX, _agl("SWAP_LIMIT"), Out(4, "i"))
    c("aglSetInteger", CTX, _agl("SWAP_LIMIT"), ints(0))
    c("aglEnable", CTX, _agl("RASTERIZATION"))
    aerr()
    c("aglIsEnabled", CTX, _agl("RASTERIZATION"))
    c("aglEnable", CTX, _agl("STATE_VALIDATION"))
    aerr()
    c("aglDisable", CTX, _agl("STATE_VALIDATION"))
    c("aglEnable", CTX, _agl("COLORMAP_TRACKING"))
    aerr()
    c("aglDisable", CTX, _agl("COLORMAP_TRACKING"))
    c("aglSetInteger", CTX, _agl("COLORMAP_ENTRY"), ints(1, 100, 200, 300))
    aerr()
    c("aglGetInteger", 0, _agl("SWAP_INTERVAL"), Out(1, "i"))
    aerr()
    c("aglIsEnabled", 0, _agl("SWAP_RECT"))
    aerr()
    for code in list(range(10000, 10019)) + [0, 1, 9999]:
        c("aglErrorString", GL(code), ret="s")
    aerr()
    for k in ("FORMAT_CACHE_SIZE", "CLEAR_FORMAT_CACHE", "RETAIN_RENDERERS"):
        c("aglConfigure", _agl(k), 1)
        aerr()
    c("aglConfigure", GL(999), 1)
    aerr()
    c("aglConfigure", _agl("RETAIN_RENDERERS"), 0)
    c("aglConfigure", _agl("FORMAT_CACHE_SIZE"), 5)

    # Pixel formats that are and are not to be had
    def choose(note, *attribs):
        pf = c("aglChoosePixelFormat", 0, 0, ints(*attribs), note=note)
        aerr()

    choose("RGBA", A["RGBA"], 0)
    choose("nothing asked", 0)
    choose("an unknown attribute", 999, 0)
    choose("STEREO", A["RGBA"], A["STEREO"], 0)
    choose("AUX_BUFFERS 1", A["RGBA"], A["AUX_BUFFERS"], 1, 0)
    choose("STENCIL_SIZE 8", A["RGBA"], A["STENCIL_SIZE"], 8, 0)
    choose("ACCUM 16", A["RGBA"], A["ACCUM_RED_SIZE"], 16, 0)
    choose("ALPHA_SIZE 8", A["RGBA"], A["ALPHA_SIZE"], 8, 0)
    choose("DEPTH_SIZE 32", A["RGBA"], A["DEPTH_SIZE"], 32, 0)
    choose("DEPTH_SIZE 64", A["RGBA"], A["DEPTH_SIZE"], 64, 0)
    choose("ACCELERATED", A["RGBA"], A["ACCELERATED"], 0)
    choose("ACCELERATED NO_RECOVERY", A["RGBA"], A["ACCELERATED"], A["NO_RECOVERY"], 0)
    choose("FULLSCREEN", A["RGBA"], A["FULLSCREEN"], 0)
    choose("OFFSCREEN", A["RGBA"], A["OFFSCREEN"], 0)
    choose("LEVEL 1", A["RGBA"], A["LEVEL"], 1, 0)
    choose("colour index, BUFFER_SIZE 8", A["BUFFER_SIZE"], 8, 0)
    choose("PIXEL_SIZE 16", A["RGBA"], A["PIXEL_SIZE"], 16, 0)
    choose("RENDERER_ID 0x20400", A["RGBA"], A["RENDERER_ID"], 0x20400, 0)
    choose("RENDERER_ID 0x12345", A["RGBA"], A["RENDERER_ID"], 0x12345, 0)
    choose("all at once", A["RGBA"], A["DOUBLEBUFFER"], A["DEPTH_SIZE"], 16, A["STENCIL_SIZE"], 8, A["ALPHA_SIZE"], 8,
           A["ACCUM_RED_SIZE"], 16, A["ACCUM_GREEN_SIZE"], 16, A["ACCUM_BLUE_SIZE"], 16, A["ACCUM_ALPHA_SIZE"], 16, 0)

    # What was asked for and what came
    for note, attribs in (("DEPTH_SIZE 1, STENCIL_SIZE 1, ALPHA_SIZE 1", (A["RGBA"], A["DEPTH_SIZE"], 1, A["STENCIL_SIZE"], 1, A["ALPHA_SIZE"], 1, 0)),
                          ("PIXEL_SIZE 16, DOUBLEBUFFER", (A["RGBA"], A["DOUBLEBUFFER"], A["PIXEL_SIZE"], 16, 0)),
                          ("ALL_RENDERERS, ACCUM 8", (A["RGBA"], A["ALL_RENDERERS"], A["ACCUM_RED_SIZE"], 8, 0))):
        pf = c("aglChoosePixelFormat", 0, 0, ints(*attribs), note=note, keep=True)
        for k in ("BUFFER_SIZE", "RGBA", "DOUBLEBUFFER", "RED_SIZE", "ALPHA_SIZE", "DEPTH_SIZE", "STENCIL_SIZE",
                  "ACCUM_RED_SIZE", "PIXEL_SIZE", "RENDERER_ID", "ACCELERATED", "WINDOW", "OFFSCREEN", "FULLSCREEN"):
            c("aglDescribePixelFormat", pf.kept, _agl(k), Out(1, "i"))
        nxt = c("aglNextPixelFormat", pf.kept, keep=True)
        c("aglDescribePixelFormat", nxt.kept, _agl("RENDERER_ID"), Out(1, "i"), note="the next one")
        aerr()
        c("aglDestroyPixelFormat", pf.kept)
        aerr()

    # Renderers: every property of the first two
    ri = c("aglQueryRendererInfo", 0, 0, keep=True)
    aerr()
    props = [k for k in sorted(A, key=lambda k: A[k]) if 70 <= A[k] <= 121]
    for k in props:
        c("aglDescribeRenderer", ri.kept, _agl(k), Out(1, "x"))
    c("aglDescribeRenderer", ri.kept, GL(999), Out(1, "x"))
    aerr()
    r2 = c("aglNextRendererInfo", ri.kept, keep=True)
    for k in props:
        c("aglDescribeRenderer", r2.kept, _agl(k), Out(1, "x"), note="the second renderer")
    aerr()
    r3 = c("aglNextRendererInfo", r2.kept, keep=True)
    c("aglDescribeRenderer", r3.kept, _agl("RENDERER_ID"), Out(1, "x"), note="the third renderer")
    aerr()
    c("aglDestroyRendererInfo", ri.kept)
    aerr()
    # A second context, to copy state into
    pf = c("aglChoosePixelFormat", 0, 0, ints(A["RGBA"], A["DOUBLEBUFFER"], A["DEPTH_SIZE"], 16, 0), keep=True)
    c2 = c("aglCreateContext", pf.kept, CTX, keep=True, note="sharing with the first")
    aerr()
    c("glEnable", GL.FOG)
    c("glLineWidth", 3.0)
    c("aglCopyContext", CTX, c2.kept, int(GL.ENABLE_BIT), note="GL_ENABLE_BIT")
    aerr()
    c("aglSetCurrentContext", c2.kept)
    c("glIsEnabled", GL.FOG, note="the second context")
    c("glGetFloatv", GL.LINE_WIDTH, Out(1, "f"), note="the second context")
    c("glIsTexture", 1, note="the second context: shared")
    c("aglGetCurrentContext", ret="p")
    c("aglGetDrawable", c2.kept)
    c("aglSetCurrentContext", CTX)
    c("glDisable", GL.FOG)
    c("glLineWidth", 1.0)
    c("aglDestroyContext", c2.kept)
    aerr()
    c("aglDestroyPixelFormat", pf.kept)
    c("aglSetCurrentContext", 0)
    aerr()
    c("glGetError", err=False, note="no current context")
    c("glGetString", GL.VERSION, ret="p", err=False, note="no current context")
    c("glIsEnabled", GL.DITHER, err=False, note="no current context")
    c("aglSetCurrentContext", CTX)
    c("aglSetDrawable", 0, WIN)
    aerr()
    c("aglUpdateContext", CTX)
    c("aglUpdateContext", 0)
    aerr()
    c("aglSetVirtualScreen", CTX, 0)
    c("aglSetVirtualScreen", CTX, 5)
    aerr()
    c("aglGetVirtualScreen", CTX)
    c("aglCopyContext", CTX, CTX, 0xffffffff)
    aerr()
    c("aglCopyContext", CTX, 0, 0xffffffff)
    aerr()
    c("aglCreateContext", 0, 0)
    aerr()
    c("aglSetOffScreen", CTX, 16, 16, 64, Out(256, "x"))
    aerr()
    c("aglGetDrawable", CTX)
    c("aglSetDrawable", CTX, WIN)
    aerr()
    # Fonts: the system font, plain, 12 point, characters 65 to 67 into lists 1000 to 1002
    c("aglUseFont", CTX, 0, 0, 12, 65, 3, 1000)
    aerr()
    for i in (999, 1000, 1001, 1002, 1003):
        c("glIsList", i)
    c("glRasterPos4f", 0.0, 0.0, 0.0, 1.0)
    c("glCallList", 1000)
    getf(GL.CURRENT_RASTER_POSITION, 4)
    c("aglUseFont", CTX, 0, 0, 12, 65, -1, 1000)
    aerr()
    c("aglUseFont", 0, 0, 0, 12, 65, 1, 1000)
    aerr()
    c("glDeleteLists", 1000, 3)
    c("aglSwapBuffers", 0)
    aerr()
    c("aglSwapBuffers", CTX)
    aerr()
    c("aglSetFullScreen", CTX, 640, 480, 0, 0)
    aerr()
    c("aglSetDrawable", CTX, WIN)
    aerr()
