# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""The cases of the guest OpenGL bench: what tools/gl/mkglbench.py makes
into "SheepRazor GL Bench" and tools/gl/glbench.py reads back.

A case times one call, or a few that only make sense together, in a
state that its set-up makes. It has:
- a category and a name: the export it measures, or "draw:..." and the
  like for a workload of several;
- a variant, when a name has more than one case;
- the set-up, the timed body and what follows (calls as tuples of the
  name and its arguments; Loop, St and Tile from below);
- how many units one turn of the body is, and the unit (call, pair,
  vertex, pixel, byte and so on): the result is nanoseconds a unit;
- a check: a pixel read back after the batch, or a word a call wrote,
  and what to expect of it ("drawn": not the clear colour; "written":
  not what the memory held before), so that a call that does nothing
  shows;
- the other exports it covers (glEnd in a glBegin case).
Each case starts from the state the "reset" list leaves. A case leaves
behind no texture, list or context of its own.

NOT_TIMED gives, for each export without a case, the reason.
mkglbench.py --coverage (and tests/tools) fails when an export in
functions.txt has neither.

Vertices come from "vb", 10002 of them in 40 bytes each: position (3
floats), colour (4 bytes), normal (3 floats), texture coordinates (2
floats). The first three are a triangle 16 pixels wide at the window's
centre; the rest are triangles 6 pixels wide on a grid of 8, so that
the time is the vertices' and not the fill's.
"""

import re
import struct

# ------------------------------------------------- what a case is made of


class Big:
    """An address in the program's big data: the blob named key, plus off"""
    def __init__(self, key, off=0): self.key, self.off = key, off
    def __add__(self, n): return Big(self.key, self.off + n)


class H:
    """An address in the program's memory: the buffer named key, plus off"""
    def __init__(self, key, off=0): self.key, self.off = key, off
    def __add__(self, n): return H(self.key, self.off + n)


class P:
    """The pointer of the loop around the call, plus off"""
    def __init__(self, off=0): self.off = off


class I:
    """The count of the loop around the call: N down to 1"""


class R:
    """A register: the window, the pixel format or the context"""
    def __init__(self, reg): self.reg = reg


WINDOW, FORMAT, CONTEXT = R(31), R(30), R(29)


class Ld:
    """The word a St kept"""
    def __init__(self, slot): self.slot = slot


class St:
    """After a call: keep what it returned"""
    def __init__(self, slot): self.slot = slot


class Loop:
    """ops, n times. ptr: (an address, a step) for P()"""
    def __init__(self, n, ops, ptr=None): self.n, self.ops, self.ptr = n, list(ops), ptr


class Tile:
    """Fill a buffer with copies of seed (4 bytes or a multiple): set-up only"""
    def __init__(self, dst, size, seed): self.dst, self.size, self.seed = dst, size, seed


class Pixel:
    """The check word is this pixel's red, green, blue and alpha, read after the batch"""
    def __init__(self, x, y): self.x, self.y = x, y


class Word:
    """The check word is this word of the program's memory, or what a St kept (Ld)"""
    def __init__(self, at): self.at = at


class Case:
    def __init__(self, cat, name, variant, body, per=1, unit="call", setup=(), after=(), check=None, expect=None,
                 finish=False, covers=()):
        self.cat, self.name, self.variant = cat, name, variant
        self.body, self.setup, self.after = list(body), list(setup), list(after)
        self.per, self.unit, self.check, self.expect, self.finish = per, unit, check, expect, finish
        self.covers = tuple(covers)

    @property
    def key(self):
        return "%s %s" % (self.name, self.variant.replace(" ", "_")) if self.variant else self.name

    def ops(self):
        return self.setup + self.body + self.after

    def loops(self):
        """How many loop turns one turn of the batch makes, itself included"""
        def turns(ops):
            return sum(o.n * (1 + turns(o.ops)) for o in ops if isinstance(o, Loop))
        return 1 + turns(self.body)


def calls_of(ops):
    for o in ops:
        if isinstance(o, Loop):
            yield from calls_of(o.ops)
        elif isinstance(o, tuple):
            yield o


# ---------------------------------------------------------------- OpenGL

class GL:
    POINTS, LINES, LINE_LOOP, LINE_STRIP, TRIANGLES, TRIANGLE_STRIP, TRIANGLE_FAN, QUADS, QUAD_STRIP, POLYGON = range(10)
    ACCUM, LOAD, RETURN, MULT, ADD = range(0x100, 0x105)
    NEVER, LESS, EQUAL, LEQUAL, GREATER, NOTEQUAL, GEQUAL, ALWAYS = range(0x200, 0x208)
    ZERO, ONE = 0, 1
    (SRC_COLOR, ONE_MINUS_SRC_COLOR, SRC_ALPHA, ONE_MINUS_SRC_ALPHA, DST_ALPHA, ONE_MINUS_DST_ALPHA, DST_COLOR,
     ONE_MINUS_DST_COLOR, SRC_ALPHA_SATURATE) = range(0x300, 0x309)
    CONSTANT_COLOR, CONSTANT_ALPHA = 0x8001, 0x8003
    COMBINE, COMBINE_RGB, RGB_SCALE, COLOR_SUM, AUX0, AUX_BUFFERS = 0x8570, 0x8571, 0x8573, 0x8458, 0x409, 0xc00
    FUNC_ADD, MIN, MAX, FUNC_SUBTRACT, FUNC_REVERSE_SUBTRACT = 0x8006, 0x8007, 0x8008, 0x800a, 0x800b
    FRONT, BACK, FRONT_AND_BACK = 0x404, 0x405, 0x408
    F2D, F3D, F3D_COLOR, F3D_COLOR_TEXTURE, F4D_COLOR_TEXTURE = range(0x600, 0x605)
    CW, CCW = 0x900, 0x901
    EXP, EXP2 = 0x800, 0x801
    COEFF, ORDER = 0xa00, 0xa01
    CURRENT_COLOR, CURRENT_NORMAL, CURRENT_RASTER_POSITION = 0xb00, 0xb02, 0xb07
    POINT_SMOOTH, LINE_SMOOTH, LINE_STIPPLE, POLYGON_SMOOTH, POLYGON_STIPPLE, CULL_FACE = 0xb10, 0xb20, 0xb24, 0xb41, 0xb42, 0xb44
    LINE_WIDTH, LIST_BASE = 0xb21, 0xb32
    LIGHTING, LIGHT_MODEL_LOCAL_VIEWER, LIGHT_MODEL_TWO_SIDE, LIGHT_MODEL_AMBIENT, COLOR_MATERIAL = 0xb50, 0xb51, 0xb52, 0xb53, 0xb57
    FOG, FOG_DENSITY, FOG_START, FOG_END, FOG_MODE, FOG_COLOR = 0xb60, 0xb62, 0xb63, 0xb64, 0xb65, 0xb66
    DEPTH_RANGE, DEPTH_TEST, DEPTH_FUNC, STENCIL_TEST = 0xb70, 0xb71, 0xb74, 0xb90
    MATRIX_MODE, NORMALIZE, VIEWPORT, MODELVIEW_STACK_DEPTH, MODELVIEW_MATRIX, PROJECTION_MATRIX = 0xba0, 0xba1, 0xba2, 0xba3, 0xba6, 0xba7
    ALPHA_TEST, DITHER, BLEND, COLOR_LOGIC_OP, SCISSOR_BOX, SCISSOR_TEST = 0xbc0, 0xbd0, 0xbe2, 0xbf2, 0xc10, 0xc11
    COLOR_CLEAR_VALUE, COLOR_WRITEMASK, DOUBLEBUFFER = 0xc22, 0xc23, 0xc32
    PERSPECTIVE_CORRECTION_HINT, FOG_HINT = 0xc50, 0xc54
    TEXTURE_GEN_S, TEXTURE_GEN_T, TEXTURE_GEN_R, TEXTURE_GEN_Q = 0xc60, 0xc61, 0xc62, 0xc63
    PIXEL_MAP_I_TO_I, PIXEL_MAP_I_TO_R, PIXEL_MAP_R_TO_R, PIXEL_MAP_G_TO_G, PIXEL_MAP_B_TO_B = 0xc70, 0xc72, 0xc76, 0xc77, 0xc78
    UNPACK_SWAP_BYTES, UNPACK_ROW_LENGTH, UNPACK_SKIP_ROWS, UNPACK_SKIP_PIXELS, UNPACK_ALIGNMENT = 0xcf0, 0xcf2, 0xcf3, 0xcf4, 0xcf5
    PACK_SWAP_BYTES, PACK_ROW_LENGTH, PACK_SKIP_ROWS, PACK_SKIP_PIXELS, PACK_ALIGNMENT = 0xd00, 0xd02, 0xd03, 0xd04, 0xd05
    MAP_COLOR, RED_SCALE, RED_BIAS, GREEN_SCALE, BLUE_SCALE, ALPHA_SCALE = 0xd10, 0xd14, 0xd15, 0xd18, 0xd1a, 0xd1c
    MAX_LIGHTS, MAX_TEXTURE_SIZE, DEPTH_BITS, STENCIL_BITS = 0xd31, 0xd33, 0xd56, 0xd57
    AUTO_NORMAL, MAP1_VERTEX_3, MAP2_VERTEX_3, TEXTURE_1D, TEXTURE_2D, TEXTURE_3D = 0xd80, 0xd97, 0xdb7, 0xde0, 0xde1, 0x806f
    TEXTURE_WIDTH, TEXTURE_BORDER_COLOR = 0x1000, 0x1004
    FASTEST, NICEST = 0x1101, 0x1102
    AMBIENT, DIFFUSE, SPECULAR, POSITION, SPOT_EXPONENT, EMISSION, SHININESS, AMBIENT_AND_DIFFUSE = 0x1200, 0x1201, 0x1202, 0x1203, 0x1205, 0x1600, 0x1601, 0x1602
    COMPILE, COMPILE_AND_EXECUTE = 0x1300, 0x1301
    BYTE, UNSIGNED_BYTE, SHORT, UNSIGNED_SHORT, INT, UNSIGNED_INT, FLOAT, B2, B3, B4, DOUBLE = range(0x1400, 0x140b)
    CLEAR, COPY, XOR, INVERT = 0x1500, 0x1503, 0x1506, 0x150a
    MODELVIEW, PROJECTION, TEXTURE = 0x1700, 0x1701, 0x1702
    COLOR_INDEX, STENCIL_INDEX, DEPTH_COMPONENT, RED, ALPHA, RGB, RGBA, LUMINANCE, LUMINANCE_ALPHA = 0x1900, 0x1901, 0x1902, 0x1903, 0x1906, 0x1907, 0x1908, 0x1909, 0x190a
    BGR, BGRA = 0x80e0, 0x80e1
    POINT, LINE, FILL = 0x1b00, 0x1b01, 0x1b02
    RENDER, FEEDBACK, SELECT = 0x1c00, 0x1c01, 0x1c02
    FLAT, SMOOTH = 0x1d00, 0x1d01
    KEEP, REPLACE, INCR = 0x1e00, 0x1e01, 0x1e02
    VENDOR, RENDERER, VERSION, EXTENSIONS = 0x1f00, 0x1f01, 0x1f02, 0x1f03
    S, T = 0x2000, 0x2001
    MODULATE, DECAL, TEXTURE_ENV_MODE, TEXTURE_ENV_COLOR, TEXTURE_ENV = 0x2100, 0x2101, 0x2200, 0x2201, 0x2300
    EYE_LINEAR, OBJECT_LINEAR, SPHERE_MAP, TEXTURE_GEN_MODE, OBJECT_PLANE, EYE_PLANE = 0x2400, 0x2401, 0x2402, 0x2500, 0x2501, 0x2502
    NEAREST, LINEAR, LINEAR_MIPMAP_NEAREST, LINEAR_MIPMAP_LINEAR = 0x2600, 0x2601, 0x2701, 0x2703
    TEXTURE_MAG_FILTER, TEXTURE_MIN_FILTER, TEXTURE_WRAP_S, CLAMP, REPEAT = 0x2800, 0x2801, 0x2802, 0x2900, 0x2901
    POLYGON_OFFSET_FILL, TEXTURE_PRIORITY, TEXTURE_BINDING_2D = 0x8037, 0x8066, 0x8069
    CLIP_PLANE0, LIGHT0 = 0x3000, 0x4000
    DEPTH_BUFFER_BIT, ACCUM_BUFFER_BIT, STENCIL_BUFFER_BIT, COLOR_BUFFER_BIT = 0x100, 0x200, 0x400, 0x4000
    CURRENT_BIT, ENABLE_BIT, ALL_ATTRIB_BITS, CLIENT_ALL_ATTRIB_BITS = 1, 0x2000, 0xfffff, 0xffffffff
    VERTEX_ARRAY, NORMAL_ARRAY, COLOR_ARRAY, INDEX_ARRAY, TEXTURE_COORD_ARRAY, EDGE_FLAG_ARRAY = range(0x8074, 0x807a)
    VERTEX_ARRAY_POINTER = 0x808e
    UNSIGNED_SHORT_4_4_4_4, UNSIGNED_SHORT_5_5_5_1, UNSIGNED_SHORT_5_6_5 = 0x8033, 0x8034, 0x8363
    UNSIGNED_SHORT_1_5_5_5_REV, UNSIGNED_INT_8_8_8_8_REV = 0x8366, 0x8367
    TEXTURE0, TEXTURE1 = 0x84c0, 0x84c1
    COLOR_TABLE, COLOR_TABLE_SCALE, COLOR_TABLE_WIDTH = 0x80d0, 0x80d6, 0x80d9
    CONVOLUTION_1D, CONVOLUTION_2D, SEPARABLE_2D, CONVOLUTION_BORDER_MODE, CONVOLUTION_FILTER_SCALE, REDUCE, CONVOLUTION_WIDTH = 0x8010, 0x8011, 0x8012, 0x8013, 0x8014, 0x8016, 0x8018
    HISTOGRAM, HISTOGRAM_WIDTH, MINMAX, MINMAX_FORMAT = 0x8024, 0x8026, 0x802e, 0x802f
    COMPRESSED_RGBA_S3TC_DXT1 = 0x83f1


INTERLEAVED = ["V2F", "V3F", "C4UB_V2F", "C4UB_V3F", "C3F_V3F", "N3F_V3F", "C4F_N3F_V3F", "T2F_V3F", "T4F_V4F",
               "T2F_C4UB_V3F", "T2F_C3F_V3F", "T2F_N3F_V3F", "T2F_C4F_N3F_V3F", "T4F_C4F_N3F_V4F"]     # from 0x2A20
PRIMS = ["POINTS", "LINES", "LINE_LOOP", "LINE_STRIP", "TRIANGLES", "TRIANGLE_STRIP", "TRIANGLE_FAN", "QUADS",
         "QUAD_STRIP", "POLYGON"]
CLEAR_COLOUR = (32, 64, 96)
VERTICES = 10002
STRIDE = 40

# The exports without a case, and why
NOT_TIMED = {
    "aglResetLibrary": "ends every context and pixel format of the program, the bench's own with them",
    "aglSetFullScreen": "changes the display's mode, which a test must not do to the host or leave behind",
    "aglSetOffScreen": "moves a context's drawing into the program's memory for good: it is a mode, and what "
                       "is drawn there is another renderer's work",
}

TYPES = {"b": ("b", 127), "s": ("h", 32767), "i": ("i", 2147483647), "f": ("f", None), "d": ("d", None),
         "ub": ("B", 255), "us": ("H", 65535), "ui": ("I", 4294967295)}
FAMILY = re.compile(r"gl(Color|Normal|TexCoord|MultiTexCoord|SecondaryColor|Index|Vertex|RasterPos|EvalCoord|Rect)"
                    r"([1-4]?)(ub|us|ui|b|s|i|f|d)(v?)(ARB|EXT)?$")


def family_call(name, values, ints):
    """The call of a typed family member with these values: floats in 0..1
    for the colours (scaled to the integer types' range), else as given;
    ints: what the integer types get in place of values."""
    m = FAMILY.match(name)
    kind, count, typ, vector = m.group(1), m.group(2), m.group(3), m.group(4)
    n = int(count) if count else {"Index": 1, "Rect": 4}[kind]
    fmt, top = TYPES[typ]
    if top is None:
        vals = [float(v) for v in values[:n]]
    elif kind in ("Color", "SecondaryColor", "Normal"):
        vals = [int(round(v * top)) for v in values[:n]]
    else:
        vals = [int(v) for v in ints[:n]]
    lead = (GL.TEXTURE0,) if kind == "MultiTexCoord" else ()
    if kind == "Rect" and vector:
        return (name, struct.pack(">2" + fmt, *vals[:2]), struct.pack(">2" + fmt, *vals[2:]))
    if vector:
        return (name,) + lead + (struct.pack(">%d%s" % (n, fmt), *vals),)
    return (name,) + lead + tuple(vals)


