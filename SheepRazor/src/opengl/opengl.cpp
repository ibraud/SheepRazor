/*
 *  opengl.cpp - OpenGL for the guest, provided by the emulator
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
 *  Mac OS 9 applications call OpenGL 1.1 and AGL, Apple's glue between
 *  OpenGL and QuickDraw windows, through a library named OpenGLLibrary.
 *  Ours forwards every call here (see opengl.h).
 *
 *  Here are the AGL objects (pixel formats, renderer information,
 *  contexts), the way a context's picture gets into the guest's window,
 *  and a log of every call when the environment variable GL_LOG names a
 *  file. OpenGL itself is in gl_context.cpp.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "thunks.h"
#include "prefs.h"
#include "video.h"
#include "opengl.h"
#include "gl_context.h"
#include "agl_font.h"
#include "../gpu/gpu.h"
#include "gl_pixels.h"
#include "row_bands.h"

#include <atomic>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <set>
#include <vector>

#define DEBUG 0
#include "debug.h"

namespace {

using namespace gl;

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

static_assert(sizeof(functions) / sizeof(functions[0]) == F_COUNT, "gl_functions.inc is numbered from 0 without gaps");

const int MAX_ARGS = 16;


// --- Names and values from the OpenGL and AGL headers ---

enum {
	GL_FALSE = 0, GL_TRUE = 1,
	GL_NO_ERROR = 0,
	GL_VENDOR = 0x1f00, GL_RENDERER = 0x1f01, GL_VERSION = 0x1f02, GL_EXTENSIONS = 0x1f03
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

// What glGetString answers. Apple's OpenGL 1.2.4 with its software renderer
// said "Apple", "Generic" and "1.1"; the renderer is ours, and the version
// is gl_context.h's gl::version_string, "1.2". The extensions are
// gl_query.cpp's.
const char *const vendor_string = "SheepRazor";
const char *const renderer_string = "SheepRazor OpenGL";

const char *const agl_error_strings[AGL_ERROR_COUNT] = {
	"invalid pixel format attribute", "invalid renderer property", "invalid pixel format",
	"invalid renderer info", "invalid context", "invalid drawable", "invalid graphics device",
	"invalid context state", "invalid numerical value", "invalid share context",
	"invalid enumerant", "invalid offscreen drawable", "invalid fullscreen drawable",
	"invalid window", "invalid pointer", "invalid code module", "memory allocation failure"
};


// --- Objects ---

// What an application asked for in aglChoosePixelFormat, as we can give it
struct PixelFormat {
	bool double_buffer = false, fullscreen = false, offscreen = false, window = true;
	bool no_recovery = false, no_match = false;	// no_match: something asked for that no renderer here has
	int32 color = 32, alpha = 0, depth = 0, stencil = 0;
	int32 accum = 0;				// Bits a component of the accumulation buffer: 16 when one is asked for
};

struct AglContext {
	PixelFormat format;
	gl::Context *gl = NULL;
	uint32 drawable = 0;			// A guest CGrafPtr
	std::set<uint32> agl_enabled;	// aglEnable
	bool agl_defaults = false;		// agl_enabled has the options that start on
	bool screen = false;			// aglSetFullScreen: the drawable is the whole screen's port
	struct {						// aglSetOffScreen: the drawable is this memory of the guest's (base 0: it is not)
		uint32 base = 0;
		int w = 0, h = 0, row_bytes = 0;
	} off;
	std::map<uint32, std::vector<int32> > agl_ints;	// aglSetInteger
	uint32 frames = 0;
	bool swap_waits = false;		// Its window was drawn into before a picture went in: swaps wait for the picture
	int calm = 0;					// Swaps in a row since then that found the window as the last picture left it
	uint32 calm_vbl = 0;			// The VBL count when the window last changed
	struct {						// The window's pixels, as a swap found them or a picture left them
		uint8 *top = NULL;			// The first one; NULL: none taken
		int row_bytes = 0, width = 0, rows = 0;
		std::vector<uint8> pixels;
	} taken;
};

// The state of one application that uses the library: each gets its own
// copy of the library's data section, so its r2 tells them apart
struct Process {
	bool loaded = false;			// Its library gave our layout number when it loaded
	uint32 current = 0;				// Current context
	uint32 error = AGL_NO_ERROR;	// aglGetError
	std::map<uint32, PixelFormat> formats;
	std::map<uint32, AglContext> contexts;
	std::set<uint32> renderer_infos;
	gl::Shared *shared = NULL;		// Textures, which all its contexts share
};

std::map<uint32, Process> processes;
// The process of the last call, when its library loaded with our layout:
// most calls come from the same one. Forgotten when a library loads or unloads.
uint32 recent_toc = 0;
Process *recent = NULL;

// The guest sees our objects as pointers. It never looks inside them, but
// they point into guest memory so that a stray access does no harm.
const uint32 HANDLE_SIZE = 16, HANDLE_COUNT = 256;
uint32 handle_base = 0;
std::vector<uint32> free_handles;

uint32 entry_code = 0;				// The native routine the library jumps to
uint32 strings[4];					// GL_VENDOR to GL_EXTENSIONS in guest memory
uint32 agl_error_addr[AGL_ERROR_COUNT + 2];	// aglErrorString in guest memory: no error, the errors, no such code
uint32 device_list = 0;				// aglDevicesOfPixelFormat's answer in guest memory: one GDHandle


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

AglContext *find_context(Process &p, uint32 ctx)
{
	std::map<uint32, AglContext>::iterator i = p.contexts.find(ctx);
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

// --- The window a context draws in ---

// A guest CGrafPort as far as we need it, in its local coordinates
struct Port {
	uint32 base;					// Pixels of 'bounds'
	int row_bytes, pixel_size;
	int bt, bl, bb, br;				// The pixel map's bounds
	int pt, pl, pb, pr;				// The port's rectangle
	uint32 vis_rgn, clip_rgn;		// Region handles
};

bool in_ram(uint32 addr, uint32 size)
{
	return addr >= RAMBase && addr - RAMBase < RAMSize && size <= RAMSize - (addr - RAMBase);
}

bool read_port(uint32 port, Port &o)
{
	if (port == 0 || !in_ram(port, 32))
		return false;
	if ((ReadMacInt16(port + 6) & 0xc000) != 0xc000) {
		Missing("drawing in a black and white GrafPort");
		return false;
	}
	const uint32 pmh = ReadMacInt32(port + 2);
	if (!in_ram(pmh, 4))
		return false;
	const uint32 pm = ReadMacInt32(pmh);
	if (!in_ram(pm, 34))
		return false;
	o.base = ReadMacInt32(pm);
	o.row_bytes = ReadMacInt16(pm + 4) & 0x3fff;
	o.bt = (int16)ReadMacInt16(pm + 6); o.bl = (int16)ReadMacInt16(pm + 8);
	o.bb = (int16)ReadMacInt16(pm + 10); o.br = (int16)ReadMacInt16(pm + 12);
	o.pixel_size = ReadMacInt16(pm + 32);
	o.pt = (int16)ReadMacInt16(port + 16); o.pl = (int16)ReadMacInt16(port + 18);
	o.pb = (int16)ReadMacInt16(port + 20); o.pr = (int16)ReadMacInt16(port + 22);
	o.vis_rgn = ReadMacInt32(port + 24);
	o.clip_rgn = ReadMacInt32(port + 28);
	return true;
}

// Whether the guest's pixels are there for us to write: in its RAM or
// on the screen
bool writable(uint32 addr, uint32 size)
{
	if (in_ram(addr, size))
		return true;
	const VideoInfo &vi = VModes[cur_mode];
	const uint32 screen_size = vi.viRowBytes * vi.viYsize;
	return addr >= screen_base && addr - screen_base < screen_size && size <= screen_size - (addr - screen_base);
}

// A QuickDraw region's bytes (gl_pixels.h reads them), or NULL where there
// is no region to go by
const uint8 *region_bytes(uint32 rgn_handle, int &size)
{
	size = 0;
	if (rgn_handle == 0 || !in_ram(rgn_handle, 4))
		return NULL;
	const uint32 rgn = ReadMacInt32(rgn_handle);
	if (rgn == 0 || !in_ram(rgn, 10))
		return NULL;
	size = ReadMacInt16(rgn);
	if (!in_ram(rgn, size))
		return NULL;
	return Mac2HostAddr(rgn);
}

// The context's drawable: its window's port or, with AGL_BUFFER_RECT
// enabled and set, the rectangle of it that the option names, whose x and
// y are from the port's bottom left (as Apple's 1.2.4 has them). The
// port's rectangle (pl, pt, pr, pb) is where the picture goes.
bool drawable_port(const AglContext &c, Port &port)
{
	if (!read_port(c.drawable, port))
		return false;
	if (!c.agl_enabled.count(AGL_BUFFER_RECT))
		return true;
	const std::map<uint32, std::vector<int32> >::const_iterator i = c.agl_ints.find(AGL_BUFFER_RECT);
	if (i == c.agl_ints.end() || i->second.size() < 4)
		return true;
	const std::vector<int32> &v = i->second;
	// A rectangle of no size, or of numbers no window has, is not one
	if (v[2] <= 0 || v[3] <= 0 || v[2] > 16384 || v[3] > 16384 || v[0] < -16384 || v[0] > 16384 || v[1] < -16384 || v[1] > 16384)
		return true;
	port.pl += v[0];
	port.pr = port.pl + v[2];
	port.pb -= v[1];
	port.pt = port.pb - v[3];
	return true;
}

// Make the context's drawing size its drawable's
void track_size(AglContext &c)
{
	Port port;
	if (!c.gl || !drawable_port(c, port))
		return;
	const int w = port.pr - port.pl, h = port.pb - port.pt;
	int cw, ch;
	gl::ContextGetSize(c.gl, cw, ch);
	if (w != cw || h != ch) {
		log_note("drawable is %dx%d", w, h);
		gl::ContextSetSize(c.gl, w, h);
	}
}

std::vector<uint32> picture;
std::vector<uint8> mask;

// --- Gamma ---

// A Mac's video card showed everything through the gamma ramp programs set,
// and games set bright ones. Here only what OpenGL draws goes through it
// (preference "glgamma", on by default), and only through how far the ramp
// is from the one the Mac had before any program used OpenGL: a program that
// sets no ramp looks like the desktop around it. Black stays black.
// Where the host shows the whole frame through the ramp (video_gamma_shown,
// prefs item "gamma"), OpenGL's pixels go into the frame as they are, and
// "glgamma" changes nothing.
uint8 gamma_base[3][256];		// The Mac's own ramp
uint8 gamma_ramp[3][256];		// What OpenGL's pixels go through
bool gamma_on = false;

// Where in 'base' the value 'v' is, for entry 'i' of a ramp
int gamma_invert(const uint8 *base, int v, int i)
{
	if (base[i] == v)
		return i;
	int j = 0;
	while (j < 256 && base[j] < v)
		j++;
	if (j == 256)
		return 255;
	if (base[j] == v) {			// A flat run of v: the end nearer i
		int k = j;
		while (k < 255 && base[k + 1] == v)
			k++;
		return i < j ? j : k;
	}
	if (j == 0)
		return 0;
	return (int)(j - 1 + (double)(v - base[j - 1]) / (base[j] - base[j - 1]) + 0.5);
}

// Where the picture (w by h) goes in the window: the part inside the pixel
// map, and the guest address of its top left pixel
bool place(const Port &port, int w, int h, gl_pixels::Rect &b, uint32 &first)
{
	const int bytes = port.pixel_size / 8;
	int x0 = 0, x1 = w, y0 = 0, y1 = h;
	if (port.pl + x0 < port.bl) x0 = port.bl - port.pl;
	if (port.pl + x1 > port.br) x1 = port.br - port.pl;
	if (port.pt + y0 < port.bt) y0 = port.bt - port.pt;
	if (port.pt + y1 > port.bb) y1 = port.bb - port.pt;
	if (x0 >= x1 || y0 >= y1)
		return false;
	first = port.base + (port.pt + y0 - port.bt) * port.row_bytes + (port.pl + x0 - port.bl) * bytes;
	const uint32 last = port.base + (port.pt + y1 - 1 - port.bt) * port.row_bytes + (port.pl + x1 - port.bl) * bytes;
	if (port.base == 0 || !writable(first, last - first)) {
		Note("window pixels at 0x%08x are not where we can write them", first);
		return false;
	}
	b.x0 = x0; b.y0 = y0; b.x1 = x1; b.y1 = y1;
	return true;
}

// The window as the picture goes into it
bool read_window(const AglContext &c, Port &port)
{
	if (!c.gl || !drawable_port(c, port))
		return false;
	if (port.pixel_size != 32 && port.pixel_size != 16) {
		Missing("drawing in windows of fewer than thousands of colours");
		return false;
	}
	return true;
}

// --- Swaps that do not wait for the GPU ---
//
// A swap has to wait for the GPU to draw the frame and for the picture to
// come back from it: about 1.3 ms a frame in the Quake III demo, with the
// emulator idle. Instead, when it can, aglSwapBuffers takes a copy of the
// window's pixels, sends the read-back to the GPU and returns. The picture
// goes into the window at the program's next call into the library, when
// the GPU has usually finished; a program that makes no call gets it at the
// next VBL interrupt, and a gamma change puts it in first. Either way it
// lands in the guest's pixels a little later than it did, after the swap
// returned. A glFlush to the front buffer goes the same way; a glFinish
// waits, as it has to (OpenGL 1.2.1, section 5.5).
//
// Anything drawn into the window in between, by the program or by the
// system (a menu, a drag outline, the pointer), came after the swap and
// stays on top: the picture goes only into pixels that still equal the
// copy. A pixel drawn with the value it already had cannot be told apart,
// and gets the picture.
//
// That matters for a program that draws over its window after every swap,
// text over a game say: from its second frame on, it draws the values the
// copy already holds. So once a picture has had to leave pixels alone,
// that context's swaps wait for the picture again. They return early again
// once the window has stayed as the pictures left it for CALM_SWAPS swaps
// in a row and CALM_VBLS VBLs.
//
// A picture whose window moved, went, or changed its regions before it
// went in is dropped; the next swap's goes in. Only a window that nothing
// covers (both regions rectangles) and whose size the context already has
// is drawn this way, and only when the video driver calls GLVBL().
// GL_SWAP_WAIT=1 makes every swap wait.

const int CALM_SWAPS = 30, CALM_VBLS = 30;

// The pixels of a picture (w by h) in its window, where the window shows,
// when both regions are rectangles: 'rows' rows of 'width' bytes from
// 'top', which shows the picture's pixel (x, y)
struct Placement {
	uint8 *top;
	int row_bytes, width, rows, x, y;
};

struct Deferred {
	AglContext *c = NULL;			// The context whose picture is on its way; NULL: none
	Port port;						// Its window at the swap
	int rgn_size[2];				// The window's visible and clip regions then
	uint8 rgn[2][10];
	Placement at;					// Where the picture goes
};
Deferred deferred;

bool vbl_seen = false;				// The video driver calls GLVBL()
uint32 vbl_count = 0;
bool swap_wait = false;				// GL_SWAP_WAIT
enum { BY_CALL, BY_VBL, BY_GAMMA };
uint64 swaps_waited, swaps_sent, delivered[3], dropped, merged, pixels_kept, to_wait, re_armed;
std::vector<uint8> merge_room;
row_bands::Pool *const merge_pool = new row_bands::Pool;		// Kept for the process's life
std::atomic<uint32> pictures_written(0);	// For GLPicturesWritten(), read by other threads

void log_swaps()
{
	if (log_file)
		fprintf(log_file, "-- swaps: %llu waited for the picture, %llu did not; it went in at a call %llu times,"
			" at a VBL %llu, at a gamma change %llu, and was dropped %llu times; %llu pictures left %llu pixels"
			" to the guest; swaps went back to waiting %llu times and stopped %llu times\n",
			(unsigned long long)swaps_waited, (unsigned long long)swaps_sent,
			(unsigned long long)delivered[BY_CALL], (unsigned long long)delivered[BY_VBL],
			(unsigned long long)delivered[BY_GAMMA], (unsigned long long)dropped,
			(unsigned long long)merged, (unsigned long long)pixels_kept,
			(unsigned long long)to_wait, (unsigned long long)re_armed);
}

// A region that is a rectangle (or none) as size and bytes; false for
// other shapes
bool rect_region(uint32 handle, int &size, uint8 *bytes)
{
	const uint8 *r = region_bytes(handle, size);
	if (!r) {
		size = 0;
		return true;
	}
	if (size > 10)
		return false;
	memcpy(bytes, r, size);
	return true;
}

bool same_port(const Port &a, const Port &b)
{
	return a.base == b.base && a.row_bytes == b.row_bytes && a.pixel_size == b.pixel_size
		&& a.bt == b.bt && a.bl == b.bl && a.bb == b.bb && a.br == b.br
		&& a.pt == b.pt && a.pl == b.pl && a.pb == b.pb && a.pr == b.pr
		&& a.vis_rgn == b.vis_rgn && a.clip_rgn == b.clip_rgn;
}

bool placement(const Port &port, int w, int h, Placement &p)
{
	gl_pixels::Rect b, r;
	uint32 first;
	if (w <= 0 || h <= 0 || !place(port, w, h, b, first))
		return false;
	int vis_size, clip_size;
	const uint8 *vis = region_bytes(port.vis_rgn, vis_size);
	const uint8 *clip = region_bytes(port.clip_rgn, clip_size);
	if (!gl_pixels::rect_part(b, vis, vis_size, clip, clip_size, port.pl, port.pt, w, h, r) || r.x0 >= r.x1 || r.y0 >= r.y1)
		return false;
	const int bytes = port.pixel_size / 8;
	p.top = Mac2HostAddr(first) + (r.y0 - b.y0) * port.row_bytes + (r.x0 - b.x0) * bytes;
	p.row_bytes = port.row_bytes;
	p.width = (r.x1 - r.x0) * bytes;
	p.rows = r.y1 - r.y0;
	p.x = r.x0;
	p.y = r.y0;
	return true;
}

bool same_placement(const Placement &a, const Placement &b)
{
	return a.top == b.top && a.row_bytes == b.row_bytes && a.width == b.width && a.rows == b.rows && a.x == b.x && a.y == b.y;
}

// Whether the context holds a copy of the window's pixels at p
bool taken_at(const AglContext &c, const Placement &p)
{
	return c.taken.top && c.taken.top == p.top && c.taken.row_bytes == p.row_bytes
		&& c.taken.width == p.width && c.taken.rows == p.rows;
}

// A copy of the window's pixels at p
void take(AglContext &c, const Placement &p)
{
	c.taken.top = p.top;
	c.taken.row_bytes = p.row_bytes;
	c.taken.width = p.width;
	c.taken.rows = p.rows;
	c.taken.pixels.resize((size_t)p.width * p.rows);
	for (int y = 0; y < p.rows; y++)
		memcpy(&c.taken.pixels[(size_t)y * p.width], p.top + y * p.row_bytes, p.width);
}

// Whether the window's pixels still equal the copy
bool same_as_taken(const AglContext &c)
{
	for (int y = 0; y < c.taken.rows; y++)
		if (memcmp(c.taken.top + y * c.taken.row_bytes, &c.taken.pixels[(size_t)y * c.taken.width], c.taken.width) != 0)
			return false;
	return true;
}

gl_pixels::Writer writer_for(const Port &port)
{
	const bool through_gamma = gamma_on && !video_gamma_shown && PrefsFindBool("glgamma");
	return gl_pixels::Writer(port.pixel_size / 8, through_gamma ? &gamma_ramp[0][0] : NULL);
}

// The context's picture, w by h, read back: in the GPU's own buffer where
// that can be had (mapped is set: give it back with ContextReadUnmap()),
// or else copied into 'picture'. NULL if there is none. SS_GL_READ=copy
// always copies, as before.
const uint32 *read_picture(AglContext &c, int w, int h, bool &mapped)
{
	static const bool copy = getenv("SS_GL_READ") && strcmp(getenv("SS_GL_READ"), "copy") == 0;
	const uint32 *p = copy ? NULL : gl::ContextReadMap(c.gl);
	mapped = p != NULL;
	if (p)
		return p;
	picture.resize(w * h);
	return gl::ContextRead(c.gl, &picture[0]) ? &picture[0] : NULL;
}

// AGL_SWAP_RECT, when it is enabled and set: the part of the picture (w by
// h) a swap puts into the window. Its x and y are from the picture's
// bottom left, as Apple's 1.2.4 has them.
bool swap_rect(const AglContext &c, int w, int h, gl_pixels::Rect &r)
{
	if (!c.agl_enabled.count(AGL_SWAP_RECT))
		return false;
	const std::map<uint32, std::vector<int32> >::const_iterator i = c.agl_ints.find(AGL_SWAP_RECT);
	if (i == c.agl_ints.end() || i->second.size() < 4)
		return false;
	const std::vector<int32> &v = i->second;
	// 64 bits: the numbers are the program's
	const int64 x0 = v[0], x1 = x0 + v[2], y1 = (int64)h - v[1], y0 = y1 - v[3];
	r.x0 = (int)(x0 < 0 ? 0 : x0 > w ? w : x0);
	r.x1 = (int)(x1 < 0 ? 0 : x1 > w ? w : x1);
	r.y0 = (int)(y0 < 0 ? 0 : y0 > h ? h : y0);
	r.y1 = (int)(y1 < 0 ? 0 : y1 > h ? h : y1);
	return true;
}

// Read the context's picture and put it into the window 'port', where the
// window shows
void put_picture(AglContext &c, const Port &port)
{
	int w, h;
	gl::ContextGetSize(c.gl, w, h);
	const uint64 stats_read = VideoStatsNow();
	bool mapped = false;
	const uint32 *pixels = w > 0 && h > 0 ? read_picture(c, w, h, mapped) : NULL;
	if (!pixels)
		return;
	VideoStatsGLRead(stats_read);
	gl_pixels::Rect b;
	uint32 first;
	bool any = place(port, w, h, b, first);
	gl_pixels::Rect only;
	if (any && swap_rect(c, w, h, only)) {
		// The part of b inside the rectangle, and where its top left is in the window
		const gl_pixels::Rect was = b;
		if (b.x0 < only.x0) b.x0 = only.x0;
		if (b.y0 < only.y0) b.y0 = only.y0;
		if (b.x1 > only.x1) b.x1 = only.x1;
		if (b.y1 > only.y1) b.y1 = only.y1;
		any = b.x0 < b.x1 && b.y0 < b.y1;
		first += (b.y0 - was.y0) * port.row_bytes + (b.x0 - was.x0) * (port.pixel_size / 8);
	}
	if (!any) {
		if (mapped)
			gl::ContextReadUnmap(c.gl);
		return;
	}

	const gl_pixels::Writer writer = writer_for(port);
	int vis_size, clip_size;
	const uint8 *vis = region_bytes(port.vis_rgn, vis_size);
	const uint8 *clip = region_bytes(port.clip_rgn, clip_size);
	const uint64 stats_write = VideoStatsNow();
	VideoFrameWriteBegin();
	gl_pixels::put(pixels, w, h, b, Mac2HostAddr(first), port.row_bytes,
		vis, vis_size, clip, clip_size, port.pl, port.pt, writer, mask);
	VideoFrameWriteEnd(stats_write);
	if (mapped)
		gl::ContextReadUnmap(c.gl);
	pictures_written.fetch_add(1, std::memory_order_relaxed);
}

// The picture a swap sent for goes into its window, into the pixels the
// guest has not drawn on since
void deliver(int by)
{
	AglContext &c = *deferred.c;
	deferred.c = NULL;
	Port port;
	int w = 0, h = 0, size[2];
	uint8 rgn[2][10];
	Placement p;
	if (c.gl)
		gl::ContextGetSize(c.gl, w, h);
	bool same = read_window(c, port) && same_port(port, deferred.port)
		&& rect_region(port.vis_rgn, size[0], rgn[0]) && rect_region(port.clip_rgn, size[1], rgn[1])
		&& size[0] == deferred.rgn_size[0] && size[1] == deferred.rgn_size[1]
		&& memcmp(rgn[0], deferred.rgn[0], size[0]) == 0 && memcmp(rgn[1], deferred.rgn[1], size[1]) == 0
		&& placement(port, w, h, p) && same_placement(p, deferred.at) && taken_at(c, p);
	bool mapped = false;
	const uint32 *pixels = NULL;
	if (w > 0 && h > 0) {
		const uint64 stats_read = VideoStatsNow();
		pixels = read_picture(c, w, h, mapped);		// Also finishes a read-back that is dropped
		if (!pixels)
			same = false;
		else
			VideoStatsGLRead(stats_read);
	}
	if (!same) {
		if (mapped)
			gl::ContextReadUnmap(c.gl);
		dropped++;
		c.taken.top = NULL;
		return;
	}

	const gl_pixels::Writer writer = writer_for(port);
	const uint64 stats_write = VideoStatsNow();
	VideoFrameWriteBegin();
	size_t kept = 0;
	const int merge_n = p.width / writer.pixel_bytes();
	const int merge_threads = row_bands::threads_wanted();
	if (merge_threads > 1 && (int64)merge_n * p.rows >= 128 * 1024) {
		// SS_ROW_THREADS: in bands on several threads; each row is merged as before
		struct Bands { const uint32 *src; int w, n; uint8 *dst; int row_bytes; const uint8 *before; size_t width;
			const gl_pixels::Writer *wr; std::atomic<size_t> kept; };
		Bands b = { &pixels[p.y * w + p.x], w, merge_n, p.top, (int)p.row_bytes, &c.taken.pixels[0],
			(size_t)merge_n * writer.pixel_bytes(), &writer, {0} };
		merge_pool->run(p.rows, 32, merge_threads, [](void *ctx, int first, int n) {
			Bands &b = *(Bands *)ctx;
			std::vector<uint8> room;
			b.kept += gl_pixels::merge(b.src + (size_t)first * b.w, b.w, b.n, n, b.dst + (size_t)first * b.row_bytes, b.row_bytes,
				b.before + first * b.width, *b.wr, room);
		}, &b);
		kept = b.kept;
	} else
		kept = gl_pixels::merge(&pixels[p.y * w + p.x], w, merge_n, p.rows, p.top, p.row_bytes, &c.taken.pixels[0], writer, merge_room);
	VideoFrameWriteEnd(stats_write);
	if (mapped)
		gl::ContextReadUnmap(c.gl);
	pictures_written.fetch_add(1, std::memory_order_relaxed);
	delivered[by]++;
	if (!kept)
		return;
	merged++;
	pixels_kept += kept;
	take(c, p);						// For the next swap to compare with
	if (!c.swap_waits) {
		c.swap_waits = true;
		c.calm = 0;
		c.calm_vbl = vbl_count;
		if (to_wait++ == 0)
			fprintf(stderr, "OpenGL: a window was drawn into between a swap and its picture: its swaps wait for the picture until it stays as they leave it\n");
		log_note("%llu pixels drawn between a swap and its picture: swaps wait", (unsigned long long)kept);
	}
}

// The end of a frame: put the picture into the window, where the window
// shows. With 'wait' (glFinish) it is there when this returns.
void present(AglContext &c, bool wait = false)
{
	Port port;
	if (!read_window(c, port))
		return;

	int w, h;
	gl::ContextGetSize(c.gl, w, h);
	Deferred d;
	Placement p;
	// A swap of a rectangle waits for its picture (put_picture() cuts it)
	gl_pixels::Rect only;
	const bool can = vbl_seen && !swap_wait && !swap_rect(c, w, h, only) && w == port.pr - port.pl && h == port.pb - port.pt
		&& rect_region(port.vis_rgn, d.rgn_size[0], d.rgn[0]) && rect_region(port.clip_rgn, d.rgn_size[1], d.rgn[1])
		&& placement(port, w, h, p);

	// Swaps that wait return early again once the window stays as the
	// pictures leave it
	if (can && c.swap_waits && taken_at(c, p)) {
		if (!same_as_taken(c)) {
			c.calm = 0;
			c.calm_vbl = vbl_count;
		} else if (++c.calm >= CALM_SWAPS && vbl_count - c.calm_vbl >= (uint32)CALM_VBLS) {
			c.swap_waits = false;
			re_armed++;
			log_note("window unchanged for %d swaps and %u VBLs: swaps return early again", c.calm, vbl_count - c.calm_vbl);
		}
	}

	// The swap returns before the picture is back, if it can
	if (can && !wait && !c.swap_waits && gl::ContextReadLater(c.gl)) {
		if (swaps_sent++ == 0)
			fprintf(stderr, "OpenGL: swaps return before the picture is read back; it goes into the window at the next call or VBL\n");
		take(c, p);
		d.c = &c;
		d.port = port;
		d.at = p;
		deferred = d;
		return;
	}
	swaps_waited++;
	put_picture(c, port);
	if (can && c.swap_waits)
		take(c, p);					// For the next swap to compare with
	else
		c.taken.top = NULL;
}

void destroy_context(AglContext &c)
{
	if (deferred.c == &c)
		deferred.c = NULL;
	gl::ContextDelete(c.gl);
	c.gl = NULL;
}

void destroy_process(Process &p)
{
	for (std::map<uint32, PixelFormat>::iterator k = p.formats.begin(); k != p.formats.end(); ++k)
		free_handle(k->first);
	for (std::map<uint32, AglContext>::iterator k = p.contexts.begin(); k != p.contexts.end(); ++k) {
		destroy_context(k->second);
		free_handle(k->first);
	}
	for (std::set<uint32>::iterator k = p.renderer_infos.begin(); k != p.renderer_infos.end(); ++k)
		free_handle(*k);
	gl::SharedDelete(p.shared);
	p = Process();
}

// --- AGL ---

// What follows an attribute in aglChoosePixelFormat's list
enum AttribKind { ATTRIB_UNKNOWN, ATTRIB_FLAG, ATTRIB_VALUE };

AttribKind attrib_kind(uint32 a)
{
	switch (a) {
	case AGL_BUFFER_SIZE: case AGL_LEVEL: case AGL_AUX_BUFFERS:
	case AGL_RED_SIZE: case AGL_GREEN_SIZE: case AGL_BLUE_SIZE: case AGL_ALPHA_SIZE:
	case AGL_DEPTH_SIZE: case AGL_STENCIL_SIZE: case AGL_PIXEL_SIZE: case AGL_RENDERER_ID:
	case AGL_ACCUM_RED_SIZE: case AGL_ACCUM_GREEN_SIZE: case AGL_ACCUM_BLUE_SIZE: case AGL_ACCUM_ALPHA_SIZE:
		return ATTRIB_VALUE;
	case AGL_ALL_RENDERERS: case AGL_RGBA: case AGL_STEREO: case AGL_MINIMUM_POLICY:
	case AGL_MAXIMUM_POLICY: case AGL_SINGLE_RENDERER: case AGL_NO_RECOVERY: case AGL_ACCELERATED:
	case AGL_CLOSEST_POLICY: case AGL_ROBUST: case AGL_BACKING_STORE: case AGL_MP_SAFE:
	case AGL_MULTISCREEN: case AGL_VIRTUAL_SCREEN: case AGL_COMPLIANT:
	case AGL_DOUBLEBUFFER: case AGL_OFFSCREEN: case AGL_FULLSCREEN: case AGL_WINDOW:
		return ATTRIB_FLAG;
	}
	return ATTRIB_UNKNOWN;
}

// An attribute with a value, as far as we can give it
void set_attrib_value(PixelFormat &f, uint32 a, int32 v)
{
	// More than there is matches nothing, as with Apple's renderer: its
	// limits were 8 bits of alpha and stencil, 32 of depth, 4 auxiliary
	// buffers and level 0
	if (a == AGL_ALPHA_SIZE) {
		f.alpha = v > 0 ? 8 : 0;
		f.no_match = f.no_match || v > 8;
	} else if (a == AGL_DEPTH_SIZE) {
		f.depth = v <= 0 ? 0 : v <= 16 ? 16 : 24;
		f.no_match = f.no_match || v > 32;
	} else if (a == AGL_STENCIL_SIZE) {
		f.stencil = v > 0 ? 8 : 0;
		f.no_match = f.no_match || v > 8;
	} else if (a >= AGL_ACCUM_RED_SIZE && a <= AGL_ACCUM_ALPHA_SIZE) {
		if (v > 0)
			f.accum = 16;
	} else if ((a == AGL_PIXEL_SIZE || a == AGL_BUFFER_SIZE) && v > 0)
		f.color = v <= 16 ? 16 : 32;
	else if (a == AGL_LEVEL)
		f.no_match = f.no_match || v != 0;
	else if (a == AGL_AUX_BUFFERS)		// Apple's has 4, and matches up to 4
		f.no_match = f.no_match || v > (int32)gl::AUX_BUFFERS;
	else if (a == AGL_RENDERER_ID)		// Ours, or Apple's software renderer's, in whose place we are
		f.no_match = f.no_match || (v != (int32)RENDERER_ID && (v & ~0xff) != 0x00020200);
}

void set_attrib_flag(PixelFormat &f, uint32 a)
{
	switch (a) {
	case AGL_DOUBLEBUFFER: f.double_buffer = true; break;
	case AGL_OFFSCREEN: f.offscreen = true; f.window = false; break;
	case AGL_FULLSCREEN: f.fullscreen = true; f.window = false; break;
	case AGL_WINDOW: f.window = true; break;
	case AGL_NO_RECOVERY: f.no_recovery = true; break;
	case AGL_STEREO: f.no_match = true; break;
	}
}

uint32 choose_pixel_format(Process &p, uint32 attribs)
{
	PixelFormat f;
	for (int n = 0; attribs && n < 64; n++) {
		uint32 a = ReadMacInt32(attribs);
		attribs += 4;
		if (a == AGL_NONE)
			break;
		switch (attrib_kind(a)) {
		case ATTRIB_VALUE: {
			int32 v = ReadMacInt32(attribs);
			attribs += 4;
			log_note("attribute %u = %d", a, v);
			set_attrib_value(f, a, v);
			break;
		}
		case ATTRIB_FLAG:
			set_attrib_flag(f, a);
			log_note("attribute %u", a);
			break;
		default:
			log_note("unknown attribute %u", a);
			p.error = AGL_BAD_ATTRIBUTE;
			return 0;
		}
	}
	// Nothing to offer: no format and no error, as Apple's
	if (f.no_match) {
		log_note("no such pixel format");
		return 0;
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
	case AGL_ACCUM_RED_SIZE: case AGL_ACCUM_GREEN_SIZE: case AGL_ACCUM_BLUE_SIZE: case AGL_ACCUM_ALPHA_SIZE:
		v = f->accum; break;
	// AGL_ALL_RENDERERS and the three policies are for aglChoosePixelFormat
	// only: here they are AGL_BAD_ATTRIBUTE, as in Apple's
	case AGL_AUX_BUFFERS: v = gl::AUX_BUFFERS; break;
	case AGL_STEREO: case AGL_LEVEL:
	case AGL_BACKING_STORE: case AGL_MULTISCREEN: case AGL_VIRTUAL_SCREEN:
		v = 0; break;
	case AGL_RGBA: case AGL_ACCELERATED: case AGL_COMPLIANT: case AGL_SINGLE_RENDERER:
	case AGL_ROBUST: case AGL_MP_SAFE:		// No fallback to need, and one thread draws
		v = 1; break;
	case AGL_NO_RECOVERY: v = f->no_recovery; break;
	// The colour bits: Apple's said 24 of 32 without alpha, and 15 of 16
	case AGL_BUFFER_SIZE: v = f->color == 16 ? 15 : 24 + f->alpha; break;
	case AGL_PIXEL_SIZE: v = f->color; break;
	case AGL_RED_SIZE: case AGL_GREEN_SIZE: case AGL_BLUE_SIZE: v = f->color == 16 ? 5 : 8; break;
	case AGL_ALPHA_SIZE: v = f->alpha; break;
	case AGL_DEPTH_SIZE: v = f->depth ? gl::DEPTH_BITS_SAID : 0; break;	// As Apple's says: see gl_context.h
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
	case AGL_ACCELERATED: case AGL_COMPLIANT: case AGL_FULLSCREEN: case AGL_WINDOW:
	case AGL_ROBUST: case AGL_MP_SAFE:
		v = 1; break;
	case AGL_OFFSCREEN:				// aglSetOffScreen
		v = 1; break;
	case AGL_BACKING_STORE: case AGL_MULTISCREEN:
		v = 0; break;
	case AGL_BUFFER_MODES: v = AGL_MONOSCOPIC_BIT | AGL_SINGLEBUFFER_BIT | AGL_DOUBLEBUFFER_BIT; break;
	case AGL_MIN_LEVEL: case AGL_MAX_LEVEL: case AGL_ACCUM_MODES: v = 0; break;
	case AGL_MAX_AUX_BUFFERS: v = gl::AUX_BUFFERS; break;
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

// The picture of a context whose drawable is memory (aglSetOffScreen) goes
// into that memory: rows from the top, each row_bytes apart, of 32-bit
// pixels (alpha where the format has it, red, green, blue) or 16-bit ones
// (5 bits each), as QuickDraw has them. Apple's software renderer drew
// straight into the memory; here the GPU draws, and the memory is brought
// up to date when the application says it is done: at glFlush, glFinish
// and aglSwapBuffers, and when the context stops being current.
void put_offscreen(AglContext &c)
{
	if (!c.gl || !c.off.base)
		return;
	const int w = c.off.w, h = c.off.h;
	picture.resize((size_t)w * h);
	if (!gl::ContextRead(c.gl, &picture[0]))
		return;
	const bool wide = c.format.color != 16;
	const uint32 alpha_mask = c.format.alpha ? 0xffffffffu : 0x00ffffffu;
	for (int y = 0; y < h; y++) {
		uint8 *q = Mac2HostAddr(c.off.base + (uint32)y * c.off.row_bytes);
		const uint32 *s = &picture[(size_t)y * w];
		for (int x = 0; x < w; x++) {
			const uint32 px = s[x] & alpha_mask;
			if (wide) {
				q[0] = px >> 24; q[1] = px >> 16; q[2] = px >> 8; q[3] = px;
				q += 4;
			} else {
				const uint32 v = ((px >> 9) & 0x7c00) | ((px >> 6) & 0x03e0) | ((px >> 3) & 0x001f);
				q[0] = v >> 8; q[1] = v;
				q += 2;
			}
		}
	}
}

// --- The agl calls, one function each ---

uint32 agl_GetVersion(Process &, int, const Arg *a)	// AGL 1.1, as Apple's library says
{
	put_int(a[0].u, 1);
	put_int(a[1].u, 1);
	return 0;
}

uint32 agl_ChoosePixelFormat(Process &p, int, const Arg *a)
{
	return choose_pixel_format(p, a[2].u);
}

uint32 agl_DestroyPixelFormat(Process &p, int, const Arg *a)
{
	if (p.formats.erase(a[0].u))
		free_handle(a[0].u);
	return 0;
}

uint32 agl_DescribePixelFormat(Process &p, int, const Arg *a)
{
	return describe_pixel_format(p, a[0].u, a[1].u, a[2].u);
}

// The one device there is a renderer for: the main one
uint32 agl_DevicesOfPixelFormat(Process &p, int, const Arg *a)
{
	if (find_format(p, a[0].u) == NULL)
		return 0;
	WriteMacInt32(device_list, ReadMacInt32(0x8a4));	// MainDevice
	put_int(a[1].u, 1);
	return device_list;
}

uint32 agl_QueryRendererInfo(Process &p, int, const Arg *)
{
	uint32 h = new_handle();
	if (h == 0)
		p.error = AGL_BAD_ALLOC;
	else
		p.renderer_infos.insert(h);
	return h;
}

uint32 agl_DestroyRendererInfo(Process &p, int, const Arg *a)
{
	if (p.renderer_infos.erase(a[0].u))
		free_handle(a[0].u);
	return 0;
}

uint32 agl_DescribeRenderer(Process &p, int, const Arg *a)
{
	return describe_renderer(p, a[0].u, a[1].u, a[2].u);
}

uint32 agl_CreateContext(Process &p, int, const Arg *a)
{
	PixelFormat *fmt = find_format(p, a[0].u);
	if (fmt == NULL)
		return 0;
	if (a[1].u && find_context(p, a[1].u) == NULL) {
		p.error = AGL_BAD_MATCH;		// "invalid share context"
		return 0;
	}
	uint32 h = new_handle();
	if (h == 0) {
		p.error = AGL_BAD_ALLOC;
		return 0;
	}
	if (p.shared == NULL)
		p.shared = gl::SharedNew();
	gl::Format gf;
	gf.double_buffer = fmt->double_buffer;
	gf.color = fmt->color;
	gf.alpha = fmt->alpha;
	gf.depth = fmt->depth;
	gf.stencil = fmt->stencil;
	gf.accum = fmt->accum;
	AglContext &c = p.contexts[h];
	c.format = *fmt;
	c.gl = gl::ContextNew(p.shared, gf);
	return h;
}

uint32 agl_DestroyContext(Process &p, int, const Arg *a)
{
	AglContext *c = find_context(p, a[0].u);
	if (c == NULL)
		return GL_FALSE;
	destroy_context(*c);
	p.contexts.erase(a[0].u);
	free_handle(a[0].u);
	if (p.current == a[0].u)
		p.current = 0;
	return GL_TRUE;
}

uint32 agl_CopyContext(Process &p, int, const Arg *a)
{
	// All of the state, whatever the mask names: Apple's copied the line
	// width for GL_ENABLE_BIT alone
	AglContext *src = find_context(p, a[0].u), *dst = find_context(p, a[1].u);
	if (src == NULL || dst == NULL)
		return GL_FALSE;
	if (src != dst && src->gl && dst->gl)
		gl::ContextCopy(dst->gl, src->gl);
	return GL_TRUE;
}

uint32 agl_UpdateContext(Process &p, int, const Arg *a)
{
	AglContext *c = find_context(p, a[0].u);
	if (c == NULL)
		return GL_FALSE;
	track_size(*c);
	return GL_TRUE;
}

uint32 agl_SetCurrentContext(Process &p, int, const Arg *a)
{
	if (a[0].u && find_context(p, a[0].u) == NULL)
		return GL_FALSE;
	if (p.current != a[0].u && p.contexts.count(p.current))
		put_offscreen(p.contexts[p.current]);
	p.current = a[0].u;
	return GL_TRUE;
}

uint32 agl_GetCurrentContext(Process &p, int, const Arg *)
{
	return p.current;
}

uint32 agl_SetDrawable(Process &p, int, const Arg *a)
{
	AglContext *c = find_context(p, a[0].u);
	if (c == NULL)
		return GL_FALSE;
	put_offscreen(*c);
	c->off.base = 0;
	c->drawable = a[1].u;
	c->screen = false;
	track_size(*c);
	return GL_TRUE;
}

uint32 agl_GetDrawable(Process &p, int, const Arg *a)
{
	AglContext *c = find_context(p, a[0].u);
	return c ? c->drawable : 0;
}

// aglSetOffScreen(ctx, width, height, rowbytes, baseaddr): the context
// draws into the guest's memory at baseaddr. The format must have been
// chosen with AGL_OFFSCREEN: with any other, Apple's refused with
// AGL_BAD_DRAWABLE and left the context with no drawable, and so here.
// Memory that is not there to write, or rows too short for the width, is
// AGL_BAD_OFFSCREEN.
uint32 agl_SetOffScreen(Process &p, int, const Arg *a)
{
	AglContext *c = find_context(p, a[0].u);
	if (c == NULL)
		return GL_FALSE;
	put_offscreen(*c);
	c->drawable = 0;
	c->screen = false;
	c->off.base = 0;
	if (!c->format.offscreen) {
		p.error = AGL_BAD_DRAWABLE;
		return GL_FALSE;
	}
	const int32 w = (int32)a[1].u, h = (int32)a[2].u, row_bytes = (int32)a[3].u;
	const int bytes = c->format.color == 16 ? 2 : 4;
	if (w <= 0 || h <= 0 || w > 2048 || h > 2048 || row_bytes < w * bytes || row_bytes > 0x4000
			|| !writable(a[4].u, (uint32)(h - 1) * row_bytes + w * bytes)) {
		p.error = AGL_BAD_OFFSCREEN;
		return GL_FALSE;
	}
	c->off.base = a[4].u;
	c->off.w = w;
	c->off.h = h;
	c->off.row_bytes = row_bytes;
	if (c->gl)
		gl::ContextSetSize(c->gl, w, h);
	return GL_TRUE;
}

// aglSetFullScreen: with a format chosen with AGL_FULLSCREEN, the drawable
// becomes the Window Manager's port, which is the whole of the screen. The
// display stays at the size it has: width, height and frequency are not
// set. Any other format is AGL_BAD_DRAWABLE, as in Apple's.
uint32 agl_SetFullScreen(Process &p, int, const Arg *a)
{
	AglContext *c = find_context(p, a[0].u);
	if (c == NULL)
		return GL_FALSE;
	if (!c->format.fullscreen) {
		p.error = AGL_BAD_DRAWABLE;
		return GL_FALSE;
	}
	put_offscreen(*c);
	c->off.base = 0;
	c->drawable = ReadMacInt32(0xd2c);		// WMgrCPort
	c->screen = true;
	track_size(*c);
	int w, h;
	gl::ContextGetSize(c->gl, w, h);
	if ((a[1].u && (int32)a[1].u != w) || (a[2].u && (int32)a[2].u != h))
		Missing("aglSetFullScreen with another size than the screen's");
	return GL_TRUE;
}

// There is one virtual screen
uint32 agl_SetVirtualScreen(Process &p, int, const Arg *a)
{
	if (find_context(p, a[0].u) == NULL)
		return GL_FALSE;
	if (a[1].u != 0) {
		p.error = AGL_BAD_VALUE;
		return GL_FALSE;
	}
	return GL_TRUE;
}

// aglConfigure: the three settings of AGL 1.2, none of which has anything
// to do here
uint32 agl_Configure(Process &p, int, const Arg *a)
{
	enum { AGL_FORMAT_CACHE_SIZE = 501, AGL_CLEAR_FORMAT_CACHE = 502, AGL_RETAIN_RENDERERS = 503 };
	if (a[0].u < AGL_FORMAT_CACHE_SIZE || a[0].u > AGL_RETAIN_RENDERERS) {
		p.error = AGL_BAD_ENUM;
		return GL_FALSE;
	}
	return GL_TRUE;
}

// aglUseFont(ctx, font, face, size, first, count, base): display lists
// base to base + count - 1, each the glBitmap of one character of the
// font from 'first' on, which draws it at the raster position and moves
// the position by its width. The guest's QuickDraw draws the characters
// (agl_font.cpp).
uint32 agl_UseFont(Process &p, int, const Arg *a)
{
	AglContext *c = find_context(p, a[0].u);
	if (c == NULL)
		return GL_FALSE;
	const int32 first = (int32)a[4].u, count = (int32)a[5].u;
	// No lists for a count that is none, and no error, as in Apple's
	if (count <= 0 || !c->gl)
		return GL_TRUE;
	if (first < 0 || count > 0x10000) {
		p.error = AGL_BAD_VALUE;
		return GL_FALSE;
	}
	std::vector<agl_font::Glyph> glyphs;
	if (!agl_font::Glyphs((int32)a[1].u, (int32)a[2].u, (int32)a[3].u, first, count, glyphs)) {
		p.error = AGL_BAD_VALUE;
		return GL_FALSE;
	}
	for (int32 i = 0; i < count; i++) {
		const agl_font::Glyph &g = glyphs[i];
		gl::ContextBitmapList(c->gl, a[6].u + i, g.w, g.h, (float)g.xorig, (float)g.yorig, (float)g.xmove, 0,
			g.bits.empty() ? NULL : &g.bits[0]);
	}
	return GL_TRUE;
}

uint32 agl_SwapBuffers(Process &p, int, const Arg *a)
{
	AglContext *c = find_context(p, a[0].u);
	if (c == NULL)
		return 0;
	if (c->off.base) {
		put_offscreen(*c);
		return 0;
	}
	present(*c);
	track_size(*c);
	if ((++c->frames % 100) == 0) {
		char when[32];
		snprintf(when, sizeof(when), "at frame %u", c->frames);
		log_counts(when);
		log_swaps();
	}
	return 0;
}

// The context options, as Apple's AGL 1.2 took them: which of aglEnable,
// aglIsEnabled, aglSetInteger and aglGetInteger each is for (the others
// are AGL_BAD_ENUM), and whether it starts enabled
enum { OPT_ENABLE = 1, OPT_IS_ENABLED = 2, OPT_SET = 4, OPT_GET = 8, OPT_ON = 16 };
enum { AGL_FS_CAPTURE_SINGLE = 255 };

int option_uses(uint32 pname)
{
	switch (pname) {
	case AGL_SWAP_RECT: case AGL_BUFFER_RECT: return OPT_ENABLE | OPT_IS_ENABLED | OPT_SET | OPT_GET;
	case AGL_SWAP_LIMIT: case AGL_SWAP_INTERVAL: case AGL_COLORMAP_ENTRY: return OPT_SET | OPT_GET;
	case AGL_COLORMAP_TRACKING: case AGL_RASTERIZATION: case AGL_FS_CAPTURE_SINGLE:
		return OPT_ENABLE | OPT_IS_ENABLED | OPT_ON;
	case AGL_STATE_VALIDATION: return OPT_ENABLE | OPT_IS_ENABLED;
	case AGL_CLIP_REGION: return OPT_ENABLE | OPT_SET | OPT_GET;
	}
	return 0;
}

// The context, if it is one and the option is for this use
AglContext *option_context(Process &p, uint32 ctx, uint32 pname, int use)
{
	AglContext *c = find_context(p, ctx);
	if (c == NULL)
		return NULL;
	if (!(option_uses(pname) & use)) {
		p.error = AGL_BAD_ENUM;
		return NULL;
	}
	if (!c->agl_defaults) {
		c->agl_enabled.insert(AGL_COLORMAP_TRACKING);
		c->agl_enabled.insert(AGL_RASTERIZATION);
		c->agl_enabled.insert(AGL_FS_CAPTURE_SINGLE);
		c->agl_defaults = true;
	}
	return c;
}

uint32 agl_EnableDisable(Process &p, int f, const Arg *a)
{
	AglContext *c = option_context(p, a[0].u, a[1].u, OPT_ENABLE);
	if (c == NULL)
		return GL_FALSE;
	if (f == F_aglEnable)
		c->agl_enabled.insert(a[1].u);
	else
		c->agl_enabled.erase(a[1].u);
	if (a[1].u == AGL_BUFFER_RECT)
		track_size(*c);
	return GL_TRUE;
}

uint32 agl_IsEnabled(Process &p, int, const Arg *a)
{
	AglContext *c = option_context(p, a[0].u, a[1].u, OPT_IS_ENABLED);
	return c && c->agl_enabled.count(a[1].u) ? GL_TRUE : GL_FALSE;
}

uint32 agl_SetInteger(Process &p, int, const Arg *a)
{
	AglContext *c = option_context(p, a[0].u, a[1].u, OPT_SET);
	if (c == NULL)
		return GL_FALSE;
	std::vector<int32> &v = c->agl_ints[a[1].u];
	v.resize(agl_int_count(a[1].u));
	for (size_t i = 0; i < v.size(); i++) {
		v[i] = a[2].u ? ReadMacInt32(a[2].u + 4 * (uint32)i) : 0;
		log_note("value %d", v[i]);
	}
	if (a[1].u == AGL_SWAP_INTERVAL)		// Kept in a byte: -1 reads back as 255
		v[0] &= 0xff;
	if (a[1].u == AGL_BUFFER_RECT)
		track_size(*c);
	return GL_TRUE;
}

uint32 agl_GetInteger(Process &p, int, const Arg *a)
{
	AglContext *c = option_context(p, a[0].u, a[1].u, OPT_GET);
	if (c == NULL)
		return GL_FALSE;
	if (a[1].u == AGL_COLORMAP_ENTRY)		// Colour index contexts are not here: nothing to give
		return GL_TRUE;
	std::vector<int32> v(agl_int_count(a[1].u), 0);
	std::map<uint32, std::vector<int32> >::iterator i = c->agl_ints.find(a[1].u);
	if (i != c->agl_ints.end())
		v = i->second;
	for (size_t k = 0; k < v.size(); k++)
		put_int(a[2].u ? a[2].u + 4 * (uint32)k : 0, v[k]);
	return GL_TRUE;
}

uint32 agl_GetError(Process &p, int, const Arg *)
{
	uint32 e = p.error;
	p.error = AGL_NO_ERROR;
	return e;
}

uint32 agl_ErrorString(Process &, int, const Arg *a)
{
	uint32 e = a[0].u;
	if (e >= AGL_BAD_ATTRIBUTE && e < AGL_BAD_ATTRIBUTE + AGL_ERROR_COUNT)
		return agl_error_addr[1 + e - AGL_BAD_ATTRIBUTE];
	return agl_error_addr[e == AGL_NO_ERROR ? 0 : AGL_ERROR_COUNT + 1];
}

// Calls not here do nothing and return 0: aglNextPixelFormat,
// aglNextRendererInfo, aglGetVirtualScreen, aglResetLibrary
typedef uint32 (*AglHandler)(Process &p, int f, const Arg *a);
const struct { int f; AglHandler handler; } agl_calls[] = {
	{F_aglGetVersion, agl_GetVersion},
	{F_aglChoosePixelFormat, agl_ChoosePixelFormat},
	{F_aglDestroyPixelFormat, agl_DestroyPixelFormat},
	{F_aglDescribePixelFormat, agl_DescribePixelFormat},
	{F_aglDevicesOfPixelFormat, agl_DevicesOfPixelFormat},
	{F_aglQueryRendererInfo, agl_QueryRendererInfo},
	{F_aglDestroyRendererInfo, agl_DestroyRendererInfo},
	{F_aglDescribeRenderer, agl_DescribeRenderer},
	{F_aglCreateContext, agl_CreateContext},
	{F_aglDestroyContext, agl_DestroyContext},
	{F_aglCopyContext, agl_CopyContext},
	{F_aglUpdateContext, agl_UpdateContext},
	{F_aglSetCurrentContext, agl_SetCurrentContext},
	{F_aglGetCurrentContext, agl_GetCurrentContext},
	{F_aglSetDrawable, agl_SetDrawable},
	{F_aglGetDrawable, agl_GetDrawable},
	{F_aglSetOffScreen, agl_SetOffScreen},
	{F_aglSetFullScreen, agl_SetFullScreen},
	{F_aglSetVirtualScreen, agl_SetVirtualScreen},
	{F_aglConfigure, agl_Configure},
	{F_aglSwapBuffers, agl_SwapBuffers},
	{F_aglEnable, agl_EnableDisable},
	{F_aglDisable, agl_EnableDisable},
	{F_aglIsEnabled, agl_IsEnabled},
	{F_aglSetInteger, agl_SetInteger},
	{F_aglGetInteger, agl_GetInteger},
	{F_aglUseFont, agl_UseFont},
	{F_aglGetError, agl_GetError},
	{F_aglErrorString, agl_ErrorString},
};

uint32 agl_call(Process &p, int f, const Arg *a)
{
	static AglHandler handlers[F_COUNT];
	static bool made = false;
	if (!made) {
		for (size_t i = 0; i < sizeof(agl_calls) / sizeof(agl_calls[0]); i++)
			handlers[agl_calls[i].f] = agl_calls[i].handler;
		made = true;
	}
	return handlers[f] ? handlers[f](p, f, a) : 0;
}


// --- OpenGL ---

uint32 gl_call(Process &p, int f, const Arg *a)
{
	AglContext *c = NULL;
	if (p.current) {
		std::map<uint32, AglContext>::iterator i = p.contexts.find(p.current);
		if (i != p.contexts.end())
			c = &i->second;
	}
	if (c == NULL || c->gl == NULL)
		return 0;
	const uint32 r = gl::ContextCall(c->gl, f, a);
	// glGetString is the current context's, as every call is: with none it
	// gives no string, and between glBegin and glEnd the state machine makes
	// it an error, as Apple's does. The strings are in guest memory, here.
	if (f == F_glGetString)
		return r ? strings[a[0].u - GL_VENDOR] : 0;
	if (f == F_glFlush || f == F_glFinish) {
		if (c->off.base)
			put_offscreen(*c);
		else if (gl::ContextDrawsToFront(c->gl))
			present(*c, f == F_glFinish);
	}
	return r;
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
 *  For the gl_*.cpp files (gl_log.h)
 */

