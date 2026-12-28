/*
 *  test_extent.cpp - The guest's pixel storage cannot reach past its memory
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  The pixel storage (glPixelStorei) is the guest's to set: row lengths,
 *  skips and image heights as large as an int holds. An image's rows then
 *  lie far apart, and the bytes from its first to its last can be 2^32 or
 *  more, which no guest address reaches. Each call that reads or writes
 *  an image must find such an image outside the guest's memory and leave
 *  it alone, not take the length modulo 2^32 and then walk rows that lie
 *  gigabytes past the memory it checked (OpenGL 1.2.1, 3.6.4 and 4.3.2,
 *  say where the rows are; nothing in an address space of 32 bits is
 *  there). Calls that keep the whole image on the host stop at 2^24
 *  pixels with GL_OUT_OF_MEMORY (gl_raster.cpp, MOST_PIXELS).
 *
 *  On a 64-bit host other than Windows the pretend guest's memory is the
 *  start of a reservation of 64 GB, of which only the guest's 16 MB of RAM
 *  can be read or written, and each case runs in a process of its own: a
 *  row read or written outside the RAM ends that process, and the case
 *  fails. Elsewhere the cases run one after the other on a plain buffer,
 *  which a fault there may not show. Then a few cases with a sane pixel
 *  storage check that images are still read and written where they lie.
 *  The state machine (SheepRazor/src/opengl/gl_*.cpp) runs around the
 *  pretend guest and the software GPU of soft_gpu.h. Needs no emulator,
 *  no GPU and no SDL: tests/opengl/run.sh builds and runs it.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "../../SheepRazor/src/opengl/gl_context.h"
#include "../../SheepRazor/src/opengl/gl_enums.h"
#include "../../SheepRazor/src/opengl/gl_imaging.h"
#include "soft_gpu.h"

#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <initializer_list>
#include <string>
#include <vector>

#if !defined(_WIN32) && UINTPTR_MAX > 0xffffffffu
#define EXTENT_FORK 1
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#else
#define EXTENT_FORK 0
#endif

using namespace gl;
namespace I = gl_imaging;

uint32 guest_base = 0x10000000;
uint32 RAMBase = guest_base, RAMSize = 16 << 20;
uint8 *guest_memory;

static bool verbose = false;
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
void Missing(const char *) {}
}

// --- The pretend guest's memory ---

static uint32 ram_next;
static uint32 alloc(uint32 size)
{
	const uint32 a = ram_next;
	ram_next += (size + 15) & ~15;
	memset(Mac2HostAddr(a), 0, size);
	return a;
}

// size bytes of guard; each case checks that a call left them alone
const uint8 GUARD = 0x5a;
static uint32 guarded(uint32 size)
{
	const uint32 a = alloc(size);
	memset(Mac2HostAddr(a), GUARD, size);
	return a;
}

static bool untouched(uint32 a, uint32 size)
{
	const uint8 *p = Mac2HostAddr(a);
	for (uint32 i = 0; i < size; i++)
		if (p[i] != GUARD)
			return false;
	return true;
}

// --- Calls ---

struct V {
	Arg a;
	V(int v) { a.u = (uint32)v; a.d = 0; }
	V(uint32 v) { a.u = v; a.d = 0; }
	V(double v) { a.u = 0; a.d = v; }
	V(float v) { a.u = 0; a.d = v; }
};
#define E(x) ((uint32)(x))

static Shared *shared;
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

static int checks = 0, failures = 0;		// Of the case running

static void check(const char *what, bool ok)
{
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL  %s\n", what);
	} else if (verbose)
		printf("ok    %s\n", what);
}

static void check_error(const char *what, uint32 want)
{
	const uint32 got = C(glGetError);
	checks++;
	if (got != want) {
		failures++;
		printf("FAIL  %s: error %#x, not %#x\n", what, got, want);
	} else if (verbose)
		printf("ok    %s\n", what);
}

static void store(uint32 pname, int value) { C(glPixelStorei, pname, value); }

static float raster_x()
{
	const uint32 at = alloc(16);
	C(glGetFloatv, E(GL_CURRENT_RASTER_POSITION), at);
	const uint32 u = ReadMacInt32(at);
	float x;
	memcpy(&x, &u, 4);
	return x;
}

// A context drawing into W by H pixels cleared to opaque blue, and the
// pretend guest's RAM empty
const int W = 64, H = 48;
static void start()
{
	memset(guest_memory, 0, RAMSize);
	ram_next = guest_base + 0x1000;
	shared = SharedNew();
	Format format;
	format.double_buffer = true;
	format.depth = 16;
	format.alpha = 8;
	ctx = ContextNew(shared, format);
	ContextSetSize(ctx, W, H);
	C(glViewport, 0, 0, W, H);
	C(glClearColor, 0.0f, 0.0f, 1.0f, 1.0f);
	C(glClear, E(GL_COLOR_BUFFER_BIT));
}

static void finish()
{
	ContextDelete(ctx);
	SharedDelete(shared);
	ctx = NULL;
	shared = NULL;
}

// --- Row lengths whose images end at 2^32 or beyond ---
//
// Each image's first row is in the RAM, and so are the bytes from its
// first to its last taken modulo 2^32; its other rows are not.

// RGBA unsigned bytes 2^28 pixels a row: rows 2^30 bytes apart, and five
// of them end at 2^32 + 4
const int ROW_RGBA = 1 << 28;
// RGBA floats 2^26 pixels a row: rows 2^30 bytes apart again
const int ROW_FLOATS = 1 << 26;
// Luminance bytes 0x55555556 a row, alignment 1: four rows end at 2^32 + 3
const int ROW_LUM = 0x55555556;
// A bitmap 1108378657 pixels a row, alignment 1: rows 138547333 bytes
// apart, and 32 of them (a polygon stipple) end at 2^32 + 31
const int ROW_STIPPLE = 1108378657;
// A bitmap 0x7ffffff8 pixels a row, alignment 8: rows 2^28 bytes apart,
// and 17 of them end at 2^32 + 1
const int ROW_BITS = 0x7ffffff8;

static void read_bytes_far()
{
	const uint32 dst = guarded(64);
	store(E(GL_PACK_ROW_LENGTH), ROW_RGBA);
	C(glReadPixels, 0, 0, 1, 5, E(GL_RGBA), E(GL_UNSIGNED_BYTE), dst);
	check_error("glReadPixels", GL_NO_ERROR);
	check("glReadPixels: nothing written", untouched(dst, 64));
}

static void read_floats_far()
{
	const uint32 dst = guarded(64);
	store(E(GL_PACK_ROW_LENGTH), ROW_FLOATS);
	C(glReadPixels, 0, 0, 1, 5, E(GL_RGBA), E(GL_FLOAT), dst);
	check_error("glReadPixels", GL_NO_ERROR);
	check("glReadPixels: nothing written", untouched(dst, 64));
}

static void draw_bytes_far()
{
	const uint32 src = alloc(64);
	store(E(GL_UNPACK_ROW_LENGTH), ROW_RGBA);
	C(glDrawPixels, 1, 5, E(GL_RGBA), E(GL_UNSIGNED_BYTE), src);
	check_error("glDrawPixels", GL_NO_ERROR);
}

static void draw_floats_far()
{
	const uint32 src = alloc(64);
	store(E(GL_UNPACK_ROW_LENGTH), ROW_FLOATS);
	C(glDrawPixels, 1, 5, E(GL_RGBA), E(GL_FLOAT), src);
	check_error("glDrawPixels", GL_NO_ERROR);
}

static void bitmap_far()
{
	const uint32 src = alloc(64);
	memset(Mac2HostAddr(src), 0xff, 64);
	store(E(GL_UNPACK_ROW_LENGTH), ROW_BITS);
	store(E(GL_UNPACK_ALIGNMENT), 8);
	C(glRasterPos2f, -1.0f, -1.0f);
	const float x = raster_x();
	C(glBitmap, 8, 17, 0.0f, 0.0f, 1.0f, 0.0f, src);
	check_error("glBitmap", GL_NO_ERROR);
	check("glBitmap: the raster position moves", raster_x() == x + 1);
}

static void tex_image_far()
{
	const uint32 src = alloc(64);
	store(E(GL_UNPACK_ROW_LENGTH), ROW_LUM);
	store(E(GL_UNPACK_ALIGNMENT), 1);
	C(glTexImage2D, E(GL_TEXTURE_2D), 0, E(GL_LUMINANCE), 1, 4, 0, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), src);
	check_error("glTexImage2D", GL_NO_ERROR);
}

static void tex_sub_image_far()
{
	const uint32 src = alloc(64);
	C(glTexImage2D, E(GL_TEXTURE_2D), 0, E(GL_LUMINANCE), 1, 4, 0, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), 0);
	store(E(GL_UNPACK_ROW_LENGTH), ROW_LUM);
	store(E(GL_UNPACK_ALIGNMENT), 1);
	C(glTexSubImage2D, E(GL_TEXTURE_2D), 0, 0, 0, 1, 4, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), src);
	check_error("glTexSubImage2D", GL_NO_ERROR);
}

static void tex_image_3d_far()
{
	const uint32 src = alloc(64);
	store(E(GL_UNPACK_ROW_LENGTH), ROW_LUM);
	store(E(GL_UNPACK_ALIGNMENT), 1);
	C(glTexImage3D, E(GL_TEXTURE_3D), 0, E(GL_LUMINANCE), 1, 4, 1, 0, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), src);
	check_error("glTexImage3D", GL_NO_ERROR);
}

// The second image of a 3D texture would start at 2^32, where the guest's
// address of the first one wraps to
static void tex_image_3d_slice_far()
{
	const uint32 src = alloc(64);
	store(E(GL_UNPACK_ALIGNMENT), 1);
	store(E(GL_UNPACK_IMAGE_HEIGHT), 1 << 30);
	store(E(GL_UNPACK_SKIP_IMAGES), 3);
	C(glTexImage3D, E(GL_TEXTURE_3D), 0, E(GL_LUMINANCE), 1, 1, 2, 0, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), src);
	check_error("glTexImage3D", GL_NO_ERROR);
}

static void get_tex_image_far()
{
	const uint32 dst = guarded(64);
	C(glTexImage2D, E(GL_TEXTURE_2D), 0, E(GL_LUMINANCE), 1, 4, 0, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), alloc(64));
	store(E(GL_PACK_ROW_LENGTH), ROW_LUM);
	store(E(GL_PACK_ALIGNMENT), 1);
	C(glGetTexImage, E(GL_TEXTURE_2D), 0, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), dst);
	check_error("glGetTexImage", GL_NO_ERROR);
	check("glGetTexImage: nothing written", untouched(dst, 64));
}

static void get_tex_image_3d_far()
{
	const uint32 dst = guarded(64);
	C(glTexImage3D, E(GL_TEXTURE_3D), 0, E(GL_LUMINANCE), 1, 4, 1, 0, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), alloc(64));
	store(E(GL_PACK_ROW_LENGTH), ROW_LUM);
	store(E(GL_PACK_ALIGNMENT), 1);
	C(glGetTexImage, E(GL_TEXTURE_3D), 0, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), dst);
	check_error("glGetTexImage", GL_NO_ERROR);
	check("glGetTexImage: nothing written", untouched(dst, 64));
}

static void get_tex_image_3d_slice_far()
{
	const uint32 dst = guarded(64);
	C(glTexImage3D, E(GL_TEXTURE_3D), 0, E(GL_LUMINANCE), 1, 1, 2, 0, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), alloc(64));
	store(E(GL_PACK_ALIGNMENT), 1);
	store(E(GL_PACK_IMAGE_HEIGHT), 1 << 30);
	store(E(GL_PACK_SKIP_IMAGES), 3);
	C(glGetTexImage, E(GL_TEXTURE_3D), 0, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), dst);
	check_error("glGetTexImage", GL_NO_ERROR);
	check("glGetTexImage: nothing written", untouched(dst, 64));
}

static void stipple_far()
{
	const uint32 src = alloc(64);
	store(E(GL_UNPACK_ROW_LENGTH), ROW_STIPPLE);
	store(E(GL_UNPACK_ALIGNMENT), 1);
	C(glPolygonStipple, src);
	check_error("glPolygonStipple", GL_NO_ERROR);
}

static void get_stipple_far()
{
	const uint32 dst = guarded(64);
	store(E(GL_PACK_ROW_LENGTH), ROW_STIPPLE);
	store(E(GL_PACK_ALIGNMENT), 1);
	C(glGetPolygonStipple, dst);
	check_error("glGetPolygonStipple", GL_NO_ERROR);
	check("glGetPolygonStipple: nothing written", untouched(dst, 64));
}

static void convolution_far()
{
	const uint32 src = alloc(64);
	store(E(GL_UNPACK_ROW_LENGTH), ROW_LUM);
	store(E(GL_UNPACK_ALIGNMENT), 1);
	C(glConvolutionFilter2D, E(I::CONVOLUTION_2D), E(GL_LUMINANCE), 1, 4, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), src);
	check_error("glConvolutionFilter2D", GL_NO_ERROR);
}

static void get_convolution_far()
{
	const uint32 dst = guarded(64);
	store(E(GL_UNPACK_ALIGNMENT), 1);
	C(glConvolutionFilter2D, E(I::CONVOLUTION_2D), E(GL_LUMINANCE), 1, 4, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), alloc(64));
	check_error("glConvolutionFilter2D", GL_NO_ERROR);
	store(E(GL_PACK_ROW_LENGTH), ROW_LUM);
	store(E(GL_PACK_ALIGNMENT), 1);
	C(glGetConvolutionFilter, E(I::CONVOLUTION_2D), E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), dst);
	check_error("glGetConvolutionFilter", GL_NO_ERROR);
	check("glGetConvolutionFilter: nothing written", untouched(dst, 64));
}

// A list keeps a copy of the image it reads, of the bytes the pixel
// storage says it takes; it runs on that copy, with that pixel storage
static void list_draw_far()
{
	const uint32 src = alloc(64);
	store(E(GL_UNPACK_ROW_LENGTH), ROW_RGBA);
	C(glNewList, 1, E(GL_COMPILE));
	C(glDrawPixels, 1, 5, E(GL_RGBA), E(GL_UNSIGNED_BYTE), src);
	C(glEndList);
	C(glCallList, 1);
	check_error("glCallList", GL_NO_ERROR);
}

static void list_tex_image_3d_far()
{
	const uint32 src = alloc(64);
	store(E(GL_UNPACK_ROW_LENGTH), ROW_LUM);
	store(E(GL_UNPACK_ALIGNMENT), 1);
	C(glNewList, 1, E(GL_COMPILE));
	C(glTexImage3D, E(GL_TEXTURE_3D), 0, E(GL_LUMINANCE), 1, 4, 1, 0, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), src);
	C(glEndList);
	C(glCallList, 1);
	check_error("glCallList", GL_NO_ERROR);
}

// --- More pixels than are kept ---
//
// Row lengths of 1 put rows 1 or 4 bytes apart, so that a few kilobytes
// hold the whole image.

static void read_many()
{
	const uint32 dst = guarded(40000);
	store(E(GL_PACK_ROW_LENGTH), 1);
	store(E(GL_PACK_ALIGNMENT), 1);
	C(glReadPixels, 0, 0, 4097, 4096, E(GL_RGBA), E(GL_UNSIGNED_BYTE), dst);
	check_error("glReadPixels", GL_OUT_OF_MEMORY);
	check("glReadPixels: nothing written", untouched(dst, 40000));
}

static void draw_many()
{
	const uint32 src = alloc(40000);
	store(E(GL_UNPACK_ROW_LENGTH), 1);
	store(E(GL_UNPACK_ALIGNMENT), 1);
	C(glDrawPixels, 4097, 4096, E(GL_RGBA), E(GL_UNSIGNED_BYTE), src);
	check_error("glDrawPixels", GL_OUT_OF_MEMORY);
}

static void copy_many()
{
	C(glCopyPixels, 0, 0, 4097, 4096, 0x1800);		// GL_COLOR
	check_error("glCopyPixels", GL_OUT_OF_MEMORY);
}

// 65536 by 65537 bits in 73729 bytes: more pixels than an int counts
static void bitmap_many()
{
	const uint32 src = alloc(80000);
	memset(Mac2HostAddr(src), 0xff, 80000);
	store(E(GL_UNPACK_ROW_LENGTH), 1);
	store(E(GL_UNPACK_ALIGNMENT), 1);
	C(glRasterPos2f, -1.0f, -1.0f);
	const float x = raster_x();
	C(glBitmap, 65536, 65537, 0.0f, 0.0f, 1.0f, 0.0f, src);
	check_error("glBitmap", GL_OUT_OF_MEMORY);
	check("glBitmap: the raster position stays", raster_x() == x);
}

// --- A sane pixel storage, read and written where it says ---

static void read_sane()
{
	// Rows of 5 pixels, 20 bytes aligned to 24; the image starts a row
	// and 2 pixels in
	const uint32 dst = guarded(96);
	C(glClearColor, 1.0f, 0.0f, 0.0f, 1.0f);
	C(glClear, E(GL_COLOR_BUFFER_BIT));
	store(E(GL_PACK_ROW_LENGTH), 5);
	store(E(GL_PACK_SKIP_ROWS), 1);
	store(E(GL_PACK_SKIP_PIXELS), 2);
	store(E(GL_PACK_ALIGNMENT), 8);
	C(glReadPixels, 0, 0, 2, 2, E(GL_RGBA), E(GL_UNSIGNED_BYTE), dst);
	check_error("glReadPixels", GL_NO_ERROR);
	const uint8 *p = Mac2HostAddr(dst);
	bool ok = true;
	for (int i = 0; i < 96; i++) {
		const bool in = (i >= 32 && i < 40) || (i >= 56 && i < 64);
		const uint8 want = !in ? GUARD : (i % 4 == 0 || i % 4 == 3) ? 0xff : 0;
		ok = ok && p[i] == want;
	}
	check("glReadPixels: the rows where the pixel storage puts them", ok);
}

static void draw_sane()
{
	// Two rows of two pixels, read from rows of 3, 12 bytes aligned to 16,
	// a row and a pixel in; then read back
	const uint32 src = alloc(64);
	uint8 *s = Mac2HostAddr(src);
	for (int i = 0; i < 64; i++)
		s[i] = 0x80;						// Grey, where nothing should be read
	const uint8 colours[4][4] = {{255, 0, 0, 255}, {0, 255, 0, 255}, {255, 255, 0, 255}, {0, 255, 255, 255}};
	memcpy(s + 16 + 4, colours[0], 8);
	memcpy(s + 32 + 4, colours[2], 8);
	store(E(GL_UNPACK_ROW_LENGTH), 3);
	store(E(GL_UNPACK_SKIP_ROWS), 1);
	store(E(GL_UNPACK_SKIP_PIXELS), 1);
	store(E(GL_UNPACK_ALIGNMENT), 8);
	C(glRasterPos2f, -1.0f, -1.0f);
	C(glDrawPixels, 2, 2, E(GL_RGBA), E(GL_UNSIGNED_BYTE), src);
	check_error("glDrawPixels", GL_NO_ERROR);
	store(E(GL_UNPACK_ROW_LENGTH), 0);
	store(E(GL_UNPACK_SKIP_ROWS), 0);
	store(E(GL_UNPACK_SKIP_PIXELS), 0);
	const uint32 dst = alloc(16);
	C(glReadPixels, 0, 0, 2, 2, E(GL_RGBA), E(GL_UNSIGNED_BYTE), dst);
	check("glDrawPixels: the pixels the pixel storage names", !memcmp(Mac2HostAddr(dst), colours, 16));
}

static void tex_sane()
{
	// A 2 by 2 luminance image in rows of 3 bytes, a row and a byte in;
	// back into rows of 4 bytes, a row in
	const uint32 src = alloc(16), dst = guarded(16);
	for (int i = 0; i < 16; i++)
		Mac2HostAddr(src)[i] = (uint8)(0x10 + i);
	store(E(GL_UNPACK_ROW_LENGTH), 3);
	store(E(GL_UNPACK_SKIP_ROWS), 1);
	store(E(GL_UNPACK_SKIP_PIXELS), 1);
	store(E(GL_UNPACK_ALIGNMENT), 1);
	C(glTexImage2D, E(GL_TEXTURE_2D), 0, E(GL_LUMINANCE), 2, 2, 0, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), src);
	check_error("glTexImage2D", GL_NO_ERROR);
	store(E(GL_PACK_ROW_LENGTH), 4);
	store(E(GL_PACK_SKIP_ROWS), 1);
	store(E(GL_PACK_ALIGNMENT), 1);
	C(glGetTexImage, E(GL_TEXTURE_2D), 0, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), dst);
	check_error("glGetTexImage", GL_NO_ERROR);
	const uint8 want[16] = {GUARD, GUARD, GUARD, GUARD, 0x14, 0x15, GUARD, GUARD, 0x17, 0x18, GUARD, GUARD,
		GUARD, GUARD, GUARD, GUARD};
	check("glTexImage2D and glGetTexImage: the texels the pixel storage names", !memcmp(Mac2HostAddr(dst), want, 16));
}

static void tex_3d_sane()
{
	// Two images of 1 by 1 pixel, 2 bytes apart and one image in; back 3
	// bytes apart, one image in
	const uint32 src = alloc(16), dst = guarded(16);
	for (int i = 0; i < 16; i++)
		Mac2HostAddr(src)[i] = (uint8)(0x20 + i);
	store(E(GL_UNPACK_ALIGNMENT), 1);
	store(E(GL_UNPACK_IMAGE_HEIGHT), 2);
	store(E(GL_UNPACK_SKIP_IMAGES), 1);
	C(glTexImage3D, E(GL_TEXTURE_3D), 0, E(GL_LUMINANCE), 1, 1, 2, 0, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), src);
	check_error("glTexImage3D", GL_NO_ERROR);
	store(E(GL_PACK_ALIGNMENT), 1);
	store(E(GL_PACK_IMAGE_HEIGHT), 3);
	store(E(GL_PACK_SKIP_IMAGES), 1);
	C(glGetTexImage, E(GL_TEXTURE_3D), 0, E(GL_LUMINANCE), E(GL_UNSIGNED_BYTE), dst);
	check_error("glGetTexImage", GL_NO_ERROR);
	const uint8 *d = Mac2HostAddr(dst);
	bool ok = d[3] == 0x22 && d[6] == 0x24;
	for (int i = 0; i < 16; i++)
		ok = ok && (i == 3 || i == 6 || d[i] == GUARD);
	check("glTexImage3D and glGetTexImage: the images the pixel storage names", ok);
}

static void bitmap_sane()
{
	// 8 bits from bit 4 of the second byte of the second row of 3 bytes
	const uint32 src = alloc(16);
	uint8 *s = Mac2HostAddr(src);
	s[4] = 0x0f;
	s[5] = 0xf0;
	store(E(GL_UNPACK_ROW_LENGTH), 24);
	store(E(GL_UNPACK_SKIP_ROWS), 1);
	store(E(GL_UNPACK_SKIP_PIXELS), 12);
	store(E(GL_UNPACK_ALIGNMENT), 1);
	C(glColor4f, 1.0f, 1.0f, 1.0f, 1.0f);
	C(glRasterPos2f, -1.0f, -1.0f);
	C(glBitmap, 9, 1, 0.0f, 0.0f, 9.0f, 0.0f, src);
	check_error("glBitmap", GL_NO_ERROR);
	const uint32 dst = alloc(64);
	store(E(GL_PACK_ALIGNMENT), 1);
	C(glReadPixels, 0, 0, 9, 1, E(GL_RGBA), E(GL_UNSIGNED_BYTE), dst);
	bool ok = true;
	for (int i = 0; i < 9; i++) {
		const uint32 got = ReadMacInt32(dst + 4 * i);
		ok = ok && got == (i < 8 ? 0xffffffffu : 0x0000ffffu);
	}
	check("glBitmap: the bits the pixel storage names", ok);
}

static void stipple_sane()
{
	// Rows of 64 bits, 8 bytes apart; back 4 bytes apart
	const uint32 src = alloc(256), dst = guarded(128);
	uint8 *s = Mac2HostAddr(src);
	for (int y = 0; y < 32; y++)
		for (int b = 0; b < 4; b++)
			s[y * 8 + b] = (uint8)(y * 4 + b + 1);
	store(E(GL_UNPACK_ROW_LENGTH), 64);
	store(E(GL_UNPACK_ALIGNMENT), 1);
	C(glPolygonStipple, src);
	C(glGetPolygonStipple, dst);
	check_error("glPolygonStipple and glGetPolygonStipple", GL_NO_ERROR);
	bool ok = true;
	for (int i = 0; i < 128; i++)
		ok = ok && Mac2HostAddr(dst)[i] == (uint8)(i + 1);
	check("glPolygonStipple and glGetPolygonStipple: the rows the pixel storage names", ok);
}

// --- The cases ---

struct Case {
	const char *name;
	void (*run)();
};

static const Case cases[] = {
	{"glReadPixels, unsigned bytes, rows 2^30 bytes apart", read_bytes_far},
	{"glReadPixels, floats, rows 2^30 bytes apart", read_floats_far},
	{"glDrawPixels, unsigned bytes, rows 2^30 bytes apart", draw_bytes_far},
	{"glDrawPixels, floats, rows 2^30 bytes apart", draw_floats_far},
	{"glBitmap, rows 2^28 bytes apart", bitmap_far},
	{"glTexImage2D, rows 0x55555556 bytes apart", tex_image_far},
	{"glTexSubImage2D, rows 0x55555556 bytes apart", tex_sub_image_far},
	{"glTexImage3D, rows 0x55555556 bytes apart", tex_image_3d_far},
	{"glTexImage3D, an image at 2^32", tex_image_3d_slice_far},
	{"glGetTexImage, rows 0x55555556 bytes apart", get_tex_image_far},
	{"glGetTexImage of a 3D texture, rows 0x55555556 bytes apart", get_tex_image_3d_far},
	{"glGetTexImage of a 3D texture, an image at 2^32", get_tex_image_3d_slice_far},
	{"glPolygonStipple, rows 138547333 bytes apart", stipple_far},
	{"glGetPolygonStipple, rows 138547333 bytes apart", get_stipple_far},
	{"glConvolutionFilter2D, rows 0x55555556 bytes apart", convolution_far},
	{"glGetConvolutionFilter, rows 0x55555556 bytes apart", get_convolution_far},
	{"a list's glDrawPixels, rows 2^30 bytes apart", list_draw_far},
	{"a list's glTexImage3D, rows 0x55555556 bytes apart", list_tex_image_3d_far},
	{"glReadPixels of 4097 by 4096 pixels", read_many},
	{"glDrawPixels of 4097 by 4096 pixels", draw_many},
	{"glCopyPixels of 4097 by 4096 pixels", copy_many},
	{"glBitmap of 65536 by 65537 bits", bitmap_many},
	{"glReadPixels with a sane pixel storage", read_sane},
	{"glDrawPixels with a sane pixel storage", draw_sane},
	{"glTexImage2D and glGetTexImage with a sane pixel storage", tex_sane},
	{"glTexImage3D and glGetTexImage with a sane pixel storage", tex_3d_sane},
	{"glBitmap with a sane pixel storage", bitmap_sane},
	{"glPolygonStipple with a sane pixel storage", stipple_sane},
};

// One case, from a fresh context: true if it passed
static bool run_case(const Case &k)
{
	checks = failures = 0;
	start();
	k.run();
	finish();
	return failures == 0;
}

#if EXTENT_FORK
static char fault_line[256];
static void on_fault(int)
{
	const ssize_t n = write(1, fault_line, strlen(fault_line));
	(void)n;
	_exit(2);
}
#endif

int main(int argc, char **argv)
{
	verbose = argc > 1 && !strcmp(argv[1], "-v");
	const int n = (int)(sizeof(cases) / sizeof(cases[0]));
	int failed = 0;
#if EXTENT_FORK
	// 64 GB, of which the first 16 MB are the RAM: every host address
	// Mac2HostAddr gives, and rows up to 60 GB further, fault
	const size_t reserved = (size_t)64 << 30;
	void *m = mmap(NULL, reserved, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
	if (m == MAP_FAILED || mprotect(m, RAMSize, PROT_READ | PROT_WRITE) != 0) {
		printf("FAIL  extent: cannot reserve the pretend guest's memory\n");
		return 1;
	}
	guest_memory = (uint8 *)m;
	for (int i = 0; i < n; i++) {
		snprintf(fault_line, sizeof(fault_line), "FAIL  %s: a host fault outside the guest's RAM\n", cases[i].name);
		fflush(stdout);
		const pid_t pid = fork();
		if (pid == 0) {
			signal(SIGSEGV, on_fault);
			signal(SIGBUS, on_fault);
			alarm(60);
			const bool ok = run_case(cases[i]);
			fflush(stdout);
			_exit(ok ? 0 : 1);
		}
		int status = 0;
		if (pid < 0 || waitpid(pid, &status, 0) != pid) {
			printf("FAIL  %s: no process for it\n", cases[i].name);
			failed++;
			continue;
		}
		if (WIFSIGNALED(status))
			printf("FAIL  %s: ended by signal %d\n", cases[i].name, WTERMSIG(status));
		const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
		if (!ok)
			failed++;
		else if (verbose)
			printf("ok    %s\n", cases[i].name);
	}
#else
	guest_memory = (uint8 *)calloc(RAMSize, 1);
	for (int i = 0; i < n; i++) {
		const bool ok = run_case(cases[i]);
		if (!ok)
			failed++;
		else if (verbose)
			printf("ok    %s\n", cases[i].name);
	}
#endif
	printf("extent: %d cases, %d failed\n", n, failed);
	return failed ? 1 : 0;
}
