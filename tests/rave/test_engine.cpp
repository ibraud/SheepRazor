/*
 *  test_engine.cpp - Run the RAVE engine without the emulator
 *
 *  Builds SheepRazor/src/rave as it is around a pretend guest: its memory
 *  is a host buffer with a screen in it, and each call goes through
 *  RaveDispatch with the method number found the way the guest finds it
 *  (the plug-in's entry, QARegisterEngine, the engine's method getter,
 *  QARegisterDrawMethod). There is no GPU in this build, so the engine
 *  draws with its own rasteriser.
 *
 *  The test prints one line for each result: a value the guest got back,
 *  or a digest of the pretend screen (or of a memory target) after a
 *  scene. run.sh compares the lines with engine_baseline.txt. They say
 *  what the engine did when the baseline was recorded, not what is right:
 *  a change to the rasteriser's arithmetic changes digests, and the commit
 *  that changes the baseline says why.
 *
 *    test_engine                 print the lines
 *    test_engine --pictures DIR  and save each scene's screen there as PPM
 *    test_engine bench           time the draw loop instead
 *
 *  Built with -DUSE_SDL3 and SDL3's flags, the engine draws on the host's
 *  GPU instead (RAVE_BACKEND=soft still picks the rasteriser, and so does
 *  TEST_RAVEGPU_OFF=1, which stands for "ravegpu false" in the prefs).
 *  Those digests depend on the GPU and have no baseline: compare the lines
 *  of two builds on one machine.
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "prefs.h"
#include "thunks.h"
#include "video.h"
#include "rave.h"

#ifdef USE_SDL3
#include <SDL3/SDL.h>
#endif
#include <math.h>
#include <chrono>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

// --- The pretend guest ---

static const uint32 MEMORY_SIZE = 32 << 20;
uint8 *guest_memory;
uint32 guest_base = 0x10000000;

static const int SW = 320, SH = 240;		// The screen
VideoInfo VModes[2];						// 0: 32 bits, 1: 16 bits
int cur_mode = 0;
uint32 screen_base;
int frame_writes = 0;

static uint32 next_free;
static uint32 alloc(uint32 size)
{
	const uint32 a = next_free;
	next_free += (size + 15) & ~15u;
	if (next_free - guest_base > MEMORY_SIZE) {
		fprintf(stderr, "the pretend guest is out of memory\n");
		exit(2);
	}
	memset(Mac2HostAddr(a), 0, size);
	return a;
}

uint32 SheepMem::ReserveProc(uint32 size) { return alloc(size); }

static bool pref_rave = true;
bool PrefsFindBool(const char *name)
{
	if (!strcmp(name, "ravegpu"))
		return !getenv("TEST_RAVEGPU_OFF");
	return strcmp(name, "rave") ? true : pref_rave;
}

// The two routines the plug-in imports, as the addresses the engine calls
static const uint32 QA_REGISTER_ENGINE = 0x0badc0de, QA_REGISTER_DRAW_METHOD = 0x0badd0de;
static const uint32 NOTICE_PROC = 0x0badf00d;
static uint32 engine_method_getter;						// What the engine gave QARegisterEngine
static std::map<uint32, std::vector<uint32> > draw_tvects;	// By draw context, what QARegisterDrawMethod got
static int notices;
static uint32 notice_context, notice_refcon;

uint32 call_macos1(uint32 tvect, uint32 arg1)
{
	if (tvect != QA_REGISTER_ENGINE)
		printf("unexpected call of %#x\n", tvect);
	engine_method_getter = arg1;
	return 0;
}

uint32 call_macos2(uint32 tvect, uint32 arg1, uint32 arg2)
{
	if (tvect != NOTICE_PROC)
		printf("unexpected call of %#x\n", tvect);
	notices++;
	notice_context = arg1;
	notice_refcon = arg2;
	return 0;
}

uint32 call_macos3(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3)
{
	if (tvect != QA_REGISTER_DRAW_METHOD)
		printf("unexpected call of %#x\n", tvect);
	std::vector<uint32> &v = draw_tvects[arg1];
	if (v.size() <= arg2)
		v.resize(arg2 + 1);
	v[arg2] = arg3;
	return 0;
}

// --- Calls, as the guest makes them ---

// RAVE's own numbers (RAVE.h's TQAEngineMethodTag and TQADrawMethodTag)
enum {
	E_DrawPrivateNew, E_DrawPrivateDelete, E_CheckDevice, E_Gestalt, E_TextureNew, E_TextureDetach, E_TextureDelete,
	E_BitmapNew, E_BitmapDetach, E_BitmapDelete, E_ColorTableNew, E_ColorTableDelete,
	E_TextureBindColorTable, E_BitmapBindColorTable, E_AccessTexture
};
enum {
	D_SetFloat, D_SetInt, D_SetPtr, D_GetFloat, D_GetInt, D_GetPtr, D_DrawPoint, D_DrawLine, D_DrawTriGouraud,
	D_DrawTriTexture, D_DrawVGouraud, D_DrawVTexture, D_DrawBitmap, D_RenderStart, D_RenderEnd, D_RenderAbort,
	D_Flush, D_Sync, D_SubmitVerticesGouraud, D_SubmitVerticesTexture, D_DrawTriMeshGouraud, D_DrawTriMeshTexture,
	D_SetNoticeMethod, D_GetNoticeMethod, D_SubmitMultiTextureParams, D_AccessDrawBuffer, D_AccessDrawBufferEnd,
	D_AccessZBuffer, D_AccessZBufferEnd, D_ClearDrawBuffer, D_ClearZBuffer, D_TextureFromContext,
	D_BitmapFromContext, D_Busy, D_SwapBuffers, D_COUNT
};
enum {	// Tags
	T_ZFunction = 0, T_ColorBG_a = 1, T_ColorBG_r, T_ColorBG_g, T_ColorBG_b, T_Width = 5,
	T_Blend = 9, T_PerspectiveZ = 10, T_TextureFilter = 11, T_TextureOp = 12, T_Texture = 13,
	T_ZBufferMask = 28, T_AlphaTestFunc = 31, T_DontSwap = 32, T_AlphaTestRef = 46,
	T_GL_BlendSrc = 109, T_GL_BlendDst = 110,
	T_ATI_Version = 1011, T_ATI_Texture = 1018, T_ATI_Functions = 1021, T_ATI_ZWrite = 1022, T_ATI_WriteRed = 1035
};
enum { Px_Alpha1 = 0, Px_RGB16, Px_ARGB16, Px_RGB32, Px_ARGB32, Px_CL4, Px_CL8,
	Px_RGB8_332 = 9, Px_ARGB16_4444, Px_ACL16_88, Px_I8, Px_AI16_88 };

// Call the routine a TVECT names: its code is one of the engine's stubs,
// which loads the method's number, and its second word is the r2 to call with
static uint32 call(uint32 tvect, std::initializer_list<uint32> args, double *f1 = NULL)
{
	uint32 a[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
	int n = 0;
	for (uint32 v : args)
		a[n++] = v;
	const uint32 code = ReadMacInt32(tvect), toc = ReadMacInt32(tvect + 4);
	const uint32 li = ReadMacInt32(code);
	if ((li & 0xffff0000) != 0x39800000 || ReadMacInt32(code + 4) != NativeOpcode(NATIVE_RAVE)) {
		printf("TVECT %#x does not lead to an entry stub\n", tvect);
		exit(1);
	}
	double f = 0;
	return RaveDispatch(li & 0xffff, toc, a, f1 ? f1 : &f);
}

// The TVECT of an engine method, or 0 with the error printed
static uint32 engine_method(uint32 tag)
{
	const uint32 result = alloc(4);
	const uint32 err = call(engine_method_getter, { tag, result });
	if (err) {
		printf("engine method %u: error %u\n", tag, err);
		return 0;
	}
	return ReadMacInt32(result);
}

static uint32 engine(uint32 tag, std::initializer_list<uint32> args)
{
	return call(engine_method(tag), args);
}

static uint32 draw(uint32 dc, uint32 tag, std::initializer_list<uint32> args = {}, double *f1 = NULL)
{
	uint32 a[8] = { dc, 0, 0, 0, 0, 0, 0, 0 };
	int n = 1;
	for (uint32 v : args)
		a[n++] = v;
	return call(draw_tvects[dc][tag], { a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7] }, f1);
}

static void set_int(uint32 dc, uint32 tag, uint32 value) { draw(dc, D_SetInt, { tag, value }); }
static void set_float(uint32 dc, uint32 tag, double value) { draw(dc, D_SetFloat, { tag }, &value); }
static void set_ptr(uint32 dc, uint32 tag, uint32 value) { draw(dc, D_SetPtr, { tag, value }); }

// --- Things in guest memory ---

static void put_float(uint32 addr, float f)
{
	union { float f; uint32 i; } u;
	u.f = f;
	WriteMacInt32(addr, u.i);
}

static void put_words(uint32 addr, std::initializer_list<uint32> words)
{
	for (uint32 w : words) {
		WriteMacInt32(addr, w);
		addr += 4;
	}
}

static void put_shorts(uint32 addr, std::initializer_list<int> shorts)
{
	for (int s : shorts) {
		WriteMacInt16(addr, s & 0xffff);
		addr += 2;
	}
}

// A draw context on the screen (device 0) or on the device given. Returns
// the guest's TQADrawContext, or 0 with the error printed.
static uint32 new_context(int left, int top, int right, int bottom, uint32 flags = 0, uint32 clip = 0, uint32 device = 0)
{
	const uint32 dc = alloc(256), rect = alloc(16);
	if (device == 0) {
		device = alloc(24);
		WriteMacInt32(device, 1);
	}
	put_words(rect, { (uint32)left, (uint32)right, (uint32)top, (uint32)bottom });
	const uint32 err = engine(E_DrawPrivateNew, { dc, device, rect, clip, flags });
	if (err) {
		printf("new context: error %u\n", err);
		return 0;
	}
	return dc;
}

static void delete_context(uint32 dc)
{
	engine(E_DrawPrivateDelete, { ReadMacInt32(dc) });
	draw_tvects.erase(dc);
}

// A memory device (TQADevice) of the given pixel type, its pixels filled with 0x11
static uint32 memory_device(int w, int h, uint32 pixel_type, uint32 *base, int *row_bytes)
{
	*row_bytes = w * (pixel_type == Px_RGB16 || pixel_type == Px_ARGB16 ? 2 : 4) + 8;
	*base = alloc(*row_bytes * h);
	memset(Mac2HostAddr(*base), 0x11, *row_bytes * h);
	const uint32 device = alloc(24);
	put_words(device, { 0, (uint32)*row_bytes, pixel_type, (uint32)w, (uint32)h, *base });
	return device;
}

// A TQAClip around a region
static uint32 clip_of(uint32 region)
{
	const uint32 handle = alloc(4), clip = alloc(8);
	WriteMacInt32(handle, region);
	put_words(clip, { 0, handle });
	return clip;
}

static uint32 rect_region(int top, int left, int bottom, int right)
{
	const uint32 rgn = alloc(10);
	put_shorts(rgn, { 10, top, left, bottom, right });
	return rgn;
}

// (10,10) to (60,30) with (30,30) to (60,50) below it, moved by dx, dy
static uint32 step_region(int dx, int dy)
{
	const uint32 rgn = alloc(40);
	put_shorts(rgn, { 38, 10 + dy, 10 + dx, 50 + dy, 60 + dx,
		10 + dy, 10 + dx, 60 + dx, 0x7fff,
		30 + dy, 10 + dx, 30 + dx, 0x7fff,
		50 + dy, 30 + dx, 60 + dx, 0x7fff,
		0x7fff });
	return rgn;
}

struct V {
	float x, y, z, inv_w, r, g, b, a;
	float u, v, kr, kg, kb, sr, sg, sb;		// u and v as given, not yet divided by w
};

static V vert(float x, float y, float z, uint32 argb, float u = 0, float v = 0, float inv_w = 1)
{
	V r;
	r.x = x; r.y = y; r.z = z; r.inv_w = inv_w;
	r.a = (argb >> 24) / 255.0f; r.r = ((argb >> 16) & 255) / 255.0f;
	r.g = ((argb >> 8) & 255) / 255.0f; r.b = (argb & 255) / 255.0f;
	r.u = u; r.v = v;
	r.kr = r.kg = r.kb = 1; r.sr = r.sg = r.sb = 0;
	return r;
}

static uint32 put_verts(const std::vector<V> &verts, bool textured)
{
	const uint32 size = textured ? 64 : 32;
	const uint32 addr = alloc(size * verts.size() + 16);
	for (size_t i = 0; i < verts.size(); i++) {
		const V &v = verts[i];
		const float f[16] = { v.x, v.y, v.z, v.inv_w, v.r, v.g, v.b, v.a,
			v.u * v.inv_w, v.v * v.inv_w, v.kr, v.kg, v.kb, v.sr, v.sg, v.sb };
		for (uint32 k = 0; k < size / 4; k++)
			put_float(addr + i * size + 4 * k, f[k]);
	}
	return addr;
}

enum { Mode_Point, Mode_Line, Mode_Polyline, Mode_Tri, Mode_Strip, Mode_Fan };

static void draw_verts(uint32 dc, uint32 mode, const std::vector<V> &verts, bool textured = false)
{
	draw(dc, textured ? D_DrawVTexture : D_DrawVGouraud, { (uint32)verts.size(), mode, put_verts(verts, textured) });
}

static std::vector<V> quad(float x0, float y0, float x1, float y1, float z, uint32 argb, float repeat = 1, float inv_w = 1)
{
	return { vert(x0, y0, z, argb, 0, 0, inv_w), vert(x1, y0, z, argb, repeat, 0, inv_w), vert(x1, y1, z, argb, repeat, repeat, inv_w),
		vert(x0, y0, z, argb, 0, 0, inv_w), vert(x1, y1, z, argb, repeat, repeat, inv_w), vert(x0, y1, z, argb, 0, repeat, inv_w) };
}

// The picture every texture is made from: a colour gradient with a
// checkerboard over it and alpha that rises along a diagonal
static uint32 picture_argb(int x, int y, int w, int h)
{
	const uint32 r = 255 * x / (w > 1 ? w - 1 : 1), g = 255 * y / (h > 1 ? h - 1 : 1), b = ((x / 2 + y / 2) & 1) ? 255 : 40;
	const uint32 a = 255 * (x + y) / (w + h > 2 ? w + h - 2 : 1);
	return (a << 24) | (r << 16) | (g << 8) | b;
}

// One pixel of an image in guest memory, as its pixel type stores it
static void put_pixel(uint32 row, int x, uint32 pixel_type, uint32 p)
{
	const uint32 a = p >> 24, r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
	switch (pixel_type) {
	case Px_RGB16: case Px_ARGB16:
		WriteMacInt16(row + 2 * x, ((a >= 128) << 15) | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3));
		break;
	case Px_RGB32: case Px_ARGB32:
		WriteMacInt32(row + 4 * x, p);
		break;
	case Px_ARGB16_4444:
		WriteMacInt16(row + 2 * x, ((a >> 4) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4));
		break;
	case Px_RGB8_332:
		WriteMacInt8(row + x, ((r >> 5) << 5) | ((g >> 5) << 2) | (b >> 6));
		break;
	case Px_I8:
		WriteMacInt8(row + x, g);
		break;
	case Px_AI16_88: case Px_ACL16_88:
		WriteMacInt16(row + 2 * x, (a << 8) | g);
		break;
	case Px_CL8:
		WriteMacInt8(row + x, (x * 7 + (r >> 4) * 16 + (g >> 6)) & 255);
		break;
	case Px_CL4:
		WriteMacInt8(row + x / 2, ReadMacInt8(row + x / 2) | (((x + (g >> 5)) & 15) << ((x & 1) ? 0 : 4)));
		break;
	case Px_Alpha1:
		if (a >= 128)
			WriteMacInt8(row + x / 8, ReadMacInt8(row + x / 8) | (0x80 >> (x & 7)));
		break;
	}
}

// A TQAImage of the picture. Rows are 4 bytes longer than they need be.
static uint32 put_image(int w, int h, uint32 pixel_type)
{
	const int row_bytes = w * 4 + 4;
	const uint32 pixmap = alloc(row_bytes * h), image = alloc(16);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
			put_pixel(pixmap + y * row_bytes, x, pixel_type, picture_argb(x, y, w, h));
	put_words(image, { (uint32)w, (uint32)h, (uint32)row_bytes, pixmap });
	return image;
}

// A texture or bitmap of the picture; 0 with the error printed
static uint32 new_texture(int w, int h, uint32 pixel_type, uint32 flags = 0, bool bitmap = false)
{
	const uint32 result = alloc(4);
	const uint32 err = engine(bitmap ? E_BitmapNew : E_TextureNew, { flags, pixel_type, put_image(w, h, pixel_type), result });
	if (err) {
		printf("new %s of pixel type %u: error %u\n", bitmap ? "bitmap" : "texture", pixel_type, err);
		return 0;
	}
	return ReadMacInt32(result);
}

static uint32 new_color_table(int entries, bool transparent)
{
	const uint32 data = alloc(4 * entries), result = alloc(4);
	for (int i = 0; i < entries; i++)
		WriteMacInt32(data + 4 * i, 0x12000000 | ((i * 255 / (entries - 1)) << 16) | ((255 - i * 255 / (entries - 1)) << 8) | ((i * 37) & 255));
	const uint32 err = engine(E_ColorTableNew, { entries == 256 ? 0u : 1u, data, transparent, result });
	if (err)
		printf("new colour table: error %u\n", err);
	return ReadMacInt32(result);
}

// --- Results ---

static const char *pictures_dir = NULL;
static int lines = 0;

static uint64 digest(const uint8 *p, size_t n)
{
	uint64 h = 0xcbf29ce484222325ull;
	for (size_t i = 0; i < n; i++)
		h = (h ^ p[i]) * 0x100000001b3ull;
	return h;
}

static bool quiet = false;			// For the timing run

static void value(const char *what, uint32 v)
{
	if (quiet)
		return;
	printf("%-44s %#x\n", what, v);
	lines++;
}

static void save_ppm(const char *name)
{
	const std::string path = std::string(pictures_dir) + "/" + name + ".ppm";
	FILE *f = fopen(path.c_str(), "wb");
	if (!f)
		return;
	fprintf(f, "P6 %d %d 255\n", SW, SH);
	const bool is_16 = cur_mode == 1;
	for (int y = 0; y < SH; y++)
		for (int x = 0; x < SW; x++) {
			const uint8 *p = Mac2HostAddr(screen_base + y * VModes[cur_mode].viRowBytes + x * (is_16 ? 2 : 4));
			uint8 rgb[3] = { p[1], p[2], p[3] };
			if (is_16) {
				const uint32 q = (p[0] << 8) | p[1];
				rgb[0] = ((q >> 10) & 31) << 3; rgb[1] = ((q >> 5) & 31) << 3; rgb[2] = (q & 31) << 3;
			}
			fwrite(rgb, 1, 3, f);
		}
	fclose(f);
}

// The screen's bytes after a scene
static void screen(const char *name)
{
	printf("%-44s %016llx\n", name, (unsigned long long)digest(Mac2HostAddr(screen_base), SW * SH * 4));
	lines++;
	if (pictures_dir)
		save_ppm(name);
}

static void memory(const char *name, uint32 base, size_t size)
{
	printf("%-44s %016llx\n", name, (unsigned long long)digest(Mac2HostAddr(base), size));
	lines++;
}

static uint32 scene_mark;

// A scene starts from a grey screen and frees what the last one put in guest memory
static void begin_scene()
{
	if (scene_mark)
		next_free = scene_mark;
	scene_mark = next_free;
	memset(Mac2HostAddr(screen_base), 0x5a, SW * SH * 4);
}

static void frame_start(uint32 dc) { draw(dc, D_RenderStart, { 0, 0 }); }
static uint32 frame_end(uint32 dc) { return draw(dc, D_RenderEnd); }

// One frame of a context of 128 by 96 at (16,16): 'body' draws it
template <typename Body>
static void scene(const char *name, Body body, uint32 flags = 0)
{
	begin_scene();
	const uint32 dc = new_context(16, 16, 144, 112, flags);
	set_float(dc, T_ColorBG_r, 0.125);
	set_float(dc, T_ColorBG_b, 0.25);
	frame_start(dc);
	body(dc);
	frame_end(dc);
	screen(name);
	delete_context(dc);
}

static uint32 seed;
static float rnd()
{
	seed = seed * 1664525 + 1013904223;
	return (seed >> 8) * (1.0f / 16777216.0f);
}
static uint32 rnd_color()
{
	seed = seed * 1664525 + 1013904223;
	return seed;
}

// --- The scenes ---

static void test_registration()
{
	pref_rave = false;
	value("entry with rave off", RaveEntry());
	pref_rave = true;
	const uint32 entry = RaveEntry();
	// The plug-in's data: its two imports, then room for the methods
	const uint32 toc = alloc(RAVE_PLUGIN_DATA_SIZE), tvect = alloc(8);
	put_words(toc, { QA_REGISTER_ENGINE, QA_REGISTER_DRAW_METHOD });
	put_words(tvect, { entry, toc });
	value("plug-in initialisation", call(tvect, {}));
	value("engine registered", engine_method_getter != 0);
	for (uint32 tag = 0; tag < 20; tag++) {
		char what[64];
		snprintf(what, sizeof(what), "engine method %u provided", tag);
		const uint32 result = alloc(4);
		value(what, call(engine_method_getter, { tag, result }) == 0 && ReadMacInt32(result) != 0);
	}
}

static void test_gestalt()
{
	const uint32 response = alloc(64);
	for (uint32 selector = 0; selector < 18; selector++) {
		char what[64];
		WriteMacInt32(response, 0xdeadbeef);
		const uint32 err = engine(E_Gestalt, { selector, response });
		snprintf(what, sizeof(what), "gestalt %u, error", selector);
		value(what, err);
		snprintf(what, sizeof(what), "gestalt %u", selector);
		if (selector == 6)
			printf("%-44s %s\n", what, (const char *)Mac2HostAddr(response));
		else
			value(what, ReadMacInt32(response));
	}
}

static void test_devices()
{
	const uint32 device = alloc(24);
	WriteMacInt32(device, 1);
	value("check device: screen, 32 bits", engine(E_CheckDevice, { device }));
	cur_mode = 1;
	value("check device: screen, 16 bits", engine(E_CheckDevice, { device }));
	VModes[1].viAppleMode = 0x83;		// 8 bits
	value("check device: screen, 8 bits", engine(E_CheckDevice, { device }));
	value("new context on an 8-bit screen", new_context(0, 0, 32, 32) != 0);
	VModes[1].viAppleMode = APPLE_16_BIT;
	cur_mode = 0;
	for (uint32 type = 0; type < 14; type++) {
		char what[64];
		snprintf(what, sizeof(what), "check device: memory, pixel type %u", type);
		put_words(device, { 0, 0, type });
		value(what, engine(E_CheckDevice, { device }));
	}
	// A type past the mask's 32 bits is none: 33 was once taken for type 1
	put_words(device, { 0, 0, 33 });
	value("check device: memory, pixel type 33", engine(E_CheckDevice, { device }));
	WriteMacInt32(device, 2);
	value("check device: neither", engine(E_CheckDevice, { device }));
	value("new context: empty rectangle", new_context(10, 10, 10, 20) != 0);
	value("new context: 9000 wide", new_context(0, 0, 9000, 20) != 0);
}

static void test_state()
{
	begin_scene();
	const uint32 dc = new_context(0, 0, 32, 32);
	char what[64];
	for (uint32 tag : { 0u, 5u, 9u, 28u, 31u, 63u, 64u, 109u, 110u, 1011u, 1022u, 1035u, 1036u, 1037u, 2000u }) {
		snprintf(what, sizeof(what), "integer tag %u at first", tag);
		value(what, draw(dc, D_GetInt, { tag }));
		set_int(dc, tag, 0x1234 + tag);
		snprintf(what, sizeof(what), "integer tag %u after it is set", tag);
		value(what, draw(dc, D_GetInt, { tag }));
	}
	value("Z mask after the ATI Z write tag", draw(dc, D_GetInt, { T_ZBufferMask }));
	for (uint32 tag : { 1u, 5u, 6u, 7u, 46u, 63u, 64u, 300u }) {
		double f = -1;
		draw(dc, D_GetFloat, { tag }, &f);
		snprintf(what, sizeof(what), "float tag %u at first, times 2^20", tag);
		value(what, (uint32)(int32)(f * 1048576.0));
		set_float(dc, tag, 0.75 + tag);
		draw(dc, D_GetFloat, { tag }, &f);
		snprintf(what, sizeof(what), "float tag %u after it is set, times 4", tag);
		value(what, (uint32)(int32)(f * 4));
	}
	for (uint32 tag : { 13u, 14u, 1018u, 3000u }) {
		snprintf(what, sizeof(what), "pointer tag %u at first", tag);
		value(what, draw(dc, D_GetPtr, { tag }));
		set_ptr(dc, tag, 0x4000 + tag);
		snprintf(what, sizeof(what), "pointer tag %u after it is set", tag);
		value(what, draw(dc, D_GetPtr, { tag }));
	}
	value("ATI's function table is there", draw(dc, D_GetPtr, { T_ATI_Functions }) != 0);

	const uint32 out = alloc(8);
	value("set notice method 0", draw(dc, D_SetNoticeMethod, { 0, NOTICE_PROC, 0x77 }));
	value("set notice method 8", draw(dc, D_SetNoticeMethod, { 8, NOTICE_PROC, 0x77 }));
	value("get notice method 0", draw(dc, D_GetNoticeMethod, { 0, out, out + 4 }));
	value("notice method 0, routine", ReadMacInt32(out));
	value("notice method 0, constant", ReadMacInt32(out + 4));
	value("get notice method 9", draw(dc, D_GetNoticeMethod, { 9, out, out + 4 }));
	notices = 0;
	frame_start(dc);
	value("render end", frame_end(dc));
	value("notices after a frame", notices);
	value("notice got the context", notice_context == dc);
	value("notice got its constant", notice_refcon);
	value("frame writes after a frame", frame_writes);

	for (uint32 method : { (uint32)D_Flush, (uint32)D_Sync, (uint32)D_Busy, (uint32)D_RenderAbort, (uint32)D_SubmitMultiTextureParams,
			(uint32)D_AccessDrawBuffer, (uint32)D_AccessZBuffer, (uint32)D_TextureFromContext, (uint32)D_BitmapFromContext }) {
		snprintf(what, sizeof(what), "draw method %u returns", method);
		value(what, draw(dc, method));
	}
	// A context the engine does not know
	const uint32 stranger = alloc(256);
	draw_tvects[stranger] = draw_tvects[dc];
	value("a draw method on an unknown context", draw(stranger, D_RenderStart, { 0, 0 }));
	draw_tvects.erase(stranger);
	delete_context(dc);
}

static void test_gouraud()
{
	scene("gouraud triangle", [](uint32 dc) {
		draw_verts(dc, Mode_Tri, { vert(10, 8, 0.5f, 0xffff0000), vert(120, 30, 0.5f, 0xff00ff00), vert(40, 90, 0.5f, 0xff0000ff) });
	});
	scene("gouraud triangle, other winding", [](uint32 dc) {
		draw_verts(dc, Mode_Tri, { vert(10, 8, 0.5f, 0xffff0000), vert(40, 90, 0.5f, 0xff0000ff), vert(120, 30, 0.5f, 0xff00ff00) });
	});
	scene("one triangle by DrawTriGouraud", [](uint32 dc) {
		const uint32 v = put_verts({ vert(64, 4, 0.5f, 0xffffffff), vert(124, 92, 0.5f, 0xff808080), vert(4, 92, 0.5f, 0xff000000) }, false);
		draw(dc, D_DrawTriGouraud, { v, v + 32, v + 64, 0 });
	});
	scene("edges shared by two triangles", [](uint32 dc) {
		// Each pixel along the diagonal belongs to one of the two only
		set_int(dc, T_Blend, 1);
		draw_verts(dc, Mode_Tri, quad(8, 8, 104, 80, 0.5f, 0x80ffffff));
	});
	scene("triangles that reach outside", [](uint32 dc) {
		draw_verts(dc, Mode_Tri, { vert(-50, -20, 0.5f, 0xffff0000), vert(200, 40, 0.5f, 0xff00ff00), vert(30, 300, 0.5f, 0xff0000ff),
			vert(-10, 50, 0.4f, 0xffffff00), vert(-90, 50, 0.4f, 0xffffff00), vert(-40, 90, 0.4f, 0xffffff00) });
	});
	scene("triangles of no area, and not numbers", [](uint32 dc) {
		draw_verts(dc, Mode_Tri, { vert(10, 10, 0.5f, 0xffffffff), vert(50, 50, 0.5f, 0xffffffff), vert(30, 30, 0.5f, 0xffffffff),
			vert(NAN, 10, 0.5f, 0xffffffff), vert(50, 50, 0.5f, 0xffffffff), vert(90, 30, 0.5f, 0xffffffff),
			vert(60, 60, 0.5f, 0xff00ffff), vert(100, 60, 0.5f, 0xff00ffff), vert(80, 90, 0.5f, 0xff00ffff) });
	});
	scene("200 seeded triangles", [](uint32 dc) {
		seed = 1;
		std::vector<V> v;
		for (int i = 0; i < 600; i++) {
			// Half of them on pixel centres and corners, for the rule about edges
			const bool snap = (i / 3) & 1;
			float x = rnd() * 150 - 10, y = rnd() * 120 - 10;
			if (snap) {
				x = floorf(x * 2) / 2; y = floorf(y * 2) / 2;
			}
			// One call a statement: the order of calls within an argument
			// list is the compiler's choice, and GCC's on x86-64 is not clang's
			const float z = rnd();
			v.push_back(vert(x, y, z, rnd_color() | 0xff000000));
		}
		draw_verts(dc, Mode_Tri, v);
	});
	scene("200 seeded triangles, blended", [](uint32 dc) {
		seed = 2;
		set_int(dc, T_Blend, 1);
		set_int(dc, T_ZFunction, 7);
		std::vector<V> v;
		for (int i = 0; i < 600; i++) {
			const float x = rnd() * 150 - 10, y = rnd() * 120 - 10, z = rnd();
			v.push_back(vert(x, y, z, rnd_color()));
		}
		draw_verts(dc, Mode_Tri, v);
	});
}

static void test_primitives()
{
	static const char *const names[6] = { "points", "lines", "polyline", "triangles", "strip", "fan" };
	for (uint32 mode = 0; mode < 6; mode++) {
		char what[64];
		snprintf(what, sizeof(what), "DrawVGouraud: %s", names[mode]);
		scene(what, [mode](uint32 dc) {
			set_float(dc, T_Width, mode == Mode_Polyline ? 3.5 : 1.0);
			draw_verts(dc, mode, { vert(64, 48, 0.5f, 0xffffffff), vert(20.5f, 10.5f, 0.5f, 0xffff0000), vert(110, 14, 0.5f, 0xff00ff00),
				vert(118, 80, 0.5f, 0xff0000ff), vert(60, 90, 0.5f, 0xffffff00), vert(12, 70, 0.5f, 0xffff00ff), vert(8, 30, 0.5f, 0xff00ffff) });
		});
	}
	scene("DrawPoint and DrawLine, with widths", [](uint32 dc) {
		const uint32 v = put_verts({ vert(30, 30, 0.5f, 0xffff8000), vert(100, 70, 0.5f, 0xff0080ff), vert(100, 70, 0.5f, 0xff0080ff) }, false);
		draw(dc, D_DrawPoint, { v });
		draw(dc, D_DrawLine, { v, v + 32 });
		draw(dc, D_DrawLine, { v + 32, v + 64 });		// No length
		set_float(dc, T_Width, 9);
		draw(dc, D_DrawPoint, { v + 32 });
		set_float(dc, T_Width, 0.25);
		draw(dc, D_DrawLine, { v + 32, v });
		draw_verts(dc, Mode_Tri, {});
		draw(dc, D_DrawVGouraud, { 3, Mode_Tri, 0 });
		draw(dc, D_DrawVGouraud, { 3, 9, v });			// No such mode
	});
	scene("triangle meshes", [](uint32 dc) {
		std::vector<V> v;
		for (int i = 0; i < 12; i++)
			v.push_back(vert(10 + 30 * (i % 4), 10 + 35 * (i / 4), 0.5f, 0xff000000 | (i * 0x152535), i % 4, i / 4));
		const uint32 tris = alloc(16 * 8);
		const uint32 index[8][3] = { {0, 1, 4}, {1, 5, 4}, {2, 3, 7}, {6, 7, 11}, {4, 5, 8}, {5, 9, 8}, {0, 1, 12}, {9, 10, 11} };
		for (int i = 0; i < 8; i++)
			put_words(tris + 16 * i, { 0, index[i][0], index[i][1], index[i][2] });
		draw(dc, D_SubmitVerticesGouraud, { 12, put_verts(v, false) });
		draw(dc, D_DrawTriMeshGouraud, { 4, tris });
		set_ptr(dc, T_Texture, new_texture(8, 8, Px_RGB32));
		draw(dc, D_DrawTriMeshTexture, { 2, tris + 16 * 4 });	// Gouraud vertices: drawn without the texture
		draw(dc, D_SubmitVerticesTexture, { 12, put_verts(v, true) });
		draw(dc, D_DrawTriMeshTexture, { 4, tris + 16 * 4 });
		draw(dc, D_DrawTriMeshGouraud, { 1, tris + 16 * 3 });	// Texture vertices, drawn plain
	});
}

static void test_depth()
{
	for (uint32 func = 0; func <= 8; func++) {
		char what[64];
		snprintf(what, sizeof(what), "Z function %u", func);
		scene(what, [func](uint32 dc) {
			set_int(dc, T_ZFunction, 1);
			draw_verts(dc, Mode_Tri, quad(8, 8, 80, 60, 0.5f, 0xffc00000));
			set_int(dc, T_ZFunction, func);
			draw_verts(dc, Mode_Tri, { vert(30, 20, 0.2f, 0xff00c000), vert(120, 40, 0.5f, 0xff00c000), vert(50, 90, 0.9f, 0xff00c000) });
			set_int(dc, T_ZFunction, 1);
			draw_verts(dc, Mode_Tri, quad(40, 30, 124, 92, 0.6f, 0xff0000c0));
		});
	}
	scene("Z writes masked", [](uint32 dc) {
		set_int(dc, T_ZBufferMask, 0);
		draw_verts(dc, Mode_Tri, quad(8, 8, 80, 60, 0.2f, 0xffc00000));
		set_int(dc, T_ZBufferMask, 1);
		draw_verts(dc, Mode_Tri, quad(40, 30, 124, 92, 0.6f, 0xff0000c0));
	});
	scene("Z writes masked by ATI's tag", [](uint32 dc) {
		set_int(dc, T_ATI_ZWrite, 0);
		draw_verts(dc, Mode_Tri, quad(8, 8, 80, 60, 0.2f, 0xffc00000));
		set_int(dc, T_ATI_ZWrite, 5);
		draw_verts(dc, Mode_Tri, quad(40, 30, 124, 92, 0.6f, 0xff0000c0));
		draw_verts(dc, Mode_Tri, quad(60, 50, 110, 80, 0.7f, 0xff00c0c0));
	});
	scene("depth from 1/w", [](uint32 dc) {
		set_int(dc, T_PerspectiveZ, 1);
		draw_verts(dc, Mode_Tri, quad(8, 8, 80, 60, 0.9f, 0xffc00000, 1, 0.5f));
		std::vector<V> v = quad(40, 30, 124, 92, 0.1f, 0xff0000c0, 1, 0.25f);
		v[1].inv_w = v[2].inv_w = v[4].inv_w = 2.0f;
		draw_verts(dc, Mode_Tri, v);
	});
	scene("a context without a Z buffer", [](uint32 dc) {
		draw_verts(dc, Mode_Tri, quad(8, 8, 80, 60, 0.2f, 0xffc00000));
		draw_verts(dc, Mode_Tri, quad(40, 30, 124, 92, 0.6f, 0xff0000c0));
	}, 1);
	scene("cleared buffers", [](uint32 dc) {
		draw_verts(dc, Mode_Tri, quad(8, 8, 80, 60, 0.2f, 0xffc00000));
		draw(dc, D_ClearZBuffer, { 0 });
		draw_verts(dc, Mode_Tri, quad(40, 30, 124, 92, 0.6f, 0xff0000c0));
		set_float(dc, T_ColorBG_g, 0.5);
		const uint32 functions = draw(dc, D_GetPtr, { T_ATI_Functions });
		call(ReadMacInt32(functions + 0), { dc, 0 });	// ATI's clear of the draw buffer
		draw_verts(dc, Mode_Tri, quad(60, 50, 110, 80, 0.7f, 0xff00c0c0));
		call(ReadMacInt32(functions + 4), { dc, 0 });	// and of the Z buffer
		draw_verts(dc, Mode_Tri, quad(20, 60, 90, 90, 0.8f, 0xffc0c000));
		value("an ATI function that is not provided", call(ReadMacInt32(functions + 4 * 7), { dc, 0 }));
	});
}

static void set_texture(uint32 dc, uint32 texture, uint32 op = 0, bool filter = false)
{
	set_ptr(dc, T_Texture, texture);
	set_int(dc, T_TextureOp, op);
	set_int(dc, T_TextureFilter, filter);
}

static void textured_quads(uint32 dc, uint32 texture, uint32 op = 0)
{
	set_int(dc, T_Blend, 1);
	set_texture(dc, texture, op, false);
	draw_verts(dc, Mode_Tri, quad(4, 4, 60, 60, 0.5f, 0xffffffff), true);
	set_texture(dc, texture, op, true);
	draw_verts(dc, Mode_Tri, quad(66, 4, 122, 60, 0.5f, 0xffffffff, 2.5f), true);
	// In perspective, and beyond 0 to 1
	std::vector<V> v = quad(4, 64, 122, 92, 0.5f, 0xc0ffffff, 1, 1);
	v[1].inv_w = v[2].inv_w = v[4].inv_w = 0.25f;
	v[0].u = v[3].u = v[5].u = -1.25f;
	draw_verts(dc, Mode_Tri, v, true);
}

static void test_textures()
{
	char what[64];
	for (uint32 type = 0; type < 14; type++)
		for (uint32 flags = 0; flags <= 64; flags += 64) {
			snprintf(what, sizeof(what), "texture of pixel type %u, flags %u", type, flags);
			scene(what, [type, flags](uint32 dc) {
				const uint32 t = new_texture(16, 12, type, flags);
				if (t && (type == Px_CL8 || type == Px_CL4)) {
					textured_quads(dc, t);			// Before a table is bound
					draw(dc, D_ClearZBuffer, { 0 });
					value("bind colour table", engine(E_TextureBindColorTable, { t, new_color_table(type == Px_CL8 ? 256 : 16, flags != 0) }));
				}
				if (t)
					textured_quads(dc, t);
				engine(E_TextureDelete, { t });
			});
		}
	value("bind colour table to a 32-bit texture", engine(E_TextureBindColorTable, { new_texture(4, 4, Px_RGB32), new_color_table(256, false) }));
	value("bind a table that is none", engine(E_BitmapBindColorTable, { new_texture(4, 4, Px_CL8), 0x1234 }));
	value("texture 5000 wide", new_texture(5000, 1, Px_I8) != 0);
	const uint32 result = alloc(4), image = alloc(16);
	put_words(image, { 4, 4, 16, 0 });
	value("texture without pixels", engine(E_TextureNew, { 0, Px_RGB32, image, result }));
	value("texture detach", engine(E_TextureDetach, { 0 }));

	for (uint32 op = 0; op < 8; op++) {
		snprintf(what, sizeof(what), "texture operation %u", op);
		scene(what, [op](uint32 dc) {
			const uint32 t = new_texture(16, 16, Px_ARGB32);
			set_int(dc, T_Blend, 1);
			set_texture(dc, t, op, true);
			std::vector<V> v = quad(4, 4, 124, 92, 0.5f, 0xff4080c0, 2);
			for (size_t i = 0; i < v.size(); i++) {
				v[i].kr = 0.5f + 0.1f * i; v[i].kg = 1.0f - 0.1f * i; v[i].kb = 0.75f;
				v[i].sr = 0.05f * i; v[i].sg = 0.25f; v[i].sb = 0.3f - 0.05f * i;
			}
			draw_verts(dc, Mode_Tri, v, true);
		});
	}
	scene("a texture deleted while it is set", [](uint32 dc) {
		const uint32 t = new_texture(8, 8, Px_RGB32);
		set_texture(dc, t);
		draw_verts(dc, Mode_Tri, quad(4, 4, 60, 60, 0.5f, 0xffffffff), true);
		engine(E_TextureDelete, { t });
		draw_verts(dc, Mode_Tri, quad(66, 4, 122, 60, 0.5f, 0xff80ff80), true);
		set_ptr(dc, T_ATI_Texture, new_texture(8, 8, Px_RGB16));
		draw_verts(dc, Mode_Tri, quad(4, 64, 122, 92, 0.5f, 0xffffffff), true);
	});
	scene("a texture given a new picture", [](uint32 dc) {
		const uint32 t = new_texture(8, 8, Px_RGB32);
		const uint32 functions = draw(dc, D_GetPtr, { T_ATI_Functions });
		set_texture(dc, t);
		draw_verts(dc, Mode_Tri, quad(4, 4, 60, 60, 0.5f, 0xffffffff), true);
		value("ATI texture update, same size", call(ReadMacInt32(functions + 8), { 0, Px_ARGB16_4444, put_image(8, 8, Px_ARGB16_4444), t }));
		draw_verts(dc, Mode_Tri, quad(66, 4, 122, 60, 0.5f, 0xffffffff), true);
		value("ATI texture update, another size", call(ReadMacInt32(functions + 8), { 64, Px_I8, put_image(32, 4, Px_I8), t }));
		draw_verts(dc, Mode_Tri, quad(4, 64, 122, 92, 0.5f, 0xffffffff), true);
		value("ATI texture update, unknown texture", call(ReadMacInt32(functions + 8), { 0, Px_I8, put_image(32, 4, Px_I8), 0x999 }));
		value("ATI texture update, unknown pixel type", call(ReadMacInt32(functions + 8), { 0, 8, put_image(32, 4, Px_I8), t }));
	});
}

static void test_blending()
{
	char what[64];
	for (uint32 blend = 0; blend < 2; blend++) {
		snprintf(what, sizeof(what), "blend %u", blend);
		scene(what, [blend](uint32 dc) {
			draw_verts(dc, Mode_Tri, quad(8, 8, 100, 70, 0.5f, 0xffe02000));
			set_int(dc, T_Blend, blend);
			set_int(dc, T_ZFunction, 7);
			std::vector<V> v = quad(30, 20, 124, 92, 0.5f, 0x8020e040);
			v[0].a = v[3].a = 0.0f; v[2].a = v[4].a = 1.0f;
			draw_verts(dc, Mode_Tri, v);
			set_texture(dc, new_texture(8, 8, Px_ARGB16_4444));
			draw_verts(dc, Mode_Tri, quad(4, 50, 70, 94, 0.5f, 0xffffffff), true);
		});
	}
	static const uint32 factors[12] = { 0, 1, 0x300, 0x301, 0x302, 0x303, 0x304, 0x305, 0x306, 0x307, 0x308, 0x999 };
	for (int s = 0; s < 12; s++) {
		snprintf(what, sizeof(what), "OpenGL blend, source %#x, 12 destinations", factors[s]);
		scene(what, [s](uint32 dc) {
			set_float(dc, T_ColorBG_a, 0.5);
			draw(dc, D_ClearDrawBuffer, { 0 });
			draw_verts(dc, Mode_Tri, quad(0, 0, 128, 48, 0.5f, 0xc0e02060));
			set_int(dc, T_Blend, 2);
			set_int(dc, T_ZFunction, 7);
			set_int(dc, T_GL_BlendSrc, factors[s]);
			for (int d = 0; d < 12; d++) {
				set_int(dc, T_GL_BlendDst, factors[d]);
				std::vector<V> v = quad(d * 10 + 2, 8, d * 10 + 10, 88, 0.5f, 0x9040c0f0);
				v[2].a = v[4].a = v[5].a = 0.25f;
				draw_verts(dc, Mode_Tri, v);
			}
		});
	}
	for (uint32 func = 0; func < 8; func++) {
		snprintf(what, sizeof(what), "alpha test %u", func);
		scene(what, [func](uint32 dc) {
			set_int(dc, T_AlphaTestFunc, func);
			set_float(dc, T_AlphaTestRef, 0.5);
			set_int(dc, T_Blend, 1);
			set_texture(dc, new_texture(16, 16, Px_ARGB32), 0, true);
			draw_verts(dc, Mode_Tri, quad(4, 4, 124, 92, 0.5f, 0xffffffff), true);
			std::vector<V> v = quad(20, 20, 60, 60, 0.4f, 0xff00ffff);
			v[0].a = v[3].a = v[5].a = 0.0f;
			v[1].a = 0.5f;
			draw_verts(dc, Mode_Tri, v);
		});
	}
	for (uint32 off = 1; off < 8; off++) {
		snprintf(what, sizeof(what), "colours not written: %u", off);
		scene(what, [off](uint32 dc) {
			draw_verts(dc, Mode_Tri, quad(8, 8, 100, 70, 0.5f, 0xff206080));
			for (uint32 k = 0; k < 3; k++)
				set_int(dc, T_ATI_WriteRed + k, !((off >> k) & 1));
			draw_verts(dc, Mode_Tri, quad(30, 20, 124, 92, 0.4f, 0xffe0a0c0));
			for (uint32 k = 0; k < 3; k++)
				set_int(dc, T_ATI_WriteRed + k, 1);
			draw_verts(dc, Mode_Tri, quad(100, 4, 124, 30, 0.3f, 0xffffffff));
		});
	}
}

static void test_bitmaps()
{
	scene("bitmaps", [](uint32 dc) {
		draw_verts(dc, Mode_Tri, quad(0, 0, 128, 96, 0.5f, 0xff404040));
		const uint32 at = alloc(64);
		static const uint32 types[4] = { Px_ARGB32, Px_Alpha1, Px_ARGB16, Px_RGB16 };
		for (int i = 0; i < 4; i++) {
			put_float(at + 0, 4.5f + 30 * i);
			put_float(at + 4, 6.75f);
			draw(dc, D_DrawBitmap, { at, new_texture(24, 20, types[i], 0, true) });
			put_float(at + 4, 40);
			draw(dc, D_DrawBitmap, { at, new_texture(24, 20, types[i], 64, true) });
		}
		// Over the edges
		put_float(at + 0, -10); put_float(at + 4, 80);
		const uint32 b = new_texture(32, 32, Px_ARGB16_4444, 0, true);
		draw(dc, D_DrawBitmap, { at, b });
		put_float(at + 0, 110); put_float(at + 4, -12.5f);
		draw(dc, D_DrawBitmap, { at, b });
		draw(dc, D_DrawBitmap, { at, 0x999 });			// No such bitmap
		engine(E_BitmapDelete, { b });
		const uint32 indexed = new_texture(16, 16, Px_CL8, 0, true);
		engine(E_BitmapBindColorTable, { indexed, new_color_table(256, true) });
		put_float(at + 0, 60); put_float(at + 4, 70);
		draw(dc, D_DrawBitmap, { at, indexed });
	});
}

// A frame that shows where a context's pixels land: two crossed triangles
static void frame_of(uint32 dc, int w, int h)
{
	set_float(dc, T_ColorBG_g, 0.375);
	frame_start(dc);
	draw_verts(dc, Mode_Tri, { vert(0, 0, 0.5f, 0xffff0000), vert(w, 0, 0.5f, 0xff00ff00), vert(w / 2.0f, h, 0.5f, 0xff0000ff),
		vert(0, h, 0.6f, 0xffffffff), vert(w, h, 0.6f, 0xff000000), vert(w / 2.0f, 0, 0.6f, 0xff808080) });
	frame_end(dc);
}

static void test_targets()
{
	static const int rects[5][4] = { {16, 16, 144, 112}, {-40, 30, 90, 140}, {250, -20, 400, 100}, {100, 200, 260, 300}, {-20, -20, 340, 260} };
	char what[64];
	for (int mode = 0; mode < 2; mode++)
		for (int i = 0; i < 5; i++) {
			snprintf(what, sizeof(what), "screen of %d bits, rectangle %d", mode ? 16 : 32, i);
			begin_scene();
			cur_mode = mode;
			const uint32 dc = new_context(rects[i][0], rects[i][1], rects[i][2], rects[i][3]);
			frame_of(dc, rects[i][2] - rects[i][0], rects[i][3] - rects[i][1]);
			screen(what);
			delete_context(dc);
			cur_mode = 0;
		}

	for (int i = 0; i < 4; i++) {
		// The region is in the screen's coordinates; the context is at (20,10)
		static const char *const names[4] = { "a rectangle", "steps", "steps that reach outside", "an empty handle" };
		snprintf(what, sizeof(what), "clipped to %s", names[i]);
		begin_scene();
		const uint32 region = i == 0 ? rect_region(30, 40, 70, 300) : i == 1 ? step_region(20, 10) : i == 2 ? step_region(-5, -15) : 0;
		const uint32 dc = new_context(20, 10, 120, 90, 0, clip_of(region));
		frame_of(dc, 100, 80);
		// A second frame on top of it, in front of one triangle and behind the other
		draw(dc, D_RenderStart, { 0, dc });
		draw_verts(dc, Mode_Tri, quad(10, 10, 90, 70, 0.55f, 0xffffff00));
		frame_end(dc);
		screen(what);
		delete_context(dc);
	}

	static const uint32 types[4] = { Px_RGB16, Px_ARGB16, Px_RGB32, Px_ARGB32 };
	for (int i = 0; i < 4; i++) {
		begin_scene();
		uint32 base;
		int row_bytes;
		const uint32 device = memory_device(80, 60, types[i], &base, &row_bytes);
		const uint32 dc = new_context(10, 5, 100, 50, 0, i == 3 ? clip_of(step_region(0, 0)) : 0, device);
		frame_of(dc, 90, 45);
		snprintf(what, sizeof(what), "memory of pixel type %u", types[i]);
		memory(what, base, row_bytes * 60);
		screen("  and the screen stays as it was");
		delete_context(dc);
	}
}

static void test_frames()
{
	begin_scene();
	const uint32 dc = new_context(16, 16, 144, 112, 4);
	set_int(dc, T_DontSwap, 1);
	frame_start(dc);
	draw_verts(dc, Mode_Tri, quad(8, 8, 80, 60, 0.5f, 0xffc00000));
	frame_end(dc);
	screen("a frame that is not swapped");
	value("swap buffers", draw(dc, D_SwapBuffers));
	screen("the same after SwapBuffers");
	set_int(dc, T_DontSwap, 0);
	// A frame that starts from the last one
	draw(dc, D_RenderStart, { 0, dc });
	draw_verts(dc, Mode_Tri, quad(40, 30, 124, 92, 0.6f, 0xff0000c0));
	draw_verts(dc, Mode_Tri, quad(60, 4, 70, 94, 0.4f, 0xff00c000));
	frame_end(dc);
	screen("a frame on top of the last");
	frame_start(dc);
	draw_verts(dc, Mode_Tri, quad(0, 0, 128, 96, 0.5f, 0xffffffff));
	value("render abort", draw(dc, D_RenderAbort));
	screen("an aborted frame");
	delete_context(dc);
	value("delete of a context that is none", engine(E_DrawPrivateDelete, { 0x999 }));

	// Two contexts at once
	begin_scene();
	const uint32 a = new_context(0, 0, 100, 100), b = new_context(60, 60, 200, 180);
	const uint32 t = new_texture(8, 8, Px_RGB32);
	set_texture(a, t);
	set_texture(b, t, 1, true);
	frame_start(a); frame_start(b);
	draw_verts(a, Mode_Tri, quad(10, 10, 90, 90, 0.5f, 0xffffffff, 2), true);
	draw_verts(b, Mode_Tri, quad(10, 10, 130, 110, 0.5f, 0xffffffff, 3), true);
	frame_end(b); frame_end(a);
	screen("two contexts");
	delete_context(a);
	delete_context(b);
}

// --- Timing ---

static double seconds_for(uint32 dc, const std::vector<V> &verts, bool textured, int frames)
{
	const uint32 addr = put_verts(verts, textured);
	const std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
	for (int i = 0; i < frames; i++) {
		frame_start(dc);
		draw(dc, textured ? D_DrawVTexture : D_DrawVGouraud, { (uint32)verts.size(), Mode_Tri, addr });
		frame_end(dc);
	}
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

// Reading 256 by 256 textures of two pixel types out of guest memory
static double seconds_for_textures(int count)
{
	const uint32 mark = next_free, result = alloc(4);
	const uint32 images[2] = { put_image(256, 256, Px_ARGB32), put_image(256, 256, Px_RGB16) };
	const std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
	for (int i = 0; i < count; i++) {
		engine(E_TextureNew, { 0, i & 1 ? (uint32)Px_RGB16 : (uint32)Px_ARGB32, images[i & 1], result });
		engine(E_TextureDelete, { ReadMacInt32(result) });
	}
	const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	next_free = mark;
	return t;
}

// Best of 'runs' for each of three loads: triangles that cover a pixel or
// two (the cost of a call), plain ones, and large textured blended ones;
// and for new textures
static int bench(int runs)
{
	begin_scene();
	const uint32 dc = new_context(0, 0, 320, 240);
	seed = 7;
	std::vector<V> tiny, plain, textured;
	for (int i = 0; i < 20000; i++) {
		const float x = rnd() * 318, y = rnd() * 238;
		tiny.push_back(vert(x, y, rnd(), rnd_color()));
		tiny.push_back(vert(x + 1.5f, y, rnd(), rnd_color()));
		tiny.push_back(vert(x, y + 1.5f, rnd(), rnd_color()));
	}
	for (int i = 0; i < 3 * 500; i++)
		plain.push_back(vert(rnd() * 320, rnd() * 240, rnd(), rnd_color() | 0xff000000));
	for (int i = 0; i < 3 * 300; i++)
		textured.push_back(vert(rnd() * 320, rnd() * 240, rnd(), rnd_color(), rnd() * 4, rnd() * 4));
	double best[4] = { 1e9, 1e9, 1e9, 1e9 };
	for (int r = 0; r < runs; r++) {
		set_texture(dc, 0);
		set_int(dc, T_Blend, 0);
		best[0] = fmin(best[0], seconds_for(dc, tiny, false, 20));
		best[1] = fmin(best[1], seconds_for(dc, plain, false, 4));
		set_texture(dc, new_texture(64, 64, Px_ARGB32), 1, true);
		set_int(dc, T_Blend, 1);
		best[2] = fmin(best[2], seconds_for(dc, textured, true, 4));
		best[3] = fmin(best[3], seconds_for_textures(40));
	}
	printf("tiny triangles      %7.1f ns each\n", best[0] * 1e9 / (20 * 20000));
	printf("plain triangles     %7.2f ms a frame of 500\n", best[1] * 1e3 / 4);
	printf("textured triangles  %7.2f ms a frame of 300\n", best[2] * 1e3 / 4);
	printf("new textures        %7.1f us each, 256 by 256\n", best[3] * 1e6 / 40);
	return 0;
}

int main(int argc, char **argv)
{
	guest_memory = (uint8 *)calloc(MEMORY_SIZE, 1);
	next_free = guest_base + 0x1000;
	screen_base = alloc(SW * SH * 4);
	VModes[0].viRowBytes = SW * 4; VModes[0].viXsize = SW; VModes[0].viYsize = SH; VModes[0].viAppleMode = APPLE_32_BIT;
	VModes[1].viRowBytes = SW * 2; VModes[1].viXsize = SW; VModes[1].viYsize = SH; VModes[1].viAppleMode = APPLE_16_BIT;

#ifdef USE_SDL3
	SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
	if (!SDL_Init(SDL_INIT_VIDEO))
		fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
#endif
	RaveInit();
	quiet = argc > 1 && !strcmp(argv[1], "bench");
	test_registration();
	if (quiet)
		return bench(argc > 2 ? atoi(argv[2]) : 7);
	if (argc > 2 && !strcmp(argv[1], "--pictures"))
		pictures_dir = argv[2];

	test_gestalt();
	test_devices();
	test_state();
	test_gouraud();
	test_primitives();
	test_depth();
	test_textures();
	test_blending();
	test_bitmaps();
	test_targets();
	test_frames();
	fprintf(stderr, "%d results\n", lines);
	return 0;
}