def family_names():
    """The typed families' members: glColor3b to glVertex4sv"""
    out = []
    for kind, counts, types, suffix in (
            ("Color", "34", ("b", "d", "f", "i", "s", "ub", "ui", "us"), ""), ("Index", ("",), ("d", "f", "i", "s", "ub"), ""),
            ("MultiTexCoord", "1234", "dfis", "ARB"), ("Normal", "3", "bdfis", ""), ("RasterPos", "234", "dfis", ""),
            ("Rect", ("",), "dfis", ""), ("SecondaryColor", "3", ("b", "d", "f", "i", "s", "ub", "ui", "us"), "EXT"),
            ("TexCoord", "1234", "dfis", ""), ("Vertex", "234", "dfis", "")):
        out += ["gl%s%s%s%s%s" % (kind, n, typ, v, suffix) for n in counts for typ in types for v in ("", "v")]
    return out


def colour_of(fmt, typ):
    """What a pixel of "src" (bytes of 0xC0) or "srcf" (floats of 0.75) is in this format and type, as red, green, blue"""
    if typ == GL.FLOAT:
        return (191, 191, 191)
    if typ == GL.UNSIGNED_SHORT_4_4_4_4:
        return (204, 0, 204)
    if typ == GL.UNSIGNED_SHORT_5_5_5_1:
        return (197, 25, 0)
    if typ == GL.UNSIGNED_SHORT_5_6_5:
        return (197, 24, 0)
    if typ == GL.UNSIGNED_SHORT_1_5_5_5_REV:
        return (132, 49, 0)
    if fmt == GL.ALPHA:              # no colour of its own: the white it is drawn with
        return (255, 255, 255)
    return (192, 192, 192)


def f32(*v): return struct.pack(">%df" % len(v), *v)
def f64(*v): return struct.pack(">%dd" % len(v), *v)
def i32(*v): return struct.pack(">%di" % len(v), *v)
def u32(*v): return struct.pack(">%dI" % len(v), *v)


