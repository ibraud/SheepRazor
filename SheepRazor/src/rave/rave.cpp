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
 *  variables, textures, and reading vertices out of guest memory. What it
 *  draws with is in rave_gpu.cpp where the host has a GPU that SDL can
 *  drive, and otherwise a plain rasteriser here. Either way the picture
 *  ends up in the guest frame buffer.
 *
 *  The engine answers as an ATI engine. Graphing Calculator and
 *  OpenGLRendererATI both look for vendor 1 and nothing else.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "thunks.h"
#include "video.h"
#include "prefs.h"
#include "rave.h"
#include "rave_gpu.h"

#include <math.h>
#include <stdarg.h>
#include <map>
#include <vector>

#define DEBUG 0
#include "debug.h"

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

enum { ZF_None = 0, ZF_LT, ZF_EQ, ZF_LE, ZF_GT, ZF_NE, ZF_GE, ZF_True, ZF_False };
enum { TexOp_Modulate = 1, TexOp_Highlight = 2, TexOp_Decal = 4 };
enum { Blend_PreMultiply = 0, Blend_Interpolate = 1, Blend_OpenGL = 2 };
enum { Mode_Point = 0, Mode_Line, Mode_Polyline, Mode_Tri, Mode_Strip, Mode_Fan };

enum {	// Pixel types
	Px_Alpha1 = 0, Px_RGB16 = 1, Px_ARGB16 = 2, Px_RGB32 = 3, Px_ARGB32 = 4, Px_CL4 = 5, Px_CL8 = 6,
	Px_RGB8_332 = 9, Px_ARGB16_4444 = 10, Px_ACL16_88 = 11, Px_I8 = 12, Px_AI16_88 = 13
};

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

inline float clamp01(float v)
{
	return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

// --- Textures and bitmaps ---

struct Texture {
	int w, h;
	bool has_alpha;
	std::vector<uint32> argb;		// Host order, 0xAARRGGBB
	std::vector<uint8> index;		// For colour-table types, until a table is bound
	int index_bits;
	void *gpu;						// The same picture on the GPU, or NULL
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
	if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || pixmap == 0)
		return NULL;

	Texture *t = new Texture;
	t->w = w; t->h = h; t->has_alpha = false; t->index_bits = 0; t->gpu = NULL;
	if (pixel_type == Px_CL8 || pixel_type == Px_CL4) {
		t->index_bits = pixel_type == Px_CL8 ? 8 : 4;
		t->index.resize(w * h);
		t->argb.assign(w * h, 0xff808080);
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++) {
				const uint32 row = pixmap + (flip ? h - 1 - y : y) * row_bytes;
				t->index[y * w + x] = pixel_type == Px_CL8 ? ReadMacInt8(row + x)
					: ((ReadMacInt8(row + x / 2) >> ((x & 1) ? 0 : 4)) & 15);
			}
		return t;
	}

	t->argb.resize(w * h);
	for (int y = 0; y < h; y++) {
		const uint32 row = pixmap + (flip ? h - 1 - y : y) * row_bytes;
		for (int x = 0; x < w; x++) {
			uint32 a = 255, r, g, b;
			switch (pixel_type) {
			case Px_RGB16: case Px_ARGB16: {
				const uint32 p = ReadMacInt16(row + 2 * x);
				r = (p >> 10) & 31; g = (p >> 5) & 31; b = p & 31;
				r = (r << 3) | (r >> 2); g = (g << 3) | (g >> 2); b = (b << 3) | (b >> 2);
				if (pixel_type == Px_ARGB16)
					a = (p & 0x8000) ? 255 : 0;
				break;
			}
			case Px_RGB32: case Px_ARGB32: {
				const uint32 p = ReadMacInt32(row + 4 * x);
				r = (p >> 16) & 255; g = (p >> 8) & 255; b = p & 255;
				if (pixel_type == Px_ARGB32)
					a = p >> 24;
				break;
			}
			case Px_ARGB16_4444: {
				const uint32 p = ReadMacInt16(row + 2 * x);
				a = ((p >> 12) & 15) * 17; r = ((p >> 8) & 15) * 17; g = ((p >> 4) & 15) * 17; b = (p & 15) * 17;
				break;
			}
			case Px_RGB8_332: {
				const uint32 p = ReadMacInt8(row + x);
				r = ((p >> 5) & 7) * 255 / 7; g = ((p >> 2) & 7) * 255 / 7; b = (p & 3) * 85;
				break;
			}
			case Px_I8:
				r = g = b = ReadMacInt8(row + x);
				break;
			case Px_AI16_88: {
				const uint32 p = ReadMacInt16(row + 2 * x);
				a = p >> 8; r = g = b = p & 255;
				break;
			}
			case Px_Alpha1:
				a = (ReadMacInt8(row + x / 8) & (0x80 >> (x & 7))) ? 255 : 0;
				r = g = b = 255;
				break;
			default:
				delete t;
				return NULL;
			}
			if (a != 255)
				t->has_alpha = true;
			t->argb[y * w + x] = (a << 24) | (r << 16) | (g << 8) | b;
		}
	}
	return t;
}

