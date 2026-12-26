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
struct FakeTarget { int id, w, h; bool stencil; int of; };	// of: the target it is another colour buffer of, or 0
static int next_id = 1;
static int gpu_units = 2;
static int tex_id(void *t) { return t ? ((FakeTexture *)t)->id : 0; }

struct Drawn {
	gpu::State s;
	std::vector<gpu::Vertex> v;
	int target;						// The target's number
	std::vector<gpu::Cover> c;		// DrawCovered's, else none
};
static std::vector<Drawn> draws;
static int clears = 0;
// The numbers of the targets cleared, read (Finish), flushed, waited for
// (Wait; -1 for none), made as another colour buffer, and deleted, in order
static std::vector<int> cleared, finished, flushed, waited, colour_made, deleted;
static FakeTexture *last_texture = NULL;

namespace gpu {

bool Available() { return true; }
const char *DriverName() { return "pretend"; }
int TextureUnits() { return gpu_units; }

void *TargetNew(int w, int h, bool stencil)
{
	FakeTarget *t = new FakeTarget{next_id++, w, h, stencil, 0};
	logf(gpu_log, "TargetNew %d: %dx%d stencil %d", t->id, w, h, stencil);
	return t;
}
bool TargetHasStencil(void *target) { return ((FakeTarget *)target)->stencil; }
void TargetDelete(void *target)
{
	logf(gpu_log, "TargetDelete %d", ((FakeTarget *)target)->id);
	deleted.push_back(((FakeTarget *)target)->id);
	delete (FakeTarget *)target;
}
void *TargetNewColor(void *target)
{
	FakeTarget *of = (FakeTarget *)target;
	FakeTarget *t = new FakeTarget{next_id++, of->w, of->h, of->stencil, of->id};
	logf(gpu_log, "TargetNewColor %d: of %d", t->id, of->id);
	colour_made.push_back(t->id);
	return t;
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
void TextureUpdateFresh(void *texture, int x, int y, int w, int h, const uint32 *argb)
{
	FakeTexture *t = (FakeTexture *)texture;
	logf(gpu_log, "TextureUpdateFresh %d: at %d,%d %dx%d first %08x sum %08x", t->id, x, y, w, h, argb[0], sum(argb, w * h));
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

// 3D textures and the vertices' VertexMore are tested with the software GPU (test_gl12.cpp)
bool Volumes() { return true; }
bool Combiners() { return true; }
void PrepareCombiners() {}
void *TextureNew3D(int, int, int, int) { return NULL; }
void TextureUpdateBox(void *, int, int, int, int, int, int, int, const uint32 *) {}

void Draw(void *target, const State &s, const Vertex *v, int n, const VertexMore *)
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
	d.target = ((FakeTarget *)target)->id;
	draws.push_back(d);
}

void DrawCovered(void *target, const State &s, const Vertex *v, const Cover *c, int n)
{
	logf(gpu_log, "DrawCovered %d: %d vertices, as the Draw that follows, with", ((FakeTarget *)target)->id, n);
	for (int i = 0; i < n; i++)
		logf(gpu_log, "  d %.5g %.5g %.5g %.5g  m %.5g %.5g %.5g %.5g", c[i].d[0], c[i].d[1], c[i].d[2], c[i].d[3],
			c[i].m[0], c[i].m[1], c[i].m[2], c[i].m[3]);
	Draw(target, s, v, n, NULL);
	draws.back().s.cover = true;
	draws.back().c.assign(c, c + n);
}

void Clear(void *target, bool color, bool depth, const float *argb, bool stencil, uint8 stencil_value)
{
	logf(gpu_log, "Clear %d: colour %d depth %d argb %g %g %g %g stencil %d %d", ((FakeTarget *)target)->id, color, depth,
		argb[0], argb[1], argb[2], argb[3], stencil, stencil_value);
	clears++;
	cleared.push_back(((FakeTarget *)target)->id);
}
void Discard(void *) {}
void Flush(void *target)
{
	logf(gpu_log, "Flush %d", ((FakeTarget *)target)->id);
	flushed.push_back(((FakeTarget *)target)->id);
}
void Wait(void *target)
{
	const int id = target ? ((FakeTarget *)target)->id : -1;
	logf(gpu_log, "Wait %d", id);
	waited.push_back(id);
}

// The picture is one colour that says where it came from; another colour
// buffer's has 0x50 for its red byte
bool Finish(void *target, uint32 *pixels)
{
	FakeTarget *t = (FakeTarget *)target;
	logf(gpu_log, "Finish %d", t->id);
	finished.push_back(t->id);
	for (int i = 0; i < t->w * t->h; i++)
		pixels[i] = (t->of ? 0x80502030 : 0x80102030) + (i % t->w);
	return true;
}
// The same, for the part asked for alone
bool FinishRect(void *target, uint32 *pixels, int x, int y, int w, int h)
{
	FakeTarget *t = (FakeTarget *)target;
	logf(gpu_log, "Finish %d", t->id);
	finished.push_back(t->id);
	for (int j = y; j < y + h; j++)
		for (int i = x; i < x + w; i++)
			pixels[j * t->w + i] = (t->of ? 0x80502030 : 0x80102030) + i;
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
	check("GL_DEPTH_BITS: 32 with a depth buffer of any size, as Apple's says (the format asked for 16)", get_int(GL_DEPTH_BITS) == 32);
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
	check("a bad internal format: GL_INVALID_VALUE", C(glGetError) == GL_INVALID_VALUE);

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
	check("glDrawPixels: its image laid over the pixels of the zoomed rectangle", draws.size() == 1 && draws[0].v.size() == 6
		&& draws[0].s.texture == NULL && draws[0].s.image != NULL && draws[0].s.image_mode == gpu::IMAGE_COLOR
		&& draws[0].s.image_rect[0] == 16.46875f && draws[0].s.image_rect[1] == 23.53125f
		&& draws[0].s.image_rect[2] == 0.25f && draws[0].s.image_rect[3] == -1.0f / 3);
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
	check("glBitmap: its bits as a mask over the pixels, in the raster colour", draws.size() == 1 && draws[0].s.texture == NULL
		&& draws[0].s.image != NULL && draws[0].s.image_mode == gpu::IMAGE_MASK && draws[0].v[0].g == 1 && draws[0].v[0].r == 0
		&& draws[0].s.alpha_func == 0 && draws[0].s.image_rect[2] == 1.0f / 1024 && draws[0].s.image_rect[3] == -1.0f / 1024);
	C(glBitmap, 8, 1, 0.0f, 0.0f, 0.0f, 0.0f, bytes({0xf0, 0, 0, 0}));
	check("...then the position has moved by xmove", draws.size() == 2 && draws[1].v[0].x == 10);
	// Small pictures go side by side into one texture: the second is 10 pixels on in the
	// window and 8 texels on in the texture, in the same row
	check("...and its picture is beside the first, in the same texture", draws.size() == 2
		&& draws[1].s.image == draws[0].s.image && draws[1].s.image_rect[0] == draws[0].s.image_rect[0] + 2
		&& draws[1].s.image_rect[1] == draws[0].s.image_rect[1] && draws[1].s.image_rect[2] == 1.0f / 1024);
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

// --- The GPU side of the state: blend equations, logic ops, texture
// environments, the LOD bias, hints, normals, points and lines. What is
// expected is what Apple's OpenGL 1.2.4 answered and drew for the same
// calls (tools/gl/mkglstate.py asks it), where it could be asked. ---

enum {
	GL_FUNC_ADD_EXT = 0x8006, GL_MIN_EXT = 0x8007, GL_MAX_EXT = 0x8008, GL_BLEND_EQUATION_EXT = 0x8009,
	GL_FUNC_SUBTRACT_EXT = 0x800a, GL_FUNC_REVERSE_SUBTRACT_EXT = 0x800b, GL_BLEND_COLOR_EXT = 0x8005,
	GL_CONSTANT_COLOR_EXT = 0x8001, GL_ONE = 1, GL_ZERO = 0, GL_SRC_COLOR = 0x300, GL_DST_COLOR = 0x306,
	GL_COLOR_LOGIC_OP = 0xbf2, GL_LOGIC_OP_MODE = 0xbf0, GL_LOGIC_OP = 0xbf1, GL_CLEAR = 0x1500, GL_COPY = 0x1503,
	GL_XOR = 0x1506, GL_NOR = 0x1508, GL_INVERT = 0x150a, GL_OR_REVERSE = 0x150b, GL_NAND = 0x150e, GL_SET = 0x150f,
	GL_DECAL = 0x2101, GL_MODULATE = 0x2100, GL_ADD = 0x104, GL_COMBINE_EXT = 0x8570, GL_TEXTURE_ENV_COLOR = 0x2201,
	GL_INTENSITY = 0x8049, GL_TEXTURE_FILTER_CONTROL_EXT = 0x8500, GL_TEXTURE_LOD_BIAS_EXT = 0x8501,
	GL_CLAMP_TO_EDGE = 0x812f, GL_CLAMP_TO_BORDER = 0x812d, GL_TEXTURE_PRIORITY = 0x8066,
	GL_TEXTURE_BORDER_COLOR = 0x1004, GL_TEXTURE_MAX_ANISOTROPY_EXT = 0x84fe, GL_TEXTURE_MAX_LOD = 0x813b,
	GL_FOG_HINT = 0xc54, GL_TRANSFORM_HINT_APPLE = 0x85b1, GL_CLIP_VOLUME_CLIPPING_HINT_EXT = 0x80f0,
	GL_DONT_CARE = 0x1100, GL_NICEST = 0x1102, GL_RESCALE_NORMAL_EXT = 0x803a, GL_NORMALIZE = 0xba1,
	GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE = 0x85b0, GL_LIGHT_MODEL_AMBIENT = 0xb53, GL_SPECULAR = 0x1202,
	GL_SHININESS = 0x1601, GL_POINT_SMOOTH = 0xb10, GL_LINE_SMOOTH = 0xb20, GL_POINT_SIZE_RANGE = 0xb12,
	GL_LINE_WIDTH_RANGE = 0xb22, GL_DITHER = 0xbd0, GL_POINT_SIZE = 0xb11, GL_LINE_WIDTH = 0xb21, GL_TEXTURE_WRAP_T = 0x2803
};

// The bounds of what the last draw covered, in the target's pixels
static void bounds(const Drawn &d, float &x0, float &y0, float &x1, float &y1)
{
	x0 = y0 = 1e9f;
	x1 = y1 = -1e9f;
	for (size_t i = 0; i < d.v.size(); i++) {
		if (d.v[i].x < x0) x0 = d.v[i].x;
		if (d.v[i].x > x1) x1 = d.v[i].x;
		if (d.v[i].y < y0) y0 = d.v[i].y;
		if (d.v[i].y > y1) y1 = d.v[i].y;
	}
}

// A 2 by 2 texture of one colour with this internal format, bound
static void plain_texture(uint32 name, uint32 internal)
{
	const uint32 px = bytes({102, 153, 204, 128, 102, 153, 204, 128, 102, 153, 204, 128, 102, 153, 204, 128});
	C(glBindTexture, GL_TEXTURE_2D, name);
	C(glTexImage2D, GL_TEXTURE_2D, 0, internal, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
}

static const Drawn *one_triangle()
{
	draws.clear();
	triangle();
	return draws.size() == 1 ? &draws[0] : NULL;
}

static void blending_and_logic_ops()
{
	C(glGetError);
	check("the blend equation starts as GL_FUNC_ADD_EXT", get_int(GL_BLEND_EQUATION_EXT) == GL_FUNC_ADD_EXT);
	C(glEnable, GL_BLEND);
	C(glBlendFunc, GL_ONE, GL_ONE);
	static const struct { uint32 e; int op; } equations[] = {
		{GL_FUNC_SUBTRACT_EXT, gpu::BO_SUBTRACT}, {GL_FUNC_REVERSE_SUBTRACT_EXT, gpu::BO_REVERSE_SUBTRACT},
		{GL_MIN_EXT, gpu::BO_MIN}, {GL_MAX_EXT, gpu::BO_MAX}, {GL_FUNC_ADD_EXT, gpu::BO_ADD}
	};
	for (size_t i = 0; i < 5; i++) {
		C(glBlendEquationEXT, equations[i].e);
		const Drawn *d = one_triangle();
		check("glBlendEquationEXT: kept, and drawn with", get_int(GL_BLEND_EQUATION_EXT) == (int)equations[i].e
			&& d && d->s.blend_op == equations[i].op && d->s.src_factor == gpu::BF_ONE && d->s.dst_factor == gpu::BF_ONE);
	}
	// EXT_blend_logic_op: with that equation, blending is glLogicOp's
	// operation (Apple's refused the equation with GL_INVALID_ENUM)
	C(glBlendEquationEXT, GL_LOGIC_OP);
	C(glLogicOp, GL_XOR);
	const Drawn *d = one_triangle();
	check("glBlendEquationEXT(GL_LOGIC_OP): blending is the logic op", C(glGetError) == 0
		&& get_int(GL_BLEND_EQUATION_EXT) == GL_LOGIC_OP && d && d->s.logic_op == GL_XOR - GL_CLEAR + 1
		&& d->s.src_factor == gpu::BF_ONE && d->s.dst_factor == gpu::BF_ZERO && d->s.blend_op == gpu::BO_ADD);
	C(glLogicOp, GL_COPY);
	C(glDisable, GL_BLEND);
	d = one_triangle();
	check("...and with GL_BLEND off it is not", d && d->s.logic_op == 0);
	check("with GL_BLEND off the equation is not used", d && d->s.blend_op == gpu::BO_ADD && d->s.dst_factor == gpu::BF_ZERO);
	C(glBlendEquationEXT, GL_FUNC_ADD_EXT);

	C(glBlendColorEXT, 0.125f, 2.0f, -1.0f, 0.5f);
	check("glBlendColorEXT: kept, clamped", get_f(GL_BLEND_COLOR_EXT, 0) == 0.125f && get_f(GL_BLEND_COLOR_EXT, 1) == 1
		&& get_f(GL_BLEND_COLOR_EXT, 2) == 0 && get_f(GL_BLEND_COLOR_EXT, 3) == 0.5f);
	// The constant factors and each side's factors on the other side are
	// taken now (test_spec_core.cpp has them)
	C(glBlendFunc, GL_DST_COLOR, GL_SRC_COLOR);
	check("glBlendFunc(GL_DST_COLOR, GL_SRC_COLOR)", C(glGetError) == 0 && get_int(GL_BLEND_DST) == GL_SRC_COLOR);

	// Logic ops (OpenGL 1.2.1, 4.1.9): bit by bit on the target's numbers. Those that
	// need neither the fragment's bits nor the target's are a blend; the rest are the
	// GPU's logic op (State::logic_op, 1 for GL_CLEAR to 16 for GL_SET), with no blending.
	check("the logic op starts as GL_COPY", get_int(GL_LOGIC_OP_MODE) == GL_COPY && get_int(GL_COLOR_LOGIC_OP) == 0);
	C(glEnable, GL_BLEND);
	C(glEnable, GL_COLOR_LOGIC_OP);
	using namespace gpu;
	static const struct { uint32 op; int mode, src, dst; } ops[] = {
		{GL_CLEAR, SRC_DRAWN, BF_ZERO, BF_ZERO}, {GL_COPY, SRC_DRAWN, BF_ONE, BF_ZERO},
		{GL_INVERT, SRC_ONE, BF_ONE_MINUS_DST_COLOR, BF_ZERO}, {GL_SET, SRC_ONE, BF_ONE, BF_ZERO},
		{0x1505 /* GL_NOOP */, SRC_DRAWN, BF_ZERO, BF_ONE}
	};
	for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
		C(glLogicOp, ops[i].op);
		d = one_triangle();
		check("a logic op that is a blend, in place of the blending that is on", get_int(GL_LOGIC_OP_MODE) == (int)ops[i].op && d
			&& d->s.src_mode == ops[i].mode && d->s.src_factor == ops[i].src && d->s.dst_factor == ops[i].dst && d->s.logic_op == 0);
	}
	static const uint32 bitwise[] = {0x1501, 0x1502, 0x1504, GL_XOR, 0x1507, GL_NOR, 0x1509, GL_OR_REVERSE, 0x150c, 0x150d, GL_NAND};
	for (size_t i = 0; i < sizeof(bitwise) / sizeof(bitwise[0]); i++) {
		C(glLogicOp, bitwise[i]);
		draws.clear();
		triangle();
		check("a logic op on the bits: the GPU's, in one pass, unblended", draws.size() == 1
			&& draws[0].s.logic_op == bitwise[i] - GL_CLEAR + 1 && draws[0].s.src_mode == SRC_DRAWN
			&& draws[0].s.src_factor == BF_ONE && draws[0].s.dst_factor == BF_ZERO && draws[0].s.blend_op == BO_ADD);
	}
	C(glDisable, GL_COLOR_LOGIC_OP);
	d = one_triangle();
	check("GL_COLOR_LOGIC_OP off: no logic op reaches the GPU", d && d->s.logic_op == 0);
	C(glEnable, GL_COLOR_LOGIC_OP);
	C(glLogicOp, 0x1510);
	check("a logic op there is not: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM && get_int(GL_LOGIC_OP_MODE) == GL_NAND);
	C(glLogicOp, GL_COPY);
	C(glDisable, GL_COLOR_LOGIC_OP);
	C(glDisable, GL_BLEND);
	C(glBlendFunc, GL_ONE, GL_ZERO);
	check("GL_DITHER is on at the start", get_int(GL_DITHER) == 1 && C(glIsEnabled, GL_DITHER) == 1);
}

static void environments()
{
	C(glGetError);
	C(glEnable, GL_TEXTURE_2D);
	const uint32 colour = floats({0.25f, 0.5f, 2.0f, -1.0f});
	C(glTexEnvfv, GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, colour);
	C(glGetTexEnvfv, GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, scratch);
	check("the environment colour: kept, clamped, given back", get_float(scratch) == 0.25f && get_float(scratch + 4) == 0.5f
		&& get_float(scratch + 8) == 1 && get_float(scratch + 12) == 0);

	// The combiner's values are kept (EXT_texture_env_combine; Apple's
	// 1.2.4 took them and kept none): test_texenv.cpp has all of them
	C(glTexEnvi, GL_TEXTURE_ENV, 0x8571, GL_MODULATE);		// GL_COMBINE_RGB_EXT
	C(glTexEnvi, GL_TEXTURE_ENV, 0x8573, 2);				// GL_RGB_SCALE_EXT
	C(glTexEnvi, GL_TEXTURE_ENV, 0x8580, 0x1702);			// GL_SOURCE0_RGB_EXT, GL_TEXTURE
	check("the combine parameters: no error", C(glGetError) == 0);
	C(glTexEnvi, GL_TEXTURE_ENV, 0x8570, GL_MODULATE);
	check("another parameter: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM);
	// As Apple's 1.2.4 answers (mkglstate.py, suite answers):
	// glPrioritizeTextures leaves a bound texture's priority and sets another's
	C(glBindTexture, GL_TEXTURE_2D, 88);
	C(glBindTexture, GL_TEXTURE_2D, 89);
	WriteMacInt32(scratch, 88); WriteMacInt32(scratch + 4, 89);
	C(glPrioritizeTextures, 2, scratch, floats({0.25f, 0.5f}));
	C(glGetTexParameterfv, GL_TEXTURE_2D, 0x8066, scratch + 16);
	const float bound_priority = get_float(scratch + 16);
	C(glBindTexture, GL_TEXTURE_2D, 88);
	C(glGetTexParameterfv, GL_TEXTURE_2D, 0x8066, scratch + 16);
	check("glPrioritizeTextures: the bound texture's, and the other's", bound_priority == 0.5f && get_float(scratch + 16) == 0.25f
		&& C(glGetError) == 0);
	C(glBindTexture, GL_TEXTURE_2D, 0);

	plain_texture(90, GL_RGB);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_BLEND);
	const Drawn *d = one_triangle();
	check("GL_BLEND: towards the environment colour by the texture's", d && d->s.tex_op == gpu::TEXOP_BLEND
		&& d->s.env_color[0] == 0.25f && d->s.env_color[2] == 1 && d->v[0].kr == 1 && d->v[0].sr == 0);
	plain_texture(91, GL_INTENSITY);
	d = one_triangle();
	check("...and alpha too, for an intensity texture", d && d->s.tex_op == (gpu::TEXOP_BLEND | gpu::TEXOP_ALPHA_BLEND));
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_ADD);
	d = one_triangle();
	check("GL_ADD on an intensity texture adds alpha too", d && d->s.tex_op == (3 | gpu::TEXOP_ALPHA_ADD));
	plain_texture(92, GL_ALPHA);
	d = one_triangle();
	check("GL_ADD on an alpha texture: the colour stays, alpha is multiplied", d && d->s.tex_op == 1 && d->v[0].kr == d->v[0].r);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_BLEND);
	d = one_triangle();
	check("GL_BLEND on an alpha texture: the same", d && d->s.tex_op == 1);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL);
	d = one_triangle();
	check("GL_DECAL on a texture without colour of its own leaves the fragment", d && d->s.texture == NULL);
	plain_texture(93, GL_RGBA);
	d = one_triangle();
	check("GL_DECAL on an RGBA texture", d && d->s.texture && d->s.tex_op == gpu::TEXOP_DECAL);
	// GL_COMBINE_EXT: the unit is drawn as a combiner (gpu::Combine), here
	// the one a new context has, with the colour's scale of 2 from above
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_EXT);
	C(glGetTexEnviv, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, scratch);
	d = one_triangle();
	{
		using namespace gpu;
		const unsigned texture = combine_arg(CS_TEXTURE, CO_COLOR), previous = combine_arg(CS_PREVIOUS, CO_COLOR);
		const uint16 modulate = combine_rgb(CF_MODULATE, texture, previous, combine_arg(CS_CONSTANT, CO_ALPHA));
		const uint16 modulate_alpha = combine_alpha(CF_MODULATE, CS_TEXTURE, CS_PREVIOUS, CS_CONSTANT);
		check("GL_COMBINE_EXT is drawn as a combiner", C(glGetError) == 0 && ReadMacInt32(scratch) == GL_COMBINE_EXT && d
			&& d->s.tex_op == TEXOP_COMBINE && d->s.combine.rgb == modulate && d->s.combine.alpha == modulate_alpha
			&& d->s.combine.rgb_scale == 2 && d->s.combine.alpha_scale == 1 && d->s.env1 == 0);
		check("...whose vertices bring the colour as it is, and no scale or highlight", d && d->v[0].kr == 1 && d->v[0].sr == 0);
		C(glTexEnvi, GL_TEXTURE_ENV, 0x8573, 1);
		// An alpha texture has no colour to give a combiner (table 3.23)
		plain_texture(92, GL_ALPHA);
		d = one_triangle();
		check("an alpha texture is black as a combiner's source", d && d->s.combine.rgb == (modulate | COMBINE_NO_COLOR));
		plain_texture(93, GL_RGBA);
		// The dot products: the EXT's are not scaled, the ARB's are
		C(glTexEnvi, GL_TEXTURE_ENV, 0x8573, 4);
		C(glTexEnvi, GL_TEXTURE_ENV, 0x8571, 0x8740);		// GL_DOT3_RGB_EXT
		d = one_triangle();
		check("GL_DOT3_RGB_EXT is not scaled", d && (d->s.combine.rgb & 7) == CF_DOT3_RGB && d->s.combine.rgb_scale == 1);
		C(glTexEnvi, GL_TEXTURE_ENV, 0x8571, 0x86af);		// GL_DOT3_RGBA_ARB
		d = one_triangle();
		check("GL_DOT3_RGBA_ARB is", d && (d->s.combine.rgb & 7) == CF_DOT3_RGBA && d->s.combine.rgb_scale == 4);
		C(glTexEnvi, GL_TEXTURE_ENV, 0x8571, GL_MODULATE);
		C(glTexEnvi, GL_TEXTURE_ENV, 0x8573, 1);
		// Unit 1 with an older environment beside a combiner is one too
		C(glActiveTextureARB, GL_TEXTURE1_ARB);
		C(glEnable, GL_TEXTURE_2D);
		plain_texture(94, GL_RGBA);
		C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL);
		d = one_triangle();
		check("an older environment beside a combiner is drawn as one", d && d->s.tex_op == TEXOP_COMBINE && d->s.env1 == ENV1_COMBINE
			&& d->s.combine1.rgb == combine_rgb(CF_INTERPOLATE, texture, previous, combine_arg(CS_TEXTURE, CO_ALPHA))
			&& d->s.combine1.alpha == combine_alpha(CF_REPLACE, CS_PREVIOUS));
		// Two older environments are drawn as ever, unless fog is on, which
		// comes after both
		C(glActiveTextureARB, GL_TEXTURE0_ARB);
		C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		d = one_triangle();
		check("two older environments are not combiners", d && d->s.tex_op == TEXOP_MODULATE && d->s.env1 == ENV1_DECAL
			&& d->v[0].kr == d->v[0].r);
		C(glEnable, GL_FOG);
		d = one_triangle();
		check("...but with fog they are, and the fog comes after both", d && d->s.tex_op == (TEXOP_COMBINE | 3)
			&& d->s.env1 == ENV1_COMBINE && d->s.combine.rgb == combine_rgb(CF_MODULATE, previous, texture));
		C(glActiveTextureARB, GL_TEXTURE1_ARB);
		C(glDisable, GL_TEXTURE_2D);
		C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		C(glActiveTextureARB, GL_TEXTURE0_ARB);
		d = one_triangle();
		check("one older environment with fog is not", d && d->s.tex_op == 3 && d->s.env1 == 0);
		C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_ADD);
		d = one_triangle();
		check("...unless it is GL_ADD, whose sum is clamped before the fog", d && d->s.tex_op == (TEXOP_COMBINE | 3)
			&& d->s.combine.rgb == combine_rgb(CF_ADD, previous, texture));
		C(glDisable, GL_FOG);
		C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_EXT);
		// ARB_texture_env_crossbar: unit 0's combiner takes unit 1's texture
		C(glTexEnvi, GL_TEXTURE_ENV, 0x8580, GL_TEXTURE1_ARB);		// GL_SOURCE0_RGB
		d = one_triangle();
		check("a combiner that takes the texture of a unit that is off blends nothing", C(glGetError) == 0 && d && d->s.texture == NULL
			&& !(d->s.tex_op & TEXOP_COMBINE) && d->s.env1 == 0);
		C(glActiveTextureARB, GL_TEXTURE1_ARB);
		C(glEnable, GL_TEXTURE_2D);
		d = one_triangle();
		check("...and with that unit on, takes its texel", d && d->s.texture && d->s.texture1 && d->s.tex_op == TEXOP_COMBINE
			&& d->s.combine.rgb == (modulate | COMBINE_OTHER_RGB) && d->s.combine.alpha == modulate_alpha
			&& d->s.env1 == ENV1_COMBINE && d->s.combine1.rgb == combine_rgb(CF_MODULATE, previous, texture));
		plain_texture(92, GL_ALPHA);
		d = one_triangle();
		check("...which is black from an alpha texture", d && d->s.combine.rgb == (modulate | COMBINE_OTHER_RGB | COMBINE_OTHER_NO_COLOR)
			&& d->s.combine1.rgb == combine_rgb(CF_REPLACE, previous));
		// A unit that draws nothing itself still has its texture for the other
		C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL);
		d = one_triangle();
		check("...and comes from a unit that itself only hands on what it gets", d && d->s.texture1 && d->s.env1 == ENV1_COMBINE
			&& d->s.combine.rgb == (modulate | COMBINE_OTHER_RGB | COMBINE_OTHER_NO_COLOR)
			&& d->s.combine1.rgb == combine_rgb(CF_REPLACE, previous) && d->s.combine1.alpha == combine_alpha(CF_REPLACE, CS_PREVIOUS));
		// The third argument is not one GL_MODULATE takes
		C(glActiveTextureARB, GL_TEXTURE0_ARB);
		C(glTexEnvi, GL_TEXTURE_ENV, 0x8580, GL_TEXTURE);
		C(glTexEnvi, GL_TEXTURE_ENV, 0x858a, GL_TEXTURE1_ARB);		// GL_SOURCE2_ALPHA
		d = one_triangle();
		check("named in an argument the function does not take, the other unit is left alone", d && d->s.texture
			&& d->s.texture1 == NULL && d->s.env1 == 0 && d->s.tex_op == TEXOP_COMBINE);
		C(glTexEnvi, GL_TEXTURE_ENV, 0x858a, 0x8576);				// GL_CONSTANT_EXT
		C(glTexEnvi, GL_TEXTURE_ENV, 0x8580, 0x84c2);				// GL_TEXTURE2_ARB
		check("the texture of a unit there is not: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM);
		C(glActiveTextureARB, GL_TEXTURE1_ARB);
		C(glDisable, GL_TEXTURE_2D);
		C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		plain_texture(94, GL_RGBA);
		C(glActiveTextureARB, GL_TEXTURE0_ARB);
		C(glGetTexEnviv, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, scratch);
	}
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, 0x0bad);
	C(glGetTexEnviv, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, scratch);
	check("an environment there is not: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM && ReadMacInt32(scratch) == GL_COMBINE_EXT);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	// The LOD bias of GL_EXT_texture_lod_bias, a number of any size
	C(glTexEnvf, GL_TEXTURE_FILTER_CONTROL_EXT, GL_TEXTURE_LOD_BIAS_EXT, 1.5f);
	C(glGetTexEnvfv, GL_TEXTURE_FILTER_CONTROL_EXT, GL_TEXTURE_LOD_BIAS_EXT, scratch);
	d = one_triangle();
	check("the LOD bias: kept, given back, drawn with", C(glGetError) == 0 && get_float(scratch) == 1.5f && d && d->s.lod_bias == 1.5f);
	C(glTexEnvf, GL_TEXTURE_FILTER_CONTROL_EXT, GL_TEXTURE_LOD_BIAS_EXT, -100.0f);
	C(glGetTexEnvfv, GL_TEXTURE_FILTER_CONTROL_EXT, GL_TEXTURE_LOD_BIAS_EXT, scratch);
	check("...not limited", get_float(scratch) == -100.0f);
	C(glTexEnvf, GL_TEXTURE_FILTER_CONTROL_EXT, GL_TEXTURE_LOD_BIAS_EXT, 0.0f);
	C(glTexEnvi, GL_TEXTURE_FILTER_CONTROL_EXT, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	check("a parameter of the wrong target: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM);

	// Unit 1's environments, by what its texture has
	if (gpu_units >= 2) {
		C(glActiveTextureARB, GL_TEXTURE1_ARB);
		C(glEnable, GL_TEXTURE_2D);
		C(glTexEnvfv, GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, colour);
		static const struct { uint32 internal, mode; int env1; const char *what; } cases[] = {
			{GL_RGB, GL_REPLACE, gpu::ENV1_REPLACE_RGB, "GL_REPLACE with an RGB texture keeps alpha"},
			{GL_RGBA, GL_REPLACE, gpu::ENV1_REPLACE, "GL_REPLACE with an RGBA texture"},
			{GL_ALPHA, GL_REPLACE, gpu::ENV1_REPLACE_ALPHA, "GL_REPLACE with an alpha texture keeps the colour"},
			{GL_RGB, GL_BLEND, gpu::ENV1_BLEND, "GL_BLEND"},
			{GL_INTENSITY, GL_BLEND, gpu::ENV1_BLEND_ALL, "GL_BLEND with an intensity texture"},
			{GL_ALPHA, GL_BLEND, gpu::ENV1_MODULATE, "GL_BLEND with an alpha texture"},
			{GL_INTENSITY, GL_ADD, gpu::ENV1_ADD_ALL, "GL_ADD with an intensity texture"},
			{GL_LUMINANCE, GL_ADD, gpu::ENV1_ADD, "GL_ADD"},
			{GL_RGBA, GL_DECAL, gpu::ENV1_DECAL, "GL_DECAL"},
			{GL_LUMINANCE, GL_DECAL, gpu::ENV1_NONE, "GL_DECAL with a luminance texture leaves the fragment"},
			{GL_RGBA, GL_MODULATE, gpu::ENV1_MODULATE, "GL_MODULATE"}
		};
		for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
			plain_texture(100 + (uint32)i, cases[i].internal);
			C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, cases[i].mode);
			d = one_triangle();
			char what[100];
			snprintf(what, sizeof(what), "unit 1: %s", cases[i].what);
			check(what, d && d->s.env1 == cases[i].env1 && (cases[i].env1 != gpu::ENV1_BLEND || d->s.env_color1[0] == 0.25f));
		}
		C(glDisable, GL_TEXTURE_2D);
		C(glActiveTextureARB, GL_TEXTURE0_ARB);
	}

	// Texture parameters as Apple's takes them
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
	C(glGetTexParameteriv, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, scratch);
	check("GL_CLAMP_TO_BORDER: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM && ReadMacInt32(scratch) == GL_CLAMP_TO_EDGE);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, 0x2700);
	check("a mipmap filter for magnifying: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM);
	// OpenGL 1.2's, which Apple's refuses with GL_INVALID_ENUM (test_gl12.cpp has the rest)
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAX_LOD, 2);
	check("GL_TEXTURE_MAX_LOD is taken", C(glGetError) == 0);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAX_LOD, 1000);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 2);
	check("GL_TEXTURE_MAX_ANISOTROPY_EXT is taken", C(glGetError) == 0);
	C(glTexParameterf, GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, 3.0f);
	C(glGetTexParameterfv, GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, scratch);
	check("the priority is clamped", get_float(scratch) == 1);
	C(glTexParameterfv, GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, colour);
	C(glGetTexParameterfv, GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, scratch);
	check("the border colour: kept, clamped, given back", C(glGetError) == 0 && get_float(scratch) == 0.25f
		&& get_float(scratch + 8) == 1 && get_float(scratch + 12) == 0);
	C(glDisable, GL_TEXTURE_2D);
	C(glBindTexture, GL_TEXTURE_2D, 0);
}

