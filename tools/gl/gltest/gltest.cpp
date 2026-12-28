/*
 *  gltest.cpp - Run the guest's OpenGL without the emulator
 *
 *  Builds SheepRazor/src/opengl (opengl.cpp and the gl_*.cpp files) and the
 *  GPU back end (SheepRazor/src/gpu) as they are, around a pretend guest: its
 *  memory is a host buffer, with a screen and a window's CGrafPort in it.
 *  Each call goes through GLDispatch with its arguments in registers and
 *  on the stack as a PowerPC application passes them. The tests draw,
 *  swap and check the pixels that land on the pretend screen.
 *
 *    c++ -std=c++17 -Itools/gl/gltest -ISheepRazor/src/opengl \
 *        -ISheepRazor/src/gpu -ISheepRazor/src/include \
 *        tools/gl/gltest/gltest.cpp SheepRazor/src/opengl/opengl.cpp \
 *        SheepRazor/src/opengl/gl_*.cpp SheepRazor/src/gpu/gpu_sdl.cpp \
 *        $(pkg-config --cflags --libs sdl3) -o gltest
 *
 *  "gltest bench [FRAMES]" times the library's share of a frame of 2000
 *  quads instead, five ways; build it with -O3 for that.
 *  "gltest fill [QUADS] [REPS]" times what the GPU takes for a filled
 *  pixel, ten ways: plain, depth-tested, textured, blended, and with the
 *  features that need more of the fragment shader (a combiner, a 3D
 *  texture, the colour sum, a logic op, the stipple, polygon smoothing).
 *  "gltest waits [CALLS] [NAME]" times read-backs, swaps, small pictures
 *  and re-specified textures in a window of the screen's size: the cases
 *  with NAME in their names, or all.
 *  "gltest early" draws only the texture environments' cases, straight
 *  after the context was made: the combiners' shader may still be in the
 *  making then, and the draws wait for it.
 *  "gltest first [WAIT_MS]" times the first draw in each of a few common
 *  states against the same draw again, WAIT_MS (default 0) after the
 *  context was made: a first draw whose pipeline was not made ahead waits
 *  for the driver to make it (GL_PREWARM=0 turns that off).
 *
 *  GL_LOG=file traces the calls as in the emulator. GLTEST_PICTURES=folder
 *  saves what the floor tests drew there, as PPM files.
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "thunks.h"
#include "video.h"
#include "opengl.h"
#include "gl_context.h"
#include "gl_imaging.h"
#include "gpu.h"
#include "agl_font.h"

#include <math.h>
#include <initializer_list>
#include <algorithm>
#include <vector>

// --- The pretend guest ---

const uint32 RAM_SIZE = 32 << 20, SCREEN_SIZE = 2 << 20, SHEEPMEM_SIZE = 1 << 20;
uint8 *guest_memory;
uint32 guest_base = 0x10000000;
uint32 RAMBase = guest_base, RAMSize = RAM_SIZE;

const int SW = 640, SH = 480;		// The screen, 32 bits
VideoInfo VModes[1];
int cur_mode = 0;
uint32 screen_base = guest_base + RAM_SIZE;
rgb_color mac_gamma[256];
bool video_gamma_shown = false;

// A gamma ramp into mac_gamma, as the video driver sets one, and the news to the library
static void set_gamma(int (*f)(int))
{
	for (int i = 0; i < 256; i++) {
		const uint8 v = f(i);
		mac_gamma[i].red = mac_gamma[i].green = mac_gamma[i].blue = v;
	}
	GLGammaChanged();
}
// The Mac's own ramp, which lifts black a little as ColorSync's did here, and
// a game's, which lifts it more and brightens the rest
static int mac_ramp(int i) { return 14 + i * 241 / 255; }
static int game_ramp(int i) { const int v = 16 + i * 239 / 128; return v > 255 ? 255 : v; }

static uint32 sheep_next = guest_base + RAM_SIZE + SCREEN_SIZE;
uint32 SheepMem::Reserve(uint32 size) { uint32 a = sheep_next; sheep_next += (size + 7) & ~7; return a; }
uint32 SheepMem::ReserveProc(uint32 size) { return Reserve(size); }

static uint32 ram_next = guest_base + 0x10000;
static uint32 alloc(uint32 size)
{
	uint32 a = ram_next;
	ram_next += (size + 15) & ~15;
	Mac_memset(a, 0, size);
	return a;
}

static const uint32 TOC = guest_base + 0x1000;		// The application's r2
static const uint32 STACK = guest_base + 0x8000;		// Its r1

static const char *const signatures[] = {
#define GL_FUNCTION(n, name, ret, args) args,
#include "gl_functions.inc"
#undef GL_FUNCTION
};

// An argument: any number
struct Value {
	double d;
	Value(double v) : d(v) {}
	Value(int v) : d(v) {}
	Value(uint32 v) : d(v) {}
};

// Call as the guest does: words in r3 to r10 and then on the stack,
// floating-point values in f1 to f13
static uint32 call(uint32 f, std::initializer_list<Value> args = {})
{
	GLCall c;
	memset(&c, 0, sizeof(c));
	c.sp = STACK;
	c.toc = TOC;
	int w = 0, fp = 0;
	const char *sig = f < gl::F_COUNT ? signatures[f] : "";
	const Value *v = args.begin();
	if (strlen(sig) != args.size()) {
		printf("call %d: %zu arguments for \"%s\"\n", f, args.size(), sig);
		exit(2);
	}
	for (const char *s = sig; *s; s++, v++) {
		if (*s == 'f' || *s == 'd') {
			c.fpr[fp++] = v->d;
			w += *s == 'd' ? 2 : 1;
		} else {
			const uint32 u = (uint32)(int64)v->d;
			if (w < 8)
				c.gpr[w] = u;
			else
				WriteMacInt32(STACK + 24 + 4 * w, u);
			w++;
		}
	}
	return GLDispatch(f, c);
}

#define C(name, ...) call(gl::F_##name, {__VA_ARGS__})

static uint32 put_ints(std::initializer_list<int32> v)
{
	const uint32 a = alloc(4 * v.size());
	uint32 p = a;
	for (int32 x : v) { WriteMacInt32(p, x); p += 4; }
	return a;
}

static uint32 put_floats(std::initializer_list<float> v)
{
	const uint32 a = alloc(4 * v.size());
	uint32 p = a;
	for (float x : v) { uint32 u; memcpy(&u, &x, 4); WriteMacInt32(p, u); p += 4; }
	return a;
}

static uint32 put_bytes(std::initializer_list<uint8> v)
{
	const uint32 a = alloc(v.size());
	uint32 p = a;
	for (uint8 x : v) WriteMacInt8(p++, x);
	return a;
}

// --- Windows ---

// A CGrafPort whose pixel map is the screen (a window at gx, gy) or its
// own pixels in RAM (an offscreen GWorld)
struct Port {
	uint32 port, pixmap, vis_h, clip_h;
	int gx, gy, w, h, depth;
	uint32 base;
	int row_bytes;
};

static uint32 new_handle(uint32 ptr)
{
	const uint32 h = alloc(4);
	WriteMacInt32(h, ptr);
	return h;
}

static uint32 rect_region(int t, int l, int b, int r)
{
	const uint32 rgn = alloc(10);
	WriteMacInt16(rgn, 10);
	WriteMacInt16(rgn + 2, t); WriteMacInt16(rgn + 4, l);
	WriteMacInt16(rgn + 6, b); WriteMacInt16(rgn + 8, r);
	return rgn;
}

static Port make_port(int gx, int gy, int w, int h, bool offscreen = false, int depth = 32)
{
	Port p;
	p.gx = gx; p.gy = gy; p.w = w; p.h = h; p.depth = depth;
	p.pixmap = alloc(50);
	if (offscreen) {
		p.row_bytes = w * depth / 8;
		p.base = alloc(p.row_bytes * h);
		WriteMacInt16(p.pixmap + 6, 0); WriteMacInt16(p.pixmap + 8, 0);
		WriteMacInt16(p.pixmap + 10, h); WriteMacInt16(p.pixmap + 12, w);
	} else {
		p.row_bytes = SW * 4;
		p.base = screen_base;
		WriteMacInt16(p.pixmap + 6, -gy); WriteMacInt16(p.pixmap + 8, -gx);
		WriteMacInt16(p.pixmap + 10, SH - gy); WriteMacInt16(p.pixmap + 12, SW - gx);
	}
	WriteMacInt32(p.pixmap, p.base);
	WriteMacInt16(p.pixmap + 4, p.row_bytes | 0x8000);
	WriteMacInt16(p.pixmap + 32, depth);

	p.port = alloc(108);
	WriteMacInt32(p.port + 2, new_handle(p.pixmap));
	WriteMacInt16(p.port + 6, 0xc000);
	WriteMacInt16(p.port + 16, 0); WriteMacInt16(p.port + 18, 0);
	WriteMacInt16(p.port + 20, h); WriteMacInt16(p.port + 22, w);
	p.vis_h = new_handle(rect_region(0, 0, h, w));
	p.clip_h = new_handle(rect_region(-32768, -32768, 32767, 32767));
	WriteMacInt32(p.port + 24, p.vis_h);
	WriteMacInt32(p.port + 28, p.clip_h);
	return p;
}

static void fill_screen(uint32 rgb)
{
	for (int i = 0; i < SW * SH; i++)
		WriteMacInt32(screen_base + 4 * i, 0xff000000 | rgb);
}

// Rows y0 to y1 - 1 of a window on the screen in one colour, as QuickDraw
// or a menu would draw them
static void paint(const Port &p, int y0, int y1, uint32 rgb)
{
	for (int y = y0; y < y1; y++)
		for (int x = 0; x < p.w; x++)
			WriteMacInt32(p.base + (p.gy + y) * p.row_bytes + 4 * (p.gx + x), 0xff000000 | rgb);
}

// A window on the screen moves to gx, gy
static void move_port(Port &p, int gx, int gy)
{
	p.gx = gx; p.gy = gy;
	WriteMacInt16(p.pixmap + 6, -gy); WriteMacInt16(p.pixmap + 8, -gx);
	WriteMacInt16(p.pixmap + 10, SH - gy); WriteMacInt16(p.pixmap + 12, SW - gx);
}

// What the guest sees at x, y of the window, as 0xRRGGBB
static uint32 pixel(const Port &p, int x, int y)
{
	if (p.depth == 16) {
		const uint32 q = ReadMacInt16(p.base + y * p.row_bytes + 2 * x);
		const uint32 r = (q >> 10) & 31, g = (q >> 5) & 31, b = q & 31;
		return ((r << 19 | r << 14) & 0xff0000) | ((g << 11 | g << 6) & 0xff00) | (b << 3 | b >> 2);
	}
	const uint32 a = p.base + (p.gy + y) * p.row_bytes + 4 * (p.gx + x);
	if (p.base != screen_base)
		return ReadMacInt32(p.base + y * p.row_bytes + 4 * x) & 0xffffff;
	return ReadMacInt32(a) & 0xffffff;
}

static int failures = 0, checks = 0;

static void expect(const char *what, const Port &p, int x, int y, uint32 want, int tolerance = 3)
{
	const uint32 got = pixel(p, x, y);
	bool ok = true;
	for (int shift = 0; shift < 24; shift += 8) {
		const int d = (int)((got >> shift) & 0xff) - (int)((want >> shift) & 0xff);
		if (d < -tolerance || d > tolerance)
			ok = false;
	}
	checks++;
	printf("%s  %-46s at %2d,%2d: %06x%s\n", ok ? "ok  " : "FAIL", what, x, y, got, ok ? "" : " (wrong)");
	if (!ok) {
		printf("      wanted %06x\n", want);
		failures++;
	}
}

static void expect_value(const char *what, uint32 got, uint32 want)
{
	checks++;
	printf("%s  %-46s %u%s\n", got == want ? "ok  " : "FAIL", what, got, got == want ? "" : " (wrong)");
	if (got != want) {
		printf("      wanted %u\n", want);
		failures++;
	}
}

// --- OpenGL names ---

enum {
	GL_POINTS = 0, GL_LINES = 1, GL_LINE_LOOP = 2, GL_TRIANGLES = 4, GL_TRIANGLE_STRIP = 5,
	GL_QUADS = 7, GL_POLYGON = 9,
	GL_DEPTH_BUFFER_BIT = 0x100, GL_COLOR_BUFFER_BIT = 0x4000,
	GL_LESS = 0x201, GL_LEQUAL = 0x203,
	GL_SRC_ALPHA = 0x302, GL_ONE_MINUS_SRC_ALPHA = 0x303,
	GL_FRONT = 0x404, GL_BACK = 0x405, GL_CW = 0x900, GL_CCW = 0x901,
	GL_CULL_FACE = 0xb44, GL_DEPTH_TEST = 0xb71, GL_VIEWPORT = 0xba2, GL_ALPHA_TEST = 0xbc0,
	GL_BLEND = 0xbe2, GL_SCISSOR_TEST = 0xc11, GL_UNPACK_ALIGNMENT = 0xcf5, GL_TEXTURE_2D = 0xde1,
	GL_UNSIGNED_BYTE = 0x1401, GL_UNSIGNED_SHORT = 0x1403, GL_UNSIGNED_INT = 0x1405, GL_FLOAT = 0x1406,
	GL_MODELVIEW = 0x1700, GL_PROJECTION = 0x1701, GL_TEXTURE = 0x1702, GL_RGB = 0x1907, GL_RGBA = 0x1908,
	GL_LINE = 0x1b01, GL_FILL = 0x1b02, GL_FRONT_AND_BACK = 0x408, GL_FLAT = 0x1d00, GL_SMOOTH = 0x1d01,
	GL_REPLACE = 0x1e01, GL_ADD = 0x104,
	GL_FOG = 0xb60, GL_FOG_DENSITY = 0xb62, GL_FOG_START, GL_FOG_END, GL_FOG_MODE, GL_FOG_COLOR,
	GL_EXP = 0x800, GL_EXP2,
	GL_MODULATE = 0x2100, GL_DECAL = 0x2101, GL_TEXTURE_ENV_MODE = 0x2200, GL_TEXTURE_ENV = 0x2300,
	GL_NEAREST = 0x2600, GL_LINEAR = 0x2601, GL_NEAREST_MIPMAP_NEAREST = 0x2700,
	GL_TEXTURE_MAG_FILTER = 0x2800, GL_TEXTURE_MIN_FILTER = 0x2801,
	GL_VERTEX_ARRAY = 0x8074, GL_COLOR_ARRAY = 0x8076, GL_TEXTURE_COORD_ARRAY = 0x8078,
	GL_LIGHT0 = 0x4000, GL_LIGHT_MODEL_TWO_SIDE = 0xb52, GL_LIGHT_MODEL_AMBIENT = 0xb53,
	GL_LIGHTING = 0xb50, GL_COLOR_MATERIAL = 0xb57, GL_POSITION = 0x1203, GL_AMBIENT_AND_DIFFUSE = 0x1602,
	GL_FALSE = 0, GL_TRUE = 1, GL_INVALID_ENUM = 0x500, GL_INVALID_VALUE = 0x501, GL_INVALID_OPERATION = 0x502,
	GL_COMPILE = 0x1300, GL_COMPILE_AND_EXECUTE = 0x1301, GL_S_COORD = 0x2000, GL_OBJECT_PLANE = 0x2501,
	GL_TEXTURE0_ARB = 0x84c0, GL_TEXTURE1_ARB = 0x84c1, GL_TEXTURE2_ARB = 0x84c2,
	GL_ACTIVE_TEXTURE_ARB = 0x84e0, GL_CLIENT_ACTIVE_TEXTURE_ARB = 0x84e1, GL_MAX_TEXTURE_UNITS_ARB = 0x84e2,
	GL_TEXTURE_BINDING_2D = 0x8069,
	GL_CLIP_PLANE0 = 0x3000, GL_CLIP_PLANE2 = 0x3002,
	GL_NORMAL_ARRAY = 0x8075, GL_TEXTURE_GEN_S = 0x0c60, GL_S = 0x2000, GL_TEXTURE_GEN_MODE = 0x2500,
	GL_SPHERE_MAP = 0x2402
};

enum { AGL_NONE = 0, AGL_RGBA = 4, AGL_DOUBLEBUFFER = 5, AGL_DEPTH_SIZE = 12, AGL_STENCIL_SIZE = 13 };

enum {
	GL_NEVER = 0x200, GL_EQUAL = 0x202, GL_GREATER = 0x204, GL_ALWAYS = 0x207,
	GL_KEEP = 0x1e00, GL_INCR = 0x1e02, GL_INVERT = 0x150a,
	GL_STENCIL_BUFFER_BIT = 0x400, GL_STENCIL_TEST = 0xb90, GL_STENCIL_CLEAR_VALUE = 0xb91,
	GL_STENCIL_FUNC = 0xb92, GL_STENCIL_VALUE_MASK = 0xb93, GL_STENCIL_REF = 0xb97,
	GL_STENCIL_WRITEMASK = 0xb98, GL_STENCIL_BITS = 0xd57
};

static void quad(float x0, float y0, float x1, float y1, float z = 0)
{
	C(glBegin, GL_QUADS);
	C(glTexCoord2f, 0, 0); C(glVertex3f, x0, y0, z);
	C(glTexCoord2f, 1, 0); C(glVertex3f, x1, y0, z);
	C(glTexCoord2f, 1, 1); C(glVertex3f, x1, y1, z);
	C(glTexCoord2f, 0, 1); C(glVertex3f, x0, y1, z);
	C(glEnd);
}

static void reset_state()
{
	C(glDisable, GL_DEPTH_TEST); C(glDisable, GL_BLEND); C(glDisable, GL_TEXTURE_2D);
	C(glDisable, GL_SCISSOR_TEST); C(glDisable, GL_CULL_FACE); C(glDisable, GL_ALPHA_TEST);
	C(glMatrixMode, GL_PROJECTION); C(glLoadIdentity);
	C(glMatrixMode, GL_MODELVIEW); C(glLoadIdentity);
	C(glViewport, 0, 0, 64, 64);
	C(glColor4f, 1, 1, 1, 1);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	C(glShadeModel, GL_SMOOTH);
	C(glPolygonMode, GL_FRONT_AND_BACK, GL_FILL);
}

// A quad as quad() draws it, with unit 0's coordinates as the corners of the
// texture, and unit 1's the same, or all (0, 0) if unit1_zero
static void quad_units(float x0, float y0, float x1, float y1, bool unit1_zero)
{
	const float s[4] = {0, 1, 1, 0}, t[4] = {0, 0, 1, 1};
	const float x[4] = {x0, x1, x1, x0}, y[4] = {y0, y0, y1, y1};
	C(glBegin, GL_QUADS);
	for (int i = 0; i < 4; i++) {
		C(glMultiTexCoord2fARB, GL_TEXTURE0_ARB, s[i], t[i]);
		C(glMultiTexCoord2fARB, GL_TEXTURE1_ARB, unit1_zero ? 0.0f : s[i], unit1_zero ? 0.0f : t[i]);
		C(glVertex3f, x[i], y[i], 0);
	}
	C(glEnd);
}

// The stencil buffer: a context with 8 stencil bits and its own window,
// and the picture it makes. The stencil must survive draws, colour clears
// and swaps, and clears to a partial write mask must leave the rest alone.
static void stencil_tests(uint32 ctx)
{
	const uint32 out = alloc(8);
	const Port sw = make_port(200, 50, 64, 64);
	fill_screen(0x404040);
	const uint32 spix = C(aglChoosePixelFormat, 0, 0, put_ints({AGL_RGBA, AGL_DOUBLEBUFFER, AGL_DEPTH_SIZE, 16,
		AGL_STENCIL_SIZE, 8, AGL_NONE}));
	const uint32 sctx = C(aglCreateContext, spix, 0);
	expect_value("stencil: aglSetDrawable", C(aglSetDrawable, sctx, sw.port), 1);
	expect_value("stencil: aglSetCurrentContext", C(aglSetCurrentContext, sctx), 1);

	// Bits: 8 with the stencil asked for, and 0 for the context without it
	C(glGetIntegerv, GL_STENCIL_BITS, out);
	expect_value("stencil: GL_STENCIL_BITS with a stencil", ReadMacInt32(out), 8);
	C(aglSetCurrentContext, ctx);
	C(glGetIntegerv, GL_STENCIL_BITS, out);
	expect_value("stencil: GL_STENCIL_BITS without one", ReadMacInt32(out), 0);
	C(aglSetCurrentContext, sctx);

	// Left half 1 in the stencil; green where it is 1
	reset_state();
	C(glClearColor, 0, 0, 0, 1); C(glClearStencil, 0);
	C(glClear, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	C(glEnable, GL_STENCIL_TEST);
	C(glStencilFunc, GL_ALWAYS, 1, 0xff); C(glStencilOp, GL_KEEP, GL_KEEP, GL_REPLACE);
	C(glColor3f, 1, 0, 0); quad(-1, -1, 0, 1);
	C(glStencilFunc, GL_EQUAL, 1, 0xff); C(glStencilOp, GL_KEEP, GL_KEEP, GL_KEEP);
	C(glColor3f, 0, 1, 0); quad(-1, -1, 1, 1);
	C(aglSwapBuffers, sctx);
	C(glGetError);	// The picture goes in at the next call; see the swap notes above
	expect("stencil: drawn where the stencil is 1", sw, 16, 32, 0x00ff00);
	expect("stencil: not where it is 0", sw, 48, 32, 0x000000);

	// Left 2, right 1 after an INCR. A colour clear between draws (a new
	// pass) keeps the stencil: EQUAL 2 draws on the left only
	C(glStencilFunc, GL_ALWAYS, 0, 0xff); C(glStencilOp, GL_KEEP, GL_KEEP, GL_INCR);
	C(glColor3f, 0, 0, 1); quad(-1, -1, 1, 1);
	C(glClearColor, 0, 0, 0, 1); C(glClear, GL_COLOR_BUFFER_BIT);
	C(glStencilFunc, GL_EQUAL, 2, 0xff); C(glStencilOp, GL_KEEP, GL_KEEP, GL_KEEP);
	C(glColor3f, 1, 1, 0); quad(-1, -1, 1, 1);
	C(aglSwapBuffers, sctx);
	C(glGetError);	// The picture goes in at the next call; see the swap notes above
	expect("stencil: kept across a colour clear and a pass", sw, 16, 32, 0xffff00);
	expect("stencil: INCR left the right half at 1", sw, 48, 32, 0x000000);

	// A write mask of 0 leaves the stencil alone
	C(glClearColor, 0, 0, 0, 1); C(glClear, GL_COLOR_BUFFER_BIT);
	C(glStencilMask, 0); C(glStencilFunc, GL_ALWAYS, 7, 0xff); C(glStencilOp, GL_KEEP, GL_KEEP, GL_REPLACE);
	C(glColor3f, 1, 0, 1); quad(-1, -1, 1, 1);
	C(glStencilMask, 0xff);
	C(glClear, GL_COLOR_BUFFER_BIT);
	C(glStencilFunc, GL_EQUAL, 2, 0xff); C(glStencilOp, GL_KEEP, GL_KEEP, GL_KEEP);
	C(glColor3f, 0, 1, 1); quad(-1, -1, 1, 1);
	C(aglSwapBuffers, sctx);
	C(glGetError);	// The picture goes in at the next call; see the swap notes above
	expect("stencil: write mask 0 keeps the stencil", sw, 16, 32, 0x00ffff);

	// glClear of the stencil, whole: nothing is 2 any more
	C(glClearColor, 0, 0, 0, 1); C(glClearStencil, 0);
	C(glClear, GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	C(glColor3f, 1, 1, 1); quad(-1, -1, 1, 1);
	C(aglSwapBuffers, sctx);
	C(glGetError);	// The picture goes in at the next call; see the swap notes above
	expect("stencil: a clear sets it to the clear value", sw, 16, 32, 0x000000);

	// Partial write mask: the clear keeps the high nibble, 0xf0 | 0x05
	C(glStencilFunc, GL_ALWAYS, 0xf0, 0xff); C(glStencilOp, GL_KEEP, GL_KEEP, GL_REPLACE);
	C(glColor3f, 0, 0, 0); quad(-1, -1, 1, 1);
	C(glStencilMask, 0x0f); C(glClearStencil, 5);
	C(glClear, GL_STENCIL_BUFFER_BIT);
	C(glStencilMask, 0xff);
	expect_value("stencil: clear value queried", (C(glGetIntegerv, GL_STENCIL_CLEAR_VALUE, out), ReadMacInt32(out)), 5);
	C(glClearColor, 0, 0, 0, 1); C(glClear, GL_COLOR_BUFFER_BIT);
	C(glStencilFunc, GL_EQUAL, 0xf5, 0xff); C(glStencilOp, GL_KEEP, GL_KEEP, GL_KEEP);
	C(glColor3f, 0, 1, 0); quad(-1, -1, 1, 1);
	C(aglSwapBuffers, sctx);
	C(glGetError);	// The picture goes in at the next call; see the swap notes above
	expect("stencil: partial clear kept the high bits", sw, 48, 32, 0x00ff00);

	// REPLACE stores the whole reference, whatever the value mask; the
	// compare under a mask looks only at the masked bits
	C(glClearColor, 0, 0, 0, 1); C(glClearStencil, 0);
	C(glClear, GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	C(glStencilFunc, GL_ALWAYS, 0xf5, 0x0f); C(glStencilOp, GL_KEEP, GL_KEEP, GL_REPLACE);
	C(glColor3f, 0, 0, 1); quad(-1, -1, 1, 1);
	C(glStencilFunc, GL_EQUAL, 0xf5, 0xff); C(glStencilOp, GL_KEEP, GL_KEEP, GL_KEEP);
	C(glColor3f, 0, 1, 0); quad(-1, -1, 1, 1);
	C(aglSwapBuffers, sctx);
	C(glGetError);
	expect("REPLACE stored all of 0xf5 (green)", sw, 16, 32, 0x00ff00);
	C(glStencilFunc, GL_EQUAL, 0x05, 0x0f);
	C(glColor3f, 1, 0, 0); quad(-1, -1, 1, 1);
	C(aglSwapBuffers, sctx);
	C(glGetError);
	expect("compare under mask 0x0f passes (red)", sw, 48, 32, 0xff0000);

	// Stencil only: a draw with no colour written still writes the stencil
	C(glClearColor, 0, 0, 0, 1); C(glClearStencil, 0);
	C(glClear, GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	C(glColorMask, 0, 0, 0, 0);
	C(glStencilFunc, GL_ALWAYS, 3, 0xff); C(glStencilOp, GL_KEEP, GL_KEEP, GL_REPLACE);
	C(glColor3f, 1, 1, 1); quad(-1, -1, 0, 1);
	C(glColorMask, 1, 1, 1, 1);
	C(glStencilFunc, GL_EQUAL, 3, 0xff); C(glStencilOp, GL_KEEP, GL_KEEP, GL_KEEP);
	C(glColor3f, 1, 1, 0); quad(-1, -1, 1, 1);
	C(aglSwapBuffers, sctx);
	C(glGetError);
	expect("stencil only: the stencil was written (yellow)", sw, 16, 32, 0xffff00);
	expect("stencil only: and not on the right", sw, 48, 32, 0x000000);

	// Depth fails: the depth-fail operation runs. A blue quad nearer, then a
	// red one behind it with INCR on depth failure: the stencil is 1 everywhere
	C(glClearColor, 0, 0, 0, 1); C(glClearStencil, 0);
	C(glClear, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	C(glEnable, GL_DEPTH_TEST); C(glDepthFunc, GL_LESS);
	C(glStencilFunc, GL_ALWAYS, 0, 0xff); C(glStencilOp, GL_KEEP, GL_KEEP, GL_KEEP);
	C(glColor3f, 0, 0, 1); quad(-1, -1, 1, 1, -0.5f);
	C(glStencilOp, GL_KEEP, GL_INCR, GL_KEEP);
	C(glColor3f, 1, 0, 0); quad(-1, -1, 1, 1, 0.5f);
	C(glDisable, GL_DEPTH_TEST);
	C(glStencilFunc, GL_EQUAL, 1, 0xff); C(glStencilOp, GL_KEEP, GL_KEEP, GL_KEEP);
	C(glColor3f, 0, 1, 0); quad(-1, -1, 1, 1);
	C(aglSwapBuffers, sctx);
	C(glGetError);
	expect("depth fail: the depth-fail operation ran (left)", sw, 16, 32, 0x00ff00);
	expect("depth fail: and on the right", sw, 48, 32, 0x00ff00);

	// Compare directions: 1 on the left, 0 on the right. GREATER 0 draws
	// nowhere; LESS 0 draws where the stencil is 1
	C(glClearColor, 0, 0, 0, 1); C(glClearStencil, 0);
	C(glClear, GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	C(glStencilFunc, GL_ALWAYS, 1, 0xff); C(glStencilOp, GL_KEEP, GL_KEEP, GL_REPLACE);
	C(glColor3f, 1, 1, 1); quad(-1, -1, 0, 1);
	C(glStencilFunc, GL_GREATER, 0, 0xff); C(glStencilOp, GL_KEEP, GL_KEEP, GL_KEEP);
	C(glColor3f, 1, 0, 0); quad(-1, -1, 1, 1);
	C(aglSwapBuffers, sctx);
	C(glGetError);
	expect("GREATER 0 against 1 draws nowhere (left stays white)", sw, 16, 32, 0xffffff);
	expect("GREATER 0 against 0 draws nowhere (right black)", sw, 48, 32, 0x000000);
	C(glStencilFunc, GL_LESS, 0, 0xff);
	C(glColor3f, 1, 0, 0); quad(-1, -1, 1, 1);
	C(aglSwapBuffers, sctx);
	C(glGetError);
	expect("LESS 0 against 1 draws (left red)", sw, 16, 32, 0xff0000);
	expect("LESS 0 against 0 does not (right black)", sw, 48, 32, 0x000000);

	// Queries
	C(glStencilFunc, GL_LEQUAL, 3, 0x0f);
	C(glGetIntegerv, GL_STENCIL_FUNC, out);
	expect_value("stencil: GL_STENCIL_FUNC", ReadMacInt32(out), GL_LEQUAL);
	C(glGetIntegerv, GL_STENCIL_REF, out);
	expect_value("stencil: GL_STENCIL_REF", ReadMacInt32(out), 3);
	C(glGetIntegerv, GL_STENCIL_VALUE_MASK, out);
	expect_value("stencil: GL_STENCIL_VALUE_MASK", ReadMacInt32(out), 0x0f);
	C(glGetIntegerv, GL_STENCIL_WRITEMASK, out);
	expect_value("stencil: GL_STENCIL_WRITEMASK", ReadMacInt32(out), 0xff);
	expect_value("stencil: an unknown function is an invalid enum", (C(glStencilFunc, 0x1234, 0, 0xff), C(glGetError)),
		GL_INVALID_ENUM);
	expect_value("stencil: an unknown operation is an invalid enum", (C(glStencilOp, GL_INCR, 0x1234, GL_KEEP), C(glGetError)),
		GL_INVALID_ENUM);
	expect_value("stencil: glIsEnabled on", C(glIsEnabled, GL_STENCIL_TEST), 1);

	// Test off: the stencil is ignored and the picture is the plain one
	C(glDisable, GL_STENCIL_TEST);
	C(glStencilFunc, GL_EQUAL, 0, 0xff);
	C(glClearColor, 0, 0, 0, 1); C(glClear, GL_COLOR_BUFFER_BIT);
	C(glColor3f, 1, 1, 1); quad(-1, -1, 1, 1);
	C(aglSwapBuffers, sctx);
	C(glGetError);	// The picture goes in at the next call; see the swap notes above
	expect("stencil: off, the stencil is ignored", sw, 16, 32, 0xffffff);
	expect("stencil: off, on the right too", sw, 48, 32, 0xffffff);
	expect_value("stencil: GL_STENCIL_TEST off", (C(glGetIntegerv, GL_STENCIL_TEST, out), ReadMacInt32(out)), 0);

	reset_state();
	C(aglSetCurrentContext, 0);
	C(aglDestroyContext, sctx);
	C(aglDestroyPixelFormat, spix);
}

static void clear(float r, float g, float b)
{
	C(glClearColor, r, g, b, 1);
	C(glClear, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

// A texture of w by h RGBA texels for each level
static uint32 texture(int w, int h, std::initializer_list<std::vector<uint32> > levels, int min_filter = GL_NEAREST)
{
	const uint32 name = alloc(4);
	C(glGenTextures, 1, name);
	const uint32 t = ReadMacInt32(name);
	C(glBindTexture, GL_TEXTURE_2D, t);
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	int level = 0;
	for (const std::vector<uint32> &texels : levels) {
		const uint32 data = alloc(4 * w * h);
		for (int i = 0; i < w * h; i++)
			WriteMacInt32(data + 4 * i, texels[i % texels.size()]);	// RGBA bytes
		C(glTexImage2D, GL_TEXTURE_2D, level, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
		w = w > 1 ? w / 2 : 1;
		h = h > 1 ? h / 2 : 1;
		level++;
	}
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min_filter);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	return t;
}

// --- A floor in perspective ---
//
// A checkered floor that goes away from the eye, drawn in ways that OpenGL
// draws alike, and each pixel checked against the texel that the eye's ray
// through it meets. Engines that transform their own vertices hand OpenGL
// positions already projected and put 1/w in the texture coordinates' q;
// OpenGL interpolates s, t and q and divides at each pixel.

const int FW = 256, FH = 160;			// The window
const double F_TOP = (double)FH / FW;	// glFrustum(-1, 1, -F_TOP, F_TOP, F_NEAR, F_FAR)
const double F_NEAR = 1, F_FAR = 100;
const double F_X0 = -6, F_X1 = 6, F_Z0 = -1.5, F_Z1 = -30, F_Y = -1;	// The floor, in eye coordinates
const double F_S = 6, F_T = 14;			// Its texture coordinates at the far corner

// A corner of the floor: eye position, clip coordinates and texture coordinates
struct FloorCorner { double ex, ez, c[4], s, t; };

static FloorCorner floor_corner(int i, double near = F_NEAR)
{
	static const double xs[4] = {F_X0, F_X1, F_X1, F_X0}, zs[4] = {F_Z0, F_Z0, F_Z1, F_Z1};
	FloorCorner v;
	v.ex = xs[i];
	v.ez = zs[i];
	v.c[0] = F_NEAR * v.ex;
	v.c[1] = F_NEAR * F_Y / F_TOP;
	v.c[2] = (-(F_FAR + near) * v.ez - 2 * F_FAR * near) / (F_FAR - near);	// A farther near plane cuts the floor
	v.c[3] = -v.ez;
	v.s = i == 1 || i == 2 ? F_S : 0;
	v.t = i >= 2 ? F_T : 0;
	return v;
}

// The pixels of a window into a PPM file in the folder GLTEST_PICTURES names
static void save_picture(const Port &p, const char *name)
{
	const char *dir = getenv("GLTEST_PICTURES");
	if (!dir || !*dir)
		return;
	char path[1024];
	snprintf(path, sizeof(path), "%s/%s.ppm", dir, name);
	FILE *f = fopen(path, "wb");
	if (!f)
		return;
	fprintf(f, "P6\n%d %d\n255\n", p.w, p.h);
	for (int y = 0; y < p.h; y++)
		for (int x = 0; x < p.w; x++) {
			const uint32 c = pixel(p, x, y);
			const uint8 rgb[3] = {(uint8)(c >> 16), (uint8)(c >> 8), (uint8)c};
			fwrite(rgb, 1, 3, f);
		}
	fclose(f);
}

// Where the eye's ray through the centre of pixel x, y (y down) meets the
// floor, in texture coordinates; false if it misses or lands near an edge
static bool floor_texcoords(int x, int y, double &s, double &t, double &wy, double near = F_NEAR)
{
	const double nx = 2 * (x + 0.5) / FW - 1, ny = 2 * (FH - y - 0.5) / FH - 1;
	wy = FH - y - 0.5;
	if (ny >= 0)
		return false;
	const double k = F_Y / (ny * F_TOP);		// The ray is (nx, ny * F_TOP, -1) times k
	const double ex = k * nx, ez = -k;
	const double margin = 0.05;
	const double z0 = -near < F_Z0 ? -near : F_Z0;
	if (ex < F_X0 + margin || ex > F_X1 - margin || ez > z0 - margin || ez < F_Z1 + margin)
		return false;
	s = (ex - F_X0) / (F_X1 - F_X0) * F_S;
	t = (ez - F_Z0) / (F_Z1 - F_Z0) * F_T;
	return true;
}

// The floor drawn by the caller against the checker of 2 by 2 texels: how
// many of the pixels away from texel edges show the wrong texel
static void check_floor(const Port &p, const char *what, const char *picture, double near = F_NEAR)
{
	int compared = 0, wrong = 0;
	for (int y = 0; y < FH; y++)
		for (int x = 0; x < FW; x++) {
			double s, t, wy;
			if (!floor_texcoords(x, y, s, t, wy, near))
				continue;
			const double u = s * 2, v = t * 2;			// In texels
			const double fu = u - floor(u), fv = v - floor(v);
			const double eps = 0.05;
			if (fu < eps || fu > 1 - eps || fv < eps || fv > 1 - eps)
				continue;
			const bool white = (((int)floor(u) + (int)floor(v)) & 1) == 0;
			const uint32 got = pixel(p, x, y);
			compared++;
			if (got != (white ? 0xffffffu : 0x000000u))
				wrong++;
		}
	checks++;
	const bool ok = compared > 1000 && wrong * 200 <= compared;		// At most 0.5%
	printf("%s  %-46s %d of %d pixels wrong%s\n", ok ? "ok  " : "FAIL", what, wrong, compared, ok ? "" : " (wrong)");
	if (!ok)
		failures++;
	save_picture(p, picture);
}

// A floor drawn as (b) draws it, with a 1 by 1 texture bound, its near
// corners coloured near_col and its far ones far_col. With no projection w
// is 1, so OpenGL interpolates the colours straight across the screen, and
// the pixels should run from want_near to want_far (0xrrggbb) likewise. The
// shaders divide out the q that interpolates the texture coordinates (see
// projective() in gl_primitive.cpp). far_q replaces q at the far corners,
// when given.
static void floor_colours(uint32 ctx, const Port &fp, const char *what, const char *picture,
	const float *near_col, const float *far_col, uint32 want_near, uint32 want_far,
	double near = F_NEAR, double far_q = 0)
{
	clear(0, 0, 0);
	C(glBegin, GL_QUADS);
	for (int i = 0; i < 4; i++) {
		const FloorCorner v = floor_corner(i, near);
		const double q = 1 / v.c[3], tq = i >= 2 && far_q ? far_q : q;
		const float *col = i < 2 ? near_col : far_col;
		C(glColor4f, col[0], col[1], col[2], col[3]);
		C(glTexCoord4f, (float)(v.s * tq), (float)(v.t * tq), 0.0f, (float)tq);
		C(glVertex3f, (float)(v.c[0] * q), (float)(v.c[1] * q), (float)(v.c[2] * q));
	}
	C(glEnd);
	C(aglSwapBuffers, ctx);

	const FloorCorner n = floor_corner(0, near), f = floor_corner(3, near);
	const double yn = (n.c[1] / n.c[3] + 1) * FH / 2, yf = (f.c[1] / f.c[3] + 1) * FH / 2;
	int compared = 0, worst = 0;
	double sum = 0;
	for (int y = 0; y < FH; y++)
		for (int x = 0; x < FW; x++) {
			double s, t, wy;
			if (!floor_texcoords(x, y, s, t, wy, near))
				continue;
			const double k = (wy - yn) / (yf - yn);
			const uint32 got = pixel(fp, x, y);
			int d = 0;
			for (int shift = 0; shift < 24; shift += 8) {
				const double a = (want_near >> shift) & 0xff, b = (want_far >> shift) & 0xff;
				const int e = abs((int)((got >> shift) & 0xff) - (int)lround(a + (b - a) * k));
				d = e > d ? e : d;
			}
			worst = d > worst ? d : worst;
			sum += d;
			compared++;
		}
	const bool ok = compared > 1000 && worst <= 2;
	checks++;
	if (!ok)
		failures++;
	printf("%s  %-46s %d pixels: off by %.1f on average, %d at most%s\n", ok ? "ok  " : "FAIL",
		what, compared, compared ? sum / compared : 0.0, worst, ok ? "" : " (wrong)");
	save_picture(fp, picture);
}

static void floor_tests(uint32 ctx)
{
	Port fp = make_port(200, 250, FW, FH);
	C(aglSetDrawable, ctx, fp.port);
	reset_state();
	C(glViewport, 0, 0, FW, FH);
	const uint32 checker = texture(2, 2, {{0xffffffff, 0x000000ff, 0x000000ff, 0xffffffff}});
	C(glEnable, GL_TEXTURE_2D);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);

	// (a) As most programs draw: glFrustum and the floor in eye coordinates
	clear(0, 0, 1);
	C(glMatrixMode, GL_PROJECTION);
	C(glFrustum, -1.0, 1.0, -F_TOP, F_TOP, F_NEAR, F_FAR);
	C(glMatrixMode, GL_MODELVIEW);
	C(glBegin, GL_QUADS);
	for (int i = 0; i < 4; i++) {
		const FloorCorner v = floor_corner(i);
		C(glTexCoord2f, (float)v.s, (float)v.t);
		C(glVertex3f, (float)v.ex, (float)F_Y, (float)v.ez);
	}
	C(glEnd);
	C(aglSwapBuffers, ctx);
	check_floor(fp, "floor (a): glFrustum", "floor-a-frustum");
	C(glMatrixMode, GL_PROJECTION); C(glLoadIdentity);
	C(glMatrixMode, GL_MODELVIEW);

	// (a2) Clip coordinates given whole, w and all, with no projection
	clear(0, 0, 1);
	C(glBegin, GL_QUADS);
	for (int i = 0; i < 4; i++) {
		const FloorCorner v = floor_corner(i);
		C(glTexCoord2f, (float)v.s, (float)v.t);
		C(glVertex4f, (float)v.c[0], (float)v.c[1], (float)v.c[2], (float)v.c[3]);
	}
	C(glEnd);
	C(aglSwapBuffers, ctx);
	check_floor(fp, "floor (a2): glVertex4f with w", "floor-a2-vertex4");

	// (b) Projected vertices, with 1/w in q
	clear(0, 0, 1);
	C(glBegin, GL_QUADS);
	for (int i = 0; i < 4; i++) {
		const FloorCorner v = floor_corner(i);
		const double q = 1 / v.c[3];
		C(glTexCoord4f, (float)(v.s * q), (float)(v.t * q), 0.0f, (float)q);
		C(glVertex3f, (float)(v.c[0] * q), (float)(v.c[1] * q), (float)(v.c[2] * q));
	}
	C(glEnd);
	C(aglSwapBuffers, ctx);
	check_floor(fp, "floor (b): glTexCoord4f, q = 1/w", "floor-b-texcoord4");

	// (b) cut by the near plane, so that clipping makes vertices between
	// the given ones, then with s, t and q all negated, which changes nothing
	for (int negate = 0; negate < 2; negate++) {
		const double near = 3, sign = negate ? -1 : 1;
		clear(0, 0, 1);
		C(glBegin, GL_QUADS);
		for (int i = 0; i < 4; i++) {
			const FloorCorner v = floor_corner(i, near);
			const double q = 1 / v.c[3];
			C(glTexCoord4f, (float)(sign * v.s * q), (float)(sign * v.t * q), 0.0f, (float)(sign * q));
			C(glVertex3f, (float)(v.c[0] * q), (float)(v.c[1] * q), (float)(v.c[2] * q));
		}
		C(glEnd);
		C(aglSwapBuffers, ctx);
		check_floor(fp, negate ? "floor (b): clipped, s, t and q negated" : "floor (b): clipped by the near plane",
			negate ? "floor-b-negated" : "floor-b-clipped", near);
	}

	// (c) The same from arrays
	{
		const uint32 xyz = alloc(4 * 3 * 4), stq = alloc(4 * 4 * 4);
		for (int i = 0; i < 4; i++) {
			const FloorCorner v = floor_corner(i);
			const double q = 1 / v.c[3];
			const float pos[3] = {(float)(v.c[0] * q), (float)(v.c[1] * q), (float)(v.c[2] * q)};
			const float tex[4] = {(float)(v.s * q), (float)(v.t * q), 0, (float)q};
			for (int k = 0; k < 3; k++) { uint32 u; memcpy(&u, &pos[k], 4); WriteMacInt32(xyz + 12 * i + 4 * k, u); }
			for (int k = 0; k < 4; k++) { uint32 u; memcpy(&u, &tex[k], 4); WriteMacInt32(stq + 16 * i + 4 * k, u); }
		}
		clear(0, 0, 1);
		C(glVertexPointer, 3, GL_FLOAT, 0, xyz);
		C(glTexCoordPointer, 4, GL_FLOAT, 0, stq);
		C(glEnableClientState, GL_VERTEX_ARRAY);
		C(glEnableClientState, GL_TEXTURE_COORD_ARRAY);
		C(glDrawArrays, GL_QUADS, 0, 4);
		C(glDisableClientState, GL_TEXTURE_COORD_ARRAY);
		C(glDisableClientState, GL_VERTEX_ARRAY);
		C(aglSwapBuffers, ctx);
		check_floor(fp, "floor (c): arrays of 4 texture coordinates", "floor-c-arrays");
	}

	// (e) q from the texture matrix: r goes to q
	clear(0, 0, 1);
	C(glMatrixMode, GL_TEXTURE);
	C(glLoadMatrixf, put_floats({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0}));
	C(glMatrixMode, GL_MODELVIEW);
	C(glBegin, GL_QUADS);
	for (int i = 0; i < 4; i++) {
		const FloorCorner v = floor_corner(i);
		const double q = 1 / v.c[3];
		C(glTexCoord3f, (float)(v.s * q), (float)(v.t * q), (float)q);
		C(glVertex3f, (float)(v.c[0] * q), (float)(v.c[1] * q), (float)(v.c[2] * q));
	}
	C(glEnd);
	C(aglSwapBuffers, ctx);
	check_floor(fp, "floor (e): q from the texture matrix", "floor-e-texmatrix");
	C(glMatrixMode, GL_TEXTURE); C(glLoadIdentity);
	C(glMatrixMode, GL_MODELVIEW);

	// (d) Colours as (b) draws them, through each way the texture
	// environment takes them, and cut by the near plane
	const float red[4] = {1, 0, 0, 1}, blue[4] = {0, 0, 1, 1}, green[4] = {0, 1, 0, 1};
	const float opaque[4] = {1, 1, 1, 1}, clear_white[4] = {1, 1, 1, 0};
	texture(1, 1, {{0xffffffff}});
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	floor_colours(ctx, fp, "floor (d): colours, MODULATE", "floor-d-colours", red, blue, 0xff0000, 0x0000ff);
	floor_colours(ctx, fp, "floor (d): colours, clipped", "floor-d-clipped", red, blue, 0xff0000, 0x0000ff, 3);
	C(glEnable, GL_BLEND);
	C(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	floor_colours(ctx, fp, "floor (d): alpha, blended over black", "floor-d-alpha", opaque, clear_white, 0xffffff, 0x000000);
	C(glDisable, GL_BLEND);
	texture(1, 1, {{0xffffff40}});				// A quarter white over the vertex colour
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL);
	floor_colours(ctx, fp, "floor (d): colours, DECAL", "floor-d-decal", red, blue, 0xff4040, 0x4040ff);
	texture(1, 1, {{0x000000ff}});				// The vertex colour added to black
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_ADD);
	floor_colours(ctx, fp, "floor (d): colours, ADD", "floor-d-add", red, blue, 0xff0000, 0x0000ff);

	// q down to 1e-35 of the near one at the far edge: 1/q is too large for
	// the colours to be multiplied by it, and they stay as they are
	texture(1, 1, {{0xffffffff}});
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	floor_colours(ctx, fp, "floor (d): q from 1 to 1e-35", "floor-d-tiny-q", green, green, 0x00ff00, 0x00ff00, F_NEAR, 1e-35);

	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	reset_state();
	(void)checker;
}

// --- Display lists ---

// Writes floats at a guest address, as the program would
static void set_floats(uint32 at, std::initializer_list<float> v)
{
	for (float x : v) {
		uint32 u;
		memcpy(&u, &x, 4);
		WriteMacInt32(at, u);
		at += 4;
	}
}

// Left half of the window: x from -1 to 0. Right half: 0 to 1. Each list
// is made, run and checked in a frame of its own.
static uint32 put_doubles(std::initializer_list<double> v)
{
	const uint32 a = alloc(8 * v.size());
	uint32 p = a;
	for (double x : v) {
		uint64 bits;
		memcpy(&bits, &x, 8);
		WriteMacInt32(p, (uint32)(bits >> 32));
		WriteMacInt32(p + 4, (uint32)bits);
		p += 8;
	}
	return a;
}

static float read_float(uint32 at)
{
	const uint32 u = ReadMacInt32(at);
	float f;
	memcpy(&f, &u, 4);
	return f;
}

static void display_list_tests(uint32 ctx)
{
	Port dl = make_port(120, 80, 64, 64);
	expect_value("display lists: aglSetDrawable", C(aglSetDrawable, ctx, dl.port), 1);
	reset_state();
	C(glGetError);

	// Names: glGenLists reserves them, and a reserved name is a list at once,
	// an empty one, as Apple's OpenGL 1.2.4 has it
	const uint32 base = C(glGenLists, 3);
	expect_value("glGenLists(3) gives a name", base != 0, 1);
	expect_value("glGenLists(0) gives 0", C(glGenLists, 0), 0);
	expect_value("a reserved name is a list", C(glIsList, base), GL_TRUE);
	C(glNewList, base, GL_COMPILE);
	C(glEndList);
	expect_value("a made list is a list", C(glIsList, base), GL_TRUE);
	expect_value("a name not reserved is not", C(glIsList, base + 3), GL_FALSE);
	expect_value("glGenLists does not hand out a name twice", C(glGenLists, 1) != base, 1);
	const uint32 L0 = C(glGenLists, 12);		// Names for the rest of the tests
	expect_value("names for the tests", L0 != 0, 1);
	C(glGetError);

	// Errors
	C(glEndList);
	expect_value("glEndList outside a list: INVALID_OPERATION", C(glGetError), 0x502);
	C(glNewList, 0, GL_COMPILE);
	expect_value("glNewList(0): INVALID_VALUE", C(glGetError), GL_INVALID_VALUE);
	C(glNewList, L0 + 12, 0x1234);
	expect_value("glNewList with a bad mode: INVALID_ENUM", C(glGetError), GL_INVALID_ENUM);
	expect_value("...and the name is not made", C(glIsList, L0 + 12), GL_FALSE);
	C(glNewList, L0 + 11, GL_COMPILE);
	C(glNewList, L0 + 10, GL_COMPILE);
	expect_value("glNewList inside a list: INVALID_OPERATION", C(glGetError), 0x502);
	C(glEndList);
	C(glDeleteLists, L0, -1);
	expect_value("negative range to glDeleteLists: INVALID_VALUE", C(glGetError), GL_INVALID_VALUE);
	expect_value("glGenLists(-1) gives 0", C(glGenLists, -1), 0);
	expect_value("...INVALID_VALUE", C(glGetError), GL_INVALID_VALUE);

	// GL_COMPILE: the calls are kept, not run, and do not change the state
	C(glNewList, L0, GL_COMPILE);
	C(glColor3f, 1, 0, 0);
	quad(-1, -1, 0, 1);
	C(glEndList);
	clear(0, 0, 1);
	quad(0, -1, 1, 1);				// The current colour is still white
	C(aglSwapBuffers, ctx);
	GLVBL();
	expect("compiled, not run: the left half is untouched", dl, 10, 10, 0x0000ff);
	expect("compiled: the colour is still white", dl, 50, 10, 0xffffff);

	clear(0, 0, 1);
	C(glCallList, L0);
	C(aglSwapBuffers, ctx);
	GLVBL();
	expect("glCallList runs the list: red on the left", dl, 10, 10, 0xff0000);
	expect("...and what it set stays: the right half is blue", dl, 50, 10, 0x0000ff);

	// GL_COMPILE_AND_EXECUTE: drawn while it is made, and again when run
	clear(1, 0, 1);
	C(glNewList, L0 + 1, GL_COMPILE_AND_EXECUTE);
	C(glColor3f, 0, 1, 0);
	quad(0, -1, 1, 1);
	C(glEndList);
	C(aglSwapBuffers, ctx);
	GLVBL();
	expect("compile and execute: drawn while it is made", dl, 50, 10, 0x00ff00);
	expect("...and the left half is the clear colour", dl, 10, 10, 0xff00ff);
	clear(1, 1, 0);
	C(glColor3f, 0, 0, 1);
	C(glCallList, L0 + 1);
	C(aglSwapBuffers, ctx);
	GLVBL();
	expect("replayed list sets its own colour: right half green", dl, 50, 10, 0x00ff00);
	expect("...and the left half stays yellow", dl, 10, 10, 0xffff00);

	// A list that calls a list, made while the other is made
	C(glNewList, L0 + 2, GL_COMPILE);
	C(glCallList, L0);
	C(glCallList, L0 + 1);
	C(glEndList);
	clear(0, 0, 0);
	C(glCallList, L0 + 2);
	C(aglSwapBuffers, ctx);
	GLVBL();
	expect("nested list: red on the left", dl, 10, 10, 0xff0000);
	expect("...green on the right", dl, 50, 10, 0x00ff00);

	// Vertex arrays are copied when their list is made: the program may
	// change its data after that. The strip covers the left half.
	const uint32 coords = put_floats({-1, -1, 0, -1, -1, 1, 0, 1});
	C(glVertexPointer, 2, GL_FLOAT, 0, coords);
	C(glEnableClientState, GL_VERTEX_ARRAY);
	C(glNewList, L0 + 3, GL_COMPILE);
	C(glColor3f, 1, 1, 0);
	C(glDrawArrays, GL_TRIANGLE_STRIP, 0, 4);
	C(glEndList);
	const uint32 indices = put_bytes({0, 1, 2, 3});
	C(glNewList, L0 + 4, GL_COMPILE);
	C(glColor3f, 0, 1, 1);
	C(glDrawElements, GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, indices);
	C(glEndList);
	set_floats(coords, {0, -1, 1, -1, 0, 1, 1, 1});		// The right half, now
	clear(0, 0, 1);
	C(glCallList, L0 + 3);
	C(aglSwapBuffers, ctx);
	GLVBL();
	expect("glDrawArrays in a list: the data as it was", dl, 10, 10, 0xffff00);
	expect("...and the right half stays blue", dl, 50, 10, 0x0000ff);
	clear(0, 0, 1);
	C(glCallList, L0 + 4);
	C(aglSwapBuffers, ctx);
	GLVBL();
	expect("glDrawElements in a list: the data as it was", dl, 10, 10, 0x00ffff);
	expect("...and the right half stays blue", dl, 50, 10, 0x0000ff);
	C(glDisableClientState, GL_VERTEX_ARRAY);

	// glCallLists with bytes for names, from the list base
	C(glNewList, L0 + 6, GL_COMPILE);
	C(glColor3f, 1, 0, 0);
	quad(-1, -1, 0, 1);
	C(glEndList);
	C(glNewList, L0 + 7, GL_COMPILE);
	C(glColor3f, 0, 1, 0);
	quad(0, -1, 1, 1);
	C(glEndList);
	C(glListBase, L0 + 6);
	const uint32 names = put_bytes({0, 1});
	clear(0, 0, 1);
	C(glCallLists, 2, GL_UNSIGNED_BYTE, names);
	C(aglSwapBuffers, ctx);
	GLVBL();
	expect("glCallLists from the list base: red on the left", dl, 10, 10, 0xff0000);
	expect("...green on the right", dl, 50, 10, 0x00ff00);

	// The names a list calls with are copied too
	C(glNewList, L0 + 8, GL_COMPILE);
	C(glCallLists, 2, GL_UNSIGNED_BYTE, names);
	C(glEndList);
	WriteMacInt8(names, 1);		// The program changes its names after the list is made
	WriteMacInt8(names + 1, 1);
	clear(0, 0, 1);
	C(glCallList, L0 + 8);
	C(aglSwapBuffers, ctx);
	GLVBL();
	expect("names copied when made: red on the left", dl, 10, 10, 0xff0000);
	expect("...green on the right", dl, 50, 10, 0x00ff00);
	C(glListBase, 0);

	// Data of an immediate call with a pointer, copied when made
	const uint32 colour = put_floats({0, 0, 1});
	C(glNewList, L0 + 10, GL_COMPILE);
	C(glColor3fv, colour);
	quad(-1, -1, 0, 1);
	C(glEndList);
	set_floats(colour, {0, 1, 0});
	clear(1, 1, 1);
	C(glCallList, L0 + 10);
	C(aglSwapBuffers, ctx);
	GLVBL();
	expect("glColor3fv in a list: blue as it was", dl, 10, 10, 0x0000ff);
	expect("...the right half stays white", dl, 50, 10, 0xffffff);

	// A texture image in a list, copied when made: magenta texels, then
	// cyan written over them
	const uint32 texels = alloc(16);
	for (int i = 0; i < 4; i++) {
		WriteMacInt8(texels + 4 * i, 0xff);
		WriteMacInt8(texels + 4 * i + 1, 0);
		WriteMacInt8(texels + 4 * i + 2, 0xff);
		WriteMacInt8(texels + 4 * i + 3, 0xff);
	}
	const uint32 tname = alloc(4);
	C(glGenTextures, 1, tname);
	C(glBindTexture, GL_TEXTURE_2D, ReadMacInt32(tname));
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	C(glEnable, GL_TEXTURE_2D);
	C(glNewList, L0 + 9, GL_COMPILE);
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	quad(-1, -1, 0, 1);
	C(glEndList);
	for (int i = 0; i < 4; i++) {
		WriteMacInt8(texels + 4 * i, 0);
		WriteMacInt8(texels + 4 * i + 1, 0xff);
		WriteMacInt8(texels + 4 * i + 2, 0xff);
	}
	clear(0, 0, 1);
	C(glCallList, L0 + 9);
	C(aglSwapBuffers, ctx);
	GLVBL();
	expect("glTexImage2D in a list: the texels as they were", dl, 10, 10, 0xff00ff);
	expect("...and the right half stays blue", dl, 50, 10, 0x0000ff);
	C(glDisable, GL_TEXTURE_2D);

	// Deleted lists do nothing
	C(glNewList, L0 + 5, GL_COMPILE);
	C(glColor3f, 1, 0, 0);
	quad(-1, -1, 0, 1);
	C(glEndList);
	C(glDeleteLists, L0 + 5, 1);
	expect_value("a deleted list is not a list", C(glIsList, L0 + 5), GL_FALSE);
	clear(0, 0, 1);
	C(glCallList, L0 + 5);
	C(aglSwapBuffers, ctx);
	GLVBL();
	expect("a deleted list does nothing", dl, 10, 10, 0x0000ff);

	// A clip plane in a list: its equation is copied when the list is made
	const uint32 plane = put_doubles({1, 0, 0, 0});		// Keeps x >= 0
	C(glNewList, L0 + 12, GL_COMPILE);
	C(glEnable, GL_CLIP_PLANE0);
	C(glClipPlane, GL_CLIP_PLANE0, plane);
	C(glColor3f, 1, 0, 0);
	quad(-1, -1, 1, 1);
	C(glDisable, GL_CLIP_PLANE0);
	C(glEndList);
	WriteMacInt32(plane, 0xbff00000);	// -1, the high word, now: keeps x <= 0
	WriteMacInt32(plane + 4, 0);
	clear(0, 0, 1);
	C(glCallList, L0 + 12);
	C(aglSwapBuffers, ctx);
	GLVBL();
	expect("clip plane in a list: the right half, as made", dl, 50, 10, 0xff0000);
	expect("...and the left half is clipped", dl, 10, 10, 0x0000ff);

	// Texture generation in a list: the plane is copied when the list is made
	const uint32 gen = put_floats({0.25f, 0, 0, 0});
	C(glNewList, L0 + 13, GL_COMPILE);
	C(glTexGenfv, GL_S_COORD, GL_OBJECT_PLANE, gen);
	C(glEndList);
	set_floats(gen, {0.75f, 0, 0, 0});
	C(glCallList, L0 + 13);
	const uint32 back = alloc(16);
	C(glGetTexGenfv, GL_S_COORD, GL_OBJECT_PLANE, back);
	char what[80];
	snprintf(what, sizeof(what), "texgen in a list: the plane as made (%.2f)", read_float(back));
	expect_value(what, read_float(back) == 0.25f, 1);
	C(glTexGenfv, GL_S_COORD, GL_OBJECT_PLANE, put_floats({1, 0, 0, 0}));

	C(glGetError);
	reset_state();
}

// --- Raster images: glDrawPixels, glBitmap, glRasterPos and glPixelZoom ---

// One pixel of the target, read back with glReadPixels, as 0xRRGGBB
static uint32 read_pixel(int x, int y)
{
	const uint32 buf = alloc(4);
	C(glReadPixels, x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, buf);
	return ReadMacInt8(buf) << 16 | ReadMacInt8(buf + 1) << 8 | ReadMacInt8(buf + 2);
}

static void expect_pixel(const char *what, int x, int y, uint32 want, int tolerance = 0)
{
	const uint32 got = read_pixel(x, y);
	checks++;
	bool ok = true;
	for (int shift = 0; shift < 24; shift += 8) {
		const int d = (int)((got >> shift) & 0xff) - (int)((want >> shift) & 0xff);
		if (d < -tolerance || d > tolerance)
			ok = false;
	}
	printf("%s  %-46s at %2d,%2d: %06x%s\n", ok ? "ok  " : "FAIL", what, x, y, got, ok ? "" : " (wrong)");
	if (!ok) {
		printf("      wanted %06x\n", want);
		failures++;
	}
}

// glReadPixels and glCopyPixels read back only the part of the picture they
// need, and nothing when the read-back before held it and nothing was drawn
// or cleared since (gpu::FinishRect). On the floor tests' window, FW by FH,
// which is still the drawable.
static void part_read_tests()
{
	printf("\nReading back a part of the picture\n");
	enum { GL_PACK_ALIGNMENT = 0xd05, GL_COLOR = 0x1800 };
	reset_state();
	C(glViewport, 0, 0, FW, FH);
	C(glMatrixMode, GL_PROJECTION); C(glLoadIdentity);
	C(glOrtho, 0, FW, 0, FH, -1, 1);		// Window coordinates, one unit a pixel
	C(glMatrixMode, GL_MODELVIEW); C(glLoadIdentity);
	C(glPixelStorei, GL_PACK_ALIGNMENT, 4);
	const uint32 RED = 0xff0000, BLUE = 0x0000ff, GREEN = 0x00ff00, YELLOW = 0xffff00;
	const int MID = FW / 2;
	clear(0, 0, 1);
	C(glColor3f, 1, 0, 0);
	quad(0, 0, MID, FH);					// The left half red, the right blue
	expect_pixel("part: the right half, read first", MID + 70, 10, BLUE);
	expect_pixel("part: the left half, not in that read", 10, FH - 10, RED);
	expect_pixel("part: the same pixel again", 10, FH - 10, RED);
	expect_pixel("part: the bottom left corner", 0, 0, RED);
	expect_pixel("part: the top right corner", FW - 1, FH - 1, BLUE);

	// A block across the halves: in the GPU's download its rows are 64 pixels apart
	const uint32 block = alloc(5 * 3 * 4);
	C(glReadPixels, MID - 2, 20, 5, 3, GL_RGBA, GL_UNSIGNED_BYTE, block);
	int bad = 0;
	for (int j = 0; j < 3; j++)
		for (int i = 0; i < 5; i++)
			if ((ReadMacInt32(block + (j * 5 + i) * 4) >> 8) != (i < 2 ? RED : BLUE))
				bad++;
	expect_value("part: 5 by 3 across the halves, pixels wrong", bad, 0);
	expect_pixel("part: inside the block read last", MID - 1, 21, RED);
	expect_pixel("part: inside it, the other half", MID + 1, 22, BLUE);

	// Drawn on or cleared since: read again
	C(glColor3f, 0, 1, 0);
	quad(MID - 2, 20, MID + 2, 23);
	expect_pixel("part: drawn on since the last read", MID - 1, 21, GREEN);
	expect_pixel("part: drawn on, beside the drawing", MID + 3, 21, BLUE);
	clear(1, 1, 0);
	expect_pixel("part: cleared since the last read", MID - 1, 21, YELLOW);

	// Partly outside the window: the bytes of the pixels outside stay as they were
	const uint32 edge = alloc(4 * 4 * 4);
	Mac_memset(edge, 0x11, 4 * 4 * 4);
	C(glReadPixels, FW - 2, FH - 2, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, edge);
	int inside_bad = 0, outside_bad = 0;
	for (int j = 0; j < 4; j++)
		for (int i = 0; i < 4; i++) {
			const uint32 v = ReadMacInt32(edge + (j * 4 + i) * 4);
			if (i < 2 && j < 2)
				inside_bad += v != (YELLOW << 8 | 0xff);
			else
				outside_bad += v != 0x11111111;
		}
	expect_value("part: partly outside, pixels inside wrong", inside_bad, 0);
	expect_value("part: partly outside, bytes outside written", outside_bad, 0);
	const uint32 away = alloc(2 * 2 * 4);
	Mac_memset(away, 0x22, 2 * 2 * 4);
	C(glReadPixels, FW + 100, -50, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, away);
	expect_value("part: wholly outside, nothing written", ReadMacInt32(away) == 0x22222222 && ReadMacInt32(away + 12) == 0x22222222, 1);
	expect_value("part: wholly outside, no error", C(glGetError), 0);

	// The whole picture after a part, then a part of it, with nothing drawn between
	C(glColor3f, 1, 0, 0);
	quad(0, 0, 8, 8);
	expect_pixel("part: a corner drawn red", 1, 1, RED);
	const uint32 whole = alloc(FW * FH * 4);
	C(glReadPixels, 0, 0, FW, FH, GL_RGBA, GL_UNSIGNED_BYTE, whole);
	bad = 0;
	for (int y = 0; y < FH; y++)
		for (int x = 0; x < FW; x++)
			if ((ReadMacInt32(whole + (y * FW + x) * 4) >> 8) != (x < 8 && y < 8 ? RED : YELLOW))
				bad++;
	expect_value("part: then the whole picture, pixels wrong", bad, 0);
	expect_pixel("part: then a part of the whole", 7, 7, RED);
	expect_pixel("part: and one beside it", 8, 7, YELLOW);

	// glCopyPixels reads its source alone, wherever the last read was
	C(glRasterPos2i, 40, 40);
	C(glCopyPixels, 2, 2, 4, 4, GL_COLOR);
	expect_pixel("part: glCopyPixels's copy", 41, 41, RED);
	expect_pixel("part: beside glCopyPixels's copy", 45, 41, YELLOW);
	expect_value("part: glGetError after all that", C(glGetError), 0);
	reset_state();
}

static void raster_tests()
{
	reset_state();
	C(glMatrixMode, GL_PROJECTION); C(glLoadIdentity);
	C(glOrtho, 0, 64, 0, 64, -1, 1);		// Window coordinates, one unit a pixel
	C(glMatrixMode, GL_MODELVIEW); C(glLoadIdentity);
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 4);

	// Orientation: the first row of the image is the bottom one
	const uint32 img = put_bytes({255, 0, 0, 255,  0, 255, 0, 255,   0, 0, 255, 255,  255, 255, 255, 255});
	clear(0, 0, 0);
	C(glRasterPos2i, 4, 4);
	C(glDrawPixels, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, img);
	expect_pixel("glDrawPixels RGBA: bottom left is red", 4, 4, 0xff0000);
	expect_pixel("...bottom right green", 5, 4, 0x00ff00);
	expect_pixel("...top left blue", 4, 5, 0x0000ff);
	expect_pixel("...top right white", 5, 5, 0xffffff);

	// Zoom 2 from (10, 10): each pixel is a 2 by 2 block
	clear(0, 0, 0);
	C(glPixelZoom, 2.0f, 2.0f);
	C(glRasterPos2i, 10, 10);
	C(glDrawPixels, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, img);
	C(glPixelZoom, 1.0f, 1.0f);
	expect_pixel("zoom 2: block at the corner is red", 11, 11, 0xff0000);
	expect_pixel("...next block green", 12, 10, 0x00ff00);
	expect_pixel("...block above blue", 10, 12, 0x0000ff);
	expect_pixel("...far corner white", 13, 13, 0xffffff);

	// Zoom -1 in x: the image goes to the left of the raster position
	clear(0, 0, 0);
	C(glPixelZoom, -1.0f, 1.0f);
	C(glRasterPos2i, 20, 20);
	C(glDrawPixels, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, img);
	C(glPixelZoom, 1.0f, 1.0f);
	expect_pixel("zoom -1: pixel left of the position is red", 19, 20, 0xff0000);
	expect_pixel("...and the next to it green", 18, 20, 0x00ff00);

	// 5_6_5: one green pixel
	clear(0, 0, 0);
	C(glRasterPos2i, 40, 40);
	C(glDrawPixels, 1, 1, GL_RGB, 0x8363, put_bytes({0x07, 0xe0}));
	expect_pixel("glDrawPixels RGB 5_6_5: green", 40, 40, 0x00ff00);

	// Rounding: a position that comes out a little short of 7 still draws at 7
	clear(0, 0, 0);
	C(glRasterPos2i, 7, 7);
	C(glDrawPixels, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, put_bytes({255, 255, 255, 255}));
	expect_pixel("glRasterPos2i(7, 7): pixel drawn at 7,7", 7, 7, 0xffffff);
	expect_pixel("...and not at 6,6", 6, 6, 0x000000);

	// A position outside the clip volume is invalid: nothing is drawn
	clear(0, 0, 0);
	C(glRasterPos2i, 2000, 5);
	C(glDrawPixels, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, img);
	expect_pixel("invalid glRasterPos: nothing drawn", 4, 5, 0x000000);

	// The scissor box clips: 4 by 4 image pixels from (8, 8), the columns left of 10 stay black
	clear(0, 0, 0);
	C(glEnable, GL_SCISSOR_TEST);
	C(glScissor, 10, 0, 54, 64);
	C(glPixelZoom, 2.0f, 2.0f);
	C(glRasterPos2i, 8, 8);
	C(glDrawPixels, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, img);
	C(glPixelZoom, 1.0f, 1.0f);
	C(glDisable, GL_SCISSOR_TEST);
	expect_pixel("scissor: column left of the box stays black", 9, 8, 0x000000);
	expect_pixel("...and inside it, the next image column", 10, 8, 0x00ff00);

	// glBitmap: an 8 by 2 glyph, one bit a pixel, rows 1 byte apart. The bottom row sets the
	// leftmost pixel and the top row the rightmost; the raster colour is green.
	const uint32 glyph = put_bytes({0x80, 0x01});
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	clear(1, 0, 0);				// Red behind it: the clear bits must keep it
	C(glColor3f, 0, 1, 0);
	C(glRasterPos2i, 30, 30);
	C(glBitmap, 8, 2, 0.0f, 0.0f, 10.0f, 0.0f, glyph);
	expect_pixel("glBitmap: set bit is the raster colour", 30, 30, 0x00ff00);
	expect_pixel("...clear bit keeps what was there", 31, 30, 0xff0000);
	expect_pixel("...top row's set bit at the right", 37, 31, 0x00ff00);
	// The raster position moved by 10: the glyph comes again at x = 40
	C(glBitmap, 8, 2, 0.0f, 0.0f, 0.0f, 0.0f, glyph);
	expect_pixel("glBitmap: the raster position moved by xmove", 40, 30, 0x00ff00);
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 4);

	// Depth: the glyph's raster position is at depth 0.5, a quad behind it at 0.8. Its
	// clear bits write no depth, so the quad shows through them; its set bit does not.
	clear(1, 0, 0);
	C(glEnable, GL_DEPTH_TEST);
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	C(glColor3f, 0, 1, 0);
	C(glRasterPos3i, 50, 30, 0);
	C(glBitmap, 8, 2, 0.0f, 0.0f, 0.0f, 0.0f, glyph);
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 4);
	C(glColor3f, 0, 0, 1);
	quad(50, 30, 58, 32, -0.6f);		// glOrtho(-1, 1) takes z as -z: this is depth 0.8
	C(glDisable, GL_DEPTH_TEST);
	expect_pixel("depth: the quad shows through the clear bits", 51, 30, 0x0000ff);
	expect_pixel("...and the glyph's set bit stays in front", 50, 30, 0x00ff00);

	// Many small pictures in one frame, read only at the end: more than one texture's worth
	// of them (the emulator puts them side by side, about 4096 of 16 by 16 to a texture). Each
	// is a gradient that names its call. Cells 0 to 14 have their last picture before the
	// 4096th call, cell 15 after it; in turn with cell 15, a 37 by 29 picture, which leaves
	// the ends of the rows over, goes at the top right under it.
	clear(0, 0, 0);
	const uint32 cellpic = alloc(16 * 16 * 4), oddpic = alloc(37 * 29 * 4);
	auto paint = [](uint32 at, int w, int h, int n) {
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++) {
				const uint32 p = at + 4 * (y * w + x);
				WriteMacInt8(p, (uint8)(n * 37));
				WriteMacInt8(p + 1, (uint8)(x * 6));
				WriteMacInt8(p + 2, (uint8)(y * 8));
				WriteMacInt8(p + 3, 255);
			}
	};
	int last[16] = {0}, odd_last = -1;
	for (int n = 0; n < 4400; n++) {
		const int cell = n < 4096 ? n % 15 : 15;
		if (n >= 4096 && n % 3 == 0) {
			paint(oddpic, 37, 29, n);
			C(glRasterPos2i, 27, 35);
			C(glDrawPixels, 37, 29, GL_RGBA, GL_UNSIGNED_BYTE, oddpic);
			odd_last = n;
		}
		paint(cellpic, 16, 16, n);
		C(glRasterPos2i, (cell % 4) * 16, (cell / 4) * 16);
		C(glDrawPixels, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, cellpic);
		last[cell] = n;
	}
	bool cells_ok = true;
	int cells_checked = 0;
	for (int cell = 0; cell < 16; cell++) {
		const int x = (cell % 4) * 16, y = (cell / 4) * 16;
		if (cell != 15 && x + 15 >= 27 && y + 15 >= 35)
			continue;			// Under the 37 by 29 picture
		const int px[3][2] = {{0, 0}, {15, 0}, {7, 15}};
		for (int k = 0; k < 3; k++) {
			const uint32 want = (uint32)(uint8)(last[cell] * 37) << 16 | (px[k][0] * 6) << 8 | px[k][1] * 8;
			cells_checked++;
			if (read_pixel(x + px[k][0], y + px[k][1]) != want) {
				printf("      cell %d pixel %d,%d: %06x, wanted %06x\n", cell, px[k][0], px[k][1],
					read_pixel(x + px[k][0], y + px[k][1]), want);
				cells_ok = false;
			}
		}
	}
	checks++;
	if (!cells_ok)
		failures++;
	printf("%s  %d small pictures in a frame: %d pixels of the last in each cell\n", cells_ok ? "ok  " : "FAIL",
		4400, cells_checked);
	// Its pixels outside cell 15: the first, its first in the top row, and its 21st in the 13th
	const uint32 odd_red = (uint32)(uint8)(odd_last * 37) << 16;
	expect_pixel("...the 37 by 29 picture's first pixel", 27, 35, odd_red);
	expect_pixel("...its top left", 27, 63, odd_red | 28 * 8);
	expect_pixel("...and one inside", 47, 47, odd_red | (20 * 6) << 8 | 12 * 8);

	C(glColor3f, 1, 1, 1);
	C(glPixelZoom, 1.0f, 1.0f);
	reset_state();
}

// --- The fragments of pixel rectangles, and the polygon stipple ---
//
// OpenGL 1.2.1, 3.6.4 and 3.7: a fragment of glDrawPixels or glBitmap has the
// raster position's texture coordinates and distance, and is textured and
// fogged like any other. 3.5.2: the stipple takes fragments of polygons
// away by the window pixel alone.

static void expect_near(const char *what, int x, int y, uint32 want, int tolerance = 2)
{
	const uint32 got = read_pixel(x, y);
	int worst = 0;
	for (int k = 0; k < 24; k += 8)
		worst = std::max(worst, abs((int)((got >> k) & 255) - (int)((want >> k) & 255)));
	checks++;
	const bool ok = worst <= tolerance;
	printf("%s  %-58s at %2d,%2d: %06x%s\n", ok ? "ok  " : "FAIL", what, x, y, got, ok ? "" : " (wrong)");
	if (!ok) {
		printf("      wanted %06x\n", want);
		failures++;
	}
}

// --- The imaging subset: pixels through tables, a filter and the colour matrix ---

// The calls go as a PowerPC program passes them (eight words in registers
// for glSeparableFilter2D, a float among words for glConvolutionParameterf)
// and the pixels through the GPU; what each stage should give is worked
// out in tests/opengl/test_imaging.cpp
static void imaging_tests()
{
	reset_state();
	C(glMatrixMode, GL_PROJECTION); C(glLoadIdentity);
	C(glOrtho, 0, 64, 0, 64, -1, 1);
	C(glMatrixMode, GL_MODELVIEW); C(glLoadIdentity);
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	C(glPixelStorei, 0x0D05, 1);		// GL_PACK_ALIGNMENT
	namespace I = gl_imaging;
	const int LUMINANCE = 0x1909;

	// A table that turns the colours over: (10, 200, 128) is (245, 55, 127)
	const uint32 table = alloc(256 * 3);
	for (int i = 0; i < 256 * 3; i++)
		WriteMacInt8(table + i, 255 - i / 3);
	C(glColorTable, I::COLOR_TABLE, GL_RGB, 256, GL_RGB, GL_UNSIGNED_BYTE, table);
	expect_value("glColorTable: no error", C(glGetError), 0);
	clear(0, 0, 0);
	C(glEnable, I::COLOR_TABLE);
	C(glRasterPos2i, 4, 4);
	C(glDrawPixels, 1, 1, GL_RGB, GL_UNSIGNED_BYTE, put_bytes({10, 200, 128}));
	C(glDisable, I::COLOR_TABLE);
	expect_pixel("glDrawPixels through a colour table", 4, 4, 0xf5377f);

	// A filter of 1, 1, 1 with the edges repeated: 20, 100, 40 is 140, 160, 180
	const uint32 row = put_bytes({20, 100, 40});
	C(glConvolutionFilter2D, I::CONVOLUTION_2D, LUMINANCE, 3, 1, LUMINANCE, GL_FLOAT, put_floats({1, 1, 1}));
	C(glConvolutionParameteri, I::CONVOLUTION_2D, I::CONVOLUTION_BORDER_MODE, I::REPLICATE_BORDER);
	C(glEnable, I::CONVOLUTION_2D);
	C(glRasterPos2i, 10, 4);
	C(glDrawPixels, 3, 1, LUMINANCE, GL_UNSIGNED_BYTE, row);
	C(glDisable, I::CONVOLUTION_2D);
	expect_pixel("a filter with the edges repeated: left", 10, 4, 0x8c8c8c);
	expect_pixel("...middle", 11, 4, 0xa0a0a0);
	expect_pixel("...right", 12, 4, 0xb4b4b4);
	// glConvolutionParameterf takes the mode as a float; with GL_REDUCE one pixel is left
	C(glConvolutionParameterf, I::CONVOLUTION_2D, I::CONVOLUTION_BORDER_MODE, (float)I::REDUCE);
	C(glEnable, I::CONVOLUTION_2D);
	C(glRasterPos2i, 20, 4);
	C(glDrawPixels, 3, 1, LUMINANCE, GL_UNSIGNED_BYTE, row);
	C(glDisable, I::CONVOLUTION_2D);
	expect_pixel("GL_REDUCE: the sum", 20, 4, 0xa0a0a0);
	expect_pixel("GL_REDUCE: one pixel only", 21, 4, 0x000000);

	// The separable filter: row 1, 2 and column 1, 3 over 10, 20 below 5, 8 is 113
	C(glSeparableFilter2D, I::SEPARABLE_2D, LUMINANCE, 2, 2, LUMINANCE, GL_FLOAT, put_floats({1, 2}), put_floats({1, 3}));
	C(glEnable, I::SEPARABLE_2D);
	C(glRasterPos2i, 30, 4);
	C(glDrawPixels, 2, 2, LUMINANCE, GL_UNSIGNED_BYTE, put_bytes({10, 20, 5, 8}));
	C(glDisable, I::SEPARABLE_2D);
	expect_pixel("the separable filter", 30, 4, 0x717171);

	// The colour matrix: red and blue changed over, and counted by the
	// histogram and the minimum and maximum on the way
	C(glMatrixMode, I::MATRIX_MODE_COLOR);
	C(glLoadMatrixf, put_floats({0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 1}));
	C(glMatrixMode, GL_MODELVIEW);
	C(glHistogram, I::HISTOGRAM, 2, GL_RGB, 0);
	C(glMinmax, I::MINMAX, GL_RGB, 0);
	C(glEnable, I::HISTOGRAM);
	C(glEnable, I::MINMAX);
	C(glRasterPos2i, 40, 4);
	C(glDrawPixels, 1, 1, GL_RGB, GL_UNSIGNED_BYTE, put_bytes({255, 51, 0}));
	C(glDisable, I::HISTOGRAM);
	C(glDisable, I::MINMAX);
	C(glMatrixMode, I::MATRIX_MODE_COLOR); C(glLoadIdentity);
	C(glMatrixMode, GL_MODELVIEW);
	expect_pixel("the colour matrix", 40, 4, 0x0033ff);
	const uint32 counts = alloc(16);
	C(glGetHistogram, I::HISTOGRAM, 1, GL_RGB, GL_UNSIGNED_SHORT, counts);
	expect_value("the histogram: red (0) in entry 0", ReadMacInt16(counts), 1);
	expect_value("the histogram: blue (1) in entry 1", ReadMacInt16(counts + 10), 1);
	const uint32 ends = alloc(24);
	C(glGetMinmax, I::MINMAX, 1, GL_RGB, GL_FLOAT, ends);
	expect_value("the minimum of green is 0.2", fabsf(read_float(ends + 4) - 0.2f) < 1e-6f, 1);
	expect_value("the maximum of blue is 1", read_float(ends + 20) == 1.0f, 1);
	expect_value("the imaging tests: no error", C(glGetError), 0);
}


static void pixel_fragment_tests()
{
	enum { GL_POLYGON_STIPPLE = 0xb42, GL_GREATER = 0x204 };
	printf("\nPixel rectangles textured and fogged; the polygon stipple\n");
	reset_state();
	C(glMatrixMode, GL_PROJECTION); C(glLoadIdentity);
	C(glOrtho, 0, 64, 0, 64, -1, 1);
	C(glMatrixMode, GL_MODELVIEW); C(glLoadIdentity);
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	// Red, green; blue, white above them
	const uint32 img = put_bytes({255, 0, 0, 255,  0, 255, 0, 255,   0, 0, 255, 255,  255, 255, 255, 255});
	const uint32 glyph = put_bytes({0x80, 0x01});
	// The texture: (128, 255, 64) opaque at (0.25, 0.25), (255, 128, 0) at alpha 128 at (0.75, 0.25)
	const uint32 tex = texture(2, 2, {{0x80ff40ffu, 0xff800080u, 0x0000ffffu, 0xffffff40u}});
	C(glEnable, GL_TEXTURE_2D);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	clear(0, 0, 0);
	C(glTexCoord2f, 0.25, 0.25);
	C(glRasterPos2i, 4, 4);
	C(glDrawPixels, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, img);
	expect_near("glDrawPixels, GL_MODULATE: red times the texel", 4, 4, 0x800000);
	expect_near("...green", 5, 4, 0x00ff00);
	expect_near("...blue", 4, 5, 0x000040);
	expect_near("...white", 5, 5, 0x80ff40);
	C(glTexCoord2f, 0.75, 0.25);
	C(glRasterPos2i, 10, 4);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	C(glDrawPixels, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, img);
	expect_near("glDrawPixels, GL_REPLACE: the texel at the raster coordinates", 10, 4, 0xff8000);
	expect_near("...for every pixel", 11, 5, 0xff8000);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL);
	C(glRasterPos2i, 16, 4);
	C(glDrawPixels, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, img);
	expect_near("glDrawPixels, GL_DECAL: the texel over red by its alpha", 16, 4, 0xff4000);
	expect_near("...over blue", 16, 5, 0x80407f);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	// glBitmap in yellow, modulated; then under the alpha test, which sees the texture's alpha
	C(glColor3f, 1, 1, 0);
	C(glTexCoord2f, 0.25, 0.25);
	C(glRasterPos2i, 24, 4);
	C(glBitmap, 8, 2, 0.0f, 0.0f, 0.0f, 0.0f, glyph);
	expect_near("glBitmap, GL_MODULATE: yellow times the texel", 24, 4, 0x80ff00);
	expect_near("...a clear bit draws nothing", 25, 4, 0x000000);
	C(glEnable, GL_ALPHA_TEST);
	C(glTexCoord2f, 0.75, 0.25);
	C(glAlphaFunc, GL_GREATER, 0.6f);
	C(glRasterPos2i, 34, 4);
	C(glBitmap, 8, 2, 0.0f, 0.0f, 0.0f, 0.0f, glyph);
	expect_near("glBitmap: the texture's alpha fails the alpha test", 34, 4, 0x000000);
	C(glAlphaFunc, GL_GREATER, 0.4f);
	C(glRasterPos2i, 34, 8);
	C(glBitmap, 8, 2, 0.0f, 0.0f, 0.0f, 0.0f, glyph);
	expect_near("...or passes it", 34, 8, 0xff8000);
	C(glDisable, GL_ALPHA_TEST);
	C(glColor3f, 1, 1, 1);

	// Fog: linear from 0 to 1, blue; the raster position a quarter in
	C(glEnable, GL_FOG);
	C(glFogi, GL_FOG_MODE, 0x2601);
	C(glFogf, GL_FOG_START, 0.0f);
	C(glFogf, GL_FOG_END, 1.0f);
	C(glFogfv, GL_FOG_COLOR, put_floats({0, 0, 1, 1}));
	C(glTexCoord2f, 0.25, 0.25);
	C(glRasterPos3f, 44.0, 4.0, -0.25);
	C(glDrawPixels, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, img);
	expect_near("glDrawPixels, textured and fogged: white", 45, 5, 0x60bf70);
	expect_near("...red", 44, 4, 0x600040);
	C(glDisable, GL_TEXTURE_2D);
	C(glRasterPos3f, 50.0, 4.0, -0.25);
	C(glDrawPixels, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, img);
	expect_near("glDrawPixels, fogged: red a quarter of the way to blue", 50, 4, 0xbf0040);
	expect_near("...green", 51, 4, 0x00bf40);
	C(glColor3f, 0, 1, 0);
	C(glRasterPos3f, 54.0, 4.0, -0.25);
	C(glBitmap, 8, 2, 0.0f, 0.0f, 0.0f, 0.0f, glyph);
	expect_near("glBitmap, fogged", 54, 4, 0x00bf40);
	C(glDisable, GL_FOG);
	C(glColor3f, 1, 1, 1);

	// Both units: unit 1's texel (0, 255, 255) at its own raster coordinates
	C(glActiveTextureARB, GL_TEXTURE1_ARB);
	const uint32 tex1 = texture(2, 2, {{0xff0000ffu, 0x00ffffffu, 0xff0000ffu, 0xff0000ffu}});
	C(glEnable, GL_TEXTURE_2D);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	C(glActiveTextureARB, GL_TEXTURE0_ARB);
	C(glEnable, GL_TEXTURE_2D);
	C(glMultiTexCoord2fARB, GL_TEXTURE0_ARB, 0.25f, 0.25f);
	C(glMultiTexCoord2fARB, GL_TEXTURE1_ARB, 0.75f, 0.25f);
	C(glRasterPos2i, 4, 12);
	C(glDrawPixels, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, img);
	expect_near("glDrawPixels with two units: white through both", 5, 13, 0x00ff40);
	expect_near("...green", 5, 12, 0x00ff00);

	// The polygon stipple with both units still on: even rows 10101010, odd rows 01010101, row 0 all set
	const uint32 pattern = alloc(128);
	for (int i = 0; i < 128; i++)
		WriteMacInt8(pattern + i, i < 4 ? 0xff : (i / 4) % 2 ? 0x55 : 0xaa);
	C(glPolygonStipple, pattern);
	C(glEnable, GL_POLYGON_STIPPLE);
	clear(0, 0, 0);
	quad_units(8, 8, 40, 40, false);
	// Near the quad's corner the texels are (128, 255, 64) and red
	expect_near("stipple with two units: a set bit, textured by both", 10, 10, 0x800000);
	expect_near("...a clear bit", 11, 10, 0x000000);
	expect_near("...the next row is the other way", 11, 11, 0x800000);
	expect_near("...and 10, 11", 10, 11, 0x000000);
	C(glActiveTextureARB, GL_TEXTURE1_ARB);
	C(glDisable, GL_TEXTURE_2D);
	C(glActiveTextureARB, GL_TEXTURE0_ARB);
	C(glDisable, GL_TEXTURE_2D);
	// Untextured, with an alpha of 0 and no blending: the stipple alone decides
	clear(0, 0, 0);
	C(glColor4f, 0.0, 0.0, 1.0, 0.0);
	quad(8, 8, 40, 40);
	expect_near("stipple, a colour of alpha 0: still drawn where set", 10, 10, 0x0000ff);
	expect_near("...not where clear", 11, 10, 0x000000);
	expect_near("...row 0 comes again at window row 32", 11, 32, 0x0000ff);
	expect_near("...row 31 below it", 10, 31, 0x000000);
	expect_near("...row 31, an odd pixel", 11, 31, 0x0000ff);
	// A new pattern before anything is read: what was drawn with the old one keeps it
	clear(0, 0, 0);
	quad(8, 8, 20, 40);
	const uint32 empty = alloc(128);
	for (int i = 0; i < 128; i++)
		WriteMacInt8(empty + i, 0);
	C(glPolygonStipple, empty);
	quad(24, 8, 40, 40);
	expect_near("a new pattern: the quad drawn before keeps the old one", 10, 10, 0x0000ff);
	expect_near("...the quad after has the new one", 26, 10, 0x000000);
	C(glColor4f, 1.0, 1.0, 1.0, 1.0);
	C(glDisable, GL_POLYGON_STIPPLE);
	clear(0, 0, 0);
	quad(8, 8, 40, 40);
	expect_near("stipple off", 11, 10, 0xffffff);
	C(glDeleteTextures, 1, put_ints({(int32)tex}));
	C(glDeleteTextures, 1, put_ints({(int32)tex1}));
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 4);
	reset_state();
}

// --- Fog ---

// A white quad over the window at object depth z; with the identity matrices
// the eye depth is |z|. The centre pixel is checked after the swap.
// --- The auxiliary buffers: GL_AUX0 to GL_AUX3, colour buffers of their
// own that share the context's depth and stencil buffers ---

enum {
	GL_AUX0 = 0x409, GL_AUX1, GL_AUX2, GL_AUX3, GL_DRAW_BUFFER = 0xc01, GL_READ_BUFFER = 0xc02, GL_COLOR = 0x1800,
	GL_PIXEL_MODE_BIT = 0x20
};

static void aux_quad(float x0, float y0, float x1, float y1, float z, float r, float g, float b, float a = 1)
{
	C(glColor4f, r, g, b, a);
	quad(x0, y0, x1, y1, z);
}

static void aux_tests(uint32 ctx)
{
	const uint32 out = alloc(16);
	Port aw = make_port(300, 50, 64, 64);
	fill_screen(0x404040);
	const uint32 apix = C(aglChoosePixelFormat, 0, 0, put_ints({AGL_RGBA, AGL_DOUBLEBUFFER, AGL_DEPTH_SIZE, 16,
		AGL_STENCIL_SIZE, 8, 7, 4, AGL_NONE}));
	const uint32 actx = C(aglCreateContext, apix, 0);
	expect_value("aux: aglSetDrawable", C(aglSetDrawable, actx, aw.port), 1);
	expect_value("aux: aglSetCurrentContext", C(aglSetCurrentContext, actx), 1);
	reset_state();
	C(glMatrixMode, GL_PROJECTION); C(glLoadIdentity);
	C(glOrtho, 0, 64, 0, 64, -1, 1);		// Window coordinates, one unit a pixel
	C(glMatrixMode, GL_MODELVIEW); C(glLoadIdentity);

	// Each buffer keeps its own picture; a new one is black
	clear(1, 0, 0);
	C(glReadBuffer, GL_AUX0);
	expect_value("aux: glReadBuffer(GL_AUX0)", C(glGetError), 0);
	expect_pixel("aux: a buffer never drawn to is black", 10, 10, 0x000000);
	C(glDrawBuffer, GL_AUX0);
	expect_value("aux: glDrawBuffer(GL_AUX0)", C(glGetError), 0);
	expect_value("aux: GL_DRAW_BUFFER", (C(glGetIntegerv, GL_DRAW_BUFFER, out), ReadMacInt32(out)), GL_AUX0);
	C(glClearColor, 0, 1, 0, 1);
	C(glClear, GL_COLOR_BUFFER_BIT);
	expect_pixel("aux: cleared green", 10, 10, 0x00ff00);
	C(glReadBuffer, GL_BACK);
	expect_pixel("aux: the back buffer is still red", 10, 10, 0xff0000);
	for (int i = 1; i < 4; i++) {
		C(glDrawBuffer, GL_AUX0 + i);
		C(glClearColor, 0, 0, i / 4.0f, 1);
		C(glClear, GL_COLOR_BUFFER_BIT);
	}
	for (int i = 1; i < 4; i++) {
		C(glReadBuffer, GL_AUX0 + i);
		char what[60];
		snprintf(what, sizeof(what), "aux: buffer %d has its own colour", i);
		expect_pixel(what, 20, 20, (uint32)(i * 255 / 4.0f + 0.5f), 1);
	}
	C(glReadBuffer, GL_AUX0);
	expect_pixel("aux: and buffer 0 is still green", 20, 20, 0x00ff00);

	// The scissor box and the colour mask apply to a clear of one
	C(glDrawBuffer, GL_AUX0);
	C(glEnable, GL_SCISSOR_TEST);
	C(glScissor, 8, 8, 8, 8);
	C(glColorMask, 1, 0, 0, 1);
	C(glClearColor, 1, 0, 1, 1);
	C(glClear, GL_COLOR_BUFFER_BIT);
	C(glColorMask, 1, 1, 1, 1);
	C(glDisable, GL_SCISSOR_TEST);
	expect_pixel("aux: a masked clear in the scissor box: red added", 10, 10, 0xffff00);
	expect_pixel("aux: ...and not outside it", 20, 20, 0x00ff00);

	// The depth buffer is the context's one: what the back buffer's
	// drawing left in it hides what is drawn to an auxiliary buffer
	C(glDrawBuffer, GL_BACK);
	C(glReadBuffer, GL_BACK);
	C(glEnable, GL_DEPTH_TEST);
	C(glDepthFunc, GL_LESS);
	clear(1, 0, 0);
	aux_quad(0, 0, 32, 64, 0.5f, 0, 0, 1);		// Near, the left half, blue
	C(glDrawBuffer, GL_AUX1);
	C(glClearColor, 0, 0, 0, 1);
	C(glClear, GL_COLOR_BUFFER_BIT);
	aux_quad(0, 0, 64, 64, 0, 1, 1, 1);			// Farther, everywhere, white
	C(glReadBuffer, GL_AUX1);
	expect_pixel("aux: depth from the back buffer's drawing hides", 16, 32, 0x000000);
	expect_pixel("aux: ...and lets through where there was none", 48, 32, 0xffffff);
	C(glReadBuffer, GL_BACK);
	expect_pixel("aux: the back buffer has its own drawing", 16, 32, 0x0000ff);
	expect_pixel("aux: ...and none of the other's", 48, 32, 0xff0000);
	// And the other way: the depth drawn through the auxiliary buffer hides in the back
	C(glDrawBuffer, GL_BACK);
	aux_quad(0, 0, 64, 64, -0.5f, 0, 1, 0);		// Farthest: hidden everywhere
	expect_pixel("aux: its depth hides in the back buffer too", 48, 32, 0xff0000);
	// A clear of depth through an auxiliary buffer clears the one there is
	C(glDrawBuffer, GL_AUX1);
	C(glClear, GL_DEPTH_BUFFER_BIT);
	C(glDrawBuffer, GL_BACK);
	aux_quad(0, 0, 64, 64, -0.5f, 0, 1, 0);
	expect_pixel("aux: depth cleared through one is cleared for all", 48, 32, 0x00ff00);
	C(glDisable, GL_DEPTH_TEST);

	// The stencil buffer too
	C(glDrawBuffer, GL_BACK);
	C(glClearStencil, 0);
	C(glClear, GL_STENCIL_BUFFER_BIT);
	C(glEnable, GL_STENCIL_TEST);
	C(glStencilFunc, GL_ALWAYS, 1, 0xff);
	C(glStencilOp, GL_KEEP, GL_KEEP, GL_REPLACE);
	aux_quad(0, 0, 32, 64, 0, 0, 0, 1);			// Stencil 1 in the left half
	C(glDrawBuffer, GL_AUX2);
	C(glStencilFunc, GL_EQUAL, 1, 0xff);
	C(glStencilOp, GL_KEEP, GL_KEEP, GL_KEEP);
	aux_quad(0, 0, 64, 64, 0, 1, 1, 0);			// Yellow where the stencil is 1
	C(glDisable, GL_STENCIL_TEST);
	C(glReadBuffer, GL_AUX2);
	expect_pixel("aux: the stencil set through the back buffer passes", 16, 32, 0xffff00);
	expect_pixel("aux: ...and stops elsewhere", 48, 32, 0x000080, 1);

	// Blending is with the buffer drawn to
	C(glEnable, GL_BLEND);
	C(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	aux_quad(32, 0, 64, 64, 0, 1, 0, 0, 0.5f);	// Half red over its blue of 0.5
	C(glDisable, GL_BLEND);
	expect_pixel("aux: blending with what the buffer holds", 48, 32, 0x800040, 1);

	// glCopyPixels: from the read buffer to the draw buffer
	C(glColor4f, 1, 1, 1, 1);
	C(glReadBuffer, GL_AUX0);
	C(glDrawBuffer, GL_AUX3);
	C(glRasterPos2i, 40, 40);
	C(glCopyPixels, 8, 8, 4, 4, GL_COLOR);
	C(glReadBuffer, GL_AUX3);
	expect_pixel("aux: glCopyPixels from buffer 0 to buffer 3", 41, 41, 0xffff00);
	expect_pixel("aux: ...and no further", 45, 41, 0x0000bf, 1);
	C(glDrawBuffer, GL_BACK);
	C(glRasterPos2i, 2, 2);
	C(glCopyPixels, 40, 40, 4, 4, GL_COLOR);
	C(glReadBuffer, GL_BACK);
	expect_pixel("aux: glCopyPixels from buffer 3 to the back", 3, 3, 0xffff00);
	C(glReadBuffer, GL_AUX0);
	C(glDrawBuffer, GL_AUX0);
	C(glRasterPos2i, 50, 50);
	C(glCopyPixels, 8, 8, 4, 4, GL_COLOR);
	expect_pixel("aux: glCopyPixels within one buffer", 51, 51, 0xffff00);

	// glDrawPixels and glBitmap
	C(glDrawBuffer, GL_AUX3);
	C(glReadBuffer, GL_AUX3);
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 4);
	C(glRasterPos2i, 4, 4);
	C(glDrawPixels, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE,
		put_bytes({255, 0, 0, 255,  0, 255, 0, 255,   0, 0, 255, 255,  255, 255, 255, 255}));
	expect_pixel("aux: glDrawPixels: bottom left red", 4, 4, 0xff0000);
	expect_pixel("aux: ...top right white", 5, 5, 0xffffff);
	C(glColor4f, 0, 1, 1, 1);
	C(glRasterPos2i, 20, 4);
	C(glBitmap, 8, 1, 0.0f, 0.0f, 0.0f, 0.0f, put_bytes({0xf0, 0, 0, 0}));
	expect_pixel("aux: glBitmap: a set bit in the raster colour", 21, 4, 0x00ffff);
	expect_pixel("aux: ...a clear bit left alone", 26, 4, 0x0000bf, 1);
	C(glReadBuffer, GL_BACK);
	expect_pixel("aux: the back buffer got none of it", 21, 4, 0x0000ff);
	C(glColor4f, 1, 1, 1, 1);

	// glCopyTexImage2D takes the read buffer's picture
	C(glReadBuffer, GL_AUX0);
	C(glDrawBuffer, GL_BACK);
	const uint32 name = alloc(4);
	C(glGenTextures, 1, name);
	C(glBindTexture, GL_TEXTURE_2D, ReadMacInt32(name));
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	C(glCopyTexImage2D, GL_TEXTURE_2D, 0, GL_RGB, 16, 16, 8, 8, 0);
	expect_value("aux: glCopyTexImage2D", C(glGetError), 0);
	C(glEnable, GL_TEXTURE_2D);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	quad(32, 32, 48, 48);
	C(glDisable, GL_TEXTURE_2D);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	C(glBindTexture, GL_TEXTURE_2D, 0);
	C(glDeleteTextures, 1, name);
	C(glReadBuffer, GL_BACK);
	expect_pixel("aux: a texture copied from buffer 0, drawn in the back", 40, 40, 0x00ff00);

	// The attribute stack brings both buffers back
	C(glDrawBuffer, GL_AUX1);
	C(glReadBuffer, GL_AUX2);
	C(glPushAttrib, GL_COLOR_BUFFER_BIT | GL_PIXEL_MODE_BIT);
	C(glDrawBuffer, GL_BACK);
	C(glReadBuffer, GL_BACK);
	C(glPopAttrib);
	expect_value("aux: glPopAttrib: the draw buffer", (C(glGetIntegerv, GL_DRAW_BUFFER, out), ReadMacInt32(out)), GL_AUX1);
	expect_value("aux: glPopAttrib: the read buffer", (C(glGetIntegerv, GL_READ_BUFFER, out), ReadMacInt32(out)), GL_AUX2);
	expect_pixel("aux: ...and reads come from it", 16, 32, 0xffff00);
	C(glClearColor, 1, 0, 1, 1);
	C(glClear, GL_COLOR_BUFFER_BIT);
	C(glReadBuffer, GL_AUX1);
	expect_pixel("aux: ...and drawing goes to it", 16, 32, 0xff00ff);

	// A swap shows the back buffer, whatever is drawn to
	C(glDrawBuffer, GL_BACK);
	C(glReadBuffer, GL_BACK);
	C(glClearColor, 0, 0.5f, 1, 1);
	C(glClear, GL_COLOR_BUFFER_BIT);
	C(glDrawBuffer, GL_AUX0);
	C(glClearColor, 1, 1, 1, 1);
	C(glClear, GL_COLOR_BUFFER_BIT);
	C(aglSwapBuffers, actx);
	C(glGetError);
	GLVBL();
	expect("aux: a swap shows the back buffer", aw, 30, 30, 0x0080ff);
	C(glReadBuffer, GL_AUX0);
	expect_pixel("aux: the swap leaves the auxiliary buffer", 30, 30, 0xffffff);
	C(glReadBuffer, GL_AUX3);
	expect_pixel("aux: ...and the others", 4, 4, 0xff0000);

	// The window shrinks: the buffers are the new size, and black again
	WriteMacInt16(aw.port + 20, 32);
	expect_value("aux: aglUpdateContext", C(aglUpdateContext, actx), 1);
	C(glClearColor, 0, 1, 0, 1);
	C(glClear, GL_DEPTH_BUFFER_BIT);		// A call, so that the new size is taken
	expect_value("aux: after a new size the draw buffer stays", (C(glGetIntegerv, GL_DRAW_BUFFER, out), ReadMacInt32(out)), GL_AUX0);
	C(glReadBuffer, GL_AUX0);
	expect_pixel("aux: after a new size a buffer is black", 10, 10, 0x000000);
	C(glViewport, 0, 0, 64, 32);
	C(glMatrixMode, GL_PROJECTION); C(glLoadIdentity);
	C(glOrtho, 0, 64, 0, 32, -1, 1);
	C(glMatrixMode, GL_MODELVIEW);
	aux_quad(0, 0, 64, 16, 0, 0, 1, 0);
	expect_pixel("aux: ...and drawn to at that size", 60, 10, 0x00ff00);
	expect_pixel("aux: ...its top half left", 60, 20, 0x000000);
	C(glDrawBuffer, GL_BACK);
	C(glReadBuffer, GL_BACK);

	C(glGetError);
	C(aglSetCurrentContext, ctx);
	C(aglDestroyContext, actx);
	C(aglDestroyPixelFormat, apix);
	reset_state();
}

static void fog_check(uint32 ctx, const Port &win, const char *what, float z, uint32 want, int tolerance = 3)
{
	reset_state();
	clear(0, 0, 0);
	C(glColor4f, 1, 1, 1, 1);
	quad(-1, -1, 1, 1, z);
	C(aglSwapBuffers, ctx);
	expect(what, win, 32, 32, want, tolerance);
}

// A pretend font for aglUseFont, in place of the guest's QuickDraw: each
// character a full block 4 wide and 6 high that goes one row below the
// baseline, in a QuickDraw bitmap with other bits clear; the pen moves 8
bool agl_font::Glyphs(int, int, int, int first, int count, std::vector<Glyph> &out)
{
	out.assign(count, Glyph());
	for (int i = 0; i < count; i++) {
		uint8 bits[4 * 16];
		memset(bits, 0, sizeof(bits));
		if (first + i != ' ')
			for (int y = 5; y < 11; y++)		// Baseline at 10: rows 5 to 9 above it, row 10 below
				bits[y * 4 + 1] = 0x0f;			// Columns 12 to 15; the pen at 12
		Crop(bits, 4, 32, 16, 12, 10, out[i]);
		out[i].xmove = 8;
	}
	return true;
}

// aglUseFont's lists draw the characters and move the raster position;
// aglSetOffScreen draws into the guest's memory
static void agl_tests(uint32 ctx, const Port &win)
{
	printf("\naglUseFont, aglSetOffScreen\n");
	reset_state();
	clear(0, 0, 0);
	expect_value("aglUseFont", C(aglUseFont, ctx, 0, 0, 12, 'A', 3, 1000), 1);
	expect_value("its lists are there", C(glIsList, 1000) + C(glIsList, 1002), 2);
	expect_value("and no more", C(glIsList, 1003), 0);
	C(glColor3f, 1, 1, 0);
	C(glRasterPos2f, -0.5f, 0);			// Window 16, 32
	C(glPixelStorei, 0x0cf5, 8);		// GL_UNPACK_ALIGNMENT: the lists' bits are not the application's
	const uint32 text = alloc(4);
	WriteMacInt8(text, 'A'); WriteMacInt8(text + 1, 'C');
	C(glListBase, 1000 - 'A');
	C(glCallLists, 2, 0x1401, text);	// GL_UNSIGNED_BYTE
	C(glPixelStorei, 0x0cf5, 4);
	C(aglSwapBuffers, ctx);
	// The window's y runs down: OpenGL's row 32 is the window's 31
	expect("the first character at the raster position", win, 17, 30, 0xffff00);
	expect("...its row below the baseline", win, 17, 32, 0xffff00);
	expect("...and no lower", win, 17, 33, 0x000000);
	expect("...4 wide", win, 20, 30, 0x000000);
	expect("the second 8 further on", win, 25, 30, 0xffff00);
	const uint32 pos = alloc(16);
	C(glGetFloatv, 0x0b07, pos);		// GL_CURRENT_RASTER_POSITION
	uint32 u = ReadMacInt32(pos);
	float x;
	memcpy(&x, &u, 4);
	expect_value("the raster position has moved by both", (int)x, 32);
	expect_value("aglUseFont with a count of -1 is nothing, and no error", C(aglUseFont, ctx, 0, 0, 12, 'A', -1, 1000), 1);
	C(glDeleteLists, 1000, 3);

	// A context in memory: 16 by 8 pixels of 32 bits, rows 80 bytes apart
	expect_value("aglSetOffScreen with a window's format: refused", C(aglSetOffScreen, ctx, 16, 8, 80, alloc(640)), 0);
	expect_value("...with AGL_BAD_DRAWABLE", C(aglGetError), 10005);
	C(aglSetDrawable, ctx, win.port);
	const uint32 opix = C(aglChoosePixelFormat, 0, 0, put_ints({AGL_RGBA, 53, 50, 32, AGL_NONE}));	// AGL_OFFSCREEN, AGL_PIXEL_SIZE
	expect_value("a format for memory", opix != 0, 1);
	const uint32 octx = C(aglCreateContext, opix, 0);
	const uint32 mem = alloc(640);
	memset(Mac2HostAddr(mem), 0x55, 640);
	expect_value("aglSetOffScreen with rows too short: refused", C(aglSetOffScreen, octx, 16, 8, 60, mem), 0);
	expect_value("...with AGL_BAD_OFFSCREEN", C(aglGetError), 10011);
	expect_value("aglSetOffScreen", C(aglSetOffScreen, octx, 16, 8, 80, mem), 1);
	C(aglSetCurrentContext, octx);
	const uint32 vp = alloc(16);
	C(glGetIntegerv, GL_VIEWPORT, vp);
	expect_value("its viewport is the memory's size", ReadMacInt32(vp + 8) * 100 + ReadMacInt32(vp + 12), 1608);
	clear(0, 0, 1);
	C(glColor3f, 1, 0, 0);
	quad(-1, 0, 0, 1);					// The top left quarter
	C(glFinish);
	expect_value("glFinish: the top left pixel in memory", ReadMacInt32(mem) & 0xffffff, 0xff0000);
	expect_value("...the top right", ReadMacInt32(mem + 15 * 4) & 0xffffff, 0x0000ff);
	expect_value("...the bottom left, 7 rows on", ReadMacInt32(mem + 7 * 80) & 0xffffff, 0x0000ff);
	expect_value("...and nothing past a row's pixels", ReadMacInt32(mem + 16 * 4), 0x55555555);
	C(aglSetCurrentContext, ctx);
	C(aglDestroyContext, octx);
	C(aglDestroyPixelFormat, opix);

	// AGL_SWAP_RECT: a swap puts only the rectangle into the window, x and y
	// from the window's bottom left (as Apple's 1.2.4 does in a guest: of
	// 40, 30, 120, 90 in a window of 320 by 240 it changed columns 40 to
	// 159 and rows 120 to 209 from the top)
	reset_state();
	clear(1, 0, 0);
	C(aglSwapBuffers, ctx);
	expect_value("aglSetInteger AGL_SWAP_RECT", C(aglSetInteger, ctx, 200, put_ints({8, 4, 20, 10})), 1);
	expect_value("aglEnable AGL_SWAP_RECT", C(aglEnable, ctx, 200), 1);
	clear(0, 1, 0);
	C(aglSwapBuffers, ctx);
	expect("swap rect: inside, its bottom left", win, 8, 59, 0x00ff00, 0);
	expect("swap rect: inside, its top right", win, 27, 50, 0x00ff00, 0);
	expect("swap rect: left of it", win, 7, 55, 0xff0000, 0);
	expect("swap rect: right of it", win, 28, 55, 0xff0000, 0);
	expect("swap rect: above it", win, 15, 49, 0xff0000, 0);
	expect("swap rect: below it", win, 15, 60, 0xff0000, 0);
	C(aglSetInteger, ctx, 200, put_ints({50, 50, 100, 100}));
	clear(0, 0, 1);
	C(aglSwapBuffers, ctx);
	expect("swap rect: one past the window is cut to it", win, 63, 0, 0x0000ff, 0);
	expect("...and its inner corner", win, 50, 13, 0x0000ff, 0);
	expect("...and no more", win, 49, 14, 0xff0000, 0);
	C(aglDisable, ctx, 200);
	C(aglSwapBuffers, ctx);
	expect("swap rect off: the whole picture", win, 2, 2, 0x0000ff, 0);

	// AGL_BUFFER_RECT: the drawable is the rectangle of the window, x and y
	// from its bottom left, and the viewport stays as it was (as Apple's
	// 1.2.4 has it: in a guest window of 320 by 240, the rectangle 40, 30,
	// 120, 90 was cleared and nothing else, and the triangle drawn round
	// the viewport's middle showed only a corner in it)
	clear(1, 0, 0);
	C(aglSwapBuffers, ctx);
	C(aglSetInteger, ctx, 202, put_ints({8, 4, 20, 10}));
	expect_value("aglEnable AGL_BUFFER_RECT", C(aglEnable, ctx, 202), 1);
	C(aglUpdateContext, ctx);
	clear(0, 1, 0);
	C(glColor4f, 0, 0, 1, 1);
	quad(-1, -1, -0.5f, -0.75f);			// 16 by 8 pixels of the 64 by 64 viewport, from its bottom left
	C(aglSwapBuffers, ctx);
	expect("buffer rect: the quad at its bottom left", win, 8, 59, 0x0000ff, 0);
	expect("buffer rect: the quad's top right", win, 23, 52, 0x0000ff, 0);
	expect("buffer rect: cleared beside the quad", win, 24, 55, 0x00ff00, 0);
	expect("buffer rect: cleared at its top right", win, 27, 50, 0x00ff00, 0);
	expect("buffer rect: the window left of it stays", win, 7, 55, 0xff0000, 0);
	expect("buffer rect: right of it", win, 28, 55, 0xff0000, 0);
	expect("buffer rect: above it", win, 15, 49, 0xff0000, 0);
	expect("buffer rect: below it", win, 15, 60, 0xff0000, 0);
	const uint32 view = put_ints({0, 0, 0, 0});
	C(glGetIntegerv, GL_VIEWPORT, view);
	expect_value("buffer rect: the viewport stays the window's", ReadMacInt32(view + 8), 64);
	C(aglDisable, ctx, 202);
	C(aglUpdateContext, ctx);
	clear(1, 1, 1);
	C(aglSwapBuffers, ctx);
	expect("buffer rect off: the whole window again", win, 2, 2, 0xffffff, 0);
	expect("...and its other corner", win, 61, 61, 0xffffff, 0);
	expect_value("no AGL error", C(aglGetError), 0);
}

// Blend equations, logic ops, the GL_BLEND environment and the LOD bias
// on the GPU. What is wanted is what Apple's OpenGL 1.2.4 drew for the same
// calls, but for a subtraction that goes below nothing, which it drew as
// 255 and we draw as 0.
enum {
	GL_FUNC_ADD_EXT = 0x8006, GL_MIN_EXT = 0x8007, GL_MAX_EXT = 0x8008, GL_FUNC_SUBTRACT_EXT = 0x800a,
	GL_FUNC_REVERSE_SUBTRACT_EXT = 0x800b, GL_COLOR_LOGIC_OP = 0xbf2, GL_CLEAR = 0x1500, GL_COPY = 0x1503,
	GL_TEXTURE_ENV_COLOR = 0x2201, GL_TEXTURE_FILTER_CONTROL_EXT = 0x8500, GL_TEXTURE_LOD_BIAS_EXT = 0x8501, GL_ONE = 1
};

// A quad of one colour over another, the second drawn with 'cap' enabled
static void over_check(uint32 ctx, const Port &win, const char *what, uint32 cap, const float *dst, const float *src, uint32 want,
	int tolerance = 3)
{
	clear(0, 0, 0);
	C(glDisable, cap);
	C(glColor4f, dst[0], dst[1], dst[2], dst[3]);
	quad(-1, -1, 1, 1);
	C(glEnable, cap);
	C(glColor4f, src[0], src[1], src[2], src[3]);
	quad(-1, -1, 1, 1);
	C(glDisable, cap);
	C(aglSwapBuffers, ctx);
	expect(what, win, 32, 32, want, tolerance);
}

// OpenGL's logic ops on the bits of any colours (OpenGL 1.2.1, 4.1.9). What is
// wanted is worked out here, from the numbers an 8-bit target keeps.
static uint32 logic_result(int op, uint32 s, uint32 d)
{
	switch (op) {
	case 0: return 0;
	case 1: return s & d;
	case 2: return s & ~d & 0xffffff;
	case 3: return s;
	case 4: return ~s & d;
	case 5: return d;
	case 6: return s ^ d;
	case 7: return s | d;
	case 8: return ~(s | d) & 0xffffff;
	case 9: return ~(s ^ d) & 0xffffff;
	case 10: return ~d & 0xffffff;
	case 11: return (s | ~d) & 0xffffff;
	case 12: return ~s & 0xffffff;
	case 13: return (~s | d) & 0xffffff;
	case 14: return ~(s & d) & 0xffffff;
	}
	return 0xffffff;
}

static void color_bytes(uint32 rgb)
{
	C(glColor4f, (rgb >> 16 & 255) / 255.0, (rgb >> 8 & 255) / 255.0, (rgb & 255) / 255.0, 1.0);
}

static void logic_bit_tests(uint32 ctx, const Port &win)
{
	static const char *const op_names[16] = {"GL_CLEAR", "GL_AND", "GL_AND_REVERSE", "GL_COPY", "GL_AND_INVERTED", "GL_NOOP",
		"GL_XOR", "GL_OR", "GL_NOR", "GL_EQUIV", "GL_INVERT", "GL_OR_REVERSE", "GL_COPY_INVERTED", "GL_OR_INVERTED",
		"GL_NAND", "GL_SET"};
	// Colours with bits of every kind in each channel
	const uint32 d = 0x9c5a33, s = 0xc6a50f;
	char what[100];
	for (int op = 0; op < 16; op++) {
		clear(0, 0, 0);
		C(glDisable, GL_COLOR_LOGIC_OP);
		color_bytes(d);
		quad(-1, -1, 1, 1);
		C(glEnable, GL_COLOR_LOGIC_OP);
		C(glLogicOp, GL_CLEAR + op);
		color_bytes(s);
		quad(-1, -1, 0, 1);
		C(aglSwapBuffers, ctx);
		snprintf(what, sizeof(what), "logic op %s on the bits of %06x and %06x", op_names[op], s, d);
		expect(what, win, 16, 32, logic_result(op, s, d), 0);
		expect("  and the frame beside it stays", win, 48, 32, d, 0);
	}
	// GL_XOR drawn twice gives the frame back: in two draws, and in one whose
	// quads lie over each other; three times, it is drawn once
	for (int times = 2; times <= 3; times++)
		for (int one_draw = 0; one_draw < 2; one_draw++) {
			clear(0, 0, 0);
			C(glDisable, GL_COLOR_LOGIC_OP);
			color_bytes(d);
			quad(-1, -1, 1, 1);
			C(glEnable, GL_COLOR_LOGIC_OP);
			C(glLogicOp, 0x1506);
			color_bytes(s);
			if (one_draw) {
				C(glBegin, GL_QUADS);
				for (int i = 0; i < times; i++) {
					C(glVertex3f, -1.0, -1.0, 0.0); C(glVertex3f, 0.5, -1.0, 0.0);
					C(glVertex3f, 0.5, 1.0, 0.0); C(glVertex3f, -1.0, 1.0, 0.0);
				}
				C(glEnd);
			} else
				for (int i = 0; i < times; i++)
					quad(-1, -1, 0.5f, 1);
			C(aglSwapBuffers, ctx);
			snprintf(what, sizeof(what), "GL_XOR %d times over, in %s", times, one_draw ? "one glBegin" : "as many draws");
			expect(what, win, 16, 32, times == 2 ? d : s ^ d, 0);
		}
	// Under the colour mask, the depth test and the scissor box, as any fragment
	clear(0, 0, 0);
	C(glDisable, GL_COLOR_LOGIC_OP);
	color_bytes(d);
	quad(-1, -1, 1, 1);
	C(glEnable, GL_COLOR_LOGIC_OP);
	C(glLogicOp, 0x1506);
	C(glColorMask, 1, 0, 1, 1);
	C(glEnable, GL_SCISSOR_TEST);
	C(glScissor, 0, 0, 24, 64);
	color_bytes(s);
	quad(-1, -1, 1, 1);
	C(glDisable, GL_SCISSOR_TEST);
	C(glColorMask, 1, 1, 1, 1);
	C(aglSwapBuffers, ctx);
	expect("GL_XOR under a colour mask: green stays", win, 16, 32, ((s ^ d) & 0xff00ff) | (d & 0x00ff00), 0);
	expect("GL_XOR outside the scissor box: nothing", win, 32, 32, d, 0);
	C(glDisable, GL_COLOR_LOGIC_OP);
}

// --- Points, lines and polygons to OpenGL 1.2.1 (3.3 to 3.5): sizes, and antialiasing by coverage ---

// The part of window pixel (px, py), y up, inside a shape: 16 by 16 places
// in the pixel are tried and, where they do not agree, 128 by 128 (so no
// shape here is thinner than a 16th). This is the reference the GPU's
// coverage is held to.
template <class Inside> static double covered(int px, int py, Inside inside)
{
	int n = 0;
	for (int j = 0; j < 16; j++)
		for (int i = 0; i < 16; i++)
			n += inside(px + (i + 0.5) / 16, py + (j + 0.5) / 16) ? 1 : 0;
	if (n == 0 || n == 256)
		return n / 256.0;
	n = 0;
	for (int j = 0; j < 128; j++)
		for (int i = 0; i < 128; i++)
			n += inside(px + (i + 0.5) / 128, py + (j + 0.5) / 128) ? 1 : 0;
	return n / 16384.0;
}

// The window against a shape drawn white on black by alpha: every pixel's
// red is 255 times the part of it inside the shape, to 'tolerance'. Prints
// the worst pixel.
template <class Inside> static void expect_coverage(const char *what, uint32 ctx, const Port &win, Inside inside, int tolerance)
{
	C(aglSwapBuffers, ctx);
	int worst = 0, wx = 0, wy = 0, wgot = 0, wwant = 0;
	double total_got = 0, total_want = 0;
	for (int y = 0; y < 64; y++)
		for (int x = 0; x < 64; x++) {
			const int got = (pixel(win, x, 63 - y) >> 16) & 255;
			const int want = (int)(covered(x, y, inside) * 255 + 0.5);
			total_got += got;
			total_want += want;
			const int d = got > want ? got - want : want - got;
			if (d > worst) {
				worst = d; wx = x; wy = y; wgot = got; wwant = want;
			}
		}
	const bool ok = worst <= tolerance;
	checks++;
	printf("%s  %-46s worst %d of 255 at %d,%d (%d, wanted %d); sum %.0f, wanted %.0f\n", ok ? "ok  " : "FAIL", what, worst, wx, wy,
		wgot, wwant, total_got / 255, total_want / 255);
	if (!ok)
		failures++;
}

static void smooth_tests(uint32 ctx, const Port &win)
{
	enum { GL_POINT_SMOOTH = 0xb10, GL_LINE_SMOOTH = 0xb20, GL_POLYGON_SMOOTH = 0xb41, GL_LINE_STIPPLE = 0xb24,
		GL_ONE_ = 1 };
	printf("\nPoints, lines and polygons: sizes and coverage\n");
	reset_state();
	C(glMatrixMode, GL_PROJECTION);
	C(glOrtho, 0, 64, 0, 64, -1, 1);
	C(glMatrixMode, GL_MODELVIEW);
	C(glEnable, GL_BLEND);
	C(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	// Plain: whole pixels, sizes rounded and held to the greatest (50 and 10)
	static const struct { float size, x, y; int x0, y0, n; const char *what; } points[] = {
		{3, 20.5f, 30.5f, 19, 29, 3, "point of 3: three pixels square round its pixel"},
		{2, 20.2f, 30.7f, 19, 30, 2, "point of 2: round the nearest pixel corner"},
		{60, 30.5f, 30.5f, 6, 6, 50, "point of 60: 50, the greatest"}
	};
	for (size_t i = 0; i < sizeof(points) / sizeof(points[0]); i++) {
		clear(0, 0, 0);
		C(glPointSize, points[i].size);
		C(glBegin, GL_POINTS);
		C(glVertex3f, points[i].x, points[i].y, 0.0);
		C(glEnd);
		const int x0 = points[i].x0, y0 = points[i].y0, n = points[i].n;
		expect_coverage(points[i].what, ctx, win, [=](double x, double y) { return x >= x0 && x < x0 + n && y >= y0 && y < y0 + n; }, 0);
	}
	C(glPointSize, 1.0);
	static const struct { float width, y; int y0, n; const char *what; } lines[] = {
		{1, 20.5f, 20, 1, "line of 1: its row"}, {2, 20.2f, 19, 2, "line of 2 low in its row: that row and the one below"},
		{2, 20.8f, 20, 2, "line of 2 high in its row: that row and the one above"}, {3, 20.5f, 19, 3, "line of 3: a row either side"},
		{20, 20.5f, 16, 10, "line of 20: 10, the greatest"}
	};
	for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
		clear(0, 0, 0);
		C(glLineWidth, lines[i].width);
		C(glBegin, GL_LINES);
		C(glVertex3f, 8.0, lines[i].y, 0.0);
		C(glVertex3f, 40.0, lines[i].y, 0.0);
		C(glEnd);
		const int y0 = lines[i].y0, n = lines[i].n;
		expect_coverage(lines[i].what, ctx, win, [=](double x, double y) { return x >= 8 && x < 40 && y >= y0 && y < y0 + n; }, 0);
	}

	// Smooth points: discs
	C(glEnable, GL_POINT_SMOOTH);
	static const struct { float size, x, y; const char *what; } discs[] = {
		{1, 20.5f, 30.5f, "smooth point of 1 on a pixel's centre"}, {1, 21, 30, "smooth point of 1 on a pixel corner"},
		{7.5f, 20.3f, 30.6f, "smooth point of 7.5"}, {24, 31.7f, 32.2f, "smooth point of 24"}, {0.5f, 20.4f, 30.4f, "smooth point of a half"},
		{60, 32, 32, "smooth point of 60: 50"}
	};
	for (size_t i = 0; i < sizeof(discs) / sizeof(discs[0]); i++) {
		clear(0, 0, 0);
		C(glPointSize, discs[i].size);
		C(glBegin, GL_POINTS);
		C(glVertex3f, discs[i].x, discs[i].y, 0.0);
		C(glEnd);
		const double cx = discs[i].x, cy = discs[i].y, r = (discs[i].size > 50 ? 50 : discs[i].size) / 2;
		expect_coverage(discs[i].what, ctx, win, [=](double x, double y) { return (x - cx) * (x - cx) + (y - cy) * (y - cy) < r * r; }, 3);
	}
	C(glDisable, GL_POINT_SMOOTH);
	C(glPointSize, 1.0);

	// Smooth lines: rectangles
	C(glEnable, GL_LINE_SMOOTH);
	static const struct { float width, x0, y0, x1, y1; int tolerance; const char *what; } rects[] = {
		{1, 8.5f, 20.5f, 40.5f, 20.5f, 2, "smooth line of 1 along a row"}, {2, 8.25f, 20.25f, 40.75f, 20.25f, 2, "smooth line of 2 between rows"},
		{1, 20.25f, 5.125f, 20.25f, 50.875f, 2, "smooth line of 1 up a column"}, {1, 5.2f, 5.7f, 50.3f, 20.9f, 2, "smooth line of 1, slanted"},
		{3.5f, 10, 10, 40, 50, 2, "smooth line of 3.5, steep"}, {6, 10, 50, 50, 10, 2, "smooth line of 6 on the diagonal"},
		{0.5f, 8, 20.5f, 40, 20.5f, 2, "smooth line of a half"}, {20, 8, 30, 40, 30, 2, "smooth line of 20: 10"}
	};
	for (size_t i = 0; i < sizeof(rects) / sizeof(rects[0]); i++) {
		clear(0, 0, 0);
		C(glLineWidth, rects[i].width);
		C(glBegin, GL_LINES);
		C(glVertex3f, rects[i].x0, rects[i].y0, 0.0);
		C(glVertex3f, rects[i].x1, rects[i].y1, 0.0);
		C(glEnd);
		const double ax = rects[i].x0, ay = rects[i].y0, dx = rects[i].x1 - ax, dy = rects[i].y1 - ay, len = sqrt(dx * dx + dy * dy);
		const double hw = (rects[i].width > 10 ? 10 : rects[i].width) / 2;
		expect_coverage(rects[i].what, ctx, win, [=](double x, double y) {
			const double along = ((x - ax) * dx + (y - ay) * dy) / len, across = ((x - ax) * -dy + (y - ay) * dx) / len;
			return along >= 0 && along < len && across >= -hw && across < hw;
		}, rects[i].tolerance);
	}
	// Stippled: 4 units on, 4 off along the line
	clear(0, 0, 0);
	C(glLineWidth, 2.0);
	C(glEnable, GL_LINE_STIPPLE);
	C(glLineStipple, 1, 0x0f0f);
	C(glBegin, GL_LINES);
	C(glVertex3f, 8.0, 20.0, 0.0);
	C(glVertex3f, 40.0, 20.0, 0.0);
	C(glEnd);
	C(glDisable, GL_LINE_STIPPLE);
	expect_coverage("smooth stippled line", ctx, win, [=](double x, double y) {
		return x >= 8 && x < 40 && y >= 19 && y < 21 && ((int)floor(x - 8) & 4) == 0; }, 2);
	C(glDisable, GL_LINE_SMOOTH);
	C(glLineWidth, 1.0);

	// Smooth polygons
	C(glEnable, GL_POLYGON_SMOOTH);
	static const struct { int n; float v[10]; int tolerance; const char *what; } polys[] = {
		{3, {10.3f, 10.2f, 50.7f, 15.1f, 22.4f, 48.8f}, 2, "smooth triangle"},
		{4, {10.25f, 10.5f, 40.75f, 10.5f, 40.75f, 30.25f, 10.25f, 30.25f}, 2, "smooth quad along the pixels"},
		{4, {30, 8, 52, 30, 30, 52, 8, 30}, 2, "smooth quad on the diagonal"},
		{4, {8, 20, 50, 24.5f, 50, 25.1f, 8, 20.6f}, 2, "smooth quad thinner than a pixel"},
		{5, {20, 8, 44, 12, 52, 34, 30, 54, 9, 36}, 2, "smooth polygon of five"}
	};
	for (size_t i = 0; i < sizeof(polys) / sizeof(polys[0]); i++) {
		clear(0, 0, 0);
		const int n = polys[i].n;
		const float *v = polys[i].v;
		C(glBegin, 9);			// GL_POLYGON
		for (int k = 0; k < n; k++)
			C(glVertex3f, v[2 * k], v[2 * k + 1], 0.0);
		C(glEnd);
		expect_coverage(polys[i].what, ctx, win, [=](double x, double y) {
			for (int k = 0; k < n; k++) {
				const double ax = v[2 * k], ay = v[2 * k + 1], bx = v[2 * ((k + 1) % n)], by = v[2 * ((k + 1) % n) + 1];
				if ((bx - ax) * (y - ay) - (by - ay) * (x - ax) < 0)
					return false;
			}
			return true;
		}, polys[i].tolerance);
	}
	// Polygons that share edges fill the pixels along them between them, when
	// their fragments are added up: a fan round a point
	clear(0, 0, 0);
	C(glBlendFunc, GL_SRC_ALPHA, GL_ONE_);
	C(glBegin, GL_TRIANGLES);
	static const float rim[5][2] = {{8.3f, 9.1f}, {55.2f, 12.6f}, {50.4f, 52.3f}, {12.7f, 55.9f}, {8.3f, 9.1f}};
	for (int k = 0; k < 4; k++) {
		C(glVertex3f, 30.4f, 31.7f, 0.0);
		C(glVertex3f, rim[k][0], rim[k][1], 0.0);
		C(glVertex3f, rim[k + 1][0], rim[k + 1][1], 0.0);
	}
	C(glEnd);
	expect_coverage("smooth triangles that share edges: no seams", ctx, win, [=](double x, double y) {
		for (int k = 0; k < 4; k++)
			if ((rim[k + 1][0] - rim[k][0]) * (y - rim[k][1]) - (rim[k + 1][1] - rim[k][1]) * (x - rim[k][0]) < 0)
				return false;
		return true;
	}, 3);		// Two coverages added: 3 of 255 on a GPU that interpolates the edge distances less finely
	C(glDisable, GL_POLYGON_SMOOTH);
	C(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	C(glDisable, GL_BLEND);
	reset_state();
}

// --- GL_CLAMP and texture borders ---
//
// OpenGL 1.2.1, 3.8.4 to 3.8.7, worked out here texel by texel and compared
// with the window: under a linear filter GL_CLAMP mixes the border in at
// the texture's edges, the border colour or the image's own border texels.

enum { GL_TEXTURE_1D = 0xde0, GL_TEXTURE_BORDER_COLOR = 0x1004, GL_LINEAR_MIPMAP_NEAREST = 0x2701, GL_LINEAR_MIPMAP_LINEAR = 0x2703,
	GL_TEXTURE_WRAP_S = 0x2802, GL_TEXTURE_WRAP_T = 0x2803, GL_CLAMP = 0x2900, GL_REPEAT = 0x2901, GL_CLAMP_TO_EDGE = 0x812f };

// A texel of the test texture: level, and place counted from inside the border (-1 and the size are the border's)
static void clamp_texel(int level, int i, int j, uint8 *rgba)
{
	uint32 h = (uint32)(level * 7919 + (i + 2) * 104729 + (j + 2) * 1299709);
	h ^= h >> 13; h *= 0x5bd1e995; h ^= h >> 15;
	rgba[0] = (uint8)h; rgba[1] = (uint8)(h >> 8); rgba[2] = (uint8)(h >> 16); rgba[3] = 255;
}

struct ClampCase {
	int w, h;				// Level 0, inside the border; h is 1 for a 1D texture
	bool one_d, texels;		// 1D; border texels (else the border colour)
	uint32 wrap_s, wrap_t, min_filter, mag_filter;
	float border[4];
};

static void clamp_fetch(const ClampCase &c, int level, int i, int j, double *out)
{
	const int n[2] = {std::max(c.w >> level, 1), c.one_d ? 1 : std::max(c.h >> level, 1)};
	int p[2] = {i, c.one_d ? 0 : j};
	const uint32 wrap[2] = {c.wrap_s, c.one_d ? (uint32)GL_CLAMP_TO_EDGE : c.wrap_t};
	bool outside = false;
	for (int k = 0; k < 2; k++) {
		if (wrap[k] == GL_REPEAT)
			p[k] = ((p[k] % n[k]) + n[k]) % n[k];
		else if (wrap[k] == GL_CLAMP_TO_EDGE)
			p[k] = std::min(std::max(p[k], 0), n[k] - 1);
		else {
			p[k] = std::min(std::max(p[k], -1), n[k]);
			outside = outside || p[k] < 0 || p[k] >= n[k];
		}
	}
	if (outside && !c.texels) {
		for (int k = 0; k < 4; k++)
			out[k] = c.border[k];
		return;
	}
	uint8 t[4];
	clamp_texel(level, p[0], p[1], t);
	for (int k = 0; k < 4; k++)
		out[k] = t[k] / 255.0;
}

static void clamp_level(const ClampCase &c, int level, bool linear, double s, double t, double *out)
{
	const int nx = std::max(c.w >> level, 1), ny = c.one_d ? 1 : std::max(c.h >> level, 1);
	if (c.wrap_s != GL_REPEAT)
		s = std::min(std::max(s, 0.0), 1.0);
	if (c.wrap_t != GL_REPEAT)
		t = std::min(std::max(t, 0.0), 1.0);
	const double u = s * nx, v = t * ny;
	if (!linear) {
		int i = (int)floor(u), j = (int)floor(v);
		if (c.wrap_s != GL_REPEAT) i = std::min(i, nx - 1);
		if (c.wrap_t != GL_REPEAT) j = std::min(j, ny - 1);
		clamp_fetch(c, level, i, j, out);
		return;
	}
	const int i0 = (int)floor(u - 0.5), j0 = (int)floor(v - 0.5);
	const double a = u - 0.5 - i0, b = c.one_d ? 0 : v - 0.5 - j0;
	double t00[4], t10[4], t01[4], t11[4];
	clamp_fetch(c, level, i0, j0, t00);
	clamp_fetch(c, level, i0 + 1, j0, t10);
	clamp_fetch(c, level, i0, j0 + 1, t01);
	clamp_fetch(c, level, i0 + 1, j0 + 1, t11);
	for (int k = 0; k < 4; k++)
		out[k] = (t00[k] * (1 - a) + t10[k] * a) * (1 - b) + (t01[k] * (1 - a) + t11[k] * a) * b;
}

// The texture's colour at (s, t) where one pixel is 'scale' texels of level 0
static uint32 clamp_reference(const ClampCase &c, double s, double t, double scale)
{
	const double lambda = log2(scale);
	const bool mag_linear = c.mag_filter == GL_LINEAR;
	const bool min_linear = c.min_filter == GL_LINEAR || c.min_filter == GL_LINEAR_MIPMAP_NEAREST || c.min_filter == GL_LINEAR_MIPMAP_LINEAR;
	const bool mip_nearest = c.min_filter == GL_LINEAR_MIPMAP_NEAREST || c.min_filter == GL_NEAREST_MIPMAP_NEAREST;
	const bool mip_linear = c.min_filter == GL_LINEAR_MIPMAP_LINEAR;
	int top = 0;
	while ((std::max(c.w, c.h) >> (top + 1)) > 0)
		top++;
	double out[4];
	if (lambda <= (mag_linear && !min_linear && (mip_nearest || mip_linear) ? 0.5 : 0.0))
		clamp_level(c, 0, mag_linear, s, t, out);
	else if (mip_nearest)
		clamp_level(c, lambda <= 0.5 ? 0 : std::min((int)ceil(lambda + 0.5) - 1, top), min_linear, s, t, out);
	else if (mip_linear) {
		const int d1 = std::min((int)floor(lambda), top), d2 = std::min(d1 + 1, top);
		double one[4], two[4];
		clamp_level(c, d1, min_linear, s, t, one);
		clamp_level(c, d2, min_linear, s, t, two);
		const double f = lambda - floor(lambda);
		for (int k = 0; k < 4; k++)
			out[k] = one[k] * (1 - f) + two[k] * f;
	} else
		clamp_level(c, 0, min_linear, s, t, out);
	return (uint32)(out[0] * 255 + 0.5) << 16 | (uint32)(out[1] * 255 + 0.5) << 8 | (uint32)(out[2] * 255 + 0.5);
}

// Draws the case's texture on a square of 'size' pixels with s and t from -0.5 to 1.5, and checks every pixel
static void clamp_check(const char *what, uint32 ctx, const Port &win, const ClampCase &c, int size, int tolerance = 2)
{
	const uint32 target = c.one_d ? GL_TEXTURE_1D : GL_TEXTURE_2D;
	const uint32 name = alloc(4);
	C(glGenTextures, 1, name);
	C(glBindTexture, target, ReadMacInt32(name));
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	const int b = c.texels ? 1 : 0;
	const bool mips = c.min_filter != GL_LINEAR && c.min_filter != GL_NEAREST;
	for (int level = 0; ; level++) {
		const int lw = std::max(c.w >> level, 1), lh = c.one_d ? 1 : std::max(c.h >> level, 1);
		const int iw = lw + 2 * b, ih = c.one_d ? 1 : lh + 2 * b;
		const uint32 data = alloc(4 * iw * ih);
		for (int j = 0; j < ih; j++)
			for (int i = 0; i < iw; i++) {
				uint8 t[4];
				clamp_texel(level, i - b, c.one_d ? 0 : j - b, t);
				for (int k = 0; k < 4; k++)
					WriteMacInt8(data + 4 * (j * iw + i) + k, t[k]);
			}
		if (c.one_d)
			C(glTexImage1D, GL_TEXTURE_1D, level, GL_RGBA, iw, b, GL_RGBA, GL_UNSIGNED_BYTE, data);
		else
			C(glTexImage2D, GL_TEXTURE_2D, level, GL_RGBA, iw, ih, b, GL_RGBA, GL_UNSIGNED_BYTE, data);
		if (!mips || (lw == 1 && lh == 1))
			break;
	}
	C(glTexParameteri, target, GL_TEXTURE_MIN_FILTER, c.min_filter);
	C(glTexParameteri, target, GL_TEXTURE_MAG_FILTER, c.mag_filter);
	C(glTexParameteri, target, GL_TEXTURE_WRAP_S, c.wrap_s);
	if (!c.one_d)
		C(glTexParameteri, target, GL_TEXTURE_WRAP_T, c.wrap_t);
	C(glTexParameterfv, target, GL_TEXTURE_BORDER_COLOR, put_floats({c.border[0], c.border[1], c.border[2], c.border[3]}));
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	C(glEnable, target);
	clear(0, 0, 0);
	C(glBegin, GL_QUADS);
	C(glTexCoord2f, -0.5, -0.5); C(glVertex3f, 0.0, 0.0, 0.0);
	C(glTexCoord2f, 1.5, -0.5); C(glVertex3f, (float)size, 0.0, 0.0);
	C(glTexCoord2f, 1.5, 1.5); C(glVertex3f, (float)size, (float)size, 0.0);
	C(glTexCoord2f, -0.5, 1.5); C(glVertex3f, 0.0, (float)size, 0.0);
	C(glEnd);
	C(aglSwapBuffers, ctx);
	C(glDisable, target);
	C(glDeleteTextures, 1, name);
	int worst = 0, wx = 0, wy = 0;
	uint32 wgot = 0, wwant = 0;
	for (int y = 0; y < size; y++)
		for (int x = 0; x < size; x++) {
			const uint32 got = pixel(win, x, 63 - y);
			const uint32 want = clamp_reference(c, -0.5 + 2.0 * (x + 0.5) / size, -0.5 + 2.0 * (y + 0.5) / size, 2.0 * c.w / size);
			for (int k = 0; k < 24; k += 8) {
				const int d = abs((int)((got >> k) & 255) - (int)((want >> k) & 255));
				if (d > worst) {
					worst = d; wx = x; wy = y; wgot = got; wwant = want;
				}
			}
		}
	const bool ok = worst <= tolerance;
	checks++;
	printf("%s  %-58s worst %d of 255 at %d,%d (%06x, wanted %06x)\n", ok ? "ok  " : "FAIL", what, worst, wx, wy, wgot, wwant);
	if (!ok)
		failures++;
}

static void clamp_tests(uint32 ctx, const Port &win)
{
	printf("\nGL_CLAMP and texture borders\n");
	reset_state();
	C(glMatrixMode, GL_PROJECTION);
	C(glOrtho, 0, 64, 0, 64, -1, 1);
	C(glMatrixMode, GL_MODELVIEW);
	const uint32 C_ = GL_CLAMP, R = GL_REPEAT, E = GL_CLAMP_TO_EDGE, L = GL_LINEAR, N = GL_NEAREST;
	static const struct { const char *what; ClampCase c; int size; } cases[] = {
		{"GL_REPEAT, linear: the sampler's own", {4, 4, false, false, R, R, L, L, {1, 0, 1, 1}}, 64},
		{"GL_CLAMP_TO_EDGE, linear: the edge's texels", {4, 4, false, false, E, E, L, L, {1, 0, 1, 1}}, 64},
		{"GL_CLAMP, nearest: no border", {4, 4, false, false, C_, C_, N, N, {1, 0, 1, 1}}, 64},
		{"GL_CLAMP, linear: half the border colour at the edges", {4, 4, false, false, C_, C_, L, L, {1, 0, 1, 1}}, 64},
		{"GL_CLAMP on s, GL_REPEAT on t", {4, 4, false, false, C_, R, L, L, {0, 1, 0, 1}}, 64},
		{"GL_CLAMP_TO_EDGE on s, GL_CLAMP on t", {4, 8, false, false, E, C_, L, L, {0, 1, 0, 1}}, 64},
		{"GL_CLAMP, linear, border texels", {4, 4, false, true, C_, C_, L, L, {1, 0, 1, 1}}, 64},
		{"border texels under GL_REPEAT: not sampled", {4, 4, false, true, R, R, L, L, {1, 0, 1, 1}}, 64},
		{"border texels, GL_CLAMP on s alone", {8, 4, false, true, C_, R, L, L, {1, 0, 1, 1}}, 64},
		{"1D, GL_CLAMP, linear: the border colour at both ends", {4, 1, true, false, C_, C_, L, L, {1, 1, 0, 1}}, 64},
		{"1D, GL_CLAMP, linear, border texels", {4, 1, true, true, C_, C_, L, L, {1, 1, 0, 1}}, 64},
		{"minified to level 1 (mipmap nearest), border colour", {16, 16, false, false, C_, C_, GL_LINEAR_MIPMAP_NEAREST, L, {1, 0, 1, 1}}, 16},
		{"minified to level 1, border texels of level 1", {16, 16, false, true, C_, C_, GL_LINEAR_MIPMAP_NEAREST, L, {1, 0, 1, 1}}, 16},
		{"minified to level 2 (mipmap linear), border texels", {16, 16, false, true, C_, C_, GL_LINEAR_MIPMAP_LINEAR, L, {1, 0, 1, 1}}, 8},
		{"between levels 0 and 1 (mipmap linear), border texels", {16, 16, false, true, C_, C_, GL_LINEAR_MIPMAP_LINEAR, L, {1, 0, 1, 1}}, 24},
		{"between levels 1 and 2, border colour", {16, 16, false, false, C_, C_, GL_LINEAR_MIPMAP_LINEAR, L, {0.2f, 0.4f, 0.6f, 1}}, 12},
		{"1D minified between levels, border texels", {16, 1, true, true, C_, C_, GL_LINEAR_MIPMAP_LINEAR, L, {1, 0, 1, 1}}, 24},
		{"magnified with nearest, minifying linear: nearest", {16, 16, false, false, C_, C_, L, N, {1, 0, 1, 1}}, 64},
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
		clamp_check(cases[i].what, ctx, win, cases[i].c, cases[i].size);
	reset_state();
}

static void gpu_state_tests(uint32 ctx, const Port &win)
{
	printf("\nBlend equations, logic ops, texture environments\n");
	reset_state();
	const float dst[4] = {0.6f, 0.5f, 0.6f, 1}, src[4] = {0.8f, 0.4f, 0.1f, 0.5f};
	C(glBlendFunc, GL_ONE, GL_ONE);
	C(glBlendEquationEXT, GL_FUNC_SUBTRACT_EXT);
	over_check(ctx, win, "blend subtract: source less destination", GL_BLEND, dst, src, 0x330000);
	C(glBlendEquationEXT, GL_FUNC_REVERSE_SUBTRACT_EXT);
	over_check(ctx, win, "blend reverse subtract", GL_BLEND, dst, src, 0x001a80);
	C(glBlendEquationEXT, GL_MIN_EXT);
	over_check(ctx, win, "blend min", GL_BLEND, dst, src, 0x99661a);
	C(glBlendEquationEXT, GL_MAX_EXT);
	over_check(ctx, win, "blend max", GL_BLEND, dst, src, 0xcc8099);
	C(glBlendEquationEXT, GL_FUNC_ADD_EXT);
	C(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	over_check(ctx, win, "blend add again, by alpha", GL_BLEND, dst, src, 0xb3735a);

	// The constant factors (EXT_blend_color) through the GPU's blend
	// constant, and a pair that needs its colour and its alpha both
	C(glBlendColor, 0.5, 0.25, 1.0, 0.75);
	C(glBlendFunc, 0x8001, 0);			// GL_CONSTANT_COLOR, GL_ZERO
	over_check(ctx, win, "blend: source times the constant colour", GL_BLEND, dst, src, 0x661a1a);
	C(glBlendFunc, 0x8003, 0x8004);		// GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA
	over_check(ctx, win, "blend: a fade by the constant alpha", GL_BLEND, dst, src, 0xbf6c39);
	C(glBlendFunc, 0x8001, 0x8004);		// GL_CONSTANT_COLOR, GL_ONE_MINUS_CONSTANT_ALPHA
	over_check(ctx, win, "blend: constant colour and one minus constant alpha", GL_BLEND, dst, src, 0x8c3940);
	C(glBlendFunc, 0x8002, 0x8003);		// GL_ONE_MINUS_CONSTANT_COLOR, GL_CONSTANT_ALPHA
	over_check(ctx, win, "blend: one minus constant colour and constant alpha", GL_BLEND, dst, src, 0xd9ac73);
	C(glBlendFunc, 0x300, 0x306);		// GL_SRC_COLOR, GL_DST_COLOR: each on the side OpenGL 1.1 kept it from
	over_check(ctx, win, "blend: source squared plus destination squared", GL_BLEND, dst, src, 0xff695e);
	C(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	// The 16 logic ops, on colours whose three channels and a second pair's
	// make every combination of source and destination bit. Blending is on
	// too: the logic op wins.
	static const char *const op_names[16] = {"GL_CLEAR", "GL_AND", "GL_AND_REVERSE", "GL_COPY", "GL_AND_INVERTED", "GL_NOOP",
		"GL_XOR", "GL_OR", "GL_NOR", "GL_EQUIV", "GL_INVERT", "GL_OR_REVERSE", "GL_COPY_INVERTED", "GL_OR_INVERTED",
		"GL_NAND", "GL_SET"};
	C(glEnable, GL_BLEND);
	for (int op = 0; op < 16; op++)
		for (int round = 0; round < 2; round++) {
			const uint32 s = round ? 0x0000ff : 0xffff00, d = round ? 0x00ff00 : 0xff00ff;
			uint32 want;
			switch (GL_CLEAR + op) {
			case 0x1500: want = 0; break;
			case 0x1501: want = s & d; break;
			case 0x1502: want = s & ~d; break;
			case 0x1503: want = s; break;
			case 0x1504: want = ~s & d; break;
			case 0x1505: want = d; break;
			case 0x1506: want = s ^ d; break;
			case 0x1507: want = s | d; break;
			case 0x1508: want = ~(s | d); break;
			case 0x1509: want = ~(s ^ d); break;
			case 0x150a: want = ~d; break;
			case 0x150b: want = s | ~d; break;
			case 0x150c: want = ~s; break;
			case 0x150d: want = ~s | d; break;
			case 0x150e: want = ~(s & d); break;
			default: want = 0xffffff; break;
			}
			const float df[4] = {(float)(d >> 16 & 1), (float)(d >> 8 & 1), (float)(d & 1), 1};
			const float sf[4] = {(float)(s >> 16 & 1), (float)(s >> 8 & 1), (float)(s & 1), 0.5f};
			char what[80];
			snprintf(what, sizeof(what), "logic op %s, %s", op_names[op], round ? "second colours" : "first colours");
			C(glLogicOp, GL_CLEAR + op);
			over_check(ctx, win, what, GL_COLOR_LOGIC_OP, df, sf, want & 0xffffff, 0);
		}
	C(glDisable, GL_BLEND);
	logic_bit_tests(ctx, win);
	C(glLogicOp, GL_COPY);

	// GL_BLEND: the fragment towards the environment colour by the texture's
	reset_state();
	C(glEnable, GL_TEXTURE_2D);
	texture(2, 2, {{0x80ff00ff}});
	C(glTexEnvfv, GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, put_floats({1, 0, 0.5f, 1}));
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_BLEND);
	clear(0, 0, 0);
	C(glColor4f, 0.2f, 0.4f, 0.8f, 1.0f);
	quad(-1, -1, 1, 1);
	C(aglSwapBuffers, ctx);
	expect("texenv BLEND: towards the environment colour", win, 32, 32, 0x9900cc);
	if (gpu::TextureUnits() >= 2) {
		// The same on unit 1, over unit 0's GL_REPLACE of a grey texture
		C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		texture(2, 2, {{0x336699ff}});
		C(glActiveTextureARB, GL_TEXTURE1_ARB);
		C(glEnable, GL_TEXTURE_2D);
		texture(2, 2, {{0x80ff00ff}});
		C(glTexEnvfv, GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, put_floats({1, 0, 0.5f, 1}));
		C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_BLEND);
		clear(0, 0, 0);
		quad_units(-1, -1, 1, 1, false);
		C(aglSwapBuffers, ctx);
		expect("texenv BLEND on unit 1", win, 32, 32, 0x990099);
		C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		C(glDisable, GL_TEXTURE_2D);
		C(glActiveTextureARB, GL_TEXTURE0_ARB);
	}

	// The LOD bias: 4 texels over 64 pixels is level 0 by 4 levels
	reset_state();
	C(glEnable, GL_TEXTURE_2D);
	texture(4, 4, {{0xff0000ff}, {0x00ff00ff}, {0x0000ffff}}, GL_NEAREST_MIPMAP_NEAREST);
	static const struct { float bias; uint32 want; const char *what; } biases[] = {
		{0, 0xff0000, "LOD bias 0: level 0"}, {5, 0x00ff00, "LOD bias 5: level 1"}, {6, 0x0000ff, "LOD bias 6: level 2"},
		{0, 0xff0000, "LOD bias 0 again"}
	};
	for (size_t i = 0; i < 4; i++) {
		C(glTexEnvf, GL_TEXTURE_FILTER_CONTROL_EXT, GL_TEXTURE_LOD_BIAS_EXT, biases[i].bias);
		clear(0, 0, 0);
		quad(-1, -1, 1, 1);
		C(aglSwapBuffers, ctx);
		expect(biases[i].what, win, 32, 32, biases[i].want, 0);
	}
	reset_state();
}

static void fog_tests(uint32 ctx, const Port &win)
{
	printf("\nFog\n");
	C(glEnable, GL_FOG);
	C(glFogi, GL_FOG_MODE, GL_LINEAR);
	C(glFogf, GL_FOG_START, 0);
	C(glFogf, GL_FOG_END, 1);
	C(glFogfv, GL_FOG_COLOR, put_floats({0, 0, 0, 0}));
	fog_check(ctx, win, "fog linear 0..1, eye depth 0.5: half", -0.5f, 0x808080);

	C(glDisable, GL_FOG);
	fog_check(ctx, win, "fog off: the colour as it is", -0.5f, 0xffffff, 0);
	C(glEnable, GL_FOG);

	C(glFogi, GL_FOG_MODE, GL_EXP);
	C(glFogf, GL_FOG_DENSITY, 1);
	fog_check(ctx, win, "fog EXP density 1, depth 0.5: exp(-0.5)", -0.5f, 0x9b9b9b);
	C(glFogi, GL_FOG_MODE, GL_EXP2);
	fog_check(ctx, win, "fog EXP2 density 1, depth 0.5: exp(-0.25)", -0.5f, 0xc6c6c6);
	C(glFogi, GL_FOG_MODE, GL_LINEAR);

	C(glFogfv, GL_FOG_COLOR, put_floats({0, 0, 1, 0}));
	fog_check(ctx, win, "fog colour blue, depth 0.5: half blue", -0.5f, 0x8080ff);
	C(glFogfv, GL_FOG_COLOR, put_floats({0, 0, 0, 0}));

	C(glFogf, GL_FOG_START, 0.25f);
	C(glFogf, GL_FOG_END, 0.75f);
	fog_check(ctx, win, "fog linear 0.25..0.75, depth 0.5: half", -0.5f, 0x808080);
	C(glFogf, GL_FOG_END, 0.25f);
	fog_check(ctx, win, "fog linear 0..0.25, depth 0.5: clamped to fog", -0.5f, 0x000000, 0);
	C(glFogf, GL_FOG_START, 0);
	C(glFogf, GL_FOG_END, 1);

	// Per vertex: the factor is 1 at the left edge (depth 0) and 0 at the right (depth 1)
	reset_state();
	clear(0, 0, 0);
	C(glColor4f, 1, 1, 1, 1);
	C(glBegin, GL_QUADS);
	C(glVertex3f, -1, -1, 0); C(glVertex3f, 1, -1, -1); C(glVertex3f, 1, 1, -1); C(glVertex3f, -1, 1, 0);
	C(glEnd);
	C(aglSwapBuffers, ctx);
	expect("fog per vertex: half at the middle", win, 32, 32, 0x808080);
	expect("fog per vertex: nearly white at the left", win, 1, 32, 0xf9f9f9);

	// Textured: MODULATE and DECAL take the fog after the texture
	reset_state();
	C(glEnable, GL_TEXTURE_2D);
	texture(1, 1, {{0xffffffff}});
	C(glColor4f, 1, 0, 0, 1);
	clear(0, 0, 0);
	quad(-1, -1, 1, 1, -0.5f);
	C(aglSwapBuffers, ctx);
	expect("fog textured MODULATE: red at half", win, 32, 32, 0x800000);

	reset_state();
	C(glEnable, GL_TEXTURE_2D);
	texture(1, 1, {{0xffffffff}});
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL);
	C(glColor4f, 1, 0, 0, 1);
	clear(0, 0, 0);
	quad(-1, -1, 1, 1, -0.5f);
	C(aglSwapBuffers, ctx);
	expect("fog textured DECAL: white at half", win, 32, 32, 0x808080);

	// Untextured again, and off
	C(glDisable, GL_FOG);
	fog_check(ctx, win, "fog off again: the colour as it is", -0.5f, 0xffffff, 0);
	C(glDisable, GL_TEXTURE_2D);
	reset_state();
}

// --- A frame of very many vertices ---

// More vertices in a frame than the GPU side keeps at once (gpu_sdl.cpp,
// VERTS_MOST), the first 120,000 of them in one glBegin, which keeps fewer
// still (gl_vertex.cpp): the frame goes to the GPU in parts. With one added
// to one, a pixel shows whether every triangle was drawn once; the depth
// test, whether the parts were drawn on the same depth buffer.
static void many_vertex_tests(uint32 ctx, const Port &win)
{
	printf("\nVery many vertices\n");
	reset_state();
	C(glClearColor, 0, 0, 0, 1);
	C(glClear, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	C(glEnable, GL_DEPTH_TEST);
	C(glDepthFunc, GL_LESS);
	// Near, over the top rows
	C(glColor4f, 0, 0, 1, 1);
	quad(-1, 0.75f, 1, 1, -0.5f);
	C(glEnable, GL_BLEND);
	C(glBlendFunc, GL_ONE, GL_ONE);
	// The left half: one strip from the bottom to the top
	const int steps = 60000;
	C(glColor4f, 0.5f, 0.25f, 0, 1);
	C(glBegin, GL_TRIANGLE_STRIP);
	for (int i = 0; i < steps; i++) {
		const float y = -1 + 2.0f * i / (steps - 1);
		C(glVertex3f, -1, y, 0);
		C(glVertex3f, 0, y, 0);
	}
	C(glEnd);
	// The right half: 80,000 quads side by side, 400 across and 200 up
	C(glColor4f, 0, 0.5f, 0.25f, 1);
	for (int j = 0; j < 200; j++)
		for (int i = 0; i < 400; i++) {
			const float x0 = i / 400.0f, x1 = (i + 1) / 400.0f, y0 = -1 + j / 100.0f, y1 = -1 + (j + 1) / 100.0f;
			C(glBegin, GL_QUADS);
			C(glVertex3f, x0, y0, 0); C(glVertex3f, x1, y0, 0); C(glVertex3f, x1, y1, 0); C(glVertex3f, x0, y1, 0);
			C(glEnd);
		}
	expect_value("many vertices: no error", C(glGetError), 0);
	C(aglSwapBuffers, ctx);
	static const int ys[] = {1, 9, 20, 31, 32, 40, 47, 55};		// Window rows from the top; the first 8 are the near quad's
	for (size_t k = 0; k < sizeof(ys) / sizeof(ys[0]); k++) {
		const bool near = ys[k] < 8;
		expect(near ? "many vertices: the strip is behind the near quad" : "many vertices: the strip, each triangle once",
			win, 5 + 3 * (int)k, ys[k], near ? 0x0000ff : 0x804000);
		expect(near ? "many vertices: the quads are behind it too" : "many vertices: the quads, each once",
			win, 34 + 3 * (int)k, ys[k], near ? 0x0000ff : 0x008040);
	}
	reset_state();
}

// --- Timing ---

// "gltest bench [FRAMES]": the processor time the library takes for a frame
// of each kind of drawing, without the swap (the GPU's time to draw and to
// give the picture back is not in it). The least of the frames is printed:
// compare two builds on the same machine in turn.
static double now_ms()
{
	return SDL_GetPerformanceCounter() * 1000.0 / SDL_GetPerformanceFrequency();
}

static const int BENCH_QUADS = 2000;		// In each frame

// The frame's quads, each small and at its own place and depth
static void bench_corner(int q, int k, float *xyz)
{
	const float x = -0.9f + 1.8f * (q % 50) / 50, y = -0.9f + 1.8f * (q / 50) / 40;
	xyz[0] = x + (k == 1 || k == 2 ? 0.03f : 0);
	xyz[1] = y + (k >= 2 ? 0.03f : 0);
	xyz[2] = -0.5f + (q & 15) / 16.0f;
}

static void bench_immediate()
{
	C(glBegin, GL_QUADS);
	for (int q = 0; q < BENCH_QUADS; q++)
		for (int k = 0; k < 4; k++) {
			float p[3];
			bench_corner(q, k, p);
			C(glColor4f, 0.5f, k * 0.25f, 1, 1);
			C(glTexCoord2f, k & 1, k >> 1);
			C(glNormal3f, 0, 0, 1);
			C(glVertex3f, p[0], p[1], p[2]);
		}
	C(glEnd);
}

struct BenchArrays {
	uint32 xyz, colours, st, normals, indices;
};

static BenchArrays bench_arrays()
{
	BenchArrays b;
	b.xyz = alloc(BENCH_QUADS * 4 * 12);
	b.colours = alloc(BENCH_QUADS * 4 * 4);
	b.st = alloc(BENCH_QUADS * 4 * 8);
	b.normals = alloc(BENCH_QUADS * 4 * 12);
	b.indices = alloc(BENCH_QUADS * 6 * 4);
	static const int corner[6] = {0, 1, 2, 0, 2, 3};
	for (int q = 0; q < BENCH_QUADS; q++) {
		for (int k = 0; k < 4; k++) {
			const int i = q * 4 + k;
			float p[3];
			bench_corner(q, k, p);
			const float st[2] = {(float)(k & 1), (float)(k >> 1)}, n[3] = {0, 0, 1};
			for (int j = 0; j < 3; j++) {
				uint32 u;
				memcpy(&u, &p[j], 4); WriteMacInt32(b.xyz + i * 12 + 4 * j, u);
				memcpy(&u, &n[j], 4); WriteMacInt32(b.normals + i * 12 + 4 * j, u);
			}
			for (int j = 0; j < 2; j++) {
				uint32 u;
				memcpy(&u, &st[j], 4); WriteMacInt32(b.st + i * 8 + 4 * j, u);
			}
			WriteMacInt32(b.colours + i * 4, 0x80ff40ff + (k << 20));
		}
		for (int k = 0; k < 6; k++)
			WriteMacInt32(b.indices + (q * 6 + k) * 4, q * 4 + corner[k]);
	}
	return b;
}

static void bench_run(const char *what, uint32 ctx, int frames, void (*frame)(const BenchArrays &), const BenchArrays &b)
{
	double least = 1e30, sum = 0;
	for (int i = 0; i < frames; i++) {
		C(glClear, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
		const double t0 = now_ms();
		frame(b);
		const double t = now_ms() - t0;
		sum += t;
		if (t < least)
			least = t;
		C(aglSwapBuffers, ctx);
	}
	printf("bench %-34s least %.3f ms, mean %.3f ms a frame (%d quads)\n", what, least, sum / frames, BENCH_QUADS);
}

static void bench(uint32 ctx, int frames)
{
	const BenchArrays b = bench_arrays();
	const uint32 tex = texture(2, 2, {{0xffffffff, 0xff808080, 0xff808080, 0xffffffff}});
	reset_state();
	C(glEnable, GL_DEPTH_TEST);
	C(glEnable, GL_TEXTURE_2D);
	C(glBindTexture, GL_TEXTURE_2D, tex);
	C(glVertexPointer, 3, GL_FLOAT, 0, b.xyz);
	C(glColorPointer, 4, GL_UNSIGNED_BYTE, 0, b.colours);
	C(glTexCoordPointer, 2, GL_FLOAT, 0, b.st);
	C(glNormalPointer, GL_FLOAT, 0, b.normals);

	bench_run("immediate, textured", ctx, frames, [](const BenchArrays &) { bench_immediate(); }, b);

	C(glEnableClientState, GL_VERTEX_ARRAY);
	C(glEnableClientState, GL_COLOR_ARRAY);
	C(glEnableClientState, GL_TEXTURE_COORD_ARRAY);
	bench_run("glDrawElements, textured", ctx, frames, [](const BenchArrays &a) {
		C(glDrawElements, GL_TRIANGLES, BENCH_QUADS * 6, GL_UNSIGNED_INT, a.indices);
	}, b);
	bench_run("glDrawElements, locked arrays", ctx, frames, [](const BenchArrays &a) {
		C(glLockArraysEXT, 0, BENCH_QUADS * 4);
		C(glDrawElements, GL_TRIANGLES, BENCH_QUADS * 6, GL_UNSIGNED_INT, a.indices);
		C(glUnlockArraysEXT);
	}, b);

	// Lighting, fog and a generated texture coordinate: every per-vertex step
	C(glEnableClientState, GL_NORMAL_ARRAY);
	C(glEnable, GL_LIGHTING);
	C(glEnable, GL_LIGHT0);
	C(glEnable, GL_FOG);
	C(glEnable, GL_TEXTURE_GEN_S);
	C(glTexGeni, GL_S, GL_TEXTURE_GEN_MODE, GL_SPHERE_MAP);
	bench_run("glDrawArrays, lit, fog, texgen", ctx, frames, [](const BenchArrays &) {
		C(glDrawArrays, GL_QUADS, 0, BENCH_QUADS * 4);
	}, b);

	// Clipped: the quads reach past the near plane and a user clip plane
	C(glDisable, GL_LIGHTING);
	C(glDisable, GL_FOG);
	C(glDisable, GL_TEXTURE_GEN_S);
	C(glDisableClientState, GL_NORMAL_ARRAY);
	C(glClipPlane, GL_CLIP_PLANE0, put_doubles({1, 0, 0, 0.011}));
	C(glEnable, GL_CLIP_PLANE0);
	C(glMatrixMode, GL_MODELVIEW);
	C(glTranslatef, 0, 0, 0.6f);
	bench_run("glDrawElements, clipped", ctx, frames, [](const BenchArrays &a) {
		C(glDrawElements, GL_TRIANGLES, BENCH_QUADS * 6, GL_UNSIGNED_INT, a.indices);
	}, b);
}

#include "gltest_gl12.inc"

// --- The texture environments (tests/opengl/texenv_cases.inc) ---
//
// The cases that tests/opengl/test_texenv.cpp draws on the software GPU,
// here on the host's: every older environment for every base format, every
// function, source, operand and scale of the combiners (EXT and
// ARB_texture_env_combine, the two texture_env_dot3), on one unit and two,
// with the colour sum, fog and the alpha test after them, against what the
// texts say. Only the cases that differ are printed.

const int TE_W = 64, TE_H = 64;
static uint32 te_floats(std::initializer_list<float> v) { return put_floats(v); }
static float te_float_at(uint32 at) { return read_float(at); }
static uint32 te_pixel(int x, int y) { return read_pixel(x, y); }
static void te_report(const char *what, bool ok, const char *detail)
{
	checks++;
	if (ok)
		return;
	failures++;
	printf("FAIL  %s%s%s\n", what, *detail ? ": " : "", detail);
}

#include "../../../tests/opengl/texenv_cases.inc"

static void texenv_tests(uint32 ctx)
{
	printf("\nTexture environments and combiners\n");
	Port port = make_port(240, 120, 64, 64);
	expect_value("texture environments: aglSetCurrentContext", C(aglSetCurrentContext, ctx), 1);
	expect_value("texture environments: aglSetDrawable", C(aglSetDrawable, ctx, port.port), 1);
	const int before = checks, failed = failures;
	const uint32 mark = ram_next;
	te_tests();
	ram_next = mark;		// What the cases put in the guest's memory is done with
	printf("%s  %d checks of the texture environments, %d failed\n", failures == failed ? "ok  " : "FAIL", checks - before,
		failures - failed);
}

// --- "gltest fill [QUADS] [REPS]": the GPU's time for a filled pixel ---
//
// QUADS quads over a 640 by 480 window, then glFinish and one pixel read
// back, so that the GPU's work is inside the time; the same with no quad is
// taken off. The least of REPS. "gltest bench" times the library's share of
// a frame and does not see what a fragment costs: this does.
static double fill_time(int quads, int reps, bool textured)
{
	double least = 1e30;
	for (int r = 0; r < reps; r++) {
		C(glClear, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
		read_pixel(1, 1);
		const double t0 = now_ms();
		for (int q = 0; q < quads; q++) {
			C(glBegin, GL_QUADS);
			C(glColor3f, 0.2f, 0.4f, 0.6f);
			if (textured) C(glTexCoord2f, 0.0f, 0.0f);
			C(glVertex2f, -1.0f, -1.0f);
			if (textured) C(glTexCoord2f, 4.0f, 0.0f);
			C(glVertex2f, 1.0f, -1.0f);
			if (textured) C(glTexCoord2f, 4.0f, 4.0f);
			C(glVertex2f, 1.0f, 1.0f);
			if (textured) C(glTexCoord2f, 0.0f, 4.0f);
			C(glVertex2f, -1.0f, 1.0f);
			C(glEnd);
		}
		C(glFinish);
		read_pixel(1, 1);
		const double t = now_ms() - t0;
		if (t < least)
			least = t;
	}
	return least;
}

static void fill_case(const char *what, int quads, int reps, bool textured)
{
	const double none = fill_time(0, reps, textured), all = fill_time(quads, reps, textured);
	printf("fill %-28s %8.4f ns a pixel (%d quads %.2f ms, none %.2f ms)\n", what, (all - none) * 1e6 / (double(quads) * 640 * 480), quads, all, none);
}

static void fill_bench(uint32 ctx, int quads, int reps)
{
	Port big = make_port(0, 0, 640, 480);
	C(aglSetDrawable, ctx, big.port);
	C(aglSetCurrentContext, ctx);
	reset_state();
	C(glViewport, 0, 0, 640, 480);
	fill_case("nothing switched on", quads, reps, false);
	C(glEnable, GL_DEPTH_TEST);
	C(glDepthFunc, GL_LEQUAL);
	fill_case("GL_DEPTH_TEST, GL_LEQUAL", quads, reps, false);
	C(glDisable, GL_DEPTH_TEST);
	const uint32 tex = texture(2, 2, {{0xffffffff, 0xff808080, 0xff808080, 0xffffffff}});
	C(glEnable, GL_TEXTURE_2D);
	C(glBindTexture, GL_TEXTURE_2D, tex);
	fill_case("GL_TEXTURE_2D, GL_NEAREST", quads, reps, true);
	C(glEnable, GL_BLEND);
	C(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	fill_case("textured, GL_BLEND", quads, reps, true);
	C(glDisable, GL_BLEND);

	// The cases that need more of the fragment shader, as glbench's fill
	// group draws them
	enum { GL_RGB_SCALE = 0x8573, GL_COLOR_SUM = 0x8458, GL_XOR = 0x1506, GL_POLYGON_STIPPLE = 0xb42, GL_POLYGON_SMOOTH = 0xb41 };
	const uint32 tex256 = texture(256, 256, {{0xffffffff, 0xff808080, 0xff404040}});
	C(glBindTexture, GL_TEXTURE_2D, tex256);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL12_COMBINE);
	C(glTexEnvi, GL_TEXTURE_ENV, GL12_COMBINE_RGB, GL_MODULATE);
	C(glTexEnvf, GL_TEXTURE_ENV, GL_RGB_SCALE, 2.0f);
	fill_case("GL_COMBINE, GL_RGB_SCALE 2", quads, reps, true);
	C(glTexEnvf, GL_TEXTURE_ENV, GL_RGB_SCALE, 1.0f);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	C(glDisable, GL_TEXTURE_2D);

	const uint32 tex3d = alloc(4);
	C(glGenTextures, 1, tex3d);
	C(glBindTexture, GL12_TEXTURE_3D, ReadMacInt32(tex3d));
	volume_level(0, 16, 16, 16, gl12_slices);
	C(glTexParameteri, GL12_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	C(glTexParameteri, GL12_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	C(glEnable, GL12_TEXTURE_3D);
	fill_case("GL_TEXTURE_3D, 16 cubed", quads, reps, true);
	C(glDisable, GL12_TEXTURE_3D);

	C(glEnable, GL_COLOR_SUM);
	C(glSecondaryColor3fEXT, 0.0f, 0.0f, 0.5f);
	fill_case("GL_COLOR_SUM", quads, reps, false);
	C(glSecondaryColor3fEXT, 0.0f, 0.0f, 0.0f);
	C(glDisable, GL_COLOR_SUM);

	C(glEnable, GL_COLOR_LOGIC_OP);
	C(glLogicOp, GL_XOR);
	fill_case("GL_COLOR_LOGIC_OP, GL_XOR", quads, reps, false);
	C(glLogicOp, GL_COPY);
	C(glDisable, GL_COLOR_LOGIC_OP);

	const uint32 pattern = alloc(128);
	for (int i = 0; i < 128; i++)
		WriteMacInt8(pattern + i, i % 2 ? 0xaa : 0x55);
	C(glPolygonStipple, pattern);
	C(glEnable, GL_POLYGON_STIPPLE);
	fill_case("GL_POLYGON_STIPPLE", quads, reps, false);
	C(glDisable, GL_POLYGON_STIPPLE);

	C(glEnable, GL_POLYGON_SMOOTH);
	C(glEnable, GL_BLEND);
	fill_case("GL_POLYGON_SMOOTH, GL_BLEND", quads, reps, false);
	C(glDisable, GL_BLEND);
	C(glDisable, GL_POLYGON_SMOOTH);
}

// --- Many textures in one frame ---
//
// DRAWS quads, each with the next of TEXTURES textures of one texel, in
// one frame: each is a batch of its own. The quads go round the 256 cells
// of the window, 4 by 4 pixels each, so a cell ends with the colour of the
// last quad drawn into it, and the swap shows whether every batch came out,
// in order. The glbench case that binds each of 1024 textures in turn with
// a triangle draws this way.
static uint32 binds_colour(int k)
{
	return (uint32)((k * 53 + 17) & 0xff) << 16 | (uint32)((k * 29 + 64) & 0xff) << 8 | (uint32)((k >> 2 ^ k * 7) & 0xff);
}

static void binds_frame(int textures, int draws)
{
	for (int i = 0; i < draws; i++) {
		C(glBindTexture, GL_TEXTURE_2D, (uint32)(1000 + i % textures));
		const int cell = i % 256;
		const float x0 = -1 + (cell % 16) * 0.125f, y0 = -1 + (cell / 16) * 0.125f;
		C(glBegin, GL_QUADS);
		C(glVertex2f, x0, y0); C(glVertex2f, x0 + 0.125f, y0);
		C(glVertex2f, x0 + 0.125f, y0 + 0.125f); C(glVertex2f, x0, y0 + 0.125f);
		C(glEnd);
	}
}

// Six cells by name, then the number of cells of all 256 that differ
static void binds_cells(const char *what, const Port &win, int textures, int draws)
{
	uint32 wrong = 0;
	for (int cell = 0; cell < 256; cell++) {
		int last = draws - 1;
		while (last >= 0 && last % 256 != cell)
			last--;
		const int x = (cell % 16) * 4 + 1, y = 62 - (cell / 16) * 4;
		const uint32 want = last >= 0 ? binds_colour(last % textures) : 0;
		if (cell % 51 == 0)
			expect(what, win, x, y, want, 0);
		if ((pixel(win, x, y) & 0xffffff) != want)
			wrong++;
	}
	expect_value("binds: cells of 256 with another colour", wrong, 0);
}

static void binds_textures(int textures)
{
	const uint32 texel = alloc(4);
	for (int k = 0; k < textures; k++) {
		C(glBindTexture, GL_TEXTURE_2D, (uint32)(1000 + k));
		WriteMacInt32(texel, binds_colour(k) << 8 | 0xff);	// RGBA bytes
		C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
		C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	}
}

// The frame FRAMES times, timed with "gltest binds [TEXTURES] [DRAWS]
// [FRAMES]". The main run draws it once with more batches than Direct3D 12
// takes in one command buffer (gpu_sdl.cpp, batches_per_command).
static void binds_bench(uint32 ctx, const Port &win, int textures, int draws, int frames, bool timed = true)
{
	reset_state();
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	binds_textures(textures);
	C(glEnable, GL_TEXTURE_2D);
	double least = 1e30;
	for (int f = 0; f < frames; f++) {
		clear(0, 0, 0);
		const double t0 = now_ms();
		binds_frame(textures, draws);
		C(aglSwapBuffers, ctx);
		const double t = now_ms() - t0;
		if (t < least)
			least = t;
	}
	if (timed)
		printf("binds %d textures, %d draws: least %.3f ms a frame, with the swap\n", textures, draws, least);
	binds_cells("binds: each cell has its last quad's texture", win, textures, draws);
	C(glDisable, GL_TEXTURE_2D);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	C(glBindTexture, GL_TEXTURE_2D, 0);
	const uint32 name = alloc(4);
	for (int k = 0; k < textures; k++) {
		WriteMacInt32(name, (uint32)(1000 + k));
		C(glDeleteTextures, 1, name);
	}
}

// --- What one meeting with the GPU costs ---

static const char *waits_only = NULL;	// Only the cases whose names have this in them

template <class Before, class Call>
static void waits_case(const char *what, int calls, Before before, Call call)
{
	if (waits_only && !strstr(what, waits_only))
		return;
	std::vector<double> t;
	for (int i = 0; i < calls; i++) {
		before();
		const double t0 = now_ms();
		call();
		t.push_back((now_ms() - t0) * 1000);
	}
	std::sort(t.begin(), t.end());
	printf("waits %-44s median %8.1f us, least %8.1f us\n", what, t[t.size() / 2], t[0]);
}

static void waits_triangle()
{
	C(glBegin, GL_TRIANGLES);
	C(glVertex2f, -0.5f, -0.5f);
	C(glVertex2f, 0.5f, -0.5f);
	C(glVertex2f, 0, 0.5f);
	C(glEnd);
}

// "gltest waits [CALLS]": read-backs and swaps in a window of the screen's
// size, as the OpenGL benchmark's (tools/gl/glbench.py), each timed CALLS
// times; the median and the least, in microseconds
static void waits_bench(uint32 ctx, int calls)
{
	Port big = make_port(0, 0, SW, SH);
	C(aglSetDrawable, ctx, big.port);
	C(glViewport, 0, 0, SW, SH);
	reset_state();
	const uint32 px = alloc(SW * SH * 4);
	auto none = [] {};
	waits_case("glReadPixels 1 by 1, after a triangle", calls, waits_triangle,
		[px] { C(glReadPixels, SW / 2, SH / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px); });
	waits_case("glReadPixels 16 by 16, nothing drawn", calls, none,
		[px] { C(glReadPixels, 0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, px); });
	waits_case("glReadPixels of the window, after a triangle", calls, waits_triangle,
		[px] { C(glReadPixels, 0, 0, SW, SH, GL_RGBA, GL_UNSIGNED_BYTE, px); });
	waits_case("glFinish, after a triangle", calls, waits_triangle, [] { C(glFinish); });
	waits_case("glFinish, nothing drawn", calls, none, [] { C(glFinish); });
	waits_case("glFinish and glReadPixels 1 by 1, after a triangle", calls, waits_triangle, [px] {
		C(glFinish);
		C(glReadPixels, SW / 2, SH / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	});
	waits_case("glFinish and aglSwapBuffers, after a triangle", calls, waits_triangle, [ctx] {
		C(glFinish);
		C(aglSwapBuffers, ctx);
	});
	waits_case("aglSwapBuffers, nothing drawn", calls, none, [ctx] { C(aglSwapBuffers, ctx); });
	waits_case("aglSwapBuffers, after a triangle", calls, waits_triangle, [ctx] { C(aglSwapBuffers, ctx); });

	// What the CPU does for small pictures and re-specified textures: the
	// calls and a glFlush, which sends them and waits for nothing
	const uint32 bits = alloc(256 * 256 * 4);
	for (int i = 0; i < 256 * 256 * 4; i++)
		WriteMacInt8(bits + i, (uint8)(i * 7));
	auto flush = [] { C(glFlush); };
	// Then the same, read back, and ended by glFinish: what the GPU takes
	// for it too
	for (int wait = 0; wait < 3; wait++) {
		auto end = [wait, px] {
			if (wait == 1)
				C(glReadPixels, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
			else if (wait == 2)
				C(glFinish);
			else
				C(glFlush);
		};
		const char *how = wait == 1 ? "and a glReadPixels of 1 by 1" : wait == 2 ? "and glFinish" : "and glFlush";
		char name[80];
		snprintf(name, sizeof(name), "64 glBitmap of 8 by 8, %s", how);
		waits_case(name, calls, flush, [bits, end] {
			C(glRasterPos2f, -0.9f, -0.9f);
			for (int i = 0; i < 64; i++)
				C(glBitmap, 8, 8, 0.0f, 0.0f, 9.0f, 0.0f, bits);
			end();
		});
		snprintf(name, sizeof(name), "64 glDrawPixels of 16 by 16, %s", how);
		waits_case(name, calls, flush, [bits, end] {
			for (int i = 0; i < 64; i++) {
				C(glRasterPos2f, -0.9f + 0.02f * (i & 31), -0.9f);
				C(glDrawPixels, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, bits);
			}
			end();
		});
		const uint32 tex = texture(256, 256, {{0xc0c0c0ff}});
		C(glEnable, GL_TEXTURE_2D);
		snprintf(name, sizeof(name), "glTexImage2D of 256 by 256, a triangle, %s", how);
		waits_case(name, calls, flush, [bits, tex, end] {
			C(glBindTexture, GL_TEXTURE_2D, tex);
			C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, bits);
			waits_triangle();
			end();
		});
		C(glDisable, GL_TEXTURE_2D);
	}
	// What the GPU keeps up with: 16 in a row, each without a wait, then one
	const uint32 tex = texture(256, 256, {{0xc0c0c0ff}});
	C(glEnable, GL_TEXTURE_2D);
	waits_case("16 glTexImage2D of 256 by 256, each with a triangle, and a glReadPixels of 1 by 1", calls / 4, flush, [bits, tex, px] {
		C(glBindTexture, GL_TEXTURE_2D, tex);
		for (int i = 0; i < 16; i++) {
			C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, bits);
			waits_triangle();
		}
		C(glReadPixels, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	});
	C(glDisable, GL_TEXTURE_2D);

	// To the front buffer, once the video driver calls GLVBL(): glFinish puts
	// the picture into the window before it returns, glFlush sends for it
	// and returns (it goes in at the next call, in the next case's set-up)
	GLVBL();
	C(glDrawBuffer, GL_FRONT);
	waits_case("glFinish to the front, after a triangle", calls, waits_triangle, [] { C(glFinish); });
	waits_case("glFlush to the front, after a triangle", calls, waits_triangle, [] { C(glFlush); });
	C(glGetError);
	C(glDrawBuffer, GL_BACK);
}

// "gltest first [WAIT_MS]": the first draw in each of a few states, timed
// from the call to glFinish's return, against the least of five more in
// that state. A first draw makes the state's GPU pipeline unless it was
// made ahead (gpu_sdl.cpp, GL_PREWARM). The driver may keep what it
// compiled for a program from one run to the next (NVIDIA's do, by the
// program's name): a copy under a name not run before shows what a user
// meets the first time. WAIT_MS passes between the context's making and the
// first draw, as a program's own start-up would.
static void first_draws(int wait_ms)
{
	enum { GL_ZERO = 0, GL_ONE = 1, GL_ONE_MINUS_DST_COLOR = 0x307 };
	static const struct {
		const char *name;
		bool depth, mask, blend, picture;
		uint32 func, src, dst;
	} cases[] = {
		{"plain", false, true, false, false, 0, 0, 0},
		{"glDrawPixels", false, true, false, true, 0, 0, 0},
		{"depth LEQUAL", true, true, false, false, GL_LEQUAL, 0, 0},
		{"depth LESS", true, true, false, false, GL_LESS, 0, 0},
		{"blend SRC_ALPHA", false, true, true, false, 0, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA},
		{"depth LEQUAL, no write, blend SRC_ALPHA", true, false, true, false, GL_LEQUAL, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA},
		{"depth LEQUAL, no write, blend ONE ONE", true, false, true, false, GL_LEQUAL, GL_ONE, GL_ONE},
		{"no depth, no write, blend SRC_ALPHA", false, false, true, false, 0, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA},
		{"blend ONE_MINUS_DST_COLOR ZERO (not made ahead)", false, true, true, false, 0, GL_ONE_MINUS_DST_COLOR, GL_ZERO},
	};
	SDL_Delay(wait_ms);
	reset_state();
	C(glMatrixMode, GL_PROJECTION); C(glLoadIdentity);
	C(glOrtho, 0, 64, 0, 64, -1, 1);
	C(glMatrixMode, GL_MODELVIEW); C(glLoadIdentity);
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 4);
	const uint32 img = put_bytes({255, 0, 0, 255,  0, 255, 0, 255,   0, 0, 255, 255,  255, 255, 255, 255});
	double firsts = 0;
	for (const auto &c : cases) {
		if (c.depth) {
			C(glEnable, GL_DEPTH_TEST);
			C(glDepthFunc, c.func);
		} else
			C(glDisable, GL_DEPTH_TEST);
		C(glDepthMask, c.mask ? 1 : 0);
		if (c.blend) {
			C(glEnable, GL_BLEND);
			C(glBlendFunc, c.src, c.dst);
		} else
			C(glDisable, GL_BLEND);
		double t[6];
		for (int r = 0; r < 6; r++) {
			const double t0 = now_ms();
			if (c.picture) {
				C(glRasterPos2i, 4 + r, 4);
				C(glDrawPixels, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, img);
			} else
				quad(4 + r, 4, 20 + r, 20, 0);
			C(glFinish);
			t[r] = now_ms() - t0;
		}
		const double then = *std::min_element(t + 1, t + 6);
		firsts += t[0];
		printf("first %s: %.2f ms (then %.2f ms)\n", c.name, t[0], then);
	}
	printf("first draws: %.2f ms in all\n", firsts);
	C(glDepthMask, 1);
	reset_state();
}

int main(int argc, char **argv)
{
	if (!SDL_Init(SDL_INIT_VIDEO)) {
		printf("SDL_Init: %s; trying without a display\n", SDL_GetError());
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
		if (!SDL_Init(SDL_INIT_VIDEO)) {
			printf("SDL_Init: %s\n", SDL_GetError());
			return 2;
		}
	}
	if (!gpu::Available()) {
		printf("no GPU: %s\n", gpu::DriverName());
		return 2;
	}
	printf("GPU API: %s\n", gpu::DriverName());
	guest_memory = (uint8 *)calloc(RAM_SIZE + SCREEN_SIZE + SHEEPMEM_SIZE, 1);
	VModes[0].viRowBytes = SW * 4;
	VModes[0].viXsize = SW;
	VModes[0].viYsize = SH;

	GLInit();
	set_gamma(mac_ramp);		// The driver's, before any program loads the library
	expect_value("gamma: the Mac's own ramp is not applied", GLGammaRamp() == NULL, 1);
	call(GL_INIT_CALL | GLLayout());

	// A double-buffered context with depth, in a 64 by 64 window at 100, 50
	const uint32 attribs = put_ints({AGL_RGBA, AGL_DOUBLEBUFFER, AGL_DEPTH_SIZE, 16, AGL_NONE});
	const uint32 pix = C(aglChoosePixelFormat, 0, 0, attribs);
	const uint32 ctx = C(aglCreateContext, pix, 0);
	if (!pix || !ctx) {
		printf("no context: pixel format 0x%x, context 0x%x\n", pix, ctx);
		return 2;
	}
	Port win = make_port(100, 50, 64, 64);
	fill_screen(0x404040);
	expect_value("aglSetDrawable", C(aglSetDrawable, ctx, win.port), 1);
	expect_value("aglSetCurrentContext", C(aglSetCurrentContext, ctx), 1);
	expect_value("glGetError", C(glGetError), 0);
	const uint32 vp = alloc(16);
	C(glGetIntegerv, GL_VIEWPORT, vp);
	expect_value("viewport width", ReadMacInt32(vp + 8), 64);
	// What the pixel format and the context say of depth and auxiliary
	// buffers: 32 bits of depth whatever was asked for (16 here), as Apple's
	// says; and 4 auxiliary buffers whatever was asked for, as Apple's has
	{
		const uint32 v = alloc(16);
		expect_value("AGL_DEPTH_SIZE of a format asked for 16", (C(aglDescribePixelFormat, pix, 12, v), ReadMacInt32(v)), 32);
		expect_value("GL_DEPTH_BITS", (C(glGetIntegerv, 0x0D56, v), ReadMacInt32(v)), 32);
		expect_value("AGL_AUX_BUFFERS of the format", (C(aglDescribePixelFormat, pix, 7, v), ReadMacInt32(v)), 4);
		expect_value("GL_AUX_BUFFERS", (C(glGetIntegerv, 0x0C00, v), ReadMacInt32(v)), 4);
		const uint32 four = C(aglChoosePixelFormat, 0, 0, put_ints({AGL_RGBA, 7, 4, AGL_NONE}));
		expect_value("a format with 4 auxiliary buffers: one", four != 0, 1);
		expect_value("AGL_DEPTH_SIZE of a format with no depth", (C(aglDescribePixelFormat, four, 12, v), ReadMacInt32(v)), 0);
		C(aglDestroyPixelFormat, four);
		expect_value("a format with 5 auxiliary buffers: none",
			C(aglChoosePixelFormat, 0, 0, put_ints({AGL_RGBA, 7, 5, AGL_NONE})), 0);
		C(aglGetError);
	}

	// "gltest early": the combiners are the first thing drawn, straight after
	// the context was made, while what they need may still be in the making
	// (gpu::PrepareCombiners): those draws must wait for it and come out right
	if (argc > 1 && strcmp(argv[1], "early") == 0) {
		texenv_tests(ctx);
		printf("%d of %d checks failed\n", failures, checks);
		return failures ? 1 : 0;
	}
	if (argc > 1 && strcmp(argv[1], "first") == 0) {
		first_draws(argc > 2 ? atoi(argv[2]) : 0);
		printf("%d of %d checks failed\n", failures, checks);
		return failures ? 1 : 0;
	}
	if (argc > 1 && strcmp(argv[1], "fill") == 0) {
		fill_bench(ctx, argc > 2 ? atoi(argv[2]) : 200, argc > 3 ? atoi(argv[3]) : 5);
		return 0;
	}
	if (argc > 1 && strcmp(argv[1], "bench") == 0) {
		bench(ctx, argc > 2 ? atoi(argv[2]) : 200);
		return 0;
	}
	if (argc > 1 && strcmp(argv[1], "waits") == 0) {
		waits_only = argc > 3 ? argv[3] : NULL;
		waits_bench(ctx, argc > 2 ? atoi(argv[2]) : 200);
		return 0;
	}
	if (argc > 1 && strcmp(argv[1], "binds") == 0) {
		binds_bench(ctx, win, argc > 2 ? atoi(argv[2]) : 1024, argc > 3 ? atoi(argv[3]) : 20000, argc > 4 ? atoi(argv[4]) : 3);
		printf("%d of %d checks failed\n", failures, checks);
		return failures ? 1 : 0;
	}

	// Clear and present
	clear(1, 0.5f, 0);
	C(aglSwapBuffers, ctx);
	expect("clear shows in the window", win, 1, 1, 0xff8000);
	expect("...at its far corner", win, 63, 63, 0xff8000);
	{
		Port outside = win;
		outside.gx = 99;
		expect("...and not left of it", outside, 0, 10, 0x404040);
		outside.gx = 100; outside.gy = 114;
		expect("...nor below it", outside, 10, 0, 0x404040);
	}

	// A window over part of ours: visRgn is ours less (40..64, 0..20)
	{
		const uint32 rgn = alloc(64);
		uint32 p = rgn + 10;
		const int16 lines[] = {0, 0, 40, 0x7fff, 20, 40, 64, 0x7fff, 64, 0, 64, 0x7fff, 0x7fff};
		for (int16 v : lines) { WriteMacInt16(p, v); p += 2; }
		WriteMacInt16(rgn, p - rgn);
		WriteMacInt16(rgn + 2, 0); WriteMacInt16(rgn + 4, 0);
		WriteMacInt16(rgn + 6, 64); WriteMacInt16(rgn + 8, 64);
		const uint32 rect = ReadMacInt32(win.vis_h);
		WriteMacInt32(win.vis_h, rgn);
		fill_screen(0x404040);
		clear(0, 0, 1);
		C(aglSwapBuffers, ctx);
		expect("visRgn: the other window is left alone", win, 50, 10, 0x404040);
		expect("visRgn: beside it", win, 30, 10, 0x0000ff);
		expect("visRgn: below it", win, 50, 30, 0x0000ff);
		WriteMacInt32(win.vis_h, rect);
	}

	reset_state();

	// Depth
	C(glEnable, GL_DEPTH_TEST);
	C(glDepthFunc, GL_LESS);
	clear(0, 0, 0);
	C(glColor3f, 1, 0, 0); quad(-1, -1, 1, 1, 0.5f);
	C(glColor3f, 0, 0, 1); quad(-1, -1, 0, 1, -0.5f);
	C(glColor3f, 0, 1, 0); quad(-1, -1, 1, 1, 0.8f);
	C(aglSwapBuffers, ctx);
	expect("depth: nearer quad in front", win, 16, 32, 0x0000ff);
	expect("depth: farther quad hidden", win, 48, 32, 0xff0000);
	reset_state();

	// Blending
	clear(0, 0, 1);
	C(glEnable, GL_BLEND);
	C(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	C(glColor4f, 1, 0, 0, 0.5f);
	quad(-1, -1, 1, 1);
	C(aglSwapBuffers, ctx);
	expect("blend: half red over blue", win, 32, 32, 0x800080);
	reset_state();

	// Lighting. The quad's pixels are the lit colour, whatever glColor says.
	// The light is head on, so a white 0.8 diffuse material shows 0.2 * 0.2
	// ambient plus 0.8 * N.L = 0.84, grey, 0xd6d6d6.
	reset_state();
	C(glNormal3f, 0, 0, 1);
	C(glEnable, GL_LIGHTING);
	C(glEnable, GL_LIGHT0);
	clear(0, 0, 0);
	C(glColor3f, 1, 0, 0);
	quad(-1, -1, 1, 1);
	C(aglSwapBuffers, ctx);
	C(glGetError);
	expect("lighting: head-on light, glColor ignored", win, 32, 32, 0xd6d6d6);

	// The light's position is taken at glLight, with the modelview then: the
	// light stays at (0, -sin 60, cos 60) after the modelview is reset, so
	// N.L is cos 60 = 0.5, 0.04 + 0.4, 0x70
	C(glLoadIdentity);
	C(glRotatef, 60, 1, 0, 0);
	C(glLightfv, GL_LIGHT0, GL_POSITION, put_floats({0, 0, 1, 0}));
	C(glLoadIdentity);
	clear(0, 0, 0);
	quad(-1, -1, 1, 1);
	C(aglSwapBuffers, ctx);
	C(glGetError);
	expect("lighting: position taken with the modelview at glLight", win, 32, 32, 0x707070);
	C(glLightfv, GL_LIGHT0, GL_POSITION, put_floats({0, 0, 1, 0}));

	// Two-sided: a clockwise quad (its back to the viewer) with its normal
	// pointing away from the light shows the back colour, lit, 0xd6d6d6;
	// one-sided, it shows the front colour, 0.04, 0x0a0a0a
	C(glNormal3f, 0, 0, -1);
	for (int two = 1; two >= 0; two--) {
		C(glLightModeli, GL_LIGHT_MODEL_TWO_SIDE, two);
		clear(0, 0, 0);
		C(glBegin, GL_QUADS);
		C(glVertex3f, -1, -1, 0); C(glVertex3f, -1, 1, 0); C(glVertex3f, 1, 1, 0); C(glVertex3f, 1, -1, 0);
		C(glEnd);
		C(aglSwapBuffers, ctx);
		C(glGetError);
		C(glGetError);
		if (two)
			expect("two-sided: the back colour of a back face", win, 32, 32, 0xd6d6d6);
		else
			expect("one-sided: the front colour of a back face", win, 32, 32, 0x0a0a0a);
	}
	C(glLightModeli, GL_LIGHT_MODEL_TWO_SIDE, 0);
	C(glNormal3f, 0, 0, 1);

	// Colour material: glColor sets the ambient and diffuse material, so
	// (0.5, 0.25, 0) comes out as 0.2 * c + c = 1.2 c: 0.6, 0.3, 0 (0x994c00).
	// Once it is off, the material keeps that colour, so blue glColor is
	// still 0x994c00 with the light on.
	C(glEnable, GL_COLOR_MATERIAL);
	clear(0, 0, 0);
	C(glColor3f, 0.5f, 0.25f, 0);
	quad(-1, -1, 1, 1);
	C(aglSwapBuffers, ctx);
	C(glGetError);
	expect("colour material: glColor lit", win, 32, 32, 0x994c00);
	C(glDisable, GL_COLOR_MATERIAL);
	clear(0, 0, 0);
	C(glColor3f, 0, 0, 1);
	quad(-1, -1, 1, 1);
	C(aglSwapBuffers, ctx);
	C(glGetError);
	expect("colour material: the material keeps it", win, 32, 32, 0x994c00);

	// Lighting off: glColor again, as before
	C(glDisable, GL_LIGHTING);
	C(glDisable, GL_LIGHT0);
	clear(0, 0, 0);
	C(glColor3f, 0, 1, 0);
	quad(-1, -1, 1, 1);
	C(aglSwapBuffers, ctx);
	C(glGetError);
	expect("lighting off: glColor", win, 32, 32, 0x00ff00);
	reset_state();

	// Texture, nearest: red, green / blue, white with t = 0 at the bottom
	clear(0, 0, 0);
	const uint32 checker = texture(2, 2, {{0xff0000ff, 0x00ff00ff, 0x0000ffff, 0xffffffff}});
	C(glEnable, GL_TEXTURE_2D);
	quad(-1, -1, 1, 1);
	C(aglSwapBuffers, ctx);
	expect("texture: bottom left texel", win, 16, 48, 0xff0000);
	expect("texture: bottom right texel", win, 48, 48, 0x00ff00);
	expect("texture: top left texel", win, 16, 16, 0x0000ff);
	expect("texture: top right texel", win, 48, 16, 0xffffff);

	// Texture environment, with a grey texel and red vertices
	const uint32 grey = texture(1, 1, {{0x808080ff}});
	C(glColor3f, 1, 0, 0);
	struct { int mode; const char *what; uint32 want; } envs[] = {
		{GL_MODULATE, "texenv MODULATE", 0x800000},
		{GL_REPLACE, "texenv REPLACE", 0x808080},
		{GL_DECAL, "texenv DECAL", 0x808080},
		{GL_ADD, "texenv ADD", 0xff8080},
	};
	for (auto &e : envs) {
		clear(0, 0, 0);
		C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, e.mode);
		quad(-1, -1, 1, 1);
		C(aglSwapBuffers, ctx);
		expect(e.what, win, 32, 32, e.want);
	}
	reset_state();

	// Mipmaps: 8 by 8, a colour for each level, drawn at 1:1, 2:1, 4:1, 8:1
	C(glMatrixMode, GL_PROJECTION);
	C(glOrtho, 0, 64, 0, 64, -1, 1);
	C(glMatrixMode, GL_MODELVIEW);
	clear(0, 0, 0);
	texture(8, 8, {{0xff0000ff}, {0x00ff00ff}, {0x0000ffff}, {0xffffffff}}, GL_NEAREST_MIPMAP_NEAREST);
	C(glEnable, GL_TEXTURE_2D);
	quad(0, 0, 8, 8);
	quad(16, 0, 20, 4);
	quad(24, 0, 26, 2);
	quad(32, 0, 33, 1);
	C(aglSwapBuffers, ctx);
	expect("mipmap level 0", win, 4, 59, 0xff0000);
	expect("mipmap level 1", win, 17, 62, 0x00ff00);
	expect("mipmap level 2", win, 24, 63, 0x0000ff);
	expect("mipmap level 3", win, 32, 63, 0xffffff);
	reset_state();

	// Two texture units (ARB_multitexture's names, as OpenGL 1.1 programs
	// use them). Unit 0 is the red, green / blue, white checker of above;
	// unit 1 is a grey texel, or the same checker. Each unit has its own
	// enable, binding, environment and texture matrix.
	C(glGetError);
	uint32 ints = alloc(8);
	C(glGetIntegerv, GL_MAX_TEXTURE_UNITS_ARB, ints);
	expect_value("two texture units: GL_MAX_TEXTURE_UNITS_ARB", ReadMacInt32(ints), 2);
	C(glActiveTextureARB, GL_TEXTURE2_ARB);
	expect_value("two texture units: glActiveTextureARB past them", C(glGetError), GL_INVALID_ENUM);
	C(glActiveTextureARB, GL_TEXTURE1_ARB);
	C(glGetIntegerv, GL_ACTIVE_TEXTURE_ARB, ints);
	expect_value("two texture units: GL_ACTIVE_TEXTURE_ARB is unit 1", ReadMacInt32(ints), GL_TEXTURE1_ARB);
	C(glGetIntegerv, GL_TEXTURE_BINDING_2D, ints);
	expect_value("two texture units: unit 1 has no texture bound yet", ReadMacInt32(ints), 0);
	C(glActiveTextureARB, GL_TEXTURE0_ARB);
	const uint32 checker2 = texture(2, 2, {{0xff0000ff, 0x00ff00ff, 0x0000ffff, 0xffffffff}});

	// Unit 1 modulates the checker: its grey texel halves each colour
	const uint32 grey1 = (C(glActiveTextureARB, GL_TEXTURE1_ARB), texture(1, 1, {{0x808080ff}}));
	C(glEnable, GL_TEXTURE_2D);
	C(glActiveTextureARB, GL_TEXTURE0_ARB);
	C(glBindTexture, GL_TEXTURE_2D, checker2);
	C(glEnable, GL_TEXTURE_2D);
	C(glIsEnabled, GL_TEXTURE_2D);
	expect_value("two texture units: unit 0 enabled", C(glIsEnabled, GL_TEXTURE_2D), 1);
	C(glActiveTextureARB, GL_TEXTURE1_ARB);
	expect_value("two texture units: unit 1 enabled", C(glIsEnabled, GL_TEXTURE_2D), 1);
	C(glActiveTextureARB, GL_TEXTURE0_ARB);
	clear(0, 0, 0);
	quad_units(-1, -1, 1, 1, false);
	C(aglSwapBuffers, ctx);
	expect("units: MODULATE, unit 0 then unit 1 (red)", win, 16, 48, 0x800000);
	expect("units: MODULATE, unit 0 then unit 1 (green)", win, 48, 48, 0x008000);

	// Unit 1 with its own coordinates: all at the texel (0, 0), which is red
	// on unit 1, so only the red texel of unit 0 survives
	clear(0, 0, 0);
	C(glActiveTextureARB, GL_TEXTURE1_ARB);
	C(glBindTexture, GL_TEXTURE_2D, checker2);
	C(glActiveTextureARB, GL_TEXTURE0_ARB);
	quad_units(-1, -1, 1, 1, true);
	C(aglSwapBuffers, ctx);
	expect("units: unit 1 coordinates of its own (red)", win, 16, 48, 0xff0000);
	expect("units: unit 1 coordinates of its own (green)", win, 48, 48, 0x000000);

	// ADD on unit 1: the grey added to the red
	clear(0, 0, 0);
	C(glActiveTextureARB, GL_TEXTURE1_ARB);
	C(glBindTexture, GL_TEXTURE_2D, grey1);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_ADD);
	C(glActiveTextureARB, GL_TEXTURE0_ARB);
	quad_units(-1, -1, 1, 1, false);
	C(aglSwapBuffers, ctx);
	expect("units: ADD on unit 1", win, 16, 48, 0xff8080);

	// REPLACE on unit 1: the grey alone
	clear(0, 0, 0);
	C(glActiveTextureARB, GL_TEXTURE1_ARB);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	C(glActiveTextureARB, GL_TEXTURE0_ARB);
	quad_units(-1, -1, 1, 1, false);
	C(aglSwapBuffers, ctx);
	expect("units: REPLACE on unit 1", win, 16, 48, 0x808080);
	expect("units: REPLACE on unit 1, the same everywhere", win, 48, 16, 0x808080);

	// DECAL on unit 1 with the grey's alpha of one half: the red stays where
	// the texel is clear, and mixes in the grey by its alpha
	clear(0, 0, 0);
	const uint32 grey_a = (C(glActiveTextureARB, GL_TEXTURE1_ARB), texture(1, 1, {{0x80808080}}));
	C(glBindTexture, GL_TEXTURE_2D, grey_a);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL);
	C(glActiveTextureARB, GL_TEXTURE0_ARB);
	quad_units(-1, -1, 1, 1, false);
	C(aglSwapBuffers, ctx);
	expect("units: DECAL on unit 1, half grey", win, 16, 48, 0xbf4040);

	// Unit 0 off, unit 1 alone: its texture on the vertex colour
	clear(0, 0, 0);
	C(glDisable, GL_TEXTURE_2D);
	C(glActiveTextureARB, GL_TEXTURE1_ARB);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	C(glBindTexture, GL_TEXTURE_2D, grey1);
	C(glColor3f, 1, 0, 0);
	C(glActiveTextureARB, GL_TEXTURE0_ARB);
	quad_units(-1, -1, 1, 1, false);
	C(aglSwapBuffers, ctx);
	expect("units: unit 1 alone, MODULATE on red", win, 32, 32, 0x800000);

	// Unit 1's texture matrix shifts its checker by half a texture; unit 0's
	// matrix is not touched. Unit 0 is off here, so REPLACE shows the texels.
	clear(0, 0, 0);
	C(glActiveTextureARB, GL_TEXTURE1_ARB);
	C(glBindTexture, GL_TEXTURE_2D, checker2);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	C(glMatrixMode, GL_TEXTURE);
	C(glLoadIdentity);
	C(glTranslatef, 0.5f, 0, 0);
	C(glMatrixMode, GL_MODELVIEW);
	C(glColor3f, 1, 1, 1);
	C(glActiveTextureARB, GL_TEXTURE0_ARB);
	quad_units(-1, -1, 1, 1, false);
	C(aglSwapBuffers, ctx);
	expect("units: unit 1's texture matrix, shifted (green)", win, 16, 48, 0x00ff00);
	expect("units: unit 1's texture matrix, shifted (red)", win, 48, 48, 0xff0000);

	// Back to the defaults: unit 1 off, its matrix at identity, unit 0 active
	C(glActiveTextureARB, GL_TEXTURE1_ARB);
	C(glDisable, GL_TEXTURE_2D);
	C(glMatrixMode, GL_TEXTURE);
	C(glLoadIdentity);
	C(glMatrixMode, GL_MODELVIEW);
	C(glActiveTextureARB, GL_TEXTURE0_ARB);
	C(glEnable, GL_TEXTURE_2D);
	reset_state();
	expect_value("two texture units: no error left behind", C(glGetError), 0);

	// Scissor: a clear of part of the window
	clear(0, 0, 0);
	C(glEnable, GL_SCISSOR_TEST);
	C(glScissor, 8, 8, 16, 16);
	clear(1, 0, 0);
	C(glDisable, GL_SCISSOR_TEST);
	C(aglSwapBuffers, ctx);
	expect("scissor: inside", win, 16, 47, 0xff0000);
	expect("scissor: outside", win, 40, 40, 0x000000);
	expect("scissor: just above", win, 16, 39, 0x000000);

	// Viewport: the lower left quarter
	clear(0, 0, 0);
	C(glViewport, 0, 0, 32, 32);
	C(glColor3f, 0, 1, 0);
	quad(-1, -1, 1, 1);
	C(aglSwapBuffers, ctx);
	expect("viewport: inside", win, 10, 50, 0x00ff00);
	expect("viewport: outside", win, 40, 10, 0x000000);
	reset_state();

	// Culling: a counter-clockwise triangle on the left, clockwise on the right
	clear(0, 0, 0);
	C(glEnable, GL_CULL_FACE);
	C(glCullFace, GL_BACK);
	C(glColor3f, 1, 1, 0);
	C(glBegin, GL_TRIANGLES);
	C(glVertex2f, -1, -1); C(glVertex2f, 0, -1); C(glVertex2f, -1, 1);
	C(glVertex2f, 0, -1); C(glVertex2f, 0, 1); C(glVertex2f, 1, -1);
	C(glEnd);
	C(aglSwapBuffers, ctx);
	expect("cull: front face drawn", win, 8, 48, 0xffff00);
	expect("cull: back face culled", win, 40, 48, 0x000000);
	C(glFrontFace, GL_CW);
	clear(0, 0, 0);
	C(glBegin, GL_TRIANGLES);
	C(glVertex2f, -1, -1); C(glVertex2f, 0, -1); C(glVertex2f, -1, 1);
	C(glEnd);
	C(aglSwapBuffers, ctx);
	expect("cull: glFrontFace(GL_CW)", win, 8, 48, 0x000000);
	C(glFrontFace, GL_CCW);
	reset_state();

	// Clipping: a perspective view of a floor that passes behind the eye,
	// in front of a wall that is wider than the view
	C(glEnable, GL_DEPTH_TEST);
	C(glDepthFunc, GL_LESS);
	clear(0, 0, 0);
	C(glMatrixMode, GL_PROJECTION);
	C(glFrustum, -1, 1, -1, 1, 1, 100);
	C(glMatrixMode, GL_MODELVIEW);
	C(glColor3f, 0, 1, 1);
	C(glBegin, GL_TRIANGLES);
	C(glVertex3f, -50, -1, 5); C(glVertex3f, 50, -1, 5); C(glVertex3f, 0, -1, -90);
	C(glEnd);
	C(glColor3f, 1, 0, 1);
	quad(-100, -100, 100, 100, -50);
	C(aglSwapBuffers, ctx);
	expect("clip: floor below the eye", win, 32, 60, 0x00ffff);
	expect("clip: far wall above it", win, 32, 10, 0xff00ff);
	expect("clip: far wall in the corner", win, 0, 0, 0xff00ff);
	reset_state();

	// Arrays: glDrawElements with locked arrays, as Quake draws
	clear(0, 0, 0);
	const uint32 xyz = put_floats({-1, -1, 0, 0, -1, 0, 0, 0, 0, -1, 0, 0,  0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0});
	const uint32 rgba = put_bytes({255, 255, 0, 255, 255, 255, 0, 255, 255, 255, 0, 255, 255, 255, 0, 255,
		0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255});
	const uint32 idx32 = put_ints({0, 1, 2, 0, 2, 3});
	const uint32 idx16 = alloc(12);
	{
		const uint16 v[] = {4, 5, 6, 4, 6, 7};
		for (int i = 0; i < 6; i++) WriteMacInt16(idx16 + 2 * i, v[i]);
	}
	C(glVertexPointer, 3, GL_FLOAT, 0, xyz);
	C(glColorPointer, 4, GL_UNSIGNED_BYTE, 0, rgba);
	C(glEnableClientState, GL_VERTEX_ARRAY);
	C(glEnableClientState, GL_COLOR_ARRAY);
	C(glLockArraysEXT, 0, 8);
	C(glDrawElements, GL_TRIANGLES, 6, GL_UNSIGNED_INT, idx32);
	C(glDrawElements, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx16);
	C(glUnlockArraysEXT);
	C(glDrawArrays, GL_QUADS, 4, 4);
	C(aglSwapBuffers, ctx);
	expect("glDrawElements, 32-bit indices", win, 16, 48, 0xffff00);
	expect("glDrawElements, 16-bit indices", win, 48, 16, 0x00ff00);
	expect("glDrawElements: nothing elsewhere", win, 48, 48, 0x000000);
	C(glDisableClientState, GL_COLOR_ARRAY);

	// Texture coordinates from an array, as Quake draws its levels: the
	// checker over the whole window, by locked glDrawElements and by
	// glArrayElement
	const uint32 xyz2 = put_floats({-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0});
	const uint32 st = put_floats({0, 0, 1, 0, 1, 1, 0, 1});
	const uint32 quad_idx = put_ints({0, 1, 2, 0, 2, 3});
	C(glVertexPointer, 3, GL_FLOAT, 0, xyz2);
	C(glTexCoordPointer, 2, GL_FLOAT, 0, st);
	C(glEnableClientState, GL_TEXTURE_COORD_ARRAY);
	C(glBindTexture, GL_TEXTURE_2D, checker);
	C(glEnable, GL_TEXTURE_2D);
	C(glColor3f, 1, 1, 1);
	for (int pass = 0; pass < 2; pass++) {
		clear(0, 0, 0);
		if (pass == 0) {
			C(glLockArraysEXT, 0, 4);
			C(glDrawElements, GL_TRIANGLES, 6, GL_UNSIGNED_INT, quad_idx);
			C(glUnlockArraysEXT);
		} else {
			C(glBegin, GL_TRIANGLES);
			for (int i : {0, 1, 2, 0, 2, 3})
				C(glArrayElement, i);
			C(glEnd);
		}
		C(aglSwapBuffers, ctx);
		const char *what = pass ? "glArrayElement with texcoords" : "locked glDrawElements with texcoords";
		expect(what, win, 16, 48, 0xff0000);
		expect(what, win, 48, 48, 0x00ff00);
		expect(what, win, 16, 16, 0x0000ff);
		expect(what, win, 48, 16, 0xffffff);
	}
	C(glDisableClientState, GL_TEXTURE_COORD_ARRAY);
	C(glDisableClientState, GL_VERTEX_ARRAY);

	// glTexSubImage2D: blue into the top right quarter of a red texture
	clear(0, 0, 0);
	texture(4, 4, {{0xff0000ff}});
	{
		const uint32 blue = alloc(16);
		for (int i = 0; i < 4; i++)
			WriteMacInt32(blue + 4 * i, 0x0000ffff);
		C(glTexSubImage2D, GL_TEXTURE_2D, 0, 2, 2, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, blue);
	}
	quad(-1, -1, 1, 1);
	C(aglSwapBuffers, ctx);
	expect("glTexSubImage2D: replaced texels", win, 48, 16, 0x0000ff);
	expect("glTexSubImage2D: texels left alone", win, 16, 16, 0xff0000);
	expect("glTexSubImage2D: texels left alone", win, 48, 48, 0xff0000);
	reset_state();

	// Lines and points
	clear(0, 0, 0);
	C(glColor3f, 1, 1, 1);
	C(glBegin, GL_LINES);
	C(glVertex2f, -1, 0.0f + 1.0f / 64); C(glVertex2f, 1, 0.0f + 1.0f / 64);
	C(glEnd);
	C(glPointSize, 4);
	C(glBegin, GL_POINTS);
	C(glVertex2f, -0.5f, -0.5f);
	C(glEnd);
	C(glPointSize, 1);
	C(aglSwapBuffers, ctx);
	expect("line", win, 32, 31, 0xffffff);
	expect("line: one pixel thick", win, 32, 29, 0x000000);
	expect("point of size 4", win, 17, 47, 0xffffff);

	// glReadPixels: bottom left pixel, RGBA bytes
	clear(1, 0, 0);
	const uint32 rp = alloc(4);
	C(glReadPixels, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rp);
	expect_value("glReadPixels", ReadMacInt32(rp), 0xff0000ff);
	expect_value("glGetError after all that", C(glGetError), 0);

	// Gamma: a game's ramp, relative to the Mac's, goes on what OpenGL shows
	// (black stays black) but not on what glReadPixels gives back
	set_gamma(game_ramp);
	expect_value("gamma: a game's ramp is applied", GLGammaRamp() != NULL, 1);
	clear(0.25f, 0.25f, 0.25f);
	C(aglSwapBuffers, ctx);
	expect("gamma: quarter grey brightened", win, 32, 32, 0x808080);
	C(glReadPixels, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rp);
	{
		const int v = ReadMacInt32(rp) >> 8 & 0xff;		// Blue of the RGBA bytes
		expect_value("gamma: glReadPixels left raw (63 or 64)", v == 63 || v == 64, 1);
	}
	clear(0, 0, 0);
	C(aglSwapBuffers, ctx);
	expect("gamma: black stays black", win, 32, 32, 0x000000, 0);
	// Where the host shows the whole frame through the ramp, OpenGL's
	// pixels go into it as they are
	video_gamma_shown = true;
	expect_value("gamma: left to the host where it shows the frame through the ramp", GLGammaRamp() == NULL, 1);
	clear(0.25f, 0.25f, 0.25f);
	C(aglSwapBuffers, ctx);
	expect("gamma: quarter grey as it is for the host's ramp", win, 32, 32, 0x404040);
	video_gamma_shown = false;
	set_gamma(mac_ramp);
	expect_value("gamma: back to the Mac's ramp, not applied", GLGammaRamp() == NULL, 1);
	clear(0.25f, 0.25f, 0.25f);
	C(aglSwapBuffers, ctx);
	expect("gamma: quarter grey as it is", win, 32, 32, 0x404040);

	fog_tests(ctx, win);
	many_vertex_tests(ctx, win);
	binds_bench(ctx, win, 300, 1100, 1, false);
	gpu_state_tests(ctx, win);
	agl_tests(ctx, win);
	smooth_tests(ctx, win);
	clamp_tests(ctx, win);
	// User clip planes, in an ortho view of 0 to 64 on both axes, so that
	// window pixel (x, y) is the point (x + 0.5, 63.5 - y) of the view
	reset_state();
	C(glMatrixMode, GL_PROJECTION);
	C(glOrtho, 0, 64, 0, 64, -1, 1);
	C(glMatrixMode, GL_MODELVIEW);
	const uint32 eqn = alloc(32);
	auto put_eqn = [&](double a, double b, double c2, double d) {
		const double v[4] = {a, b, c2, d};
		for (int k = 0; k < 4; k++) {
			uint64 bits;
			memcpy(&bits, &v[k], 8);
			WriteMacInt32(eqn + 8 * k, (uint32)(bits >> 32));
			WriteMacInt32(eqn + 8 * k + 4, (uint32)bits);
		}
	};
	auto get_eqn = [&](uint32 at, int k) {
		uint64 bits = ((uint64)ReadMacInt32(at + 8 * k) << 32) | ReadMacInt32(at + 8 * k + 4);
		double v;
		memcpy(&v, &bits, 8);
		return v;
	};
	C(glColor3f, 1, 0, 0);

	// The plane x >= 32 in object coordinates, with the modelview as it is
	put_eqn(1, 0, 0, -32);
	C(glClipPlane, GL_CLIP_PLANE0, eqn);
	C(glEnable, GL_CLIP_PLANE0);
	expect_value("clip: glIsEnabled", C(glIsEnabled, GL_CLIP_PLANE0), 1);
	clear(0, 0, 1);
	quad(0, 0, 64, 64);
	C(aglSwapBuffers, ctx);
	expect("clip: left of the plane not drawn", win, 16, 32, 0x0000ff);
	expect("clip: right of it drawn", win, 48, 32, 0xff0000);
	C(glDisable, GL_CLIP_PLANE0);
	expect_value("clip: glIsEnabled after glDisable", C(glIsEnabled, GL_CLIP_PLANE0), 0);
	clear(0, 0, 1);
	quad(0, 0, 64, 64);
	C(aglSwapBuffers, ctx);
	expect("clip: disabled, the whole quad drawn", win, 16, 32, 0xff0000);

	// The plane is taken in eye coordinates at glClipPlane time: made under
	// a translation by 32 it is x >= 0 in object coordinates then, so
	// x >= 32 in the view; drawn under a scale of 2 it is x >= 16 then
	C(glLoadIdentity);
	C(glTranslatef, 32, 0, 0);
	put_eqn(1, 0, 0, 0);
	C(glClipPlane, GL_CLIP_PLANE0, eqn);
	C(glLoadIdentity);
	C(glEnable, GL_CLIP_PLANE0);
	clear(0, 0, 1);
	quad(0, 0, 64, 64);
	C(aglSwapBuffers, ctx);
	expect("clip: plane made under a translation", win, 16, 32, 0x0000ff);
	expect("...right of it drawn", win, 48, 32, 0xff0000);
	C(glLoadIdentity);
	C(glScalef, 2, 1, 1);
	put_eqn(1, 0, 0, -16);
	C(glClipPlane, GL_CLIP_PLANE0, eqn);
	C(glLoadIdentity);
	clear(0, 0, 1);
	quad(0, 0, 64, 64);
	C(aglSwapBuffers, ctx);
	expect("clip: plane made under a scale", win, 16, 32, 0x0000ff);
	expect("...right of it drawn", win, 48, 32, 0xff0000);

	// A diagonal: x + y >= 64, in the view's coordinates
	C(glDisable, GL_CLIP_PLANE0);
	put_eqn(1, 1, 0, -64);
	C(glClipPlane, GL_CLIP_PLANE0, eqn);
	C(glEnable, GL_CLIP_PLANE0);
	clear(0, 0, 1);
	quad(0, 0, 64, 64);
	C(aglSwapBuffers, ctx);
	expect("clip: diagonal, the upper right kept", win, 48, 16, 0xff0000);
	expect("...and the lower left cut", win, 16, 48, 0x0000ff);

	// Two planes: 16 <= x <= 48
	C(glDisable, GL_CLIP_PLANE0);
	put_eqn(1, 0, 0, -16);
	C(glClipPlane, GL_CLIP_PLANE0, eqn);
	C(glEnable, GL_CLIP_PLANE0);
	put_eqn(-1, 0, 0, 48);
	C(glClipPlane, GL_CLIP_PLANE0 + 1, eqn);
	C(glEnable, GL_CLIP_PLANE0 + 1);
	clear(0, 0, 1);
	quad(0, 0, 64, 64);
	C(aglSwapBuffers, ctx);
	expect("clip: two planes, left of both", win, 8, 32, 0x0000ff);
	expect("...inside both", win, 32, 32, 0xff0000);
	expect("...right of the second", win, 56, 32, 0x0000ff);
	C(glDisable, GL_CLIP_PLANE0);
	C(glDisable, GL_CLIP_PLANE0 + 1);

	// Under a perspective projection the plane is still in eye coordinates:
	// y >= 0 with the eye at the origin keeps the upper half of the screen
	C(glMatrixMode, GL_PROJECTION);
	C(glLoadIdentity);
	C(glFrustum, -1, 1, -1, 1, 1, 100);
	C(glMatrixMode, GL_MODELVIEW);
	put_eqn(0, 1, 0, 0);
	C(glClipPlane, GL_CLIP_PLANE0, eqn);
	C(glEnable, GL_CLIP_PLANE0);
	clear(0, 0, 1);
	C(glBegin, GL_QUADS);
	C(glVertex3f, -10, -10, -5); C(glVertex3f, 10, -10, -5);
	C(glVertex3f, 10, 10, -5); C(glVertex3f, -10, 10, -5);
	C(glEnd);
	C(aglSwapBuffers, ctx);
	expect("clip: perspective, the upper half kept", win, 32, 16, 0xff0000);
	expect("...and the lower half cut", win, 32, 48, 0x0000ff);
	C(glDisable, GL_CLIP_PLANE0);
	reset_state();
	C(glMatrixMode, GL_PROJECTION);
	C(glOrtho, 0, 64, 0, 64, -1, 1);
	C(glMatrixMode, GL_MODELVIEW);

	// Points and lines are clipped too
	put_eqn(1, 0, 0, -32);
	C(glClipPlane, GL_CLIP_PLANE0, eqn);
	C(glEnable, GL_CLIP_PLANE0);
	C(glColor3f, 1, 0, 0);
	clear(0, 0, 1);
	C(glPointSize, 4);
	C(glBegin, GL_POINTS);
	C(glVertex2f, 10, 32);
	C(glVertex2f, 50, 32);
	C(glEnd);
	C(glPointSize, 1);
	C(glBegin, GL_LINES);
	C(glVertex2f, 0, 10.5f);
	C(glVertex2f, 64, 10.5f);
	C(glEnd);
	C(aglSwapBuffers, ctx);
	expect("clip: point left of the plane not drawn", win, 10, 32, 0x0000ff);
	expect("...point right of it drawn", win, 50, 32, 0xff0000);
	expect("clip: line left of the plane not drawn", win, 16, 53, 0x0000ff);
	expect("...line right of it drawn", win, 48, 53, 0xff0000);
	C(glDisable, GL_CLIP_PLANE0);

	// glGetClipPlane gives the equation as glClipPlane left it; the plane
	// number is checked
	put_eqn(0.5, -1, 0.25, 3);
	C(glClipPlane, GL_CLIP_PLANE2, eqn);
	const uint32 back = alloc(32);
	C(glGetClipPlane, GL_CLIP_PLANE2, back);
	expect_value("glGetClipPlane: x", get_eqn(back, 0) == 0.5, 1);
	expect_value("glGetClipPlane: y", get_eqn(back, 1) == -1, 1);
	expect_value("glGetClipPlane: z", get_eqn(back, 2) == 0.25, 1);
	expect_value("glGetClipPlane: w", get_eqn(back, 3) == 3, 1);
	C(glClipPlane, GL_CLIP_PLANE0 + 6, eqn);
	expect_value("clip: plane 6 is an invalid enum", C(glGetError), GL_INVALID_ENUM);
	reset_state();

	floor_tests(ctx);
	raster_tests();
	part_read_tests();
	pixel_fragment_tests();
	imaging_tests();

	// An offscreen pixel map of thousands of colours
	Port off = make_port(0, 0, 32, 32, true, 16);
	C(aglSetDrawable, ctx, off.port);
	reset_state();
	clear(1, 0.5f, 0);
	C(aglSwapBuffers, ctx);
	// Half green is 127.5 of 255: a GPU that makes it 127 gives 15 of 31
	// (0x7b), one that makes it 128 gives 16 (0x84). Both are right. The
	// Windows 11 host's drivers give 0x7b, 9 from the 0x84 asked for here,
	// so the tolerance is 9; it was 8, which only the GPUs that round up
	// (Metal, and Vulkan on the Linux hosts) passed.
	expect("16-bit offscreen", off, 5, 5, 0xff8400, 9);

	// The window shrinks: the context follows it at the next swap
	C(aglSetDrawable, ctx, win.port);
	WriteMacInt16(win.port + 20, 32);
	expect_value("aglUpdateContext", C(aglUpdateContext, ctx), 1);
	fill_screen(0x404040);
	clear(0, 1, 0);
	C(aglSwapBuffers, ctx);
	expect("shrunk window: drawn", win, 10, 30, 0x00ff00);
	expect("shrunk window: not past its bottom", win, 10, 40, 0x404040);

	// Swaps that return before the picture is back, once the video driver
	// calls GLVBL(): the picture goes in at the program's next call, or at
	// a VBL if it makes none
	GLVBL();
	clear(1, 0, 0);
	uint32 written = GLPicturesWritten();
	C(aglSwapBuffers, ctx);
	expect("early swaps: the swap returns first", win, 10, 10, 0x00ff00, 0);
	expect_value("...and has not counted a picture written", GLPicturesWritten() - written, 0);
	C(glGetError);
	expect("...and the picture goes in at the next call", win, 10, 10, 0xff0000, 0);
	expect_value("...and is counted then", GLPicturesWritten() - written, 1);
	clear(0, 1, 0);
	C(aglSwapBuffers, ctx);
	GLVBL();
	expect("...or at a VBL", win, 10, 10, 0x00ff00, 0);
	expect_value("...and is counted there", GLPicturesWritten() - written, 2);

	// Something drawn over the window before the picture goes in (a menu, a
	// rectangle) stays on top, the picture goes in around it, and the
	// context's swaps wait from then on
	clear(1, 1, 0);
	C(aglSwapBuffers, ctx);
	paint(win, 8, 24, 0x123456);
	GLVBL();
	expect("drawn over: the drawing stays", win, 10, 10, 0x123456, 0);
	expect("...and the picture goes in above it", win, 10, 4, 0xffff00, 0);
	expect("...and below", win, 10, 28, 0xffff00, 0);
	clear(0, 0, 1);
	written = GLPicturesWritten();
	C(aglSwapBuffers, ctx);
	expect("drawn over: the next swap waits", win, 10, 10, 0x0000ff, 0);
	expect_value("...and its picture is counted at the swap", GLPicturesWritten() - written, 1);

	// The program draws the same thing over every frame after its swap: it
	// stays on top of each picture
	for (int i = 0; i < 6; i++) {
		const uint32 rgb = i & 1 ? 0xff00ff : 0x00ffff;
		clear(i & 1 ? 1 : 0, i & 1 ? 0 : 1, 1);
		C(aglSwapBuffers, ctx);
		paint(win, 8, 24, 0x123456);
		C(glGetError);
		GLVBL();
		char what[80];
		snprintf(what, sizeof(what), "drawn over every frame: frame %d keeps the drawing", i + 1);
		expect(what, win, 10, 10, 0x123456, 0);
		snprintf(what, sizeof(what), "drawn over every frame: frame %d around it", i + 1);
		expect(what, win, 10, 4, rgb, 0);
	}

	// Once the window stays as the pictures leave it for 30 swaps and 30
	// VBLs, swaps return early again
	for (int i = 0; i < 30; i++) {
		clear(0, i & 1 ? 1 : 0, i & 1 ? 0 : 1);
		C(aglSwapBuffers, ctx);
		if (i == 29)
			expect("calm: the 30th swap still waits", win, 10, 10, 0x00ff00, 0);
		GLVBL();
	}
	clear(1, 0, 1);
	C(aglSwapBuffers, ctx);
	expect("calm: the 31st returns first", win, 10, 10, 0x00ff00, 0);
	C(glGetError);
	expect("...and goes in at the next call", win, 10, 10, 0xff00ff, 0);

	// The window moves before the picture goes in: the picture is dropped,
	// at a call or a VBL, and the next swap's goes in
	clear(0, 1, 1);
	C(aglSwapBuffers, ctx);
	move_port(win, 300, 200);
	C(glGetError);
	expect("moved: the next call drops the picture", win, 10, 10, 0x404040, 0);
	clear(1, 1, 1);
	C(aglSwapBuffers, ctx);
	C(glGetError);
	expect("moved: the next swap's goes in", win, 10, 10, 0xffffff, 0);
	clear(1, 0, 0);
	C(aglSwapBuffers, ctx);
	move_port(win, 400, 300);
	GLVBL();
	expect("moved: a VBL drops the picture", win, 10, 10, 0x404040, 0);
	clear(0, 0, 1);
	C(aglSwapBuffers, ctx);
	GLVBL();
	expect("moved: the next one goes in at a VBL", win, 10, 10, 0x0000ff, 0);

	// A gamma change puts the picture in first, through the ramp it went with
	clear(0.25f, 0.25f, 0.25f);
	C(aglSwapBuffers, ctx);
	set_gamma(game_ramp);
	expect("gamma change: the picture went in before it", win, 32, 20, 0x404040);
	set_gamma(mac_ramp);

	// glFinish to the front buffer returns once its effects are complete,
	// the window's pixels too (OpenGL 1.2.1, 5.5): the picture is in when
	// it returns. glFlush only sends the work: the picture goes in at the
	// next call, or at a VBL.
	C(glDrawBuffer, GL_FRONT);
	clear(1, 0, 0);
	written = GLPicturesWritten();
	C(glFinish);
	expect("glFinish to the front: the picture is in when it returns", win, 10, 10, 0xff0000, 0);
	expect_value("...and is counted at the call", GLPicturesWritten() - written, 1);
	clear(0, 1, 0);
	C(glFlush);
	expect("glFlush to the front: it returns first", win, 10, 10, 0xff0000, 0);
	C(glGetError);
	expect("...and the picture goes in at the next call", win, 10, 10, 0x00ff00, 0);
	clear(0, 0, 1);
	C(glFlush);
	GLVBL();
	expect("...or at a VBL", win, 10, 10, 0x0000ff, 0);
	C(glDrawBuffer, GL_BACK);
	clear(1, 1, 0);
	C(glFinish);
	expect("glFinish to the back: the window stays as it was", win, 10, 10, 0x0000ff, 0);
	C(glGetError);
	GLVBL();
	expect("...after the next call and a VBL too", win, 10, 10, 0x0000ff, 0);

	// What was read straight after a glFinish is read back in the next
	// glFinish's wait too (gpu::Wait). A read then still gives the picture
	// as drawn: after something drawn in between, of another part, and a
	// swap after a part was read.
	clear(1, 0, 0);
	C(glFinish);
	expect_pixel("glFinish, then glReadPixels: the picture", 5, 5, 0xff0000);
	clear(0, 1, 0);
	C(glFinish);
	expect_pixel("...again: the new picture", 5, 5, 0x00ff00);
	clear(0, 0, 1);
	C(glFinish);
	clear(1, 1, 1);
	expect_pixel("...drawn on after the glFinish: what was drawn last", 5, 5, 0xffffff);
	clear(1, 0, 1);
	C(glFinish);
	expect_pixel("...after a glFinish that read nothing early", 5, 5, 0xff00ff);
	clear(0, 1, 1);
	C(glFinish);
	expect_pixel("...of another part than the last", 20, 12, 0x00ffff);
	clear(1, 1, 0);
	C(glFinish);
	C(aglSwapBuffers, ctx);
	C(glGetError);
	expect("...and a swap after a part was read: the whole picture", win, 10, 10, 0xffff00, 0);
	C(glDrawBuffer, GL_FRONT);
	clear(1, 0, 1);
	C(glFinish);
	clear(0, 1, 1);
	C(glFinish);
	expect("glFinish to the front, twice: the second picture is in when it returns", win, 10, 10, 0x00ffff, 0);
	C(glDrawBuffer, GL_BACK);

	display_list_tests(ctx);
	stencil_tests(ctx);
	aux_tests(ctx);
	gl12_tests(ctx);
	texenv_tests(ctx);

	C(aglSetCurrentContext, 0);
	C(aglDestroyContext, ctx);
	C(aglDestroyPixelFormat, pix);
	call(GL_TERM_CALL | GLLayout());
	(void)checker; (void)grey;

	printf("%d of %d checks failed\n", failures, checks);
	return failures ? 1 : 0;
}
