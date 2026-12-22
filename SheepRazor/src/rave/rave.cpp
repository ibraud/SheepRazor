/*
 *  rave.cpp - A RAVE (QuickDraw 3D Accelerator) drawing engine provided by
 *             the emulator
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

/*
 *  RAVE is the interface classic Mac OS applications (and Apple's OpenGL,
 *  through its ATI renderer) use to reach 3D hardware. An engine receives
 *  triangles that are already transformed and lit, in screen coordinates.
 *
 *  This file is the guest side of an engine: registration, the state
 *  variables, textures, and reading vertices out of guest memory. It
 *  draws through a rave::Renderer (rave_renderer.h): the host's GPU where
 *  SDL can drive one, and otherwise the rasteriser in rave_soft.cpp.
 *  Either way the picture ends up in the guest frame buffer.
 *
 *  The engine answers as an ATI engine. Graphing Calculator and
 *  OpenGLRendererATI both look for vendor 1 and nothing else.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "thunks.h"
#include "video.h"
#include "prefs.h"
#include "rave.h"
#include "rave_renderer.h"
#include "rave_formats.h"
#include "rave_pixels.h"

#include <math.h>
#include <stdarg.h>
#include <map>
#include <string>
#include <vector>

namespace {

// --- The interface, as the guest sees it ---

enum {	// Errors
	kNoErr = 0, kError = 1, kOutOfMemory = 2, kNotSupported = 3,
	kParamErr = 5, kGestaltUnknown = 6, kDisplayModeUnsupported = 7
};

enum {	// Methods of an engine, by the number the guest asks for them with
	E_DrawPrivateNew, E_DrawPrivateDelete, E_CheckDevice, E_Gestalt,
	E_TextureNew, E_TextureDetach, E_TextureDelete,
	E_BitmapNew, E_BitmapDetach, E_BitmapDelete,
	E_ColorTableNew, E_ColorTableDelete, E_TextureBindColorTable, E_BitmapBindColorTable,
	E_AccessTexture, E_AccessTextureEnd, E_AccessBitmap, E_AccessBitmapEnd,
	E_COUNT
};

enum {	// Methods of a draw context, by their number for QARegisterDrawMethod
	D_SetFloat, D_SetInt, D_SetPtr, D_GetFloat, D_GetInt, D_GetPtr,
	D_DrawPoint, D_DrawLine, D_DrawTriGouraud, D_DrawTriTexture,
	D_DrawVGouraud, D_DrawVTexture, D_DrawBitmap,
	D_RenderStart, D_RenderEnd, D_RenderAbort, D_Flush, D_Sync,
	D_SubmitVerticesGouraud, D_SubmitVerticesTexture,
	D_DrawTriMeshGouraud, D_DrawTriMeshTexture,
	D_SetNoticeMethod, D_GetNoticeMethod,
	D_SubmitMultiTextureParams,
	D_AccessDrawBuffer, D_AccessDrawBufferEnd, D_AccessZBuffer, D_AccessZBufferEnd,
	D_ClearDrawBuffer, D_ClearZBuffer,
	D_TextureFromContext, D_BitmapFromContext, D_Busy, D_SwapBuffers,
	D_COUNT
};

// Our numbering of the entry stubs
enum {
	M_ENGINE = 0,					// + E_xxx
	M_DRAW = E_COUNT,				// + D_xxx
	M_GET_METHOD = M_DRAW + D_COUNT,
	M_PLUGIN_INIT,
	M_COUNT,						// The plug-in has a TVECT for each of the above
	M_ATI = M_COUNT					// + ATI_xxx: one TVECT for every application
};
static_assert(M_COUNT <= RAVE_PLUGIN_METHOD_COUNT, "the plug-in's data has no room for that many methods");

enum {	// State variables
	T_ZFunction = 0, T_ColorBG_a = 1, T_ColorBG_r = 2, T_ColorBG_g = 3, T_ColorBG_b = 4,
	T_Width = 5, T_ZMinOffset = 6, T_ZMinScale = 7,
	T_Antialias = 8, T_Blend = 9, T_PerspectiveZ = 10, T_TextureFilter = 11, T_TextureOp = 12,
	T_Texture = 13, T_ZBufferMask = 28, T_AlphaTestFunc = 31, T_DontSwap = 32, T_AlphaTestRef = 46,
	T_COUNT = 64					// Standard tags are below this
};

enum {	// Tags above T_COUNT that we act on
	T_GL_BlendSrc = 109, T_GL_BlendDst = 110,	// OpenGL's blend factors, for Blend_OpenGL

	// ATI's extensions, by what Deus Ex does with them
	T_ATI_Version = 1011,			// The driver's version; see ATI_VERSION
	T_ATI_Texture = 1018,			// Like T_Texture; used after a texture got a new picture
	T_ATI_Functions = 1021,			// (Ptr) A table of more functions; see ati_function()
	T_ATI_ZWrite = 1022,			// 0 for no Z writes, as T_ZBufferMask
	T_ATI_WriteRed = 1035, T_ATI_WriteGreen = 1036, T_ATI_WriteBlue = 1037	// 0 for no writes of that colour
};

// What T_ATI_Version answers. Deus Ex offers RAVE only from 0x304 (a Rage
// Pro); above that it turns on ATI's multitexturing, which we do not have,
// and from 0x500 it takes the engine for a Rage 128. OpenGLRendererATI
// reads it too, but not from an engine whose ID is 5 or more.
const uint32 ATI_VERSION = 0x304;

// Entries in the table T_ATI_Functions points to. Deus Ex calls the first
// three; OpenGLRendererATI reads as far as the 19th.
const int ATI_FUNCTION_COUNT = 20;
enum { ATI_ClearDrawBuffer, ATI_ClearZBuffer, ATI_TextureUpdate };

enum { Mode_Point = 0, Mode_Line, Mode_Polyline, Mode_Tri, Mode_Strip, Mode_Fan };

enum {	// Context flags
	Ctx_NoZBuffer = 1 << 0, Ctx_DoubleBuffer = 1 << 2
};

enum {	// Texture and bitmap flags
	Tex_FlipOrigin = 1 << 6			// The image is bottom up in memory
};

enum {	// What the engine says it can do
	Opt_DeepZ = 1 << 0, Opt_Texture = 1 << 1, Opt_TextureHQ = 1 << 2, Opt_TextureColor = 1 << 3,
	Opt_Blend = 1 << 4, Opt_BlendAlpha = 1 << 5, Opt_PerspectiveZ = 1 << 8,
	Opt_CL4 = 1 << 13, Opt_CL8 = 1 << 14, Opt_NoDither = 1 << 16,
	Opt_ZBufferMask = 1 << 22, Opt_AlphaTest = 1 << 23,
	Opt_ClearDrawBuffer = 1 << 28, Opt_ClearZBuffer = 1 << 29,
	Fast_Line = 1 << 0, Fast_Gouraud = 1 << 1, Fast_Texture = 1 << 2, Fast_TextureHQ = 1 << 3, Fast_Blend = 1 << 4
};

const uint32 VENDOR_ATI = 1;
const uint32 ENGINE_ID = 5;			// The highest that OpenGLRendererATI accepts
const uint32 ENGINE_REVISION = 1;
const char ENGINE_NAME[] = "SheepRazor RAVE";

// --- Logging (RAVE_LOG=file in the environment) ---

FILE *log_file = NULL;
bool log_checked = false;

void rlog(const char *fmt, ...)
{
	if (!log_checked) {
		log_checked = true;
		const char *path = getenv("RAVE_LOG");
		if (path)
			log_file = fopen(path, "a");
	}
	if (!log_file)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(log_file, fmt, ap);
	va_end(ap);
	fputc('\n', log_file);
	fflush(log_file);
}

// --- Guest memory ---

inline float mac_float(uint32 addr)
{
	union { uint32 i; float f; } u;
	u.i = ReadMacInt32(addr);
	return u.f;
}

// --- Textures and bitmaps ---

struct Texture : rave::Picture {
	std::vector<uint8> index;		// For colour-table types, until a table is bound
	int index_bits;
};

struct ColorTable {
	std::vector<uint32> argb;
	int transparent;				// Index that is transparent, or -1
};

std::map<uint32, Texture *> textures;		// Also bitmaps
std::map<uint32, ColorTable *> color_tables;
uint32 next_handle = 0x52410001;	// What the guest gets as texture, bitmap, table and context pointers

Texture *find_texture(uint32 h)
{
	std::map<uint32, Texture *>::iterator i = textures.find(h);
	return i == textures.end() ? NULL : i->second;
}

// Read one image of the given type out of guest memory, the last row first
// if flip is set
Texture *read_image(uint32 pixel_type, uint32 image, bool flip)
{
	const int w = (int32)ReadMacInt32(image + 0), h = (int32)ReadMacInt32(image + 4);
	const int row_bytes = (int32)ReadMacInt32(image + 8);
	const uint32 pixmap = ReadMacInt32(image + 12);
	const rave::PixelFormat *format = rave::pixel_format(pixel_type);
	if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || pixmap == 0 || !format)
		return NULL;

	Texture *t = new Texture;
	t->w = w; t->h = h; t->index_bits = format->index_bits; t->gpu = NULL;
	if (t->index_bits) {
		// Grey until a table is bound
		t->index.resize(w * h);
		t->argb.assign(w * h, 0xff808080);
	} else
		t->argb.resize(w * h);
	uint32 all = 0xffffffff;
	for (int y = 0; y < h; y++) {
		const uint8 *row = Mac2HostAddr(pixmap + (flip ? h - 1 - y : y) * row_bytes);
		if (t->index_bits)
			rave::read_index_row(row, w, t->index_bits, &t->index[y * w]);
		else
			all &= format->read_row(row, w, &t->argb[y * w]);
	}
	t->has_alpha = (all >> 24) != 255;
	return t;
}

using rave::pixel_type_mask;

// --- Draw contexts ---

typedef rave::Vertex Vertex;

struct Context {
	uint32 guest;					// The guest's TQADrawContext
	uint32 flags;

	// Where the picture goes: a rectangle of the screen, or memory of the guest's
	bool to_screen;
	int left, top, w, h;			// Rectangle within the target
	uint32 mem_base;				// Memory target only
	int mem_row_bytes, mem_w, mem_h;
	uint32 mem_pixel_type;
	std::vector<uint8> clip;		// One byte per pixel, empty for no clipping

	std::vector<uint32> color;		// The picture, 0xAARRGGBB
	rave::Renderer *renderer;		// What draws it

	// State variables
	uint32 ints[T_COUNT];
	float floats[T_COUNT];
	std::map<uint32, uint32> other_ints;	// Engine-specific and unknown tags, kept so they read back
	std::map<uint32, float> other_floats;
	std::map<uint32, uint32> other_ptrs;
	Texture *texture;
	uint8 gl_src, gl_dst;			// T_GL_BlendSrc and T_GL_BlendDst as rave_gpu::BF_xxx
	uint8 mask_off;					// Colours not written, as rave_gpu::State::color_mask_off

	std::vector<Vertex> submitted;	// For the triangle meshes
	bool submitted_textured;

	uint32 notice_proc[8], notice_refcon[8];

	// Counts for the log
	uint32 frames, triangles;

	Context();
	~Context() { delete renderer; }
};

// A new context's state, as RAVE has it before anything is set
Context::Context()
	: renderer(NULL), texture(NULL), gl_src(rave_gpu::BF_ONE), gl_dst(rave_gpu::BF_ZERO), mask_off(0),
	  submitted_textured(false), frames(0), triangles(0)
{
	memset(ints, 0, sizeof(ints));
	for (int i = 0; i < T_COUNT; i++)
		floats[i] = 0.0f;
	ints[T_ZFunction] = rave_gpu::CMP_LT;
	ints[T_ZBufferMask] = 1;
	floats[T_ColorBG_a] = 1.0f;
	floats[T_Width] = 1.0f;
	floats[T_ZMinOffset] = 1.0f / 65536.0f;
	floats[T_ZMinScale] = 1.0f + 1.0f / 65536.0f;
	// Tags that read back as what they do before they are set
	other_ints[T_GL_BlendSrc] = 1;		// GL_ONE
	other_ints[T_GL_BlendDst] = 0;		// GL_ZERO
	other_ints[T_ATI_ZWrite] = 1;
	other_ints[T_ATI_WriteRed] = other_ints[T_ATI_WriteGreen] = other_ints[T_ATI_WriteBlue] = 1;
	memset(notice_proc, 0, sizeof(notice_proc));
	memset(notice_refcon, 0, sizeof(notice_refcon));
}

std::map<uint32, Context *> contexts;		// By drawPrivate value

Context *find_context(uint32 draw_context)
{
	if (draw_context == 0)
		return NULL;
	std::map<uint32, Context *>::iterator i = contexts.find(ReadMacInt32(draw_context));
	return i == contexts.end() ? NULL : i->second;
}

// --- Drawing ---

// An OpenGL blend factor (GL_ZERO, GL_ONE, GL_SRC_COLOR...) as rave_gpu::BF_xxx
uint8 gl_blend_factor(uint32 f, uint8 otherwise)
{
	switch (f) {
	case 0: return rave_gpu::BF_ZERO;
	case 1: return rave_gpu::BF_ONE;
	case 0x300: return rave_gpu::BF_SRC_COLOR;
	case 0x301: return rave_gpu::BF_ONE_MINUS_SRC_COLOR;
	case 0x302: return rave_gpu::BF_SRC_ALPHA;
	case 0x303: return rave_gpu::BF_ONE_MINUS_SRC_ALPHA;
	case 0x304: return rave_gpu::BF_DST_ALPHA;
	case 0x305: return rave_gpu::BF_ONE_MINUS_DST_ALPHA;
	case 0x306: return rave_gpu::BF_DST_COLOR;
	case 0x307: return rave_gpu::BF_ONE_MINUS_DST_COLOR;
	case 0x308: return rave_gpu::BF_SRC_ALPHA_SATURATE;
	}
	return otherwise;
}

// The state a triangle is drawn in, from the context's variables
rave::State draw_state(const Context *c, bool textured)
{
	rave::State s;
	s.z_func = (c->flags & Ctx_NoZBuffer) ? (uint32)rave_gpu::CMP_NONE : c->ints[T_ZFunction];
	s.z_write = c->ints[T_ZBufferMask] != 0;
	s.persp_z = c->ints[T_PerspectiveZ] != 0;
	s.blend = c->ints[T_Blend];
	s.texture = textured ? static_cast<rave::Picture *>(c->texture) : NULL;
	s.filter = c->ints[T_TextureFilter] != 0;
	s.tex_op = c->ints[T_TextureOp];
	s.alpha_func = c->ints[T_AlphaTestFunc];
	s.alpha_ref = c->floats[T_AlphaTestRef];
	if (s.blend == rave_gpu::BLEND_OPENGL) {
		s.src_factor = c->gl_src;
		s.dst_factor = c->gl_dst;
	}
	s.color_mask_off = c->mask_off;
	return s;
}

void draw_triangle(Context *c, const Vertex &v0, const Vertex &v1, const Vertex &v2, bool textured)
{
	c->triangles++;
	const rave::State s = draw_state(c, textured);
	if (textured || s.persp_z) {
		c->renderer->Triangle(s, v0, v1, v2);
		return;
	}
	// The guest need not have set 1/w
	Vertex v[3] = { v0, v1, v2 };
	v[0].inv_w = v[1].inv_w = v[2].inv_w = 1.0f;
	c->renderer->Triangle(s, v[0], v[1], v[2]);
}

void draw_line(Context *c, const Vertex &v0, const Vertex &v1, bool textured)
{
	// As a thin rectangle
	const float width = c->floats[T_Width] > 1.0f ? c->floats[T_Width] : 1.0f;
	float dx = v1.x - v0.x, dy = v1.y - v0.y;
	const float len = sqrtf(dx * dx + dy * dy);
	if (len == 0.0f)
		return;
	const float nx = -dy / len * width * 0.5f, ny = dx / len * width * 0.5f;
	Vertex a = v0, b = v0, d = v1, e = v1;
	a.x += nx; a.y += ny; b.x -= nx; b.y -= ny;
	d.x += nx; d.y += ny; e.x -= nx; e.y -= ny;
	draw_triangle(c, a, b, d, textured);
	draw_triangle(c, b, e, d, textured);
}

void draw_point(Context *c, const Vertex &v, bool textured)
{
	const float half = (c->floats[T_Width] > 1.0f ? c->floats[T_Width] : 1.0f) * 0.5f;
	Vertex a = v, b = v, d = v, e = v;
	a.x -= half; a.y -= half; b.x += half; b.y -= half;
	d.x -= half; d.y += half; e.x += half; e.y += half;
	draw_triangle(c, a, b, d, textured);
	draw_triangle(c, b, e, d, textured);
}

void clear_color(Context *c)
{
	c->renderer->ClearColor(&c->floats[T_ColorBG_a]);	// a r g b are consecutive tags
}

// --- Where a picture goes ---

// Pixels of the guest's that a context's picture is written into
struct Frame {
	uint32 base;
	int row_bytes, w, h;
	bool is_16;						// 16 bits a pixel, else 32
};

// The screen as it is now; false if its depth is not one we draw into.
// This is all the engine reads of the video driver's state.
bool screen_frame(Frame &f)
{
	const VideoInfo &vi = VModes[cur_mode];
	if (vi.viAppleMode != APPLE_32_BIT && vi.viAppleMode != APPLE_16_BIT)
		return false;
	f.base = screen_base; f.row_bytes = vi.viRowBytes; f.w = vi.viXsize; f.h = vi.viYsize;
	f.is_16 = vi.viAppleMode == APPLE_16_BIT;
	return true;
}

bool context_frame(const Context *c, Frame &f)
{
	if (c->to_screen)
		return screen_frame(f);
	f.base = c->mem_base; f.row_bytes = c->mem_row_bytes; f.w = c->mem_w; f.h = c->mem_h;
	const rave::PixelFormat *format = rave::pixel_format(c->mem_pixel_type);
	f.is_16 = format && format->target_bytes == 2;
	return true;
}

// Put the picture where the guest wants it
void present(Context *c)
{
	Frame f;
	if (!c->renderer->Finish() || !context_frame(c, f))
		return;
	const uint64 stats_write = VideoStatsNow();
	VideoFrameWriteBegin();			// The redraw thread compares again at full rate
	rave_present_rows(Mac2HostAddr, f.base, f.row_bytes, f.w, f.h, c->left, c->top, c->w, c->h,
		&c->color[0], c->clip.empty() ? nullptr : &c->clip[0], f.is_16);
	VideoFrameWriteEnd(stats_write);
}

// --- Vertices out of guest memory ---

const uint32 GOURAUD_SIZE = 32, TEXTURE_SIZE = 64;

void read_vertex(uint32 addr, bool textured, Vertex &v)
{
	const uint32 *p = (const uint32 *)Mac2HostAddr(addr);
	union { uint32 i; float f; } u;
	float f[16];
	const int n = textured ? 16 : 8;
	for (int i = 0; i < n; i++) {
		u.i = ntohl(p[i]);
		f[i] = u.f;
	}
	v.x = f[0]; v.y = f[1]; v.z = f[2]; v.inv_w = f[3];
	v.r = f[4]; v.g = f[5]; v.b = f[6]; v.a = f[7];
	if (textured) {
		v.u = f[8]; v.v = f[9];
		v.kr = f[10]; v.kg = f[11]; v.kb = f[12];
		v.sr = f[13]; v.sg = f[14]; v.sb = f[15];
	} else {
		v.u = v.v = 0; v.kr = v.kg = v.kb = 1; v.sr = v.sg = v.sb = 0;
	}
}

void draw_vertices(Context *c, uint32 n, uint32 mode, uint32 verts, bool textured)
{
	if (n == 0 || n > 0x100000 || verts == 0)
		return;
	const uint32 size = textured ? TEXTURE_SIZE : GOURAUD_SIZE;
	std::vector<Vertex> v(n);
	for (uint32 i = 0; i < n; i++)
		read_vertex(verts + i * size, textured, v[i]);
	switch (mode) {
	case Mode_Point:
		for (uint32 i = 0; i < n; i++) draw_point(c, v[i], textured);
		break;
	case Mode_Line:
		for (uint32 i = 0; i + 1 < n; i += 2) draw_line(c, v[i], v[i + 1], textured);
		break;
	case Mode_Polyline:
		for (uint32 i = 0; i + 1 < n; i++) draw_line(c, v[i], v[i + 1], textured);
		break;
	case Mode_Tri:
		for (uint32 i = 0; i + 2 < n; i += 3) draw_triangle(c, v[i], v[i + 1], v[i + 2], textured);
		break;
	case Mode_Strip:
		for (uint32 i = 0; i + 2 < n; i++) draw_triangle(c, v[i], v[i + 1], v[i + 2], textured);
		break;
	case Mode_Fan:
		for (uint32 i = 1; i + 1 < n; i++) draw_triangle(c, v[0], v[i], v[i + 1], textured);
		break;
	}
}

// --- A QuickDraw region as a mask over the context's rectangle ---

void region_to_clip(Context *c, uint32 rgn_handle)
{
	c->clip.clear();
	if (rgn_handle == 0)
		return;
	const uint32 rgn = ReadMacInt32(rgn_handle);
	if (rgn == 0)
		return;
	const uint32 size = ReadMacInt16(rgn);
	const int top = (int16)ReadMacInt16(rgn + 2), left = (int16)ReadMacInt16(rgn + 4);
	const int bottom = (int16)ReadMacInt16(rgn + 6), right = (int16)ReadMacInt16(rgn + 8);
	c->clip.assign(c->w * c->h, 0);

	if (size <= 10) {			// A rectangle
		for (int y = top; y < bottom; y++)
			for (int x = left; x < right; x++) {
				const int cx = x - c->left, cy = y - c->top;
				if (cx >= 0 && cy >= 0 && cx < c->w && cy < c->h)
					c->clip[cy * c->w + cx] = 1;
			}
		return;
	}

	// Rows of (y, x x ... 0x7fff): every x toggles the row from there on,
	// and a row holds until the next y
	std::vector<uint8> row(c->w, 0);
	uint32 p = rgn + 10;
	const uint32 end = rgn + size;
	int y = (int16)ReadMacInt16(p);
	while (p + 2 <= end && y != 0x7fff) {
		p += 2;
		for (;;) {
			if (p + 2 > end)
				return;
			const int x = (int16)ReadMacInt16(p);
			p += 2;
			if (x == 0x7fff)
				break;
			for (int cx = (x - c->left < 0 ? 0 : x - c->left); cx < c->w; cx++)
				row[cx] ^= 1;
		}
		const int next_y = p + 2 <= end ? (int16)ReadMacInt16(p) : 0x7fff;
		for (int yy = y; yy < (next_y == 0x7fff ? bottom : next_y); yy++) {
			const int cy = yy - c->top;
			if (cy >= 0 && cy < c->h)
				memcpy(&c->clip[cy * c->w], &row[0], c->w);
		}
		y = next_y;
	}
}

// --- Engine methods ---

uint32 stub_code[M_COUNT];			// Address of the entry stub of every method

uint32 method_tvect(uint32 toc, int method)
{
	return toc + RAVE_PLUGIN_METHODS + 8 * method;
}

uint32 engine_gestalt(uint32 selector, uint32 response)
{
	uint32 value;
	switch (selector) {
	case 0:
		value = Opt_DeepZ | Opt_Texture | Opt_TextureHQ | Opt_TextureColor | Opt_Blend | Opt_BlendAlpha | Opt_PerspectiveZ
			| Opt_CL4 | Opt_CL8 | Opt_NoDither | Opt_ZBufferMask | Opt_AlphaTest | Opt_ClearDrawBuffer | Opt_ClearZBuffer;
		break;
	case 1: value = Fast_Line | Fast_Gouraud | Fast_Texture | Fast_TextureHQ | Fast_Blend; break;
	case 2: value = VENDOR_ATI; break;
	case 3: value = ENGINE_ID; break;
	case 4: value = ENGINE_REVISION; break;
	case 5: value = strlen(ENGINE_NAME); break;
	case 6:
		Host2Mac_memcpy(response, ENGINE_NAME, strlen(ENGINE_NAME) + 1);
		return kNoErr;
	case 7: case 8: value = 64 << 20; break;
	case 9: case 10: value = pixel_type_mask(true); break;
	case 11: case 12: case 13: case 14: value = pixel_type_mask(false); break;
	case 15: value = 0; break;
	case 16: value = 0; break;
	default:
		rlog("gestalt %u: unknown", selector);
		return kGestaltUnknown;
	}
	WriteMacInt32(response, value);
	rlog("gestalt %u -> %#x", selector, value);
	return kNoErr;
}

uint32 engine_check_device(uint32 device)
{
	const uint32 type = ReadMacInt32(device);
	if (type == 1) {			// A screen
		Frame f;
		const bool ok = screen_frame(f);
		rlog("check device: screen, depth %s", ok ? "usable" : "not usable");
		return ok ? kNoErr : kDisplayModeUnsupported;
	}
	if (type == 0) {			// Memory
		const uint32 pixel_type = ReadMacInt32(device + 8);
		const rave::PixelFormat *format = rave::pixel_format(pixel_type);
		const bool ok = format && format->target_bytes != 0;
		rlog("check device: memory, pixel type %u", pixel_type);
		return ok ? kNoErr : kNotSupported;
	}
	return kNotSupported;
}

// Where a new context draws, from the guest's device and rectangle; false
// if the rectangle is none we can draw
bool read_target(Context *c, uint32 device, uint32 rect)
{
	c->to_screen = ReadMacInt32(device) == 1;
	c->left = (int32)ReadMacInt32(rect + 0);
	const int right = (int32)ReadMacInt32(rect + 4);
	c->top = (int32)ReadMacInt32(rect + 8);
	const int bottom = (int32)ReadMacInt32(rect + 12);
	c->w = right - c->left; c->h = bottom - c->top;
	if (c->w <= 0 || c->h <= 0 || c->w > 8192 || c->h > 8192)
		return false;
	if (!c->to_screen) {
		c->mem_row_bytes = (int32)ReadMacInt32(device + 4);
		c->mem_pixel_type = ReadMacInt32(device + 8);
		c->mem_w = (int32)ReadMacInt32(device + 12);
		c->mem_h = (int32)ReadMacInt32(device + 16);
		c->mem_base = ReadMacInt32(device + 20);
	}
	return true;
}

uint32 draw_private_new(uint32 toc, uint32 draw_context, uint32 device, uint32 rect, uint32 clip, uint32 flags)
{
	const uint32 err = engine_check_device(device);
	if (err)
		return err;

	Context *c = new Context;
	c->guest = draw_context;
	c->flags = flags;
	if (!read_target(c, device, rect)) {
		delete c;
		return kParamErr;
	}
	if (clip)
		region_to_clip(c, ReadMacInt32(clip + 4));

	c->color.assign(c->w * c->h, 0xff000000);
	std::string drawn_by;
	c->renderer = rave::NewRenderer(c->w, c->h, &c->color[0], c->clip.empty() ? NULL : &c->clip[0], &drawn_by);

	const uint32 handle = next_handle++;
	contexts[handle] = c;
	WriteMacInt32(draw_context + 0, handle);

	// Hand the manager the context's methods
	const uint32 reg = ReadMacInt32(toc + RAVE_PLUGIN_REGISTER_DRAW_METHOD);
	for (int i = 0; i < D_COUNT; i++)
		call_macos3(reg, draw_context, i, method_tvect(toc, M_DRAW + i));

	rlog("context %#x: %s, rectangle %d,%d %dx%d, flags %#x, clip %s, drawn by %s", handle, c->to_screen ? "screen" : "memory",
		c->left, c->top, c->w, c->h, flags, clip ? "region" : "none", drawn_by.c_str());
	return kNoErr;
}

void draw_private_delete(uint32 handle)
{
	std::map<uint32, Context *>::iterator i = contexts.find(handle);
	if (i == contexts.end())
		return;
	rlog("context %#x deleted after %u frames", handle, i->second->frames);
	delete i->second;
	contexts.erase(i);
}

// Whether an image is read last row first. A texture's v = 0 is the bottom
// of its picture: Deus Ex, for one, uploads its pictures top down and maps
// the top with v = 1. So a texture is stored bottom up, a row for each v,
// and a bitmap top down, as it is drawn. kQATexture_FlipOrigin and
// kQABitmap_FlipOrigin say the image in memory is bottom up already.
inline bool flip_rows(uint32 flags, bool bitmap)
{
	return ((flags & Tex_FlipOrigin) != 0) == bitmap;
}

uint32 texture_new(uint32 flags, uint32 pixel_type, uint32 images, uint32 result, bool bitmap)
{
	Texture *t = read_image(pixel_type, images, flip_rows(flags, bitmap));
	if (!t) {
		rlog("%s: pixel type %u refused", bitmap ? "bitmap" : "texture", pixel_type);
		return kNotSupported;
	}
	rave::PictureNew(*t);
	const uint32 handle = next_handle++;
	textures[handle] = t;
	WriteMacInt32(result, handle);
	rlog("%s %#x: %dx%d, pixel type %u, flags %#x", bitmap ? "bitmap" : "texture", handle, t->w, t->h, pixel_type, flags);
	return kNoErr;
}

// A texture gets a new picture (ATI's extension, which Deus Ex uses for
// pictures that change)
uint32 texture_update(uint32 flags, uint32 pixel_type, uint32 images, uint32 handle)
{
	Texture *t = find_texture(handle);
	if (!t)
		return kParamErr;
	Texture *n = read_image(pixel_type, images, flip_rows(flags, false));
	if (!n) {
		rlog("texture %#x: update with pixel type %u refused", handle, pixel_type);
		return kNotSupported;
	}
	const bool same_size = n->w == t->w && n->h == t->h;
	t->w = n->w; t->h = n->h;
	t->has_alpha = n->has_alpha;
	t->argb.swap(n->argb);
	t->index.swap(n->index);
	t->index_bits = n->index_bits;
	delete n;
	rave::PictureChanged(*t, same_size);
	static uint32 updates = 0;
	if (updates++ == 0)
		rlog("texture %#x: first update, %dx%d, pixel type %u, flags %#x", handle, t->w, t->h, pixel_type, flags);
	return kNoErr;
}

void texture_delete(uint32 handle)
{
	std::map<uint32, Texture *>::iterator i = textures.find(handle);
	if (i == textures.end())
		return;
	for (std::map<uint32, Context *>::iterator c = contexts.begin(); c != contexts.end(); ++c)
		if (c->second->texture == i->second)
			c->second->texture = NULL;
	rave::PictureDelete(*i->second);
	delete i->second;
	textures.erase(i);
}

uint32 color_table_new(uint32 type, uint32 pixel_data, uint32 transparent_flag, uint32 result)
{
	ColorTable *ct = new ColorTable;
	const int n = type == 0 ? 256 : 16;
	ct->argb.resize(n);
	for (int i = 0; i < n; i++)
		ct->argb[i] = 0xff000000 | (ReadMacInt32(pixel_data + 4 * i) & 0xffffff);
	ct->transparent = transparent_flag ? 0 : -1;
	if (ct->transparent >= 0)
		ct->argb[0] &= 0x00ffffff;
	const uint32 handle = next_handle++;
	color_tables[handle] = ct;
	WriteMacInt32(result, handle);
	return kNoErr;
}

uint32 bind_color_table(uint32 texture, uint32 table)
{
	Texture *t = find_texture(texture);
	std::map<uint32, ColorTable *>::iterator i = color_tables.find(table);
	if (!t || i == color_tables.end() || t->index.empty())
		return kParamErr;
	const ColorTable *ct = i->second;
	t->has_alpha = ct->transparent >= 0;
	for (size_t k = 0; k < t->index.size(); k++)
		t->argb[k] = t->index[k] < ct->argb.size() ? ct->argb[t->index[k]] : 0xff000000;
	rave::PictureChanged(*t, true);
	return kNoErr;
}

uint32 get_method(uint32 toc, uint32 tag, uint32 result)
{
	if (tag >= E_COUNT || tag >= E_AccessTexture) {
		rlog("engine method %u asked for: not provided", tag);
		return kNotSupported;
	}
	WriteMacInt32(result, method_tvect(toc, M_ENGINE + tag));
	return kNoErr;
}

uint32 plugin_init(uint32 toc)
{
	// Entry points for this application's copy of the plug-in. The second
	// word of each is what the methods are called with in r2, which is how
	// they find this copy again.
	for (int i = 0; i < M_COUNT; i++) {
		WriteMacInt32(method_tvect(toc, i), stub_code[i]);
		WriteMacInt32(method_tvect(toc, i) + 4, toc);
	}
	const uint32 reg = ReadMacInt32(toc + RAVE_PLUGIN_REGISTER_ENGINE);
	const uint32 err = call_macos1(reg, method_tvect(toc, M_GET_METHOD));
	rlog("plug-in loaded (data at %#x): QARegisterEngine returned %u", toc, err);
	return err ? (uint32)-1 : 0;
}

// --- Draw methods ---
//
// Each takes the context, the caller's r3 to r10 (a[0] is the draw context
// again) and f1, and returns the new r3.

void set_int(Context *c, uint32 tag, uint32 value)
{
	if (tag < T_COUNT) {
		c->ints[tag] = value;
		return;
	}
	if (c->other_ints.find(tag) == c->other_ints.end())
		rlog("context: engine-specific integer tag %u set to %#x", tag, value);
	c->other_ints[tag] = value;
	switch (tag) {
	case T_GL_BlendSrc: c->gl_src = gl_blend_factor(value, rave_gpu::BF_ONE); break;
	case T_GL_BlendDst: c->gl_dst = gl_blend_factor(value, rave_gpu::BF_ZERO); break;
	case T_ATI_ZWrite: c->ints[T_ZBufferMask] = value != 0; break;
	case T_ATI_WriteRed: case T_ATI_WriteGreen: case T_ATI_WriteBlue: {
		const uint8 bit = 1 << (tag - T_ATI_WriteRed);
		c->mask_off = value ? c->mask_off & ~bit : c->mask_off | bit;
		break;
	}
	}
}

uint32 ati_functions = 0;			// What T_ATI_Functions reads, made by RaveInit()

uint32 dm_set_float(Context *c, const uint32 *a, double *f1)
{
	if (a[1] < T_COUNT) c->floats[a[1]] = (float)*f1; else c->other_floats[a[1]] = (float)*f1;
	return 0;
}

uint32 dm_set_int(Context *c, const uint32 *a, double *)
{
	set_int(c, a[1], a[2]);
	return 0;
}

uint32 dm_set_ptr(Context *c, const uint32 *a, double *)
{
	if (a[1] == T_Texture || a[1] == T_ATI_Texture)
		c->texture = find_texture(a[2]);
	else if (c->other_ptrs.find(a[1]) == c->other_ptrs.end())
		rlog("context: pointer tag %u set to %#x", a[1], a[2]);
	c->other_ptrs[a[1]] = a[2];
	return 0;
}

uint32 dm_get_float(Context *c, const uint32 *a, double *f1)
{
	*f1 = a[1] < T_COUNT ? c->floats[a[1]] : c->other_floats[a[1]];
	return 0;
}

uint32 dm_get_int(Context *c, const uint32 *a, double *)
{
	if (a[1] == T_ATI_Version)
		return ATI_VERSION;
	return a[1] < T_COUNT ? c->ints[a[1]] : c->other_ints[a[1]];
}

uint32 dm_get_ptr(Context *c, const uint32 *a, double *)
{
	if (a[1] == T_ATI_Functions)
		return ati_functions;
	if (c->other_ptrs.find(a[1]) == c->other_ptrs.end())
		rlog("context: pointer tag %u read, never set", a[1]);
	return c->other_ptrs[a[1]];
}

uint32 dm_draw_point(Context *c, const uint32 *a, double *)
{
	Vertex v; read_vertex(a[1], false, v);
	draw_point(c, v, false);
	return 0;
}

uint32 dm_draw_line(Context *c, const uint32 *a, double *)
{
	Vertex v0, v1; read_vertex(a[1], false, v0); read_vertex(a[2], false, v1);
	draw_line(c, v0, v1, false);
	return 0;
}

// The methods that come in two kinds, for Gouraud and for texture vertices

template <bool textured>
uint32 dm_draw_tri(Context *c, const uint32 *a, double *)
{
	Vertex v0, v1, v2;
	read_vertex(a[1], textured, v0); read_vertex(a[2], textured, v1); read_vertex(a[3], textured, v2);
	draw_triangle(c, v0, v1, v2, textured);
	return 0;
}

template <bool textured>
uint32 dm_draw_vertices(Context *c, const uint32 *a, double *)
{
	draw_vertices(c, a[1], a[2], a[3], textured);
	return 0;
}

template <bool textured>
uint32 dm_submit_vertices(Context *c, const uint32 *a, double *)
{
	c->submitted_textured = textured;
	const uint32 n = a[1] > 0x100000 ? 0 : a[1];
	c->submitted.resize(n);
	for (uint32 i = 0; i < n; i++)
		read_vertex(a[2] + i * (textured ? TEXTURE_SIZE : GOURAUD_SIZE), textured, c->submitted[i]);
	return 0;
}

// Triangles of the submitted vertices, three indexes each. Gouraud
// vertices have nothing to draw a texture with.
template <bool as_textured>
uint32 dm_draw_tri_mesh(Context *c, const uint32 *a, double *)
{
	const bool textured = as_textured && c->submitted_textured;
	const uint32 n = c->submitted.size();
	for (uint32 i = 0; i < a[1] && i < 0x100000; i++) {
		const uint32 t = a[2] + 16 * i;
		const uint32 i0 = ReadMacInt32(t + 4), i1 = ReadMacInt32(t + 8), i2 = ReadMacInt32(t + 12);
		if (i0 < n && i1 < n && i2 < n)
			draw_triangle(c, c->submitted[i0], c->submitted[i1], c->submitted[i2], textured);
	}
	return 0;
}

uint32 dm_draw_bitmap(Context *c, const uint32 *a, double *)
{
	const Texture *t = find_texture(a[2]);
	if (!t)
		return 0;
	const int bx = (int)floorf(mac_float(a[1] + 0)), by = (int)floorf(mac_float(a[1] + 4));
	c->renderer->Bitmap(*t, bx, by);
	return 0;
}

uint32 dm_render_start(Context *c, const uint32 *a, double *)
{
	// a[2] is a context to start from; without one, start from the background
	if (a[2] == 0) {
		clear_color(c);
		c->renderer->ClearDepth();
	}
	c->triangles = 0;
	return 0;
}

uint32 dm_render_end(Context *c, const uint32 *, double *)
{
	if (!c->ints[T_DontSwap])
		present(c);
	c->frames++;
	if (c->frames <= 3 || c->frames % 300 == 0)
		rlog("frame %u: %u triangles", c->frames, c->triangles);
	if (c->notice_proc[0])
		call_macos2(c->notice_proc[0], c->guest, c->notice_refcon[0]);
	return kNoErr;
}

uint32 dm_swap_buffers(Context *c, const uint32 *, double *)
{
	present(c);
	return kNoErr;
}

uint32 dm_render_abort(Context *c, const uint32 *, double *)
{
	c->renderer->Discard();
	return kNoErr;
}

// Flush, Sync, Busy and SubmitMultiTextureParams: nothing is ever pending
uint32 dm_nothing(Context *, const uint32 *, double *)
{
	return kNoErr;
}

uint32 dm_set_notice_method(Context *c, const uint32 *a, double *)
{
	if (a[1] >= 8) return kParamErr;
	c->notice_proc[a[1]] = a[2]; c->notice_refcon[a[1]] = a[3];
	return kNoErr;
}

uint32 dm_get_notice_method(Context *c, const uint32 *a, double *)
{
	if (a[1] >= 8) return kParamErr;
	if (a[2]) WriteMacInt32(a[2], c->notice_proc[a[1]]);
	if (a[3]) WriteMacInt32(a[3], c->notice_refcon[a[1]]);
	return kNoErr;
}

uint32 dm_clear_draw_buffer(Context *c, const uint32 *, double *)
{
	clear_color(c);
	return kNoErr;
}

uint32 dm_clear_z_buffer(Context *c, const uint32 *, double *)
{
	c->renderer->ClearDepth();
	return kNoErr;
}

// The draw methods in RAVE's order (D_xxx), each with its name for the
// log. One without a routine is not provided.
struct DrawMethod {
	const char *name;
	uint32 (*call)(Context *c, const uint32 *a, double *f1);
};
const DrawMethod draw_methods[D_COUNT] = {
	{ "SetFloat", dm_set_float }, { "SetInt", dm_set_int }, { "SetPtr", dm_set_ptr },
	{ "GetFloat", dm_get_float }, { "GetInt", dm_get_int }, { "GetPtr", dm_get_ptr },
	{ "DrawPoint", dm_draw_point }, { "DrawLine", dm_draw_line },
	{ "DrawTriGouraud", dm_draw_tri<false> }, { "DrawTriTexture", dm_draw_tri<true> },
	{ "DrawVGouraud", dm_draw_vertices<false> }, { "DrawVTexture", dm_draw_vertices<true> },
	{ "DrawBitmap", dm_draw_bitmap },
	{ "RenderStart", dm_render_start }, { "RenderEnd", dm_render_end }, { "RenderAbort", dm_render_abort },
	{ "Flush", dm_nothing }, { "Sync", dm_nothing },
	{ "SubmitVerticesGouraud", dm_submit_vertices<false> }, { "SubmitVerticesTexture", dm_submit_vertices<true> },
	{ "DrawTriMeshGouraud", dm_draw_tri_mesh<false> }, { "DrawTriMeshTexture", dm_draw_tri_mesh<true> },
	{ "SetNoticeMethod", dm_set_notice_method }, { "GetNoticeMethod", dm_get_notice_method },
	{ "SubmitMultiTextureParams", dm_nothing },
	{ "AccessDrawBuffer", NULL }, { "AccessDrawBufferEnd", NULL }, { "AccessZBuffer", NULL }, { "AccessZBufferEnd", NULL },
	{ "ClearDrawBuffer", dm_clear_draw_buffer }, { "ClearZBuffer", dm_clear_z_buffer },
	{ "TextureFromContext", NULL }, { "BitmapFromContext", NULL },
	{ "Busy", dm_nothing }, { "SwapBuffers", dm_swap_buffers }
};
uint32 draw_calls[D_COUNT];

uint32 draw_method(uint32 method, const uint32 *a, double *f1)
{
	Context *c = find_context(a[0]);
	if (!c)
		return kParamErr;
	return draw_methods[method].call ? draw_methods[method].call(c, a, f1) : (uint32)kNotSupported;
}

// A function of ATI's table (T_ATI_Functions). The first two take a draw
// context and a rectangle, as QAClearDrawBuffer and QAClearZBuffer do; the
// third takes what QATextureNew does, but with the texture to change.
uint32 ati_function(int which, const uint32 *a, double *f1)
{
	static bool called[ATI_FUNCTION_COUNT];
	if (!called[which]) {
		called[which] = true;
		rlog("first call of ATI function %d (%#x, %#x, %#x, %#x)%s", which, a[0], a[1], a[2], a[3],
			which > ATI_TextureUpdate ? ": not provided" : "");
	}
	switch (which) {
	case ATI_ClearDrawBuffer: return draw_method(D_ClearDrawBuffer, a, f1);
	case ATI_ClearZBuffer: return draw_method(D_ClearZBuffer, a, f1);
	case ATI_TextureUpdate: return texture_update(a[0], a[1], a[2], a[3]);
	default: return kNotSupported;
	}
}

}	// namespace


/*
 *  Make the entry stubs
 */