uint32 pixel_type_mask(bool for_context)
{
	if (for_context)
		return (1 << Px_RGB16) | (1 << Px_ARGB16) | (1 << Px_RGB32) | (1 << Px_ARGB32);
	return (1 << Px_Alpha1) | (1 << Px_RGB16) | (1 << Px_ARGB16) | (1 << Px_RGB32) | (1 << Px_ARGB32)
		| (1 << Px_CL4) | (1 << Px_CL8) | (1 << Px_RGB8_332) | (1 << Px_ARGB16_4444) | (1 << Px_I8) | (1 << Px_AI16_88);
}

// --- Draw contexts ---

typedef rave_gpu::Vertex Vertex;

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

	std::vector<uint32> color;		// 0xAARRGGBB
	std::vector<float> depth;
	void *gpu;						// Where it is drawn if the GPU does it; then 'depth' is unused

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
};

std::map<uint32, Context *> contexts;		// By drawPrivate value

Context *find_context(uint32 draw_context)
{
	if (draw_context == 0)
		return NULL;
	std::map<uint32, Context *>::iterator i = contexts.find(ReadMacInt32(draw_context));
	return i == contexts.end() ? NULL : i->second;
}

// --- The rasteriser ---

inline uint32 pack_color(float a, float r, float g, float b)
{
	return ((uint32)(clamp01(a) * 255.0f + 0.5f) << 24) | ((uint32)(clamp01(r) * 255.0f + 0.5f) << 16)
		| ((uint32)(clamp01(g) * 255.0f + 0.5f) << 8) | (uint32)(clamp01(b) * 255.0f + 0.5f);
}

inline bool z_passes(uint32 func, float z_new, float z_old)
{
	switch (func) {
	case ZF_LT: return z_new < z_old;
	case ZF_EQ: return z_new == z_old;
	case ZF_LE: return z_new <= z_old;
	case ZF_GT: return z_new > z_old;
	case ZF_NE: return z_new != z_old;
	case ZF_GE: return z_new >= z_old;
	case ZF_False: return false;
	default: return true;
	}
}

inline bool alpha_passes(uint32 func, float a, float ref)
{
	switch (func) {
	case 1: return a < ref;
	case 2: return a == ref;
	case 3: return a <= ref;
	case 4: return a > ref;
	case 5: return a != ref;
	case 6: return a >= ref;
	default: return true;
	}
}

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

// What one channel is multiplied by when blending: s and d are that
// channel of the source and of what is there already
inline float blend_factor(uint8 f, float s, float sa, float d, float da, bool alpha)
{
	switch (f) {
	case rave_gpu::BF_ZERO: return 0.0f;
	case rave_gpu::BF_SRC_COLOR: return s;
	case rave_gpu::BF_ONE_MINUS_SRC_COLOR: return 1.0f - s;
	case rave_gpu::BF_DST_COLOR: return d;
	case rave_gpu::BF_ONE_MINUS_DST_COLOR: return 1.0f - d;
	case rave_gpu::BF_SRC_ALPHA: return sa;
	case rave_gpu::BF_ONE_MINUS_SRC_ALPHA: return 1.0f - sa;
	case rave_gpu::BF_DST_ALPHA: return da;
	case rave_gpu::BF_ONE_MINUS_DST_ALPHA: return 1.0f - da;
	case rave_gpu::BF_SRC_ALPHA_SATURATE: return alpha ? 1.0f : fminf(sa, 1.0f - da);
	default: return 1.0f;
	}
}

inline void texel(const Texture *t, int x, int y, float &a, float &r, float &g, float &b)
{
	// Coordinates repeat
	x %= t->w; if (x < 0) x += t->w;
	y %= t->h; if (y < 0) y += t->h;
	const uint32 p = t->argb[y * t->w + x];
	a = (p >> 24) * (1.0f / 255.0f); r = ((p >> 16) & 255) * (1.0f / 255.0f);
	g = ((p >> 8) & 255) * (1.0f / 255.0f); b = (p & 255) * (1.0f / 255.0f);
}

