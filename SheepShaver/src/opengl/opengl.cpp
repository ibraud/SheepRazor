/*
 *  opengl.cpp - OpenGL for the guest, provided by the emulator
 *
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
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
 *  Mac OS 9 applications call OpenGL 1.1 and AGL, Apple's glue between
 *  OpenGL and QuickDraw windows, through a library named OpenGLLibrary.
 *  Ours forwards every call here (see opengl.h).
 *
 *  So far this is the interface without the drawing: the AGL objects
 *  (pixel formats, renderer information, contexts), the queries an
 *  application makes before it starts, and a log of every call when the
 *  environment variable GL_LOG names a file. Calls that draw do nothing.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "thunks.h"
#include "prefs.h"
#include "opengl.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <set>
#include <vector>

#define DEBUG 0
#include "debug.h"

namespace {

// --- The calls, numbered as in the guest library ---

struct Function {
	const char *name;
	char ret;			// Letters as in tools/gl/mkfunctions.py
	const char *args;
};

const Function functions[] = {
#define GL_FUNCTION(n, name, ret, args) {#name, ret, args},
#include "gl_functions.inc"
#undef GL_FUNCTION
};

enum {
#define GL_FUNCTION(n, name, ret, args) F_##name = n,
#include "gl_functions.inc"
#undef GL_FUNCTION
	F_COUNT = sizeof(functions) / sizeof(functions[0]),
	F_INIT = F_COUNT,		// The library's initialisation routine
	F_TERM					// and its termination routine
};

const int MAX_ARGS = 16;


// --- Names and values from the OpenGL and AGL headers ---

enum {
	GL_FALSE = 0, GL_TRUE = 1,
	GL_NO_ERROR = 0, GL_INVALID_ENUM = 0x0500, GL_INVALID_VALUE = 0x0501, GL_INVALID_OPERATION = 0x0502,
	GL_VENDOR = 0x1f00, GL_RENDERER = 0x1f01, GL_VERSION = 0x1f02, GL_EXTENSIONS = 0x1f03,
	GL_MAX_LIST_NESTING = 0x0b31, GL_VIEWPORT = 0x0ba2, GL_AUX_BUFFERS = 0x0c00,
	GL_RGBA_MODE = 0x0c31, GL_DOUBLEBUFFER = 0x0c32, GL_STEREO = 0x0c33,
	GL_MAX_EVAL_ORDER = 0x0d30, GL_MAX_LIGHTS = 0x0d31, GL_MAX_CLIP_PLANES = 0x0d32,
	GL_MAX_TEXTURE_SIZE = 0x0d33, GL_MAX_PIXEL_MAP_TABLE = 0x0d34, GL_MAX_ATTRIB_STACK_DEPTH = 0x0d35,
	GL_MAX_MODELVIEW_STACK_DEPTH = 0x0d36, GL_MAX_NAME_STACK_DEPTH = 0x0d37,
	GL_MAX_PROJECTION_STACK_DEPTH = 0x0d38, GL_MAX_TEXTURE_STACK_DEPTH = 0x0d39,
	GL_MAX_VIEWPORT_DIMS = 0x0d3a, GL_MAX_CLIENT_ATTRIB_STACK_DEPTH = 0x0d3b,
	GL_SUBPIXEL_BITS = 0x0d50, GL_INDEX_BITS = 0x0d51, GL_RED_BITS = 0x0d52, GL_GREEN_BITS = 0x0d53,
	GL_BLUE_BITS = 0x0d54, GL_ALPHA_BITS = 0x0d55, GL_DEPTH_BITS = 0x0d56, GL_STENCIL_BITS = 0x0d57,
	GL_ACCUM_RED_BITS = 0x0d58, GL_ACCUM_ALPHA_BITS = 0x0d5b,
	GL_MAX_TEXTURE_UNITS_ARB = 0x84e2
};

enum {	// Pixel format attributes
	AGL_NONE = 0, AGL_ALL_RENDERERS = 1, AGL_BUFFER_SIZE = 2, AGL_LEVEL = 3, AGL_RGBA = 4,
	AGL_DOUBLEBUFFER = 5, AGL_STEREO = 6, AGL_AUX_BUFFERS = 7, AGL_RED_SIZE = 8, AGL_GREEN_SIZE = 9,
	AGL_BLUE_SIZE = 10, AGL_ALPHA_SIZE = 11, AGL_DEPTH_SIZE = 12, AGL_STENCIL_SIZE = 13,
	AGL_ACCUM_RED_SIZE = 14, AGL_ACCUM_GREEN_SIZE = 15, AGL_ACCUM_BLUE_SIZE = 16, AGL_ACCUM_ALPHA_SIZE = 17,
	AGL_PIXEL_SIZE = 50, AGL_MINIMUM_POLICY = 51, AGL_MAXIMUM_POLICY = 52, AGL_OFFSCREEN = 53,
	AGL_FULLSCREEN = 54, AGL_RENDERER_ID = 70, AGL_SINGLE_RENDERER = 71, AGL_NO_RECOVERY = 72,
	AGL_ACCELERATED = 73, AGL_CLOSEST_POLICY = 74, AGL_ROBUST = 75, AGL_BACKING_STORE = 76,
	AGL_MP_SAFE = 78, AGL_WINDOW = 80, AGL_MULTISCREEN = 81, AGL_VIRTUAL_SCREEN = 82, AGL_COMPLIANT = 83
};

enum {	// Renderer properties
	AGL_BUFFER_MODES = 100, AGL_MIN_LEVEL = 101, AGL_MAX_LEVEL = 102, AGL_COLOR_MODES = 103,
	AGL_ACCUM_MODES = 104, AGL_DEPTH_MODES = 105, AGL_STENCIL_MODES = 106, AGL_MAX_AUX_BUFFERS = 107,
	AGL_VIDEO_MEMORY = 120, AGL_TEXTURE_MEMORY = 121
};

enum {	// Context options
	AGL_SWAP_RECT = 200, AGL_BUFFER_RECT = 202, AGL_SWAP_LIMIT = 203, AGL_COLORMAP_TRACKING = 210,
	AGL_COLORMAP_ENTRY = 212, AGL_RASTERIZATION = 220, AGL_SWAP_INTERVAL = 222,
	AGL_STATE_VALIDATION = 230, AGL_CLIP_REGION = 254
};

enum {	// Errors
	AGL_NO_ERROR = 0, AGL_BAD_ATTRIBUTE = 10000, AGL_BAD_PROPERTY = 10001, AGL_BAD_PIXELFMT = 10002,
	AGL_BAD_RENDINFO = 10003, AGL_BAD_CONTEXT = 10004, AGL_BAD_DRAWABLE = 10005, AGL_BAD_GDEV = 10006,
	AGL_BAD_STATE = 10007, AGL_BAD_VALUE = 10008, AGL_BAD_MATCH = 10009, AGL_BAD_ENUM = 10010,
	AGL_BAD_OFFSCREEN = 10011, AGL_BAD_FULLSCREEN = 10012, AGL_BAD_WINDOW = 10013,
	AGL_BAD_POINTER = 10014, AGL_BAD_MODULE = 10015, AGL_BAD_ALLOC = 10016,
	AGL_ERROR_COUNT = 17
};

enum {	// Bits of the renderer properties
	AGL_MONOSCOPIC_BIT = 0x1, AGL_SINGLEBUFFER_BIT = 0x4, AGL_DOUBLEBUFFER_BIT = 0x8,
	AGL_0_BIT = 0x1, AGL_8_BIT = 0x80, AGL_16_BIT = 0x400, AGL_24_BIT = 0x800, AGL_32_BIT = 0x1000,
	AGL_RGB555_BIT = 0x200, AGL_ARGB1555_BIT = 0x400, AGL_RGB565_BIT = 0x1000,
	AGL_RGB888_BIT = 0x4000, AGL_ARGB8888_BIT = 0x8000
};

// The one renderer we offer. It answers as ATI's, the renderer of the
// Macs that ran Mac OS 9 with OpenGL, so that applications looking for
// an ATI renderer find it.
const uint32 RENDERER_ID = 0x00021000;
const uint32 MEMORY = 32 << 20;			// Video and texture memory we claim

const char *const vendor_string = "SheepShaver";
const char *const renderer_string = "SheepShaver OpenGL";
const char *const version_string = "1.1";
const char *const extensions_string = "";

const char *const agl_error_strings[AGL_ERROR_COUNT] = {
	"invalid pixel format attribute", "invalid renderer property", "invalid pixel format",
	"invalid renderer info", "invalid context", "invalid drawable", "invalid graphics device",
	"invalid context state data", "invalid numerical value", "invalid share context",
	"invalid enumerant", "invalid offscreen drawable", "invalid fullscreen drawable",
	"invalid window", "invalid pointer", "invalid code module", "memory allocation failure"
};


// --- Objects ---

// What an application asked for in aglChoosePixelFormat, as we can give it
struct PixelFormat {
	bool double_buffer = false, fullscreen = false, offscreen = false, window = true;
	int32 color = 32, alpha = 0, depth = 0, stencil = 0;
};

struct Context {
	PixelFormat format;
	uint32 drawable = 0;			// A guest CGrafPtr
	uint32 error = GL_NO_ERROR;		// glGetError
	std::set<uint32> enabled;		// glEnable
	std::set<uint32> agl_enabled;	// aglEnable
	std::map<uint32, std::vector<int32> > agl_ints;	// aglSetInteger
	int32 viewport[4] = {0, 0, 0, 0};
	uint32 frames = 0;
};

// The state of one application that uses the library: each gets its own
// copy of the library's data section, so its r2 tells them apart
struct Process {
	uint32 current = 0;				// Current context
	uint32 error = AGL_NO_ERROR;	// aglGetError
	std::map<uint32, PixelFormat> formats;
	std::map<uint32, Context> contexts;
	std::set<uint32> renderer_infos;
};

std::map<uint32, Process> processes;

// The guest sees our objects as pointers. It never looks inside them, but
// they point into guest memory so that a stray access does no harm.
const uint32 HANDLE_SIZE = 16, HANDLE_COUNT = 256;
uint32 handle_base = 0;
std::vector<uint32> free_handles;

uint32 entry_code = 0;				// The native routine the library jumps to
uint32 strings[4];					// GL_VENDOR to GL_EXTENSIONS in guest memory
uint32 agl_error_addr[AGL_ERROR_COUNT + 1];	// aglErrorString in guest memory
uint32 next_list = 1, next_texture = 1;	// glGenLists, glGenTextures


// --- Log ---

FILE *log_file = NULL;
bool logging = false;				// This call goes into the log
long log_lines = 0, log_max = 0;
uint64 counts[F_COUNT];

void log_counts(const char *when)
{
	if (log_file == NULL)
		return;
	fprintf(log_file, "-- calls %s:", when);
	for (int i = 0; i < F_COUNT; i++)
		if (counts[i])
			fprintf(log_file, " %s=%llu", functions[i].name, (unsigned long long)counts[i]);
	fprintf(log_file, "\n");
	fflush(log_file);
}

void log_note(const char *fmt, ...)
{
	if (!logging)
		return;
	va_list ap;
	va_start(ap, fmt);
	fprintf(log_file, "   ");
	vfprintf(log_file, fmt, ap);
	fprintf(log_file, "\n");
	va_end(ap);
}

void format_value(char *buf, size_t size, char type, uint32 u, double d)
{
	switch (type) {
	case 'e': case 'x': snprintf(buf, size, "0x%x", u); break;
	case 'b': case 'u': snprintf(buf, size, "%u", u); break;
	case 'i': snprintf(buf, size, "%d", (int32)u); break;
	case 'p': snprintf(buf, size, "0x%08x", u); break;
	case 'f': case 'd': snprintf(buf, size, "%g", d); break;
	default: buf[0] = 0; break;
	}
}


// --- Arguments ---

struct Arg {
	uint32 u;		// Integer and pointer arguments
	double d;		// Floating-point arguments
};

uint32 arg_word(const GLCall &c, int w)
{
	return w < 8 ? c.gpr[w] : ReadMacInt32(c.sp + 24 + 4 * w);
}

// Arguments as the PowerPC calling convention places them: each takes
// the words (and so the general registers) of its position in the list,
// a double two, and floating-point ones are in f1 to f13 instead
int decode_args(const char *sig, const GLCall &c, Arg *a)
{
	int w = 0, fp = 0, n = 0;
	for (const char *s = sig; *s && n < MAX_ARGS; s++, n++) {
		a[n].u = 0;
		a[n].d = 0;
		if (*s == 'f' || *s == 'd') {
			if (fp < 13)
				a[n].d = c.fpr[fp++];
			else if (*s == 'f') {
				uint32 v = arg_word(c, w);
				float f;
				memcpy(&f, &v, 4);
				a[n].d = f;
			} else {
				uint64 v = ((uint64)arg_word(c, w) << 32) | arg_word(c, w + 1);
				memcpy(&a[n].d, &v, 8);
			}
			w += *s == 'd' ? 2 : 1;
		} else
			a[n].u = arg_word(c, w++);
	}
	return n;
}


// --- Helpers ---

void put_int(uint32 addr, int32 v)
{
	if (addr)
		WriteMacInt32(addr, v);
}

uint32 new_handle(void)
{
	if (free_handles.empty())
		return 0;
	uint32 h = free_handles.back();
	free_handles.pop_back();
	return h;
}

void free_handle(uint32 h)
{
	if (h >= handle_base && h < handle_base + HANDLE_SIZE * HANDLE_COUNT)
		free_handles.push_back(h);
}

Context *find_context(Process &p, uint32 ctx)
{
	std::map<uint32, Context>::iterator i = p.contexts.find(ctx);
	if (i == p.contexts.end()) {
		p.error = AGL_BAD_CONTEXT;
		return NULL;
	}
	return &i->second;
}

PixelFormat *find_format(Process &p, uint32 pix)
{
	std::map<uint32, PixelFormat>::iterator i = p.formats.find(pix);
	if (i == p.formats.end()) {
		p.error = AGL_BAD_PIXELFMT;
		return NULL;
	}
	return &i->second;
}

// Values of a glGet query, for the current context. Returns how many, or
// 0 for a name we do not know.
int get_values(const Context *c, uint32 pname, int32 *v)
{
	const PixelFormat f = c ? c->format : PixelFormat();
	const int color = f.color == 16 ? 5 : 8;
	switch (pname) {
	case GL_MAX_TEXTURE_SIZE: v[0] = 1024; return 1;
	case GL_MAX_LIGHTS: v[0] = 8; return 1;
	case GL_MAX_CLIP_PLANES: v[0] = 6; return 1;
	case GL_MAX_EVAL_ORDER: v[0] = 8; return 1;
	case GL_MAX_LIST_NESTING: v[0] = 64; return 1;
	case GL_MAX_PIXEL_MAP_TABLE: v[0] = 256; return 1;
	case GL_MAX_ATTRIB_STACK_DEPTH: v[0] = 16; return 1;
	case GL_MAX_CLIENT_ATTRIB_STACK_DEPTH: v[0] = 16; return 1;
	case GL_MAX_MODELVIEW_STACK_DEPTH: v[0] = 32; return 1;
	case GL_MAX_NAME_STACK_DEPTH: v[0] = 64; return 1;
	case GL_MAX_PROJECTION_STACK_DEPTH: v[0] = 2; return 1;
	case GL_MAX_TEXTURE_STACK_DEPTH: v[0] = 2; return 1;
	case GL_MAX_VIEWPORT_DIMS: v[0] = v[1] = 2048; return 2;
	case GL_MAX_TEXTURE_UNITS_ARB: v[0] = 1; return 1;
	case GL_SUBPIXEL_BITS: v[0] = 4; return 1;
	case GL_INDEX_BITS: v[0] = 0; return 1;
	case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: v[0] = color; return 1;
	case GL_ALPHA_BITS: v[0] = f.alpha; return 1;
	case GL_DEPTH_BITS: v[0] = f.depth; return 1;
	case GL_STENCIL_BITS: v[0] = f.stencil; return 1;
	case GL_AUX_BUFFERS: v[0] = 0; return 1;
	case GL_RGBA_MODE: v[0] = 1; return 1;
	case GL_DOUBLEBUFFER: v[0] = f.double_buffer; return 1;
	case GL_STEREO: v[0] = 0; return 1;
	case GL_VIEWPORT:
		for (int i = 0; i < 4; i++)
			v[i] = c ? c->viewport[i] : 0;
		return 4;
	}
	if (pname >= GL_ACCUM_RED_BITS && pname <= GL_ACCUM_ALPHA_BITS) {
		v[0] = 0;
		return 1;
	}
	return 0;
}


// --- AGL ---

uint32 choose_pixel_format(Process &p, uint32 attribs)
{
	PixelFormat f;
	for (int n = 0; attribs && n < 64; n++) {
		uint32 a = ReadMacInt32(attribs);
		attribs += 4;
		if (a == AGL_NONE)
			break;
		switch (a) {
		case AGL_BUFFER_SIZE: case AGL_LEVEL: case AGL_AUX_BUFFERS:
		case AGL_RED_SIZE: case AGL_GREEN_SIZE: case AGL_BLUE_SIZE: case AGL_ALPHA_SIZE:
		case AGL_DEPTH_SIZE: case AGL_STENCIL_SIZE: case AGL_PIXEL_SIZE: case AGL_RENDERER_ID:
		case AGL_ACCUM_RED_SIZE: case AGL_ACCUM_GREEN_SIZE: case AGL_ACCUM_BLUE_SIZE: case AGL_ACCUM_ALPHA_SIZE: {
			int32 v = ReadMacInt32(attribs);
			attribs += 4;
			log_note("attribute %u = %d", a, v);
			if (a == AGL_ALPHA_SIZE)
				f.alpha = v > 0 ? 8 : 0;
			else if (a == AGL_DEPTH_SIZE)
				f.depth = v <= 0 ? 0 : v <= 16 ? 16 : 24;
			else if (a == AGL_STENCIL_SIZE)
				f.stencil = v > 0 ? 8 : 0;
			else if ((a == AGL_PIXEL_SIZE || a == AGL_BUFFER_SIZE) && v > 0)
				f.color = v <= 16 ? 16 : 32;
			break;
		}
		case AGL_ALL_RENDERERS: case AGL_RGBA: case AGL_STEREO: case AGL_MINIMUM_POLICY:
		case AGL_MAXIMUM_POLICY: case AGL_SINGLE_RENDERER: case AGL_NO_RECOVERY: case AGL_ACCELERATED:
		case AGL_CLOSEST_POLICY: case AGL_ROBUST: case AGL_BACKING_STORE: case AGL_MP_SAFE:
		case AGL_MULTISCREEN: case AGL_VIRTUAL_SCREEN: case AGL_COMPLIANT:
			log_note("attribute %u", a);
			break;
		case AGL_DOUBLEBUFFER: f.double_buffer = true; log_note("attribute %u", a); break;
		case AGL_OFFSCREEN: f.offscreen = true; f.window = false; log_note("attribute %u", a); break;
		case AGL_FULLSCREEN: f.fullscreen = true; f.window = false; log_note("attribute %u", a); break;
		case AGL_WINDOW: f.window = true; log_note("attribute %u", a); break;
		default:
			log_note("unknown attribute %u", a);
			p.error = AGL_BAD_ATTRIBUTE;
			return 0;
		}
	}
	uint32 h = new_handle();
	if (h == 0) {
		p.error = AGL_BAD_ALLOC;
		return 0;
	}
	p.formats[h] = f;
	return h;
}

uint32 describe_pixel_format(Process &p, uint32 pix, uint32 attrib, uint32 value)
{
	PixelFormat *f = find_format(p, pix);
	if (f == NULL)
		return GL_FALSE;
	int32 v;
	switch (attrib) {
	case AGL_ALL_RENDERERS: case AGL_STEREO: case AGL_LEVEL: case AGL_AUX_BUFFERS:
	case AGL_ACCUM_RED_SIZE: case AGL_ACCUM_GREEN_SIZE: case AGL_ACCUM_BLUE_SIZE: case AGL_ACCUM_ALPHA_SIZE:
	case AGL_ROBUST: case AGL_BACKING_STORE: case AGL_MP_SAFE: case AGL_MULTISCREEN: case AGL_VIRTUAL_SCREEN:
		v = 0; break;
	case AGL_RGBA: case AGL_ACCELERATED: case AGL_COMPLIANT: case AGL_SINGLE_RENDERER: case AGL_NO_RECOVERY:
		v = 1; break;
	case AGL_BUFFER_SIZE: case AGL_PIXEL_SIZE: v = f->color; break;
	case AGL_RED_SIZE: case AGL_GREEN_SIZE: case AGL_BLUE_SIZE: v = f->color == 16 ? 5 : 8; break;
	case AGL_ALPHA_SIZE: v = f->alpha; break;
	case AGL_DEPTH_SIZE: v = f->depth; break;
	case AGL_STENCIL_SIZE: v = f->stencil; break;
	case AGL_DOUBLEBUFFER: v = f->double_buffer; break;
	case AGL_OFFSCREEN: v = f->offscreen; break;
	case AGL_FULLSCREEN: v = f->fullscreen; break;
	case AGL_WINDOW: v = f->window; break;
	case AGL_RENDERER_ID: v = RENDERER_ID; break;
	default:
		p.error = AGL_BAD_ATTRIBUTE;
		return GL_FALSE;
	}
	log_note("= %d", v);
	put_int(value, v);
	return GL_TRUE;
}

uint32 describe_renderer(Process &p, uint32 rend, uint32 prop, uint32 value)
{
	if (p.renderer_infos.count(rend) == 0) {
		p.error = AGL_BAD_RENDINFO;
		return GL_FALSE;
	}
	int32 v;
	switch (prop) {
	case AGL_RENDERER_ID: v = RENDERER_ID; break;
	case AGL_ACCELERATED: case AGL_COMPLIANT: case AGL_FULLSCREEN: case AGL_WINDOW: v = 1; break;
	case AGL_OFFSCREEN: case AGL_ROBUST: case AGL_BACKING_STORE: case AGL_MP_SAFE: case AGL_MULTISCREEN:
		v = 0; break;
	case AGL_BUFFER_MODES: v = AGL_MONOSCOPIC_BIT | AGL_SINGLEBUFFER_BIT | AGL_DOUBLEBUFFER_BIT; break;
	case AGL_MIN_LEVEL: case AGL_MAX_LEVEL: case AGL_ACCUM_MODES: case AGL_MAX_AUX_BUFFERS: v = 0; break;
	case AGL_COLOR_MODES:
		v = AGL_RGB555_BIT | AGL_ARGB1555_BIT | AGL_RGB565_BIT | AGL_RGB888_BIT | AGL_ARGB8888_BIT;
		break;
	case AGL_DEPTH_MODES: v = AGL_0_BIT | AGL_16_BIT | AGL_24_BIT; break;
	case AGL_STENCIL_MODES: v = AGL_0_BIT | AGL_8_BIT; break;
	case AGL_VIDEO_MEMORY: case AGL_TEXTURE_MEMORY: v = MEMORY; break;
	default:
		p.error = AGL_BAD_PROPERTY;
		return GL_FALSE;
	}
	log_note("= %d", v);
	put_int(value, v);
	return GL_TRUE;
}

int agl_int_count(uint32 pname)
{
	switch (pname) {
	case AGL_SWAP_RECT: case AGL_BUFFER_RECT: case AGL_COLORMAP_ENTRY: return 4;
	default: return 1;
	}
}

uint32 agl_call(Process &p, int f, const Arg *a)
{
	switch (f) {
	case F_aglGetVersion:				// AGL 1.1, as Apple's library says
		put_int(a[0].u, 1);
		put_int(a[1].u, 1);
		return 0;
	case F_aglChoosePixelFormat:
		return choose_pixel_format(p, a[2].u);
	case F_aglDestroyPixelFormat:
		if (p.formats.erase(a[0].u))
			free_handle(a[0].u);
		return 0;
	case F_aglNextPixelFormat:
		return 0;
	case F_aglDescribePixelFormat:
		return describe_pixel_format(p, a[0].u, a[1].u, a[2].u);
	case F_aglDevicesOfPixelFormat:
		put_int(a[1].u, 0);
		return 0;
	case F_aglQueryRendererInfo: {
		uint32 h = new_handle();
		if (h == 0)
			p.error = AGL_BAD_ALLOC;
		else
			p.renderer_infos.insert(h);
		return h;
	}
	case F_aglDestroyRendererInfo:
		if (p.renderer_infos.erase(a[0].u))
			free_handle(a[0].u);
		return 0;
	case F_aglNextRendererInfo:
		return 0;
	case F_aglDescribeRenderer:
		return describe_renderer(p, a[0].u, a[1].u, a[2].u);
	case F_aglCreateContext: {
		PixelFormat *fmt = find_format(p, a[0].u);
		if (fmt == NULL)
			return 0;
		uint32 h = new_handle();
		if (h == 0) {
			p.error = AGL_BAD_ALLOC;
			return 0;
		}
		p.contexts[h].format = *fmt;
		return h;
	}
	case F_aglDestroyContext:
		if (find_context(p, a[0].u) == NULL)
			return GL_FALSE;
		p.contexts.erase(a[0].u);
		free_handle(a[0].u);
		if (p.current == a[0].u)
			p.current = 0;
		return GL_TRUE;
	case F_aglCopyContext:
		return find_context(p, a[0].u) && find_context(p, a[1].u) ? GL_TRUE : GL_FALSE;
	case F_aglUpdateContext:
		return find_context(p, a[0].u) ? GL_TRUE : GL_FALSE;
	case F_aglSetCurrentContext:
		if (a[0].u && find_context(p, a[0].u) == NULL)
			return GL_FALSE;
		p.current = a[0].u;
		return GL_TRUE;
	case F_aglGetCurrentContext:
		return p.current;
	case F_aglSetDrawable: {
		Context *c = find_context(p, a[0].u);
		if (c == NULL)
			return GL_FALSE;
		c->drawable = a[1].u;
		return GL_TRUE;
	}
	case F_aglGetDrawable: {
		Context *c = find_context(p, a[0].u);
		return c ? c->drawable : 0;
	}
	case F_aglSetOffScreen: case F_aglSetFullScreen:
		return find_context(p, a[0].u) ? GL_TRUE : GL_FALSE;
	case F_aglSetVirtualScreen:
		return find_context(p, a[0].u) ? GL_TRUE : GL_FALSE;
	case F_aglGetVirtualScreen:
		return 0;
	case F_aglConfigure:
		return GL_TRUE;
	case F_aglSwapBuffers: {
		Context *c = find_context(p, a[0].u);
		if (c && (++c->frames % 100) == 0) {
			char when[32];
			snprintf(when, sizeof(when), "at frame %u", c->frames);
			log_counts(when);
		}
		return 0;
	}
	case F_aglEnable: case F_aglDisable: {
		Context *c = find_context(p, a[0].u);
		if (c == NULL)
			return GL_FALSE;
		if (f == F_aglEnable)
			c->agl_enabled.insert(a[1].u);
		else
			c->agl_enabled.erase(a[1].u);
		return GL_TRUE;
	}
	case F_aglIsEnabled: {
		Context *c = find_context(p, a[0].u);
		return c && c->agl_enabled.count(a[1].u) ? GL_TRUE : GL_FALSE;
	}
	case F_aglSetInteger: {
		Context *c = find_context(p, a[0].u);
		if (c == NULL)
			return GL_FALSE;
		std::vector<int32> &v = c->agl_ints[a[1].u];
		v.resize(agl_int_count(a[1].u));
		for (size_t i = 0; i < v.size(); i++) {
			v[i] = a[2].u ? ReadMacInt32(a[2].u + 4 * (uint32)i) : 0;
			log_note("value %d", v[i]);
		}
		return GL_TRUE;
	}
	case F_aglGetInteger: {
		Context *c = find_context(p, a[0].u);
		if (c == NULL)
			return GL_FALSE;
		std::vector<int32> v(agl_int_count(a[1].u), 0);
		std::map<uint32, std::vector<int32> >::iterator i = c->agl_ints.find(a[1].u);
		if (i != c->agl_ints.end())
			v = i->second;
		for (size_t k = 0; k < v.size(); k++)
			put_int(a[2].u ? a[2].u + 4 * (uint32)k : 0, v[k]);
		return GL_TRUE;
	}
	case F_aglUseFont:
		return GL_TRUE;
	case F_aglGetError: {
		uint32 e = p.error;
		p.error = AGL_NO_ERROR;
		return e;
	}
	case F_aglErrorString: {
		uint32 e = a[0].u;
		if (e >= AGL_BAD_ATTRIBUTE && e < AGL_BAD_ATTRIBUTE + AGL_ERROR_COUNT)
			return agl_error_addr[1 + e - AGL_BAD_ATTRIBUTE];
		return agl_error_addr[0];
	}
	case F_aglResetLibrary:
		return 0;
	}
	return 0;
}


// --- OpenGL ---

uint32 gl_call(Process &p, int f, const Arg *a)
{
	Context *c = NULL;
	if (p.current) {
		std::map<uint32, Context>::iterator i = p.contexts.find(p.current);
		if (i != p.contexts.end())
			c = &i->second;
	}

	switch (f) {
	case F_glGetError: {
		if (c == NULL)
			return GL_NO_ERROR;
		uint32 e = c->error;
		c->error = GL_NO_ERROR;
		return e;
	}
	case F_glGetString:
		if (a[0].u >= GL_VENDOR && a[0].u <= GL_EXTENSIONS)
			return strings[a[0].u - GL_VENDOR];
		if (c)
			c->error = GL_INVALID_ENUM;
		return 0;
	case F_glGetIntegerv: case F_glGetBooleanv: case F_glGetFloatv: case F_glGetDoublev: {
		int32 v[16];
		int n = get_values(c, a[0].u, v);
		if (n == 0) {
			log_note("unknown query 0x%x", a[0].u);
			if (c)
				c->error = GL_INVALID_ENUM;
			return 0;
		}
		for (int i = 0; i < n; i++) {
			uint32 dst = a[1].u;
			if (dst == 0)
				break;
			log_note("= %d", v[i]);
			if (f == F_glGetIntegerv)
				WriteMacInt32(dst + 4 * i, v[i]);
			else if (f == F_glGetBooleanv)
				WriteMacInt8(dst + i, v[i] != 0);
			else if (f == F_glGetFloatv) {
				float x = (float)v[i];
				uint32 bits;
				memcpy(&bits, &x, 4);
				WriteMacInt32(dst + 4 * i, bits);
			} else {
				double x = v[i];
				uint64 bits;
				memcpy(&bits, &x, 8);
				WriteMacInt32(dst + 8 * i, (uint32)(bits >> 32));
				WriteMacInt32(dst + 8 * i + 4, (uint32)bits);
			}
		}
		return 0;
	}
	case F_glViewport:
		if (c) {
			c->viewport[0] = a[0].u;
			c->viewport[1] = a[1].u;
			c->viewport[2] = a[2].u;
			c->viewport[3] = a[3].u;
		}
		return 0;
	case F_glEnable:
		if (c)
			c->enabled.insert(a[0].u);
		return 0;
	case F_glDisable:
		if (c)
			c->enabled.erase(a[0].u);
		return 0;
	case F_glIsEnabled:
		return c && c->enabled.count(a[0].u) ? GL_TRUE : GL_FALSE;
	case F_glGenLists: {
		uint32 first = next_list;
		next_list += a[0].u;
		return a[0].u ? first : 0;
	}
	case F_glGenTextures:
		for (uint32 i = 0; i < a[0].u && a[1].u; i++)
			WriteMacInt32(a[1].u + 4 * i, next_texture++);
		return 0;
	case F_glAreTexturesResident:
		return GL_TRUE;
	}
	return 0;
}

uint32 reserve_string(const char *s)
{
	const uint32 size = (uint32)strlen(s) + 1;
	uint32 addr = SheepMem::Reserve(size);
	Host2Mac_memcpy(addr, s, size);
	return addr;
}

}	// namespace


/*
 *  Set up
 */

