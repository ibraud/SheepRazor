/*
 *  test_texenv.cpp - Tests of the texture environments of the guest's OpenGL
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  The combiners (EXT_texture_env_combine, ARB_texture_env_combine and the
 *  two texture_env_dot3 extensions, ARB_texture_env_crossbar) and the
 *  older environments of OpenGL 1.2.1's table 3.11, against what those texts say: texenv_cases.inc has
 *  the cases, and what is wanted of each. The state machine
 *  (SheepRazor/src/opengl/gl_*.cpp) runs around a pretend guest, whose
 *  memory is a host buffer, and the software GPU of soft_gpu.h, so the
 *  pictures are read back with glReadPixels. Needs no emulator, no GPU and
 *  no SDL: tests/opengl/run.sh builds and runs it. tools/gl/gltest draws
 *  the same cases on the host's GPU.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "../../SheepRazor/src/opengl/gl_context.h"
#include "../../SheepRazor/src/opengl/gl_enums.h"
#include "soft_gpu.h"

#include <stdarg.h>
#include <initializer_list>
#include <string>
#include <vector>

using namespace gl;

uint32 guest_base = 0x10000000;
uint32 RAMBase = guest_base, RAMSize = 64 << 20;
uint8 *guest_memory;

static bool verbose = false;
static std::vector<std::string> missing;
namespace gl {
void Note(const char *fmt, ...)
{
	if (!verbose)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}
void Missing(const char *what) { missing.push_back(what); }
}

// --- The pretend guest's memory ---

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

// --- Calls ---

struct V {
	Arg a;
	V(int v) { a.u = (uint32)v; a.d = 0; }
	V(uint32 v) { a.u = v; a.d = 0; }
	V(double v) { a.u = 0; a.d = v; }
	V(float v) { a.u = 0; a.d = v; }
};

static Context *ctx;

static uint32 call(int f, std::initializer_list<V> args = {})
{
	Arg a[16];
	int n = 0;
	for (const V &v : args)
		a[n++] = v.a;
	return ContextCall(ctx, f, a);
}
#define C(name, ...) call(F_##name, {__VA_ARGS__})

static int checks = 0, failures = 0;

static void check(const char *what, bool ok)
{
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL  %s\n", what);
	} else if (verbose)
		printf("ok    %s\n", what);
}

// --- What texenv_cases.inc asks for ---

const int TE_W = 64, TE_H = 48;

static uint32 te_floats(std::initializer_list<float> v) { return floats(v); }
static float te_float_at(uint32 at) { return get_float(at); }

// The pixel at (x, y), y up, as 0xRRGGBB
static uint32 te_pixel(int x, int y)
{
	const uint32 at = alloc(16);
	C(glPixelStorei, (uint32)GL_PACK_ALIGNMENT, 1);
	C(glReadPixels, x, y, 1, 1, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE, at);
	return ReadMacInt32(at) >> 8;
}

static void te_report(const char *what, bool ok, const char *detail)
{
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL  %s%s%s\n", what, *detail ? ": " : "", detail);
	} else if (verbose)
		printf("ok    %s\n", what);
}

#include "texenv_cases.inc"

int main(int argc, char **argv)
{
	verbose = argc > 1 && !strcmp(argv[1], "-v");
	guest_memory = (uint8 *)calloc(RAMSize, 1);

	Shared *shared = SharedNew();
	Format format;
	format.double_buffer = true;
	format.depth = 16;
	format.alpha = 8;
	ctx = ContextNew(shared, format);
	check("a context", ctx != NULL && ContextSetSize(ctx, TE_W, TE_H));

	// The extensions named, each with a space after it
	const std::string names = ExtensionString();
	for (const char *name : {"GL_EXT_texture_env_combine", "GL_ARB_texture_env_combine", "GL_ARB_texture_env_dot3",
			"GL_EXT_texture_env_dot3", "GL_ARB_texture_env_crossbar"})
		check(name, names.find(std::string(name) + " ") != std::string::npos);

	te_tests();
	for (const std::string &m : missing)
		printf("FAIL  not drawn: %s\n", m.c_str());
	failures += (int)missing.size();

	printf("texenv: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