void sample(const Texture *t, float u, float v, bool filter, float &a, float &r, float &g, float &b)
{
	const float fx = u * t->w, fy = v * t->h;
	if (!filter) {
		texel(t, (int)floorf(fx), (int)floorf(fy), a, r, g, b);
		return;
	}
	const float px = fx - 0.5f, py = fy - 0.5f;
	const int x0 = (int)floorf(px), y0 = (int)floorf(py);
	const float tx = px - x0, ty = py - y0;
	float c[4][4];
	texel(t, x0, y0, c[0][0], c[0][1], c[0][2], c[0][3]);
	texel(t, x0 + 1, y0, c[1][0], c[1][1], c[1][2], c[1][3]);
	texel(t, x0, y0 + 1, c[2][0], c[2][1], c[2][2], c[2][3]);
	texel(t, x0 + 1, y0 + 1, c[3][0], c[3][1], c[3][2], c[3][3]);
	float o[4];
	for (int i = 0; i < 4; i++)
		o[i] = (c[0][i] * (1 - tx) + c[1][i] * tx) * (1 - ty) + (c[2][i] * (1 - tx) + c[3][i] * tx) * ty;
	a = o[0]; r = o[1]; g = o[2]; b = o[3];
}

void gpu_triangle(Context *c, const Vertex &v0, const Vertex &v1, const Vertex &v2, bool textured)
{
	rave_gpu::State s;
	s.z_func = (c->flags & Ctx_NoZBuffer) ? (uint32)ZF_None : c->ints[T_ZFunction];
	s.z_write = c->ints[T_ZBufferMask] != 0;
	s.persp_z = c->ints[T_PerspectiveZ] != 0;
	s.blend = c->ints[T_Blend];
	s.texture = textured && c->texture ? c->texture->gpu : NULL;
	s.filter = c->ints[T_TextureFilter] != 0;
	s.tex_op = c->ints[T_TextureOp];
	s.alpha_func = c->ints[T_AlphaTestFunc];
	s.alpha_ref = c->floats[T_AlphaTestRef];
	if (s.blend == Blend_OpenGL) {
		s.src_factor = c->gl_src;
		s.dst_factor = c->gl_dst;
	}
	s.color_mask_off = c->mask_off;
	Vertex v[3] = { v0, v1, v2 };
	if (!textured && !s.persp_z)	// The guest need not have set 1/w
		v[0].inv_w = v[1].inv_w = v[2].inv_w = 1.0f;
	rave_gpu::Draw(c->gpu, s, v, 3);
}