void RaveInit(void)
{
	// Each stub: li r12,<method>; <native op that returns to the caller>
	for (int i = 0; i < M_COUNT; i++) {
		const uint32 code = SheepMem::ReserveProc(8);
		WriteMacInt32(code + 0, 0x39800000 | i);
		WriteMacInt32(code + 4, NativeOpcode(NATIVE_RAVE));
		stub_code[i] = code;
	}

	// ATI's table of functions: pointers to TVECTs, each with its own stub.
	// One table serves every application, as these need no copy of the plug-in.
	ati_functions = SheepMem::ReserveProc(4 * ATI_FUNCTION_COUNT);
	for (int i = 0; i < ATI_FUNCTION_COUNT; i++) {
		const uint32 code = SheepMem::ReserveProc(8);
		WriteMacInt32(code + 0, 0x39800000 | (M_ATI + i));
		WriteMacInt32(code + 4, NativeOpcode(NATIVE_RAVE));
		const uint32 tvect = SheepMem::ReserveProc(8);
		WriteMacInt32(tvect + 0, code);
		WriteMacInt32(tvect + 4, 0);
		WriteMacInt32(ati_functions + 4 * i, tvect);
	}
}

uint32 RaveEntry(void)
{
	// Zero makes the plug-in fail to load, so the guest never sees an engine
	if (!PrefsFindBool("rave"))
		return 0;
	return stub_code[M_PLUGIN_INIT];
}


