/*
 *  test_spec_core.cpp - The state machine against the OpenGL 1.2.1 specification
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  Checks of what the specification says where Apple's OpenGL 1.2.4 did
 *  less or otherwise: glDrawRangeElements, the constant blend factors, the
 *  accumulation buffer's errors, rounding in glGet, the image formats, and
 *  the errors of each call. The state machine (SheepRazor/src/opengl/gl_*.cpp)
 *  is built around a pretend guest and the software GPU of soft_gpu.h, so
 *  that pictures can be read back. tests/opengl/run.sh builds and runs it.
 *  Section numbers are those of the OpenGL 1.2.1 specification.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "../../SheepRazor/src/opengl/gl_context.h"
#include "../../SheepRazor/src/opengl/gl_enums.h"
#include "soft_gpu.h"

#include <math.h>
#include <stdarg.h>
#include <initializer_list>
#include <new>
#include <stdlib.h>
#include <string>
#include <vector>

using namespace gl;

// --- Memory that runs out ---
//
// An allocation of more than new_most bytes fails, for the checks of what
// the state machine does then
static size_t new_most = (size_t)-1;
void *operator new(size_t n)
{
	void *p = n <= new_most ? malloc(n ? n : 1) : NULL;
	if (!p)
		throw std::bad_alloc();
	return p;
}
void operator delete(void *p) noexcept { free(p); }

// --- The pretend guest ---

uint32 guest_base = 0x10000000;
uint32 RAMBase = guest_base, RAMSize = 8 << 20;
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
static float get_float(uint32 at) { const uint32 u = ReadMacInt32(at); float x; memcpy(&x, &u, 4); return x; }

static uint32 floats(std::initializer_list<float> v)
{
	const uint32 a = alloc(4 * (uint32)v.size());
	uint32 p = a;
	for (float x : v) { put_float(p, x); p += 4; }
	return a;
}
static uint32 ints(std::initializer_list<int> v)
{
	const uint32 a = alloc(4 * (uint32)v.size());
	uint32 p = a;
	for (int x : v) { WriteMacInt32(p, (uint32)x); p += 4; }
	return a;
}
static uint32 shorts(std::initializer_list<int> v)
{
	const uint32 a = alloc(2 * (uint32)v.size());
	uint32 p = a;
	for (int x : v) { WriteMacInt16(p, (uint16)x); p += 2; }
	return a;
}
static uint32 bytes(std::initializer_list<int> v)
{
	const uint32 a = alloc((uint32)v.size());
	uint32 p = a;
	for (int x : v) WriteMacInt8(p++, x);
	return a;
}

static std::vector<std::string> notes;
namespace gl {
void Note(const char *fmt, ...)
{
	char line[400];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	notes.push_back(line);
}
void Missing(const char *what) { notes.push_back(what); }
extern size_t prim_most, array_most;	// gl_vertex.cpp: the vertices glBegin makes room for, and an array draws at once
}

// --- Calls ---

struct V {
	Arg a;
	V(int v) { a.u = (uint32)v; a.d = 0; }
	V(uint32 v) { a.u = v; a.d = 0; }
	V(double v) { a.u = 0; a.d = v; }
	V(float v) { a.u = 0; a.d = v; }
};

static Shared *shared;
static Context *ctx;
static const int W = 64, H = 48;

static uint32 call(int f, std::initializer_list<V> args = {})
{
	Arg a[16];
	memset(a, 0, sizeof(a));
	int n = 0;
	for (const V &v : args)
		a[n++] = v.a;
	return ContextCall(ctx, f, a);
}
#define C(name, ...) call(F_##name, {__VA_ARGS__})

static int checks = 0, failures = 0;
static const char *group = "";

static void check(const char *what, bool ok)
{
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL  %s: %s\n", group, what);
	}
}

static uint32 error() { return C(glGetError); }

// The error a call left, with the check that it is the one expected
static void expect_error(const char *what, uint32 want)
{
	const uint32 got = error();
	checks++;
	if (got != want) {
		failures++;
		printf("FAIL  %s: %s: error %#x, not %#x\n", group, what, got, want);
	}
}

static bool near(double a, double b, double eps = 1e-5) { return fabs(a - b) <= eps; }

static uint32 scratch;		// Guest memory for answers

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

// A fresh context: double-buffered, with alpha, depth, stencil and (unless
// told otherwise) an accumulation buffer
static void fresh(bool accum = true, bool stencil = true, bool alpha = true)
{
	if (ctx)
		ContextDelete(ctx);
	Format f;
	f.double_buffer = true;
	f.alpha = alpha ? 8 : 0;
	f.depth = 32;
	f.stencil = stencil ? 8 : 0;
	f.accum = accum ? 16 : 0;
	ctx = ContextNew(shared, f);
	ContextSetSize(ctx, W, H);
	notes.clear();
}

// The pixel at x, y (OpenGL's way up) as 0xAARRGGBB
static uint32 pixel(int x, int y)
{
	static std::vector<uint32> p(W * H);
	ContextRead(ctx, &p[0]);
	return p[(H - 1 - y) * W + x];
}

static bool rgb_near(uint32 got, uint32 want, int tol = 1)
{
	for (int s = 0; s < 24; s += 8)
		if (abs((int)((got >> s) & 255) - (int)((want >> s) & 255)) > tol)
			return false;
	return true;
}
static bool argb_near(uint32 got, uint32 want, int tol = 1)
{
	return rgb_near(got, want, tol) && abs((int)(got >> 24) - (int)(want >> 24)) <= tol;
}

static void expect_pixel(const char *what, int x, int y, uint32 want, bool alpha = false, int tol = 1)
{
	const uint32 got = pixel(x, y);
	checks++;
	if (!(alpha ? argb_near(got, want, tol) : rgb_near(got, want, tol))) {
		failures++;
		printf("FAIL  %s: %s: pixel %d,%d is %08x, not %08x\n", group, what, x, y, got, want);
	}
}

// A rectangle over the whole window in one colour
static void fill(float r, float g, float b, float a)
{
	C(glColor4f, r, g, b, a);
	C(glRectf, -1.0f, -1.0f, 1.0f, 1.0f);
}

static void clear_to(float r, float g, float b, float a)
{
	C(glClearColor, r, g, b, a);
	C(glClear, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
}

#include "test_spec_core_cases.inc"

int main()
{
	guest_memory = (uint8 *)calloc(RAMSize, 1);
	scratch = alloc(4096);
	shared = SharedNew();
	run_cases();
	printf("spec-core: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