void draw_triangle(Context *c, const Vertex &v0, const Vertex &v1in, const Vertex &v2in, bool textured)
{
	c->triangles++;
	if (c->gpu) {
		gpu_triangle(c, v0, v1in, v2in, textured);
		return;
	}

	// Counter-clockwise on screen, so that the edge functions are positive inside
	float area = (v1in.x - v0.x) * (v2in.y - v0.y) - (v2in.x - v0.x) * (v1in.y - v0.y);
	if (area == 0.0f || area != area)
		return;
	const Vertex &v1 = area > 0 ? v1in : v2in;
	const Vertex &v2 = area > 0 ? v2in : v1in;
	if (area < 0)
		area = -area;

	float min_x = fminf(v0.x, fminf(v1.x, v2.x)), max_x = fmaxf(v0.x, fmaxf(v1.x, v2.x));
	float min_y = fminf(v0.y, fminf(v1.y, v2.y)), max_y = fmaxf(v0.y, fmaxf(v1.y, v2.y));
	if (!(max_x >= 0 && max_y >= 0 && min_x < c->w && min_y < c->h))
		return;
	const int x_lo = min_x < 0 ? 0 : (int)floorf(min_x), x_hi = max_x >= c->w ? c->w - 1 : (int)ceilf(max_x);
	const int y_lo = min_y < 0 ? 0 : (int)floorf(min_y), y_hi = max_y >= c->h ? c->h - 1 : (int)ceilf(max_y);

	// Edge functions, each zero along one edge. A pixel exactly on an edge
	// belongs to the triangle only if the edge is a top or a left one.
	const float a0 = v1.y - v2.y, b0 = v2.x - v1.x;
	const float a1 = v2.y - v0.y, b1 = v0.x - v2.x;
	const float a2 = v0.y - v1.y, b2 = v1.x - v0.x;
	const float bias0 = (a0 < 0 || (a0 == 0 && b0 < 0)) ? 0.0f : -1e-6f;
	const float bias1 = (a1 < 0 || (a1 == 0 && b1 < 0)) ? 0.0f : -1e-6f;
	const float bias2 = (a2 < 0 || (a2 == 0 && b2 < 0)) ? 0.0f : -1e-6f;
	const float inv_area = 1.0f / area;

	const uint32 z_func = (c->flags & Ctx_NoZBuffer) ? (uint32)ZF_None : c->ints[T_ZFunction];
	const bool z_test = z_func != ZF_None && z_func != ZF_True;
	const bool z_write = z_func != ZF_None && c->ints[T_ZBufferMask] != 0;
	const bool persp_z = c->ints[T_PerspectiveZ] != 0;
	const uint32 blend = c->ints[T_Blend];
	const uint32 alpha_func = c->ints[T_AlphaTestFunc];
	const float alpha_ref = c->floats[T_AlphaTestRef];
	const Texture *tex = textured ? c->texture : NULL;
	const uint32 tex_op = c->ints[T_TextureOp];
	const bool filter = c->ints[T_TextureFilter] != 0;
	const bool gl_blend = blend == Blend_OpenGL;
	const bool gl_blend_on = gl_blend && !(c->gl_src == rave_gpu::BF_ONE && c->gl_dst == rave_gpu::BF_ZERO);
	const bool may_blend = v0.a < 0.999f || v1.a < 0.999f || v2.a < 0.999f || (tex && tex->has_alpha);
	const uint32 mask_off = c->mask_off;
	const uint32 keep = ((mask_off & 1) ? 0x00ff0000 : 0) | ((mask_off & 2) ? 0x0000ff00 : 0) | ((mask_off & 4) ? 0x000000ff : 0);
	const bool has_clip = !c->clip.empty();

	for (int y = y_lo; y <= y_hi; y++) {
		const float py = y + 0.5f;
		uint32 *crow = &c->color[y * c->w];
		float *zrow = &c->depth[y * c->w];
		for (int x = x_lo; x <= x_hi; x++) {
			const float px = x + 0.5f;
			float w0 = a0 * (px - v1.x) + b0 * (py - v1.y);
			float w1 = a1 * (px - v2.x) + b1 * (py - v2.y);
			float w2 = a2 * (px - v0.x) + b2 * (py - v0.y);
			if (w0 + bias0 < 0 || w1 + bias1 < 0 || w2 + bias2 < 0)
				continue;
			if (has_clip && !c->clip[y * c->w + x])
				continue;
			w0 *= inv_area; w1 *= inv_area; w2 *= inv_area;

			const float inv_w = w0 * v0.inv_w + w1 * v1.inv_w + w2 * v2.inv_w;
			const float z = persp_z ? -inv_w : w0 * v0.z + w1 * v1.z + w2 * v2.z;
			if (z_test && !z_passes(z_func, z, zrow[x]))
				continue;

			float a = w0 * v0.a + w1 * v1.a + w2 * v2.a;
			float r, g, b;
			if (tex) {
				const float w = inv_w != 0.0f ? 1.0f / inv_w : 0.0f;
				float ta, tr, tg, tb;
				sample(tex, (w0 * v0.u + w1 * v1.u + w2 * v2.u) * w, (w0 * v0.v + w1 * v1.v + w2 * v2.v) * w, filter, ta, tr, tg, tb);
				if (tex_op & TexOp_Decal) {
					tr = ta * tr + (1 - ta) * (w0 * v0.r + w1 * v1.r + w2 * v2.r);
					tg = ta * tg + (1 - ta) * (w0 * v0.g + w1 * v1.g + w2 * v2.g);
					tb = ta * tb + (1 - ta) * (w0 * v0.b + w1 * v1.b + w2 * v2.b);
				} else
					a *= ta;
				if (tex_op & TexOp_Modulate) {
					tr *= w0 * v0.kr + w1 * v1.kr + w2 * v2.kr;
					tg *= w0 * v0.kg + w1 * v1.kg + w2 * v2.kg;
					tb *= w0 * v0.kb + w1 * v1.kb + w2 * v2.kb;
				}
				if (tex_op & TexOp_Highlight) {
					tr += w0 * v0.sr + w1 * v1.sr + w2 * v2.sr;
					tg += w0 * v0.sg + w1 * v1.sg + w2 * v2.sg;
					tb += w0 * v0.sb + w1 * v1.sb + w2 * v2.sb;
				}
				r = tr; g = tg; b = tb;
			} else {
				r = w0 * v0.r + w1 * v1.r + w2 * v2.r;
				g = w0 * v0.g + w1 * v1.g + w2 * v2.g;
				b = w0 * v0.b + w1 * v1.b + w2 * v2.b;
			}

			if (alpha_func && !alpha_passes(alpha_func, a, alpha_ref))
				continue;

			if (gl_blend_on) {
				const uint32 d = crow[x];
				const float da = (d >> 24) * (1.0f / 255.0f), dr = ((d >> 16) & 255) * (1.0f / 255.0f);
				const float dg = ((d >> 8) & 255) * (1.0f / 255.0f), db = (d & 255) * (1.0f / 255.0f);
				const uint8 sf = c->gl_src, df = c->gl_dst;
				const float sa = clamp01(a);
				r = r * blend_factor(sf, r, sa, dr, da, false) + dr * blend_factor(df, r, sa, dr, da, false);
				g = g * blend_factor(sf, g, sa, dg, da, false) + dg * blend_factor(df, g, sa, dg, da, false);
				b = b * blend_factor(sf, b, sa, db, da, false) + db * blend_factor(df, b, sa, db, da, false);
				a = sa * blend_factor(sf, sa, sa, da, da, true) + da * blend_factor(df, sa, sa, da, da, true);
			} else if (!gl_blend && may_blend && a < 0.999f) {
				const uint32 d = crow[x];
				const float da = (d >> 24) * (1.0f / 255.0f), dr = ((d >> 16) & 255) * (1.0f / 255.0f);
				const float dg = ((d >> 8) & 255) * (1.0f / 255.0f), db = (d & 255) * (1.0f / 255.0f);
				const float sa = clamp01(a), k = blend == Blend_PreMultiply ? 1.0f : sa;
				r = k * r + (1 - sa) * dr; g = k * g + (1 - sa) * dg; b = k * b + (1 - sa) * db;
				a = 1 - (1 - sa) * (1 - da);
			}
			const uint32 p = pack_color(a, r, g, b);
			crow[x] = keep ? (p & ~keep) | (crow[x] & keep) : p;
			if (z_write)
				zrow[x] = z;
		}
	}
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
	if (c->gpu) {
		rave_gpu::Clear(c->gpu, true, false, &c->floats[T_ColorBG_a]);
		return;
	}
	const uint32 bg = pack_color(c->floats[T_ColorBG_a], c->floats[T_ColorBG_r], c->floats[T_ColorBG_g], c->floats[T_ColorBG_b]);
	c->color.assign(c->color.size(), bg);
}