class Table:
    def __init__(self, width, height):
        self.w, self.h = W, Hh = width, height
        self.cx, self.cy = cx, cy = width // 2, height // 2
        self.cases, self.blobs = [], {}
        big = max(1024 * 1024 * 4, W * Hh * 4)
        self.buffers = {"pixel": 16, "scratch": 1 << 17, "src": big, "srcf": 256 * 256 * 16, "dst": big}
        # Before the first case: the pictures the calls read
        self.prepare = [Tile(H("src"), big, b"\xc0" * 4), Tile(H("srcf"), 256 * 256 * 16, f32(0.75))]
        self.vertices()
        self.reset = self.reset_list()
        self.base()
        self.state()
        self.getters()
        self.matrix()
        self.immediate()
        self.arrays()
        self.lists()
        self.textures()
        self.pixels()
        self.fill()
        self.frame()
        self.modes()
        self.imaging()

    def add(self, cat, name, variant, body, **kw):
        self.cases.append(Case(cat, name, variant, body, **kw))

    def alt(self, cat, name, variant, a, b, **kw):
        """Two calls of name with different arguments, so that neither is a call that changes nothing"""
        self.add(cat, name, variant, [(name,) + tuple(a), (name,) + tuple(b)], per=2, **kw)

    # -- the data

    def vertices(self):
        W, Hh, cx, cy = self.w, self.h, self.cx, self.cy
        pts = [(cx + 0.5, cy + 0.5), (cx + 16.5, cy + 0.5), (cx + 0.5, cy + 16.5)]
        cols, rows = W // 8, Hh // 8
        for k in range(1, VERTICES // 3):
            x, y = (k % cols) * 8, ((k // cols) % rows) * 8
            pts += [(x + 0.5, y + 0.5), (x + 6.5, y + 0.5), (x + 0.5, y + 6.5)]
        self.pts = pts
        vb = b"".join(struct.pack(">3f4B3f2f4x", x, y, 0.0, 255, 192, 64, 255, 0.0, 0.0, 1.0, x / W, y / Hh)
                      for x, y in pts)
        self.blobs["vb"] = vb
        self.blobs["pos"] = b"".join(struct.pack(">3f", x, y, 0.0) for x, y in pts)
        self.blobs["idx8"] = bytes(i % 252 for i in range(VERTICES))
        self.blobs["idx16"] = struct.pack(">%dH" % VERTICES, *range(VERTICES))
        self.blobs["idx32"] = struct.pack(">%dI" % VERTICES, *range(VERTICES))
        for name in INTERLEAVED:        # 102 vertices in each interleaved layout
            out = b""
            for x, y in pts[:102]:
                for part in name.split("_"):
                    out += {"T2F": f32(x / W, y / Hh), "T4F": f32(x / W, y / Hh, 0.0, 1.0), "C4UB": bytes((255, 192, 64, 255)),
                            "C3F": f32(1.0, 0.75, 0.25), "C4F": f32(1.0, 0.75, 0.25, 1.0), "N3F": f32(0.0, 0.0, 1.0),
                            "V2F": f32(x, y), "V3F": f32(x, y, 0.0), "V4F": f32(x, y, 0.0, 1.0)}[part]
            self.blobs["il_" + name] = out
        # 100 lines from side to side of the window, as pairs of 2 floats
        self.blobs["lines"] = b"".join(f32(0.5, 4.5 + (i * (Hh - 8)) / 100.0, W - 0.5, 4.5 + ((99 - i) * (Hh - 8)) / 100.0)
                                       for i in range(100))
        self.ortho = [("glMatrixMode", GL.PROJECTION), ("glLoadIdentity",), ("glOrtho", 0.0, float(W), 0.0, float(Hh), -1.0, 1.0),
                      ("glMatrixMode", GL.MODELVIEW)]
        self.clear = [("glClearColor", 0.125, 0.25, 0.375, 1.0), ("glClearDepth", 1.0),
                      ("glClear", GL.COLOR_BUFFER_BIT | GL.DEPTH_BUFFER_BIT)]
        self.scene = self.ortho + self.clear
        self.tri_px, self.line_px, self.point_px = Pixel(cx + 5, cy + 5), Pixel(cx + 5, cy), Pixel(cx, cy)
        self.ids = u32(*range(1, 9))
        # A quad over the whole window, with texture coordinates, whatever the matrices (identity after reset)
        self.quad = [("glBegin", GL.QUADS), ("glTexCoord2f", 0.0, 0.0), ("glVertex2f", -1.0, -1.0), ("glTexCoord2f", 1.0, 0.0),
                     ("glVertex2f", 1.0, -1.0), ("glTexCoord2f", 1.0, 1.0), ("glVertex2f", 1.0, 1.0), ("glTexCoord2f", 0.0, 1.0),
                     ("glVertex2f", -1.0, 1.0), ("glEnd",)]
        self.triangle = [("glBegin", GL.TRIANGLES), ("glVertex3fv", Big("vb")), ("glVertex3fv", Big("vb", 40)),
                         ("glVertex3fv", Big("vb", 80)), ("glEnd",)]

    def texture(self, size=256, name=1, filt=GL.NEAREST):
        """Set-up: texture NAME of SIZE squared from "src", bound and enabled"""
        return [("glBindTexture", GL.TEXTURE_2D, name),
                ("glTexImage2D", GL.TEXTURE_2D, 0, GL.RGBA, size, size, 0, GL.RGBA, GL.UNSIGNED_BYTE, H("src")),
                ("glTexParameteri", GL.TEXTURE_2D, GL.TEXTURE_MIN_FILTER, filt),
                ("glTexParameteri", GL.TEXTURE_2D, GL.TEXTURE_MAG_FILTER, filt), ("glEnable", GL.TEXTURE_2D)]

    def two_units(self, mode=GL.MODULATE):
        return self.texture(256, 1) + [("glActiveTextureARB", GL.TEXTURE1)] + self.texture(256, 2) + [
            ("glTexEnvi", GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, mode), ("glActiveTextureARB", GL.TEXTURE0)]

    def reset_list(self):
        W, Hh = self.w, self.h
        # A swap first: our library keeps what a frame drew until the frame ends, and a 32-bit host has no room
        # for all that the draw cases draw one after another
        out = [("aglSwapBuffers", CONTEXT),
               ("glRenderMode", GL.RENDER), ("glMatrixMode", GL.TEXTURE), ("glLoadIdentity",),
               ("glMatrixMode", GL.PROJECTION), ("glLoadIdentity",), ("glMatrixMode", GL.MODELVIEW), ("glLoadIdentity",)]
        caps = [GL.ALPHA_TEST, GL.BLEND, GL.DEPTH_TEST, GL.STENCIL_TEST, GL.FOG, GL.LIGHTING, GL.TEXTURE_1D, GL.TEXTURE_2D,
                GL.CULL_FACE, GL.SCISSOR_TEST, GL.COLOR_LOGIC_OP, GL.POLYGON_OFFSET_FILL, GL.POLYGON_STIPPLE, GL.LINE_STIPPLE,
                GL.LINE_SMOOTH, GL.POINT_SMOOTH, GL.POLYGON_SMOOTH, GL.NORMALIZE, GL.COLOR_MATERIAL, GL.TEXTURE_GEN_S,
                GL.TEXTURE_GEN_T, GL.AUTO_NORMAL, GL.MAP1_VERTEX_3, GL.MAP2_VERTEX_3]
        caps += [GL.LIGHT0 + i for i in range(8)] + [GL.CLIP_PLANE0 + i for i in range(6)]
        out += [("glDisable", cap) for cap in caps]
        out += [("glEnable", GL.DITHER)]
        out += [("glActiveTextureARB", GL.TEXTURE1), ("glDisable", GL.TEXTURE_2D),
                ("glTexEnvi", GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, GL.MODULATE), ("glActiveTextureARB", GL.TEXTURE0),
                ("glClientActiveTextureARB", GL.TEXTURE1), ("glDisableClientState", GL.TEXTURE_COORD_ARRAY),
                ("glClientActiveTextureARB", GL.TEXTURE0)]
        out += [("glDisableClientState", a) for a in range(GL.VERTEX_ARRAY, GL.EDGE_FLAG_ARRAY + 1)]
        out += [("glBindTexture", GL.TEXTURE_2D, 0), ("glBindTexture", GL.TEXTURE_1D, 0), ("glDeleteTextures", 8, self.ids),
                ("glTexEnvi", GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, GL.MODULATE),
                ("glColor4f", 1.0, 1.0, 1.0, 1.0), ("glNormal3f", 0.0, 0.0, 1.0),
                ("glColorMask", True, True, True, True), ("glDepthMask", True), ("glStencilMask", 0xffffffff),
                ("glStencilFunc", GL.ALWAYS, 0, 0xffffffff), ("glStencilOp", GL.KEEP, GL.KEEP, GL.KEEP),
                ("glDepthFunc", GL.LESS), ("glDepthRange", 0.0, 1.0), ("glAlphaFunc", GL.ALWAYS, 0.0),
                ("glBlendFunc", GL.ONE, GL.ZERO), ("glBlendEquationEXT", GL.FUNC_ADD), ("glLogicOp", GL.COPY),
                ("glShadeModel", GL.SMOOTH), ("glPolygonMode", GL.FRONT_AND_BACK, GL.FILL), ("glCullFace", GL.BACK),
                ("glFrontFace", GL.CCW), ("glLineWidth", 1.0), ("glPointSize", 1.0), ("glPolygonOffset", 0.0, 0.0),
                ("glListBase", 0), ("glDrawBuffer", GL.BACK), ("glReadBuffer", GL.BACK),
                ("glViewport", 0, 0, W, Hh), ("glScissor", 0, 0, W, Hh), ("glPixelZoom", 1.0, 1.0),
                ("glPixelTransferi", GL.MAP_COLOR, 0), ("glFogi", GL.FOG_MODE, GL.EXP), ("glFogf", GL.FOG_DENSITY, 1.0),
                ("glFogf", GL.FOG_START, 0.0), ("glFogf", GL.FOG_END, 1.0), ("glTexGeni", GL.S, GL.TEXTURE_GEN_MODE, GL.EYE_LINEAR),
                ("glTexGeni", GL.T, GL.TEXTURE_GEN_MODE, GL.EYE_LINEAR)]
        out += [("glPixelTransferf", scale, 1.0) for scale in (GL.RED_SCALE, GL.GREEN_SCALE, GL.BLUE_SCALE, GL.ALPHA_SCALE)]
        out += [("glPixelTransferf", scale + 1, 0.0) for scale in (GL.RED_SCALE, GL.GREEN_SCALE, GL.BLUE_SCALE, GL.ALPHA_SCALE)]
        for base in (GL.UNPACK_SWAP_BYTES, GL.PACK_SWAP_BYTES):
            out += [("glPixelStorei", base + i, 0) for i in (0, 2, 3, 4)] + [("glPixelStorei", base + 5, 4)]
        # State of the extensions: a library without one answers GL_INVALID_ENUM, which the calls below take away
        out += [("glDisable", GL.TEXTURE_3D), ("glDisable", GL.COLOR_SUM), ("glBindTexture", GL.TEXTURE_3D, 0),
                ("glTexEnvf", GL.TEXTURE_ENV, GL.RGB_SCALE, 1.0)]
        # Last: what the case before left in the error flag, and what a library that lacks one of these said
        return out + [("glGetError",), ("glGetError",)]

    # -- the cases

    def base(self):
        self.add("base", "empty", "", [], unit="turn")
        self.add("base", "null", "", [("null",)])

    def state(self):
        W, Hh = self.w, self.h
        add, alt = self.add, self.alt
        caps = ["ALPHA_TEST", "BLEND", "DEPTH_TEST", "STENCIL_TEST", "FOG", "LIGHTING", "TEXTURE_1D", "TEXTURE_2D", "CULL_FACE",
                "SCISSOR_TEST", "COLOR_LOGIC_OP", "POLYGON_OFFSET_FILL", "POLYGON_STIPPLE", "LINE_STIPPLE", "LINE_SMOOTH",
                "POINT_SMOOTH", "POLYGON_SMOOTH", "NORMALIZE", "COLOR_MATERIAL", "TEXTURE_GEN_S", "AUTO_NORMAL",
                "MAP1_VERTEX_3", "DITHER", "LIGHT0", "CLIP_PLANE0"]
        add("state", "glEnable", "DEPTH_TEST, on already", [("glEnable", GL.DEPTH_TEST)], setup=[("glEnable", GL.DEPTH_TEST)])
        add("state", "glDisable", "DEPTH_TEST, off already", [("glDisable", GL.DEPTH_TEST)])
        for cap in caps:
            add("state", "glEnable", cap + " on and off", [("glEnable", getattr(GL, cap)), ("glDisable", getattr(GL, cap))],
                per=2, covers=["glDisable"], after=[("glEnable", GL.DITHER)] if cap == "DITHER" else [])
        for cap in ("DEPTH_TEST", "LIGHT0", "TEXTURE_2D"):
            add("state", "glIsEnabled", cap, [("glIsEnabled", getattr(GL, cap))])
        alt("state", "glBlendFunc", "", (GL.SRC_ALPHA, GL.ONE_MINUS_SRC_ALPHA), (GL.ONE, GL.ONE))
        alt("state", "glBlendEquationEXT", "", (GL.FUNC_SUBTRACT,), (GL.FUNC_ADD,))
        alt("state", "glBlendEquation", "", (GL.FUNC_SUBTRACT,), (GL.FUNC_ADD,))
        alt("state", "glBlendColorEXT", "", (0.5, 0.5, 0.5, 0.5), (0.0, 0.0, 0.0, 0.0))
        alt("state", "glBlendColor", "", (0.5, 0.5, 0.5, 0.5), (0.0, 0.0, 0.0, 0.0))
        alt("state", "glDepthFunc", "", (GL.LEQUAL,), (GL.LESS,))
        alt("state", "glAlphaFunc", "", (GL.GREATER, 0.5), (GL.ALWAYS, 0.0))
        alt("state", "glCullFace", "", (GL.FRONT,), (GL.BACK,))
        alt("state", "glFrontFace", "", (GL.CW,), (GL.CCW,))
        alt("state", "glShadeModel", "", (GL.FLAT,), (GL.SMOOTH,))
        alt("state", "glPolygonMode", "", (GL.FRONT_AND_BACK, GL.LINE), (GL.FRONT_AND_BACK, GL.FILL))
        alt("state", "glLogicOp", "", (GL.XOR,), (GL.COPY,))
        alt("state", "glDepthMask", "", (False,), (True,))
        alt("state", "glColorMask", "", (True, False, False, True), (True, True, True, True))
        alt("state", "glIndexMask", "", (1,), (0xffffffff,))
        alt("state", "glStencilFunc", "", (GL.EQUAL, 1, 0xff), (GL.ALWAYS, 0, 0xffffffff))
        alt("state", "glStencilMask", "", (1,), (0xffffffff,))
        alt("state", "glStencilOp", "", (GL.KEEP, GL.KEEP, GL.REPLACE), (GL.KEEP, GL.KEEP, GL.KEEP))
        alt("state", "glClearColor", "", (0.5, 0.5, 0.5, 1.0), (0.0, 0.0, 0.0, 0.0))
        alt("state", "glClearDepth", "", (0.5,), (1.0,))
        alt("state", "glClearStencil", "", (1,), (0,))
        alt("state", "glClearAccum", "", (0.5, 0.5, 0.5, 0.5), (0.0, 0.0, 0.0, 0.0))
        alt("state", "glClearIndex", "", (1.0,), (0.0,))
        alt("state", "glDepthRange", "", (0.25, 0.75), (0.0, 1.0))
        alt("state", "glViewport", "", (8, 8, W - 16, Hh - 16), (0, 0, W, Hh))
        alt("state", "glScissor", "", (8, 8, W - 16, Hh - 16), (0, 0, W, Hh))
        alt("state", "glLineWidth", "", (2.0,), (1.0,))
        alt("state", "glPointSize", "", (2.0,), (1.0,))
        alt("state", "glLineStipple", "", (2, 0x5555), (1, 0xffff))
        alt("state", "glPolygonStipple", "", (b"\x55\xaa" * 64,), (b"\xff" * 128,))
        alt("state", "glPolygonOffset", "", (1.0, 1.0), (0.0, 0.0))
        alt("state", "glHint", "", (GL.PERSPECTIVE_CORRECTION_HINT, GL.NICEST), (GL.PERSPECTIVE_CORRECTION_HINT, GL.FASTEST))
        alt("state", "glMatrixMode", "", (GL.PROJECTION,), (GL.MODELVIEW,))
        alt("state", "glActiveTextureARB", "", (GL.TEXTURE1,), (GL.TEXTURE0,))
        alt("state", "glClientActiveTextureARB", "", (GL.TEXTURE1,), (GL.TEXTURE0,))
        alt("state", "glColorMaterial", "", (GL.FRONT, GL.DIFFUSE), (GL.FRONT_AND_BACK, GL.AMBIENT_AND_DIFFUSE))
        alt("state", "glClipPlane", "", (GL.CLIP_PLANE0, f64(1.0, 0.0, 0.0, 0.0)), (GL.CLIP_PLANE0, f64(0.0, 0.0, 0.0, 0.0)))
        alt("state", "glPixelZoom", "", (2.0, 2.0), (1.0, 1.0))
        alt("state", "glPixelStorei", "UNPACK_ALIGNMENT", (GL.UNPACK_ALIGNMENT, 1), (GL.UNPACK_ALIGNMENT, 4))
        alt("state", "glPixelStorei", "PACK_ROW_LENGTH", (GL.PACK_ROW_LENGTH, 64), (GL.PACK_ROW_LENGTH, 0))
        alt("state", "glPixelStoref", "UNPACK_ALIGNMENT", (GL.UNPACK_ALIGNMENT, 1.0), (GL.UNPACK_ALIGNMENT, 4.0))
        alt("state", "glPixelTransferf", "RED_SCALE", (GL.RED_SCALE, 0.5), (GL.RED_SCALE, 1.0))
        alt("state", "glPixelTransferi", "MAP_COLOR", (GL.MAP_COLOR, 1), (GL.MAP_COLOR, 0))
        ramp = dict(fv=f32(*[i / 255.0 for i in range(256)]), uiv=u32(*[i << 24 for i in range(256)]),
                    usv=struct.pack(">256H", *[i << 8 for i in range(256)]))
        for kind in ("fv", "uiv", "usv"):
            add("state", "glPixelMap" + kind, "R_TO_R, 256", [("glPixelMap" + kind, GL.PIXEL_MAP_R_TO_R, 256, ramp[kind])],
                after=[("glPixelMap" + kind, GL.PIXEL_MAP_R_TO_R, 1, ramp[kind][:4])])
            add("get", "glGetPixelMap" + kind, "R_TO_R", [("glGetPixelMap" + kind, GL.PIXEL_MAP_R_TO_R, H("scratch"))])
        tp = (GL.TEXTURE_2D, GL.TEXTURE_MIN_FILTER)
        bind = [("glBindTexture", GL.TEXTURE_2D, 1)]
        alt("state", "glTexParameteri", "MIN_FILTER", tp + (GL.NEAREST,), tp + (GL.LINEAR,), setup=bind)
        alt("state", "glTexParameteri", "WRAP_S", (GL.TEXTURE_2D, GL.TEXTURE_WRAP_S, GL.CLAMP), (GL.TEXTURE_2D, GL.TEXTURE_WRAP_S, GL.REPEAT),
            setup=bind)
        alt("state", "glTexParameterf", "MIN_FILTER", tp + (float(GL.NEAREST),), tp + (float(GL.LINEAR),), setup=bind)
        alt("state", "glTexParameterf", "PRIORITY", (GL.TEXTURE_2D, GL.TEXTURE_PRIORITY, 0.5), (GL.TEXTURE_2D, GL.TEXTURE_PRIORITY, 1.0),
            setup=bind)
        alt("state", "glTexParameteriv", "MIN_FILTER", tp + (i32(GL.NEAREST),), tp + (i32(GL.LINEAR),), setup=bind)
        alt("state", "glTexParameterfv", "BORDER_COLOR", (GL.TEXTURE_2D, GL.TEXTURE_BORDER_COLOR, f32(1.0, 0.0, 0.0, 1.0)),
            (GL.TEXTURE_2D, GL.TEXTURE_BORDER_COLOR, f32(0.0, 0.0, 0.0, 0.0)), setup=bind)
        te = (GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE)
        alt("state", "glTexEnvi", "MODE", te + (GL.REPLACE,), te + (GL.MODULATE,))
        alt("state", "glTexEnvf", "MODE", te + (float(GL.REPLACE),), te + (float(GL.MODULATE),))
        alt("state", "glTexEnviv", "MODE", te + (i32(GL.REPLACE),), te + (i32(GL.MODULATE),))
        alt("state", "glTexEnvfv", "COLOR", (GL.TEXTURE_ENV, GL.TEXTURE_ENV_COLOR, f32(1.0, 0.0, 0.0, 1.0)),
            (GL.TEXTURE_ENV, GL.TEXTURE_ENV_COLOR, f32(0.0, 0.0, 0.0, 0.0)))
        tg = (GL.S, GL.TEXTURE_GEN_MODE)
        alt("state", "glTexGeni", "MODE", tg + (GL.OBJECT_LINEAR,), tg + (GL.EYE_LINEAR,))
        alt("state", "glTexGenf", "MODE", tg + (float(GL.OBJECT_LINEAR),), tg + (float(GL.EYE_LINEAR),))
        alt("state", "glTexGend", "MODE", tg + (float(GL.OBJECT_LINEAR),), tg + (float(GL.EYE_LINEAR),))
        alt("state", "glTexGeniv", "MODE", tg + (i32(GL.OBJECT_LINEAR),), tg + (i32(GL.EYE_LINEAR),))
        for kind, pack in (("fv", f32), ("dv", f64)):
            for plane in ("OBJECT_PLANE", "EYE_PLANE"):
                alt("state", "glTexGen" + kind, plane, (GL.S, getattr(GL, plane), pack(0.0, 1.0, 0.0, 0.0)),
                    (GL.S, getattr(GL, plane), pack(1.0, 0.0, 0.0, 0.0)))
        alt("state", "glMaterialf", "SHININESS", (GL.FRONT, GL.SHININESS, 10.0), (GL.FRONT, GL.SHININESS, 0.0))
        alt("state", "glMateriali", "SHININESS", (GL.FRONT, GL.SHININESS, 10), (GL.FRONT, GL.SHININESS, 0))
        alt("state", "glMaterialfv", "DIFFUSE", (GL.FRONT_AND_BACK, GL.DIFFUSE, f32(1.0, 0.0, 0.0, 1.0)),
            (GL.FRONT_AND_BACK, GL.DIFFUSE, f32(0.8, 0.8, 0.8, 1.0)))
        alt("state", "glMaterialiv", "SHININESS", (GL.FRONT, GL.SHININESS, i32(10)), (GL.FRONT, GL.SHININESS, i32(0)))
        alt("state", "glLightf", "SPOT_EXPONENT", (GL.LIGHT0, GL.SPOT_EXPONENT, 2.0), (GL.LIGHT0, GL.SPOT_EXPONENT, 0.0))
        alt("state", "glLighti", "SPOT_EXPONENT", (GL.LIGHT0, GL.SPOT_EXPONENT, 2), (GL.LIGHT0, GL.SPOT_EXPONENT, 0))
        alt("state", "glLightfv", "DIFFUSE", (GL.LIGHT0, GL.DIFFUSE, f32(1.0, 0.0, 0.0, 1.0)), (GL.LIGHT0, GL.DIFFUSE, f32(1.0, 1.0, 1.0, 1.0)))
        alt("state", "glLightfv", "POSITION", (GL.LIGHT0, GL.POSITION, f32(1.0, 0.0, 1.0, 0.0)), (GL.LIGHT0, GL.POSITION, f32(0.0, 0.0, 1.0, 0.0)))
        alt("state", "glLightiv", "SPOT_EXPONENT", (GL.LIGHT0, GL.SPOT_EXPONENT, i32(2)), (GL.LIGHT0, GL.SPOT_EXPONENT, i32(0)))
        alt("state", "glLightModelf", "TWO_SIDE", (GL.LIGHT_MODEL_TWO_SIDE, 1.0), (GL.LIGHT_MODEL_TWO_SIDE, 0.0))
        alt("state", "glLightModeli", "TWO_SIDE", (GL.LIGHT_MODEL_TWO_SIDE, 1), (GL.LIGHT_MODEL_TWO_SIDE, 0))
        alt("state", "glLightModelfv", "AMBIENT", (GL.LIGHT_MODEL_AMBIENT, f32(0.5, 0.5, 0.5, 1.0)), (GL.LIGHT_MODEL_AMBIENT, f32(0.2, 0.2, 0.2, 1.0)))
        alt("state", "glLightModeliv", "TWO_SIDE", (GL.LIGHT_MODEL_TWO_SIDE, i32(1)), (GL.LIGHT_MODEL_TWO_SIDE, i32(0)))
        alt("state", "glFogf", "DENSITY", (GL.FOG_DENSITY, 0.5), (GL.FOG_DENSITY, 1.0))
        alt("state", "glFogi", "MODE", (GL.FOG_MODE, GL.LINEAR), (GL.FOG_MODE, GL.EXP))
        alt("state", "glFogfv", "COLOR", (GL.FOG_COLOR, f32(0.5, 0.5, 0.5, 1.0)), (GL.FOG_COLOR, f32(0.0, 0.0, 0.0, 0.0)))
        alt("state", "glFogiv", "MODE", (GL.FOG_MODE, i32(GL.LINEAR)), (GL.FOG_MODE, i32(GL.EXP)))
        for mask in ("ALL_ATTRIB_BITS", "ENABLE_BIT", "CURRENT_BIT"):
            add("state", "glPushAttrib", mask + ", and pop", [("glPushAttrib", getattr(GL, mask)), ("glPopAttrib",)], per=2,
                unit="call", covers=["glPopAttrib"])
        add("state", "glPushClientAttrib", "all, and pop", [("glPushClientAttrib", GL.CLIENT_ALL_ATTRIB_BITS), ("glPopClientAttrib",)],
            per=2, covers=["glPopClientAttrib"])

    def getters(self):
        add = self.add
        out = H("scratch")
        names = ["DEPTH_FUNC", "BLEND", "MODELVIEW_MATRIX", "MAX_TEXTURE_SIZE", "VIEWPORT", "CURRENT_COLOR", "DEPTH_BITS",
                 "TEXTURE_BINDING_2D", "MODELVIEW_STACK_DEPTH", "COLOR_WRITEMASK"]
        for get in ("glGetBooleanv", "glGetIntegerv", "glGetFloatv", "glGetDoublev"):
            for n in names:
                add("get", get, n, [(get, getattr(GL, n), out)], setup=[Tile(out, 16, b"\xee" * 4)], check=Word(out),
                    expect="written")
        # A pixel format that asks for one auxiliary buffer gets the four every context has, as in Apple's library
        add("get", "glGetIntegerv", "AUX_BUFFERS, 1 asked for", [("glGetIntegerv", GL.AUX_BUFFERS, out)], setup=[Tile(out, 16, b"\xee" * 4)],
            check=Word(out), expect=4)
        add("get", "glGetError", "", [("glGetError",)])
        for n in ("VENDOR", "RENDERER", "VERSION", "EXTENSIONS"):
            add("get", "glGetString", n, [("glGetString", getattr(GL, n))])
        add("get", "glGetPointerv", "VERTEX_ARRAY_POINTER", [("glGetPointerv", GL.VERTEX_ARRAY_POINTER, out)])
        add("get", "glGetClipPlane", "", [("glGetClipPlane", GL.CLIP_PLANE0, out)])
        add("get", "glGetLightfv", "DIFFUSE", [("glGetLightfv", GL.LIGHT0, GL.DIFFUSE, out)])
        add("get", "glGetLightiv", "SPOT_EXPONENT", [("glGetLightiv", GL.LIGHT0, GL.SPOT_EXPONENT, out)])
        add("get", "glGetMaterialfv", "DIFFUSE", [("glGetMaterialfv", GL.FRONT, GL.DIFFUSE, out)])
        add("get", "glGetMaterialiv", "SHININESS", [("glGetMaterialiv", GL.FRONT, GL.SHININESS, out)])
        add("get", "glGetTexEnvfv", "COLOR", [("glGetTexEnvfv", GL.TEXTURE_ENV, GL.TEXTURE_ENV_COLOR, out)])
        add("get", "glGetTexEnviv", "MODE", [("glGetTexEnviv", GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, out)])
        add("get", "glGetTexGendv", "OBJECT_PLANE", [("glGetTexGendv", GL.S, GL.OBJECT_PLANE, out)])
        add("get", "glGetTexGenfv", "OBJECT_PLANE", [("glGetTexGenfv", GL.S, GL.OBJECT_PLANE, out)])
        add("get", "glGetTexGeniv", "MODE", [("glGetTexGeniv", GL.S, GL.TEXTURE_GEN_MODE, out)])
        tex = self.texture(16)
        add("get", "glGetTexParameterfv", "BORDER_COLOR", [("glGetTexParameterfv", GL.TEXTURE_2D, GL.TEXTURE_BORDER_COLOR, out)], setup=tex)
        add("get", "glGetTexParameteriv", "MIN_FILTER", [("glGetTexParameteriv", GL.TEXTURE_2D, GL.TEXTURE_MIN_FILTER, out)], setup=tex)
        add("get", "glGetTexLevelParameterfv", "WIDTH", [("glGetTexLevelParameterfv", GL.TEXTURE_2D, 0, GL.TEXTURE_WIDTH, out)], setup=tex)
        add("get", "glGetTexLevelParameteriv", "WIDTH", [("glGetTexLevelParameteriv", GL.TEXTURE_2D, 0, GL.TEXTURE_WIDTH, out)], setup=tex,
            check=Word(out), expect=16)
        add("get", "glGetPolygonStipple", "", [("glGetPolygonStipple", out)])
        add("get", "glIsTexture", "", [("glIsTexture", 1)], setup=tex)
        add("get", "glIsList", "", [("glIsList", 1)], setup=[("glNewList", 1, GL.COMPILE), ("glEndList",)], after=[("glDeleteLists", 1, 1)])

    def matrix(self):
        add, alt = self.add, self.alt
        rot = [0.8, 0.6, 0.0, 0.0, -0.6, 0.8, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0]
        add("matrix", "glLoadIdentity", "", [("glLoadIdentity",)])
        add("matrix", "glLoadMatrixf", "", [("glLoadMatrixf", f32(*rot))])
        add("matrix", "glLoadMatrixd", "", [("glLoadMatrixd", f64(*rot))])
        add("matrix", "glMultMatrixf", "a rotation", [("glMultMatrixf", f32(*rot))])
        add("matrix", "glMultMatrixd", "a rotation", [("glMultMatrixd", f64(*rot))])
        add("matrix", "glLoadTransposeMatrixfARB", "", [("glLoadTransposeMatrixfARB", f32(*rot))])
        add("matrix", "glLoadTransposeMatrixdARB", "", [("glLoadTransposeMatrixdARB", f64(*rot))])
        add("matrix", "glMultTransposeMatrixfARB", "a rotation", [("glMultTransposeMatrixfARB", f32(*rot))])
        add("matrix", "glMultTransposeMatrixdARB", "a rotation", [("glMultTransposeMatrixdARB", f64(*rot))])
        add("matrix", "glRotatef", "about z", [("glRotatef", 30.0, 0.0, 0.0, 1.0)])
        add("matrix", "glRotatef", "about (1, 2, 3)", [("glRotatef", 30.0, 1.0, 2.0, 3.0)])
        add("matrix", "glRotated", "about z", [("glRotated", 30.0, 0.0, 0.0, 1.0)])
        alt("matrix", "glTranslatef", "there and back", (1.0, 2.0, 3.0), (-1.0, -2.0, -3.0))
        alt("matrix", "glTranslated", "there and back", (1.0, 2.0, 3.0), (-1.0, -2.0, -3.0))
        alt("matrix", "glScalef", "by 2 and by a half", (2.0, 2.0, 2.0), (0.5, 0.5, 0.5))
        alt("matrix", "glScaled", "by 2 and by a half", (2.0, 2.0, 2.0), (0.5, 0.5, 0.5))
        for mode in ("MODELVIEW", "PROJECTION", "TEXTURE"):
            add("matrix", "glPushMatrix", mode + ", and pop", [("glPushMatrix",), ("glPopMatrix",)], per=2, covers=["glPopMatrix"],
                setup=[("glMatrixMode", getattr(GL, mode))])
        # With glLoadIdentity before each, or the matrix would grow without end: take glLoadIdentity's time off
        add("matrix", "glFrustum", "after glLoadIdentity", [("glLoadIdentity",), ("glFrustum", -1.0, 1.0, -1.0, 1.0, 1.0, 100.0)],
            unit="pair")
        add("matrix", "glOrtho", "after glLoadIdentity", [("glLoadIdentity",), ("glOrtho", 0.0, 640.0, 0.0, 480.0, -1.0, 1.0)],
            unit="pair")
        add("matrix", "draw:matrix", "push, translate, rotate, a triangle, pop",
            [("glPushMatrix",), ("glTranslatef", 1.0, 0.0, 0.0), ("glRotatef", 30.0, 0.0, 0.0, 1.0)] + self.triangle + [("glPopMatrix",)],
            unit="object", setup=self.scene, finish=True)

    def immediate(self):
        add = self.add
        cx, cy = self.cx, self.cy
        vb = Big("vb")
        colour, coords = (1.0, 0.75, 0.25, 1.0), (0.25, 0.5, 0.0, 1.0)
        for name in family_names():
            kind = FAMILY.match(name).group(1)
            if kind in ("Color", "SecondaryColor"):
                add("immediate", name, "", [family_call(name, colour, None)])
            elif kind == "Normal":
                add("immediate", name, "", [family_call(name, (0.0, 0.0, 1.0), None)])
            elif kind in ("TexCoord", "MultiTexCoord"):
                add("immediate", name, "", [family_call(name, coords, (1, 2, 0, 1))])
            elif kind == "Index":
                add("immediate", name, "", [family_call(name, (1.0,), (1,))])
            elif kind == "RasterPos":
                add("immediate", name, "", [family_call(name, (cx, cy, 0.0, 1.0), (cx, cy, 0, 1))], setup=self.ortho)
            elif kind == "Vertex":
                # 300 times the same vertex: triangles without area, so the time is the call's
                add("immediate", name, "300 in glBegin(GL_TRIANGLES), no area",
                    [("glBegin", GL.TRIANGLES), Loop(300, [family_call(name, (cx + 0.5, cy + 0.5, 0.0, 1.0), (cx, cy, 0, 1))]), ("glEnd",)],
                    per=300, unit="vertex", setup=self.scene, finish=True)
            elif kind == "Rect":
                add("immediate", name, "16 by 16 pixels", [family_call(name, (cx, cy, cx + 16, cy + 16), (cx, cy, cx + 16, cy + 16))],
                    setup=self.scene, finish=True, check=self.tri_px, expect="drawn")
        add("immediate", "glEdgeFlag", "", [("glEdgeFlag", False), ("glEdgeFlag", True)], per=2)
        add("immediate", "glEdgeFlagv", "", [("glEdgeFlagv", b"\x00\0\0\0"), ("glEdgeFlagv", b"\x01\0\0\0")], per=2)
        for prim in PRIMS:
            add("immediate", "glBegin", "GL_%s, and glEnd, empty" % prim, [("glBegin", getattr(GL, prim)), ("glEnd",)], per=2,
                covers=["glEnd"])

        def draw(mode, n, colour=True, lit=False, tex=False, tex2=False):
            per = []
            if colour:
                per.append(("glColor4ubv", P(12)))
            if lit:
                per.append(("glNormal3fv", P(16)))
            if tex2:
                per += [("glMultiTexCoord2fvARB", GL.TEXTURE0, P(28)), ("glMultiTexCoord2fvARB", GL.TEXTURE1, P(28))]
            elif tex:
                per.append(("glTexCoord2fv", P(28)))
            per.append(("glVertex3fv", P(0)))
            return [("glBegin", mode), Loop(n, per, ptr=(vb, STRIDE)), ("glEnd",)]

        def px(prim):
            return self.point_px if prim == "POINTS" else self.line_px if prim.startswith("LINE") else self.tri_px
        for prim in PRIMS:
            add("immediate", "draw:immediate", "GL_%s, 100 vertices" % prim, draw(getattr(GL, prim), 100), per=100, unit="vertex",
                setup=self.scene, finish=True, check=px(prim), expect=None if prim == "QUAD_STRIP" else "drawn")
        for n in (1, 3, 4, 10000):
            add("immediate", "draw:immediate", "GL_TRIANGLES, %d vert%s" % (n, "ices" if n > 1 else "ex"), draw(GL.TRIANGLES, n), per=n,
                unit="vertex", setup=self.scene, finish=True, check=self.tri_px if n >= 3 else None, expect="drawn" if n >= 3 else None)
        lit = [("glEnable", GL.LIGHTING), ("glEnable", GL.LIGHT0)]
        states = [("position only", dict(colour=False), []), ("lit", dict(lit=True), lit), ("textured", dict(tex=True), self.texture()),
                  ("lit and textured", dict(lit=True, tex=True), lit + self.texture()),
                  ("two texture units", dict(tex2=True), self.two_units())]
        for n in (100, 10000):
            for what, kw, setup in states:
                add("immediate", "draw:immediate", "GL_TRIANGLES, %d vertices, %s" % (n, what), draw(GL.TRIANGLES, n, **kw), per=n,
                    unit="vertex", setup=self.scene + setup, finish=True, check=self.tri_px, expect="drawn")

    def array_setup(self, colour=True, lit=False, tex=False, tex2=False, tight=False):
        vb = Big("vb")
        out = [("glEnableClientState", GL.VERTEX_ARRAY),
               ("glVertexPointer", 3, GL.FLOAT, 0, Big("pos")) if tight else ("glVertexPointer", 3, GL.FLOAT, STRIDE, vb)]
        if colour:
            out += [("glEnableClientState", GL.COLOR_ARRAY), ("glColorPointer", 4, GL.UNSIGNED_BYTE, STRIDE, vb + 12)]
        if lit:
            out += [("glEnableClientState", GL.NORMAL_ARRAY), ("glNormalPointer", GL.FLOAT, STRIDE, vb + 16),
                    ("glEnable", GL.LIGHTING), ("glEnable", GL.LIGHT0)]
        if tex or tex2:
            out += [("glEnableClientState", GL.TEXTURE_COORD_ARRAY), ("glTexCoordPointer", 2, GL.FLOAT, STRIDE, vb + 28)]
        if tex2:
            out += [("glClientActiveTextureARB", GL.TEXTURE1), ("glEnableClientState", GL.TEXTURE_COORD_ARRAY),
                    ("glTexCoordPointer", 2, GL.FLOAT, STRIDE, vb + 28), ("glClientActiveTextureARB", GL.TEXTURE0)]
            out += self.two_units()
        elif tex:
            out += self.texture()
        return self.scene + out

    def arrays(self):
        add, alt = self.add, self.alt
        vb = Big("vb")
        states = [("position only", dict(colour=False)), ("position, tightly packed", dict(colour=False, tight=True)),
                  ("colour", {}), ("lit", dict(lit=True)), ("textured", dict(tex=True)), ("lit and textured", dict(lit=True, tex=True)),
                  ("two texture units", dict(tex2=True))]
        drawn = dict(unit="vertex", finish=True, check=self.tri_px, expect="drawn")
        for n in (99, 9999):
            for what, kw in states:
                add("arrays", "glDrawArrays", "GL_TRIANGLES, %d vertices, %s" % (n, what), [("glDrawArrays", GL.TRIANGLES, 0, n)],
                    per=n, setup=self.array_setup(**kw), **drawn)
        for prim in PRIMS:
            if prim != "TRIANGLES":
                add("arrays", "glDrawArrays", "GL_%s, 100 vertices, colour" % prim, [("glDrawArrays", getattr(GL, prim), 0, 100)],
                    per=100, unit="vertex", finish=True, setup=self.array_setup(),
                    check=self.point_px if prim == "POINTS" else self.line_px if prim.startswith("LINE") else self.tri_px,
                    expect=None if prim == "QUAD_STRIP" else "drawn")     # the fourth vertex is far off: the quad is not convex
        add("arrays", "glDrawArrays", "GL_TRIANGLES, 3 vertices, colour", [("glDrawArrays", GL.TRIANGLES, 0, 3)], per=3,
            setup=self.array_setup(), **drawn)
        types = [("GL_UNSIGNED_BYTE", GL.UNSIGNED_BYTE, "idx8"), ("GL_UNSIGNED_SHORT", GL.UNSIGNED_SHORT, "idx16"),
                 ("GL_UNSIGNED_INT", GL.UNSIGNED_INT, "idx32")]
        for n in (99, 9999):
            for tname, typ, blob in types:
                add("arrays", "glDrawElements", "GL_TRIANGLES, %d indices, %s, colour" % (n, tname),
                    [("glDrawElements", GL.TRIANGLES, n, typ, Big(blob))], per=n, setup=self.array_setup(), **drawn)
            for what, kw in states[3:]:
                add("arrays", "glDrawElements", "GL_TRIANGLES, %d indices, GL_UNSIGNED_SHORT, %s" % (n, what),
                    [("glDrawElements", GL.TRIANGLES, n, GL.UNSIGNED_SHORT, Big("idx16"))], per=n, setup=self.array_setup(**kw), **drawn)
            add("arrays", "glDrawRangeElements", "GL_TRIANGLES, %d indices, GL_UNSIGNED_SHORT, colour" % n,
                [("glDrawRangeElements", GL.TRIANGLES, 0, n - 1, n, GL.UNSIGNED_SHORT, Big("idx16"))], per=n, setup=self.array_setup(), **drawn)
            add("arrays", "glDrawRangeElements", "GL_TRIANGLES, %d indices, GL_UNSIGNED_INT, two texture units" % n,
                [("glDrawRangeElements", GL.TRIANGLES, 0, n - 1, n, GL.UNSIGNED_INT, Big("idx32"))], per=n,
                setup=self.array_setup(tex2=True), **drawn)
            add("arrays", "glDrawRangeElementsEXT", "GL_TRIANGLES, %d indices, GL_UNSIGNED_SHORT, colour" % n,
                [("glDrawRangeElementsEXT", GL.TRIANGLES, 0, n - 1, n, GL.UNSIGNED_SHORT, Big("idx16"))], per=n, setup=self.array_setup(),
                **drawn)
        add("arrays", "glDrawElements", "GL_TRIANGLES, 3 indices, GL_UNSIGNED_SHORT, colour",
            [("glDrawElements", GL.TRIANGLES, 3, GL.UNSIGNED_SHORT, Big("idx16"))], per=3, setup=self.array_setup(), **drawn)
        add("arrays", "glArrayElement", "99 in glBegin(GL_TRIANGLES), colour",
            [("glBegin", GL.TRIANGLES), Loop(99, [("glArrayElement", I())]), ("glEnd",)], per=99, unit="vertex",
            setup=self.array_setup(), finish=True)
        add("arrays", "glLockArraysEXT", "100 vertices, and unlock", [("glLockArraysEXT", 0, 100), ("glUnlockArraysEXT",)], per=2,
            setup=self.array_setup(), covers=["glUnlockArraysEXT"])
        for what, kw in (("colour", {}), ("two texture units", dict(tex2=True))):
            ten = Loop(10, [("glDrawElements", GL.TRIANGLES, 999, GL.UNSIGNED_SHORT, Big("idx16"))])
            add("arrays", "draw:locked", "lock 9999, 10 glDrawElements of 999, unlock, " + what,
                [("glLockArraysEXT", 0, 9999), ten, ("glUnlockArraysEXT",)], per=9990, setup=self.array_setup(**kw), **drawn)
            add("arrays", "draw:locked", "the same without the lock, " + what, [ten], per=9990, setup=self.array_setup(**kw), **drawn)
        for i, name in enumerate(INTERLEAVED):
            add("arrays", "glInterleavedArrays", "GL_" + name, [("glInterleavedArrays", 0x2a20 + i, 0, Big("il_" + name))])
            add("arrays", "glInterleavedArrays", "GL_%s, then glDrawArrays of 99" % name, [("glDrawArrays", GL.TRIANGLES, 0, 99)],
                per=99, setup=self.scene + [("glInterleavedArrays", 0x2a20 + i, 0, Big("il_" + name))], **drawn)
        alt("arrays", "glVertexPointer", "", (3, GL.FLOAT, STRIDE, vb), (3, GL.FLOAT, 0, Big("pos")))
        alt("arrays", "glColorPointer", "", (4, GL.UNSIGNED_BYTE, STRIDE, vb + 12), (4, GL.UNSIGNED_BYTE, 0, vb))
        alt("arrays", "glNormalPointer", "", (GL.FLOAT, STRIDE, vb + 16), (GL.FLOAT, 0, vb))
        alt("arrays", "glTexCoordPointer", "", (2, GL.FLOAT, STRIDE, vb + 28), (2, GL.FLOAT, 0, vb))
        alt("arrays", "glIndexPointer", "", (GL.SHORT, 0, vb), (GL.INT, 0, vb))
        alt("arrays", "glEdgeFlagPointer", "", (0, vb), (4, vb))
        alt("arrays", "glSecondaryColorPointerEXT", "", (3, GL.UNSIGNED_BYTE, STRIDE, vb + 12), (3, GL.FLOAT, 0, vb))
        for arr in ("VERTEX_ARRAY", "COLOR_ARRAY", "TEXTURE_COORD_ARRAY"):
            add("arrays", "glEnableClientState", "GL_%s, and disable" % arr,
                [("glEnableClientState", getattr(GL, arr)), ("glDisableClientState", getattr(GL, arr))], per=2, covers=["glDisableClientState"])

    def lists(self):
        add, alt = self.add, self.alt
        vb = Big("vb")
        gone = [("glDeleteLists", 1, 1)]
        add("lists", "glGenLists", "1, and glDeleteLists", [("glGenLists", 1), St(0), ("glDeleteLists", Ld(0), 1)], per=2,
            covers=["glDeleteLists"])
        add("lists", "glGenLists", "100, and glDeleteLists", [("glGenLists", 100), St(0), ("glDeleteLists", Ld(0), 100)], per=2)
        add("lists", "glNewList", "GL_COMPILE, and glEndList, empty", [("glNewList", 1, GL.COMPILE), ("glEndList",)], per=2,
            covers=["glEndList"], after=gone)

        def vertices(n):
            return [("glBegin", GL.TRIANGLES), Loop(n, [("glColor4ubv", P(12)), ("glVertex3fv", P(0))], ptr=(vb, STRIDE)), ("glEnd",)]
        for n in (10, 999):
            add("lists", "glNewList", "GL_COMPILE, %d commands" % (2 * n + 2), [("glNewList", 1, GL.COMPILE)] + vertices(n) + [("glEndList",)],
                per=2 * n + 2, unit="command", after=gone)
        add("lists", "glNewList", "GL_COMPILE_AND_EXECUTE, 2000 commands",
            [("glNewList", 1, GL.COMPILE_AND_EXECUTE)] + vertices(999) + [("glEndList",)], per=2000, unit="command", setup=self.scene,
            after=gone, finish=True, check=self.tri_px, expect="drawn")
        add("lists", "glCallList", "an empty list", [("glCallList", 1)], setup=[("glNewList", 1, GL.COMPILE), ("glEndList",)], after=gone)
        add("lists", "glCallList", "a list of one glColor3f", [("glCallList", 1)],
            setup=[("glNewList", 1, GL.COMPILE), ("glColor3f", 1.0, 0.75, 0.25), ("glEndList",)], after=gone)
        add("lists", "glCallList", "a list of 999 vertices", [("glCallList", 1)], per=999, unit="vertex",
            setup=self.scene + [("glNewList", 1, GL.COMPILE)] + vertices(999) + [("glEndList",)], after=gone, finish=True,
            check=self.tri_px, expect="drawn")
        nest = [("glNewList", 1, GL.COMPILE), ("glColor3f", 1.0, 0.75, 0.25), ("glEndList",)]
        for i in range(2, 9):
            nest += [("glNewList", i, GL.COMPILE), ("glCallList", i - 1), ("glEndList",)]
        add("lists", "glCallList", "8 lists deep", [("glCallList", 8)], setup=nest, after=[("glDeleteLists", 1, 8)])
        hundred = [Loop(100, [("glNewList", I(), GL.COMPILE), ("glColor3f", 1.0, 0.75, 0.25), ("glEndList",)])]
        packs = [("GL_BYTE", GL.BYTE, ">100b"), ("GL_UNSIGNED_BYTE", GL.UNSIGNED_BYTE, ">100B"), ("GL_SHORT", GL.SHORT, ">100h"),
                 ("GL_UNSIGNED_SHORT", GL.UNSIGNED_SHORT, ">100H"), ("GL_INT", GL.INT, ">100i"), ("GL_UNSIGNED_INT", GL.UNSIGNED_INT, ">100I"),
                 ("GL_FLOAT", GL.FLOAT, ">100f")]
        for tname, typ, fmt in packs:
            add("lists", "glCallLists", "100 lists of one glColor3f, " + tname,
                [("glCallLists", 100, typ, struct.pack(fmt, *range(1, 101)))], per=100, unit="list", setup=hundred,
                after=[("glDeleteLists", 1, 100)])
        for n, typ in ((2, GL.B2), (3, GL.B3), (4, GL.B4)):
            add("lists", "glCallLists", "100 lists of one glColor3f, GL_%d_BYTES" % n,
                [("glCallLists", 100, typ, b"".join(i.to_bytes(n, "big") for i in range(1, 101)))], per=100, unit="list",
                setup=hundred, after=[("glDeleteLists", 1, 100)])
        text = bytes(1 + i % 96 for i in range(64))
        quads = [Loop(96, [("glNewList", I(), GL.COMPILE), ("glBegin", GL.QUADS), ("glVertex2i", 0, 0), ("glVertex2i", 7, 0),
                           ("glVertex2i", 7, 11), ("glVertex2i", 0, 11), ("glEnd",), ("glTranslatef", 8.0, 0.0, 0.0), ("glEndList",)])]
        add("lists", "draw:text", "64 characters, a quad and a glTranslatef each", [("glLoadIdentity",), ("glCallLists", 64, GL.UNSIGNED_BYTE, text)],
            per=64, unit="character", setup=self.scene + quads, after=[("glDeleteLists", 1, 96)], finish=True, check=Pixel(4, 4),
            expect="drawn")
        glyphs = [Loop(96, [("glNewList", I(), GL.COMPILE), ("glBitmap", 8, 12, 0.0, 0.0, 8.0, 0.0, b"\xff" * 48), ("glEndList",)])]
        add("lists", "draw:text", "64 characters, a glBitmap of 8 by 12 each", [("glRasterPos2i", 0, self.cy), ("glCallLists", 64, GL.UNSIGNED_BYTE, text)],
            per=64, unit="character", setup=self.scene + glyphs, after=[("glDeleteLists", 1, 96)], finish=True, check=Pixel(4, self.cy + 4),
            expect="drawn")
        alt("lists", "glListBase", "", (1000,), (0,))

    def textures(self):
        add = self.add
        T2 = GL.TEXTURE_2D
        show = [("glEnable", T2)] + self.quad
        shown = dict(check=self.point_px, expect=(192, 192, 192), finish=True)

        def seen(fmt, typ):
            return dict(check=self.point_px, expect=colour_of(fmt, typ), finish=True)
        named = [("glBindTexture", T2, 1), ("glTexParameteri", T2, GL.TEXTURE_MIN_FILTER, GL.NEAREST),
                 ("glTexParameteri", T2, GL.TEXTURE_MAG_FILTER, GL.NEAREST)]
        formats = [("GL_RGBA", GL.RGBA, "GL_UNSIGNED_BYTE", GL.UNSIGNED_BYTE, 4, GL.RGBA), ("GL_BGRA", GL.BGRA, "GL_UNSIGNED_BYTE", GL.UNSIGNED_BYTE, 4, GL.RGBA),
                   ("GL_RGB", GL.RGB, "GL_UNSIGNED_BYTE", GL.UNSIGNED_BYTE, 3, GL.RGB), ("GL_BGR", GL.BGR, "GL_UNSIGNED_BYTE", GL.UNSIGNED_BYTE, 3, GL.RGB),
                   ("GL_LUMINANCE", GL.LUMINANCE, "GL_UNSIGNED_BYTE", GL.UNSIGNED_BYTE, 1, GL.LUMINANCE),
                   ("GL_ALPHA", GL.ALPHA, "GL_UNSIGNED_BYTE", GL.UNSIGNED_BYTE, 1, GL.ALPHA),
                   ("GL_LUMINANCE_ALPHA", GL.LUMINANCE_ALPHA, "GL_UNSIGNED_BYTE", GL.UNSIGNED_BYTE, 2, GL.LUMINANCE_ALPHA),
                   ("GL_RGBA", GL.RGBA, "GL_UNSIGNED_SHORT_4_4_4_4", GL.UNSIGNED_SHORT_4_4_4_4, 2, GL.RGBA),
                   ("GL_RGBA", GL.RGBA, "GL_UNSIGNED_SHORT_5_5_5_1", GL.UNSIGNED_SHORT_5_5_5_1, 2, GL.RGBA),
                   ("GL_RGB", GL.RGB, "GL_UNSIGNED_SHORT_5_6_5", GL.UNSIGNED_SHORT_5_6_5, 2, GL.RGB),
                   ("GL_BGRA", GL.BGRA, "GL_UNSIGNED_INT_8_8_8_8_REV", GL.UNSIGNED_INT_8_8_8_8_REV, 4, GL.RGBA),
                   ("GL_BGRA", GL.BGRA, "GL_UNSIGNED_SHORT_1_5_5_5_REV", GL.UNSIGNED_SHORT_1_5_5_5_REV, 2, GL.RGBA),
                   ("GL_RGBA", GL.RGBA, "GL_FLOAT", GL.FLOAT, 16, GL.RGBA), ("GL_RGB", GL.RGB, "GL_FLOAT", GL.FLOAT, 12, GL.RGB),
                   ("GL_RGBA", GL.RGBA, "GL_UNSIGNED_SHORT", GL.UNSIGNED_SHORT, 8, GL.RGBA)]
        self.formats = formats

        def src(typ):
            return H("srcf") if typ == GL.FLOAT else H("src")
        for size in (16, 64, 256, 1024):
            add("texture", "glTexImage2D", "%d by %d, GL_RGBA, GL_UNSIGNED_BYTE" % (size, size),
                [("glTexImage2D", T2, 0, GL.RGBA, size, size, 0, GL.RGBA, GL.UNSIGNED_BYTE, H("src"))], per=size * size * 4, unit="byte",
                setup=self.clear + named, after=show, **shown)
            add("texture", "glTexSubImage2D", "%d by %d, GL_RGBA, GL_UNSIGNED_BYTE" % (size, size),
                [("glTexSubImage2D", T2, 0, 0, 0, size, size, GL.RGBA, GL.UNSIGNED_BYTE, H("src"))], per=size * size * 4, unit="byte",
                setup=self.clear + self.texture(size), after=show, **shown)
        for fname, fmt, tname, typ, bpp, internal in formats[1:]:
            add("texture", "glTexImage2D", "256 by 256, %s, %s" % (fname, tname),
                [("glTexImage2D", T2, 0, internal, 256, 256, 0, fmt, typ, src(typ))], per=256 * 256 * bpp, unit="byte",
                setup=self.clear + named, after=show, **seen(fmt, typ))
        for fname, fmt, tname, typ, bpp, internal in (formats[1], formats[2], formats[9], formats[10], formats[12]):
            add("texture", "glTexSubImage2D", "256 by 256, %s, %s" % (fname, tname),
                [("glTexSubImage2D", T2, 0, 0, 0, 256, 256, fmt, typ, src(typ))], per=256 * 256 * bpp, unit="byte",
                setup=self.clear + self.texture(256), after=show, **seen(fmt, typ))
        add("texture", "glTexSubImage2D", "64 by 64 of 256 by 256, GL_RGBA, GL_UNSIGNED_BYTE",
            [("glTexSubImage2D", T2, 0, 96, 96, 64, 64, GL.RGBA, GL.UNSIGNED_BYTE, H("src"))], per=64 * 64 * 4, unit="byte",
            setup=self.clear + self.texture(256), after=show, **shown)
        for size in (256, 1024):
            add("texture", "glTexImage2D", "%d by %d, then a triangle with it" % (size, size),
                [("glTexImage2D", T2, 0, GL.RGBA, size, size, 0, GL.RGBA, GL.UNSIGNED_BYTE, H("src"))] + self.triangle, per=size * size * 4,
                unit="byte", setup=self.scene + self.texture(size), check=self.tri_px, expect="drawn", finish=True)
        add("texture", "glTexSubImage2D", "256 by 256, then a triangle with it",
            [("glTexSubImage2D", T2, 0, 0, 0, 256, 256, GL.RGBA, GL.UNSIGNED_BYTE, H("src"))] + self.triangle, per=256 * 256 * 4,
            unit="byte", setup=self.scene + self.texture(256), check=self.tri_px, expect="drawn", finish=True)
        chain = [("glTexImage2D", T2, level, GL.RGBA, 256 >> level, 256 >> level, 0, GL.RGBA, GL.UNSIGNED_BYTE, H("src")) for level in range(9)]
        add("texture", "glTexImage2D", "256 by 256 and its 8 smaller levels", chain, per=sum((256 >> i) ** 2 * 4 for i in range(9)),
            unit="byte", setup=self.clear + [("glBindTexture", T2, 1), ("glTexParameteri", T2, GL.TEXTURE_MIN_FILTER, GL.LINEAR_MIPMAP_LINEAR)],
            after=show, **shown)
        for size in (16, 64, 256):
            add("texture", "glCopyTexImage2D", "%d by %d, GL_RGBA" % (size, size), [("glCopyTexImage2D", T2, 0, GL.RGBA, 0, 0, size, size, 0)],
                per=size * size, unit="pixel", setup=self.clear + named, finish=True)
            add("texture", "glCopyTexSubImage2D", "%d by %d" % (size, size), [("glCopyTexSubImage2D", T2, 0, 0, 0, 0, 0, size, size)],
                per=size * size, unit="pixel", setup=self.clear + self.texture(size), finish=True)
        T1 = GL.TEXTURE_1D
        one = [("glBindTexture", T1, 3), ("glTexParameteri", T1, GL.TEXTURE_MIN_FILTER, GL.NEAREST)]
        made = one + [("glTexImage1D", T1, 0, GL.RGBA, 256, 0, GL.RGBA, GL.UNSIGNED_BYTE, H("src"))]
        for size in (256, 1024):
            add("texture", "glTexImage1D", "%d, GL_RGBA, GL_UNSIGNED_BYTE" % size,
                [("glTexImage1D", T1, 0, GL.RGBA, size, 0, GL.RGBA, GL.UNSIGNED_BYTE, H("src"))], per=size * 4, unit="byte", setup=one)
        add("texture", "glTexSubImage1D", "256, GL_RGBA, GL_UNSIGNED_BYTE", [("glTexSubImage1D", T1, 0, 0, 256, GL.RGBA, GL.UNSIGNED_BYTE, H("src"))],
            per=256 * 4, unit="byte", setup=made)
        add("texture", "glCopyTexImage1D", "256, GL_RGBA", [("glCopyTexImage1D", T1, 0, GL.RGBA, 0, 0, 256, 0)], per=256, unit="pixel", setup=one)
        add("texture", "glCopyTexSubImage1D", "256", [("glCopyTexSubImage1D", T1, 0, 0, 0, 0, 256)], per=256, unit="pixel", setup=made)
        T3 = GL.TEXTURE_3D
        three = [("glBindTexture", T3, 4), ("glTexImage3D", T3, 0, GL.RGBA, 16, 16, 16, 0, GL.RGBA, GL.UNSIGNED_BYTE, H("src"))]
        gone3 = [("glBindTexture", T3, 0)]
        add("texture", "glTexImage3D", "16 cubed, GL_RGBA, GL_UNSIGNED_BYTE", three[1:], per=16 ** 3 * 4, unit="byte", setup=three[:1], after=gone3)
        add("texture", "glTexSubImage3D", "16 cubed, GL_RGBA, GL_UNSIGNED_BYTE",
            [("glTexSubImage3D", T3, 0, 0, 0, 0, 16, 16, 16, GL.RGBA, GL.UNSIGNED_BYTE, H("src"))], per=16 ** 3 * 4, unit="byte", setup=three, after=gone3)
        add("texture", "glCopyTexSubImage3D", "16 by 16", [("glCopyTexSubImage3D", T3, 0, 0, 0, 0, 0, 0, 16, 16)], per=256, unit="pixel",
            setup=three, after=gone3)
        # The same three under the names of GL_EXT_texture3D
        add("texture", "glTexImage3DEXT", "16 cubed, GL_RGBA, GL_UNSIGNED_BYTE",
            [("glTexImage3DEXT", T3, 0, GL.RGBA, 16, 16, 16, 0, GL.RGBA, GL.UNSIGNED_BYTE, H("src"))], per=16 ** 3 * 4, unit="byte",
            setup=three[:1], after=gone3)
        add("texture", "glTexSubImage3DEXT", "16 cubed, GL_RGBA, GL_UNSIGNED_BYTE",
            [("glTexSubImage3DEXT", T3, 0, 0, 0, 0, 16, 16, 16, GL.RGBA, GL.UNSIGNED_BYTE, H("src"))], per=16 ** 3 * 4, unit="byte",
            setup=three, after=gone3)
        add("texture", "glCopyTexSubImage3DEXT", "16 by 16", [("glCopyTexSubImage3DEXT", T3, 0, 0, 0, 0, 0, 0, 16, 16)], per=256,
            unit="pixel", setup=three, after=gone3)
        for size in (16, 64, 256, 1024):
            add("texture", "glGetTexImage", "%d by %d, GL_RGBA, GL_UNSIGNED_BYTE" % (size, size),
                [("glGetTexImage", T2, 0, GL.RGBA, GL.UNSIGNED_BYTE, H("dst"))], per=size * size * 4, unit="byte",
                setup=self.texture(size) + [Tile(H("dst"), 16, b"\xee" * 4)], check=Word(H("dst")), expect="written")
        for fname, fmt, tname, typ, bpp, internal in (formats[1], formats[2], formats[4], formats[9], formats[12]):
            add("texture", "glGetTexImage", "256 by 256, %s, %s" % (fname, tname), [("glGetTexImage", T2, 0, fmt, typ, H("dst"))],
                per=256 * 256 * bpp, unit="byte", setup=self.texture(256) + [Tile(H("dst"), 16, b"\xee" * 4)], check=Word(H("dst")),
                expect="written")
        # Binding: N small textures, each bound in turn; then the same with a triangle drawn with each
        self.blobs["names"] = u32(*range(1, 1025))
        for n in (2, 64, 1024):
            make = [("glEnable", T2), Loop(n, [("glBindTexture", T2, I()), ("glTexImage2D", T2, 0, GL.RGBA, 8, 8, 0, GL.RGBA, GL.UNSIGNED_BYTE, H("src")),
                                             ("glTexParameteri", T2, GL.TEXTURE_MIN_FILTER, GL.NEAREST)])]
            gone = [("glBindTexture", T2, 0), ("glDeleteTextures", n, Big("names"))]
            add("texture", "glBindTexture", "each of %d textures in turn" % n, [Loop(n, [("glBindTexture", T2, I())])], per=n, setup=make,
                after=gone)
            add("texture", "glBindTexture", "each of %d textures in turn, and a triangle with it" % n,
                [Loop(n, [("glBindTexture", T2, I())] + self.triangle)], per=n, unit="object", setup=self.scene + make, after=gone,
                finish=True, check=self.tri_px, expect="drawn")
        add("texture", "glBindTexture", "the texture bound already", [("glBindTexture", T2, 1)], setup=self.texture(16))
        for n in (1, 64):
            add("texture", "glGenTextures", "%d, and glDeleteTextures" % n, [("glGenTextures", n, H("scratch")), ("glDeleteTextures", n, H("scratch"))],
                per=2, covers=["glDeleteTextures"])
        add("texture", "glDeleteTextures", "a texture of 64 by 64, made and deleted",
            [("glBindTexture", T2, 5), ("glTexImage2D", T2, 0, GL.RGBA, 64, 64, 0, GL.RGBA, GL.UNSIGNED_BYTE, H("src")),
             ("glDeleteTextures", 1, u32(5))], unit="texture")
        many = [Loop(64, [("glBindTexture", T2, I()), ("glTexImage2D", T2, 0, GL.RGBA, 8, 8, 0, GL.RGBA, GL.UNSIGNED_BYTE, H("src"))])]
        names = u32(*range(1, 65))
        add("texture", "glAreTexturesResident", "64 textures", [("glAreTexturesResident", 64, names, H("scratch"))], setup=many,
            after=[("glDeleteTextures", 64, names)])
        add("texture", "glPrioritizeTextures", "64 textures", [("glPrioritizeTextures", 64, names, f32(*[0.5] * 64))], setup=many,
            after=[("glDeleteTextures", 64, names)])
        C = GL.COMPRESSED_RGBA_S3TC_DXT1
        add("texture", "glCompressedTexImage1DARB", "64, S3TC DXT1", [("glCompressedTexImage1DARB", T1, 0, C, 64, 0, 128, H("src"))], setup=one)
        add("texture", "glCompressedTexImage2DARB", "64 by 64, S3TC DXT1", [("glCompressedTexImage2DARB", T2, 0, C, 64, 64, 0, 2048, H("src"))],
            setup=named)
        add("texture", "glCompressedTexImage3DARB", "16 cubed, S3TC DXT1", [("glCompressedTexImage3DARB", T3, 0, C, 16, 16, 16, 0, 2048, H("src"))],
            setup=three[:1], after=gone3)
        add("texture", "glCompressedTexSubImage1DARB", "64, S3TC DXT1", [("glCompressedTexSubImage1DARB", T1, 0, 0, 64, C, 128, H("src"))], setup=made)
        add("texture", "glCompressedTexSubImage2DARB", "64 by 64, S3TC DXT1",
            [("glCompressedTexSubImage2DARB", T2, 0, 0, 0, 64, 64, C, 2048, H("src"))], setup=self.texture(64))
        add("texture", "glCompressedTexSubImage3DARB", "16 cubed, S3TC DXT1",
            [("glCompressedTexSubImage3DARB", T3, 0, 0, 0, 0, 16, 16, 16, C, 2048, H("src"))], setup=three, after=gone3)
        add("texture", "glGetCompressedTexImageARB", "of a texture that is not compressed", [("glGetCompressedTexImageARB", T2, 0, H("dst"))],
            setup=self.texture(64))

    def pixels(self):
        add = self.add
        W, Hh, cx, cy = self.w, self.h, self.cx, self.cy
        at0 = self.scene + [("glRasterPos2i", 0, 0)]
        sizes = [(16, 16), (64, 64), (256, 256), (W, Hh)]
        fmts = [self.formats[i] for i in (1, 2, 4, 9, 10, 12)]

        def src(typ):
            return H("srcf") if typ == GL.FLOAT else H("src")
        mark = [Tile(H("dst"), 16, b"\xee" * 4)]
        for w, h in sizes:
            add("pixels", "glDrawPixels", "%d by %d, GL_RGBA, GL_UNSIGNED_BYTE" % (w, h), [("glDrawPixels", w, h, GL.RGBA, GL.UNSIGNED_BYTE, H("src"))],
                per=w * h, unit="pixel", setup=at0, finish=True, check=Pixel(4, 4), expect="drawn")
            add("pixels", "glReadPixels", "%d by %d, GL_RGBA, GL_UNSIGNED_BYTE" % (w, h), [("glReadPixels", 0, 0, w, h, GL.RGBA, GL.UNSIGNED_BYTE, H("dst"))],
                per=w * h, unit="pixel", setup=self.scene + mark, check=Word(H("dst")), expect="written")
        add("pixels", "glReadPixels", "1 by 1, after a triangle", self.triangle + [("glReadPixels", cx, cy, 1, 1, GL.RGBA, GL.UNSIGNED_BYTE, H("dst"))],
            unit="frame", setup=self.scene + mark, check=Word(H("dst")), expect="written")
        add("pixels", "glReadPixels", "%d by %d, after a triangle" % (W, Hh),
            self.triangle + [("glReadPixels", 0, 0, W, Hh, GL.RGBA, GL.UNSIGNED_BYTE, H("dst"))], per=W * Hh, unit="pixel", setup=self.scene + mark,
            check=Word(H("dst")), expect="written")
        for fname, fmt, tname, typ, bpp, internal in fmts:
            add("pixels", "glDrawPixels", "256 by 256, %s, %s" % (fname, tname), [("glDrawPixels", 256, 256, fmt, typ, src(typ))], per=65536,
                unit="pixel", setup=at0, finish=True, check=Pixel(4, 4), expect=colour_of(fmt, typ))
            add("pixels", "glReadPixels", "256 by 256, %s, %s" % (fname, tname), [("glReadPixels", 0, 0, 256, 256, fmt, typ, H("dst"))], per=65536,
                unit="pixel", setup=self.scene + mark, check=Word(H("dst")), expect="written")
        for what, fmt, typ in (("GL_DEPTH_COMPONENT, GL_FLOAT", GL.DEPTH_COMPONENT, GL.FLOAT), ("GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT", GL.DEPTH_COMPONENT, GL.UNSIGNED_SHORT),
                               ("GL_STENCIL_INDEX, GL_UNSIGNED_BYTE", GL.STENCIL_INDEX, GL.UNSIGNED_BYTE)):
            add("pixels", "glDrawPixels", "256 by 256, " + what, [("glDrawPixels", 256, 256, fmt, typ, src(typ))], per=65536, unit="pixel",
                setup=at0 + [("glEnable", GL.DEPTH_TEST), ("glDepthFunc", GL.ALWAYS)], finish=True)
            add("pixels", "glReadPixels", "256 by 256, " + what, [("glReadPixels", 0, 0, 256, 256, fmt, typ, H("dst"))], per=65536, unit="pixel",
                setup=self.scene + mark, check=Word(H("dst")), expect="written")
        draw = [("glDrawPixels", 256, 256, GL.RGBA, GL.UNSIGNED_BYTE, H("src"))]
        add("pixels", "glPixelTransferf", "glDrawPixels of 256 by 256 with GL_RED_SCALE 0.5", draw, per=65536, unit="pixel",
            setup=at0 + [("glPixelTransferf", GL.RED_SCALE, 0.5)], finish=True, check=Pixel(4, 4), expect="drawn")
        add("pixels", "glPixelTransferi", "glDrawPixels of 256 by 256 with GL_MAP_COLOR", draw, per=65536, unit="pixel",
            setup=at0 + [("glPixelTransferi", GL.MAP_COLOR, 1)], finish=True, check=Pixel(4, 4), expect="drawn")
        add("pixels", "glPixelZoom", "glDrawPixels of 128 by 128 at 2 by 2", [("glDrawPixels", 128, 128, GL.RGBA, GL.UNSIGNED_BYTE, H("src"))],
            per=65536, unit="pixel", setup=at0 + [("glPixelZoom", 2.0, 2.0)], finish=True, check=Pixel(200, 200), expect="drawn")
        add("pixels", "glPixelZoom", "glDrawPixels of 256 by 256 at 1 by -1", draw, per=65536, unit="pixel",
            setup=self.scene + [("glRasterPos2i", 0, 256), ("glPixelZoom", 1.0, -1.0)], finish=True, check=Pixel(4, 4), expect="drawn")
        add("pixels", "glPixelStorei", "glDrawPixels of 256 by 256 with GL_UNPACK_ROW_LENGTH 300 and GL_UNPACK_SWAP_BYTES", draw, per=65536,
            unit="pixel", setup=at0 + [("glPixelStorei", GL.UNPACK_ROW_LENGTH, 300), ("glPixelStorei", GL.UNPACK_SWAP_BYTES, 1)], finish=True,
            check=Pixel(4, 4), expect="drawn")
        for size in (64, 256):
            add("pixels", "glCopyPixels", "%d by %d, GL_COLOR" % (size, size), [("glCopyPixels", 0, 0, size, size, 0x1800)], per=size * size,
                unit="pixel", setup=at0 + draw + [("glRasterPos2i", W - 256, Hh - 256)], finish=True, check=Pixel(W - 252, Hh - 252), expect="drawn")
        add("pixels", "glCopyPixels", "256 by 256, GL_DEPTH", [("glCopyPixels", 0, 0, 256, 256, 0x1801)], per=65536, unit="pixel",
            setup=at0 + [("glRasterPos2i", W - 256, Hh - 256), ("glEnable", GL.DEPTH_TEST), ("glDepthFunc", GL.ALWAYS)], finish=True)
        centre = self.scene + [("glRasterPos2i", cx, cy)]
        for size in (8, 32, 256):
            add("pixels", "glBitmap", "%d by %d" % (size, size), [("glBitmap", size, size, 0.0, 0.0, 0.0, 0.0, H("src"))], per=size * size,
                unit="pixel", setup=centre, finish=True, check=Pixel(cx, cy + 2), expect="drawn")     # the first of each 8 bits is set
        add("pixels", "glBitmap", "0 by 0: moves the raster position only", [("glBitmap", 0, 0, 0.0, 0.0, 1.0, 0.0, H("src")),
                                                                              ("glBitmap", 0, 0, 0.0, 0.0, -1.0, 0.0, H("src"))], per=2, setup=centre)
        for what, op, v in (("GL_ACCUM", GL.ACCUM, 0.5), ("GL_LOAD", GL.LOAD, 1.0), ("GL_ADD", GL.ADD, 0.125), ("GL_MULT", GL.MULT, 0.75),
                            ("GL_RETURN", GL.RETURN, 1.0)):
            add("pixels", "glAccum", what, [("glAccum", op, v)], per=W * Hh, unit="pixel",
                setup=self.clear + [("glClearAccum", 0.5, 0.5, 0.5, 1.0), ("glClear", GL.ACCUM_BUFFER_BIT)], finish=True)

    def fill(self):
        add = self.add
        W, Hh = self.w, self.h
        T2 = GL.TEXTURE_2D

        def fill(variant, state, expect="drawn", name="draw:fill"):
            add("fill", name, variant, self.quad, per=W * Hh, unit="pixel", setup=self.clear + state, finish=True,
                check=self.point_px, expect=expect)
        en = lambda *caps: [("glEnable", c) for c in caps]          # noqa: E731
        half = ("glColor4f", 1.0, 0.75, 0.25, 0.5)
        fill("nothing switched on", [])
        fill("GL_FLAT", [("glShadeModel", GL.FLAT)])
        fill("no GL_DITHER", [("glDisable", GL.DITHER)])
        fill("GL_CULL_FACE", en(GL.CULL_FACE))
        for func in ("LESS", "LEQUAL", "ALWAYS", "NEVER"):
            fill("GL_DEPTH_TEST, GL_" + func, en(GL.DEPTH_TEST) + [("glDepthFunc", getattr(GL, func))], expect=None if func == "NEVER" else "drawn")
        fill("GL_DEPTH_TEST, GL_LEQUAL, no depth writes", en(GL.DEPTH_TEST) + [("glDepthFunc", GL.LEQUAL), ("glDepthMask", False)])
        blends = [("GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA", GL.SRC_ALPHA, GL.ONE_MINUS_SRC_ALPHA), ("GL_ONE, GL_ONE", GL.ONE, GL.ONE),
                  ("GL_DST_COLOR, GL_ZERO", GL.DST_COLOR, GL.ZERO), ("GL_ZERO, GL_SRC_COLOR", GL.ZERO, GL.SRC_COLOR),
                  ("GL_ONE_MINUS_DST_COLOR, GL_ONE_MINUS_SRC_COLOR", GL.ONE_MINUS_DST_COLOR, GL.ONE_MINUS_SRC_COLOR),
                  ("GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA", GL.DST_ALPHA, GL.ONE_MINUS_DST_ALPHA),
                  ("GL_SRC_ALPHA_SATURATE, GL_ONE", GL.SRC_ALPHA_SATURATE, GL.ONE), ("GL_ONE, GL_ZERO", GL.ONE, GL.ZERO),
                  ("GL_CONSTANT_COLOR, GL_ONE", GL.CONSTANT_COLOR, GL.ONE), ("GL_CONSTANT_ALPHA, GL_ONE", GL.CONSTANT_ALPHA, GL.ONE)]
        for what, s, d in blends:
            fill("GL_BLEND, " + what, en(GL.BLEND) + [half, ("glBlendFunc", s, d)] +
                 ([("glBlendColorEXT", 0.5, 0.5, 0.5, 0.5)] if "CONSTANT" in what else []), expect=None, name="glBlendFunc")
        for eq in ("FUNC_ADD", "FUNC_SUBTRACT", "FUNC_REVERSE_SUBTRACT", "MIN", "MAX"):
            fill("GL_BLEND, GL_ONE, GL_ONE, GL_" + eq, en(GL.BLEND) + [half, ("glBlendFunc", GL.ONE, GL.ONE), ("glBlendEquationEXT", getattr(GL, eq))],
                 expect=None, name="glBlendEquationEXT")
        fill("GL_ALPHA_TEST, GL_GREATER 0.25: all pass", en(GL.ALPHA_TEST) + [half, ("glAlphaFunc", GL.GREATER, 0.25)], name="glAlphaFunc")
        fill("GL_ALPHA_TEST, GL_GREATER 0.75: none pass", en(GL.ALPHA_TEST) + [half, ("glAlphaFunc", GL.GREATER, 0.75)], expect=None,
             name="glAlphaFunc")
        stencil = [("glClearStencil", 0), ("glClear", GL.STENCIL_BUFFER_BIT)] + en(GL.STENCIL_TEST)
        fill("GL_STENCIL_TEST, GL_ALWAYS, GL_REPLACE", stencil + [("glStencilFunc", GL.ALWAYS, 1, 0xff), ("glStencilOp", GL.KEEP, GL.KEEP, GL.REPLACE)],
             name="glStencilFunc")
        fill("GL_STENCIL_TEST, GL_EQUAL 0, GL_KEEP", stencil + [("glStencilFunc", GL.EQUAL, 0, 0xff)], name="glStencilFunc")
        fill("GL_STENCIL_TEST, GL_ALWAYS, GL_INCR", stencil + [("glStencilOp", GL.KEEP, GL.KEEP, GL.INCR)], name="glStencilOp")
        fill("GL_STENCIL_TEST and GL_DEPTH_TEST", stencil + en(GL.DEPTH_TEST) + [("glDepthFunc", GL.LEQUAL), ("glStencilOp", GL.KEEP, GL.INCR, GL.REPLACE)],
             name="glStencilOp")
        fog = en(GL.FOG) + [("glFogfv", GL.FOG_COLOR, f32(0.5, 0.5, 0.5, 1.0)), ("glFogf", GL.FOG_START, 0.0), ("glFogf", GL.FOG_END, 2.0)]
        for mode in ("LINEAR", "EXP", "EXP2"):
            fill("GL_FOG, GL_" + mode, fog + [("glFogi", GL.FOG_MODE, getattr(GL, mode))], name="glFogi")
        lights = en(GL.LIGHTING, GL.LIGHT0)
        fill("GL_LIGHTING, 1 light", lights, name="glLightfv")
        fill("GL_LIGHTING, 8 lights", lights + en(*[GL.LIGHT0 + i for i in range(1, 8)]) +
             [("glLightfv", GL.LIGHT0 + i, GL.DIFFUSE, f32(0.1, 0.1, 0.1, 1.0)) for i in range(1, 8)],
             name="glLightfv")
        fill("GL_LIGHTING, 1 light, GL_COLOR_MATERIAL, GL_NORMALIZE", lights + en(GL.COLOR_MATERIAL, GL.NORMALIZE), name="glColorMaterial")
        tex = self.texture(256)
        fill("GL_TEXTURE_2D, GL_NEAREST", tex, name="glTexEnvi")
        fill("GL_TEXTURE_2D, GL_LINEAR", self.texture(256, filt=GL.LINEAR), name="glTexEnvi")
        chain = [("glBindTexture", T2, 1)] + [("glTexImage2D", T2, level, GL.RGBA, 256 >> level, 256 >> level, 0, GL.RGBA, GL.UNSIGNED_BYTE, H("src"))
                                             for level in range(9)] + en(T2)
        for filt in ("LINEAR_MIPMAP_NEAREST", "LINEAR_MIPMAP_LINEAR"):
            fill("GL_TEXTURE_2D, GL_" + filt, chain + [("glTexParameteri", T2, GL.TEXTURE_MIN_FILTER, getattr(GL, filt))], name="glTexEnvi")
        for what, mode in (("GL_MODULATE", GL.MODULATE), ("GL_DECAL", GL.DECAL), ("GL_BLEND", GL.BLEND), ("GL_REPLACE", GL.REPLACE), ("GL_ADD", GL.ADD)):
            fill("GL_TEXTURE_2D, GL_LINEAR, " + what, self.texture(256, filt=GL.LINEAR) + [half, ("glTexEnvi", GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, mode),
                                                                                    ("glTexEnvfv", GL.TEXTURE_ENV, GL.TEXTURE_ENV_COLOR, f32(0.5, 0.25, 0.0, 1.0))],
                 name="glTexEnvi")
        # Each of these four draws another colour where the library lacks the feature, so the check fails until it is there
        grey = colour_of(GL.RGBA, GL.UNSIGNED_BYTE)
        fill("GL_TEXTURE_2D, GL_COMBINE, GL_MODULATE, GL_RGB_SCALE 2, half the colour", tex + [
            ("glColor4f", 0.5, 0.5, 0.5, 1.0), ("glTexEnvi", GL.TEXTURE_ENV, GL.TEXTURE_ENV_MODE, GL.COMBINE),
            ("glTexEnvi", GL.TEXTURE_ENV, GL.COMBINE_RGB, GL.MODULATE), ("glTexEnvf", GL.TEXTURE_ENV, GL.RGB_SCALE, 2.0)], expect=grey, name="glTexEnvi")
        T3 = GL.TEXTURE_3D
        fill("GL_TEXTURE_3D, 16 cubed, GL_NEAREST", [
            ("glBindTexture", T3, 4), ("glTexImage3D", T3, 0, GL.RGBA, 16, 16, 16, 0, GL.RGBA, GL.UNSIGNED_BYTE, H("src")),
            ("glTexParameteri", T3, GL.TEXTURE_MIN_FILTER, GL.NEAREST), ("glTexParameteri", T3, GL.TEXTURE_MAG_FILTER, GL.NEAREST),
            ("glEnable", T3)], expect=grey, name="glTexImage3D")
        self.blobs["dxt1"] = bytes((0x00, 0xfc, 0x00, 0xfc, 0, 0, 0, 0)) * 256        # 64 by 64 of one colour: red 31, green 32, blue 0
        fill("GL_TEXTURE_2D, S3TC DXT1, 64 by 64, GL_NEAREST", [
            ("glBindTexture", T2, 1), ("glCompressedTexImage2DARB", T2, 0, GL.COMPRESSED_RGBA_S3TC_DXT1, 64, 64, 0, 2048, Big("dxt1")),
            ("glTexParameteri", T2, GL.TEXTURE_MIN_FILTER, GL.NEAREST), ("glTexParameteri", T2, GL.TEXTURE_MAG_FILTER, GL.NEAREST),
            ("glEnable", T2)], expect=(255, 130, 0), name="glCompressedTexImage2DARB")
        fill("GL_COLOR_SUM, a secondary colour", [("glEnable", GL.COLOR_SUM), ("glColor4f", 0.5, 0.25, 0.0, 1.0),
                                                  ("glSecondaryColor3fEXT", 0.0, 0.0, 0.5)], expect=(128, 64, 128), name="glSecondaryColor3fEXT")
        add("fill", "glMultiTexCoord2fARB", "two texture units, GL_MODULATE, a quad over the window",
            [("glBegin", GL.QUADS)] + [op for (s, t_), (x, y) in (((0.0, 0.0), (-1.0, -1.0)), ((1.0, 0.0), (1.0, -1.0)), ((1.0, 1.0), (1.0, 1.0)), ((0.0, 1.0), (-1.0, 1.0)))
                                       for op in (("glMultiTexCoord2fARB", GL.TEXTURE0, s, t_), ("glMultiTexCoord2fARB", GL.TEXTURE1, s, t_), ("glVertex2f", x, y))] + [("glEnd",)],
            per=W * Hh, unit="pixel", setup=self.clear + self.two_units(), finish=True, check=self.point_px, expect="drawn")
        fill("GL_TEXTURE_GEN_S and _T, GL_OBJECT_LINEAR", tex + en(GL.TEXTURE_GEN_S, GL.TEXTURE_GEN_T) +
             [("glTexGeni", c, GL.TEXTURE_GEN_MODE, GL.OBJECT_LINEAR) for c in (GL.S, GL.T)], name="glTexGeni")
        fill("GL_TEXTURE_2D with a texture matrix", tex + [("glMatrixMode", GL.TEXTURE), ("glScalef", 2.0, 2.0, 1.0), ("glMatrixMode", GL.MODELVIEW)],
             name="glTexEnvi")
        for op in ("XOR", "COPY", "INVERT", "CLEAR"):
            fill("GL_COLOR_LOGIC_OP, GL_" + op, en(GL.COLOR_LOGIC_OP) + [("glLogicOp", getattr(GL, op))], expect=None, name="glLogicOp")
        fill("GL_POLYGON_OFFSET_FILL and GL_DEPTH_TEST", en(GL.POLYGON_OFFSET_FILL, GL.DEPTH_TEST) + [("glPolygonOffset", 1.0, 1.0), ("glDepthFunc", GL.LEQUAL)],
             name="glPolygonOffset")
        fill("GL_POLYGON_STIPPLE", en(GL.POLYGON_STIPPLE) + [("glPolygonStipple", b"\x55\xaa" * 64)], expect=None, name="glPolygonStipple")
        fill("GL_POLYGON_SMOOTH", en(GL.POLYGON_SMOOTH, GL.BLEND) + [("glBlendFunc", GL.SRC_ALPHA, GL.ONE_MINUS_SRC_ALPHA)], name="glPolygonMode")
        fill("GL_SCISSOR_TEST, half the window", en(GL.SCISSOR_TEST) + [("glScissor", 0, 0, W, Hh // 2 + 8)], name="glScissor")
        fill("red only", [("glColorMask", True, False, False, False)], name="glColorMask")
        fill("no channel", [("glColorMask", False, False, False, False)], expect=None, name="glColorMask")
        fill("GL_LINE", [("glPolygonMode", GL.FRONT_AND_BACK, GL.LINE)], expect=None, name="glPolygonMode")
        fill("GL_POINT", [("glPolygonMode", GL.FRONT_AND_BACK, GL.POINT)], expect=None, name="glPolygonMode")
        fill("GL_CLIP_PLANE0, half the window", en(GL.CLIP_PLANE0) + [("glClipPlane", GL.CLIP_PLANE0, f64(0.0, -1.0, 0.0, 0.1))], name="glClipPlane")
        fill("glViewport of half the window", [("glViewport", 0, 0, W, Hh // 2 + 8)], name="glViewport")
        fill("glDepthRange 0.25 to 0.75, GL_DEPTH_TEST", en(GL.DEPTH_TEST) + [("glDepthRange", 0.25, 0.75), ("glDepthFunc", GL.LEQUAL)], name="glDepthRange")
        add("fill", "draw:fill", "to GL_FRONT, with glFlush", self.quad + [("glFlush",)], per=W * Hh, unit="pixel",
            setup=self.clear + [("glDrawBuffer", GL.FRONT)], finish=True)
        add("fill", "draw:fill", "a quad of a quarter of the window", [("glRectf", -0.5, -0.5, 0.5, 0.5)], per=W * Hh // 4, unit="pixel",
            setup=self.clear, finish=True, check=self.point_px, expect="drawn")
        # Lines and points
        lines = [("glBegin", GL.LINES), Loop(100, [("glVertex2fv", P(0)), ("glVertex2fv", P(8))], ptr=(Big("lines"), 16)), ("glEnd",)]
        smooth = en(GL.BLEND) + [("glBlendFunc", GL.SRC_ALPHA, GL.ONE_MINUS_SRC_ALPHA)]
        for what, state in (("1 wide", []), ("4 wide", [("glLineWidth", 4.0)]), ("GL_LINE_SMOOTH", en(GL.LINE_SMOOTH) + smooth),
                            ("GL_LINE_SMOOTH, 4 wide", en(GL.LINE_SMOOTH) + smooth + [("glLineWidth", 4.0)]),
                            ("GL_LINE_STIPPLE", en(GL.LINE_STIPPLE) + [("glLineStipple", 2, 0x5555)])):
            add("fill", "draw:lines", "100 lines across the window, " + what, lines, per=100, unit="line", setup=self.scene + state, finish=True)
        points = [("glBegin", GL.POINTS), Loop(1000, [("glVertex3fv", P(0))], ptr=(Big("vb"), STRIDE)), ("glEnd",)]
        for what, state in (("size 1", []), ("size 8", [("glPointSize", 8.0)]), ("GL_POINT_SMOOTH, size 8", en(GL.POINT_SMOOTH) + smooth + [("glPointSize", 8.0)])):
            add("fill", "draw:points", "1000 points, " + what, points, per=1000, unit="point", setup=self.scene + state, finish=True,
                check=self.point_px, expect="drawn")
        # glClear
        for what, mask in (("colour", 0x4000), ("depth", 0x100), ("stencil", 0x400), ("accumulation", 0x200), ("colour and depth", 0x4100),
                           ("colour, depth and stencil", 0x4500)):
            add("fill", "glClear", what, [("glClear", mask)], per=W * Hh, unit="pixel", setup=[("glClearColor", 0.5, 0.25, 0.75, 1.0)], finish=True,
                check=self.point_px if mask & 0x4000 else None, expect=(128, 64, 191) if mask & 0x4000 else None)
        add("fill", "glClear", "colour, with GL_SCISSOR_TEST on half the window", [("glClear", 0x4000)], per=W * Hh // 2, unit="pixel",
            setup=self.clear + [("glClearColor", 0.5, 0.25, 0.75, 1.0), ("glEnable", GL.SCISSOR_TEST), ("glScissor", 0, 0, W, Hh // 2)], finish=True,
            check=Pixel(4, 4), expect=(128, 64, 191))
        add("fill", "glClear", "colour, red only (glColorMask)", [("glClear", 0x4000)], per=W * Hh, unit="pixel",
            setup=self.clear + [("glClearColor", 0.5, 0.25, 0.75, 1.0), ("glColorMask", True, False, False, False)], finish=True,
            check=self.point_px, expect=(128, 64, 96))
        add("fill", "glClear", "colour and depth, then a triangle", [("glClear", 0x4100)] + self.triangle, unit="frame", setup=self.scene, finish=True,
            check=self.tri_px, expect="drawn")

    def frame(self):
        add, alt = self.add, self.alt
        W, Hh = self.w, self.h
        out = H("scratch")
        swap = ("aglSwapBuffers", CONTEXT)
        add("frame", "aglSwapBuffers", "nothing drawn", [swap], unit="frame")
        add("frame", "aglSwapBuffers", "glClear and a triangle", [("glClear", 0x4100)] + self.triangle + [swap], unit="frame", setup=self.scene)
        add("frame", "aglSwapBuffers", "glClear and a textured quad over the window", [("glClear", 0x4100)] + self.quad + [swap], unit="frame",
            setup=self.clear + self.texture(256, filt=GL.LINEAR))
        add("frame", "aglSwapBuffers", "glClear, 9999 vertices by glDrawElements", [("glClear", 0x4100), ("glDrawElements", GL.TRIANGLES, 9999, GL.UNSIGNED_SHORT, Big("idx16")), swap],
            unit="frame", setup=self.array_setup())
        add("frame", "glFlush", "nothing drawn", [("glFlush",)])
        add("frame", "glFlush", "after a triangle", self.triangle + [("glFlush",)], unit="frame", setup=self.scene, finish=True)
        add("frame", "glFinish", "nothing drawn", [("glFinish",)])
        add("frame", "glFinish", "after a triangle", self.triangle + [("glFinish",)], unit="frame", setup=self.scene, finish=True)
        alt("frame", "glDrawBuffer", "GL_FRONT and GL_BACK", (GL.FRONT,), (GL.BACK,))
        alt("frame", "glReadBuffer", "GL_FRONT and GL_BACK", (GL.FRONT,), (GL.BACK,))
        add("frame", "glDrawBuffer", "GL_FRONT, a triangle, glFlush, GL_BACK", [("glDrawBuffer", GL.FRONT)] + self.triangle + [("glFlush",), ("glDrawBuffer", GL.BACK)],
            unit="frame", setup=self.scene)
        alt("frame", "glDrawBuffer", "GL_AUX0 and GL_BACK", (GL.AUX0,), (GL.BACK,))
        # Without an auxiliary buffer the triangle lands in the back buffer, and the check fails
        add("frame", "glDrawBuffer", "GL_AUX0, a triangle, the back buffer left alone", self.triangle, unit="frame",
            setup=self.scene + [("glDrawBuffer", GL.AUX0)], finish=True, check=self.tri_px, expect=CLEAR_COLOUR)
        add("frame", "aglSetCurrentContext", "the current one", [("aglSetCurrentContext", CONTEXT)])
        add("frame", "aglSetCurrentContext", "none, then the context", [("aglSetCurrentContext", 0), ("aglSetCurrentContext", CONTEXT)], per=2)
        second = [("aglCreateContext", FORMAT, 0), St(0), ("aglSetDrawable", Ld(0), WINDOW)]
        back = [("aglSetCurrentContext", CONTEXT), ("aglDestroyContext", Ld(0))]
        add("frame", "aglSetCurrentContext", "two contexts of one window in turn", [("aglSetCurrentContext", Ld(0)), ("aglSetCurrentContext", CONTEXT)],
            per=2, setup=second, after=back)
        add("frame", "aglSetCurrentContext", "two contexts in turn, a triangle in each",
            [("aglSetCurrentContext", Ld(0))] + self.triangle + [("aglSetCurrentContext", CONTEXT)] + self.triangle, per=2, setup=second, after=back)
        add("frame", "aglCreateContext", "and aglDestroyContext", [("aglCreateContext", FORMAT, 0), St(0), ("aglDestroyContext", Ld(0))], unit="context",
            covers=["aglDestroyContext"], check=Word(Ld(0)), expect="nonzero")
        add("frame", "aglCreateContext", "with the window, made current, a triangle, destroyed",
            [("aglCreateContext", FORMAT, 0), St(0), ("aglSetDrawable", Ld(0), WINDOW), ("aglSetCurrentContext", Ld(0))] + self.triangle +
            [("glReadPixels", 0, 0, 1, 1, GL.RGBA, GL.UNSIGNED_BYTE, H("pixel")), ("aglSetCurrentContext", CONTEXT), ("aglDestroyContext", Ld(0))],
            unit="context")
        add("frame", "aglCopyContext", "all attributes", [("aglCopyContext", CONTEXT, Ld(0), GL.ALL_ATTRIB_BITS)], setup=second, after=back)
        attribs = i32(4, 5, 12, 16, 0)
        add("frame", "aglChoosePixelFormat", "and aglDestroyPixelFormat", [("aglChoosePixelFormat", 0, 0, attribs), St(0), ("aglDestroyPixelFormat", Ld(0))],
            unit="format", covers=["aglDestroyPixelFormat"], check=Word(Ld(0)), expect="nonzero")
        add("frame", "aglDescribePixelFormat", "AGL_DEPTH_SIZE", [("aglDescribePixelFormat", FORMAT, 12, out)])
        add("frame", "aglNextPixelFormat", "", [("aglNextPixelFormat", FORMAT)])
        add("frame", "aglDevicesOfPixelFormat", "", [("aglDevicesOfPixelFormat", FORMAT, out)])
        add("frame", "aglQueryRendererInfo", "and aglDestroyRendererInfo", [("aglQueryRendererInfo", 0, 0), St(0), ("aglDestroyRendererInfo", Ld(0))],
            unit="query", covers=["aglDestroyRendererInfo"])
        info = [("aglQueryRendererInfo", 0, 0), St(1)]
        freed = [("aglDestroyRendererInfo", Ld(1))]
        add("frame", "aglNextRendererInfo", "", [("aglNextRendererInfo", Ld(1))], setup=info, after=freed)
        add("frame", "aglDescribeRenderer", "AGL_RENDERER_ID", [("aglDescribeRenderer", Ld(1), 70, out)], setup=info, after=freed)
        add("frame", "aglGetCurrentContext", "", [("aglGetCurrentContext",)])
        add("frame", "aglGetDrawable", "", [("aglGetDrawable", CONTEXT)])
        add("frame", "aglSetDrawable", "the window it has", [("aglSetDrawable", CONTEXT, WINDOW)])
        add("frame", "aglSetDrawable", "none, then the window", [("aglSetDrawable", CONTEXT, 0), ("aglSetDrawable", CONTEXT, WINDOW)], per=2,
            after=[("aglSetCurrentContext", CONTEXT)])
        add("frame", "aglUpdateContext", "", [("aglUpdateContext", CONTEXT)])
        add("frame", "aglGetVirtualScreen", "", [("aglGetVirtualScreen", CONTEXT)])
        add("frame", "aglSetVirtualScreen", "the one it has", [("aglSetVirtualScreen", CONTEXT, Ld(2))], setup=[("aglGetVirtualScreen", CONTEXT), St(2)])
        add("frame", "aglGetVersion", "", [("aglGetVersion", out, out + 4)])
        add("frame", "aglGetError", "", [("aglGetError",)])
        add("frame", "aglErrorString", "", [("aglErrorString", 10000)])
        rect = i32(0, 0, W, Hh)
        add("frame", "aglSetInteger", "AGL_SWAP_RECT", [("aglSetInteger", CONTEXT, 200, rect)])
        add("frame", "aglGetInteger", "AGL_SWAP_RECT", [("aglGetInteger", CONTEXT, 200, out)])
        add("frame", "aglEnable", "AGL_SWAP_RECT, and aglDisable", [("aglEnable", CONTEXT, 200), ("aglDisable", CONTEXT, 200)], per=2,
            setup=[("aglSetInteger", CONTEXT, 200, rect)], covers=["aglDisable"])
        add("frame", "aglIsEnabled", "AGL_SWAP_RECT", [("aglIsEnabled", CONTEXT, 200)])
        add("frame", "aglConfigure", "AGL_FORMAT_CACHE_SIZE", [("aglConfigure", 501, 5)])
        add("frame", "aglUseFont", "96 characters of the system font at 12 points", [("aglUseFont", CONTEXT, 0, 0, 12, 32, 96, 1000)], per=96,
            unit="character", after=[("glDeleteLists", 1000, 96)])

    def modes(self):
        add, alt = self.add, self.alt
        W, Hh, cx, cy = self.w, self.h, self.cx, self.cy
        out = H("scratch")
        tris = [("glBegin", GL.TRIANGLES), Loop(300, [("glColor4ubv", P(12)), ("glVertex3fv", P(0))], ptr=(Big("vb"), STRIDE)), ("glEnd",)]
        add("modes", "glRenderMode", "GL_SELECT, 300 vertices, GL_RENDER",
            [("glRenderMode", GL.SELECT), ("glInitNames",), ("glPushName", 1)] + tris + [("glRenderMode", GL.RENDER)], per=300, unit="vertex",
            setup=self.scene + [("glSelectBuffer", 1024, out)])
        for what, kind in (("GL_2D", GL.F2D), ("GL_3D_COLOR_TEXTURE", GL.F3D_COLOR_TEXTURE)):
            add("modes", "glRenderMode", "GL_FEEDBACK %s, 300 vertices, GL_RENDER" % what, [("glRenderMode", GL.FEEDBACK)] + tris + [("glRenderMode", GL.RENDER)],
                per=300, unit="vertex", setup=self.scene + [("glFeedbackBuffer", 16384, kind, out)])
        alt("modes", "glRenderMode", "GL_SELECT and GL_RENDER, nothing drawn", (GL.SELECT,), (GL.RENDER,), setup=[("glSelectBuffer", 1024, out)])
        alt("modes", "glSelectBuffer", "", (1024, out), (512, out))
        alt("modes", "glFeedbackBuffer", "", (16384, GL.F2D, out), (8192, GL.F3D, out))
        select = [("glSelectBuffer", 1024, out), ("glRenderMode", GL.SELECT), ("glInitNames",), ("glPushName", 0)]
        render = [("glRenderMode", GL.RENDER)]
        add("modes", "glInitNames", "in GL_RENDER", [("glInitNames",)])
        add("modes", "glInitNames", "in GL_SELECT", [("glInitNames",)], setup=select, after=render)
        add("modes", "glLoadName", "in GL_RENDER", [("glLoadName", 7)])
        add("modes", "glLoadName", "in GL_SELECT", [("glLoadName", 7)], setup=select, after=render)
        add("modes", "glPushName", "in GL_SELECT, and glPopName", [("glPushName", 7), ("glPopName",)], per=2, setup=select, after=render,
            covers=["glPopName"])
        add("modes", "glPassThrough", "in GL_RENDER", [("glPassThrough", 1.0)])
        add("modes", "glPassThrough", "in GL_FEEDBACK", [("glRenderMode", GL.FEEDBACK), Loop(100, [("glPassThrough", 1.0)]), ("glRenderMode", GL.RENDER)],
            per=100, setup=[("glFeedbackBuffer", 16384, GL.F2D, out)])
        # Evaluators: a flat patch over the middle of the window
        xs, ys = [W * (2 + i) / 7.0 for i in range(4)], [Hh * (2 + i) / 7.0 for i in range(4)]
        c1 = [v for i in range(4) for v in (xs[i], cy + 0.5, 0.0)]
        c2 = [v for j in range(4) for i in range(4) for v in (xs[i], ys[j], 0.0)]
        m1f = ("glMap1f", GL.MAP1_VERTEX_3, 0.0, 1.0, 3, 4, f32(*c1))
        m2f = ("glMap2f", GL.MAP2_VERTEX_3, 0.0, 1.0, 3, 4, 0.0, 1.0, 12, 4, f32(*c2))
        add("modes", "glMap1f", "GL_MAP1_VERTEX_3, order 4", [m1f])
        add("modes", "glMap1d", "GL_MAP1_VERTEX_3, order 4", [("glMap1d", GL.MAP1_VERTEX_3, 0.0, 1.0, 3, 4, f64(*c1))])
        add("modes", "glMap2f", "GL_MAP2_VERTEX_3, order 4 by 4", [m2f])
        add("modes", "glMap2d", "GL_MAP2_VERTEX_3, order 4 by 4", [("glMap2d", GL.MAP2_VERTEX_3, 0.0, 1.0, 3, 4, 0.0, 1.0, 12, 4, f64(*c2))])
        alt("modes", "glMapGrid1f", "", (100, 0.0, 1.0), (50, 0.0, 1.0))
        alt("modes", "glMapGrid1d", "", (100, 0.0, 1.0), (50, 0.0, 1.0))
        alt("modes", "glMapGrid2f", "", (20, 0.0, 1.0, 20, 0.0, 1.0), (10, 0.0, 1.0, 10, 0.0, 1.0))
        alt("modes", "glMapGrid2d", "", (20, 0.0, 1.0, 20, 0.0, 1.0), (10, 0.0, 1.0, 10, 0.0, 1.0))
        e1 = self.scene + [m1f, ("glEnable", GL.MAP1_VERTEX_3), ("glMapGrid1f", 100, 0.0, 1.0)]
        e2 = self.scene + [m2f, ("glEnable", GL.MAP2_VERTEX_3), ("glMapGrid2f", 20, 0.0, 1.0, 20, 0.0, 1.0)]
        add("modes", "glEvalMesh1", "GL_LINE, 100 steps", [("glEvalMesh1", GL.LINE, 0, 100)], per=101, unit="vertex", setup=e1, finish=True)
        add("modes", "glEvalMesh2", "GL_FILL, 20 by 20 steps", [("glEvalMesh2", GL.FILL, 0, 20, 0, 20)], per=441, unit="vertex", setup=e2, finish=True,
            check=self.point_px, expect="drawn")
        add("modes", "glEvalMesh2", "GL_FILL, 20 by 20 steps, GL_AUTO_NORMAL, lit", [("glEvalMesh2", GL.FILL, 0, 20, 0, 20)], per=441, unit="vertex",
            setup=e2 + [("glEnable", GL.AUTO_NORMAL), ("glEnable", GL.LIGHTING), ("glEnable", GL.LIGHT0)], finish=True)
        for name, args in (("glEvalCoord1f", (0.5,)), ("glEvalCoord1d", (0.5,)), ("glEvalCoord1fv", (f32(0.5),)), ("glEvalCoord1dv", (f64(0.5),))):
            add("modes", name, "100 in glBegin(GL_LINE_STRIP)", [("glBegin", GL.LINE_STRIP), Loop(100, [(name,) + args]), ("glEnd",)], per=100,
                unit="vertex", setup=e1, finish=True)
        for name, args in (("glEvalCoord2f", (0.5, 0.5)), ("glEvalCoord2d", (0.5, 0.5)), ("glEvalCoord2fv", (f32(0.5, 0.5),)), ("glEvalCoord2dv", (f64(0.5, 0.5),))):
            add("modes", name, "100 in glBegin(GL_POINTS)", [("glBegin", GL.POINTS), Loop(100, [(name,) + args]), ("glEnd",)], per=100, unit="vertex",
                setup=e2, finish=True)
        add("modes", "glEvalPoint1", "100 in glBegin(GL_LINE_STRIP)", [("glBegin", GL.LINE_STRIP), Loop(100, [("glEvalPoint1", I())]), ("glEnd",)], per=100,
            unit="vertex", setup=e1, finish=True)
        add("modes", "glEvalPoint2", "20 in glBegin(GL_POINTS)", [("glBegin", GL.POINTS), Loop(20, [("glEvalPoint2", I(), 10)]), ("glEnd",)], per=20,
            unit="vertex", setup=e2, finish=True)
        add("modes", "glGetMapfv", "GL_COEFF", [("glGetMapfv", GL.MAP1_VERTEX_3, GL.COEFF, out)], setup=[m1f])
        add("modes", "glGetMapdv", "GL_COEFF", [("glGetMapdv", GL.MAP1_VERTEX_3, GL.COEFF, out)], setup=[m1f])
        add("modes", "glGetMapiv", "GL_ORDER", [("glGetMapiv", GL.MAP1_VERTEX_3, GL.ORDER, out)], setup=[m1f])
        # Clip planes and texture coordinate generation, by the vertex
        draw = [("glDrawArrays", GL.TRIANGLES, 0, 9999)]
        drawn = dict(per=9999, unit="vertex", finish=True, check=self.tri_px, expect="drawn")
        planes = [op for i in range(6) for op in (("glEnable", GL.CLIP_PLANE0 + i), ("glClipPlane", GL.CLIP_PLANE0 + i, f64(0.0, 0.0, 1.0, 1.0)))]
        add("modes", "glClipPlane", "9999 vertices, 1 plane that cuts none", draw, setup=self.array_setup() + planes[:2], **drawn)
        add("modes", "glClipPlane", "9999 vertices, 6 planes that cut none", draw, setup=self.array_setup() + planes, **drawn)
        add("modes", "glClipPlane", "9999 vertices, 1 plane through the middle", draw,
            setup=self.array_setup() + [("glEnable", GL.CLIP_PLANE0), ("glClipPlane", GL.CLIP_PLANE0, f64(1.0, 0.0, 0.0, -(cx - 20.25)))], **drawn)
        for mode in ("OBJECT_LINEAR", "EYE_LINEAR", "SPHERE_MAP"):
            gen = [op for c, cap in ((GL.S, GL.TEXTURE_GEN_S), (GL.T, GL.TEXTURE_GEN_T)) for op in (("glTexGeni", c, GL.TEXTURE_GEN_MODE, getattr(GL, mode)), ("glEnable", cap))]
            add("modes", "glTexGeni", "9999 vertices, GL_" + mode, draw, setup=self.array_setup(lit=mode == "SPHERE_MAP") + self.texture() + gen, **drawn)
        add("modes", "glNormal3f", "9999 vertices lit, GL_NORMALIZE", draw, setup=self.array_setup(lit=True) + [("glEnable", GL.NORMALIZE)], **drawn)
        add("modes", "glLightfv", "9999 vertices lit, 8 lights", draw, setup=self.array_setup(lit=True) + [("glEnable", GL.LIGHT0 + i) for i in range(1, 8)] +
            [("glLightfv", GL.LIGHT0 + i, GL.DIFFUSE, f32(0.1, 0.1, 0.1, 1.0)) for i in range(1, 8)], **drawn)
        add("modes", "glLightfv", "9999 vertices lit, a positional light with a spot, GL_LIGHT_MODEL_LOCAL_VIEWER", draw,
            setup=self.array_setup(lit=True) + [("glLightfv", GL.LIGHT0, GL.POSITION, f32(cx, cy, 100.0, 1.0)), ("glLightf", GL.LIGHT0, 0x1206, 80.0),
                                                ("glLightModeli", GL.LIGHT_MODEL_LOCAL_VIEWER, 1), ("glMaterialf", GL.FRONT_AND_BACK, GL.SHININESS, 20.0)],
            after=[("glLightfv", GL.LIGHT0, GL.POSITION, f32(0.0, 0.0, 1.0, 0.0)), ("glLightf", GL.LIGHT0, 0x1206, 180.0), ("glLightModeli", GL.LIGHT_MODEL_LOCAL_VIEWER, 0),
                   ("glMaterialf", GL.FRONT_AND_BACK, GL.SHININESS, 0.0)], **drawn)
        add("modes", "glFogf", "9999 vertices, GL_FOG, GL_LINEAR", draw, setup=self.array_setup() + [("glEnable", GL.FOG), ("glFogi", GL.FOG_MODE, GL.LINEAR)],
            after=[("glFogi", GL.FOG_MODE, GL.EXP)], **drawn)

    def imaging(self):
        add = self.add
        out, src, srcf = H("dst"), H("src"), H("srcf")
        CT, C1, C2, SEP, HI, MM = GL.COLOR_TABLE, GL.CONVOLUTION_1D, GL.CONVOLUTION_2D, GL.SEPARABLE_2D, GL.HISTOGRAM, GL.MINMAX
        RGBA, UB, FL = GL.RGBA, GL.UNSIGNED_BYTE, GL.FLOAT
        table = [("glColorTable", CT, RGBA, 256, RGBA, UB, src)]
        add("imaging", "glColorTable", "256 entries, GL_RGBA", table)
        add("imaging", "glColorSubTable", "16 entries", [("glColorSubTable", CT, 0, 16, RGBA, UB, src)], setup=table)
        add("imaging", "glColorTableParameterfv", "GL_COLOR_TABLE_SCALE", [("glColorTableParameterfv", CT, GL.COLOR_TABLE_SCALE, f32(1.0, 1.0, 1.0, 1.0))])
        add("imaging", "glColorTableParameteriv", "GL_COLOR_TABLE_SCALE", [("glColorTableParameteriv", CT, GL.COLOR_TABLE_SCALE, i32(1, 1, 1, 1))])
        add("imaging", "glCopyColorTable", "256 entries", [("glCopyColorTable", CT, RGBA, 0, 0, 256)])
        add("imaging", "glCopyColorSubTable", "16 entries", [("glCopyColorSubTable", CT, 0, 0, 0, 16)], setup=table)
        add("imaging", "glGetColorTable", "256 entries", [("glGetColorTable", CT, RGBA, UB, out)], setup=table)
        add("imaging", "glGetColorTableParameterfv", "GL_COLOR_TABLE_SCALE", [("glGetColorTableParameterfv", CT, GL.COLOR_TABLE_SCALE, out)], setup=table)
        add("imaging", "glGetColorTableParameteriv", "GL_COLOR_TABLE_WIDTH", [("glGetColorTableParameteriv", CT, GL.COLOR_TABLE_WIDTH, out)], setup=table)
        f1 = [("glConvolutionFilter1D", C1, RGBA, 3, RGBA, FL, srcf)]
        f2 = [("glConvolutionFilter2D", C2, RGBA, 3, 3, RGBA, FL, srcf)]
        add("imaging", "glConvolutionFilter1D", "3 wide", f1)
        add("imaging", "glConvolutionFilter2D", "3 by 3", f2)
        add("imaging", "glConvolutionParameterf", "GL_CONVOLUTION_BORDER_MODE", [("glConvolutionParameterf", C2, GL.CONVOLUTION_BORDER_MODE, float(GL.REDUCE))])
        add("imaging", "glConvolutionParameteri", "GL_CONVOLUTION_BORDER_MODE", [("glConvolutionParameteri", C2, GL.CONVOLUTION_BORDER_MODE, GL.REDUCE)])
        add("imaging", "glConvolutionParameterfv", "GL_CONVOLUTION_FILTER_SCALE", [("glConvolutionParameterfv", C2, GL.CONVOLUTION_FILTER_SCALE, f32(1.0, 1.0, 1.0, 1.0))])
        add("imaging", "glConvolutionParameteriv", "GL_CONVOLUTION_FILTER_SCALE", [("glConvolutionParameteriv", C2, GL.CONVOLUTION_FILTER_SCALE, i32(1, 1, 1, 1))])
        add("imaging", "glCopyConvolutionFilter1D", "3 wide", [("glCopyConvolutionFilter1D", C1, RGBA, 0, 0, 3)])
        add("imaging", "glCopyConvolutionFilter2D", "3 by 3", [("glCopyConvolutionFilter2D", C2, RGBA, 0, 0, 3, 3)])
        add("imaging", "glGetConvolutionFilter", "3 by 3", [("glGetConvolutionFilter", C2, RGBA, FL, out)], setup=f2)
        add("imaging", "glGetConvolutionParameterfv", "GL_CONVOLUTION_FILTER_SCALE", [("glGetConvolutionParameterfv", C2, GL.CONVOLUTION_FILTER_SCALE, out)], setup=f2)
        add("imaging", "glGetConvolutionParameteriv", "GL_CONVOLUTION_WIDTH", [("glGetConvolutionParameteriv", C2, GL.CONVOLUTION_WIDTH, out)], setup=f2)
        sep = [("glSeparableFilter2D", SEP, RGBA, 3, 3, RGBA, FL, srcf, srcf)]
        add("imaging", "glSeparableFilter2D", "3 by 3", sep)
        add("imaging", "glGetSeparableFilter", "3 by 3", [("glGetSeparableFilter", SEP, RGBA, FL, out, out + 256, out + 512)], setup=sep)
        hist = [("glHistogram", HI, 256, RGBA, False)]
        add("imaging", "glHistogram", "256 wide", hist)
        add("imaging", "glResetHistogram", "", [("glResetHistogram", HI)], setup=hist)
        add("imaging", "glGetHistogram", "256 wide", [("glGetHistogram", HI, False, RGBA, GL.UNSIGNED_INT, out)], setup=hist)
        add("imaging", "glGetHistogramParameterfv", "GL_HISTOGRAM_WIDTH", [("glGetHistogramParameterfv", HI, GL.HISTOGRAM_WIDTH, out)], setup=hist)
        add("imaging", "glGetHistogramParameteriv", "GL_HISTOGRAM_WIDTH", [("glGetHistogramParameteriv", HI, GL.HISTOGRAM_WIDTH, out)], setup=hist)
        mm = [("glMinmax", MM, RGBA, False)]
        add("imaging", "glMinmax", "", mm)
        add("imaging", "glResetMinmax", "", [("glResetMinmax", MM)], setup=mm)
        add("imaging", "glGetMinmax", "", [("glGetMinmax", MM, False, RGBA, FL, out)], setup=mm)
        add("imaging", "glGetMinmaxParameterfv", "GL_MINMAX_FORMAT", [("glGetMinmaxParameterfv", MM, GL.MINMAX_FORMAT, out)], setup=mm)
        add("imaging", "glGetMinmaxParameteriv", "GL_MINMAX_FORMAT", [("glGetMinmaxParameteriv", MM, GL.MINMAX_FORMAT, out)], setup=mm)
        draw = [("glDrawPixels", 256, 256, RGBA, UB, src)]
        at0 = self.scene + [("glRasterPos2i", 0, 0)]
        add("imaging", "glConvolutionFilter2D", "glDrawPixels of 256 by 256 with GL_CONVOLUTION_2D, 3 by 3", draw, per=65536, unit="pixel",
            setup=at0 + f2 + [("glEnable", C2)], after=[("glDisable", C2)], finish=True)
        add("imaging", "glColorTable", "glDrawPixels of 256 by 256 with GL_COLOR_TABLE", draw, per=65536, unit="pixel",
            setup=at0 + table + [("glEnable", CT)], after=[("glDisable", CT)], finish=True)
        add("imaging", "glHistogram", "glDrawPixels of 256 by 256 with GL_HISTOGRAM", draw, per=65536, unit="pixel",
            setup=at0 + hist + [("glEnable", HI)], after=[("glDisable", HI)], finish=True)