static void hints_and_normals()
{
	C(glGetError);
	check("hints start as GL_DONT_CARE", get_int(GL_FOG_HINT) == GL_DONT_CARE && get_int(GL_TRANSFORM_HINT_APPLE) == GL_DONT_CARE);
	C(glHint, GL_FOG_HINT, GL_NICEST);
	C(glHint, GL_TRANSFORM_HINT_APPLE, GL_NICEST);
	C(glHint, GL_CLIP_VOLUME_CLIPPING_HINT_EXT, GL_NICEST);
	check("glHint: kept, Apple's two as well", C(glGetError) == 0 && get_int(GL_FOG_HINT) == GL_NICEST
		&& get_int(GL_TRANSFORM_HINT_APPLE) == GL_NICEST && get_int(GL_CLIP_VOLUME_CLIPPING_HINT_EXT) == GL_NICEST);
	C(glHint, 0x0bad, GL_NICEST);
	check("a hint there is not: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM);
	C(glHint, GL_FOG_HINT, 0x0bad);
	check("a hint mode there is not: GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM && get_int(GL_FOG_HINT) == GL_NICEST);

	// A light along z on a normal along z: 0.2 * 0.2 ambient and 0.8 diffuse
	C(glPushAttrib, 0xfffff);
	C(glMatrixMode, GL_MODELVIEW);
	C(glPushMatrix);
	C(glLoadIdentity);
	C(glEnable, GL_LIGHTING);
	C(glEnable, GL_LIGHT0);
	C(glLightfv, GL_LIGHT0, GL_POSITION, floats({0, 0, 1, 0}));
	// Materials and lights as a new context has them, whatever the tests before left
	C(glDisable, 0xb57);		// GL_COLOR_MATERIAL
	C(glLightfv, GL_LIGHT0, GL_AMBIENT, floats({0, 0, 0, 1}));
	C(glLightfv, GL_LIGHT0, GL_DIFFUSE, floats({1, 1, 1, 1}));
	C(glLightfv, GL_LIGHT0, GL_SPECULAR, floats({0, 0, 0, 1}));
	C(glLightModelfv, GL_LIGHT_MODEL_AMBIENT, floats({0.2f, 0.2f, 0.2f, 1}));
	C(glMaterialfv, GL_FRONT_AND_BACK, GL_AMBIENT, floats({0.2f, 0.2f, 0.2f, 1}));
	C(glMaterialfv, GL_FRONT_AND_BACK, GL_DIFFUSE, floats({0.8f, 0.8f, 0.8f, 1}));
	C(glMaterialfv, GL_FRONT_AND_BACK, 0x1600, floats({0, 0, 0, 1}));		// GL_EMISSION
	C(glNormal3f, 0.0f, 0.0f, 1.0f);
	C(glScalef, 2.0f, 2.0f, 2.0f);
	const Drawn *d = one_triangle();
	check("under glScalef(2) a normal is half as long", d && near(d->v[0].r, 0.04 + 0.4));
	C(glEnable, GL_RESCALE_NORMAL_EXT);
	d = one_triangle();
	check("GL_RESCALE_NORMAL_EXT makes it whole", C(glIsEnabled, GL_RESCALE_NORMAL_EXT) == 1 && d && near(d->v[0].r, 0.84));
	C(glLoadIdentity);
	C(glScalef, 1.0f, 1.0f, 4.0f);
	d = one_triangle();
	check("...by the matrix, not the normal: glScalef(1, 1, 4)", d && near(d->v[0].r, 0.84));
	C(glLoadIdentity);
	C(glScalef, 4.0f, 1.0f, 1.0f);
	C(glNormal3f, 0.6f, 0.0f, 0.8f);
	d = one_triangle();
	// The normal becomes (0.15, 0, 0.8); the factor is one (the third row of the inverse)
	check("...which is not GL_NORMALIZE: glScalef(4, 1, 1)", d && near(d->v[0].r, 0.04 + 0.8 * 0.8));
	C(glDisable, GL_RESCALE_NORMAL_EXT);
	C(glLoadIdentity);
	C(glNormal3f, 0.0f, 0.0f, 1.0f);

	// The highlight alone, the light 36.87 degrees off the normal
	C(glLightfv, GL_LIGHT0, GL_POSITION, floats({0.6f, 0, 0.8f, 0}));
	C(glLightfv, GL_LIGHT0, GL_SPECULAR, floats({1, 1, 1, 1}));
	C(glLightModelfv, GL_LIGHT_MODEL_AMBIENT, floats({0, 0, 0, 1}));
	C(glMaterialfv, GL_FRONT_AND_BACK, GL_DIFFUSE, floats({0, 0, 0, 1}));
	C(glMaterialfv, GL_FRONT_AND_BACK, GL_AMBIENT, floats({0, 0, 0, 1}));
	C(glMaterialfv, GL_FRONT_AND_BACK, GL_SPECULAR, floats({1, 1, 1, 1}));
	C(glMaterialf, GL_FRONT_AND_BACK, GL_SHININESS, 4.0f);
	d = one_triangle();
	check("the highlight by the half vector", get_int(GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE) == 0 && d && near(d->v[0].r, 0.81, 1e-3));
	C(glLightModeli, GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE, 1);
	d = one_triangle();
	check("GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE: by the light's reflection", C(glGetError) == 0
		&& get_int(GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE) == 1 && d && near(d->v[0].r, 0.4096, 1e-3));
	C(glLightModeli, GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE, 0);
	C(glPopMatrix);
	C(glPopAttrib);
}

static void points_and_lines()
{
	C(glGetError);
	C(glPushAttrib, 0xfffff);
	C(glViewport, 0, 0, 64, 48);
	C(glMatrixMode, GL_PROJECTION);
	C(glPushMatrix);
	C(glLoadIdentity);
	C(glOrtho, 0.0, 64.0, 0.0, 48.0, -1.0, 1.0);
	C(glMatrixMode, GL_MODELVIEW);
	C(glPushMatrix);
	C(glLoadIdentity);
	float x0, y0, x1, y1;
	static const struct { float size, x, y; int x0, x1; const char *what; } points[] = {
		{3, 20.5f, 10.5f, 19, 22, "a point of 3 at a pixel's centre"}, {3, 20, 10, 19, 22, "...and at its corner: the same pixels"},
		{2.5f, 20.5f, 10.5f, 19, 22, "2.5 is 3"}, {2.4f, 20.5f, 10.5f, 20, 22, "2.4 is 2, up and right of the centre"},
		{0.2f, 20.5f, 10.5f, 20, 21, "0.2 is 1"}, {60, 20.5f, 10.5f, -4, 46, "60 is 50, the greatest of GL_POINT_SIZE_RANGE (OpenGL 1.2.1, 3.3)"}
	};
	for (size_t i = 0; i < sizeof(points) / sizeof(points[0]); i++) {
		C(glPointSize, points[i].size);
		draws.clear();
		C(glBegin, GL_POINTS);
		C(glVertex2f, points[i].x, points[i].y);
		C(glEnd);
		bool ok = draws.size() == 1 && draws[0].v.size() == 6;
		if (ok) {
			bounds(draws[0], x0, y0, x1, y1);
			// Rows count down from the top of the 48: the same offsets from row 10
			const int n = points[i].x1 - points[i].x0;
			ok = x0 == points[i].x0 && x1 == points[i].x1 && y1 - y0 == n && y1 == 48 - (10 + points[i].x0 - 20);
		}
		check(points[i].what, ok);
	}
	C(glPointSize, 0.0f);
	check("glPointSize(0): GL_INVALID_VALUE", C(glGetError) == GL_INVALID_VALUE && get_f(GL_POINT_SIZE) == 60);
	check("GL_POINT_SIZE_RANGE as Apple's gives it", get_f(GL_POINT_SIZE_RANGE, 0) == 0 && get_f(GL_POINT_SIZE_RANGE, 1) == 50);
	C(glPointSize, 8.0f);
	C(glEnable, GL_POINT_SMOOTH);
	draws.clear();
	C(glBegin, GL_POINTS);
	C(glVertex2f, 20.0f, 10.0f);
	C(glEnd);
	bool ok = draws.size() == 1 && draws[0].s.cover && draws[0].v.size() == 6 && draws[0].c.size() == 6;
	if (ok) {
		// The disc of radius 4 is the GPU's to cut out: two triangles a pixel
		// wider all round, each vertex with its place from the centre and the radius
		bounds(draws[0], x0, y0, x1, y1);
		ok = near(x0, 15) && near(x1, 25) && near(y0, 33) && near(y1, 43);
		for (size_t i = 0; i < 6 && ok; i++) {
			const gpu::Vertex &v = draws[0].v[i];
			const gpu::Cover &c = draws[0].c[i];
			ok = c.m[0] == gpu::COVER_DISC && c.d[2] == 4 && near(c.d[0], v.x - 20) && near(c.d[1], v.y - 38) && v.a == 1;
		}
	}
	check("a smooth point: a disc of its size, drawn by coverage", ok);
	C(glPointSize, 60.0f);
	draws.clear();
	C(glBegin, GL_POINTS);
	C(glVertex2f, 20.0f, 10.0f);
	C(glEnd);
	check("a smooth point of 60 is one of 50", draws.size() == 1 && draws[0].c.size() == 6 && draws[0].c[0].d[2] == 25);
	C(glDisable, GL_POINT_SMOOTH);
	C(glPointSize, 1.0f);

	static const struct { float width, y; int y0, y1; const char *what; } lines[] = {
		{1, 10.5f, 10, 11, "a line of 1 through pixel centres"}, {1, 10, 10, 11, "...and along their edge: the row above"},
		{2, 10.5f, 10, 12, "2: its row and the one above"}, {3, 10.5f, 9, 12, "3: one more below"},
		{4, 10.5f, 9, 13, "4: one below, two above"}, {2.5f, 10.5f, 9, 12, "2.5 is 3"}, {20, 10.5f, 6, 16, "20 is 10, the greatest of GL_LINE_WIDTH_RANGE (3.4.2)"},
		{2, 10.2f, 9, 11, "2, the line in its row's lower half: that row and the one below"},
		{4, 10.9f, 9, 13, "4, the line in its row's upper half: two rows either side"}
	};
	for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
		C(glLineWidth, lines[i].width);
		draws.clear();
		C(glBegin, GL_LINES);
		C(glVertex2f, 5.0f, lines[i].y);
		C(glVertex2f, 30.0f, lines[i].y);
		C(glEnd);
		bool ok = draws.size() == 1 && draws[0].v.size() == 6;
		if (ok) {
			bounds(draws[0], x0, y0, x1, y1);
			// The rows whose centres are inside, counted up from the bottom
			const int r0 = (int)ceil(48 - y1 - 0.5), r1 = (int)ceil(48 - y0 - 0.5);
			ok = x0 == 5 && x1 == 30 && r0 == lines[i].y0 && r1 == lines[i].y1;
		}
		check(lines[i].what, ok);
	}
	C(glLineWidth, 2.0f);
	draws.clear();
	C(glBegin, GL_LINES);
	C(glVertex2f, 20.5f, 5.0f);
	C(glVertex2f, 22.5f, 30.0f);
	C(glEnd);
	ok = draws.size() == 1;
	if (ok) {
		bounds(draws[0], x0, y0, x1, y1);
		ok = near(x0, 19.5 + 1.0 / 64) && near(x1, 23.5 + 1.0 / 64) && y0 == 18 && y1 == 43;
	}
	check("a steep line is as wide in x, half either side of it", ok);
	C(glLineWidth, 0.0f);
	check("glLineWidth(0): GL_INVALID_VALUE", C(glGetError) == GL_INVALID_VALUE && get_f(GL_LINE_WIDTH) == 2);
	check("GL_LINE_WIDTH_RANGE as Apple's gives it", get_f(GL_LINE_WIDTH_RANGE, 1) == 10);
	C(glLineWidth, 4.0f);
	C(glEnable, GL_LINE_SMOOTH);
	draws.clear();
	C(glBegin, GL_LINES);
	C(glVertex2f, 5.0f, 10.0f);
	C(glVertex2f, 30.0f, 10.0f);
	C(glEnd);
	ok = draws.size() == 1 && draws[0].s.cover && draws[0].v.size() == 6 && draws[0].c.size() == 6;
	if (ok) {
		// The rectangle 4 wide round the line, a pixel more all round, each
		// vertex with its distances inside the two sides and the two ends
		bounds(draws[0], x0, y0, x1, y1);
		ok = near(y0, 38 - 3) && near(y1, 38 + 3) && near(x0, 4) && near(x1, 31);
		for (size_t i = 0; i < 6 && ok; i++) {
			const gpu::Vertex &v = draws[0].v[i];
			const gpu::Cover &c = draws[0].c[i];
			ok = near(c.d[0] + c.d[1], 4) && near(fabs(c.d[0] - c.d[1]), 6) && near(c.d[2], v.x - 5) && near(c.d[3], 30 - v.x)
				&& near(c.m[0], 1.5708, 1e-3) && near(c.m[1], 4.7124, 1e-3) && c.m[2] == 0 && near(c.m[3], 3.1416, 1e-3);
		}
	}
	check("a smooth line: the rectangle of its width, drawn by coverage", ok);
	C(glLineWidth, 20.0f);
	draws.clear();
	C(glBegin, GL_LINES);
	C(glVertex2f, 5.0f, 10.0f);
	C(glVertex2f, 30.0f, 10.0f);
	C(glEnd);
	check("a smooth line of 20 is one of 10", draws.size() == 1 && draws[0].c.size() == 6 && near(draws[0].c[0].d[0] + draws[0].c[0].d[1], 10));
	C(glLineWidth, 1.0f);
	// A smooth stippled line: the pattern counts along its length, not its longer side (3.4.2)
	C(glEnable, 0x0b24);				// GL_LINE_STIPPLE
	C(glLineStipple, 1, 0x00ff);
	draws.clear();
	C(glBegin, GL_LINES);
	C(glVertex2f, 2.0f, 2.0f);
	C(glVertex2f, 32.0f, 42.0f);		// 30 by 40: 50 long, so bits 0 to 7 three times and two more
	C(glEnd);
	check("a smooth stippled line: 8 units on, 8 off, along its length", draws.size() == 1 && draws[0].c.size() == 4 * 6
		&& near(draws[0].c[0].d[2] + draws[0].c[0].d[3], 8, 1e-3) && near(draws[0].c[18].d[2] + draws[0].c[18].d[3], 2, 1e-3));
	C(glDisable, GL_LINE_SMOOTH);
	draws.clear();
	C(glBegin, GL_LINES);
	C(glVertex2f, 2.0f, 2.0f);
	C(glVertex2f, 32.0f, 42.0f);
	C(glEnd);
	check("...and plain, along its longer side: 40 pixels", draws.size() == 1 && draws[0].v.size() == 3 * 6 && !draws[0].s.cover);
	// The edges of a polygon drawn as lines are stippled too, the pattern running on round them (3.5.4)
	C(glPolygonMode, GL_FRONT_AND_BACK, 0x1b01);		// GL_LINE
	C(glLineStipple, 1, 0x0f0f);
	draws.clear();
	C(glBegin, GL_TRIANGLES);
	C(glVertex2f, 10.0f, 10.0f);
	C(glVertex2f, 22.0f, 10.0f);
	C(glVertex2f, 22.0f, 22.0f);
	C(glEnd);
	// 12 + 12 + 12 pixels: on at 0-3, 8-11, 16-19, 24-27, 32-35, each within one edge or split at a corner
	check("a polygon's edges as lines take the line stipple", draws.size() == 1 && draws[0].v.size() == 5 * 6);
	C(glPolygonMode, GL_FRONT_AND_BACK, 0x1b02);		// GL_FILL
	C(glDisable, 0x0b24);

	// GL_POLYGON_SMOOTH (3.5.1): the polygon by coverage, its triangles a pixel wider along its edges
	C(glEnable, 0x0b41);
	draws.clear();
	C(glBegin, GL_TRIANGLES);
	C(glVertex2f, 10.0f, 10.0f);
	C(glVertex2f, 30.0f, 10.0f);
	C(glVertex2f, 10.0f, 30.0f);
	C(glEnd);
	ok = draws.size() == 1 && draws[0].s.cover && draws[0].v.size() == 3 && draws[0].c.size() == 3;
	if (ok) {
		bounds(draws[0], x0, y0, x1, y1);
		// The right angle moves out a pixel each way; the two sharp corners further
		ok = near(x0, 9) && near(y1, 39) && x1 > 31 && y0 < 17;
		int edges = 0;
		for (int k = 0; k < 4; k++)
			edges += draws[0].c[0].m[k] >= 0;
		ok = ok && edges == 3;
		for (size_t i = 0; i < 3 && ok; i++) {
			// Each vertex is a pixel outside two of the edges, and the distances are from the edges as given
			const gpu::Vertex &v = draws[0].v[i];
			const gpu::Cover &c = draws[0].c[i];
			const float want[3] = {v.x - 10, 38 - v.y, (float)((30 - v.x + v.y - 38) / sqrt(2.0))};	// Left, bottom, slanted
			int found = 0, outside = 0;
			for (int k = 0; k < 4; k++)
				for (int e = 0; e < 3; e++)
					if (c.m[k] >= 0 && near(c.d[k], want[e], 1e-3)) {
						found++;
						outside += near(c.d[k], -1, 1e-3);
						break;
					}
			ok = found == 3 && outside == 2;
		}
	}
	check("GL_POLYGON_SMOOTH: a triangle by coverage, with its three edges", ok);
	draws.clear();
	C(glBegin, GL_QUADS);
	C(glVertex2f, 10.0f, 10.0f);
	C(glVertex2f, 30.0f, 10.0f);
	C(glVertex2f, 30.0f, 30.0f);
	C(glVertex2f, 10.0f, 30.0f);
	C(glEnd);
	ok = draws.size() == 1 && draws[0].s.cover && draws[0].v.size() == 12;
	if (ok) {
		bounds(draws[0], x0, y0, x1, y1);
		ok = near(x0, 9) && near(x1, 31) && near(y0, 17) && near(y1, 39);
		for (size_t i = 0; i < 12 && ok; i++)
			for (int k = 0; k < 4; k++)
				ok = ok && draws[0].c[i].m[k] >= 0;
	}
	check("...a quad: a fan round its middle, a pixel wider on the quad's edges only, each triangle with all four", ok);
	C(glDisable, 0x0b41);
	const Drawn *d = one_triangle();
	check("GL_POLYGON_SMOOTH off: plain triangles", d && !d->s.cover && d->c.empty());
	C(glDisable, GL_LINE_SMOOTH);
	C(glMatrixMode, GL_PROJECTION);
	C(glPopMatrix);
	C(glMatrixMode, GL_MODELVIEW);
	C(glPopMatrix);
	C(glPopAttrib);
}


// --- The auxiliary buffers: GL_AUX0 to GL_AUX3. Each is a colour buffer
// of its own, made when first named; what draws goes to the draw buffer's
// target and what reads colours comes from the read buffer's. ---

enum {
	GL_NONE = 0, GL_FRONT_LEFT = 0x400, GL_FRONT_RIGHT = 0x401, GL_AUX0 = 0x409, GL_AUX1, GL_AUX2, GL_AUX3,
	GL_AUX_BUFFERS = 0xc00, GL_DRAW_BUFFER = 0xc01, GL_READ_BUFFER = 0xc02, GL_COLOR = 0x1800,
	GL_DEPTH_COMPONENT = 0x1902, GL_ACCUM = 0x100, GL_LOAD = 0x101, GL_RETURN = 0x102, GL_PIXEL_MODE_BIT = 0x20,
	GL_ACCUM_BUFFER_BIT = 0x200
};

static void forget()
{
	draws.clear();
	cleared.clear();
	finished.clear();
	flushed.clear();
	waited.clear();
	colour_made.clear();
	deleted.clear();
	clears = 0;
}

// Whether every draw since forget() went to one target, and there was one
static bool all_drawn_to(int target)
{
	for (size_t i = 0; i < draws.size(); i++)
		if (draws[i].target != target)
			return false;
	return !draws.empty();
}

static void auxiliary_buffers(gl::Shared *shared)
{
	gl::Context *first = ctx;
	gl::Format format;
	format.double_buffer = true;
	format.depth = 16;
	format.stencil = 8;
	format.accum = 16;
	forget();
	const int main_id = next_id;
	ctx = gl::ContextNew(shared, format);
	gl::ContextSetSize(ctx, 64, 48);
	check("aux: a context has four", get_int(GL_AUX_BUFFERS) == 4);
	check("aux: the draw and read buffers start at the back", get_int(GL_DRAW_BUFFER) == GL_BACK && get_int(GL_READ_BUFFER) == GL_BACK);
	triangle();
	C(glClear, GL_COLOR_BUFFER_BIT);
	const uint32 out = alloc(64);
	C(glReadPixels, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, out);
	check("aux: a context that names none makes none, and flushes nothing", colour_made.empty() && flushed.empty()
		&& all_drawn_to(main_id) && cleared.size() == 2 && cleared[1] == main_id && ReadMacInt32(out) == 0x102030ff);

	// Names that are no buffer, and buffers there are none of
	C(glDrawBuffer, GL_AUX3 + 1);
	check("aux: glDrawBuffer(GL_AUX3 + 1) is GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM && get_int(GL_DRAW_BUFFER) == GL_BACK);
	C(glReadBuffer, GL_AUX3 + 1);
	check("aux: glReadBuffer(GL_AUX3 + 1) is GL_INVALID_ENUM", C(glGetError) == GL_INVALID_ENUM && get_int(GL_READ_BUFFER) == GL_BACK);
	C(glDrawBuffer, GL_FRONT_RIGHT);
	check("aux: a right buffer is GL_INVALID_OPERATION", C(glGetError) == GL_INVALID_OPERATION && get_int(GL_DRAW_BUFFER) == GL_BACK);
	check("aux: none was made by the refused names", colour_made.empty());

	// The draw buffer
	forget();
	triangle();					// Pending for the back buffer
	C(glDrawBuffer, GL_AUX1);
	check("aux: glDrawBuffer(GL_AUX1) is taken", C(glGetError) == 0 && get_int(GL_DRAW_BUFFER) == GL_AUX1);
	check("aux: the buffer is made then, one colour buffer of the drawable's target", colour_made.size() == 1);
	const int aux1 = colour_made.empty() ? -1 : colour_made[0];
	check("aux: what was pending for the back buffer is drawn first", flushed.size() == 1 && flushed[0] == main_id);
	check("aux: it does not draw to the front", !gl::ContextDrawsToFront(ctx));
	forget();
	triangle();
	check("aux: a triangle goes to it", draws.size() == 1 && all_drawn_to(aux1));
	forget();
	C(glEnable, GL_DEPTH_TEST);
	C(glEnable, GL_STENCIL_TEST);
	C(glEnable, GL_BLEND);
	C(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	triangle();
	check("aux: with the depth and stencil tests and blending as set", draws.size() == 1 && all_drawn_to(aux1)
		&& draws[0].s.z_func != 0 && draws[0].s.stencil_test && draws[0].s.src_factor == gpu::BF_SRC_ALPHA);
	C(glDisable, GL_DEPTH_TEST);
	C(glDisable, GL_STENCIL_TEST);
	C(glDisable, GL_BLEND);
	forget();
	C(glClearColor, 1.0f, 0.5f, 0.0f, 1.0f);
	C(glClear, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	check("aux: glClear clears it", clears == 1 && cleared[0] == aux1 && draws.empty());
	forget();
	C(glEnable, GL_SCISSOR_TEST);
	C(glScissor, 4, 4, 8, 8);
	C(glColorMask, 1, 0, 1, 1);
	C(glClear, GL_COLOR_BUFFER_BIT);
	check("aux: glClear under a scissor box and a colour mask draws on it", clears == 0 && draws.size() == 1 && all_drawn_to(aux1)
		&& draws[0].s.sx == 4 && draws[0].s.sw == 8 && (draws[0].s.color_mask_off & 7) == 2);
	C(glDisable, GL_SCISSOR_TEST);
	C(glScissor, 0, 0, 64, 48);
	C(glColorMask, 1, 1, 1, 1);
	forget();
	C(glRasterPos2f, -1.0f, -1.0f);
	C(glDrawPixels, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, bytes({255, 0, 0, 255, 0, 255, 0, 255}));
	C(glBitmap, 8, 1, 0.0f, 0.0f, 0.0f, 0.0f, bytes({0xf0, 0, 0, 0}));
	check("aux: glDrawPixels and glBitmap draw on it", draws.size() == 2 && all_drawn_to(aux1));

	// The read buffer is still the back
	forget();
	C(glReadPixels, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, out);
	check("aux: glReadPixels reads the read buffer, the back", finished.size() == 1 && finished[0] == main_id
		&& ReadMacInt32(out) == 0x102030ff);
	forget();
	C(glCopyPixels, 0, 0, 2, 2, GL_COLOR);
	check("aux: glCopyPixels copies the back buffer into it", finished.size() == 1 && finished[0] == main_id
		&& draws.size() == 1 && all_drawn_to(aux1));
	forget();
	C(glReadBuffer, GL_AUX1);
	check("aux: glReadBuffer(GL_AUX1) is taken, and names the buffer there is", C(glGetError) == 0
		&& get_int(GL_READ_BUFFER) == GL_AUX1 && colour_made.empty() && flushed.empty());
	C(glReadPixels, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, out);
	check("aux: glReadPixels then reads it", finished.size() == 1 && finished[0] == aux1 && ReadMacInt32(out) == 0x502030ff);
	forget();
	C(glReadBuffer, GL_AUX2);
	const int aux2 = colour_made.empty() ? -1 : colour_made[0];
	check("aux: a read buffer never drawn to is made too", colour_made.size() == 1 && aux2 != aux1 && flushed.empty());
	C(glCopyPixels, 0, 0, 2, 2, GL_COLOR);
	check("aux: glCopyPixels from one to another", finished.size() == 1 && finished[0] == aux2 && draws.size() == 1 && all_drawn_to(aux1));
	forget();
	C(glCopyTexImage2D, GL_TEXTURE_2D, 0, GL_RGB, 0, 0, 2, 2, 0);
	check("aux: glCopyTexImage2D reads the read buffer", C(glGetError) == 0 && finished.size() == 1 && finished[0] == aux2);
	forget();
	C(glCopyTexSubImage2D, GL_TEXTURE_2D, 0, 0, 0, 0, 0, 1, 1);
	check("aux: glCopyTexSubImage2D too", C(glGetError) == 0 && finished.size() == 1 && finished[0] == aux2);

	// Depths are the context's: read through the draw buffer's target, with
	// nothing to put in order
	forget();
	C(glReadPixels, 0, 0, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, out);
	check("aux: depths are read through the draw buffer's target", C(glGetError) == 0 && !finished.empty() && all_drawn_to(aux1)
		&& flushed.empty());
	for (size_t i = 0; i < finished.size(); i++)
		check("aux: ...every pass of it", finished[i] == aux1);

	// The accumulation buffer takes from the read buffer and returns to the draw buffer
	forget();
	C(glAccum, GL_LOAD, 1.0f);
	check("aux: glAccum(GL_LOAD) reads the read buffer", finished.size() == 1 && finished[0] == aux2 && draws.empty());
	forget();
	C(glAccum, GL_RETURN, 1.0f);
	check("aux: glAccum(GL_RETURN) draws on the draw buffer", finished.empty() && draws.size() == 1 && all_drawn_to(aux1));

	// The attribute stacks
	C(glPushAttrib, GL_COLOR_BUFFER_BIT | GL_PIXEL_MODE_BIT);
	triangle();
	forget();
	C(glDrawBuffer, GL_BACK);
	C(glReadBuffer, GL_BACK);
	check("aux: back to the back buffer: what was pending for the other is drawn first", flushed.size() == 1 && flushed[0] == aux1
		&& colour_made.empty());
	triangle();
	C(glReadPixels, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, out);
	check("aux: ...and drawing and reading are the back buffer's again", all_drawn_to(main_id) && finished.size() == 1
		&& finished[0] == main_id);
	forget();
	C(glPopAttrib);
	check("aux: glPopAttrib brings the draw and read buffers back", get_int(GL_DRAW_BUFFER) == GL_AUX1
		&& get_int(GL_READ_BUFFER) == GL_AUX2 && flushed.size() == 1 && flushed[0] == main_id);
	triangle();
	C(glReadPixels, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, out);
	check("aux: ...and their targets", all_drawn_to(aux1) && finished.size() == 1 && finished[0] == aux2);

	// No colour, and the names of the one picture
	forget();
	C(glDrawBuffer, GL_NONE);
	triangle();
	check("aux: glDrawBuffer(GL_NONE) writes no colour", get_int(GL_DRAW_BUFFER) == GL_NONE && draws.size() == 1
		&& draws[0].s.color_mask_off == 0xf);
	forget();
	C(glDrawBuffer, GL_FRONT_AND_BACK);
	triangle();
	check("aux: GL_FRONT_AND_BACK is the drawable's picture, not an auxiliary buffer", all_drawn_to(main_id) && colour_made.empty());
	C(glReadBuffer, GL_FRONT_AND_BACK);
	check("aux: there is no reading from GL_FRONT_AND_BACK", C(glGetError) == GL_INVALID_ENUM && get_int(GL_READ_BUFFER) == GL_AUX2);

	// The picture shown is the drawable's
	C(glDrawBuffer, GL_AUX3);
	const int aux3 = colour_made.empty() ? -1 : colour_made[0];
	forget();
	std::vector<uint32> shown(64 * 48);
	check("aux: the picture a swap shows is the drawable's own", gl::ContextRead(ctx, &shown[0]) && finished.size() == 1
		&& finished[0] == main_id && shown[0] == 0x80102030);

	// A new size: the buffers go with the old drawable; those chosen come back
	forget();
	const int new_main = next_id;
	gl::ContextSetSize(ctx, 32, 24);
	check("aux: a new size deletes all three made, then the drawable's target", deleted.size() == 4 && deleted[3] == main_id
		&& deleted[0] != main_id && deleted[1] != main_id && deleted[2] != main_id);
	check("aux: the draw and read buffers stay chosen and are made again", get_int(GL_DRAW_BUFFER) == GL_AUX3
		&& get_int(GL_READ_BUFFER) == GL_AUX2 && colour_made.size() == 2);
	const int new3 = colour_made.size() == 2 ? colour_made[0] : -1, new2 = colour_made.size() == 2 ? colour_made[1] : -1;
	forget();
	triangle();
	C(glReadPixels, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, out);
	check("aux: ...and used", all_drawn_to(new3) && finished.size() == 1 && finished[0] == new2 && new3 != aux3);

	// aglCopyContext brings the buffers' names, and the other context makes its own
	forget();
	gl::Context *other = gl::ContextNew(shared, format);
	const int other_main = next_id;
	gl::ContextSetSize(other, 16, 16);
	gl::ContextCopy(other, ctx);
	gl::Context *mine = ctx;
	ctx = other;
	check("aux: a context copied to draws to and reads from the same names", get_int(GL_DRAW_BUFFER) == GL_AUX3
		&& get_int(GL_READ_BUFFER) == GL_AUX2 && colour_made.size() == 2);
	const int others3 = colour_made.empty() ? -1 : colour_made[0];
	forget();
	triangle();
	check("aux: ...in buffers of its own", all_drawn_to(others3) && others3 != new3);
	forget();
	gl::ContextDelete(other);
	check("aux: a context deleted frees its buffers before its target", deleted.size() == 3 && deleted[2] == other_main
		&& (deleted[0] == others3 || deleted[1] == others3));
	ctx = mine;
	forget();
	gl::ContextDelete(ctx);
	check("aux: ...and so does this one", deleted.size() == 3 && deleted[2] == new_main
		&& deleted[0] == new2 && deleted[1] == new3);
	ctx = first;
	(void)aux3;
}

// glFinish waits until the GPU has done every call before it (OpenGL 1.2.1,
// 5.5), with the draw buffer's target drawn first; glFlush waits for nothing
static void finish_and_flush(gl::Shared *shared)
{
	gl::Context *first = ctx;
	gl::Format format;
	format.double_buffer = true;
	forget();
	const int main_id = next_id;
	ctx = gl::ContextNew(shared, format);
	gl::ContextSetSize(ctx, 64, 48);
	triangle();
	C(glFlush);
	check("glFlush waits for nothing", waited.empty() && C(glGetError) == 0);
	C(glFinish);
	check("glFinish waits, with the back buffer's target", waited.size() == 1 && waited[0] == main_id
		&& C(glGetError) == 0);

	forget();
	C(glDrawBuffer, GL_AUX0);
	const int aux0 = colour_made.empty() ? -1 : colour_made[0];
	triangle();
	C(glFinish);
	check("glFinish waits with an auxiliary buffer's target when it is the draw buffer", aux0 > 0
		&& waited.size() == 1 && waited[0] == aux0);
	C(glDrawBuffer, GL_BACK);

	forget();
	C(glBegin, GL_TRIANGLES);
	C(glFinish);
	C(glEnd);
	check("glFinish between glBegin and glEnd is GL_INVALID_OPERATION and waits for nothing", waited.empty()
		&& C(glGetError) == GL_INVALID_OPERATION);

	forget();
	C(glNewList, 1, GL_COMPILE);
	C(glFinish);
	C(glEndList);
	const bool at_once = waited.size() == 1 && waited[0] == main_id;
	waited.clear();
	C(glCallList, 1);
	check("glFinish in a list being made runs at once and is not kept", at_once && waited.empty()
		&& C(glGetError) == 0);
	C(glDeleteLists, 1, 1);

	forget();
	gl::ContextDelete(ctx);
	ctx = first;
	forget();
}

// GL_CLAMP under a linear filter reaches the border (OpenGL 1.2.1, 3.8.4 and
// 3.8.5): the engine is told to sample such a texture by hand
static void clamp_and_borders()
{
	enum { GL_TEXTURE_1D = 0x0de0, GL_TEXTURE_WRAP_S = 0x2802, GL_TEXTURE_WRAP_T = 0x2803, GL_CLAMP = 0x2900, GL_REPEAT = 0x2901,
		GL_CLAMP_TO_EDGE = 0x812f, GL_TEXTURE_BORDER_COLOR = 0x1004, GL_LINEAR = 0x2601, GL_LINEAR_MIPMAP_LINEAR = 0x2703,
		GL_NEAREST_MIPMAP_LINEAR = 0x2702, GL_TEXTURE_MAG_FILTER = 0x2800, GL_INTENSITY = 0x8049 };
	C(glGetError);
	C(glPushAttrib, 0xfffff);
	const uint32 name = alloc(8);
	C(glGenTextures, 2, name);
	C(glBindTexture, GL_TEXTURE_2D, ReadMacInt32(name));
	const uint32 px = alloc(4 * 36);
	for (int i = 0; i < 36; i++)
		WriteMacInt32(px + 4 * i, 0x10203040 + i);
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
	// Every level, so that it is complete under the mipmap filters too (3.8.7)
	C(glTexImage2D, GL_TEXTURE_2D, 1, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
	C(glTexImage2D, GL_TEXTURE_2D, 2, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	C(glTexParameterfv, GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, floats({0.25f, 0.5f, 0.75f, 1}));
	C(glEnable, GL_TEXTURE_2D);
	const Drawn *d = one_triangle();
	check("GL_REPEAT: the sampler's own work", d && d->s.texture && d->s.hand == 0);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
	d = one_triangle();
	check("GL_CLAMP on s under GL_LINEAR: by hand, the border colour past the edge on s", d && d->s.hand == gpu::HAND_BORDER_S
		&& d->s.tex_w == 4 && d->s.tex_h == 4 && d->s.border_color[0] == 0.25f && d->s.border_color[1] == 0.5f
		&& d->s.border_color[2] == 0.75f && d->s.border_color[3] == 1 && (d->s.sample & gpu::SAMPLE_CLAMP_S)
		&& !(d->s.sample & gpu::SAMPLE_CLAMP_T) && d->s.filter);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
	d = one_triangle();
	check("...on both", d && d->s.hand == (gpu::HAND_BORDER_S | gpu::HAND_BORDER_T));
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	d = one_triangle();
	check("GL_CLAMP_TO_EDGE never reaches the border", C(glGetError) == 0 && d && d->s.hand == 0
		&& (d->s.sample & gpu::SAMPLE_CLAMP_S) && (d->s.sample & gpu::SAMPLE_CLAMP_T));
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	d = one_triangle();
	check("GL_CLAMP under GL_NEAREST: no border", d && d->s.hand == 0);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_LINEAR);
	d = one_triangle();
	check("...nor where only the levels are mixed", d && d->s.texture && d->s.hand == 0);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	d = one_triangle();
	check("GL_CLAMP with a linear filter for minifying alone", d && d->s.hand == gpu::HAND_BORDER_S && !d->s.filter
		&& (d->s.sample & gpu::SAMPLE_MIN_LINEAR) && (d->s.sample & gpu::SAMPLE_MIP_LINEAR));
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	// The border colour as the texture's base format keeps a texel
	static const struct { uint32 internal; float want[4]; const char *what; } bases[] = {
		{GL_RGB, {0.25f, 0.5f, 0.75f, 1}, "GL_RGB: the border's alpha is 1"}, {GL_LUMINANCE, {0.25f, 0.25f, 0.25f, 1}, "GL_LUMINANCE: its red, alpha 1"},
		{GL_ALPHA, {1, 1, 1, 0.5f}, "GL_ALPHA: its alpha alone"}, {GL_INTENSITY, {0.25f, 0.25f, 0.25f, 0.25f}, "GL_INTENSITY: its red for all four"}
	};
	C(glTexParameterfv, GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, floats({0.25f, 0.5f, 0.75f, 0.5f}));
	for (size_t i = 0; i < sizeof(bases) / sizeof(bases[0]); i++) {
		C(glTexImage2D, GL_TEXTURE_2D, 0, bases[i].internal, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
		d = one_triangle();
		check(bases[i].what, d && d->s.hand && memcmp(d->s.border_color, bases[i].want, sizeof(bases[i].want)) == 0);
	}
	// An image with border texels: all of it goes to the engine as one image, level beside level
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 6, 6, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	d = one_triangle();
	int aw, ah;
	gpu::hand_atlas_size(4, 4, false, aw, ah);
	check("the image that holds a 4 by 4 texture's levels with their borders: 6 + 4 + 3 wide, 6 high", aw == 13 && ah == 6
		&& gpu::hand_atlas_x(4, 1) == 6 && gpu::hand_atlas_x(4, 2) == 10);
	check("GL_CLAMP with border texels: by hand, from that image", d && d->s.hand == (gpu::HAND_BORDER_S | gpu::HAND_TEXELS)
		&& d->s.tex_w == 4 && d->s.tex_h == 4 && last_texture && d->s.texture == last_texture && last_texture->w == 13
		&& last_texture->h == 6 && last_texture->level0[0] == 0x40102030 && last_texture->level0[13 + 1] == 0x47102030);
	const FakeTexture *atlas = last_texture;
	d = one_triangle();
	check("...which is made once", d && d->s.texture == atlas && last_texture == atlas);
	C(glTexSubImage2D, GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px + 4 * 35);
	d = one_triangle();
	check("...and again when a level changes", d && d->s.texture == last_texture && last_texture->level0[13 + 1] == 0x63102030);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	d = one_triangle();
	check("border texels under GL_REPEAT: never sampled", d && d->s.hand == 0 && d->s.texture != last_texture);
	C(glDisable, GL_TEXTURE_2D);

	// 1D: the border is at the two ends, and t does not count
	C(glBindTexture, GL_TEXTURE_1D, ReadMacInt32(name + 4));
	C(glTexImage1D, GL_TEXTURE_1D, 0, GL_RGBA, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
	C(glTexParameteri, GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	C(glTexParameteri, GL_TEXTURE_1D, GL_TEXTURE_WRAP_S, GL_CLAMP);
	C(glTexParameteri, GL_TEXTURE_1D, GL_TEXTURE_WRAP_T, GL_CLAMP);
	C(glEnable, GL_TEXTURE_1D);
	d = one_triangle();
	check("a 1D texture with GL_CLAMP: by hand along s only", d && d->s.hand == (gpu::HAND_BORDER_S | gpu::HAND_1D) && d->s.tex_w == 4
		&& d->s.tex_h == 1);
	C(glTexImage1D, GL_TEXTURE_1D, 0, GL_RGBA, 6, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	d = one_triangle();
	check("...with border texels: one row of the levels and their ends", d && d->s.hand == (gpu::HAND_BORDER_S | gpu::HAND_1D | gpu::HAND_TEXELS)
		&& last_texture && d->s.texture == last_texture && last_texture->w == 13 && last_texture->h == 1);
	C(glDisable, GL_TEXTURE_1D);

	// A base level above 0 (3.8.3, 3.8.7): by hand too, counted from that level
	enum { GL_TEXTURE_BASE_LEVEL = 0x813c, GL_NEAREST = 0x2600 };
	C(glBindTexture, GL_TEXTURE_2D, ReadMacInt32(name));
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	C(glEnable, GL_TEXTURE_2D);
	d = one_triangle();
	const void *whole = d ? d->s.texture : NULL;
	check("base level 0, no border: the sampler's own work", d && d->s.texture && d->s.hand == 0 && d->s.hand_base == 0);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 1);
	d = one_triangle();
	check("base level 1: by hand, from the same texture, with the base level's size", d && d->s.hand == gpu::HAND_ON
		&& d->s.hand_base == 1 && d->s.tex_w == 2 && d->s.tex_h == 2 && d->s.texture == whole && d->s.filter
		&& (d->s.sample & gpu::SAMPLE_GIVEN) && !(d->s.sample & gpu::SAMPLE_MIN_LINEAR)
		&& !(d->s.sample & (gpu::SAMPLE_MIP_NEAREST | gpu::SAMPLE_MIP_LINEAR)));
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_LINEAR);
	d = one_triangle();
	check("...with mipmaps: the last level and the range in the texture's own numbers", d && d->s.hand == gpu::HAND_ON
		&& d->s.hand_base == 1 && d->s.max_level == 2 && (d->s.sample & gpu::SAMPLE_MIP_LINEAR));
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
	d = one_triangle();
	check("...with GL_CLAMP: the border as well", d && d->s.hand == gpu::HAND_BORDER_S && d->s.hand_base == 1 && d->s.tex_w == 2);
	C(glTexImage2D, GL_TEXTURE_2D, 1, GL_RGBA, 4, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	C(glTexImage2D, GL_TEXTURE_2D, 2, GL_RGBA, 3, 3, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	d = one_triangle();
	check("...with border texels from the base level on: an image that starts at the base level", d
		&& d->s.hand == (gpu::HAND_BORDER_S | gpu::HAND_TEXELS) && d->s.hand_base == 1 && d->s.tex_w == 2 && last_texture
		&& d->s.texture == last_texture && last_texture->w == 4 + 3 && last_texture->h == 4);
	atlas = last_texture;
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 2);
	d = one_triangle();
	check("...made again when the base level moves", d && d->s.hand_base == 2 && d->s.tex_w == 1 && d->s.texture == last_texture
		&& last_texture->w == 3 && last_texture->h == 3);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	d = one_triangle();
	check("base level 0 again: the sampler's", d && d->s.hand == 0 && d->s.hand_base == 0 && d->s.texture == whole);
	C(glDisable, GL_TEXTURE_2D);
	C(glDeleteTextures, 2, name);
	C(glPopAttrib);
	check("clamp and borders: no error", C(glGetError) == 0);
}

// The fragments of glBitmap and glDrawPixels are textured and fogged like
// a polygon's, with the raster position's texture coordinates and distance
// (OpenGL 1.2.1, 3.6.4 and 3.7); the polygon stipple is its own step (3.5.2)
static void pixel_fragments()
{
	enum { GL_POLYGON_STIPPLE = 0xb42 };
	C(glGetError);
	C(glPushAttrib, 0xfffff);
	C(glMatrixMode, GL_PROJECTION);
	C(glPushMatrix);
	C(glLoadIdentity);
	C(glMatrixMode, GL_MODELVIEW);
	C(glPushMatrix);
	C(glLoadIdentity);
	const uint32 px = bytes({255, 0, 0, 255, 0, 255, 0, 255});
	const uint32 bits = bytes({0xf0, 0, 0, 0});
	plain_texture(300, GL_RGBA);
	C(glEnable, GL_TEXTURE_2D);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	C(glColor4f, 0.0f, 1.0f, 0.0f, 0.5f);
	C(glTexCoord2f, 0.25f, 0.75f);
	C(glRasterPos3f, 0.0f, 0.0f, 0.5f);
	const Drawn *t = one_triangle();
	void *texture = t ? t->s.texture : NULL;
	draws.clear();
	C(glDrawPixels, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	const Drawn *d = draws.size() == 1 ? &draws[0] : NULL;
	check("glDrawPixels with a texture on: the texture stays, and modulates each pixel", d && texture && d->s.texture == texture
		&& d->s.image && d->s.image != texture && d->s.image_mode == (gpu::IMAGE_COLOR | gpu::IMAGE_KD)
		&& d->s.tex_op == gpu::TEXOP_MODULATE);
	check("...at the raster position's texture coordinates, in white", d && d->v[0].u == 0.25f && d->v[0].v == 0.75f
		&& d->v[2].u == 0.25f && d->v[2].v == 0.75f && d->v[0].r == 1 && d->v[0].kr == 1 && d->v[0].a == 1);
	draws.clear();
	C(glBitmap, 8, 1, 0.0f, 0.0f, 0.0f, 0.0f, bits);
	d = draws.size() == 1 ? &draws[0] : NULL;
	check("glBitmap with a texture on: the texture modulates the raster colour", d && d->s.texture == texture
		&& d->s.image_mode == gpu::IMAGE_MASK && d->v[0].u == 0.25f && d->v[0].v == 0.75f && d->v[0].kg == 1 && d->v[0].kr == 0
		&& d->v[0].a == 0.5f);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	draws.clear();
	C(glDrawPixels, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	d = draws.size() == 1 ? &draws[0] : NULL;
	check("GL_REPLACE with an RGBA texture: the pixels' alpha is replaced too", d
		&& d->s.image_mode == (gpu::IMAGE_COLOR | gpu::IMAGE_ALPHA_ONE));
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	// Fog by the raster position's distance: 0.5 of the way from 0 to 1
	C(glEnable, GL_FOG);
	C(glFogi, GL_FOG_MODE, GL_LINEAR);
	C(glFogf, GL_FOG_START, 0.0f);
	C(glFogf, GL_FOG_END, 1.0f);
	C(glFogfv, GL_FOG_COLOR, floats({1, 0, 0.5f, 1}));
	C(glRasterPos3f, 0.0f, 0.0f, -0.75f);
	draws.clear();
	C(glDrawPixels, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	d = draws.size() == 1 ? &draws[0] : NULL;
	check("glDrawPixels, textured and fogged: the fog after the texture", d
		&& d->s.image_mode == (gpu::IMAGE_COLOR | gpu::IMAGE_KD | gpu::IMAGE_FOG) && (d->s.tex_op & 3) == 3
		&& d->s.image_fog[0] == 0.75f && d->s.image_fog[1] == 0 && d->s.image_fog[2] == 0.375f && d->s.image_fog[3] == 0.25f
		&& d->v[0].kr == 1 && d->v[0].sr == 0);
	C(glDisable, GL_TEXTURE_2D);
	draws.clear();
	C(glDrawPixels, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	d = draws.size() == 1 ? &draws[0] : NULL;
	check("glDrawPixels, fogged alone", d && d->s.texture == NULL && d->s.image_mode == (gpu::IMAGE_COLOR | gpu::IMAGE_FOG)
		&& d->s.image_fog[0] == 0.75f && d->s.image_fog[3] == 0.25f && d->v[0].r == 1 && d->v[0].g == 1);
	draws.clear();
	C(glBitmap, 8, 1, 0.0f, 0.0f, 0.0f, 0.0f, bits);
	d = draws.size() == 1 ? &draws[0] : NULL;
	check("glBitmap, fogged: the raster colour a quarter, the fog colour three", d && d->s.image_mode == gpu::IMAGE_MASK
		&& d->v[0].r == 0.75f && d->v[0].g == 0.25f && d->v[0].b == 0.375f && d->v[0].a == 0.5f);
	C(glDisable, GL_FOG);
	C(glEnable, GL_ALPHA_TEST);
	C(glAlphaFunc, GL_GREATER, 0.75f);
	draws.clear();
	C(glBitmap, 8, 1, 0.0f, 0.0f, 0.0f, 0.0f, bits);
	d = draws.size() == 1 ? &draws[0] : NULL;
	check("glBitmap under the alpha test: the program's test, on the fragment's alpha", d && d->s.alpha_func == gpu::CMP_GT
		&& d->s.alpha_ref == 0.75f && d->v[0].a == 0.5f);
	C(glDisable, GL_ALPHA_TEST);
	C(glColor4f, 1.0f, 1.0f, 1.0f, 1.0f);

	// The polygon stipple: a mask over the window from its lower left corner (the target is 48 high)
	const uint32 pattern = alloc(128);
	for (int i = 0; i < 128; i++)
		WriteMacInt8(pattern + i, i == 0 ? 0x80 : 0x55);
	C(glPolygonStipple, pattern);
	C(glEnable, GL_POLYGON_STIPPLE);
	d = one_triangle();
	check("GL_POLYGON_STIPPLE: the pattern repeated over the pixels, bottom row first", d && d->s.image
		&& d->s.image_mode == (gpu::IMAGE_MASK | gpu::IMAGE_REPEAT) && d->s.image_rect[0] == 0 && d->s.image_rect[1] == 48
		&& d->s.image_rect[2] == 1.0f / 32 && d->s.image_rect[3] == -1.0f / 32 && last_texture && d->s.image == last_texture
		&& last_texture->w == 32 && last_texture->level0[0] == 0xffffffffu && last_texture->level0[1] == 0x00ffffffu);
	check("...which takes neither unit 1 nor the alpha test", d && d->s.env1 == 0 && d->s.texture1 == NULL && d->s.alpha_func == 0);
	if (gpu_units >= 2) {
		C(glActiveTextureARB, GL_TEXTURE1_ARB);
		plain_texture(301, GL_RGBA);
		C(glEnable, GL_TEXTURE_2D);
		C(glActiveTextureARB, GL_TEXTURE0_ARB);
		C(glEnable, GL_TEXTURE_2D);
		d = one_triangle();
		check("stippled with both texture units in use", d && d->s.texture && d->s.texture1 && d->s.env1 == gpu::ENV1_MODULATE
			&& d->s.image_mode == (gpu::IMAGE_MASK | gpu::IMAGE_REPEAT) && d->s.image != d->s.texture1);
		C(glMultiTexCoord2fARB, GL_TEXTURE1_ARB, 0.125f, 0.5f);
		C(glRasterPos3f, 0.0f, 0.0f, 0.5f);
		draws.clear();
		C(glDrawPixels, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
		d = draws.size() == 1 ? &draws[0] : NULL;
		check("glDrawPixels with two units: unit 1 at its own raster coordinates, and no stipple", d && d->s.texture1
			&& d->s.image_mode == (gpu::IMAGE_COLOR | gpu::IMAGE_KD) && d->v[0].u1 == 0.125f && d->v[0].v1 == 0.5f && d->v[0].g1 == 1);
		C(glActiveTextureARB, GL_TEXTURE1_ARB);
		C(glDisable, GL_TEXTURE_2D);
		C(glActiveTextureARB, GL_TEXTURE0_ARB);
		C(glDisable, GL_TEXTURE_2D);
	}
	draws.clear();
	C(glBegin, GL_LINES);
	C(glVertex2f, -0.5f, -0.5f);
	C(glVertex2f, 0.5f, 0.5f);
	C(glEnd);
	check("lines are not stippled by it", draws.size() == 1 && draws[0].s.image_mode == 0);
	C(glEnable, 0xb41);		// GL_POLYGON_SMOOTH
	draws.clear();
	triangle();
	check("a smooth polygon is", draws.size() == 1 && !draws[0].c.empty()
		&& draws[0].s.image_mode == (gpu::IMAGE_MASK | gpu::IMAGE_REPEAT));
	C(glDisable, 0xb41);
	C(glDisable, GL_POLYGON_STIPPLE);
	d = one_triangle();
	check("off: no picture over the pixels", d && d->s.image == NULL && d->s.image_mode == 0);
	C(glMatrixMode, GL_PROJECTION);
	C(glPopMatrix);
	C(glMatrixMode, GL_MODELVIEW);
	C(glPopMatrix);
	C(glPopAttrib);
	check("pixel fragments: no error", C(glGetError) == 0);
}

// A triangle strip of more vertices than glBegin keeps at once
// (gl_vertex.cpp, draw_part): it reaches the GPU in several draws, which
// together hold the strip's triangles, each once, in order and wound as
// in one draw. A vertex's colour says which it is.
static void many_vertices()
{
	const int N = 20001;
	C(glDisable, 0x0B50);			// GL_LIGHTING
	C(glDisable, 0x0DE1);			// GL_TEXTURE_2D
	C(glShadeModel, 0x1D01);		// GL_SMOOTH
	C(glMatrixMode, GL_PROJECTION);
	C(glLoadIdentity);
	C(glMatrixMode, GL_MODELVIEW);
	C(glLoadIdentity);
	draws.clear();
	C(glBegin, 5);					// GL_TRIANGLE_STRIP
	for (int i = 0; i < N; i++) {
		C(glColor3f, (i & 255) / 255.0f, (i >> 8) / 255.0f, 0.0f);
		C(glVertex2f, (i & 1) ? 0.5f : -0.5f, -0.9f + 1.8f * i / N);
	}
	C(glEnd);
	size_t total = 0, most = 0;
	bool right = true;
	int k = 0;						// The triangle expected next
	for (size_t d = 0; d < draws.size(); d++) {
		const std::vector<gpu::Vertex> &v = draws[d].v;
		total += v.size();
		if (v.size() > most)
			most = v.size();
		for (size_t i = 0; i + 2 < v.size(); i += 3, k++) {
			int at[3];
			for (int j = 0; j < 3; j++)
				at[j] = (int)(v[i + j].r * 255 + 0.5f) + 256 * (int)(v[i + j].g * 255 + 0.5f);
			const int a = (k & 1) ? k + 1 : k, b = (k & 1) ? k : k + 1;
			if (at[0] != a || at[1] != b || at[2] != k + 2)
				right = false;
		}
	}
	check("a strip of 20001 vertices: 19999 triangles reach the GPU", total == 3 * (size_t)(N - 2) && k == N - 2);
	check("in several draws, none of more than the vertices kept at once", draws.size() >= 3 && most <= 3 * 6144);
	check("each triangle once, in order and wound as in one draw", right);
	check("no error", C(glGetError) == 0);
	draws.clear();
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
	if (!dumping) {			// The GPU side of the state against Apple's 1.2.4: new since gl/base
		blending_and_logic_ops();
		environments();
		hints_and_normals();
		points_and_lines();
		auxiliary_buffers(shared);
		finish_and_flush(shared);
		clamp_and_borders();
		pixel_fragments();
		many_vertices();
	}

	// The extensions named start with Apple's 17, in Apple's order and with
	// a space after each as in its string (GL_EXTENSIONS of its OpenGL
	// 1.2.4, measured: step 0003 of oracle_apple.txt); the last only where
	// two units draw. Those Apple's did not name follow (test_gl12.cpp).
	const std::string apples = "GL_APPLE_specular_vector GL_APPLE_transform_hint GL_APPLE_packed_pixel "
		"GL_ARB_transpose_matrix GL_EXT_clip_volume_hint GL_EXT_rescale_normal GL_NV_texgen_reflection "
		"GL_ARB_texture_env_add GL_EXT_blend_color GL_EXT_blend_minmax GL_EXT_blend_subtract GL_EXT_texture_env_add "
		"GL_EXT_texture_lod_bias GL_EXT_abgr GL_EXT_bgra GL_SGIS_texture_edge_clamp ";
	if (!dumping) {
		check("the extensions start with Apple's 17", gl::ExtensionString().find(apples + "GL_ARB_multitexture ") == 0);
		gpu_units = 1;
		check("without a second unit, no GL_ARB_multitexture", gl::ExtensionString().find(apples) == 0
			&& gl::ExtensionString().find("GL_ARB_multitexture") == std::string::npos);
		gpu_units = 2;
	}

	check("a call that does not exist is ignored", gl::ContextCall(ctx, -1, NULL) == 0 && gl::ContextCall(ctx, gl::F_COUNT, NULL) == 0);
	gl::ContextDelete(ctx);
	gl::SharedDelete(shared);
	if (dumping)
		return 0;
	printf("state: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