void clear_depth(Context *c)
{
	if (c->gpu) {
		rave_gpu::Clear(c->gpu, false, true, NULL);
		return;
	}
	c->depth.assign(c->depth.size(), INFINITY);
}

// Put the picture where the guest wants it
void present(Context *c)
{
	if (c->gpu && !rave_gpu::Finish(c->gpu, &c->color[0]))
		return;

	uint32 base;
	int row_bytes, tw, th, bytes_pp;
	bool is_16;
	if (c->to_screen) {
		const VideoInfo &vi = VModes[cur_mode];
		if (vi.viAppleMode != APPLE_32_BIT && vi.viAppleMode != APPLE_16_BIT)
			return;
		base = screen_base; row_bytes = vi.viRowBytes; tw = vi.viXsize; th = vi.viYsize;
		is_16 = vi.viAppleMode == APPLE_16_BIT;
	} else {
		base = c->mem_base; row_bytes = c->mem_row_bytes; tw = c->mem_w; th = c->mem_h;
		is_16 = c->mem_pixel_type == Px_RGB16 || c->mem_pixel_type == Px_ARGB16;
	}
	bytes_pp = is_16 ? 2 : 4;
	const bool has_clip = !c->clip.empty();

	const uint64 stats_write = VideoStatsNow();
	VideoFrameWriteBegin();			// The redraw thread compares again at full rate
	for (int y = 0; y < c->h; y++) {
		const int ty = c->top + y;
		if (ty < 0 || ty >= th)
			continue;
		int x0 = 0, x1 = c->w;
		if (c->left < 0) x0 = -c->left;
		if (c->left + x1 > tw) x1 = tw - c->left;
		if (x0 >= x1)
			continue;
		uint8 *dst = Mac2HostAddr(base + ty * row_bytes + (c->left + x0) * bytes_pp);
		const uint32 *src = &c->color[y * c->w + x0];
		const uint8 *clip = has_clip ? &c->clip[y * c->w + x0] : NULL;
		for (int x = x0; x < x1; x++, src++, dst += bytes_pp) {
			if (clip && !*clip++)
				continue;
			const uint32 p = *src;
			if (is_16) {
				const uint32 q = ((p >> 9) & 0x7c00) | ((p >> 6) & 0x03e0) | ((p >> 3) & 0x001f);
				dst[0] = q >> 8; dst[1] = q;
			} else {
				dst[0] = p >> 24; dst[1] = p >> 16; dst[2] = p >> 8; dst[3] = p;
			}
		}
	}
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
		const uint32 mode = VModes[cur_mode].viAppleMode;
		const bool ok = mode == APPLE_32_BIT || mode == APPLE_16_BIT;
		rlog("check device: screen, depth %s", ok ? "usable" : "not usable");
		return ok ? kNoErr : kDisplayModeUnsupported;
	}
	if (type == 0) {			// Memory
		const uint32 pixel_type = ReadMacInt32(device + 8);
		const bool ok = (pixel_type_mask(true) >> pixel_type) & 1;
		rlog("check device: memory, pixel type %u", pixel_type);
		return ok ? kNoErr : kNotSupported;
	}
	return kNotSupported;
}

