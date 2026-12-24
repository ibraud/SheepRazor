/*
 *  test_gl12.cpp - Tests of the 1.2-era features of the guest's OpenGL
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  3D textures (OpenGL 1.2, EXT_texture3D), compressed textures
 *  (ARB_texture_compression, EXT_texture_compression_s3tc), the secondary
 *  colour and the colour sum (EXT_secondary_color, OpenGL 1.2's separate
 *  specular colour) and the texture level parameters (OpenGL 1.2,
 *  SGIS_texture_lod), against what the OpenGL 1.2.1 specification and the
 *  extensions' texts say; then every command and name OpenGL 1.2 added,
 *  one by one (test_gl12_version.inc). The state machine (SheepRazor/src/opengl/gl_*.cpp)
 *  runs around a pretend guest, whose memory is a host buffer, and the
 *  software GPU of soft_gpu.h, so the pictures are read back with
 *  glReadPixels. Needs no emulator, no GPU and no SDL: tests/opengl/run.sh
 *  builds and runs it.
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
uint32 RAMBase = guest_base, RAMSize = 16 << 20;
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

static uint32 bytes(const std::vector<uint8> &v)
{
	const uint32 a = alloc((uint32)v.size() + 16);
	memcpy(Mac2HostAddr(a), v.data(), v.size());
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

static uint32 error() { return C(glGetError); }

static void check_error(const char *what, uint32 want)
{
	const uint32 got = error();
	checks++;
	if (got != want) {
		failures++;
		printf("FAIL  %s: error %#x, not %#x\n", what, got, want);
	} else if (verbose)
		printf("ok    %s\n", what);
}

static uint32 scratch;		// Guest memory for answers

static int get_int(uint32 pname, int i = 0)
{
	WriteMacInt32(scratch + 4 * i, 0xdeadbeef);
	C(glGetIntegerv, pname, scratch);
	return (int32)ReadMacInt32(scratch + 4 * i);
}

static int level_int(uint32 target, int level, uint32 pname)
{
	WriteMacInt32(scratch, 0xdeadbeef);
	C(glGetTexLevelParameteriv, target, level, pname, scratch);
	return (int32)ReadMacInt32(scratch);
}

static int tex_int(uint32 target, uint32 pname)
{
	WriteMacInt32(scratch, 0xdeadbeef);
	C(glGetTexParameteriv, target, pname, scratch);
	return (int32)ReadMacInt32(scratch);
}

// --- Pictures ---

const int W = 64, H = 48;

// The pixel at (x, y), y up, as 0xRRGGBB
static uint32 pixel(int x, int y)
{
	C(glPixelStorei, (uint32)GL_PACK_ALIGNMENT, 1);
	C(glReadPixels, x, y, 1, 1, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE, scratch);
	return ReadMacInt32(scratch) >> 8;
}

static bool close_to(uint32 a, uint32 b, int tolerance)
{
	for (int s = 0; s < 24; s += 8)
		if (abs((int)((a >> s) & 255) - (int)((b >> s) & 255)) > tolerance)
			return false;
	return true;
}

static void check_pixel(const char *what, int x, int y, uint32 want, int tolerance = 2)
{
	const uint32 got = pixel(x, y);
	checks++;
	if (!close_to(got, want, tolerance)) {
		failures++;
		printf("FAIL  %s: %06x at %d,%d, not %06x\n", what, got, x, y, want);
	} else if (verbose)
		printf("ok    %s\n", what);
}

static void clear()
{
	C(glClearColor, 0.0, 0.0, 0.0, 0.0);
	C(glClear, (uint32)GL_COLOR_BUFFER_BIT);
}

// A quad over the whole window with texture coordinates (s, t, r) from
// (0, 0, r) at the bottom left to (1, 1, r) at the top right
static void quad_r(float r)
{
	C(glBegin, (uint32)GL_QUADS);
	C(glTexCoord3f, 0.0, 0.0, r); C(glVertex2f, -1.0, -1.0);
	C(glTexCoord3f, 1.0, 0.0, r); C(glVertex2f, 1.0, -1.0);
	C(glTexCoord3f, 1.0, 1.0, r); C(glVertex2f, 1.0, 1.0);
	C(glTexCoord3f, 0.0, 1.0, r); C(glVertex2f, -1.0, 1.0);
	C(glEnd);
}

static uint32 new_texture()
{
	C(glGenTextures, 1, scratch);
	return ReadMacInt32(scratch);
}

// An image of w by h by d RGBA texels as bytes: texel (x, y, z) from f
static uint32 volume(int w, int h, int d, uint32 (*f)(int x, int y, int z))
{
	std::vector<uint8> b((size_t)w * h * d * 4);
	for (int z = 0; z < d; z++)
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++) {
				const uint32 rgba = f(x, y, z);
				uint8 *p = &b[(((size_t)z * h + y) * w + x) * 4];
				p[0] = rgba >> 24; p[1] = rgba >> 16; p[2] = rgba >> 8; p[3] = rgba;
			}
	return bytes(b);
}

// Slices of one colour each: red, green, blue, white (0xRRGGBBAA)
static uint32 slice_colour(int, int, int z)
{
	static const uint32 c[4] = {0xff0000ff, 0x00ff00ff, 0x0000ffff, 0xffffffff};
	return c[z & 3];
}

// Columns of one colour each, the same in every slice
static uint32 column_colour(int x, int, int)
{
	static const uint32 c[4] = {0xff0000ff, 0x00ff00ff, 0x0000ffff, 0xffffffff};
	return c[x & 3];
}

static void nearest(uint32 target)
{
	C(glTexParameteri, target, (uint32)GL_TEXTURE_MIN_FILTER, (uint32)GL_NEAREST);
	C(glTexParameteri, target, (uint32)GL_TEXTURE_MAG_FILTER, (uint32)GL_NEAREST);
}

#include "test_gl12_3d.inc"
#include "test_gl12_compressed.inc"
#include "test_gl12_secondary.inc"
#include "test_gl12_levels.inc"
#include "test_gl12_borders.inc"
#include "test_gl12_version.inc"

int main(int argc, char **argv)
{
	verbose = argc > 1 && !strcmp(argv[1], "-v");
	guest_memory = (uint8 *)calloc(RAMSize, 1);
	scratch = alloc(4096);

	Shared *shared = SharedNew();
	Format format;
	format.double_buffer = true;
	format.depth = 16;
	format.alpha = 8;
	ctx = ContextNew(shared, format);
	check("a context", ctx != NULL && ContextSetSize(ctx, W, H));
	C(glViewport, 0, 0, W, H);

	// The extensions named beyond Apple's, each with a space after it
	const std::string names = ExtensionString();
	for (const char *name : {"GL_ARB_texture_compression", "GL_EXT_texture_compression_s3tc", "GL_EXT_secondary_color",
			"GL_EXT_separate_specular_color", "GL_SGIS_texture_lod", "GL_EXT_texture3D", "GL_EXT_draw_range_elements",
			"GL_EXT_compiled_vertex_array", "GL_EXT_blend_logic_op", "GL_EXT_packed_pixels"})
		check(name, names.find(std::string(name) + " ") != std::string::npos);

	texture3d_tests();
	compressed_tests();
	secondary_tests();
	levels_tests();
	borders_tests();
	version12_tests();

	printf("gl12: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