/*
 *  A method was called
 */

uint32 RaveDispatch(uint32 method, uint32 toc, const uint32 *a, double *f1)
{
	if (method == M_PLUGIN_INIT)
		return plugin_init(toc);
	if (method == M_GET_METHOD)
		return get_method(toc, a[0], a[1]);

	if (method >= M_DRAW && method < M_DRAW + D_COUNT) {
		const uint32 d = method - M_DRAW;
		if (draw_calls[d]++ == 0)
			rlog("first call of %s (%#x, %#x, %#x, %#x)", draw_methods[d].name, a[0], a[1], a[2], a[3]);
		return draw_method(d, a, f1);
	}
	if (method >= M_ATI && method < M_ATI + ATI_FUNCTION_COUNT)
		return ati_function(method - M_ATI, a, f1);

	switch (method - M_ENGINE) {
	case E_DrawPrivateNew: return draw_private_new(toc, a[0], a[1], a[2], a[3], a[4]);
	case E_DrawPrivateDelete: draw_private_delete(a[0]); return 0;
	case E_CheckDevice: return engine_check_device(a[0]);
	case E_Gestalt: return engine_gestalt(a[0], a[1]);
	case E_TextureNew: return texture_new(a[0], a[1], a[2], a[3], false);
	case E_BitmapNew: return texture_new(a[0], a[1], a[2], a[3], true);
	case E_TextureDetach: case E_BitmapDetach: return kNoErr;
	case E_TextureDelete: case E_BitmapDelete: texture_delete(a[0]); return 0;
	case E_ColorTableNew: return color_table_new(a[0], a[1], a[2], a[3]);
	case E_ColorTableDelete: {
		std::map<uint32, ColorTable *>::iterator i = color_tables.find(a[0]);
		if (i != color_tables.end()) { delete i->second; color_tables.erase(i); }
		return 0;
	}
	case E_TextureBindColorTable: case E_BitmapBindColorTable: return bind_color_table(a[0], a[1]);
	default: return kNotSupported;
	}
}