uint32 draw_private_new(uint32 toc, uint32 draw_context, uint32 device, uint32 rect, uint32 clip, uint32 flags)
{
	const uint32 err = engine_check_device(device);
	if (err)
		return err;

	Context *c = new Context;
	c->guest = draw_context;
	c->flags = flags;
	c->to_screen = ReadMacInt32(device) == 1;
	c->left = (int32)ReadMacInt32(rect + 0);
	const int right = (int32)ReadMacInt32(rect + 4);
	c->top = (int32)ReadMacInt32(rect + 8);
	const int bottom = (int32)ReadMacInt32(rect + 12);
	c->w = right - c->left; c->h = bottom - c->top;
	if (c->w <= 0 || c->h <= 0 || c->w > 8192 || c->h > 8192) {
		delete c;
		return kParamErr;
	}
	if (!c->to_screen) {
		c->mem_row_bytes = (int32)ReadMacInt32(device + 4);
		c->mem_pixel_type = ReadMacInt32(device + 8);
		c->mem_w = (int32)ReadMacInt32(device + 12);
		c->mem_h = (int32)ReadMacInt32(device + 16);
		c->mem_base = ReadMacInt32(device + 20);
	}
	if (clip)
		region_to_clip(c, ReadMacInt32(clip + 4));

	c->color.assign(c->w * c->h, 0xff000000);
	c->gpu = rave_gpu::Available() ? rave_gpu::TargetNew(c->w, c->h) : NULL;
	if (!c->gpu)
		c->depth.assign(c->w * c->h, INFINITY);
	memset(c->ints, 0, sizeof(c->ints));
	for (int i = 0; i < T_COUNT; i++)
		c->floats[i] = 0.0f;
	c->ints[T_ZFunction] = ZF_LT;
	c->ints[T_ZBufferMask] = 1;
	c->floats[T_ColorBG_a] = 1.0f;
	c->floats[T_Width] = 1.0f;
	c->floats[T_ZMinOffset] = 1.0f / 65536.0f;
	c->floats[T_ZMinScale] = 1.0f + 1.0f / 65536.0f;
	c->texture = NULL;
	// Tags that read back as what they do before they are set
	c->other_ints[T_GL_BlendSrc] = 1;		// GL_ONE
	c->other_ints[T_GL_BlendDst] = 0;		// GL_ZERO
	c->other_ints[T_ATI_ZWrite] = 1;
	c->other_ints[T_ATI_WriteRed] = c->other_ints[T_ATI_WriteGreen] = c->other_ints[T_ATI_WriteBlue] = 1;
	c->gl_src = rave_gpu::BF_ONE;
	c->gl_dst = rave_gpu::BF_ZERO;
	c->mask_off = 0;
	c->submitted_textured = false;
	memset(c->notice_proc, 0, sizeof(c->notice_proc));
	memset(c->notice_refcon, 0, sizeof(c->notice_refcon));
	c->frames = c->triangles = 0;

	const uint32 handle = next_handle++;
	contexts[handle] = c;
	WriteMacInt32(draw_context + 0, handle);

	// Hand the manager the context's methods
	const uint32 reg = ReadMacInt32(toc + RAVE_PLUGIN_REGISTER_DRAW_METHOD);
	for (int i = 0; i < D_COUNT; i++)
		call_macos3(reg, draw_context, i, method_tvect(toc, M_DRAW + i));

	rlog("context %#x: %s, rectangle %d,%d %dx%d, flags %#x, clip %s, drawn by %s%s%s%s", handle, c->to_screen ? "screen" : "memory",
		c->left, c->top, c->w, c->h, flags, clip ? "region" : "none", c->gpu ? rave_gpu::DriverName() : "the rasteriser here", c->gpu ? "" : " (", c->gpu ? "" : rave_gpu::DriverName(), c->gpu ? "" : ")");
	return kNoErr;
}

