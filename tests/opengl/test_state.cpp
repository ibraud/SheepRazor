/*
 *  test_state.cpp - Tests of the OpenGL state machine with a pretend GPU
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  Builds the state machine (SheepRazor/src/opengl/gl_*.cpp) around a
 *  pretend guest, whose memory is a host buffer, and a pretend GPU, which
 *  writes down every call the state machine makes to it. Calls go in
 *  through gl::ContextCall as the emulator makes them; the tests check what
 *  glGet and glGetError answer and what reaches the GPU. Needs no emulator,
 *  no GPU and no SDL: tests/opengl/run.sh builds and runs it.
 *
 *  With "dump" as its argument it prints everything instead: every call
 *  the pretend GPU received, with states and vertices, and every glGet
 *  name's values at several points. Two builds' dumps should be the same
 *  when the code between them was only rearranged.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "../../SheepRazor/src/gpu/gpu.h"
#include "../../SheepRazor/src/opengl/gl_context.h"

#include <math.h>
#include <stdarg.h>
#include <initializer_list>
#include <string>
#include <vector>

// --- The pretend guest ---

uint32 guest_base = 0x10000000;
uint32 RAMBase = guest_base, RAMSize = 4 << 20;
uint8 *guest_memory;

static uint32 ram_next = guest_base + 0x1000;
static uint32 alloc(uint32 size)
{
	const uint32 a = ram_next;
	ram_next += (size + 15) & ~15;
	memset(Mac2HostAddr(a), 0, size);
	return a;
}

static void put_float(uint32 at, float x) { uint32 u; memcpy(&u, &x, 4); WriteMacInt32(at, u); }
static void put_double(uint32 at, double x) { uint64 u; memcpy(&u, &x, 8); WriteMacInt32(at, (uint32)(u >> 32)); WriteMacInt32(at + 4, (uint32)u); }
static float get_float(uint32 at) { const uint32 u = ReadMacInt32(at); float x; memcpy(&x, &u, 4); return x; }
static double get_double(uint32 at) { const uint64 u = (uint64)ReadMacInt32(at) << 32 | ReadMacInt32(at + 4); double x; memcpy(&x, &u, 8); return x; }

static uint32 floats(std::initializer_list<float> v)
{
	const uint32 a = alloc(4 * (uint32)v.size());
	uint32 p = a;
	for (float x : v) { put_float(p, x); p += 4; }
	return a;
}

static uint32 doubles(std::initializer_list<double> v)
{
	const uint32 a = alloc(8 * (uint32)v.size());
	uint32 p = a;
	for (double x : v) { put_double(p, x); p += 8; }
	return a;
}

static uint32 bytes(std::initializer_list<int> v)
{
	const uint32 a = alloc((uint32)v.size());
	uint32 p = a;
	for (int x : v) WriteMacInt8(p++, x);
	return a;
}


// --- The log, and what it and the pretend GPU wrote down ---

static std::vector<std::string> gpu_log;		// Every call to the GPU, as text
static std::vector<std::string> notes;			// Missing() and Note()
static bool dumping = false;

static void logf(std::vector<std::string> &to, const char *fmt, ...)
{
	char line[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	to.push_back(line);
	if (dumping)
		printf("%s\n", line);
}

namespace gl {
void Note(const char *fmt, ...)
{
	char line[400];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	logf(notes, "note: %s", line);
}
void Missing(const char *what) { logf(notes, "missing: %s", what); }
}

// Objects are numbered as they are made, so that two runs print the same
struct FakeTexture { int id, w, h, levels; std::vector<uint32> level0; };
struct FakeTarget { int id, w, h; bool stencil; };
static int next_id = 1;
static int gpu_units = 2;
static int tex_id(void *t) { return t ? ((FakeTexture *)t)->id : 0; }

struct Drawn {
	gpu::State s;
	std::vector<gpu::Vertex> v;
};
static std::vector<Drawn> draws;
static int clears = 0;
static FakeTexture *last_texture = NULL;

namespace gpu {

bool Available() { return true; }
const char *DriverName() { return "pretend"; }
int TextureUnits() { return gpu_units; }

void *TargetNew(int w, int h, bool stencil)
{
	FakeTarget *t = new FakeTarget{next_id++, w, h, stencil};
	logf(gpu_log, "TargetNew %d: %dx%d stencil %d", t->id, w, h, stencil);
	return t;
}
bool TargetHasStencil(void *target) { return ((FakeTarget *)target)->stencil; }
void TargetDelete(void *target)
{
	logf(gpu_log, "TargetDelete %d", ((FakeTarget *)target)->id);
	delete (FakeTarget *)target;
}

static uint32 sum(const uint32 *p, int n)
{
	uint32 h = 2166136261u;
	for (int i = 0; i < n; i++)
		h = (h ^ p[i]) * 16777619u;
	return h;
}

void *TextureNew(int w, int h, const uint32 *argb)
{
	FakeTexture *t = new FakeTexture{next_id++, w, h, 1, std::vector<uint32>(argb, argb + w * h)};
	logf(gpu_log, "TextureNew %d: %dx%d first %08x sum %08x", t->id, w, h, argb[0], sum(argb, w * h));
	last_texture = t;
	return t;
}
void TextureUpdate(void *, int, int, const uint32 *) {}
void *TextureNewLevels(int w, int h, int levels)
{
	FakeTexture *t = new FakeTexture{next_id++, w, h, levels, std::vector<uint32>(w * h)};
	logf(gpu_log, "TextureNewLevels %d: %dx%d, %d levels", t->id, w, h, levels);
	last_texture = t;
	return t;
}
void TextureUpdateRect(void *texture, int level, int x, int y, int w, int h, const uint32 *argb)
{
	FakeTexture *t = (FakeTexture *)texture;
	logf(gpu_log, "TextureUpdateRect %d: level %d at %d,%d %dx%d first %08x sum %08x", t->id, level, x, y, w, h, argb[0], sum(argb, w * h));
	if (level == 0)
		for (int j = 0; j < h; j++)
			for (int i = 0; i < w; i++)
				t->level0[(y + j) * t->w + x + i] = argb[j * w + i];
	last_texture = t;
}
void TextureDelete(void *texture)
{
	logf(gpu_log, "TextureDelete %d", tex_id(texture));
	if (last_texture == texture)
		last_texture = NULL;
	delete (FakeTexture *)texture;
}

void Draw(void *target, const State &s, const Vertex *v, int n)
{
	logf(gpu_log, "Draw %d: %d vertices; z %u write %d; blend %d,%d; mask %d; alpha %u %g; scissor %d,%d %dx%d",
		((FakeTarget *)target)->id, n, s.z_func, s.z_write, s.src_factor, s.dst_factor, s.color_mask_off,
		s.alpha_func, s.alpha_ref, s.sx, s.sy, s.sw, s.sh);
	logf(gpu_log, "  texture %d op %u filter %d sample %02x levels %d; unit 1: %d env %d filter %d sample %02x levels %d",
		tex_id(s.texture), s.tex_op, s.filter, s.sample, s.max_level, tex_id(s.texture1), s.env1, s.filter1, s.sample1, s.max_level1);
	if (s.stencil_test)
		logf(gpu_log, "  stencil func %d ref %d mask %02x write %02x ops %d %d %d", s.stencil_func, s.stencil_ref,
			s.stencil_mask, s.stencil_write, s.stencil_fail, s.stencil_zfail, s.stencil_zpass);
	for (int i = 0; i < n; i++)
		logf(gpu_log, "  %.5g %.5g %.6g %.6g  rgba %.5g %.5g %.5g %.5g  uv %.5g %.5g  k %.5g %.5g %.5g  s %.5g %.5g %.5g  rq %.5g  1: %.5g %.5g %.5g",
			v[i].x, v[i].y, v[i].z, v[i].inv_w, v[i].r, v[i].g, v[i].b, v[i].a, v[i].u, v[i].v,
			v[i].kr, v[i].kg, v[i].kb, v[i].sr, v[i].sg, v[i].sb, v[i].rq, v[i].u1, v[i].v1, v[i].g1);
	Drawn d;
	d.s = s;
	d.v.assign(v, v + n);
	draws.push_back(d);
}

void Clear(void *target, bool color, bool depth, const float *argb, bool stencil, uint8 stencil_value)
{
	logf(gpu_log, "Clear %d: colour %d depth %d argb %g %g %g %g stencil %d %d", ((FakeTarget *)target)->id, color, depth,
		argb[0], argb[1], argb[2], argb[3], stencil, stencil_value);
	clears++;
}
void Discard(void *) {}

// The picture is one colour that says where it came from
bool Finish(void *target, uint32 *pixels)
{
	FakeTarget *t = (FakeTarget *)target;
	logf(gpu_log, "Finish %d", t->id);
	for (int i = 0; i < t->w * t->h; i++)
		pixels[i] = 0x80102030 + (i % t->w);
	return true;
}
bool FinishLater(void *) { return true; }
const uint32 *FinishMap(void *) { return NULL; }
void FinishUnmap(void *) {}

}


// --- Calls ---

// An argument: an integer or a floating-point number, as the emulator
// takes them from the guest's registers
struct V {
	gl::Arg a;
	V(int v) { a.u = (uint32)v; a.d = 0; }
	V(uint32 v) { a.u = v; a.d = 0; }
	V(double v) { a.u = 0; a.d = v; }
	V(float v) { a.u = 0; a.d = v; }
};

static gl::Context *ctx;

static uint32 call(int f, std::initializer_list<V> args = {})
{
	gl::Arg a[16];
	int n = 0;
	for (const V &v : args)
		a[n++] = v.a;
	return gl::ContextCall(ctx, f, a);
}
#define C(name, ...) call(gl::F_##name, {__VA_ARGS__})

enum {
	GL_POINTS = 0, GL_LINES = 1, GL_TRIANGLES = 4, GL_QUADS = 7, GL_POLYGON = 9,
	GL_NEVER = 0x200, GL_LESS = 0x201, GL_LEQUAL = 0x203, GL_GREATER = 0x204, GL_ALWAYS = 0x207,
	GL_SRC_ALPHA = 0x302, GL_ONE_MINUS_SRC_ALPHA = 0x303, GL_FRONT = 0x404, GL_BACK = 0x405,
	GL_INVALID_ENUM = 0x500, GL_INVALID_VALUE = 0x501, GL_INVALID_OPERATION = 0x502,
	GL_STACK_OVERFLOW = 0x503, GL_STACK_UNDERFLOW = 0x504,
	GL_CURRENT_COLOR = 0xb00, GL_CULL_FACE = 0xb44, GL_LIGHTING = 0xb50, GL_FOG = 0xb60, GL_FOG_DENSITY = 0xb62,
	GL_FOG_START = 0xb63, GL_FOG_END = 0xb64, GL_FOG_MODE = 0xb65, GL_FOG_COLOR = 0xb66,
	GL_DEPTH_RANGE = 0xb70, GL_DEPTH_TEST = 0xb71, GL_DEPTH_FUNC = 0xb74, GL_STENCIL_TEST = 0xb90,
	GL_MATRIX_MODE = 0xba0, GL_VIEWPORT = 0xba2, GL_MODELVIEW_STACK_DEPTH = 0xba3, GL_PROJECTION_STACK_DEPTH = 0xba4,
	GL_MODELVIEW_MATRIX = 0xba6, GL_ALPHA_TEST = 0xbc0, GL_BLEND_DST = 0xbe0, GL_BLEND_SRC = 0xbe1, GL_BLEND = 0xbe2,
	GL_SCISSOR_BOX = 0xc10, GL_SCISSOR_TEST = 0xc11, GL_COLOR_CLEAR_VALUE = 0xc22, GL_DOUBLEBUFFER = 0xc32,
	GL_TEXTURE_GEN_S = 0xc60, GL_UNPACK_ROW_LENGTH = 0xcf2, GL_UNPACK_ALIGNMENT = 0xcf5, GL_PACK_ALIGNMENT = 0xd05,
	GL_MAX_LIGHTS = 0xd31, GL_MAX_TEXTURE_SIZE = 0xd33, GL_MAX_VIEWPORT_DIMS = 0xd3a, GL_RED_BITS = 0xd52,
	GL_DEPTH_BITS = 0xd56, GL_STENCIL_BITS = 0xd57, GL_TEXTURE_2D = 0xde1,
	GL_TEXTURE_WIDTH = 0x1000, GL_TEXTURE_INTERNAL_FORMAT = 0x1003,
	GL_AMBIENT = 0x1200, GL_DIFFUSE = 0x1201, GL_POSITION = 0x1203,
	GL_COMPILE = 0x1300, GL_COMPILE_AND_EXECUTE = 0x1301,
	GL_UNSIGNED_BYTE = 0x1401, GL_UNSIGNED_SHORT = 0x1403, GL_FLOAT = 0x1406,
	GL_MODELVIEW = 0x1700, GL_PROJECTION = 0x1701, GL_TEXTURE = 0x1702,
	GL_ALPHA = 0x1906, GL_RGB = 0x1907, GL_RGBA = 0x1908, GL_LUMINANCE = 0x1909,
	GL_REPLACE = 0x1e01, GL_S = 0x2000, GL_EYE_LINEAR = 0x2400, GL_OBJECT_LINEAR = 0x2401,
	GL_TEXTURE_GEN_MODE = 0x2500, GL_OBJECT_PLANE = 0x2501, GL_EYE_PLANE = 0x2502,
	GL_NEAREST = 0x2600, GL_LINEAR = 0x2601, GL_TEXTURE_MAG_FILTER = 0x2800, GL_TEXTURE_MIN_FILTER = 0x2801,
	GL_TEXTURE_WRAP_S = 0x2802, GL_CLAMP = 0x2900, GL_TEXTURE_ENV_MODE = 0x2200, GL_TEXTURE_ENV = 0x2300,
	GL_CLIP_PLANE0 = 0x3000, GL_LIGHT0 = 0x4000,
	GL_DEPTH_BUFFER_BIT = 0x100, GL_STENCIL_BUFFER_BIT = 0x400, GL_COLOR_BUFFER_BIT = 0x4000,
	GL_VERTEX_ARRAY = 0x8074, GL_COLOR_ARRAY = 0x8076, GL_TEXTURE_COORD_ARRAY = 0x8078,
	GL_TEXTURE_BINDING_2D = 0x8069, GL_TEXTURE0_ARB = 0x84c0, GL_TEXTURE1_ARB = 0x84c1,
	GL_ACTIVE_TEXTURE_ARB = 0x84e0, GL_MAX_TEXTURE_UNITS_ARB = 0x84e2, GL_EXP2 = 0x801, GL_KEEP = 0x1e00, GL_INCR = 0x1e02,
	GL_FRONT_AND_BACK = 0x408, GL_SMOOTH = 0x1d01, GL_FLAT = 0x1d00
};

static int checks = 0, failures = 0;

static void check(const char *what, bool ok)
{
	checks++;
	if (dumping) {
		printf("check: %s: %s\n", what, ok ? "yes" : "no");
		return;
	}
	if (!ok) {
		failures++;
		printf("FAIL  %s\n", what);
	}
}

static bool near(double a, double b, double eps = 1e-5)
{
	return fabs(a - b) <= eps;
}

static uint32 scratch;		// 256 bytes of guest memory for answers

static int get_int(uint32 pname, int i = 0)
{
	C(glGetIntegerv, pname, scratch);
	return (int32)ReadMacInt32(scratch + 4 * i);
}
static float get_f(uint32 pname, int i = 0)
{
	C(glGetFloatv, pname, scratch);
	return get_float(scratch + 4 * i);
}

static bool noted(const char *text)
{
	for (size_t i = 0; i < notes.size(); i++)
		if (notes[i].find(text) != std::string::npos)
			return true;
	return false;
}

// Every glGet name there could be, each of the four ways, as text
static void sweep(const char *when)
{
	if (!dumping)
		return;
	printf("--- glGet, %s ---\n", when);
	static const uint32 ranges[][2] = {
		{0x0b00, 0x0d60}, {0x0de0, 0x0de2}, {0x8037, 0x8039}, {0x8060, 0x80a0}, {0x84c0, 0x84e3}, {0x3000, 0x3006}, {0x4000, 0x4008}
	};
	const size_t mark = notes.size();
	for (size_t r = 0; r < sizeof(ranges) / sizeof(ranges[0]); r++)
		for (uint32 p = ranges[r][0]; p < ranges[r][1]; p++) {
			for (int i = 0; i < 128; i += 4)
				WriteMacInt32(scratch + i, 0xdeadbeef);
			C(glGetDoublev, p, scratch);
			if (C(glGetError) != 0)
				continue;
			int n = 0;
			while (n < 16 && !(ReadMacInt32(scratch + 8 * n) == 0xdeadbeef && ReadMacInt32(scratch + 8 * n + 4) == 0xdeadbeef))
				n++;
			printf("%04x:", p);
			for (int i = 0; i < n; i++)
				printf(" %.9g", get_double(scratch + 8 * i));
			C(glGetIntegerv, p, scratch);
			printf(" | int");
			for (int i = 0; i < n; i++)
				printf(" %d", (int32)ReadMacInt32(scratch + 4 * i));
			C(glGetFloatv, p, scratch);
			printf(" | float");
			for (int i = 0; i < n; i++)
				printf(" %.7g", get_float(scratch + 4 * i));
			C(glGetBooleanv, p, scratch);
			printf(" | bool");
			for (int i = 0; i < n; i++)
				printf(" %d", ReadMacInt8(scratch + i));
			printf(" | enabled %u\n", C(glIsEnabled, p));
			C(glGetError);
		}
	notes.resize(mark);
}

// A triangle over the left half of the window, by glBegin
static void triangle()
{
	C(glBegin, GL_TRIANGLES);
	C(glVertex3f, -1.0f, -1.0f, 0.0f);
	C(glVertex3f, 0.0f, -1.0f, 0.0f);
	C(glVertex3f, -1.0f, 1.0f, 0.0f);
	C(glEnd);
}


// --- The tests ---

static void errors_and_queries()
{
	check("no error at the start", C(glGetError) == 0);
	check("the viewport is the drawable", get_int(GL_VIEWPORT, 2) == 64 && get_int(GL_VIEWPORT, 3) == 48);
	check("the scissor box too", get_int(GL_SCISSOR_BOX, 2) == 64 && get_int(GL_SCISSOR_BOX, 3) == 48);
	check("GL_MAX_TEXTURE_SIZE", get_int(GL_MAX_TEXTURE_SIZE) == 1024);
	check("GL_MAX_LIGHTS", get_int(GL_MAX_LIGHTS) == 8);
	check("GL_MAX_VIEWPORT_DIMS has two values", get_int(GL_MAX_VIEWPORT_DIMS, 0) == 2048 && get_int(GL_MAX_VIEWPORT_DIMS, 1) == 2048);
	check("GL_RED_BITS of a 32-bit format", get_int(GL_RED_BITS) == 8);
	check("GL_DEPTH_BITS as the format has them", get_int(GL_DEPTH_BITS) == 16);
	check("GL_STENCIL_BITS as the target has them", get_int(GL_STENCIL_BITS) == 8);
	check("GL_DOUBLEBUFFER", get_int(GL_DOUBLEBUFFER) == 1);
	check("GL_DEPTH_FUNC starts as GL_LESS", get_int(GL_DEPTH_FUNC) == GL_LESS);
	check("GL_MAX_TEXTURE_UNITS_ARB is the engine's", get_int(GL_MAX_TEXTURE_UNITS_ARB) == 2);

	C(glBegin, 99);
	check("glBegin with a bad mode: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM);
	check("glGetError clears the error", C(glGetError) == 0);
	C(glEnd);
	check("glEnd without glBegin: GL_INVALID_OPERATION", C(glGetError) == GL_INVALID_OPERATION);
	C(glGetIntegerv, 0x7777, scratch);
	check("an unknown query: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM);
	C(glViewport, 0, 0, -1, 5);
	C(glBegin, 99);
	check("the first error is the one kept", C(glGetError) == GL_INVALID_VALUE);

	// Colours as integers are scaled to the whole range; as floats they are as given
	C(glColor4f, 1.0f, 0.5f, 0.25f, 0.0f);
	check("glGetFloatv of the colour", get_f(GL_CURRENT_COLOR, 1) == 0.5f && get_f(GL_CURRENT_COLOR, 2) == 0.25f);
	check("glGetIntegerv of the colour", get_int(GL_CURRENT_COLOR, 0) == 2147483647 && get_int(GL_CURRENT_COLOR, 3) == 0);
	C(glGetBooleanv, GL_CURRENT_COLOR, scratch);
	check("glGetBooleanv of the colour", ReadMacInt8(scratch) == 1 && ReadMacInt8(scratch + 3) == 0);
	C(glColor3ub, 255, 0, 51);
	check("glColor3ub: bytes over 255, alpha 1", get_f(GL_CURRENT_COLOR, 0) == 1 && near(get_f(GL_CURRENT_COLOR, 2), 0.2) && get_f(GL_CURRENT_COLOR, 3) == 1);
	const uint32 cv = floats({0.125f, 0.25f, 0.5f, 1});
	C(glColor4fv, cv);
	check("glColor4fv reads the guest's floats", get_f(GL_CURRENT_COLOR, 0) == 0.125f && get_f(GL_CURRENT_COLOR, 2) == 0.5f);
	C(glColor4fv, 0x100);
	check("a pointer outside RAM is noted and ignored", noted("pointers outside RAM") && get_f(GL_CURRENT_COLOR, 0) == 0.125f);
	C(glColor4f, 1.0f, 1.0f, 1.0f, 1.0f);

	C(glEnable, GL_DEPTH_TEST);
	check("glIsEnabled after glEnable", C(glIsEnabled, GL_DEPTH_TEST) == 1 && get_int(GL_DEPTH_TEST) == 1);
	C(glDisable, GL_DEPTH_TEST);
	check("...and after glDisable", C(glIsEnabled, GL_DEPTH_TEST) == 0);

	C(glDepthRange, -1.0, 0.5);
	C(glGetDoublev, GL_DEPTH_RANGE, scratch);
	check("glDepthRange clamps, glGetDoublev answers", get_double(scratch) == 0 && get_double(scratch + 8) == 0.5);
	C(glDepthRange, 0.0, 1.0);

	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 3);
	check("a bad alignment is ignored: GL_INVALID_VALUE", get_int(GL_UNPACK_ALIGNMENT) == 4 && C(glGetError) == GL_INVALID_VALUE);
	C(glPixelStorei, GL_PACK_ALIGNMENT, 1);
	check("glPixelStorei", get_int(GL_PACK_ALIGNMENT) == 1);
	C(glPixelStorei, GL_PACK_ALIGNMENT, 4);
	sweep("at the start");
}

static void matrices()
{
	check("matrix mode starts as modelview", get_int(GL_MATRIX_MODE) == GL_MODELVIEW);
	C(glTranslatef, 2.0f, 3.0f, 4.0f);
	C(glScalef, 2.0f, 2.0f, 2.0f);
	check("translate then scale: the translation column", get_f(GL_MODELVIEW_MATRIX, 12) == 2 && get_f(GL_MODELVIEW_MATRIX, 14) == 4);
	check("...and the scale on the diagonal", get_f(GL_MODELVIEW_MATRIX, 0) == 2 && get_f(GL_MODELVIEW_MATRIX, 15) == 1);
	C(glPushMatrix);
	C(glLoadIdentity);
	check("glPushMatrix deepens the stack", get_int(GL_MODELVIEW_STACK_DEPTH) == 2);
	C(glRotatef, 90.0f, 0.0f, 0.0f, 1.0f);
	check("a quarter turn about z takes x to y", near(get_f(GL_MODELVIEW_MATRIX, 0), 0) && near(get_f(GL_MODELVIEW_MATRIX, 1), 1)
		&& near(get_f(GL_MODELVIEW_MATRIX, 4), -1));
	C(glRotatef, 90.0f, 0.0f, 0.0f, 0.0f);
	check("a rotation about no axis is about x, as in Apple's", near(get_f(GL_MODELVIEW_MATRIX, 1), 1) && near(get_f(GL_MODELVIEW_MATRIX, 8), 1));
	C(glPopMatrix);
	check("glPopMatrix brings the matrix back", get_f(GL_MODELVIEW_MATRIX, 12) == 2 && get_int(GL_MODELVIEW_STACK_DEPTH) == 1);
	C(glPopMatrix);
	check("popping the last one: GL_STACK_UNDERFLOW", C(glGetError) == GL_STACK_UNDERFLOW);
	for (int i = 0; i < 40; i++)
		C(glPushMatrix);
	check("25 deep as Apple's, then GL_STACK_OVERFLOW", get_int(GL_MODELVIEW_STACK_DEPTH) == 25 && C(glGetError) == GL_STACK_OVERFLOW);
	for (int i = 0; i < 24; i++)
		C(glPopMatrix);

	const uint32 m = floats({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 5, 6, 7, 1});
	C(glLoadMatrixf, m);
	check("glLoadMatrixf", get_f(GL_MODELVIEW_MATRIX, 13) == 6);
	const uint32 d = doubles({2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1});
	C(glMultMatrixd, d);
	check("glMultMatrixd", get_f(GL_MODELVIEW_MATRIX, 0) == 2 && get_f(GL_MODELVIEW_MATRIX, 13) == 6);
	C(glLoadIdentity);

	C(glMatrixMode, GL_PROJECTION);
	C(glOrtho, 0.0, 64.0, 0.0, 48.0, -1.0, 1.0);
	C(glGetFloatv, 0xba7, scratch);		// GL_PROJECTION_MATRIX
	check("glOrtho", near(get_float(scratch), 2.0 / 64) && near(get_float(scratch + 4 * 5), 2.0 / 48)
		&& near(get_float(scratch + 4 * 12), -1) && near(get_float(scratch + 4 * 10), -1));
	for (int i = 0; i < 5; i++)
		C(glPushMatrix);
	check("the projection stack is 5 deep, as Apple's", get_int(GL_PROJECTION_STACK_DEPTH) == 5 && C(glGetError) == GL_STACK_OVERFLOW);
	for (int i = 0; i < 4; i++)
		C(glPopMatrix);
	C(glLoadIdentity);
	C(glFrustum, -1.0, 1.0, -1.0, 1.0, 1.0, 3.0);
	C(glGetFloatv, 0xba7, scratch);
	check("glFrustum", near(get_float(scratch), 1) && near(get_float(scratch + 4 * 10), -2) && get_float(scratch + 4 * 11) == -1
		&& near(get_float(scratch + 4 * 14), -3) && get_float(scratch + 4 * 15) == 0);
	C(glFrustum, -1.0, 1.0, -1.0, 1.0, 0.0, 3.0);
	check("glFrustum with a near plane at 0: GL_INVALID_VALUE", C(glGetError) == GL_INVALID_VALUE);
	C(glLoadIdentity);
	C(glMatrixMode, 0x1234);
	check("a bad matrix mode: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM);
	C(glMatrixMode, GL_MODELVIEW);
	sweep("after the matrices");
}

static void drawing()
{
	draws.clear();
	triangle();
	check("glBegin to glEnd: one draw of three vertices", draws.size() == 1 && draws[0].v.size() == 3);
	if (draws.size() == 1 && draws[0].v.size() == 3) {
		const Drawn &d = draws[0];
		check("in the target's pixels, y down", d.v[0].x == 0 && d.v[0].y == 48 && d.v[1].x == 32 && d.v[2].y == 0);
		check("depth 0.5 for z 0", near(d.v[0].z, 0.5));
		check("white, opaque", d.v[0].r == 1 && d.v[0].a == 1);
		check("no depth test, no blending", d.s.z_func == 0 && d.s.src_factor == gpu::BF_ONE && d.s.dst_factor == gpu::BF_ZERO);
		check("confined to the viewport", d.s.scissor && d.s.sx == 0 && d.s.sy == 0 && d.s.sw == 64 && d.s.sh == 48);
		check("untextured", d.s.texture == NULL);
	}

	draws.clear();
	C(glEnable, GL_DEPTH_TEST);
	C(glDepthFunc, GL_LEQUAL);
	C(glEnable, GL_BLEND);
	C(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	C(glEnable, GL_SCISSOR_TEST);
	C(glScissor, 8, 4, 16, 12);
	C(glColorMask, 1, 0, 1, 1);
	triangle();
	if (draws.size() == 1) {
		const Drawn &d = draws[0];
		check("depth test in the engine's numbering", d.s.z_func == 3 && d.s.z_write);
		check("blend factors", d.s.src_factor == gpu::BF_SRC_ALPHA && d.s.dst_factor == gpu::BF_ONE_MINUS_SRC_ALPHA);
		check("the scissor box, turned over", d.s.sx == 8 && d.s.sy == 48 - 16 && d.s.sw == 16 && d.s.sh == 12);
		check("green is masked off; alpha too, as the format has none", d.s.color_mask_off == (2 | 8));
	} else
		check("a draw with depth test and blending", false);
	C(glColorMask, 1, 1, 1, 1);

	// glClear: all of the target at once, part of it as a rectangle
	draws.clear();
	clears = 0;
	C(glClearColor, 0.25f, 0.5f, 0.75f, 1.0f);
	C(glClear, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	check("glClear under a scissor box draws a rectangle", clears == 0 && draws.size() == 1 && draws[0].v.size() == 6
		&& draws[0].v[0].r == 0.25f && draws[0].v[0].b == 0.75f && draws[0].s.z_func == 7);
	C(glDisable, GL_SCISSOR_TEST);
	draws.clear();
	C(glClear, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	check("glClear of everything is the GPU's clear", clears == 1 && draws.empty());
	C(glDisable, GL_DEPTH_TEST);
	C(glDisable, GL_BLEND);

	// Alpha test that never passes: nothing is drawn
	draws.clear();
	C(glEnable, GL_ALPHA_TEST);
	C(glAlphaFunc, GL_NEVER, 0.0f);
	triangle();
	check("alpha test GL_NEVER: nothing drawn", draws.empty());
	C(glAlphaFunc, GL_GREATER, 0.5f);
	triangle();
	check("alpha test GL_GREATER 0.5 goes to the GPU", draws.size() == 1 && draws[0].s.alpha_func == 4 && draws[0].s.alpha_ref == 0.5f);
	C(glDisable, GL_ALPHA_TEST);

	// Culling
	draws.clear();
	C(glEnable, GL_CULL_FACE);
	triangle();
	check("a counter-clockwise triangle is a front face", draws.size() == 1);
	C(glCullFace, GL_FRONT);
	triangle();
	check("...and culled as one", draws.size() == 1);
	C(glCullFace, GL_BACK);
	C(glDisable, GL_CULL_FACE);

	// glRect, and the stencil state
	draws.clear();
	C(glEnable, GL_STENCIL_TEST);
	C(glStencilFunc, GL_ALWAYS, 300, 0x0f);
	C(glStencilOp, GL_KEEP, GL_KEEP, GL_INCR);
	C(glRectf, -1.0f, -1.0f, 1.0f, 1.0f);
	check("glRectf: a quad of two triangles over the window", draws.size() == 1 && draws[0].v.size() == 6);
	if (draws.size() == 1)
		check("the stencil state: reference clamped to 255", draws[0].s.stencil_test && draws[0].s.stencil_func == 7
			&& draws[0].s.stencil_ref == 255 && draws[0].s.stencil_mask == 0x0f && draws[0].s.stencil_zpass == gpu::SO_INCR);
	C(glStencilOp, GL_KEEP, GL_KEEP, 0x9999);
	check("a bad stencil operation: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM);
	C(glDisable, GL_STENCIL_TEST);
	sweep("after drawing");
}

static void arrays()
{
	const uint32 xyz = floats({-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0});
	const uint32 colours = bytes({255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 128});
	const uint32 idx = bytes({0, 1, 2, 0, 2, 3});
	C(glVertexPointer, 3, GL_FLOAT, 0, xyz);
	C(glColorPointer, 4, GL_UNSIGNED_BYTE, 0, colours);
	C(glEnableClientState, GL_VERTEX_ARRAY);
	C(glEnableClientState, GL_COLOR_ARRAY);
	draws.clear();
	C(glDrawElements, GL_TRIANGLES, 6, GL_UNSIGNED_BYTE, idx);
	check("glDrawElements: six vertices", draws.size() == 1 && draws[0].v.size() == 6);
	if (draws.size() == 1 && draws[0].v.size() == 6) {
		const std::vector<gpu::Vertex> &v = draws[0].v;
		check("colours from bytes", v[0].r == 1 && v[0].g == 0 && v[1].g == 1 && v[2].b == 1 && near(v[5].a, 128 / 255.0));
		check("a vertex used twice is the same both times", v[0].x == v[3].x && v[0].r == v[3].r && v[2].x == v[4].x);
	}
	draws.clear();
	C(glDrawArrays, GL_QUADS, 0, 4);
	check("glDrawArrays of a quad", draws.size() == 1 && draws[0].v.size() == 6);
	C(glDrawElements, GL_TRIANGLES, 6, GL_FLOAT, idx);
	check("glDrawElements with a bad index type: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM);

	// Locked arrays keep transformed positions until the matrix changes
	C(glLockArraysEXT, 0, 4);
	draws.clear();
	C(glDrawElements, GL_TRIANGLES, 6, GL_UNSIGNED_BYTE, idx);
	put_float(xyz, -0.5f);		// The guest must not do this while locked; we need not notice
	C(glDrawElements, GL_TRIANGLES, 6, GL_UNSIGNED_BYTE, idx);
	check("locked: the position transformed once is kept", draws.size() == 2 && draws[1].v[0].x == draws[0].v[0].x);
	C(glTranslatef, 0.0f, 0.0f, 0.0f);
	C(glDrawElements, GL_TRIANGLES, 6, GL_UNSIGNED_BYTE, idx);
	check("...until the matrix changes", draws.size() == 3 && draws[2].v[0].x == 16);
	C(glUnlockArraysEXT);
	put_float(xyz, -1);

	// glArrayElement inside glBegin, and the current colour it leaves
	draws.clear();
	C(glBegin, GL_TRIANGLES);
	C(glArrayElement, 0);
	C(glArrayElement, 1);
	C(glArrayElement, 2);
	C(glEnd);
	check("glArrayElement", draws.size() == 1 && draws[0].v.size() == 3 && draws[0].v[1].g == 1);
	check("...leaves its colour current", get_f(GL_CURRENT_COLOR, 2) == 1 && get_f(GL_CURRENT_COLOR, 0) == 0);
	C(glDisableClientState, GL_VERTEX_ARRAY);
	C(glDisableClientState, GL_COLOR_ARRAY);
	C(glColor4f, 1.0f, 1.0f, 1.0f, 1.0f);
}

static void textures()
{
	const uint32 names = alloc(8);
	C(glGenTextures, 2, names);
	const uint32 t = ReadMacInt32(names);
	check("glGenTextures gives two names", t != 0 && ReadMacInt32(names + 4) != t);
	check("a name is not a texture until bound", C(glIsTexture, t) == 0);
	C(glBindTexture, GL_TEXTURE_2D, t);
	check("...then it is", C(glIsTexture, t) == 1 && get_int(GL_TEXTURE_BINDING_2D) == (int)t);

	// 2 by 2, RGBA bytes: red, green, blue, and white at half alpha
	const uint32 px = bytes({255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 128});
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
	check("glTexImage2D reaches the GPU as 0xAARRGGBB", last_texture && last_texture->w == 2 && last_texture->level0[0] == 0xffff0000
		&& last_texture->level0[1] == 0xff00ff00 && last_texture->level0[3] == 0x80ffffff);
	check("a 2 by 2 texture has 2 levels", last_texture && last_texture->levels == 2);
	C(glGetTexLevelParameteriv, GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, scratch);
	check("glGetTexLevelParameteriv: the width", ReadMacInt32(scratch) == 2);
	C(glGetTexLevelParameteriv, GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, scratch);
	check("...and the internal format", ReadMacInt32(scratch) == GL_RGBA);

	// An internal format without alpha keeps none; luminance spreads to the three colours
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGB, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
	check("internal format GL_RGB: alpha is 1", last_texture && last_texture->level0[3] == 0xffffffff);
	const uint32 lum = bytes({0, 64, 0, 0, 128, 255, 0, 0});		// Rows are aligned to 4 bytes
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_LUMINANCE, 2, 2, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, lum);
	check("luminance, rows aligned to 4", last_texture && last_texture->level0[1] == 0xff404040 && last_texture->level0[2] == 0xff808080);
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_ALPHA, 2, 2, 0, GL_ALPHA, GL_UNSIGNED_BYTE, lum);
	check("alpha, rows aligned to 1", last_texture && last_texture->level0[1] == 0x40ffffff && last_texture->level0[2] == 0x00ffffff);
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 4);
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);

	const uint32 one = bytes({1, 2, 3, 4});
	C(glTexSubImage2D, GL_TEXTURE_2D, 0, 1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, one);
	check("glTexSubImage2D changes its pixel only", last_texture && last_texture->level0[3] == 0x04010203 && last_texture->level0[0] == 0xffff0000);
	C(glTexSubImage2D, GL_TEXTURE_2D, 0, 2, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, one);
	check("...and outside the texture: GL_INVALID_VALUE", C(glGetError) == GL_INVALID_VALUE);
	C(glTexImage2D, GL_TEXTURE_2D, 0, 0x1234, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
	check("a bad internal format: GL_INVALID_ENUM, as Apple's", C(glGetError) == GL_INVALID_ENUM);

	// Drawn: sampled as the parameters say
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
	C(glGetTexParameteriv, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, scratch);
	check("glGetTexParameteriv", ReadMacInt32(scratch) == GL_LINEAR);
	C(glEnable, GL_TEXTURE_2D);
	draws.clear();
	C(glBegin, GL_TRIANGLES);
	C(glTexCoord2f, 0.0f, 0.0f); C(glVertex3f, -1.0f, -1.0f, 0.0f);
	C(glTexCoord2f, 1.0f, 0.0f); C(glVertex3f, 1.0f, -1.0f, 0.0f);
	C(glTexCoord2f, 0.0f, 1.0f); C(glVertex3f, -1.0f, 1.0f, 0.0f);
	C(glEnd);
	if (draws.size() == 1) {
		const Drawn &d = draws[0];
		check("the bound texture is drawn", d.s.texture == last_texture);
		check("modulated by the colour", d.s.tex_op == 1 && d.v[0].kr == 1);
		check("sampled nearest when small, linear when large, clamped in s", d.s.filter
			&& d.s.sample == (gpu::SAMPLE_GIVEN | gpu::SAMPLE_CLAMP_S) && d.s.max_level == 0);
		check("texture coordinates", d.v[1].u == 1 && d.v[2].v == 1);
	} else
		check("a textured triangle is drawn", false);

	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	draws.clear();
	triangle();
	check("GL_REPLACE: the texture alone", draws.size() == 1 && draws[0].s.tex_op == 0 && draws[0].v[0].a == 1);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, 0x2100);		// GL_MODULATE

	// The texture matrix, and generated coordinates
	C(glMatrixMode, GL_TEXTURE);
	C(glScalef, 2.0f, 3.0f, 1.0f);
	C(glMatrixMode, GL_MODELVIEW);
	C(glEnable, GL_TEXTURE_GEN_S);
	C(glTexGeni, GL_S, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
	C(glTexGenfv, GL_S, GL_OBJECT_PLANE, floats({0.5f, 0, 0, 0.5f}));
	C(glGetTexGenfv, GL_S, GL_OBJECT_PLANE, scratch);
	check("glGetTexGenfv gives the plane back", get_float(scratch) == 0.5f && get_float(scratch + 12) == 0.5f);
	draws.clear();
	C(glBegin, GL_TRIANGLES);
	C(glTexCoord2f, 9.0f, 1.0f); C(glVertex3f, -1.0f, -1.0f, 0.0f);
	C(glTexCoord2f, 9.0f, 1.0f); C(glVertex3f, 1.0f, -1.0f, 0.0f);
	C(glTexCoord2f, 9.0f, 1.0f); C(glVertex3f, -1.0f, 1.0f, 0.0f);
	C(glEnd);
	check("s from the object plane, then both through the texture matrix", draws.size() == 1 && draws[0].v[0].u == 0
		&& draws[0].v[1].u == 2 && draws[0].v[0].v == 3);
	C(glDisable, GL_TEXTURE_GEN_S);
	C(glMatrixMode, GL_TEXTURE);
	C(glLoadIdentity);
	C(glMatrixMode, GL_MODELVIEW);

	// The second unit
	C(glActiveTextureARB, GL_TEXTURE1_ARB);
	check("glActiveTextureARB", get_int(GL_ACTIVE_TEXTURE_ARB) == GL_TEXTURE1_ARB && get_int(GL_TEXTURE_BINDING_2D) == 0);
	C(glBindTexture, GL_TEXTURE_2D, t);
	C(glEnable, GL_TEXTURE_2D);
	draws.clear();
	triangle();
	check("unit 1 draws the texture too", draws.size() == 1 && draws[0].s.texture1 == last_texture && draws[0].s.env1 == 1);
	C(glDisable, GL_TEXTURE_2D);
	C(glActiveTextureARB, GL_TEXTURE0_ARB + 2);
	check("a unit the engine does not have: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM);
	C(glActiveTextureARB, GL_TEXTURE0_ARB);
	sweep("with a texture");

	C(glDisable, GL_TEXTURE_2D);
	C(glDeleteTextures, 1, names);
	check("glDeleteTextures: no longer a texture, and unbound", C(glIsTexture, t) == 0 && get_int(GL_TEXTURE_BINDING_2D) == 0);
}

static void lighting_and_fog()
{
	// One light straight down the z axis onto a quad facing it: the diffuse
	// term is whole, and the material's ambient times the model's adds 0.2 * 0.2
	C(glEnable, GL_LIGHTING);
	C(glEnable, GL_LIGHT0);
	C(glLightfv, GL_LIGHT0, GL_POSITION, floats({0, 0, 1, 0}));
	C(glLightfv, GL_LIGHT0, GL_DIFFUSE, floats({1, 0.5f, 0.25f, 1}));
	C(glMaterialfv, GL_FRONT_AND_BACK, GL_DIFFUSE, floats({0.5f, 0.5f, 0.5f, 1}));
	C(glNormal3f, 0.0f, 0.0f, 1.0f);
	draws.clear();
	triangle();
	check("a lit vertex: ambient plus diffuse", draws.size() == 1 && near(draws[0].v[0].r, 0.04 + 0.5) && near(draws[0].v[0].g, 0.04 + 0.25)
		&& near(draws[0].v[0].b, 0.04 + 0.125));
	C(glNormal3f, 0.0f, 0.0f, -1.0f);
	draws.clear();
	triangle();
	check("facing away: ambient only", draws.size() == 1 && near(draws[0].v[0].r, 0.04));
	C(glNormal3f, 0.0f, 0.0f, 1.0f);
	C(glLightf, GL_LIGHT0, 0x1205, -1.0f);		// GL_SPOT_EXPONENT
	check("a negative spot exponent: GL_INVALID_VALUE", C(glGetError) == GL_INVALID_VALUE);
	C(glLightfv, GL_LIGHT0 + 8, GL_DIFFUSE, floats({1, 1, 1, 1}));
	check("a ninth light: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM);
	C(glMaterialf, GL_FRONT, 0x1601, 200.0f);		// GL_SHININESS
	check("shininess over 128: GL_INVALID_VALUE", C(glGetError) == GL_INVALID_VALUE);
	sweep("lit");
	C(glDisable, GL_LIGHTING);
	C(glDisable, GL_LIGHT0);

	C(glFogi, GL_FOG_MODE, GL_LINEAR);
	C(glFogf, GL_FOG_START, 0.0f);
	C(glFogf, GL_FOG_END, 2.0f);
	C(glFogfv, GL_FOG_COLOR, floats({0, 0, 1, 1}));
	check("glGet of the fog", get_int(GL_FOG_MODE) == GL_LINEAR && get_f(GL_FOG_END) == 2 && get_f(GL_FOG_COLOR, 2) == 1);
	C(glFogi, GL_FOG_MODE, 0x1234);
	check("a bad fog mode: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM);
	C(glEnable, GL_FOG);
	C(glTranslatef, 0.0f, 0.0f, -1.0f);		// Eye z of -1: half way through the fog
	C(glMatrixMode, GL_PROJECTION);
	C(glTranslatef, 0.0f, 0.0f, 1.0f);		// And back, to stay inside the clip volume
	C(glMatrixMode, GL_MODELVIEW);
	draws.clear();
	triangle();
	check("fog half way: half the colour, half the fog's", draws.size() == 1 && near(draws[0].v[0].r, 0.5) && near(draws[0].v[0].b, 1));
	C(glDisable, GL_FOG);
	C(glLoadIdentity);
	C(glMatrixMode, GL_PROJECTION);
	C(glLoadIdentity);
	C(glMatrixMode, GL_MODELVIEW);

	// A user clip plane x >= -0.5 cuts the triangle's left edge off
	C(glClipPlane, GL_CLIP_PLANE0, doubles({1, 0, 0, 0.5}));
	C(glGetClipPlane, GL_CLIP_PLANE0, scratch);
	check("glGetClipPlane", get_double(scratch) == 1 && get_double(scratch + 24) == 0.5);
	C(glEnable, GL_CLIP_PLANE0);
	draws.clear();
	triangle();
	bool kept = draws.size() == 1;
	for (size_t i = 0; kept && i < draws[0].v.size(); i++)
		kept = draws[0].v[i].x >= 16 - 1e-3;
	check("a user clip plane cuts the triangle", kept && draws[0].v.size() == 3);
	C(glDisable, GL_CLIP_PLANE0);
}

// glArrayElement with a normal array on used to copy four floats into the
// three of the current normal, and the fourth turned GL_NORMALIZE off
static void normalize_after_array_element()
{
	const uint32 normals = floats({0, 0, 1});
	C(glNormalPointer, GL_FLOAT, 0, normals);
	C(glEnableClientState, 0x8075);		// GL_NORMAL_ARRAY
	C(glEnable, 0x0ba1);				// GL_NORMALIZE
	C(glArrayElement, 0);
	C(glDisableClientState, 0x8075);

	C(glEnable, GL_LIGHTING);
	C(glEnable, GL_LIGHT0);
	C(glNormal3f, 0.0f, 0.0f, 2.0f);		// Twice as long as it should be
	draws.clear();
	triangle();
	check("GL_NORMALIZE is still on after glArrayElement with normals",
		draws.size() == 1 && near(draws[0].v[0].r, 0.04 + 0.5));
	C(glNormal3f, 0.0f, 0.0f, 1.0f);
	C(glDisable, 0x0ba1);
	C(glDisable, GL_LIGHTING);
	C(glDisable, GL_LIGHT0);
}

// A list used to keep only the address given to glRasterPos2fv and its
// kin, and read the guest's memory again each time it ran
static void raster_pos_in_a_list()
{
	const uint32 list = C(glGenLists, 1);
	const uint32 at = floats({-0.5f, 0.0f, 0.0f});
	C(glNewList, list, GL_COMPILE);
	C(glRasterPos3fv, at);
	C(glEndList);
	put_float(at, 5.0f);					// The guest uses its memory for something else: off screen now
	C(glRasterPos2f, 0.0f, 0.0f);
	C(glCallList, list);
	const uint32 px = bytes({255, 0, 0, 255});
	draws.clear();
	C(glDrawPixels, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	check("glRasterPos3fv in a list: the position as it was when recorded",
		draws.size() == 1 && draws[0].v.size() == 6 && draws[0].v[0].x == 16 && draws[0].v[0].y == 24);
	C(glDeleteLists, list, 1);
}

static void attribute_stacks()
{
	C(glEnable, GL_BLEND);
	C(glDepthFunc, GL_GREATER);
	C(glPushAttrib, 0xfffff);
	C(glDisable, GL_BLEND);
	C(glDepthFunc, GL_ALWAYS);
	C(glPopAttrib);
	check("glPopAttrib brings the state back", C(glIsEnabled, GL_BLEND) == 1 && get_int(GL_DEPTH_FUNC) == GL_GREATER);
	C(glPopAttrib);
	check("...and once more: GL_STACK_UNDERFLOW", C(glGetError) == GL_STACK_UNDERFLOW);
	C(glDisable, GL_BLEND);
	C(glDepthFunc, GL_LESS);
	for (int i = 0; i < 17; i++)
		C(glPushAttrib, 1);
	check("the attribute stack is 16 deep", C(glGetError) == GL_STACK_OVERFLOW);
	for (int i = 0; i < 16; i++)
		C(glPopAttrib);

	C(glPixelStorei, GL_UNPACK_ROW_LENGTH, 7);
	C(glPushClientAttrib, 3);
	C(glPixelStorei, GL_UNPACK_ROW_LENGTH, 9);
	C(glPopClientAttrib);
	check("glPopClientAttrib brings pixel storage back", get_int(GL_UNPACK_ROW_LENGTH) == 7);
	C(glPixelStorei, GL_UNPACK_ROW_LENGTH, 0);
	C(glPopClientAttrib);
	check("...and once more: GL_STACK_UNDERFLOW", C(glGetError) == GL_STACK_UNDERFLOW);
}

static void display_lists()
{
	const uint32 base = C(glGenLists, 3);
	check("glGenLists gives names, which are lists at once as in Apple's", base != 0 && C(glIsList, base) == 1);
	C(glNewList, base, GL_COMPILE);
	check("the list exists as soon as it is begun", C(glIsList, base) == 1);
	draws.clear();
	const uint32 colour = floats({1, 0, 0, 1});
	C(glColor4fv, colour);
	triangle();
	check("GL_COMPILE: nothing is drawn, nothing changes", draws.empty() && get_f(GL_CURRENT_COLOR, 1) == 1);
	C(glEndList);
	put_float(colour + 4, 1);		// The guest's memory changes after the list was made
	C(glCallList, base);
	check("glCallList draws", draws.size() == 1 && draws[0].v.size() == 3);
	check("...with the data as it was when recorded", draws.size() == 1 && draws[0].v[0].r == 1 && draws[0].v[0].g == 0);
	C(glColor4f, 1.0f, 1.0f, 1.0f, 1.0f);

	C(glNewList, base + 1, GL_COMPILE_AND_EXECUTE);
	draws.clear();
	C(glTranslatef, 0.5f, 0.0f, 0.0f);
	triangle();
	check("GL_COMPILE_AND_EXECUTE draws as it records", draws.size() == 1 && draws[0].v[0].x == 16);
	C(glNewList, base + 2, GL_COMPILE);
	check("glNewList inside a list: GL_INVALID_OPERATION", C(glGetError) == GL_INVALID_OPERATION);
	C(glEndList);
	C(glEndList);
	check("glEndList with no list: GL_INVALID_OPERATION", C(glGetError) == GL_INVALID_OPERATION);
	C(glLoadIdentity);

	// glCallLists with a base, and a list that calls a list
	C(glNewList, base + 2, GL_COMPILE);
	C(glCallList, base);
	C(glCallList, base);
	C(glEndList);
	draws.clear();
	C(glListBase, base);
	C(glCallLists, 2, GL_UNSIGNED_BYTE, bytes({2, 0}));
	check("glCallLists: the nested list twice, then the first", draws.size() == 3);
	C(glListBase, 0);
	C(glCallLists, 1, 0x9999, colour);
	check("glCallLists with a bad type: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM);
	C(glColor4f, 1.0f, 1.0f, 1.0f, 1.0f);

	// Arrays in a list are copied when it is recorded
	const uint32 xyz = floats({-1, -1, 0, 1, -1, 0, 1, 1, 0});
	C(glVertexPointer, 3, GL_FLOAT, 0, xyz);
	C(glEnableClientState, GL_VERTEX_ARRAY);
	C(glNewList, base, GL_COMPILE);
	C(glDrawArrays, GL_TRIANGLES, 0, 3);
	C(glEndList);
	C(glDisableClientState, GL_VERTEX_ARRAY);
	put_float(xyz, 0);
	draws.clear();
	C(glCallList, base);
	check("glDrawArrays in a list: the arrays as they were, enabled or not now", draws.size() == 1 && draws[0].v[0].x == 0);

	C(glDeleteLists, base, 3);
	check("glDeleteLists", C(glIsList, base) == 0 && C(glIsList, base + 2) == 0);
	draws.clear();
	C(glCallList, base);
	check("a deleted list does nothing", draws.empty());
	sweep("after the lists");
}

static void raster()
{
	// The raster position is in window coordinates, and off screen is invalid
	C(glRasterPos2f, -0.5f, 0.0f);
	const uint32 px = bytes({255, 0, 0, 255, 0, 255, 0, 255});
	draws.clear();
	C(glPixelZoom, 2.0f, 3.0f);
	C(glDrawPixels, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	check("glDrawPixels: its image as a texture over the zoomed rectangle", draws.size() == 1 && draws[0].v.size() == 6
		&& draws[0].s.texture != NULL && draws[0].s.tex_op == 0 && !draws[0].s.filter);
	if (draws.size() == 1 && draws[0].v.size() == 6)
		// Zoomed, the rectangle lies 15/32 of a pixel on, so that a pixel takes the source pixel
		// its near edge is in, as Apple's does
		check("...from the raster position", draws[0].v[0].x == 16.46875f && draws[0].v[0].y == 23.53125f
			&& draws[0].v[1].x == 20.46875f && draws[0].v[2].y == 20.53125f);
	C(glPixelZoom, 1.0f, 1.0f);
	C(glRasterPos2f, 5.0f, 0.0f);
	draws.clear();
	C(glDrawPixels, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	check("an invalid raster position draws nothing", draws.empty());
	C(glDrawPixels, -1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	check("a negative width: GL_INVALID_VALUE", C(glGetError) == GL_INVALID_VALUE);

	// glBitmap draws in the raster colour and moves the position
	C(glColor4f, 0.0f, 1.0f, 0.0f, 1.0f);
	C(glRasterPos2f, -1.0f, -1.0f);
	draws.clear();
	C(glBitmap, 8, 1, 0.0f, 0.0f, 10.0f, 0.0f, bytes({0xf0, 0, 0, 0}));
	check("glBitmap: a texture of its bits, in the raster colour", draws.size() == 1 && draws[0].s.tex_op == 1
		&& draws[0].v[0].kg == 1 && draws[0].v[0].kr == 0 && draws[0].s.alpha_func == 4);
	C(glBitmap, 8, 1, 0.0f, 0.0f, 0.0f, 0.0f, bytes({0xf0, 0, 0, 0}));
	check("...then the position has moved by xmove", draws.size() == 2 && draws[1].v[0].x == 10);
	C(glColor4f, 1.0f, 1.0f, 1.0f, 1.0f);

	// glReadPixels: bottom row first, in the format asked for
	const uint32 out = alloc(64);
	C(glReadPixels, 1, 0, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, out);
	check("glReadPixels, GL_RGBA: with no alpha buffer the alpha is 1", ReadMacInt32(out) == 0x102031ff && ReadMacInt32(out + 4) == 0x102032ff);
	C(glReadPixels, 0, 0, 1, 1, GL_RGB, GL_UNSIGNED_BYTE, out + 16);
	check("glReadPixels, GL_RGB", ReadMacInt8(out + 16) == 0x10 && ReadMacInt8(out + 18) == 0x30 && ReadMacInt8(out + 19) == 0);
	C(glReadPixels, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, out);
	check("glReadPixels of floats: a byte times 1/255", ReadMacInt32(out) == 0x3d808081 && ReadMacInt32(out + 12) == 0x3f800000
		&& !noted("glReadPixels of this format or type"));
}

int main(int argc, char **argv)
{
	dumping = argc > 1 && strcmp(argv[1], "dump") == 0;
	guest_memory = (uint8 *)calloc(RAMSize, 1);
	scratch = alloc(256);

	gl::Shared *shared = gl::SharedNew();
	gl::Format format;
	format.double_buffer = true;
	format.depth = 16;
	format.stencil = 8;
	ctx = gl::ContextNew(shared, format);
	check("a context", ctx != NULL && gl::ContextSetSize(ctx, 64, 48));
	int w, h;
	gl::ContextGetSize(ctx, w, h);
	check("its size", w == 64 && h == 48);
	check("it draws to the back", !gl::ContextDrawsToFront(ctx));

	errors_and_queries();
	matrices();
	drawing();
	arrays();
	textures();
	lighting_and_fog();
	attribute_stacks();
	display_lists();
	raster();
	sweep("at the end");
	if (!dumping)			// Fixed since e6de3798: not in the dump, which is compared with that commit's
		normalize_after_array_element();
	if (!dumping)			// Fixed since 8ed54191: likewise
		raster_pos_in_a_list();

	check("a call that does not exist is ignored", gl::ContextCall(ctx, -1, NULL) == 0 && gl::ContextCall(ctx, gl::F_COUNT, NULL) == 0);
	gl::ContextDelete(ctx);
	gl::SharedDelete(shared);
	if (dumping)
		return 0;
	printf("state: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