void GLInit(void)
{
	// The library jumps here with r12 set; the native op returns to the caller
	entry_code = SheepMem::ReserveProc(4);
	WriteMacInt32(entry_code, NativeOpcode(NATIVE_OPENGL));

	handle_base = SheepMem::Reserve(HANDLE_SIZE * HANDLE_COUNT);
	Mac_memset(handle_base, 0, HANDLE_SIZE * HANDLE_COUNT);
	for (uint32 i = HANDLE_COUNT; i > 0; i--)
		free_handles.push_back(handle_base + HANDLE_SIZE * (i - 1));

	strings[0] = reserve_string(vendor_string);
	strings[1] = reserve_string(renderer_string);
	strings[2] = reserve_string(version_string);
	// GL_EXTENSIONS in the environment replaces the extension string, to
	// trace what an application does when an extension is offered
	const char *extensions = getenv("GL_EXTENSIONS");
	strings[3] = reserve_string(extensions ? extensions : extensions_string);
	agl_error_addr[0] = reserve_string("no error");
	for (int i = 0; i < AGL_ERROR_COUNT; i++)
		agl_error_addr[i + 1] = reserve_string(agl_error_strings[i]);

	const char *path = getenv("GL_LOG");
	if (path && *path) {
		log_file = fopen(path, "w");
		// Line by line, so the trace is complete when the guest stops calling
		if (log_file)
			setvbuf(log_file, NULL, _IOLBF, 0);
		const char *max = getenv("GL_LOG_MAX");
		log_max = max ? atol(max) : 200000;
	}
}

