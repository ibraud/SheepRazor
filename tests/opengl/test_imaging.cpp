/*
 *  test_imaging.cpp - Tests of the imaging subset of the guest's OpenGL
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  OpenGL 1.2.1's imaging subset (GL_ARB_imaging) in the pixel transfer:
 *  colour tables, convolution, the colour matrix, the histogram and the
 *  minimum and maximum, against what sections 3.6.3, 3.6.5 and 6.1.6 to
 *  6.1.10 of the specification say. The numbers expected are worked out
 *  by hand from its formulas; each test says how. The state machine
 *  (SheepRazor/src/opengl/gl_*.cpp) runs around a pretend guest, whose
 *  memory is a host buffer, and the software GPU of soft_gpu.h, so the
 *  pictures are read back with glReadPixels. Needs no emulator, no GPU
 *  and no SDL: tests/opengl/run.sh builds and runs it.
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


#include "../../SheepRazor/src/opengl/gl_imaging.h"
#include <float.h>

namespace I = gl_imaging;
#define E(x) ((uint32)(x))

// --- Helpers ---

static void check_int(const char *what, long got, long want)
{
	checks++;
	if (got != want) {
		failures++;
		printf("FAIL  %s: %ld, not %ld\n", what, got, want);
	} else if (verbose)
		printf("ok    %s\n", what);
}

static void check_float(const char *what, float got, float want, float tolerance = 1e-5f)
{
	checks++;
	if (!(fabsf(got - want) <= tolerance)) {
		failures++;
		printf("FAIL  %s: %g, not %g\n", what, got, want);
	} else if (verbose)
		printf("ok    %s\n", what);
}

// n floats at 'at' against 'want'
static void check_floats(const char *what, uint32 at, std::initializer_list<float> want, float tolerance = 1e-5f)
{
	int i = 0;
	for (float w : want) {
		char name[200];
		snprintf(name, sizeof(name), "%s [%d]", what, i);
		check_float(name, get_float(at + 4 * i), w, tolerance);
		i++;
	}
}

static void check_bytes(const char *what, uint32 at, std::initializer_list<int> want)
{
	int i = 0;
	for (int w : want) {
		char name[200];
		snprintf(name, sizeof(name), "%s [%d]", what, i);
		check_int(name, ReadMacInt8(at + i), w & 255);
		i++;
	}
}

static void check_shorts(const char *what, uint32 at, std::initializer_list<int> want)
{
	int i = 0;
	for (int w : want) {
		char name[200];
		snprintf(name, sizeof(name), "%s [%d]", what, i);
		check_int(name, ReadMacInt16(at + 2 * i), w);
		i++;
	}
}

static float get_f(uint32 pname, int i = 0)
{
	C(glGetFloatv, pname, scratch);
	return get_float(scratch + 4 * i);
}

static int param_i(int f, uint32 target, uint32 pname, int i = 0)
{
	WriteMacInt32(scratch + 4 * i, 0xdeadbeef);
	call(f, {target, pname, scratch});
	return (int32)ReadMacInt32(scratch + 4 * i);
}

static float param_f(int f, uint32 target, uint32 pname, int i = 0)
{
	put_float(scratch + 4 * i, -12345.0f);
	call(f, {target, pname, scratch});
	return get_float(scratch + 4 * i);
}

static uint32 new_texture()
{
	C(glGenTextures, 1, scratch);
	return ReadMacInt32(scratch);
}

static void raster(int x, int y) { C(glRasterPos2i, x, y); }

static void transfer(uint32 pname, double v) { C(glPixelTransferf, pname, v); }

static const uint32 caps[8] = {I::COLOR_TABLE, I::POST_CONVOLUTION_COLOR_TABLE, I::POST_COLOR_MATRIX_COLOR_TABLE,
	I::CONVOLUTION_1D, I::CONVOLUTION_2D, I::SEPARABLE_2D, I::HISTOGRAM, I::MINMAX};

// Every stage off and every pixel mode as at the start, so that
// glReadPixels gives the picture as it is. Tables, filters and counts stay.
static void plain()
{
	for (uint32 cap : caps)
		C(glDisable, cap);
	C(glMatrixMode, E(I::MATRIX_MODE_COLOR));
	C(glLoadIdentity);
	C(glMatrixMode, E(GL_MODELVIEW));
	for (int k = 0; k < 4; k++) {
		transfer(I::POST_CONVOLUTION_RED_SCALE + k, 1.0);
		transfer(I::POST_CONVOLUTION_RED_BIAS + k, 0.0);
		transfer(I::POST_COLOR_MATRIX_RED_SCALE + k, 1.0);
		transfer(I::POST_COLOR_MATRIX_RED_BIAS + k, 0.0);
	}
	transfer(GL_RED_SCALE, 1.0);
	transfer(GL_RED_BIAS, 0.0);
	C(glPixelTransferi, E(GL_MAP_COLOR), 0);
	for (uint32 t = I::CONVOLUTION_1D; t <= I::SEPARABLE_2D; t++) {
		C(glConvolutionParameteri, t, E(I::CONVOLUTION_BORDER_MODE), E(I::REDUCE));
		C(glConvolutionParameterfv, t, E(I::CONVOLUTION_FILTER_SCALE), floats({1, 1, 1, 1}));
		C(glConvolutionParameterfv, t, E(I::CONVOLUTION_FILTER_BIAS), floats({0, 0, 0, 0}));
	}
	for (uint32 t = I::COLOR_TABLE; t <= I::POST_COLOR_MATRIX_COLOR_TABLE; t++) {
		C(glColorTableParameterfv, t, E(I::COLOR_TABLE_SCALE), floats({1, 1, 1, 1}));
		C(glColorTableParameterfv, t, E(I::COLOR_TABLE_BIAS), floats({0, 0, 0, 0}));
	}
}

// The pixel at (x, y) as 0xRRGGBBAA, read with every stage off
static uint32 pixel4(int x, int y)
{
	C(glReadPixels, x, y, 1, 1, E(GL_RGBA), E(GL_UNSIGNED_BYTE), scratch);
	return ReadMacInt32(scratch);
}

static void check_rgb(const char *what, int x, int y, uint32 want, int tolerance = 0)
{
	check_pixel(what, x, y, want, tolerance);
}

static void draw_bytes(int w, int h, uint32 format, const std::vector<uint8> &v)
{
	C(glDrawPixels, w, h, format, E(GL_UNSIGNED_BYTE), bytes(v));
}

static void draw_floats(int w, int h, uint32 format, std::initializer_list<float> v)
{
	C(glDrawPixels, w, h, format, E(GL_FLOAT), floats(v));
}

// A table of 256 entries that turns each of red, green and blue over: entry i is 255 - i
static void inverting_table(uint32 target)
{
	std::vector<uint8> t(256 * 3);
	for (int i = 0; i < 256; i++)
		t[3 * i] = t[3 * i + 1] = t[3 * i + 2] = (uint8)(255 - i);
	C(glColorTable, target, E(GL_RGB), 256, E(GL_RGB), E(GL_UNSIGNED_BYTE), bytes(t));
}

#define TABLE_I(target, pname) param_i(F_glGetColorTableParameteriv, target, pname)
#define CONV_I(target, pname) param_i(F_glGetConvolutionParameteriv, target, pname)
#define HIST_I(target, pname) param_i(F_glGetHistogramParameteriv, target, pname)


// --- The state at the start, and what is an error (3.6.3, tables 6.21 on) ---

static void start_tests()
{
	for (uint32 cap : caps) {
		check("a stage is off at the start", C(glIsEnabled, cap) == 0);
		C(glEnable, cap);
		check_error("glEnable of a stage", GL_NO_ERROR);
		check("glIsEnabled after glEnable", C(glIsEnabled, cap) == 1);
		C(glGetBooleanv, cap, scratch);
		check("glGetBooleanv of a stage", ReadMacInt8(scratch) == 1);
		C(glDisable, cap);
		check("glIsEnabled after glDisable", C(glIsEnabled, cap) == 0);
	}
	for (uint32 t = I::COLOR_TABLE; t <= I::POST_COLOR_MATRIX_COLOR_TABLE; t++) {
		check_int("a table's format at the start", TABLE_I(t, I::COLOR_TABLE_FORMAT), GL_RGBA);
		check_int("a table's width at the start", TABLE_I(t, I::COLOR_TABLE_WIDTH), 0);
		check_int("a table's red size at the start", TABLE_I(t, I::COLOR_TABLE_RED_SIZE), 0);
		check_float("a table's scale at the start", param_f(F_glGetColorTableParameterfv, t, I::COLOR_TABLE_SCALE, 3), 1);
		check_float("a table's bias at the start", param_f(F_glGetColorTableParameterfv, t, I::COLOR_TABLE_BIAS, 0), 0);
	}
	for (uint32 t = I::CONVOLUTION_1D; t <= I::SEPARABLE_2D; t++) {
		check_int("a filter's format at the start", CONV_I(t, I::CONVOLUTION_FORMAT), GL_RGBA);
		check_int("a filter's width at the start", CONV_I(t, I::CONVOLUTION_WIDTH), 0);
		check_int("a filter's border mode at the start", CONV_I(t, I::CONVOLUTION_BORDER_MODE), I::REDUCE);
		check_int("GL_MAX_CONVOLUTION_WIDTH", CONV_I(t, I::MAX_CONVOLUTION_WIDTH), I::MAX_FILTER_SIZE);
		check_float("a filter's scale at the start", param_f(F_glGetConvolutionParameterfv, t, I::CONVOLUTION_FILTER_SCALE, 2), 1);
		check_float("a filter's border colour at the start", param_f(F_glGetConvolutionParameterfv, t, I::CONVOLUTION_BORDER_COLOR, 1), 0);
	}
	check_int("the 2D filter's height at the start", CONV_I(I::CONVOLUTION_2D, I::CONVOLUTION_HEIGHT), 0);
	check_error("the queries so far", GL_NO_ERROR);
	CONV_I(I::CONVOLUTION_1D, I::CONVOLUTION_HEIGHT);
	check_error("the 1D filter has no height", GL_INVALID_ENUM);
	check_int("the histogram's width at the start", HIST_I(I::HISTOGRAM, I::HISTOGRAM_WIDTH), 0);
	check_int("the histogram's format at the start", HIST_I(I::HISTOGRAM, I::HISTOGRAM_FORMAT), GL_RGBA);
	check_int("the histogram's sink at the start", HIST_I(I::HISTOGRAM, I::HISTOGRAM_SINK), 0);
	check_int("the minimum and maximum's format at the start", param_i(F_glGetMinmaxParameteriv, I::MINMAX, I::MINMAX_FORMAT), GL_RGBA);
	check_int("its sink at the start", param_i(F_glGetMinmaxParameteriv, I::MINMAX, I::MINMAX_SINK), 0);
	check_int("the colour matrix stack's depth at the start", get_int(I::COLOR_MATRIX_STACK_DEPTH), 1);
	check_int("GL_MAX_COLOR_MATRIX_STACK_DEPTH", get_int(I::MAX_COLOR_MATRIX_STACK_DEPTH), I::COLOR_STACK_DEPTH);
	for (int k = 0; k < 4; k++) {
		check_float("the scale after convolution at the start", get_f(I::POST_CONVOLUTION_RED_SCALE + k), 1);
		check_float("the bias after convolution at the start", get_f(I::POST_CONVOLUTION_RED_BIAS + k), 0);
		check_float("the scale after the colour matrix at the start", get_f(I::POST_COLOR_MATRIX_RED_SCALE + k), 1);
		check_float("the bias after the colour matrix at the start", get_f(I::POST_COLOR_MATRIX_RED_BIAS + k), 0);
	}
	C(glGetFloatv, E(I::COLOR_MATRIX), scratch);
	check_floats("the colour matrix at the start", scratch, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
	check_error("the state at the start", GL_NO_ERROR);

	// glColorTable's errors
	const uint32 data = alloc(4096);
	C(glColorTable, E(GL_TEXTURE_2D), E(GL_RGB), 4, E(GL_RGB), E(GL_UNSIGNED_BYTE), data);
	check_error("glColorTable: no such table", GL_INVALID_ENUM);
	C(glColorTable, E(I::COLOR_TABLE), 4, 4, E(GL_RGBA), E(GL_UNSIGNED_BYTE), data);
	check_error("glColorTable: 4 is no internal format here", GL_INVALID_ENUM);
	C(glColorTable, E(I::COLOR_TABLE), E(GL_RGB), 3, E(GL_RGB), E(GL_UNSIGNED_BYTE), data);
	check_error("glColorTable: a width that is no power of two", GL_INVALID_VALUE);
	C(glColorTable, E(I::COLOR_TABLE), E(GL_RGB), -1, E(GL_RGB), E(GL_UNSIGNED_BYTE), data);
	check_error("glColorTable: a width below 0", GL_INVALID_VALUE);
	C(glColorTable, E(I::COLOR_TABLE), E(GL_RGB), 1 << 17, E(GL_RGB), E(GL_UNSIGNED_BYTE), data);
	check_error("glColorTable: too wide", I::TABLE_TOO_LARGE);
	C(glColorTable, E(I::COLOR_TABLE), E(GL_RGB), 4, E(GL_COLOR_INDEX), E(GL_UNSIGNED_BYTE), data);
	check_error("glColorTable: colour indices", GL_INVALID_ENUM);
	C(glColorTable, E(I::COLOR_TABLE), E(GL_RGB), 4, E(GL_RGB), E(GL_BITMAP), data);
	check_error("glColorTable: a bitmap", GL_INVALID_ENUM);
	C(glColorTable, E(I::COLOR_TABLE), E(GL_RGB), 4, E(GL_RGBA), E(GL_UNSIGNED_SHORT_5_6_5), data);
	check_error("glColorTable: a packed type with the wrong format", GL_INVALID_OPERATION);
	check_int("no error made a table", TABLE_I(I::COLOR_TABLE, I::COLOR_TABLE_WIDTH), 0);
	C(glColorTable, E(I::COLOR_TABLE), E(GL_RGB), 0, E(GL_RGB), E(GL_UNSIGNED_BYTE), data);
	check_error("glColorTable: a width of 0 is none", GL_NO_ERROR);

	// The proxies say what could be made
	C(glColorTable, E(I::PROXY_COLOR_TABLE), E(GL_RGB8), 16, E(GL_RGB), E(GL_UNSIGNED_BYTE), 0);
	check_error("glColorTable: the proxy", GL_NO_ERROR);
	check_int("the proxy's width", TABLE_I(I::PROXY_COLOR_TABLE, I::COLOR_TABLE_WIDTH), 16);
	check_int("the proxy's format", TABLE_I(I::PROXY_COLOR_TABLE, I::COLOR_TABLE_FORMAT), GL_RGB8);
	check_int("the proxy's red size", TABLE_I(I::PROXY_COLOR_TABLE, I::COLOR_TABLE_RED_SIZE), 32);
	check_int("the proxy's alpha size", TABLE_I(I::PROXY_COLOR_TABLE, I::COLOR_TABLE_ALPHA_SIZE), 0);
	check_int("the proxy left the table alone", TABLE_I(I::COLOR_TABLE, I::COLOR_TABLE_WIDTH), 0);
	C(glColorTable, E(I::PROXY_COLOR_TABLE), E(GL_RGB8), 1 << 17, E(GL_RGB), E(GL_UNSIGNED_BYTE), 0);
	check_error("glColorTable: the proxy, too wide, is no error", GL_NO_ERROR);
	check_int("the proxy's width then", TABLE_I(I::PROXY_COLOR_TABLE, I::COLOR_TABLE_WIDTH), 0);
	check_int("the proxy's format then", TABLE_I(I::PROXY_COLOR_TABLE, I::COLOR_TABLE_FORMAT), 0);
	C(glGetColorTable, E(I::PROXY_COLOR_TABLE), E(GL_RGB), E(GL_FLOAT), scratch);
	check_error("glGetColorTable: a proxy has no image", GL_INVALID_ENUM);
	param_f(F_glGetColorTableParameterfv, I::PROXY_COLOR_TABLE, I::COLOR_TABLE_SCALE);
	check_error("a proxy has no scale", GL_INVALID_ENUM);
	C(glColorTableParameterfv, E(I::PROXY_COLOR_TABLE), E(I::COLOR_TABLE_SCALE), floats({1, 1, 1, 1}));
	check_error("glColorTableParameterfv: a proxy", GL_INVALID_ENUM);
	C(glColorTableParameterfv, E(I::COLOR_TABLE), E(I::COLOR_TABLE_WIDTH), floats({1, 1, 1, 1}));
	check_error("glColorTableParameterfv: the width is not set so", GL_INVALID_ENUM);

	// Filters
	C(glConvolutionFilter2D, E(I::CONVOLUTION_1D), E(GL_RGB), 3, 3, E(GL_RGB), E(GL_UNSIGNED_BYTE), data);
	check_error("glConvolutionFilter2D: the 1D filter", GL_INVALID_ENUM);
	C(glConvolutionFilter2D, E(I::CONVOLUTION_2D), 3, 3, 3, E(GL_RGB), E(GL_UNSIGNED_BYTE), data);
	check_error("glConvolutionFilter2D: 3 is no internal format here", GL_INVALID_ENUM);
	C(glConvolutionFilter2D, E(I::CONVOLUTION_2D), E(GL_RGB), I::MAX_FILTER_SIZE + 1, 3, E(GL_RGB), E(GL_UNSIGNED_BYTE), data);
	check_error("glConvolutionFilter2D: too wide", GL_INVALID_VALUE);
	C(glConvolutionFilter2D, E(I::CONVOLUTION_2D), E(GL_RGB), 3, I::MAX_FILTER_SIZE + 1, E(GL_RGB), E(GL_UNSIGNED_BYTE), data);
	check_error("glConvolutionFilter2D: too high", GL_INVALID_VALUE);
	C(glConvolutionFilter2D, E(I::CONVOLUTION_2D), E(GL_RGB), 3, 3, E(GL_DEPTH_COMPONENT), E(GL_FLOAT), data);
	check_error("glConvolutionFilter2D: depths", GL_INVALID_ENUM);
	C(glConvolutionFilter1D, E(I::CONVOLUTION_2D), E(GL_RGB), 3, E(GL_RGB), E(GL_UNSIGNED_BYTE), data);
	check_error("glConvolutionFilter1D: the 2D filter", GL_INVALID_ENUM);
	C(glConvolutionFilter1D, E(I::CONVOLUTION_1D), E(GL_RGB), -1, E(GL_RGB), E(GL_UNSIGNED_BYTE), data);
	check_error("glConvolutionFilter1D: a width below 0", GL_INVALID_VALUE);
	C(glSeparableFilter2D, E(I::CONVOLUTION_2D), E(GL_RGB), 3, 3, E(GL_RGB), E(GL_UNSIGNED_BYTE), data, data);
	check_error("glSeparableFilter2D: the 2D filter", GL_INVALID_ENUM);
	C(glConvolutionParameteri, E(I::CONVOLUTION_2D), E(I::CONVOLUTION_BORDER_MODE), E(GL_REPEAT));
	check_error("glConvolutionParameteri: no such border mode", GL_INVALID_ENUM);
	C(glConvolutionParameterf, E(I::CONVOLUTION_2D), E(I::CONVOLUTION_FILTER_SCALE), 2.0);
	check_error("glConvolutionParameterf: a scale is four values", GL_INVALID_ENUM);
	C(glConvolutionParameteri, E(I::COLOR_TABLE), E(I::CONVOLUTION_BORDER_MODE), E(I::REDUCE));
	check_error("glConvolutionParameteri: no such filter", GL_INVALID_ENUM);
	C(glGetConvolutionFilter, E(I::SEPARABLE_2D), E(GL_RGB), E(GL_FLOAT), scratch);
	check_error("glGetConvolutionFilter: the separable filter", GL_INVALID_ENUM);
	C(glGetSeparableFilter, E(I::CONVOLUTION_2D), E(GL_RGB), E(GL_FLOAT), scratch, scratch, 0);
	check_error("glGetSeparableFilter: the 2D filter", GL_INVALID_ENUM);

	// The histogram and the minimum and maximum
	C(glHistogram, E(I::HISTOGRAM), 3, E(GL_RGB), 0);
	check_error("glHistogram: a width that is no power of two", GL_INVALID_VALUE);
	C(glHistogram, E(I::HISTOGRAM), 4, E(GL_INTENSITY), 0);
	check_error("glHistogram: intensity", GL_INVALID_ENUM);
	C(glHistogram, E(I::HISTOGRAM), 4, 3, 0);
	check_error("glHistogram: 3 is no internal format here", GL_INVALID_ENUM);
	C(glHistogram, E(I::MINMAX), 4, E(GL_RGB), 0);
	check_error("glHistogram: no such target", GL_INVALID_ENUM);
	C(glHistogram, E(I::HISTOGRAM), 1 << 17, E(GL_RGB), 0);
	check_error("glHistogram: too wide", I::TABLE_TOO_LARGE);
	C(glHistogram, E(I::PROXY_HISTOGRAM), 1 << 17, E(GL_RGB), 0);
	check_error("glHistogram: the proxy, too wide, is no error", GL_NO_ERROR);
	check_int("the proxy histogram's width then", HIST_I(I::PROXY_HISTOGRAM, I::HISTOGRAM_WIDTH), 0);
	C(glHistogram, E(I::PROXY_HISTOGRAM), 64, E(GL_LUMINANCE_ALPHA), 0);
	check_int("the proxy histogram's width", HIST_I(I::PROXY_HISTOGRAM, I::HISTOGRAM_WIDTH), 64);
	check_int("the proxy histogram's format", HIST_I(I::PROXY_HISTOGRAM, I::HISTOGRAM_FORMAT), GL_LUMINANCE_ALPHA);
	check_int("the proxy histogram's luminance size", HIST_I(I::PROXY_HISTOGRAM, I::HISTOGRAM_LUMINANCE_SIZE), 32);
	check_int("the proxy histogram's red size", HIST_I(I::PROXY_HISTOGRAM, I::HISTOGRAM_RED_SIZE), 0);
	check_int("the proxy left the histogram alone", HIST_I(I::HISTOGRAM, I::HISTOGRAM_WIDTH), 0);
	check_error("the proxy histogram", GL_NO_ERROR);
	HIST_I(I::PROXY_HISTOGRAM, I::HISTOGRAM_SINK);
	check_error("the proxy histogram has no sink", GL_INVALID_ENUM);
	C(glGetHistogram, E(I::PROXY_HISTOGRAM), 0, E(GL_RGB), E(GL_FLOAT), scratch);
	check_error("glGetHistogram: the proxy has no counts", GL_INVALID_ENUM);
	C(glGetHistogram, E(I::HISTOGRAM), 0, E(GL_RGB), E(GL_FLOAT), scratch);
	check_error("glGetHistogram: no entries is no error", GL_NO_ERROR);
	C(glResetHistogram, E(I::PROXY_HISTOGRAM));
	check_error("glResetHistogram: the proxy", GL_INVALID_ENUM);
	C(glMinmax, E(I::MINMAX), E(GL_INTENSITY8), 0);
	check_error("glMinmax: intensity", GL_INVALID_ENUM);
	C(glMinmax, E(I::HISTOGRAM), E(GL_RGB), 0);
	check_error("glMinmax: no such target", GL_INVALID_ENUM);
	C(glGetMinmax, E(I::MINMAX), 0, E(GL_COLOR_INDEX), E(GL_FLOAT), scratch);
	check_error("glGetMinmax: colour indices", GL_INVALID_ENUM);
	C(glResetMinmax, E(I::HISTOGRAM));
	check_error("glResetMinmax: no such target", GL_INVALID_ENUM);

	// Between glBegin and glEnd they are all GL_INVALID_OPERATION
	C(glBegin, E(GL_POINTS));
	C(glHistogram, E(I::HISTOGRAM), 4, E(GL_RGB), 0);
	C(glEnd);
	check_error("glHistogram between glBegin and glEnd", GL_INVALID_OPERATION);
	check_int("and it made no histogram", HIST_I(I::HISTOGRAM, I::HISTOGRAM_WIDTH), 0);
	C(glBegin, E(GL_POINTS));
	C(glColorTable, E(I::COLOR_TABLE), E(GL_RGB), 4, E(GL_RGB), E(GL_UNSIGNED_BYTE), data);
	C(glEnd);
	check_error("glColorTable between glBegin and glEnd", GL_INVALID_OPERATION);
	C(glBegin, E(GL_POINTS));
	C(glGetMinmax, E(I::MINMAX), 0, E(GL_RGB), E(GL_FLOAT), scratch);
	C(glEnd);
	check_error("glGetMinmax between glBegin and glEnd", GL_INVALID_OPERATION);
}


// --- Colour tables (3.6.3, 3.6.5 Color Table Lookup, 6.1.7) ---

static void table_tests()
{
	// A table's data: through its scale and bias, clamped. Bytes 0, 51, 102,
	// 255 of red are 0, 0.2, 0.4, 1; times 0.5 plus 0.25: 0.25, 0.35, 0.45,
	// 0.75. Green has bias 2 and is clamped to 1; blue is as given.
	C(glColorTableParameterfv, E(I::COLOR_TABLE), E(I::COLOR_TABLE_SCALE), floats({0.5f, 1, 1, 1}));
	C(glColorTableParameterfv, E(I::COLOR_TABLE), E(I::COLOR_TABLE_BIAS), floats({0.25f, 2, 0, 0}));
	C(glColorTable, E(I::COLOR_TABLE), E(GL_RGB), 4, E(GL_RGB), E(GL_UNSIGNED_BYTE),
		bytes({0, 9, 0, 51, 9, 51, 102, 9, 102, 255, 9, 255}));
	check_error("glColorTable", GL_NO_ERROR);
	check_int("the table's width", TABLE_I(I::COLOR_TABLE, I::COLOR_TABLE_WIDTH), 4);
	check_int("the table's format", TABLE_I(I::COLOR_TABLE, I::COLOR_TABLE_FORMAT), GL_RGB);
	check_int("the table's green size", TABLE_I(I::COLOR_TABLE, I::COLOR_TABLE_GREEN_SIZE), 32);
	check_int("the table's luminance size", TABLE_I(I::COLOR_TABLE, I::COLOR_TABLE_LUMINANCE_SIZE), 0);
	check_float("the table's scale", param_f(F_glGetColorTableParameterfv, I::COLOR_TABLE, I::COLOR_TABLE_SCALE, 0), 0.5f);
	check_int("the table's bias as an integer", param_i(F_glGetColorTableParameteriv, I::COLOR_TABLE, I::COLOR_TABLE_BIAS, 1), 2);
	C(glGetColorTable, E(I::COLOR_TABLE), E(GL_RGBA), E(GL_FLOAT), scratch);
	check_floats("glGetColorTable as floats: scaled, biased, clamped, alpha 1", scratch,
		{0.25f, 1, 0, 1, 0.35f, 1, 0.2f, 1, 0.45f, 1, 0.4f, 1, 0.75f, 1, 1, 1});
	// As unsigned shorts, 0.25 is 0.25 * 65535 + 0.5 = 16384.25: 16384; 0.75 is 49151.75: 49151
	C(glGetColorTable, E(I::COLOR_TABLE), E(GL_RED), E(GL_UNSIGNED_SHORT), scratch);
	check_shorts("glGetColorTable as unsigned shorts", scratch, {16384, 22937, 29491, 49151});

	// glColorSubTable: entries 1 and 2, through the same scale and bias
	C(glColorSubTable, E(I::COLOR_TABLE), 1, 2, E(GL_RGB), E(GL_FLOAT), floats({1, 0, 0.5f, 0, 0, 0.25f}));
	check_error("glColorSubTable", GL_NO_ERROR);
	C(glGetColorTable, E(I::COLOR_TABLE), E(GL_RGB), E(GL_FLOAT), scratch);
	check_floats("glColorSubTable's entries, and the others as they were", scratch,
		{0.25f, 1, 0, 0.75f, 1, 0.5f, 0.25f, 1, 0.25f, 0.75f, 1, 1});
	C(glColorSubTable, E(I::COLOR_TABLE), 3, 2, E(GL_RGB), E(GL_FLOAT), scratch);
	check_error("glColorSubTable past the end", GL_INVALID_VALUE);
	C(glColorSubTable, E(I::PROXY_COLOR_TABLE), 0, 1, E(GL_RGB), E(GL_FLOAT), scratch);
	check_error("glColorSubTable of a proxy", GL_INVALID_ENUM);
	plain();

	// What a query returns of each format (table 6.2): luminance as red, alpha 1 where there is none
	C(glColorTable, E(I::COLOR_TABLE), E(GL_LUMINANCE), 2, E(GL_RGBA), E(GL_FLOAT), floats({0.25f, 0.5f, 0.75f, 0.125f, 1, 0, 0, 0}));
	C(glGetColorTable, E(I::COLOR_TABLE), E(GL_RGBA), E(GL_FLOAT), scratch);
	check_floats("a luminance table: the red given, as red", scratch, {0.25f, 0, 0, 1, 1, 0, 0, 1});
	check_int("a luminance table's red size", TABLE_I(I::COLOR_TABLE, I::COLOR_TABLE_RED_SIZE), 0);
	check_int("a luminance table's luminance size", TABLE_I(I::COLOR_TABLE, I::COLOR_TABLE_LUMINANCE_SIZE), 32);
	C(glColorTable, E(I::COLOR_TABLE), E(GL_ALPHA), 2, E(GL_RGBA), E(GL_FLOAT), floats({0.25f, 0.5f, 0.75f, 0.125f, 1, 0, 0, 0.5f}));
	C(glGetColorTable, E(I::COLOR_TABLE), E(GL_RGBA), E(GL_FLOAT), scratch);
	check_floats("an alpha table", scratch, {0, 0, 0, 0.125f, 0, 0, 0, 0.5f});
	C(glColorTable, E(I::COLOR_TABLE), E(GL_INTENSITY), 2, E(GL_RGBA), E(GL_FLOAT), floats({0.25f, 0.5f, 0.75f, 0.125f, 1, 0, 0, 0.5f}));
	C(glGetColorTable, E(I::COLOR_TABLE), E(GL_RGBA), E(GL_FLOAT), scratch);
	check_floats("an intensity table", scratch, {0.25f, 0, 0, 1, 1, 0, 0, 1});
	check_int("an intensity table's intensity size", TABLE_I(I::COLOR_TABLE, I::COLOR_TABLE_INTENSITY_SIZE), 32);

	// Lookup: each of red, green and blue of (10, 200, 128) looks up entry
	// 255 - i of 256, so the pixel is (245, 55, 127)
	clear();
	inverting_table(I::COLOR_TABLE);
	C(glEnable, E(I::COLOR_TABLE));
	raster(10, 10);
	draw_bytes(1, 1, GL_RGB, {10, 200, 128});
	plain();
	check_rgb("glDrawPixels through a table", 10, 10, 0xf5377f);
	raster(12, 10);
	draw_bytes(1, 1, GL_RGB, {10, 200, 128});
	check_rgb("glDrawPixels with the table off", 12, 10, 0x0ac880);

	// The entry is the component times the width less one, the nearest. A
	// luminance table of 0, 0.2, 0.6, 1: red 0.4 is entry 1.2, so 1: 0.2
	// (51); green 0.5 is entry 1.5, so 2: 0.6 (153); blue 0.9 is entry 2.7,
	// so 3: 1 (255); alpha 0.4 stays (102).
	C(glColorTable, E(I::COLOR_TABLE), E(GL_LUMINANCE), 4, E(GL_LUMINANCE), E(GL_FLOAT), floats({0, 0.2f, 0.6f, 1}));
	C(glEnable, E(I::COLOR_TABLE));
	raster(14, 10);
	draw_floats(1, 1, GL_RGBA, {0.4f, 0.5f, 0.9f, 0.4f});
	plain();
	check_int("a luminance table: red, green and blue looked up, alpha not", pixel4(14, 10), 0x3399ff66);
	// An alpha table of 1, 0: alpha 0.2 is entry 0.2, so 0: 1; the colours stay
	C(glColorTable, E(I::COLOR_TABLE), E(GL_ALPHA), 2, E(GL_ALPHA), E(GL_FLOAT), floats({1, 0}));
	C(glEnable, E(I::COLOR_TABLE));
	raster(16, 10);
	draw_floats(1, 1, GL_RGBA, {0.4f, 0.6f, 0.8f, 0.2f});
	plain();
	check_int("an alpha table: alpha looked up, the colours not", pixel4(16, 10), 0x6699ccff);
	// An intensity table of 0.2, 0.8: every component looked up
	C(glColorTable, E(I::COLOR_TABLE), E(GL_INTENSITY), 2, E(GL_LUMINANCE), E(GL_FLOAT), floats({0.2f, 0.8f}));
	C(glEnable, E(I::COLOR_TABLE));
	raster(18, 10);
	draw_floats(1, 1, GL_RGBA, {0, 1, 0.4f, 0.6f});
	plain();
	check_int("an intensity table: all four looked up", pixel4(18, 10), 0x33cc33cc);
	// A component outside 0 to 1 is clamped for the lookup: red 0.6 with a
	// bias of 2 looks up the last entry
	inverting_table(I::COLOR_TABLE);
	C(glEnable, E(I::COLOR_TABLE));
	transfer(GL_RED_BIAS, 2.0);
	raster(20, 10);
	draw_floats(1, 1, GL_RGB, {0.6f, 0, 1});
	plain();
	check_rgb("a component above 1 looks up the last entry", 20, 10, 0x00ff00);
	// A table of no entries, enabled, changes nothing
	C(glColorTable, E(I::COLOR_TABLE), E(GL_RGB), 0, E(GL_RGB), E(GL_UNSIGNED_BYTE), 0);
	C(glEnable, E(I::COLOR_TABLE));
	raster(22, 10);
	draw_bytes(1, 1, GL_RGB, {10, 200, 128});
	plain();
	check_rgb("a table of no entries", 22, 10, 0x0ac880);

	// Colour indices become colours by glPixelMap, and then meet the table:
	// index 1 is (1, 0, 0), which the table turns over to (0, 1, 1)
	C(glPixelMapfv, 0x0C72, 2, floats({0, 1}));		// GL_PIXEL_MAP_I_TO_R
	C(glPixelMapfv, 0x0C73, 2, floats({1, 0}));
	C(glPixelMapfv, 0x0C74, 2, floats({0, 0}));
	C(glPixelMapfv, 0x0C75, 2, floats({1, 1}));
	inverting_table(I::COLOR_TABLE);
	C(glEnable, E(I::COLOR_TABLE));
	raster(24, 10);
	draw_bytes(1, 1, GL_COLOR_INDEX, {1});
	plain();
	check_rgb("colour indices through the table", 24, 10, 0x00ffff);

	// glReadPixels through the table: the picture stays, the values read are looked up
	C(glEnable, E(I::COLOR_TABLE));
	C(glReadPixels, 10, 10, 1, 1, E(GL_RGB), E(GL_UNSIGNED_BYTE), scratch);
	check_bytes("glReadPixels through a table", scratch, {10, 200, 128});
	// glCopyPixels through the table
	raster(26, 10);
	C(glCopyPixels, 12, 10, 1, 1, 0x1800);
	plain();
	check_rgb("glReadPixels left the picture alone", 10, 10, 0xf5377f);
	check_rgb("glCopyPixels through a table", 26, 10, 0xf5377f);

	// glCopyColorTable: the pixels (10, 10) and (11, 10) as a table's entries.
	// (11, 10) was cleared: black.
	C(glCopyColorTable, E(I::COLOR_TABLE), E(GL_RGB), 10, 10, 2);
	check_error("glCopyColorTable", GL_NO_ERROR);
	check_int("glCopyColorTable's width", TABLE_I(I::COLOR_TABLE, I::COLOR_TABLE_WIDTH), 2);
	C(glGetColorTable, E(I::COLOR_TABLE), E(GL_RGB), E(GL_UNSIGNED_BYTE), scratch);
	check_bytes("glCopyColorTable's entries", scratch, {0xf5, 0x37, 0x7f, 0, 0, 0});
	C(glCopyColorSubTable, E(I::COLOR_TABLE), 1, 12, 10, 1);
	C(glGetColorTable, E(I::COLOR_TABLE), E(GL_RGB), E(GL_UNSIGNED_BYTE), scratch);
	check_bytes("glCopyColorSubTable's entry", scratch, {0xf5, 0x37, 0x7f, 0x0a, 0xc8, 0x80});
	C(glCopyColorSubTable, E(I::COLOR_TABLE), 1, 12, 10, 2);
	check_error("glCopyColorSubTable past the end", GL_INVALID_VALUE);
	C(glCopyColorTable, E(I::COLOR_TABLE), E(GL_RGB), 10, 10, 3);
	check_error("glCopyColorTable: a width that is no power of two", GL_INVALID_VALUE);

	// A table in a display list keeps the data it was given when the list was made
	const uint32 data = bytes({255, 0, 0, 0, 255, 0});
	const uint32 list = C(glGenLists, 1);
	C(glColorTable, E(I::COLOR_TABLE), E(GL_RGB), 0, E(GL_RGB), E(GL_UNSIGNED_BYTE), 0);
	C(glNewList, list, E(GL_COMPILE));
	C(glColorTable, E(I::COLOR_TABLE), E(GL_RGB), 2, E(GL_RGB), E(GL_UNSIGNED_BYTE), data);
	C(glColorTableParameterfv, E(I::COLOR_TABLE), E(I::COLOR_TABLE_BIAS), floats({0, 0, 0.5f, 0}));
	C(glEndList);
	WriteMacInt8(data, 0);
	check_int("a list being made makes no table", TABLE_I(I::COLOR_TABLE, I::COLOR_TABLE_WIDTH), 0);
	C(glCallList, list);
	C(glGetColorTable, E(I::COLOR_TABLE), E(GL_RGB), E(GL_UNSIGNED_BYTE), scratch);
	// The bias of 0.5 on blue is set before the table is given its data when the list runs the second time only
	check_bytes("a table made by a list, from the data of then", scratch, {255, 0, 0, 0, 255, 0});
	check_float("a table's bias set by a list", param_f(F_glGetColorTableParameterfv, I::COLOR_TABLE, I::COLOR_TABLE_BIAS, 2), 0.5f);
	C(glDeleteLists, list, 1);
	plain();
	check_error("the table tests", GL_NO_ERROR);
}


// --- Convolution (3.6.3, 3.6.5 Convolution, 6.1.8) ---

// A w by h luminance filter from floats
static void filter_2d(int w, int h, std::initializer_list<float> v)
{
	C(glConvolutionFilter2D, E(I::CONVOLUTION_2D), E(GL_LUMINANCE), w, h, E(GL_LUMINANCE), E(GL_FLOAT), floats(v));
}

// The row 20, 100, 40 of grey, drawn at (x, y)
static void draw_row(int x, int y)
{
	raster(x, y);
	draw_bytes(3, 1, GL_LUMINANCE, {20, 100, 40});
}

static void convolution_tests()
{
	// GL_REDUCE: result (i, j) is the sum over the filter of image (i + n,
	// j + m) times filter (n, m), and the image is smaller by the filter's
	// size less one. A 4 by 4 image of grey (x + 4y) * 16 under a 3 by 3
	// filter of ninths: each result is the mean of a 3 by 3 block, which is
	// the block's middle pixel, (i + 1) + 4 (j + 1) times 16: 80, 96, 144, 160.
	clear();
	std::vector<uint8> image(16);
	for (int i = 0; i < 16; i++)
		image[i] = (uint8)(i * 16);
	const float ninth = 1.0f / 9;
	filter_2d(3, 3, {ninth, ninth, ninth, ninth, ninth, ninth, ninth, ninth, ninth});
	check_error("glConvolutionFilter2D", GL_NO_ERROR);
	check_int("the filter's width", CONV_I(I::CONVOLUTION_2D, I::CONVOLUTION_WIDTH), 3);
	check_int("the filter's height", CONV_I(I::CONVOLUTION_2D, I::CONVOLUTION_HEIGHT), 3);
	check_int("the filter's format", CONV_I(I::CONVOLUTION_2D, I::CONVOLUTION_FORMAT), GL_LUMINANCE);
	C(glEnable, E(I::CONVOLUTION_2D));
	raster(10, 10);
	draw_bytes(4, 4, GL_LUMINANCE, image);
	plain();
	check_rgb("GL_REDUCE: a mean filter, (0, 0)", 10, 10, 0x505050);
	check_rgb("GL_REDUCE: (1, 0)", 11, 10, 0x606060);
	check_rgb("GL_REDUCE: (0, 1)", 10, 11, 0x909090);
	check_rgb("GL_REDUCE: (1, 1)", 11, 11, 0xa0a0a0);
	check_rgb("GL_REDUCE: the image is 2 wide", 12, 10, 0);
	check_rgb("GL_REDUCE: and 2 high", 10, 12, 0);
	check_int("a luminance filter leaves alpha as it was", pixel4(10, 10) & 255, 255);

	// The filter is not turned over: a filter of 0, 1 gives image (i + 1)
	clear();
	filter_2d(2, 1, {0, 1});
	C(glEnable, E(I::CONVOLUTION_2D));
	draw_row(10, 10);
	plain();
	check_rgb("a filter of 0, 1: the pixel to the right", 10, 10, 0x646464);
	check_rgb("a filter of 0, 1: the second", 11, 10, 0x282828);
	check_rgb("a filter of 0, 1: one pixel fewer", 12, 10, 0);
	// And upwards: a filter one wide and two high, 0 below 1, gives image (j + 1)
	filter_2d(1, 2, {0, 1});
	C(glEnable, E(I::CONVOLUTION_2D));
	raster(20, 10);
	draw_bytes(1, 3, GL_LUMINANCE, {20, 100, 40});
	plain();
	check_rgb("a filter of 0 below 1: the pixel above", 20, 10, 0x646464);
	check_rgb("a filter of 0 below 1: the second", 20, 11, 0x282828);
	check_rgb("a filter of 0 below 1: one row fewer", 20, 12, 0);
	// A filter larger than the image leaves no image, and is no error
	filter_2d(2, 1, {0, 1});
	C(glEnable, E(I::CONVOLUTION_2D));
	raster(30, 10);
	draw_bytes(1, 1, GL_LUMINANCE, {200});
	check_error("a filter larger than the image", GL_NO_ERROR);
	plain();
	check_rgb("a filter larger than the image draws nothing", 30, 10, 0);

	// GL_CONSTANT_BORDER: the image is as large as it was, the filter is
	// centred (its middle is at half its width, rounded down) and what is
	// past the image's edges is the border colour, (0.2, 0.4, 0) = (51, 102, 0).
	// Ones over 20, 100, 40: red 51 + 20 + 100 = 171, 160, 100 + 40 + 51 = 191;
	// green 102 + 120 = 222, 160, 140 + 102 = 242; blue 120, 160, 140.
	clear();
	filter_2d(3, 1, {1, 1, 1});
	C(glConvolutionParameteri, E(I::CONVOLUTION_2D), E(I::CONVOLUTION_BORDER_MODE), E(I::CONSTANT_BORDER));
	C(glConvolutionParameterfv, E(I::CONVOLUTION_2D), E(I::CONVOLUTION_BORDER_COLOR), floats({0.2f, 0.4f, 0, 0}));
	check_int("the border mode set", CONV_I(I::CONVOLUTION_2D, I::CONVOLUTION_BORDER_MODE), I::CONSTANT_BORDER);
	C(glEnable, E(I::CONVOLUTION_2D));
	draw_row(10, 10);
	plain();
	check_rgb("GL_CONSTANT_BORDER: the left pixel", 10, 10, 0xabde78);
	check_rgb("GL_CONSTANT_BORDER: the middle", 11, 10, 0xa0a0a0);
	check_rgb("GL_CONSTANT_BORDER: the right pixel", 12, 10, 0xbff28c);
	// A filter of 1, 0 has its middle at 1: the result is the pixel to the left, the border colour at the left edge
	filter_2d(2, 1, {1, 0});
	C(glConvolutionParameteri, E(I::CONVOLUTION_2D), E(I::CONVOLUTION_BORDER_MODE), E(I::CONSTANT_BORDER));
	C(glEnable, E(I::CONVOLUTION_2D));
	draw_row(20, 10);
	plain();
	check_rgb("GL_CONSTANT_BORDER, a filter two wide: the border colour first", 20, 10, 0x336600);
	check_rgb("then the first pixel", 21, 10, 0x141414);
	check_rgb("then the second", 22, 10, 0x646464);

	// GL_REPLICATE_BORDER: past the edges the image's own edge pixels:
	// 20 + 20 + 100 = 140, 160, 100 + 40 + 40 = 180
	filter_2d(3, 1, {1, 1, 1});
	C(glConvolutionParameteri, E(I::CONVOLUTION_2D), E(I::CONVOLUTION_BORDER_MODE), E(I::REPLICATE_BORDER));
	C(glEnable, E(I::CONVOLUTION_2D));
	draw_row(30, 10);
	plain();
	check_rgb("GL_REPLICATE_BORDER: the left pixel", 30, 10, 0x8c8c8c);
	check_rgb("GL_REPLICATE_BORDER: the middle", 31, 10, 0xa0a0a0);
	check_rgb("GL_REPLICATE_BORDER: the right pixel", 32, 10, 0xb4b4b4);

	// The separable filter: row 1, 2 and column 1, 3 over a 2 by 2 image of
	// 10, 20 below 5, 8: 10 * 1 * 1 + 20 * 2 * 1 + 5 * 1 * 3 + 8 * 2 * 3 = 113
	clear();
	C(glSeparableFilter2D, E(I::SEPARABLE_2D), E(GL_LUMINANCE), 2, 2, E(GL_LUMINANCE), E(GL_FLOAT), floats({1, 2}), floats({1, 3}));
	check_error("glSeparableFilter2D", GL_NO_ERROR);
	check_int("the separable filter's width", CONV_I(I::SEPARABLE_2D, I::CONVOLUTION_WIDTH), 2);
	check_int("the separable filter's height", CONV_I(I::SEPARABLE_2D, I::CONVOLUTION_HEIGHT), 2);
	C(glEnable, E(I::SEPARABLE_2D));
	raster(10, 10);
	draw_bytes(2, 2, GL_LUMINANCE, {10, 20, 5, 8});
	plain();
	check_rgb("the separable filter", 10, 10, 0x717171);
	check_rgb("the separable filter: one pixel", 11, 10, 0);
	C(glGetSeparableFilter, E(I::SEPARABLE_2D), E(GL_LUMINANCE), E(GL_FLOAT), scratch, scratch + 64, 0);
	check_floats("glGetSeparableFilter's row", scratch, {1, 2});
	check_floats("glGetSeparableFilter's column", scratch + 64, {1, 3});
	// With both on, the 2D filter is the one met
	filter_2d(2, 1, {0, 1});
	C(glEnable, E(I::CONVOLUTION_2D));
	C(glEnable, E(I::SEPARABLE_2D));
	draw_row(20, 10);
	plain();
	check_rgb("the 2D filter comes before the separable one", 20, 10, 0x646464);
	check_rgb("the 2D filter comes before the separable one: the row is still there", 21, 10, 0x282828);
	// The 1D filter is for the images of 1D textures only
	C(glConvolutionFilter1D, E(I::CONVOLUTION_1D), E(GL_LUMINANCE), 2, E(GL_LUMINANCE), E(GL_FLOAT), floats({0, 1}));
	C(glEnable, E(I::CONVOLUTION_1D));
	draw_row(30, 10);
	plain();
	check_rgb("glDrawPixels does not meet the 1D filter", 32, 10, 0x282828);

	// The scale and bias after convolution, which are not applied without
	// one: 100, 40 with red halved and green given 0.2 (51) more
	clear();
	filter_2d(2, 1, {0, 1});
	C(glEnable, E(I::CONVOLUTION_2D));
	transfer(I::POST_CONVOLUTION_RED_SCALE, 0.5);
	transfer(I::POST_CONVOLUTION_GREEN_BIAS, 0.2);
	check_float("the scale after convolution set", get_f(I::POST_CONVOLUTION_RED_SCALE), 0.5f);
	check_float("the bias after convolution set", get_f(I::POST_CONVOLUTION_GREEN_BIAS), 0.2f);
	draw_row(10, 10);
	C(glDisable, E(I::CONVOLUTION_2D));
	draw_row(20, 10);
	plain();
	check_rgb("the scale and bias after convolution", 10, 10, 0x329764);
	check_rgb("the scale and bias after convolution, the second pixel", 11, 10, 0x145b28);
	check_rgb("without convolution they are not applied", 20, 10, 0x141414);

	// A filter's data: through its scale and bias, not clamped. (0.5, -1, 3)
	// and (0, 0.25, 1) with red doubled and green given 0.5 more.
	C(glConvolutionParameterfv, E(I::CONVOLUTION_1D), E(I::CONVOLUTION_FILTER_SCALE), floats({2, 1, 1, 1}));
	C(glConvolutionParameterfv, E(I::CONVOLUTION_1D), E(I::CONVOLUTION_FILTER_BIAS), floats({0, 0.5f, 0, 0}));
	C(glConvolutionFilter1D, E(I::CONVOLUTION_1D), E(GL_RGB), 2, E(GL_RGB), E(GL_FLOAT), floats({0.5f, -1, 3, 0, 0.25f, 1}));
	check_int("the 1D filter's format", CONV_I(I::CONVOLUTION_1D, I::CONVOLUTION_FORMAT), GL_RGB);
	check_float("the 1D filter's scale", param_f(F_glGetConvolutionParameterfv, I::CONVOLUTION_1D, I::CONVOLUTION_FILTER_SCALE, 0), 2);
	C(glGetConvolutionFilter, E(I::CONVOLUTION_1D), E(GL_RGBA), E(GL_FLOAT), scratch);
	check_floats("glGetConvolutionFilter as floats: not clamped, alpha 1", scratch, {1, -0.5f, 3, 1, 0, 0.75f, 1, 1});
	// As signed bytes (table 4.7: (255 c - 1) / 2, c held to -1 to 1): 1 is
	// 127, -0.5 is -64.25: -64, 3 is 127; 0 is -0.5: 0, 0.75 is 95.1: 95
	C(glGetConvolutionFilter, E(I::CONVOLUTION_1D), E(GL_RGB), E(GL_BYTE), scratch);
	check_bytes("glGetConvolutionFilter as signed bytes", scratch, {127, -64, 127, 0, 95, 127});
	// The border colour as integers: the greatest is 1
	C(glConvolutionParameteriv, E(I::CONVOLUTION_1D), E(I::CONVOLUTION_BORDER_COLOR), alloc(16));
	WriteMacInt32(scratch + 256, 0x7fffffff);
	WriteMacInt32(scratch + 260, 0);
	WriteMacInt32(scratch + 264, 0x80000000);
	WriteMacInt32(scratch + 268, 0x7fffffff);
	C(glConvolutionParameteriv, E(I::CONVOLUTION_1D), E(I::CONVOLUTION_BORDER_COLOR), scratch + 256);
	C(glGetConvolutionParameterfv, E(I::CONVOLUTION_1D), E(I::CONVOLUTION_BORDER_COLOR), scratch);
	check_floats("the border colour given as integers", scratch, {1, 0, -1, 1});
	check_int("the border colour asked as integers", param_i(F_glGetConvolutionParameteriv, I::CONVOLUTION_1D, I::CONVOLUTION_BORDER_COLOR, 0), 0x7fffffff);
	C(glConvolutionParameterfv, E(I::CONVOLUTION_1D), E(I::CONVOLUTION_BORDER_MODE), floats({(float)I::REPLICATE_BORDER}));
	check_int("the border mode given as a float", CONV_I(I::CONVOLUTION_1D, I::CONVOLUTION_BORDER_MODE), I::REPLICATE_BORDER);
	plain();

	// A filter of no width gives zeros
	clear();
	filter_2d(0, 1, {0});
	C(glEnable, E(I::CONVOLUTION_2D));
	raster(10, 10);
	draw_bytes(1, 1, GL_RGB, {10, 200, 128});
	plain();
	check_int("a filter of no width: zeros, and alpha as it was", pixel4(10, 10), 0x000000ff);

	// glCopyConvolutionFilter2D: one pixel of the picture as a filter
	clear();
	raster(10, 10);
	draw_bytes(1, 1, GL_RGB, {51, 200, 128});
	C(glCopyConvolutionFilter2D, E(I::CONVOLUTION_2D), E(GL_LUMINANCE), 10, 10, 1, 1);
	check_error("glCopyConvolutionFilter2D", GL_NO_ERROR);
	C(glGetConvolutionFilter, E(I::CONVOLUTION_2D), E(GL_LUMINANCE), E(GL_FLOAT), scratch);
	check_float("glCopyConvolutionFilter2D: the red as luminance", get_float(scratch), 0.2f);
	C(glCopyConvolutionFilter1D, E(I::CONVOLUTION_1D), E(GL_RGB), 10, 10, 2);
	C(glGetConvolutionFilter, E(I::CONVOLUTION_1D), E(GL_RGB), E(GL_UNSIGNED_BYTE), scratch);
	check_bytes("glCopyConvolutionFilter1D", scratch, {51, 200, 128, 0, 0, 0});
	C(glCopyConvolutionFilter2D, E(I::CONVOLUTION_2D), E(GL_LUMINANCE), 10, 10, 1, I::MAX_FILTER_SIZE + 1);
	check_error("glCopyConvolutionFilter2D: too high", GL_INVALID_VALUE);

	// glReadPixels: what convolution leaves is what is written. A 4 by 4
	// read under a 3 by 3 filter writes 2 by 2 pixels.
	filter_2d(3, 3, {0, 0, 0, 0, 1, 0, 0, 0, 0});
	C(glEnable, E(I::CONVOLUTION_2D));
	memset(Mac2HostAddr(scratch), 0xaa, 64);
	C(glReadPixels, 8, 8, 4, 4, E(GL_RGB), E(GL_UNSIGNED_BYTE), scratch);
	plain();
	// The filter picks the middle of each 3 by 3 block: pixel (9 + i, 9 + j); (10, 10) is the one drawn
	check_bytes("glReadPixels under a filter: two rows of two pixels", scratch, {0, 0, 0, 0, 0, 0, 0, 0, 0, 51, 200, 128, 0xaa});
	check_error("the convolution tests", GL_NO_ERROR);
}


// --- The colour matrix (3.6.3, 3.6.5 Color Matrix Transformation, 6.1.6) ---

static void matrix_tests()
{
	clear();
	C(glMatrixMode, E(I::MATRIX_MODE_COLOR));
	check_error("glMatrixMode(GL_COLOR)", GL_NO_ERROR);
	check_int("GL_MATRIX_MODE", get_int(GL_MATRIX_MODE), I::MATRIX_MODE_COLOR);
	// Red and blue changed over
	C(glLoadMatrixf, floats({0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 1}));
	C(glGetFloatv, E(I::COLOR_MATRIX), scratch);
	check_floats("GL_COLOR_MATRIX", scratch, {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 1});
	C(glMatrixMode, E(GL_MODELVIEW));
	C(glGetFloatv, E(GL_MODELVIEW_MATRIX), scratch);
	check_floats("the modelview matrix is not the colour matrix", scratch, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
	raster(10, 10);
	draw_bytes(1, 1, GL_RGB, {10, 20, 30});
	plain();
	check_rgb("the colour matrix: red and blue changed over", 10, 10, 0x1e140a);

	// The fourth column is what alpha adds: red is red + 0.2 alpha = 0.2 + 0.2 = 0.4 (102)
	C(glMatrixMode, E(I::MATRIX_MODE_COLOR));
	C(glTranslatef, 0.2, 0.0, 0.0);
	C(glMatrixMode, E(GL_MODELVIEW));
	raster(12, 10);
	draw_floats(1, 1, GL_RGBA, {0.2f, 0.4f, 0.6f, 1});
	plain();
	check_rgb("the colour matrix: alpha into red", 12, 10, 0x666699);

	// The scale and bias after it, with no matrix: red 0.4 * 0.5 + 0.4 = 0.6 (153)
	transfer(I::POST_COLOR_MATRIX_RED_SCALE, 0.5);
	transfer(I::POST_COLOR_MATRIX_RED_BIAS, 0.4);
	check_float("the scale after the colour matrix set", get_f(I::POST_COLOR_MATRIX_RED_SCALE), 0.5f);
	raster(14, 10);
	draw_floats(1, 1, GL_RGB, {0.4f, 0.4f, 0.4f});
	plain();
	check_rgb("the scale and bias after the colour matrix", 14, 10, 0x996666);

	// Nothing is clamped before the matrix: red 0.3 with a bias of -0.5 is
	// -0.2, which a matrix of -2 for red makes 0.4 (102)
	C(glMatrixMode, E(I::MATRIX_MODE_COLOR));
	C(glScalef, -2.0, 1.0, 1.0);
	C(glMatrixMode, E(GL_MODELVIEW));
	transfer(GL_RED_BIAS, -0.5);
	raster(16, 10);
	draw_floats(1, 1, GL_RGB, {0.3f, 0, 0});
	plain();
	check_rgb("a colour below 0 reaches the colour matrix", 16, 10, 0x660000);

	// The stack
	C(glMatrixMode, E(I::MATRIX_MODE_COLOR));
	for (int i = 1; i < I::COLOR_STACK_DEPTH; i++)
		C(glPushMatrix);
	check_error("glPushMatrix to the stack's depth", GL_NO_ERROR);
	check_int("GL_COLOR_MATRIX_STACK_DEPTH", get_int(I::COLOR_MATRIX_STACK_DEPTH), I::COLOR_STACK_DEPTH);
	C(glPushMatrix);
	check_error("glPushMatrix past it", GL_STACK_OVERFLOW);
	C(glScalef, 0.5, 0.5, 0.5);
	for (int i = 1; i < I::COLOR_STACK_DEPTH; i++)
		C(glPopMatrix);
	check_error("glPopMatrix back", GL_NO_ERROR);
	C(glPopMatrix);
	check_error("glPopMatrix past the first", GL_STACK_UNDERFLOW);
	C(glMatrixMode, E(GL_MODELVIEW));
	// The matrix popped to is the identity again: a picture goes by the plain path
	raster(18, 10);
	draw_bytes(1, 1, GL_RGB, {10, 20, 30});
	check_rgb("the matrix popped to", 18, 10, 0x0a141e);
	check_error("the colour matrix tests", GL_NO_ERROR);
}


// --- The histogram and the minimum and maximum (3.6.3, 3.6.5, 6.1.9, 6.1.10) ---

static void histogram_tests()
{
	// Four entries of red, green and blue. Reds 0, 85, 170, 255 are entries
	// 0 to 3 (the component times 3, the nearest); green 255 is entry 3
	// four times, blue 0 entry 0 four times.
	clear();
	C(glHistogram, E(I::HISTOGRAM), 4, E(GL_RGB), 0);
	check_error("glHistogram", GL_NO_ERROR);
	check_int("the histogram's width", HIST_I(I::HISTOGRAM, I::HISTOGRAM_WIDTH), 4);
	check_int("the histogram's format", HIST_I(I::HISTOGRAM, I::HISTOGRAM_FORMAT), GL_RGB);
	check_int("the histogram's red size", HIST_I(I::HISTOGRAM, I::HISTOGRAM_RED_SIZE), 32);
	check_int("the histogram's alpha size", HIST_I(I::HISTOGRAM, I::HISTOGRAM_ALPHA_SIZE), 0);
	C(glEnable, E(I::HISTOGRAM));
	raster(10, 10);
	draw_bytes(2, 2, GL_RGB, {0, 255, 0, 85, 255, 0, 170, 255, 0, 255, 255, 0});
	plain();
	check_rgb("the histogram lets the pixels by", 11, 11, 0xffff00);
	C(glGetHistogram, E(I::HISTOGRAM), 0, E(GL_RGB), E(GL_UNSIGNED_SHORT), scratch);
	check_shorts("glGetHistogram", scratch, {1, 0, 4, 1, 0, 0, 1, 0, 0, 1, 4, 0});
	// As floats with an alpha the histogram does not have: 1 (table 6.2)
	C(glGetHistogram, E(I::HISTOGRAM), 1, E(GL_RGBA), E(GL_FLOAT), scratch);
	check_floats("glGetHistogram as floats", scratch, {1, 0, 4, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 4, 0, 1});
	C(glGetHistogram, E(I::HISTOGRAM), 0, E(GL_RGB), E(GL_UNSIGNED_SHORT), scratch);
	check_shorts("glGetHistogram after one that reset it", scratch, {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});

	// A count is the number it is, held to what the type takes: 300 black
	// pixels are 300 as a short and 255 as a byte
	C(glEnable, E(I::HISTOGRAM));
	raster(0, 20);
	draw_bytes(20, 15, GL_RGB, std::vector<uint8>(900, 0));
	plain();
	C(glGetHistogram, E(I::HISTOGRAM), 0, E(GL_RED), E(GL_UNSIGNED_SHORT), scratch);
	check_shorts("300 pixels counted, as shorts", scratch, {300, 0, 0, 0});
	C(glGetHistogram, E(I::HISTOGRAM), 0, E(GL_RED), E(GL_UNSIGNED_BYTE), scratch);
	check_bytes("300 pixels counted, as bytes", scratch, {255, 0, 0, 0});
	C(glResetHistogram, E(I::HISTOGRAM));
	C(glGetHistogram, E(I::HISTOGRAM), 0, E(GL_RED), E(GL_UNSIGNED_SHORT), scratch);
	check_shorts("glResetHistogram", scratch, {0, 0, 0, 0});

	// An invalid raster position: nothing is drawn, and nothing counted (3.6.4)
	C(glEnable, E(I::HISTOGRAM));
	raster(-1000, 10);
	draw_bytes(1, 1, GL_RGB, {255, 255, 255});
	// glReadPixels and glCopyPixels count too: one black pixel read
	C(glReadPixels, 40, 40, 1, 1, E(GL_RGB), E(GL_UNSIGNED_BYTE), scratch + 512);
	plain();
	C(glGetHistogram, E(I::HISTOGRAM), 1, E(GL_RGB), E(GL_UNSIGNED_SHORT), scratch);
	check_shorts("an invalid raster position counts nothing; glReadPixels counts", scratch, {1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0});

	// A luminance histogram counts the red, and that alone
	C(glHistogram, E(I::HISTOGRAM), 4, E(GL_LUMINANCE), 0);
	check_int("a luminance histogram's luminance size", HIST_I(I::HISTOGRAM, I::HISTOGRAM_LUMINANCE_SIZE), 32);
	check_int("a luminance histogram's red size", HIST_I(I::HISTOGRAM, I::HISTOGRAM_RED_SIZE), 0);
	C(glEnable, E(I::HISTOGRAM));
	raster(10, 10);
	draw_bytes(1, 1, GL_RGB, {255, 0, 0});
	plain();
	C(glGetHistogram, E(I::HISTOGRAM), 0, E(GL_RGB), E(GL_UNSIGNED_SHORT), scratch);
	check_shorts("a luminance histogram", scratch, {0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0});
	C(glGetHistogram, E(I::HISTOGRAM), 0, E(GL_LUMINANCE), E(GL_UNSIGNED_SHORT), scratch);
	check_shorts("a luminance histogram as luminance", scratch, {0, 0, 0, 1});

	// The minimum and maximum see the colours as they come, not clamped:
	// reds 0.25 and 0.5 under a scale of 3 are 0.75 and 1.5
	C(glMinmax, E(I::MINMAX), E(GL_RGBA), 0);
	check_error("glMinmax", GL_NO_ERROR);
	C(glGetMinmax, E(I::MINMAX), 0, E(GL_RGBA), E(GL_FLOAT), scratch);
	check_floats("the minimum and maximum at the start", scratch, {FLT_MAX, FLT_MAX, FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX, -FLT_MAX, -FLT_MAX}, 0);
	C(glEnable, E(I::MINMAX));
	transfer(GL_RED_SCALE, 3.0);
	clear();
	raster(10, 10);
	draw_floats(2, 1, GL_RGBA, {0.25f, 0.5f, 0.75f, 1, 0.5f, 0.125f, 0.75f, 0.5f});
	plain();
	check_rgb("the minimum and maximum let the pixels by, clamped at the end", 11, 10, 0xff20bf, 1);
	C(glGetMinmax, E(I::MINMAX), 0, E(GL_RGBA), E(GL_FLOAT), scratch);
	check_floats("glGetMinmax", scratch, {0.75f, 0.125f, 0.75f, 0.5f, 1.5f, 0.5f, 0.75f, 1}, 0);
	// As unsigned bytes: 0.75 is 191.75: 191; 1.5 is held to 1: 255
	C(glGetMinmax, E(I::MINMAX), 1, E(GL_RED), E(GL_UNSIGNED_BYTE), scratch);
	check_bytes("glGetMinmax as bytes", scratch, {191, 255});
	C(glGetMinmax, E(I::MINMAX), 0, E(GL_RED), E(GL_FLOAT), scratch);
	check_floats("glGetMinmax after one that reset it", scratch, {FLT_MAX, -FLT_MAX}, 0);
	// A luminance one keeps the red; what it lacks is 0, and alpha 1
	C(glMinmax, E(I::MINMAX), E(GL_LUMINANCE), 0);
	check_int("GL_MINMAX_FORMAT", param_i(F_glGetMinmaxParameteriv, I::MINMAX, I::MINMAX_FORMAT), GL_LUMINANCE);
	C(glEnable, E(I::MINMAX));
	raster(10, 10);
	draw_floats(1, 1, GL_RGBA, {0.25f, 0.5f, 0.75f, 0.5f});
	plain();
	C(glGetMinmax, E(I::MINMAX), 0, E(GL_RGBA), E(GL_FLOAT), scratch);
	check_floats("a luminance minimum and maximum", scratch, {0.25f, 0, 0, 1, 0.25f, 0, 0, 1}, 0);
	C(glResetMinmax, E(I::MINMAX));
	C(glGetMinmax, E(I::MINMAX), 0, E(GL_RED), E(GL_FLOAT), scratch);
	check_floats("glResetMinmax", scratch, {FLT_MAX, -FLT_MAX}, 0);

	// A histogram that is a sink: the pixels are counted and go no further.
	// Nothing is drawn, and the minimum and maximum, which come after, see nothing.
	clear();
	C(glHistogram, E(I::HISTOGRAM), 2, E(GL_RGB), 1);
	check_int("GL_HISTOGRAM_SINK", HIST_I(I::HISTOGRAM, I::HISTOGRAM_SINK), 1);
	C(glMinmax, E(I::MINMAX), E(GL_RGB), 0);
	C(glEnable, E(I::HISTOGRAM));
	C(glEnable, E(I::MINMAX));
	raster(10, 10);
	draw_bytes(1, 1, GL_RGB, {255, 255, 255});
	memset(Mac2HostAddr(scratch + 512), 0xaa, 4);
	C(glReadPixels, 40, 40, 1, 1, E(GL_RGB), E(GL_UNSIGNED_BYTE), scratch + 512);
	plain();
	check_rgb("a sink draws nothing", 10, 10, 0);
	check_bytes("a sink returns nothing to glReadPixels", scratch + 512, {0xaa, 0xaa, 0xaa});
	C(glGetHistogram, E(I::HISTOGRAM), 0, E(GL_RED), E(GL_UNSIGNED_SHORT), scratch);
	check_shorts("a sink counts", scratch, {1, 1});
	C(glGetMinmax, E(I::MINMAX), 0, E(GL_RED), E(GL_FLOAT), scratch);
	check_floats("the minimum and maximum after a sink", scratch, {FLT_MAX, -FLT_MAX}, 0);
	// The minimum and maximum as a sink
	C(glHistogram, E(I::HISTOGRAM), 2, E(GL_RGB), 0);
	C(glMinmax, E(I::MINMAX), E(GL_RGB), 1);
	check_int("GL_MINMAX_SINK", param_i(F_glGetMinmaxParameteriv, I::MINMAX, I::MINMAX_SINK), 1);
	C(glEnable, E(I::MINMAX));
	raster(10, 10);
	draw_bytes(1, 1, GL_RGB, {255, 255, 255});
	plain();
	check_rgb("the minimum and maximum as a sink draw nothing", 10, 10, 0);
	C(glGetMinmax, E(I::MINMAX), 0, E(GL_RED), E(GL_FLOAT), scratch);
	check_floats("and keep what they saw", scratch, {1, 1}, 0);
	C(glMinmax, E(I::MINMAX), E(GL_RGB), 0);
	check_error("the histogram tests", GL_NO_ERROR);
}


// --- The stages in their order, textures, and the attribute stack ---

static void order_tests()
{
	// The table, then the matrix, then the table after the matrix. (10, 200,
	// 128) turned over by the first table is (245, 55, 127); the matrix
	// changes red and blue over: (127, 55, 245); the last table, luminance
	// of 0.25 and 0.75, makes of each component its nearer entry: 127 and
	// 55 are entry 0 (64), 245 is entry 1 (191).
	clear();
	inverting_table(I::COLOR_TABLE);
	C(glColorTable, E(I::POST_COLOR_MATRIX_COLOR_TABLE), E(GL_LUMINANCE), 2, E(GL_LUMINANCE), E(GL_FLOAT), floats({0.25f, 0.75f}));
	C(glEnable, E(I::COLOR_TABLE));
	C(glEnable, E(I::POST_COLOR_MATRIX_COLOR_TABLE));
	C(glMatrixMode, E(I::MATRIX_MODE_COLOR));
	C(glLoadMatrixf, floats({0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 1}));
	C(glMatrixMode, E(GL_MODELVIEW));
	raster(10, 10);
	draw_bytes(1, 1, GL_RGB, {10, 200, 128});
	plain();
	check_rgb("table, matrix, table", 10, 10, 0x4040bf);

	// Convolution, its scale, then the table after convolution, then the
	// histogram. 20, 100, 40 under a filter of 0, 1 is 100, 40; doubled:
	// 200, 80; turned over by the table: 55, 175. The histogram of two
	// entries counts 55 in entry 0 and 175 in entry 1.
	inverting_table(I::POST_CONVOLUTION_COLOR_TABLE);
	filter_2d(2, 1, {0, 1});
	for (int k = 0; k < 3; k++)
		transfer(I::POST_CONVOLUTION_RED_SCALE + k, 2.0);
	C(glHistogram, E(I::HISTOGRAM), 2, E(GL_LUMINANCE), 0);
	C(glEnable, E(I::CONVOLUTION_2D));
	C(glEnable, E(I::POST_CONVOLUTION_COLOR_TABLE));
	C(glEnable, E(I::HISTOGRAM));
	draw_row(20, 10);
	plain();
	check_rgb("convolution, scale, table: the first pixel", 20, 10, 0x373737);
	check_rgb("convolution, scale, table: the second", 21, 10, 0xafafaf);
	C(glGetHistogram, E(I::HISTOGRAM), 1, E(GL_LUMINANCE), E(GL_UNSIGNED_SHORT), scratch);
	check_shorts("the histogram counts what the stages before it made", scratch, {1, 1});

	// The attribute stack: the enables and the pixel modes are of the pixel group
	C(glEnable, E(I::COLOR_TABLE));
	transfer(I::POST_COLOR_MATRIX_RED_SCALE, 0.5);
	C(glColorTableParameterfv, E(I::COLOR_TABLE), E(I::COLOR_TABLE_SCALE), floats({0.5f, 1, 1, 1}));
	C(glConvolutionParameteri, E(I::CONVOLUTION_2D), E(I::CONVOLUTION_BORDER_MODE), E(I::REPLICATE_BORDER));
	C(glPushAttrib, 0x20);			// GL_PIXEL_MODE_BIT
	C(glDisable, E(I::COLOR_TABLE));
	C(glEnable, E(I::MINMAX));
	transfer(I::POST_COLOR_MATRIX_RED_SCALE, 3.0);
	C(glColorTableParameterfv, E(I::COLOR_TABLE), E(I::COLOR_TABLE_SCALE), floats({3, 1, 1, 1}));
	C(glConvolutionParameteri, E(I::CONVOLUTION_2D), E(I::CONVOLUTION_BORDER_MODE), E(I::REDUCE));
	C(glPopAttrib);
	check("glPopAttrib of the pixel group: a stage on again", C(glIsEnabled, E(I::COLOR_TABLE)) == 1);
	check("glPopAttrib of the pixel group: a stage off again", C(glIsEnabled, E(I::MINMAX)) == 0);
	check_float("glPopAttrib of the pixel group: the scale after the matrix", get_f(I::POST_COLOR_MATRIX_RED_SCALE), 0.5f);
	check_float("glPopAttrib of the pixel group: a table's scale", param_f(F_glGetColorTableParameterfv, I::COLOR_TABLE, I::COLOR_TABLE_SCALE), 0.5f);
	check_int("glPopAttrib of the pixel group: a border mode", CONV_I(I::CONVOLUTION_2D, I::CONVOLUTION_BORDER_MODE), I::REPLICATE_BORDER);
	C(glPushAttrib, 0x2000);		// GL_ENABLE_BIT
	C(glDisable, E(I::COLOR_TABLE));
	transfer(I::POST_COLOR_MATRIX_RED_SCALE, 3.0);
	C(glPopAttrib);
	check("glPopAttrib of the enables: a stage on again", C(glIsEnabled, E(I::COLOR_TABLE)) == 1);
	check_float("glPopAttrib of the enables: the scale stays", get_f(I::POST_COLOR_MATRIX_RED_SCALE), 3);
	// What the enables put back is what the pixel path sees: the table is met
	plain();
	inverting_table(I::COLOR_TABLE);
	C(glEnable, E(I::COLOR_TABLE));
	C(glPushAttrib, 0x2000);
	C(glDisable, E(I::COLOR_TABLE));
	C(glPopAttrib);
	raster(30, 10);
	draw_bytes(1, 1, GL_RGB, {10, 200, 128});
	plain();
	check_rgb("a stage put back by glPopAttrib is met", 30, 10, 0xf5377f);
	check_error("the order tests", GL_NO_ERROR);
}

static void texture_tests()
{
	C(glBindTexture, E(GL_TEXTURE_2D), new_texture());
	// The level is the image convolution leaves, and that is what the size
	// rules are about: under a 3 by 3 filter with GL_REDUCE, 6 by 6 makes a
	// 4 by 4 level, and 8 by 8, which would be 6 by 6, is an error
	const uint32 image = bytes(std::vector<uint8>(8 * 8 * 4, 0x40));
	filter_2d(3, 3, {0, 0, 0, 0, 1, 0, 0, 0, 0});
	C(glEnable, E(I::CONVOLUTION_2D));
	C(glTexImage2D, E(GL_TEXTURE_2D), 0, E(GL_RGBA), 6, 6, 0, E(GL_RGBA), E(GL_UNSIGNED_BYTE), image);
	check_error("glTexImage2D of 6 by 6 under a 3 by 3 filter", GL_NO_ERROR);
	check_int("the level's width is what convolution leaves", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH), 4);
	check_int("the level's height", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT), 4);
	C(glTexImage2D, E(GL_TEXTURE_2D), 0, E(GL_RGBA), 8, 8, 0, E(GL_RGBA), E(GL_UNSIGNED_BYTE), image);
	check_error("glTexImage2D of 8 by 8 under a 3 by 3 filter", GL_INVALID_VALUE);
	C(glTexImage2D, E(GL_TEXTURE_2D), 0, E(GL_RGBA), 6, 6, 0, E(GL_RGBA), E(GL_UNSIGNED_BYTE), 0);
	check_error("glTexImage2D with no image under a filter", GL_NO_ERROR);
	check_int("the level's width with no image", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH), 4);
	C(glTexImage2D, 0x8064, 0, E(GL_RGBA), 6, 6, 0, E(GL_RGBA), E(GL_UNSIGNED_BYTE), 0);		// GL_PROXY_TEXTURE_2D
	check_int("the proxy's width under a filter", level_int(0x8064, 0, GL_TEXTURE_WIDTH), 4);
	// With the other border modes the image stays as large
	C(glConvolutionParameteri, E(I::CONVOLUTION_2D), E(I::CONVOLUTION_BORDER_MODE), E(I::REPLICATE_BORDER));
	C(glTexImage2D, E(GL_TEXTURE_2D), 0, E(GL_RGBA), 8, 8, 0, E(GL_RGBA), E(GL_UNSIGNED_BYTE), image);
	check_error("glTexImage2D of 8 by 8 under GL_REPLICATE_BORDER", GL_NO_ERROR);
	check_int("the level's width then", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH), 8);
	plain();
	// The 1D filter is met by 1D textures' images, and the 2D filter is not
	C(glBindTexture, E(GL_TEXTURE_1D), new_texture());
	C(glConvolutionFilter1D, E(I::CONVOLUTION_1D), E(GL_LUMINANCE), 3, E(GL_LUMINANCE), E(GL_FLOAT), floats({0, 1, 0}));
	C(glEnable, E(I::CONVOLUTION_2D));
	C(glTexImage1D, E(GL_TEXTURE_1D), 0, E(GL_RGBA), 8, 0, E(GL_RGBA), E(GL_UNSIGNED_BYTE), image);
	check_int("a 1D texture does not meet the 2D filter", level_int(GL_TEXTURE_1D, 0, GL_TEXTURE_WIDTH), 8);
	C(glEnable, E(I::CONVOLUTION_1D));
	C(glTexImage1D, E(GL_TEXTURE_1D), 0, E(GL_RGBA), 6, 0, E(GL_RGBA), E(GL_UNSIGNED_BYTE), image);
	check_error("glTexImage1D of 6 under a filter of 3", GL_NO_ERROR);
	check_int("a 1D texture meets the 1D filter", level_int(GL_TEXTURE_1D, 0, GL_TEXTURE_WIDTH), 4);
	C(glTexImage2D, E(GL_TEXTURE_2D), 0, E(GL_RGBA), 2, 2, 0, E(GL_RGBA), E(GL_UNSIGNED_BYTE), image);
	C(glDisable, E(I::CONVOLUTION_2D));
	C(glTexImage2D, E(GL_TEXTURE_2D), 0, E(GL_RGBA), 2, 2, 0, E(GL_RGBA), E(GL_UNSIGNED_BYTE), image);
	check_int("a 2D texture does not meet the 1D filter", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH), 2);
	plain();

	// A texture's image through a table; glGetTexImage gives what the
	// texture has, and is not itself looked up (6.1.4)
	inverting_table(I::COLOR_TABLE);
	C(glEnable, E(I::COLOR_TABLE));
	C(glTexImage2D, E(GL_TEXTURE_2D), 0, E(GL_RGB), 2, 2, 0, E(GL_RGB), E(GL_UNSIGNED_BYTE),
		bytes({10, 200, 128, 10, 200, 128, 10, 200, 128, 10, 200, 128}));
	C(glGetTexImage, E(GL_TEXTURE_2D), 0, E(GL_RGB), E(GL_UNSIGNED_BYTE), scratch);
	check_bytes("glTexImage2D through a table, as glGetTexImage gives it", scratch, {245, 55, 127, 245, 55, 127});
	C(glTexSubImage2D, E(GL_TEXTURE_2D), 0, 1, 0, 1, 1, E(GL_RGB), E(GL_UNSIGNED_BYTE), bytes({255, 0, 100}));
	C(glGetTexImage, E(GL_TEXTURE_2D), 0, E(GL_RGB), E(GL_UNSIGNED_BYTE), scratch);
	check_bytes("glTexSubImage2D through a table", scratch, {245, 55, 127, 0, 255, 155});
	// A copy from the picture, through the table: (10, 10) is cleared to black, so white
	clear();
	C(glCopyTexSubImage2D, E(GL_TEXTURE_2D), 0, 0, 1, 10, 10, 1, 1);
	C(glGetTexImage, E(GL_TEXTURE_2D), 0, E(GL_RGB), E(GL_UNSIGNED_BYTE), scratch);
	check_bytes("glCopyTexSubImage2D through a table", scratch + 6, {255, 255, 255, 245, 55, 127});
	// A sink: the texture's image stays, and a new level is made all the same (3.6.5, Histogram)
	C(glHistogram, E(I::HISTOGRAM), 2, E(GL_RGB), 1);
	C(glEnable, E(I::HISTOGRAM));
	C(glTexSubImage2D, E(GL_TEXTURE_2D), 0, 0, 0, 1, 1, E(GL_RGB), E(GL_UNSIGNED_BYTE), bytes({255, 0, 100}));
	C(glCopyTexSubImage2D, E(GL_TEXTURE_2D), 0, 1, 1, 10, 10, 1, 1);
	C(glGetTexImage, E(GL_TEXTURE_2D), 0, E(GL_RGB), E(GL_UNSIGNED_BYTE), scratch);
	check_bytes("a sink leaves the texture's image", scratch, {245, 55, 127, 0, 255, 155, 255, 255, 255, 245, 55, 127});
	C(glTexImage2D, E(GL_TEXTURE_2D), 0, E(GL_RGB), 4, 4, 0, E(GL_RGB), E(GL_UNSIGNED_BYTE), image);
	check_int("a sink: the level is made", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH), 4);
	C(glHistogram, E(I::HISTOGRAM), 2, E(GL_RGB), 0);
	plain();
	// With every stage off again, bytes go the plain way and come out as they went in
	C(glTexImage2D, E(GL_TEXTURE_2D), 0, E(GL_RGB), 1, 1, 0, E(GL_RGB), E(GL_UNSIGNED_BYTE), bytes({10, 200, 128}));
	C(glGetTexImage, E(GL_TEXTURE_2D), 0, E(GL_RGB), E(GL_UNSIGNED_BYTE), scratch);
	check_bytes("glTexImage2D with every stage off", scratch, {10, 200, 128});
	check_error("the texture tests", GL_NO_ERROR);
}

// --- Display lists, copies and 1D textures under a filter ---

static void more_tests()
{
	// Filters in a display list keep the data they were given when it was made
	const uint32 f2 = floats({0, 1}), row = floats({1, 2}), column = floats({1, 3});
	filter_2d(0, 0, {0});
	const uint32 list = C(glGenLists, 1);
	C(glNewList, list, E(GL_COMPILE));
	C(glConvolutionFilter2D, E(I::CONVOLUTION_2D), E(GL_LUMINANCE), 2, 1, E(GL_LUMINANCE), E(GL_FLOAT), f2);
	C(glSeparableFilter2D, E(I::SEPARABLE_2D), E(GL_LUMINANCE), 2, 2, E(GL_LUMINANCE), E(GL_FLOAT), row, column);
	C(glConvolutionParameteri, E(I::CONVOLUTION_2D), E(I::CONVOLUTION_BORDER_MODE), E(I::REPLICATE_BORDER));
	C(glHistogram, E(I::HISTOGRAM), 8, E(GL_RGB), 0);
	C(glEnable, E(I::MINMAX));
	C(glGetConvolutionFilter, E(I::CONVOLUTION_2D), E(GL_LUMINANCE), E(GL_FLOAT), scratch);
	C(glEndList);
	check_error("a list of imaging calls", GL_NO_ERROR);
	check_int("a list being made sets no filter", CONV_I(I::CONVOLUTION_2D, I::CONVOLUTION_WIDTH), 0);
	put_float(f2 + 4, 9);
	put_float(row, 9);
	put_float(column + 4, 9);
	C(glCallList, list);
	check_error("the list called", GL_NO_ERROR);
	C(glGetConvolutionFilter, E(I::CONVOLUTION_2D), E(GL_LUMINANCE), E(GL_FLOAT), scratch);
	check_floats("a filter made by a list", scratch, {0, 1});
	C(glGetSeparableFilter, E(I::SEPARABLE_2D), E(GL_LUMINANCE), E(GL_FLOAT), scratch, scratch + 64, 0);
	check_floats("a separable filter made by a list: the row", scratch, {1, 2});
	check_floats("a separable filter made by a list: the column", scratch + 64, {1, 3});
	check_int("a border mode set by a list", CONV_I(I::CONVOLUTION_2D, I::CONVOLUTION_BORDER_MODE), I::REPLICATE_BORDER);
	check_int("a histogram made by a list", HIST_I(I::HISTOGRAM, I::HISTOGRAM_WIDTH), 8);
	check("a stage enabled by a list", C(glIsEnabled, E(I::MINMAX)) == 1);
	C(glDeleteLists, list, 1);
	plain();

	// glCopyPixels under a filter: 20, 100, 40 copied under 0, 1 is 100, 40
	clear();
	draw_row(10, 10);
	filter_2d(2, 1, {0, 1});
	C(glEnable, E(I::CONVOLUTION_2D));
	raster(10, 20);
	C(glCopyPixels, 10, 10, 3, 1, 0x1800);
	plain();
	check_rgb("glCopyPixels under a filter: the first pixel", 10, 20, 0x646464);
	check_rgb("glCopyPixels under a filter: the second", 11, 20, 0x282828);
	check_rgb("glCopyPixels under a filter: one pixel fewer", 12, 20, 0);

	// glCopyTexImage2D under a 3 by 3 filter: 6 by 6 pixels make a 4 by 4
	// level, whose texel (1, 1) is the picture's (12, 12) by a filter that
	// keeps the middle; 10 by 10 pixels would make 8 by 8
	raster(12, 12);
	draw_bytes(1, 1, GL_RGB, {10, 200, 128});
	C(glBindTexture, E(GL_TEXTURE_2D), new_texture());
	filter_2d(3, 3, {0, 0, 0, 0, 1, 0, 0, 0, 0});
	C(glEnable, E(I::CONVOLUTION_2D));
	C(glCopyTexImage2D, E(GL_TEXTURE_2D), 0, E(GL_RGB), 10, 10, 6, 6, 0);
	check_error("glCopyTexImage2D of 6 by 6 under a 3 by 3 filter", GL_NO_ERROR);
	check_int("its level's width", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH), 4);
	C(glCopyTexImage2D, E(GL_TEXTURE_2D), 0, E(GL_RGB), 10, 10, 7, 7, 0);
	check_error("glCopyTexImage2D of 7 by 7 under a 3 by 3 filter", GL_INVALID_VALUE);
	plain();
	C(glGetTexImage, E(GL_TEXTURE_2D), 0, E(GL_RGB), E(GL_UNSIGNED_BYTE), scratch);
	check_bytes("its texel (1, 1)", scratch + 3 * 5, {10, 200, 128});
	check_bytes("its texel (0, 0)", scratch, {0, 0, 0});

	// A 1D texture's image under the 1D filter 1, 1 with the edge pixels
	// repeated: 20, 100, 40, 60 is 20 + 20, 20 + 100, 100 + 40, 40 + 60 (the
	// filter's middle is at 1, so each texel is the one to its left and itself)
	C(glBindTexture, E(GL_TEXTURE_1D), new_texture());
	C(glConvolutionFilter1D, E(I::CONVOLUTION_1D), E(GL_LUMINANCE), 2, E(GL_LUMINANCE), E(GL_FLOAT), floats({1, 1}));
	C(glConvolutionParameteri, E(I::CONVOLUTION_1D), E(I::CONVOLUTION_BORDER_MODE), E(I::REPLICATE_BORDER));
	C(glEnable, E(I::CONVOLUTION_1D));
	C(glTexImage1D, E(GL_TEXTURE_1D), 0, E(GL_LUMINANCE), 4, 0, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), bytes({20, 100, 40, 60}));
	plain();
	C(glGetTexImage, E(GL_TEXTURE_1D), 0, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), scratch);
	check_bytes("a 1D texture under the 1D filter", scratch, {40, 120, 140, 100});
	check_error("the list and copy tests", GL_NO_ERROR);
}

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
	C(glMatrixMode, E(GL_PROJECTION));
	C(glOrtho, 0.0, (double)W, 0.0, (double)H, -1.0, 1.0);
	C(glMatrixMode, E(GL_MODELVIEW));
	C(glPixelStorei, E(GL_UNPACK_ALIGNMENT), 1);
	C(glPixelStorei, E(GL_PACK_ALIGNMENT), 1);

	const std::string names = ExtensionString();
	for (const char *name : {"GL_ARB_imaging", "GL_SGI_color_matrix"})
		check(name, names.find(std::string(name) + " ") != std::string::npos);

	start_tests();
	table_tests();
	convolution_tests();
	matrix_tests();
	histogram_tests();
	order_tests();
	texture_tests();
	more_tests();

	printf("imaging: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