namespace gl {

void Note(const char *fmt, ...)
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

// Once for each thing, which is always a string constant
void Missing(const char *what)
{
	static std::set<const char *> seen;
	if (!seen.insert(what).second)
		return;
	fprintf(stderr, "OpenGL: not done yet: %s\n", what);
	if (log_file)
		fprintf(log_file, "== not done yet: %s\n", what);
}

}


/*
 *  Set up
 */

void GLInit(void)
{
	// The user's choice of no GPU (the RAVE engine's settings, which OpenGL
	// follows: without a GPU it draws nothing), said before the GPU is first asked for
	const char *backend = getenv("RAVE_BACKEND");
	if (!PrefsFindBool("ravegpu"))
		gpu::Forbid("ravegpu is off");
	else if (backend && !strcmp(backend, "soft"))
		gpu::Forbid("RAVE_BACKEND=soft");

	// The library jumps here with r12 set; the native op returns to the caller
	entry_code = SheepMem::ReserveProc(4);
	WriteMacInt32(entry_code, NativeOpcode(NATIVE_OPENGL));

	handle_base = SheepMem::Reserve(HANDLE_SIZE * HANDLE_COUNT);
	Mac_memset(handle_base, 0, HANDLE_SIZE * HANDLE_COUNT);
	for (uint32 i = HANDLE_COUNT; i > 0; i--)
		free_handles.push_back(handle_base + HANDLE_SIZE * (i - 1));

	strings[0] = reserve_string(vendor_string);
	strings[1] = reserve_string(renderer_string);
	strings[2] = reserve_string(gl::version_string);
	// GL_EXTENSIONS in the environment replaces the extension string, to
	// trace what an application does when an extension is offered
	const char *extensions = getenv("GL_EXTENSIONS");
	strings[3] = reserve_string(extensions ? extensions : gl::ExtensionString().c_str());
	agl_error_addr[0] = reserve_string("no error");
	for (int i = 0; i < AGL_ERROR_COUNT; i++)
		agl_error_addr[i + 1] = reserve_string(agl_error_strings[i]);
	agl_error_addr[AGL_ERROR_COUNT + 1] = reserve_string("no such error code");
	device_list = SheepMem::Reserve(4);

	const char *path = getenv("GL_LOG");
	if (path && *path) {
		log_file = fopen(path, "w");
		// Line by line, so the trace is complete when the guest stops calling
		if (log_file)
			setvbuf(log_file, NULL, _IOLBF, 0);
		const char *max = getenv("GL_LOG_MAX");
		log_max = max ? atol(max) : 200000;
	}
	const char *wait = getenv("GL_SWAP_WAIT");
	swap_wait = wait && atoi(wait) != 0;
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

// The number of our list of calls, worked out as layout() in
// tools/gl/mkgllib.py does from the list the library is made from: with
// another list the stubs' numbers would mean other calls
uint32 GLLayout(void)
{
	static uint32 h = 0;
	if (h == 0) {
		h = 2166136261u;
		for (int i = 0; i < F_COUNT; i++) {
			char line[128];
			const int n = snprintf(line, sizeof(line), "%s %c %s\n", functions[i].name, functions[i].ret, functions[i].args);
			for (int k = 0; k < n; k++)
				h = (h ^ (uint8)line[k]) * 16777619u;
		}
		h &= GL_LAYOUT_MASK;
	}
	return h;
}

// Added to the number by the stubs behind glc_cc's record (tools/gl/mkgllib.py),
// which Apple's GLU calls through: their first argument is the record's
// first word, and the call's own arguments follow it
const uint32 TABLE_CALL = 0x1000;

uint32 GLDispatch(uint32 index, const GLCall &guest_call)
{
	if (deferred.c)
		deliver(BY_CALL);
	GLCall call = guest_call;
	if (!(index & GL_INIT_CALL) && (index & TABLE_CALL)) {
		index &= ~TABLE_CALL;
		for (int i = 0; i < 7; i++)
			call.gpr[i] = call.gpr[i + 1];
		call.gpr[7] = arg_word(guest_call, 8);
		call.sp += 4;
	}
	if (index & GL_INIT_CALL) {
		recent = NULL;
		const bool term = (index & GL_TERM_CALL) == GL_TERM_CALL;
		if ((index & GL_LAYOUT_MASK) != GLLayout()) {
			// Another list of calls: every number would mean another call
			if (!term)
				fprintf(stderr, "OpenGL: refused the guest's OpenGLLibrary: it was made from another list of calls"
					" (layout 0x%08x, this emulator's is 0x%08x). Make \"SheepRazor OpenGL.bin\" again with"
					" tools/gl/mkgllib.py at the emulator's commit and put it in Extensions.\n",
					index & GL_LAYOUT_MASK, GLLayout());
			if (log_file)
				fprintf(log_file, "== refused a library of layout 0x%08x (ours is 0x%08x)\n", index & GL_LAYOUT_MASK, GLLayout());
			return term ? 0 : (uint32)-1;		// The library fails to load
		}
		if (!term) {
			destroy_process(processes[call.toc]);
			processes[call.toc].loaded = true;
			if (log_file)
				fprintf(log_file, "== library loaded for the application with data at 0x%08x\n", call.toc);
			return 0;
		}
		std::map<uint32, Process>::iterator i = processes.find(call.toc);
		if (i != processes.end()) {
			destroy_process(i->second);
			processes.erase(i);
		}
		if (log_file) {
			log_counts("at unload");
			log_swaps();
			fprintf(log_file, "== library unloaded for the application with data at 0x%08x\n", call.toc);
			fflush(log_file);
		}
		return 0;
	}
	// A library that did not give its layout when it loaded is one from
	// before the number was there: its first call is its initialisation
	// routine, which fails with this result
	if (recent == NULL || recent_toc != call.toc) {
		std::map<uint32, Process>::iterator known = processes.find(call.toc);
		if (known == processes.end() || !known->second.loaded) {
			static bool said = false;
			if (!said)
				fprintf(stderr, "OpenGL: refused the guest's OpenGLLibrary: it gave no layout number (it is from before"
					" the emulator checked). Make \"SheepRazor OpenGL.bin\" again with tools/gl/mkgllib.py at the"
					" emulator's commit and put it in Extensions.\n");
			said = true;
			return (uint32)-1;
		}
		recent = &known->second;
		recent_toc = call.toc;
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

	Process &p = *recent;
	uint32 r = agl ? agl_call(p, index, a) : gl_call(p, index, a);

	if (logging && fn.ret != 'v') {
		char val[64];
		format_value(val, sizeof(val), fn.ret, r, 0);
		fprintf(log_file, "   -> %s\n", val);
	}
	return r;
}


/*
 *  Gamma
 */

void GLGammaChanged(void)
{
	// A picture on its way goes through the ramp it would have had
	if (deferred.c)
		deliver(BY_GAMMA);
	uint8 ramp[3][256];
	for (int i = 0; i < 256; i++) {
		ramp[0][i] = mac_gamma[i].red;
		ramp[1][i] = mac_gamma[i].green;
		ramp[2][i] = mac_gamma[i].blue;
	}
	// The driver sets a ramp of its own when it opens, before any program
	// can load the library
	if (processes.empty())
		memcpy(gamma_base, ramp, sizeof(gamma_base));
	bool on = false;
	for (int c = 0; c < 3; c++) {
		int rel[256];
		for (int i = 0; i < 256; i++)
			rel[i] = gamma_invert(gamma_base[c], ramp[c][i], i);
		const int black = rel[0];
		for (int i = 0; i < 256; i++) {
			int v = black > 0 && black < 255 ? (rel[i] - black) * 255 / (255 - black) : rel[i];
			v = v < 0 ? 0 : (v > 255 ? 255 : v);
			gamma_ramp[c][i] = v;
			if (v != i)
				on = true;
		}
	}
	gamma_on = on;
	fprintf(stderr, "OpenGL: gamma ramp set (%d, %d, %d at 0, 128, 255) with %d programs using the library%s\n",
		ramp[0][0], ramp[0][128], ramp[0][255], (int)processes.size(),
		video_gamma_shown ? ": the whole screen is shown through it" : on ? ": OpenGL output is drawn through it" : "");
	if (log_file)
		fprintf(log_file, "== gamma ramp set, %d programs using the library\n", (int)processes.size());
}

const uint8 *GLGammaBase(void)
{
	return &gamma_base[0][0];
}

const uint8 *GLGammaRamp(void)
{
	return gamma_on && !video_gamma_shown && PrefsFindBool("glgamma") ? &gamma_ramp[0][0] : NULL;
}


/*
 *  VBL
 */

void GLVBL(void)
{
	vbl_seen = true;
	vbl_count++;
	if (deferred.c)
		deliver(BY_VBL);
}

uint32 GLPicturesWritten(void)
{
	return pictures_written.load(std::memory_order_relaxed);
}