uint32 GLEntry(void)
{
	// Zero makes the library fail to load, as if OpenGL were not installed
	if (!PrefsFindBool("opengl"))
		return 0;
	return entry_code;
}


/*
 *  A call from the guest
 */

uint32 GLDispatch(uint32 index, const GLCall &call)
{
	if (index == F_INIT) {
		processes[call.toc] = Process();
		if (log_file)
			fprintf(log_file, "== library loaded for the application with data at 0x%08x\n", call.toc);
		return 0;
	}
	if (index == F_TERM) {
		std::map<uint32, Process>::iterator i = processes.find(call.toc);
		if (i != processes.end()) {
			Process &p = i->second;
			for (std::map<uint32, PixelFormat>::iterator k = p.formats.begin(); k != p.formats.end(); ++k)
				free_handle(k->first);
			for (std::map<uint32, Context>::iterator k = p.contexts.begin(); k != p.contexts.end(); ++k)
				free_handle(k->first);
			for (std::set<uint32>::iterator k = p.renderer_infos.begin(); k != p.renderer_infos.end(); ++k)
				free_handle(*k);
			processes.erase(i);
		}
		if (log_file) {
			log_counts("at unload");
			fprintf(log_file, "== library unloaded for the application with data at 0x%08x\n", call.toc);
			fflush(log_file);
		}
		return 0;
	}
	if (index >= F_COUNT)
		return 0;

	const Function &fn = functions[index];
	Arg a[MAX_ARGS];
	int n = decode_args(fn.args, call, a);
	counts[index]++;

	const bool agl = fn.name[0] == 'a';
	logging = log_file && (agl || log_lines < log_max);
	if (logging) {
		char line[512], val[64];
		int len = snprintf(line, sizeof(line), "%s(", fn.name);
		for (int i = 0; i < n && len < (int)sizeof(line) - 80; i++) {
			format_value(val, sizeof(val), fn.args[i], a[i].u, a[i].d);
			len += snprintf(line + len, sizeof(line) - len, "%s%s", i ? ", " : "", val);
		}
		fprintf(log_file, "%s)\n", line);
		if (++log_lines == log_max)
			fprintf(log_file, "== log limit reached: from here on only agl calls\n");
	}

	Process &p = processes[call.toc];
	uint32 r = agl ? agl_call(p, index, a) : gl_call(p, index, a);

	if (logging && fn.ret != 'v') {
		char val[64];
		format_value(val, sizeof(val), fn.ret, r, 0);
		fprintf(log_file, "   -> %s\n", val);
	}
	return r;
}