void draw_private_delete(uint32 handle)
{
	std::map<uint32, Context *>::iterator i = contexts.find(handle);
	if (i == contexts.end())
		return;
	rlog("context %#x deleted after %u frames", handle, i->second->frames);
	rave_gpu::TargetDelete(i->second->gpu);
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
	if (rave_gpu::Available())
		t->gpu = rave_gpu::TextureNew(t->w, t->h, &t->argb[0]);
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
	if (t->gpu && same_size)
		rave_gpu::TextureUpdate(t->gpu, t->w, t->h, &t->argb[0]);
	else if (t->gpu) {
		rave_gpu::TextureDelete(t->gpu);
		t->gpu = rave_gpu::TextureNew(t->w, t->h, &t->argb[0]);
	}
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
	rave_gpu::TextureDelete(i->second->gpu);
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
	rave_gpu::TextureUpdate(t->gpu, t->w, t->h, &t->argb[0]);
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

uint32 draw_method(uint32 method, const uint32 *a, double *f1)
{
	Context *c = find_context(a[0]);
	if (!c)
		return kParamErr;

	switch (method) {
	case D_SetFloat:
		if (a[1] < T_COUNT) c->floats[a[1]] = (float)*f1; else c->other_floats[a[1]] = (float)*f1;
		return 0;
	case D_SetInt:
		set_int(c, a[1], a[2]);
		return 0;
	case D_SetPtr:
		if (a[1] == T_Texture || a[1] == T_ATI_Texture)
			c->texture = find_texture(a[2]);
		else if (c->other_ptrs.find(a[1]) == c->other_ptrs.end())
			rlog("context: pointer tag %u set to %#x", a[1], a[2]);
		c->other_ptrs[a[1]] = a[2];
		return 0;
	case D_GetFloat:
		*f1 = a[1] < T_COUNT ? c->floats[a[1]] : c->other_floats[a[1]];
		return 0;
	case D_GetInt:
		if (a[1] == T_ATI_Version)
			return ATI_VERSION;
		return a[1] < T_COUNT ? c->ints[a[1]] : c->other_ints[a[1]];
	case D_GetPtr:
		if (a[1] == T_ATI_Functions)
			return ati_functions;
		if (c->other_ptrs.find(a[1]) == c->other_ptrs.end())
			rlog("context: pointer tag %u read, never set", a[1]);
		return c->other_ptrs[a[1]];

	case D_DrawPoint: {
		Vertex v; read_vertex(a[1], false, v);
		draw_point(c, v, false);
		return 0;
	}
	case D_DrawLine: {
		Vertex v0, v1; read_vertex(a[1], false, v0); read_vertex(a[2], false, v1);
		draw_line(c, v0, v1, false);
		return 0;
	}
	case D_DrawTriGouraud: case D_DrawTriTexture: {
		const bool textured = method == D_DrawTriTexture;
		Vertex v0, v1, v2;
		read_vertex(a[1], textured, v0); read_vertex(a[2], textured, v1); read_vertex(a[3], textured, v2);
		draw_triangle(c, v0, v1, v2, textured);
		return 0;
	}
	case D_DrawVGouraud: case D_DrawVTexture:
		draw_vertices(c, a[1], a[2], a[3], method == D_DrawVTexture);
		return 0;

	case D_SubmitVerticesGouraud: case D_SubmitVerticesTexture: {
		c->submitted_textured = method == D_SubmitVerticesTexture;
		const uint32 n = a[1] > 0x100000 ? 0 : a[1];
		c->submitted.resize(n);
		for (uint32 i = 0; i < n; i++)
			read_vertex(a[2] + i * (c->submitted_textured ? TEXTURE_SIZE : GOURAUD_SIZE), c->submitted_textured, c->submitted[i]);
		return 0;
	}
	case D_DrawTriMeshGouraud: case D_DrawTriMeshTexture: {
		const bool textured = method == D_DrawTriMeshTexture && c->submitted_textured;
		const uint32 n = c->submitted.size();
		for (uint32 i = 0; i < a[1] && i < 0x100000; i++) {
			const uint32 t = a[2] + 16 * i;
			const uint32 i0 = ReadMacInt32(t + 4), i1 = ReadMacInt32(t + 8), i2 = ReadMacInt32(t + 12);
			if (i0 < n && i1 < n && i2 < n)
				draw_triangle(c, c->submitted[i0], c->submitted[i1], c->submitted[i2], textured);
		}
		return 0;
	}

	case D_DrawBitmap: {
		const Texture *t = find_texture(a[2]);
		if (!t)
			return 0;
		const int bx = (int)floorf(mac_float(a[1] + 0)), by = (int)floorf(mac_float(a[1] + 4));
		if (c->gpu) {
			// A rectangle with the bitmap as its texture, drawn where its alpha is at least a half
			rave_gpu::State s;
			s.z_func = ZF_None; s.z_write = false; s.persp_z = false; s.blend = Blend_Interpolate;
			s.texture = t->gpu; s.filter = false; s.tex_op = 0; s.alpha_func = 6; s.alpha_ref = 0.5f;
			Vertex q[6];
			static const int corner[6][2] = { {0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1} };
			for (int k = 0; k < 6; k++) {
				Vertex &v = q[k];
				v.x = bx + corner[k][0] * t->w; v.y = by + corner[k][1] * t->h; v.z = 0; v.inv_w = 1;
				v.r = v.g = v.b = v.a = 1; v.u = corner[k][0]; v.v = corner[k][1];
				v.kr = v.kg = v.kb = 1; v.sr = v.sg = v.sb = 0;
			}
			rave_gpu::Draw(c->gpu, s, q, 6);
			return 0;
		}
		for (int y = 0; y < t->h; y++)
			for (int x = 0; x < t->w; x++) {
				const int cx = bx + x, cy = by + y;
				if (cx < 0 || cy < 0 || cx >= c->w || cy >= c->h)
					continue;
				const uint32 p = t->argb[y * t->w + x];
				if ((p >> 24) >= 128)
					c->color[cy * c->w + cx] = p;
			}
		return 0;
	}

	case D_RenderStart:
		// a[2] is a context to start from; without one, start from the background
		if (a[2] == 0) {
			clear_color(c);
			clear_depth(c);
		}
		c->triangles = 0;
		return 0;
	case D_RenderEnd: {
		if (!c->ints[T_DontSwap])
			present(c);
		c->frames++;
		if (c->frames <= 3 || c->frames % 300 == 0)
			rlog("frame %u: %u triangles", c->frames, c->triangles);
		if (c->notice_proc[0])
			call_macos2(c->notice_proc[0], c->guest, c->notice_refcon[0]);
		return kNoErr;
	}
	case D_SwapBuffers:
		present(c);
		return kNoErr;
	case D_RenderAbort:
		if (c->gpu)
			rave_gpu::Discard(c->gpu);
		return kNoErr;
	case D_Flush: case D_Sync:
		return kNoErr;
	case D_Busy:
		return 0;

	case D_SetNoticeMethod:
		if (a[1] >= 8) return kParamErr;
		c->notice_proc[a[1]] = a[2]; c->notice_refcon[a[1]] = a[3];
		return kNoErr;
	case D_GetNoticeMethod:
		if (a[1] >= 8) return kParamErr;
		if (a[2]) WriteMacInt32(a[2], c->notice_proc[a[1]]);
		if (a[3]) WriteMacInt32(a[3], c->notice_refcon[a[1]]);
		return kNoErr;

	case D_ClearDrawBuffer:
		clear_color(c);
		return kNoErr;
	case D_ClearZBuffer:
		clear_depth(c);
		return kNoErr;

	case D_SubmitMultiTextureParams:
		return 0;
	default:
		return kNotSupported;
	}
}

const char *const draw_names[D_COUNT] = {
	"SetFloat", "SetInt", "SetPtr", "GetFloat", "GetInt", "GetPtr",
	"DrawPoint", "DrawLine", "DrawTriGouraud", "DrawTriTexture", "DrawVGouraud", "DrawVTexture", "DrawBitmap",
	"RenderStart", "RenderEnd", "RenderAbort", "Flush", "Sync",
	"SubmitVerticesGouraud", "SubmitVerticesTexture", "DrawTriMeshGouraud", "DrawTriMeshTexture",
	"SetNoticeMethod", "GetNoticeMethod", "SubmitMultiTextureParams",
	"AccessDrawBuffer", "AccessDrawBufferEnd", "AccessZBuffer", "AccessZBufferEnd",
	"ClearDrawBuffer", "ClearZBuffer", "TextureFromContext", "BitmapFromContext", "Busy", "SwapBuffers"
};
uint32 draw_calls[D_COUNT];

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
			rlog("first call of %s (%#x, %#x, %#x, %#x)", draw_names[d], a[0], a[1], a[2], a[3]);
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
