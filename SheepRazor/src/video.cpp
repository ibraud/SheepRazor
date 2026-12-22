/*
 *  video.cpp - Video/graphics emulation
 *
 *  SheepShaver (C) 1997-2008 Marc Hellwig and Christian Bauer
 *  Changed for SheepRazor by Isaac Braud, 2026 (see COPYRIGHT).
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
 * TODO
 * - check for supported modes ???
 */

#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>

#include "sysdeps.h"
#include "video.h"
#include "video_defs.h"
#include "main.h"
#include "prefs.h"
#include "adb.h"
#include "macos_util.h"
#include "user_strings.h"
#include "version.h"
#include "thunks.h"
#include "icon_depth.h"

#define DEBUG 0
#include "debug.h"


// Global variables
bool video_activated = false;		// Flag: video display activated, mouse and keyboard data valid
uint32 screen_base = 0;				// Frame buffer base address
int cur_mode;						// Number of current video mode (index in VModes array)
int display_type = DIS_INVALID;		// Current display type
rgb_color mac_pal[256];
rgb_color mac_gamma[256];
bool video_gamma_shown = false;
uint8 remap_mac_be[256];
uint8 MacCursor[68] = {16, 1};	// Mac cursor image
video_cursor MacCursorImage;		// The same in colour, with its size and hot spot
uint32 video_cursor_caps = 0;		// Set by the back end
volatile bool video_cursor_hidden = false;
volatile bool video_cursor_on_host = false;


bool keyfile_valid;		// Flag: Keyfile is valid, enable full-screen modes


/*
 *  Video mode information (constructed by VideoInit())
 */

struct VideoInfo VModes[64];


/*
 *  Driver local variables
 */

VidLocals *private_data = NULL;	// Pointer to driver local variables (there is only one display, so this is ok)

static long save_conf_id = APPLE_W_640x480;
static long save_conf_mode = APPLE_8_BIT;


/*
 *  More displays (prefs item "displays N", up to four, seamless mode only).
 *  The same driver serves all of them: what was one set of globals is
 *  reached through a context, which is the first display's except while a
 *  call for another is handled. The others have a frame buffer each, in the
 *  reserved area after the first display's, and nothing on the host yet.
 */

const int VIDEO_EXTRA_MAX = 3;
const size_t VIDEO_FIRST_BUFFER = 80 * 1024 * 1024;		// What the first display may use of the reserved area
const size_t VIDEO_EXTRA_BUFFER = 48 * 1024 * 1024;		// Each of the others: 3840x2160 at 32 bits and some more

struct ExtraDisplay {
	VideoInfo modes[16];	// Two sizes at six depths, at most
	int cur;
	uint32 base;
	long conf_id, conf_mode;
	VidLocals *data;
	int16 refnum;
	uint32 connect_service;
	volatile bool connect_pending;
	bool inactive;			// Reported as a connection with no display in use
	int generation;			// Times the connection has changed
	uint32 hidden_id;		// The mode of the previous size: still in use, no longer offered
	volatile int req_w, req_h;	// Size asked for by the host, 0 = none
	uint8 reg_entry[16];	// The display's node, from the name registry
	bool present;
	rgb_color pal[256];		// Its colours at 1 to 8 bits, as mac_pal is the first display's
	uint32 pal_gen;			// Times the guest has set them
};

struct VideoContext {
	VideoInfo *modes;		// Mode table
	int *cur;				// Index of the current mode in it
	uint32 *base;			// Frame buffer base address
	long *conf_id, *conf_mode;
	bool primary;			// The display the host shows
	ExtraDisplay *x;		// NULL for the first display
};

static ExtraDisplay extras[VIDEO_EXTRA_MAX];

// Where the others' frame buffers lie, once the first of them is set up (0
// until then): all VIDEO_EXTRA_MAX slots, whether a display uses its slot or
// not. Mapped memory all of it, as the first display's is: the JIT's checks
// of guest loads and stores (sheepshaver_glue.cpp) take it as such, instead
// of asking the host about the page at each access. The slots are part of
// the reserved area, mapped read/write at start-up and never released or
// remapped (vm_alloc.cpp; vm_release_framebuffer does nothing there), so
// the range holds through changes of mode, depth or size and through
// displays coming and going.
uint32 video_extra_start = 0, video_extra_end = 0;

static VideoContext primary_ctx = { VModes, &cur_mode, &screen_base, &save_conf_id, &save_conf_mode, true, NULL };
static VideoContext extra_ctx[VIDEO_EXTRA_MAX];
static VideoContext *ctx = &primary_ctx;

#define VModes (ctx->modes)
#define cur_mode (*ctx->cur)
#define screen_base (*ctx->base)
#define save_conf_id (*ctx->conf_id)
#define save_conf_mode (*ctx->conf_mode)

// The name registry has made a node for display 'index' (1 to VIDEO_EXTRA_MAX)
void VideoExtraNode(int index, const uint8 *entry)
{
	if (index < 1 || index > VIDEO_EXTRA_MAX)
		return;
	ExtraDisplay *x = &extras[index - 1];
	memset(x, 0, sizeof(*x));
	memcpy(x->reg_entry, entry, 16);
	x->conf_id = APPLE_CUSTOM;
	x->conf_mode = APPLE_32_BIT;
	x->modes[0].viType = DIS_INVALID;
	x->present = true;
	VideoContext c = { x->modes, &x->cur, &x->base, &x->conf_id, &x->conf_mode, false, x };
	extra_ctx[index - 1] = c;
}

// Fill a display's mode table: the modes of the resolution in use (if any)
// stay, and the size given is added under the other of the two IDs
static bool extra_set_size(ExtraDisplay *x, int w, int h)
{
	if ((size_t)w * h * 4 > VIDEO_EXTRA_BUFFER || w < 320 || h < 240)
		return false;
	VideoInfo keep[8];
	int n = 0, cur = 0;
	uint32 old_id = 0;
	if (x->modes[0].viType != DIS_INVALID) {
		old_id = x->modes[x->cur].viAppleID;
		if ((int)x->modes[x->cur].viXsize == w && (int)x->modes[x->cur].viYsize == h)
			return false;				// That is its size already
		for (int i = 0; x->modes[i].viType != DIS_INVALID && n < 6; i++)
			if (x->modes[i].viAppleID == old_id) {
				if (i == x->cur)
					cur = n;
				keep[n++] = x->modes[i];
			}
	}
	const uint32 new_id = old_id == APPLE_CUSTOM ? APPLE_CUSTOM2 : APPLE_CUSTOM;
	memcpy(x->modes, keep, n * sizeof(VideoInfo));
	// The depths the first display offers, 1 bit to millions of colours
	// (millions last: the first size starts at it). The host side turns the
	// lower ones into millions of colours itself, with the colours kept in
	// 'pal'. Rows a multiple of 4 bytes long: QuickDraw wants an even
	// number, and a width such as 1512 at 1 bit would give 189.
	for (int d = APPLE_1_BIT; d <= APPLE_32_BIT; d++, n++) {
		x->modes[n].viType = DIS_WINDOW;
		x->modes[n].viRowBytes = (TrivialBytesPerRow(w, d) + 3) & ~3;
		x->modes[n].viXsize = w;
		x->modes[n].viYsize = h;
		x->modes[n].viAppleMode = d;
		x->modes[n].viAppleID = new_id;
	}
	x->modes[n].viType = DIS_INVALID;
	x->cur = old_id ? cur : n - 1;
	x->hidden_id = old_id;
	return true;
}

// Change of mode on a display that has nothing on the host
static int16 extra_mode_change(VidLocals *csSave, uint32 param)
{
	for (int i = 0; VModes[i].viType != DIS_INVALID; i++) {
		if (ReadMacInt16(param + csMode) == VModes[i].viAppleMode && ReadMacInt32(param + csData) == VModes[i].viAppleID) {
			cur_mode = i;
			csSave->saveMode = VModes[i].viAppleMode;
			csSave->saveData = VModes[i].viAppleID;
			csSave->savePage = ReadMacInt16(param + csPage);
			csSave->saveBaseAddr = screen_base;
			WriteMacInt32(param + csBaseAddr, screen_base);
			return noErr;
		}
	}
	return paramErr;
}

// Only the SDL3 video driver (video_sdl3.cpp) can offer the guest a new
// size for its display. Builds with another driver offer none.
// video_display_size_id() is the ID of the resolution that is the size of
// the host display, in seamless mode, which also offers smaller standard
// ones: that one is marked the default. 0 when there is no such mode.
#if !(defined(USE_SDL_VIDEO) && defined(USE_SDL3))
bool video_new_display_size(int w, int h) { return false; }
uint32 video_display_size_id(void) { return 0; }
bool video_has_held_sizes(void) { return false; }
bool video_mode_held(uint32 id) { return false; }
#else
extern uint32 video_display_size_id(void);
extern bool video_has_held_sizes(void);
extern bool video_mode_held(uint32 id);
#endif

static ExtraDisplay *extra_display(int index)
{
	return index >= 1 && index <= VIDEO_EXTRA_MAX && extras[index - 1].present && extras[index - 1].data ? &extras[index - 1] : NULL;
}

int VideoExtraCount(void)
{
	int n = 0;
	for (int i = 0; i < VIDEO_EXTRA_MAX; i++)
		n += extras[i].present;
	return n;
}

// Display 'index' goes away or comes back, as the driver reports it. (The
// Display Manager does not take a display off the desktop for this.)
void VideoExtraActive(int index, bool active)
{
	ExtraDisplay *x = extra_display(index);
	if (x) {
		x->inactive = !active;
		x->connect_pending = true;
	}
}

// Display 'index' is to have another size
void VideoExtraSize(int index, int w, int h)
{
	ExtraDisplay *x = extra_display(index);
	if (x) {
		x->req_h = h;
		x->req_w = w;
	}
}

// Its frame buffer, size, depth and driver reference number
uint32 VideoExtraBase(int index, int &w, int &h, int &depth_mode, int &refnum)
{
	ExtraDisplay *x = extra_display(index);
	if (!x)
		return 0;
	w = x->modes[x->cur].viXsize;
	h = x->modes[x->cur].viYsize;
	depth_mode = x->modes[x->cur].viAppleMode;
	refnum = x->refnum;
	return x->base;
}

// Its bytes per row, and its colours at 1 to 8 bits: copied to 'pal' (256
// entries) unless that is NULL. Returns a count that changes whenever the
// guest sets colours on it. Emulation thread only, as the guest's calls
// that set them.
uint32 VideoExtraColours(int index, int &row_bytes, rgb_color *pal)
{
	ExtraDisplay *x = extra_display(index);
	if (!x) {
		row_bytes = 0;
		return 0;
	}
	row_bytes = x->modes[x->cur].viRowBytes;
	if (pal)
		memcpy(pal, x->pal, sizeof(x->pal));
	return x->pal_gen;
}

// With a hardware cursor, each display's driver is told whether the cursor is
// on it: as the pointer goes from one display to another, the display it
// leaves hides the cursor and the one it reaches shows it. The guest shows
// its cursor if any display does; hidden on all of them, the guest has hidden
// it (HideCursor, ObscureCursor). Emulation thread, as the driver calls are.
bool VideoCursorShown(void)
{
	for (int i = 0; i <= VIDEO_EXTRA_MAX; i++)
		if (VideoCursorShownOn(i) == 1)
			return true;
	return false;
}

int VideoCursorShownOn(int index)
{
	const VidLocals *d = NULL;
	if (index == 0)
		d = private_data;
	else if (ExtraDisplay *x = extra_display(index))
		d = x->data;
	if (!d)
		return -1;
	return d->cursorHardware && d->cursorVisible ? 1 : 0;
}


// Function pointers of imported functions
typedef int16 (*iocic_ptr)(void *, int16);
static uint32 iocic_tvect = 0;
static inline int16 IOCommandIsComplete(uintptr arg1, int16 arg2)
{
	return (int16)CallMacOS2(iocic_ptr, iocic_tvect, (void *)arg1, arg2);
}
typedef int16 (*vslnewis_ptr)(void *, uint32, uint32 *);
static uint32 vslnewis_tvect = 0;
static inline int16 VSLNewInterruptService(uintptr arg1, uint32 arg2, uintptr arg3)
{
	return (int16)CallMacOS3(vslnewis_ptr, vslnewis_tvect, (void *)arg1, arg2, (uint32 *)arg3);
}
typedef int16 (*vsldisposeis_ptr)(uint32);
static uint32 vsldisposeis_tvect = 0;
static inline int16 VSLDisposeInterruptService(uint32 arg1)
{
	return (int16)CallMacOS1(vsldisposeis_ptr, vsldisposeis_tvect, arg1);
}
typedef int16 (*vsldois_ptr)(uint32);
static uint32 vsldois_tvect = 0;
int16 VSLDoInterruptService(uint32 arg1)
{
	return (int16)CallMacOS1(vsldois_ptr, vsldois_tvect, arg1);
}
typedef void (*nqdmisc_ptr)(uint32, void *);
static uint32 nqdmisc_tvect = 0;
void NQDMisc(uint32 arg1, uintptr arg2)
{
	CallMacOS2(nqdmisc_ptr, nqdmisc_tvect, arg1, (void *)arg2);
}


// Prototypes
static int16 set_gamma(VidLocals *csSave, uint32 gamma);

// Who hears of a new gamma table (video.h); nobody until one is set
static void no_gamma_listener(void) {}
static VideoGammaListener gamma_listener = no_gamma_listener;

void VideoSetGammaListener(VideoGammaListener listener)
{
	gamma_listener = listener ? listener : no_gamma_listener;
}


/*
 *  Tell whether window/screen is activated or not (for mouse/keyboard polling)
 */
 
bool VideoActivated(void)
{
	return video_activated;	
}


/*
 *  Create RGB snapshot of current screen
 */

bool VideoSnapshot(int xsize, int ysize, uint8 *p)
{
	if (display_type == DIS_WINDOW) {
		uint8 *screen = (uint8 *)private_data->saveBaseAddr;
		uint32 row_bytes = VModes[cur_mode].viRowBytes;	
		uint32 y2size = VModes[cur_mode].viYsize;
		uint32 x2size = VModes[cur_mode].viXsize;
		for (int j=0;j<ysize;j++) {
			for (int i=0;i<xsize;i++) {
				*p++ = mac_pal[screen[uint32(float(j)*float(y2size)/float(ysize))*row_bytes+uint32(float(i)*float(x2size)/float(xsize))]].red;
				*p++ = mac_pal[screen[uint32(float(j)*float(y2size)/float(ysize))*row_bytes+uint32(float(i)*float(x2size)/float(xsize))]].green;
				*p++ = mac_pal[screen[uint32(float(j)*float(y2size)/float(ysize))*row_bytes+uint32(float(i)*float(x2size)/float(xsize))]].blue;
			}
		}
		return true;
	}
	return false;
}


/*
 *  Determine whether we should use the hardware or software cursor, and return true for the former, false for the latter.
 *  Currently we use the hardware cursor if we can, but perhaps this can be made a preference someday.
 */

static bool UseHardwareCursor(void)
{
	// On every display: the host has one pointer, and it shows the picture
	// the guest last set, whichever display the guest set it for
	return video_can_change_cursor();
}


/*
 *  Video driver open routine
 */

// Changes of the host display (see "Display changes" in PLAN.md): a second
// interrupt service tells the guest that the connected display has changed,
// and VideoDisplaySize() offers it the new size. VIDEO_LOG=file logs what
// the guest asks the driver.
static uint32 hidden_mode_id = 0;		// The mode of the previous display size: still in use, no longer offered
static inline uint32 ctx_hidden_id(void) { return ctx->x ? ctx->x->hidden_id : hidden_mode_id; }

// The smaller standard sizes seamless mode offers (see video_display_size_id)
// are held back while the Display Manager picks a mode for the main display:
// from start-up, and from a change of the display's size, until it saves its
// pick (SavePreferredConfiguration). Offered then, they made it pick
// 1152x870 at start-up, whatever was saved: the size Apple's display of the
// kind the driver reports (kMultiModeCRT3Connect) starts at. Held back, it
// sees what it has always seen, the display's size alone.
static bool standard_held = true;
static inline bool mode_held(uint32 id)
{
	if (!standard_held || !ctx->primary)
		return false;
	return video_mode_held(id);
}
static uint32 connect_service_id = 0;
static volatile bool connect_pending = false;
static FILE *video_log = NULL;
static bool video_log_tried = false;

void VideoLog(const char *fmt, ...)
{
	if (!video_log_tried) {
		video_log_tried = true;
		const char *name = getenv("VIDEO_LOG");
		if (name)
			video_log = fopen(name, "w");
	}
	if (!video_log)
		return;
	va_list args;
	va_start(args, fmt);
	fprintf(video_log, "%u ", (unsigned)ReadMacInt32(0x16a));
	vfprintf(video_log, fmt, args);
	fputc('\n', video_log);
	fflush(video_log);
	va_end(args);
}

// CURSOR_LOG=file: each cursor the guest sets, with its data, and what
// became of it. Lines start with the guest's tick count.
static FILE *cursor_log = NULL;
static bool cursor_log_tried = false;

void CursorLog(const char *fmt, ...)
{
	if (!cursor_log_tried) {
		cursor_log_tried = true;
		const char *name = getenv("CURSOR_LOG");
		if (name)
			cursor_log = fopen(name, "w");
	}
	if (!cursor_log)
		return;
	va_list args;
	va_start(args, fmt);
	fprintf(cursor_log, "%u ", (unsigned)ReadMacInt32(0x16a));
	vfprintf(cursor_log, fmt, args);
	fputc('\n', cursor_log);
	fflush(cursor_log);
	va_end(args);
}

static bool cursor_logging(void)
{
	if (!cursor_log_tried)
		CursorLog("cursor log");
	return cursor_log != NULL;
}


/*
 *  The guest's cursor (SheepRazor)
 *
 *  QuickDraw gives the driver each cursor as a CursorImage (cscSetHardwareCursor),
 *  then shows, hides and moves it (cscDrawHardwareCursor). If the driver
 *  declines a cursor, QuickDraw draws that cursor into the frame itself and
 *  sends no Draw for it. So a cursor goes to the host only if the host can
 *  show exactly what QuickDraw would draw; otherwise it is declined, and the
 *  host hides its pointer over the guest screen. In window mode a blank
 *  cursor is declined too: QuickDraw draws nothing for it either, and the
 *  mouse can then be grabbed. PLAN.md, "Hardware cursor".
 *
 *  The image: a PixMap and a mask BitMap, 1 = opaque. A black-and-white
 *  cursor (no 0x8000 in rowBytes) is 16 x 16 at 1 bit: where the mask is 1,
 *  data 1 is black and 0 white; where it is 0, data 0 is transparent and 1
 *  inverts the screen. A colour cursor is indexed, 1 to 8 bits, through the
 *  colour table in pmTable; where its mask is 0, white is transparent and
 *  any other colour inverts.
 */

static video_cursor cursor_staged;		// The last cursor accepted, waiting for its hot spot
static bool cursor_is_staged = false;
static uint32 cursor_serial = 0;
static int hot_other_x = -1, hot_other_y = -1, hot_other_count = 0;	// A different hot spot, seen without a Set

static inline bool cursor_bit(uint32 base, int row_bytes, int x, int y)
{
	return (ReadMacInt8(base + y * row_bytes + (x >> 3)) >> (7 - (x & 7))) & 1;
}

static void log_cursor_rows(const char *what, uint32 base, int row_bytes, int rows)
{
	char line[2 * VIDEO_CURSOR_MAX * VIDEO_CURSOR_MAX + 1];	// 8 bits a pixel at most
	int n = 0;
	for (int y = 0; y < rows; y++)
		for (int x = 0; x < row_bytes && n < (int)sizeof(line) - 3; x++)
			n += snprintf(line + n, sizeof(line) - n, "%02x", ReadMacInt8(base + y * row_bytes + x));
	line[n] = 0;
	CursorLog("  %s %s", what, line);
}

// Read the CursorImage at cursor into out. Returns NULL, or why the host
// cannot show it as QuickDraw would draw it.
static const char *decode_cursor(uint32 cursor, video_cursor &out, bool &bw)
{
	static char why[96];
	const bool logging = cursor_logging();
	uint32 pmh = ReadMacInt32(cursor + ciCursorPixMap), bmh = ReadMacInt32(cursor + ciCursorBitMask);
	if (pmh == 0 || ReadMacInt32(pmh) == 0 || bmh == 0 || ReadMacInt32(bmh) == 0)
		return "no image or no mask";
	uint32 pm = ReadMacInt32(pmh), bm = ReadMacInt32(bmh);
	uint32 data = ReadMacInt32(pm), mask = ReadMacInt32(bm);
	if (data == 0 || mask == 0)
		return "no image or no mask";
	const uint16 rb = ReadMacInt16(pm + 4);
	const int top = (int16)ReadMacInt16(pm + 6), left = (int16)ReadMacInt16(pm + 8);
	const int bottom = (int16)ReadMacInt16(pm + 10), right = (int16)ReadMacInt16(pm + 12);
	const int mask_rb = ReadMacInt16(bm + 4) & 0x3fff;
	bw = (rb & 0x8000) == 0;
	int w, h, depth, row_bytes = rb & 0x3fff;
	uint32 ctab = 0;
	int entries = 0, ct_flags = 0;
	if (bw) {
		// The PixMap's other fields are left over from earlier colour cursors
		w = h = 16;
		depth = 1;
		if (logging)
			CursorLog(" image 1-bit rowBytes %d bounds %d,%d,%d,%d mask rowBytes %d", row_bytes, top, left, bottom, right, mask_rb);
	} else {
		w = right - left;
		h = bottom - top;
		depth = ReadMacInt16(pm + 32);
		const int type = ReadMacInt16(pm + 30);
		uint32 cth = ReadMacInt32(pm + 42);
		ctab = cth ? ReadMacInt32(cth) : 0;
		if (ctab) {
			ct_flags = ReadMacInt16(ctab + 4);
			entries = (int16)ReadMacInt16(ctab + 6) + 1;
		}
		if (logging) {
			CursorLog(" image colour %d-bit type %d rowBytes %d bounds %d,%d,%d,%d mask rowBytes %d table %d entries flags %04x",
				depth, type, row_bytes, top, left, bottom, right, mask_rb, entries, ct_flags);
			for (int i = 0; i < entries && i < 256; i++)
				CursorLog("  entry %d: value %d rgb %04x %04x %04x", i, ReadMacInt16(ctab + 8 + i * 8),
					ReadMacInt16(ctab + 10 + i * 8), ReadMacInt16(ctab + 12 + i * 8), ReadMacInt16(ctab + 14 + i * 8));
		}
		if (type != 0 || (depth != 1 && depth != 2 && depth != 4 && depth != 8)) {
			snprintf(why, sizeof(why), "direct colour (%d bits a pixel, type %d)", depth, type);
			return why;
		}
	}
	if (w < 1 || h < 1 || w > VIDEO_CURSOR_MAX || h > VIDEO_CURSOR_MAX) {
		snprintf(why, sizeof(why), "%d x %d", w, h);
		return why;
	}
	if (row_bytes < (w * depth + 7) / 8 || mask_rb < (w + 7) / 8)
		return "rows too short for the bounds";
	if (logging) {
		log_cursor_rows("data", data, row_bytes, h);
		log_cursor_rows("mask", mask, mask_rb, h);
	}
	if (!bw && (ctab == 0 || entries < 1 || entries > 256))
		return "no colour table";
	if (!bw && !(video_cursor_caps & VIDEO_CURSOR_COLOR))
		return "colour, and this back end shows black-and-white cursors only";
	if (bw && row_bytes != 2)
		return "rows too long";

	out.width = w;
	out.height = h;
	out.hot_x = out.hot_y = 0;
	out.inverted = 0;
	int shown = 0;		// Pixels that are not transparent
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			const bool opaque = cursor_bit(mask, mask_rb, x, y);
			uint32 rgb;
			if (bw)
				rgb = cursor_bit(data, row_bytes, x, y) ? 0x000000 : 0xffffff;
			else {
				const int bit = x * depth;
				const int v = (ReadMacInt8(data + y * row_bytes + (bit >> 3)) >> (8 - depth - (bit & 7))) & ((1 << depth) - 1);
				int i = -1;
				if (ct_flags & 0x8000)		// A device's table: entries in pixel order
					i = v < entries ? v : -1;
				else
					for (int j = 0; j < entries; j++)
						if (ReadMacInt16(ctab + 8 + j * 8) == v) {
							i = j;
							break;
						}
				if (i < 0) {
					snprintf(why, sizeof(why), "pixel value %d not in the colour table", v);
					return why;
				}
				const uint32 e = ctab + 8 + i * 8;
				rgb = (ReadMacInt8(e + 2) << 16) | (ReadMacInt8(e + 4) << 8) | ReadMacInt8(e + 6);
			}
			uint32 &p = out.argb[y * w + x];
			if (opaque)
				p = 0xff000000 | rgb;
			else if (rgb == 0xffffff)
				p = 0;
			else {
				p = 0xff000000;		// Inverts what is behind it; black where that cannot be done
				out.inverted++;
			}
			if (p)
				shown++;
		}
	if (out.inverted && (video_cursor_caps & VIDEO_CURSOR_EXACT)) {
		snprintf(why, sizeof(why), "%d pixel%s invert the screen", out.inverted, out.inverted == 1 ? "" : "s");
		return why;
	}
	if (shown == 0 && (video_cursor_caps & VIDEO_CURSOR_EXACT)) {
		// A blank cursor, set by programs that draw their own pointer (Kid
		// Pix's stamp). QuickDraw draws it exactly as the host would:
		// nothing. Declined, it is not a pointer the host draws, so the mouse
		// can still be grabbed (video_cursor_on_host).
		return "blank";
	}
	return NULL;
}

// The display of the driver call being handled, numbered from 1
static inline int ctx_display(void)
{
	return ctx->x ? (int)(ctx->x - extras) + 2 : 1;
}

// A sum of a cursor's picture, to tell a new one from the same given again
static uint32 cursor_sum(const video_cursor &c)
{
	uint32 h = 2166136261u ^ (uint32)(c.width << 16 | c.height);
	for (int i = 0; i < c.width * c.height; i++)
		h = (h ^ c.argb[i]) * 16777619u;
	return h;
}

static inline bool guest_ram(uint32 addr, uint32 len)
{
	return addr >= RAMBase && (uint64)addr + len <= (uint64)RAMBase + RAMSize;
}

// Where a display lies in the guest's global coordinates, those of the
// low-memory Mouse: the top left of its GDevice's rectangle, the GDevice
// found by its frame buffer. With one display, (0, 0), the main display's
// origin; also if the GDevice is not found. A cursor's position in
// cscDrawHardwareCursor is the display's own (seamless mode's second
// display drew it at 559,399 while 3440 to the right of the main one).
static void display_origin(const VidLocals *csSave, int &x, int &y)
{
	x = y = 0;
	if (VideoExtraCount() == 0)
		return;
	uint32 gd = ReadMacInt32(0x8a8) & 0x7fffffff;				// DeviceList
	for (int n = 0; n < 16 && guest_ram(gd, 4); n++) {
		const uint32 p = ReadMacInt32(gd) & 0x7fffffff;
		if (!guest_ram(p, 42))
			return;
		const uint32 pmh = ReadMacInt32(p + 22) & 0x7fffffff;	// gdPMap
		const uint32 pm = guest_ram(pmh, 4) ? ReadMacInt32(pmh) & 0x7fffffff : 0;
		if (guest_ram(pm, 4) && ReadMacInt32(pm) == csSave->saveBaseAddr) {
			y = (int16)ReadMacInt16(p + 34);						// gdRect
			x = (int16)ReadMacInt16(p + 36);
			return;
		}
		gd = ReadMacInt32(p + 30) & 0x7fffffff;					// gdNextGD
	}
}

static int size_request_w = 0, size_request_h = 0;
static int connect_generation = 0;
void VideoDisplaySize(int w, int h)
{
	size_request_w = w;
	size_request_h = h;
	connect_pending = true;
}

void VideoConnectChanged(void)
{
	connect_pending = true;
}

/*
 *  The Finder and rows of more than 8191 bytes
 *
 *  The Finder (seen in 9.0.4) saves what is under the highlight it puts
 *  round a window while something is dragged over it, and puts that back
 *  itself when the drag leaves. Its routine for this takes the screen's
 *  row bytes from the pixel map and keeps 13 bits of them, where the field
 *  has 14. With rows of more than 8191 bytes (wider than 2047 pixels at
 *  millions of colours, which no display of its day was) it writes to the
 *  wrong rows, and the highlight stays until the window is redrawn.
 *
 *  The one instruction is put right in memory wherever the routine is
 *  found: 2 MB of the guest's RAM are searched at each tick, so the whole
 *  of it is gone through every two seconds or so (256 MB), and a Finder
 *  that has been started again is found again. At 8 MB a tick this took
 *  about 2% of a processor core. The search is made only while a display
 *  has such rows; a display that gets them later finds the routine within
 *  those two seconds.
 */

static bool any_wide_rows(void)
{
	if (primary_ctx.modes[*primary_ctx.cur].viRowBytes > 8191)
		return true;
	for (int i = 0; i < VIDEO_EXTRA_MAX; i++) {
		const ExtraDisplay &x = extras[i];
		if (x.present && !x.inactive && x.cur >= 0 && x.cur < (int)(sizeof(x.modes) / sizeof(x.modes[0])) && x.modes[x.cur].viRowBytes > 8191)
			return true;
	}
	return false;
}

// Search the next 2 MB of the guest's RAM, going round from POS, for the code
// given, at word boundaries, and pass FOUND the guest address of each place
// it is
static void search_ram(uint32 &pos, const uint8 *code, uint32 size, void (*found)(uint32 addr))
{
	const uint32 chunk = 2 * 1024 * 1024;
	if (RAMSize < size || RAMBaseHost == NULL)
		return;
	if (pos >= RAMSize)
		pos = 0;
	uint32 len = RAMSize - pos;
	if (len > chunk + size)
		len = chunk + size;			// The chunks overlap by the length of what is looked for
	const uint8 *end = RAMBaseHost + pos + len;
	for (const uint8 *p = RAMBaseHost + pos; (size_t)(end - p) >= size; p++) {
		p = (const uint8 *)memchr(p, code[0], (size_t)(end - p) - size + 1);
		if (p == NULL)
			break;
		if (((p - RAMBaseHost) & 3) == 0 && memcmp(p, code, size) == 0)
			found(RAMBase + (uint32)(p - RAMBaseHost));
	}
	pos += chunk;
}

static void finder_row_bytes_found(uint32 at)
{
	const uint32 addr = at + 8;
	WriteMacInt32(addr, 0x549b04be);	// The same mask, keeping all 14 bits
	FlushCodeCache(addr, addr + 4);
	VideoLog("Finder row bytes mask put right at %08x", addr);
	fprintf(stderr, "video: Finder row bytes mask put right at %08x\n", (unsigned)addr);
}

// Mac OS 9.2.2 has the same routine in another order: its two loads
// come first with the mask after them. Its three masks of the row bytes
// (the stride, the words in a row and the size of the buffer) are put
// right at the same places, 20, 24 and 28 bytes in
static void finder_row_bytes_922_found(uint32 at)
{
	const uint32 mask_at[3] = { at + 20, at + 24, at + 28 };
	const uint32 mask_new[3] = { 0x549c04be, 0x549ff53e, 0x548304ba };	// clrlwi r28,r4,18; rlwinm r31,r4,30,20,31; rlwinm r3,r4,0,18,29
	for (int i = 0; i < 3; i++) {
		WriteMacInt32(mask_at[i], mask_new[i]);
		FlushCodeCache(mask_at[i], mask_at[i] + 4);
	}
	VideoLog("Finder row bytes masks (9.2.2) put right at %08x", at + 20);
	fprintf(stderr, "video: Finder row bytes masks (9.2.2) put right at %08x\n", (unsigned)(at + 20));
}

static void patch_finder_row_bytes(void)
{
	// Where the routine takes the row bytes and pixel size from the pixel
	// map, and keeps 13 bits of the row bytes (the third word, put right)
	static const uint8 code[16] = { 0xa8,0x85,0x00,0x04, 0xa8,0x05,0x00,0x20, 0x54,0x9b,0x04,0xfe, 0x83,0x85,0x00,0x00 };
	// The same routine in Mac OS 9.2.2: lha r0,0x20(r5); lha r4,4(r5);
	// clrlwi r0,r0,24; lwz r27,0(r5); lbzx r26,r3,r0; then the three masks
	static const uint8 code922[32] = { 0xa8,0x05,0x00,0x20, 0xa8,0x85,0x00,0x04, 0x54,0x00,0x06,0x3e, 0x83,0x65,0x00,0x00, 0x7f,0x43,0x00,0xae, 0x54,0x9c,0x04,0xfe, 0x54,0x9f,0xf5,0x7e, 0x54,0x83,0x04,0xfa };
	static uint32 pos = 0, pos922 = 0;
	if (any_wide_rows()) {
		search_ram(pos, code, sizeof(code), finder_row_bytes_found);
		search_ram(pos922, code922, sizeof(code922), finder_row_bytes_922_found);
	}
}

/*
 *  Icon Services and displays of different depths
 *
 *  Icon Services (seen in 9.0.4) draws an icon the quick way, when it can,
 *  from its colour data for one depth: that of the current device, which
 *  for a window drawn on directly is the main display, whichever display
 *  the window is on. The Finder's own redraw makes the window's display the
 *  current device and draws through an offscreen world. With the displays
 *  at different depths, an icon on another display was drawn from the other
 *  depth's data when it was selected and deselected, and pixels of it were
 *  left a shade off (see icon_depth.h).
 *
 *  The instruction that reads the depth, from the current device's pixel
 *  map, is replaced by a native operation (NATIVE_ICON_DEPTH) that gives
 *  the depth of the screen device under the icon. It is searched for in the
 *  same way as the Finder's routine above, and only while the displays have
 *  different depths. The search looks for that one instruction, and three
 *  words at set distances from it make sure it is in Icon Services' routine
 *  and that what the native operation reads is where it looks.
 *  Once put right it stays so: with the depths the same again it gives the
 *  depth it gave before.
 */

static bool displays_differ_in_depth(void)
{
	const uint32 depth = primary_ctx.modes[*primary_ctx.cur].viAppleMode;
	for (int i = 0; i < VIDEO_EXTRA_MAX; i++) {
		const ExtraDisplay &x = extras[i];
		if (x.present && !x.inactive && x.cur >= 0 && x.cur < (int)(sizeof(x.modes) / sizeof(x.modes[0])) && x.modes[x.cur].viAppleMode != depth)
			return true;
	}
	return false;
}

namespace {
struct GuestMemory {
	bool ok(uint32 a, uint32 n) const
	{
		if (a < 0x3000)
			return n <= 0x3000 - a;			// Low memory
		return a >= RAMBase && a - RAMBase < RAMSize && n <= RAMSize - (a - RAMBase);
	}
	uint16 r16(uint32 a) const { return ReadMacInt16(a); }
	uint32 r32(uint32 a) const { return ReadMacInt32(a); }
};
}

int16 IconDrawDepth(int16 depth, uint32 cur_gdh, uint32 port, uint32 rect)
{
	return icon_depth::icon_draw_depth(GuestMemory(), depth, cur_gdh, port, rect);
}

#if EMULATED_PPC
static void icon_depth_found(uint32 addr)
{
	// What the native operation reads must be where it looks: the icon's
	// rectangle, which the routine keeps in a register from its start (the
	// word 100 bytes before), and the port and device it saves on its stack
	// through GetGWorld (the two words 64 and 60 bytes before, the call's
	// arguments)
	if (addr - RAMBase < 100 || ReadMacInt32(addr - 100) != 0x3ae30000
	 || ReadMacInt32(addr - 64) != 0x3861013c || ReadMacInt32(addr - 60) != 0x38810138)
		return;
	WriteMacInt32(addr, NativeOpcode(NATIVE_ICON_DEPTH));
	FlushCodeCache(addr, addr + 4);
	VideoLog("Icon Services depth read put right at %08x", addr);
	fprintf(stderr, "video: Icon Services depth read put right at %08x\n", (unsigned)addr);
}
#endif

static void patch_icon_depth(void)
{
#if EMULATED_PPC
	// Icon Services' quick plot routine, where it reads the current device's
	// pixel size (checked further by icon_depth_found)
	static const uint8 code[4] = { 0xaa,0xc3,0x00,0x20 };
	static uint32 pos = 0;
	if (displays_differ_in_depth())
		search_ram(pos, code, sizeof(code), icon_depth_found);
#endif
}

// From the VBL interrupt
void VideoConnectInterrupt(void)
{
	patch_finder_row_bytes();
	patch_icon_depth();
	for (int i = 0; i < VIDEO_EXTRA_MAX; i++) {
		ExtraDisplay *x = &extras[i];
		if (!x->present || !x->data)
			continue;
		if (x->data->interruptsEnabled)				// Its vertical blanking interrupt
			VSLDoInterruptService(x->data->vslServiceID);
		if (x->req_w) {
			const int w = x->req_w, h = x->req_h;
			x->req_w = 0;
			const bool ok = extra_set_size(x, w, h);
			VideoLog("display %d now %dx%d: %s", i + 2, w, h, ok ? "new mode offered" : "nothing to do");
			if (ok)
				x->connect_pending = true;
		}
		if (x->connect_pending && x->connect_service) {
			x->connect_pending = false;
			x->generation++;
			int16 err = VSLDoInterruptService(x->connect_service);
			VideoLog("display %d: connect interrupt raised (%s), result %d", i + 2, x->inactive ? "inactive" : "active", err);
		}
	}

	if (!connect_pending || !connect_service_id)
		return;
	connect_pending = false;
	if (size_request_w) {
		extern bool video_new_display_size(int w, int h);
		uint32 old_id = VModes[cur_mode].viAppleID;
		bool ok = video_new_display_size(size_request_w, size_request_h);
		VideoLog("display now %dx%d: %s", size_request_w, size_request_h, ok ? "new mode offered" : "nothing to do");
		size_request_w = 0;
		if (!ok)
			return;
		hidden_mode_id = old_id;
		connect_generation++;
		if (video_has_held_sizes() && !standard_held) {
			standard_held = true;
			VideoLog("standard sizes held back until the Display Manager has picked a mode");
		}
	}
	int16 err = VSLDoInterruptService(connect_service_id);
	VideoLog("connect interrupt raised, result %d", err);
}

static int16 VideoOpen(uint32 pb, VidLocals *csSave)
{
	D(bug("Video Open\n"));
	standard_held = true;			// Until the Display Manager has picked a mode (see mode_held)

	// Set up VidLocals
	csSave->saveBaseAddr = screen_base;
	csSave->saveData = VModes[cur_mode].viAppleID;// First mode ...
	csSave->saveMode = VModes[cur_mode].viAppleMode;
	csSave->savePage = 0;
	csSave->saveVidParms = 0;			// Add the right table
	csSave->luminanceMapping = false;
	csSave->cursorHardware = UseHardwareCursor();
	csSave->cursorX = 0;
	csSave->cursorY = 0;
	csSave->cursorVisible = 0;
	csSave->cursorSet = 0;
	csSave->cursorHotFlag = false;
	csSave->cursorHotX = 0;
	csSave->cursorHotY = 0;

	// Find and set default gamma table
	csSave->gammaTable = 0;
	csSave->maxGammaTableSize = 0;
	set_gamma(csSave, 0);

	// Install and activate interrupt service
	SheepVar32 theServiceID = 0;
	VSLNewInterruptService(csSave->regEntryID, FOURCC('v','b','l',' '), theServiceID.addr());
	csSave->vslServiceID = theServiceID.value();
	D(bug(" Interrupt ServiceID %08lx\n", csSave->vslServiceID));
	csSave->interruptsEnabled = true;

	if (!ctx->primary) {
		SheepVar32 id2 = 0;
		VSLNewInterruptService(csSave->regEntryID, FOURCC('d','c','i',' '), id2.addr());
		ctx->x->connect_service = id2.value();
		return noErr;
	}

	SheepVar32 connectID = 0;
	int16 cerr = VSLNewInterruptService(csSave->regEntryID, FOURCC('d','c','i',' '), connectID.addr());
	connect_service_id = connectID.value();
	VideoLog("open: connect service %08x, result %d", connect_service_id, cerr);

	return noErr;
}


/*
 *  Video driver control routine
 */

static bool allocate_gamma_table(VidLocals *csSave, uint32 size)
{
	if (size > csSave->maxGammaTableSize) {
		if (csSave->gammaTable) {
			Mac_sysfree(csSave->gammaTable);
			csSave->gammaTable = 0;
			csSave->maxGammaTableSize = 0;
		}
		if ((csSave->gammaTable = Mac_sysalloc(size)) == 0)
			return false;
		csSave->maxGammaTableSize = size;
	}
	return true;
}

static int16 set_gamma(VidLocals *csSave, uint32 gamma)
{
	if (gamma == 0) { // Build linear ramp, 256 entries

		// Allocate new table, if necessary
		if (!allocate_gamma_table(csSave, SIZEOF_GammaTbl + 256))
			return memFullErr;

		// Initialize header
		WriteMacInt16(csSave->gammaTable + gVersion, 0);		// A  version 0 style of the GammaTbl structure
		WriteMacInt16(csSave->gammaTable + gType, 0);			// Frame buffer hardware invariant
		WriteMacInt16(csSave->gammaTable + gFormulaSize, 0);	// No formula data, just correction data
		WriteMacInt16(csSave->gammaTable + gChanCnt, 1);		// Apply same correction to Red, Green, & Blue
		WriteMacInt16(csSave->gammaTable + gDataCnt, 256);		// gDataCnt == 2^^gDataWidth
		WriteMacInt16(csSave->gammaTable + gDataWidth, 8);		// 8 bits of significant data per entry

		// Build the linear ramp
		uint32 p = csSave->gammaTable + gFormulaData;
		
		for (int i=0; i<256; i++) {
			WriteMacInt8(p + i, i);
			if (ctx->primary)
				mac_gamma[i].red = mac_gamma[i].green = mac_gamma[i].blue = i;
		}
		if (ctx->primary) {
			video_set_gamma(256);
			gamma_listener();
		}
	} else { // User-supplied gamma table

		// Validate header
		if (ReadMacInt16(gamma + gVersion) != 0)
			return paramErr;
		if (ReadMacInt16(gamma + gType) != 0)
			return paramErr;
		int chan_cnt = ReadMacInt16(gamma + gChanCnt);
		if (chan_cnt != 1 && chan_cnt != 3)
			return paramErr;
		int data_width = ReadMacInt16(gamma + gDataWidth);
		if (data_width > 8)
			return paramErr;
		int data_cnt = ReadMacInt16(gamma + gDataCnt);
		if (data_cnt != (1 << data_width))
			return paramErr;

		// Allocate new table, if necessary
		int size = SIZEOF_GammaTbl + ReadMacInt16(gamma + gFormulaSize) + chan_cnt * data_cnt;
		if (!allocate_gamma_table(csSave, size))
			return memFullErr;

		// Copy table
		Mac2Mac_memcpy(csSave->gammaTable, gamma, size);
		
		// Save new gamma data for video impl. SheepRazor: the data starts
		// after the formula data (upstream added the field's offset, 4,
		// instead of its value, and so read each channel 4 entries late), a
		// table of fewer than 8 bits is indexed by a colour's top bits, as
		// SetEntries does below, and the values are kept as they are: a ramp
		// need not rise (the hosts that want one that does see to it).
		{
			const uint32 p = csSave->gammaTable + gFormulaData + ReadMacInt16(gamma + gFormulaSize);
			const uint32 p_red = p;
			const uint32 p_green = chan_cnt == 3 ? p + data_cnt : p;
			const uint32 p_blue = chan_cnt == 3 ? p + data_cnt * 2 : p;
			const int shift = 8 - data_width;
			for (int i = 0; i < 256; i++) {
				mac_gamma[i].red = ReadMacInt8(p_red + (i >> shift));
				mac_gamma[i].green = ReadMacInt8(p_green + (i >> shift));
				mac_gamma[i].blue = ReadMacInt8(p_blue + (i >> shift));
			}
			if (ctx->primary)
				gamma_listener();
		}
		video_set_gamma(256);
	}
	return noErr;
}

static int16 VideoControl(uint32 pb, VidLocals *csSave)
{
	int16 code = ReadMacInt16(pb + csCode);
	VideoLog("control %d%s", code, ctx->primary ? "" : " (another display)");
	D(bug("VideoControl %d: ", code));
	uint32 param = ReadMacInt32(pb + csParam);
	if (!ctx->primary) {
		// No host video mode of their own to change, and no gamma: their
		// colours (SetEntries, below) go to their own table
		switch (code) {
			case cscSetMode:			// The depth only, at the current resolution
				WriteMacInt32(param + csData, csSave->saveData);
				return extra_mode_change(csSave, param);
			case cscSwitchMode:
				return extra_mode_change(csSave, param);
			case cscSetGamma:
				return noErr;
		}
	}
	switch (code) {

		case cscReset:									// VidReset
			D(bug("VidReset\n"));
			return controlErr;

		case cscKillIO:									// VidKillIO
			D(bug("VidKillIO\n"));
			return controlErr;

		case cscSetMode:								// SetVidMode
			D(bug("SetVidMode\n"));
			D(bug("mode:%04x page:%04x \n", ReadMacInt16(param + csMode),
				ReadMacInt16(param + csPage)));
			WriteMacInt32(param + csData, csSave->saveData);
			return video_mode_change(csSave, param);

		case cscSetEntries: {							// SetEntries
			D(bug("SetEntries\n"));					
			if (VModes[cur_mode].viAppleMode > APPLE_8_BIT) return controlErr;
			uint32 s_pal = ReadMacInt32(param + csTable);
			uint16 start = ReadMacInt16(param + csStart);
			uint16 count = ReadMacInt16(param + csCount);
			if (s_pal == 0 || count > 256) return controlErr;

			// Preparations for gamma correction
			bool do_gamma = false;
			uint8 *red_gamma = NULL;
			uint8 *green_gamma = NULL;
			uint8 *blue_gamma = NULL;
			int gamma_data_width = 0;
			if (csSave->gammaTable) {
#ifdef __BEOS__
				// Windows are gamma-corrected by BeOS
				const bool can_do_gamma = (display_type == DIS_SCREEN);
#else
				const bool can_do_gamma = true;
#endif
				if (can_do_gamma) {
					uint32 gamma_table = csSave->gammaTable;
					red_gamma = Mac2HostAddr(gamma_table + gFormulaData + ReadMacInt16(gamma_table + gFormulaSize));
					int chan_cnt = ReadMacInt16(gamma_table + gChanCnt);
					if (chan_cnt == 1)
						green_gamma = blue_gamma = red_gamma;
					else {
						int ofs = ReadMacInt16(gamma_table + gDataCnt);
						green_gamma = red_gamma + ofs;
						blue_gamma = green_gamma + ofs;
					}
					gamma_data_width = ReadMacInt16(gamma_table + gDataWidth);
					do_gamma = true;
				}
			}

			// Set palette (the first display's, or this one's own)
			rgb_color *const pal = ctx->primary ? mac_pal : ctx->x->pal;
			rgb_color *d_pal;
			if (start == 0xffff) {			// Indexed
				for (int i=0; i<=count; i++) {
					d_pal = pal + (ReadMacInt16(s_pal + csValue) & 0xff);
					uint8 red = (uint16)ReadMacInt16(s_pal + csRed) >> 8;
					uint8 green = (uint16)ReadMacInt16(s_pal + csGreen) >> 8;
					uint8 blue = (uint16)ReadMacInt16(s_pal + csBlue) >> 8;
					if (csSave->luminanceMapping)
						red = green = blue = (red * 0x4ccc + green * 0x970a + blue * 0x1c29) >> 16;
					if (do_gamma) {
						red = red_gamma[red >> (8 - gamma_data_width)];
						green = green_gamma[green >> (8 - gamma_data_width)];
						blue = blue_gamma[blue >> (8 - gamma_data_width)];
					}
					(*d_pal).red = red;
					(*d_pal).green = green;
					(*d_pal).blue = blue;
					s_pal += 8;
				}
			} else {						// Sequential
				if (start + count > 255)
					return paramErr;
				d_pal = pal + start;
				for (int i=0; i<=count; i++) {
					uint8 red = (uint16)ReadMacInt16(s_pal + csRed) >> 8;
					uint8 green = (uint16)ReadMacInt16(s_pal + csGreen) >> 8;
					uint8 blue = (uint16)ReadMacInt16(s_pal + csBlue) >> 8;
					if (csSave->luminanceMapping)
						red = green = blue = (red * 0x4ccc + green * 0x970a + blue * 0x1c29) >> 16;
					if (do_gamma) {
						red = red_gamma[red >> (8 - gamma_data_width)];
						green = green_gamma[green >> (8 - gamma_data_width)];
						blue = blue_gamma[blue >> (8 - gamma_data_width)];
					}
					(*d_pal).red = red;
					(*d_pal).green = green;
					(*d_pal).blue = blue;
					d_pal++;
					s_pal += 8;
				}
			}
			if (ctx->primary)
				video_set_palette();
			else
				ctx->x->pal_gen++;		// The host side reads it at its next frame
			return noErr;
		}

		case cscSetGamma: {							// SetGamma
			uint32 user_table = ReadMacInt32(param + csGTable);
			D(bug("SetGamma %08x\n", user_table));
			return set_gamma(csSave, user_table);
		}

		case cscGrayPage: {							// GrayPage
			D(bug("GrayPage %d\n", ReadMacInt16(param + csPage)));
			if (ReadMacInt16(param + csPage))
				return paramErr;

			uint32 pattern[6] = {
				0xaaaaaaaa,		// 1 bpp
				0xcccccccc,		// 2 bpp
				0xf0f0f0f0,		// 4 bpp
				0xff00ff00,		// 8 bpp
				0xffff0000,		// 16 bpp
				0xffffffff		// 32 bpp
			};
			uint32 p = csSave->saveBaseAddr;
			uint32 pat = pattern[VModes[cur_mode].viAppleMode - APPLE_1_BIT];
			bool invert = (VModes[cur_mode].viAppleMode == APPLE_32_BIT);
			for (uint32 y=0; y<VModes[cur_mode].viYsize; y++) {
				for (uint32 x=0; x<VModes[cur_mode].viRowBytes; x+=4) {
					WriteMacInt32(p + x, pat);
					if (invert)
						pat = ~pat;
				}
				p += VModes[cur_mode].viRowBytes;
				pat = ~pat;
			}
			return noErr;
		}

		case cscSetGray:							// SetGray
			D(bug("SetGray %02x\n", ReadMacInt8(param)));
			csSave->luminanceMapping = ReadMacInt8(param);
			return noErr;

		case cscSetInterrupt:						// SetInterrupt
			D(bug("SetInterrupt\n"));
			csSave->interruptsEnabled = !ReadMacInt8(param);
			return noErr;

		case cscDirectSetEntries:					// DirectSetEntries
			D(bug("DirectSetEntries\n"));
			return controlErr;

		case cscSetDefaultMode:						// SetDefaultMode
			D(bug("SetDefaultMode\n"));
			return controlErr;

		case cscSwitchMode:
			VideoLog("switch to mode %02x, depth %02x", ReadMacInt32(param + csData), ReadMacInt16(param + csMode));
			D(bug("cscSwitchMode (Display Manager support) \nMode:%02x ID:%04x Page:%d\n",
			  ReadMacInt16(param + csMode), ReadMacInt32(param + csData), ReadMacInt16(param + csPage)));
			return video_mode_change(csSave, param);

		case cscSavePreferredConfiguration:
			D(bug("SavePreferredConfiguration\n"));
			save_conf_id = ReadMacInt32(param + csData);
			save_conf_mode = ReadMacInt16(param + csMode);
			VideoLog("preferred configuration saved: mode %02x, depth %02x", (unsigned)save_conf_id, (unsigned)save_conf_mode);
			if (ctx->primary && standard_held && video_has_held_sizes()) {
				standard_held = false;
				VideoLog("standard sizes offered from now on");
			}
			return noErr;

		case cscSetHardwareCursor: {
//			D(bug("SetHardwareCursor\n"));

			if (!csSave->cursorHardware)
				return controlErr;

			// SheepRazor: any format the host can show exactly (see "The
			// guest's cursor" above); the hot spot comes with the next Draw
			// that shows it, as QuickDraw does not pass it here.
			csSave->cursorSet = false;
			const uint32 serial = ++cursor_serial;
			CursorLog("set #%u", serial);
			bool bw = true;
			const char *why = decode_cursor(ReadMacInt32(param), cursor_staged, bw);
			// Grabbed in window mode, QuickDraw draws the pointer. Not in
			// seamless mode (no VIDEO_CURSOR_EXACT), where a cursor drawn into
			// the frame would be left in guest windows: the host takes every
			// cursor there, and hides it while grabbed.
			if (why == NULL && video_cursor_hidden && (video_cursor_caps & VIDEO_CURSOR_EXACT))
				why = "the host hides its pointer (mouse grabbed)";
			if (why == NULL && !video_can_change_cursor())
				why = "the host cannot change its pointer";
			if (why) {
				CursorLog(" declined: %s; QuickDraw draws it", why);
				cursor_is_staged = false;
				video_cursor_on_host = false;
				if (MacCursorImage.width) {
					// Off the host, if a Draw has not hidden it already
					MacCursorImage.width = 0;
					if (video_cursor_caps & VIDEO_CURSOR_COLOR)
						video_set_cursor();
				}
				return controlErr;
			}
			cursor_staged.serial = serial;
			cursor_is_staged = true;
			MacCursorImage.width = 0;		// Not shown until it has its hot spot
			video_cursor_on_host = false;
			if (bw) {
				// For the older back ends
				uint32 pixmap = ReadMacInt32(ReadMacInt32(ReadMacInt32(param) + ciCursorPixMap));
				uint32 bitmap = ReadMacInt32(ReadMacInt32(ReadMacInt32(param) + ciCursorBitMask));
				Mac2Host_memcpy(MacCursor + 4, ReadMacInt32(pixmap), 32);
				Mac2Host_memcpy(MacCursor + 4 + 32, ReadMacInt32(bitmap), 32);
			}
			CursorLog(" accepted: %d x %d%s", cursor_staged.width, cursor_staged.height,
				cursor_staged.inverted ? ", with inverting pixels shown black" : "");

			// Logged when the picture changes, or another display is given it
			// (QuickDraw sets each cursor on every display, one after another)
			static uint32 set_sum = 0;
			static const VidLocals *set_on = NULL;
			const uint32 sum = cursor_sum(cursor_staged);
			const bool changed = sum != set_sum;
			if (changed || set_on != csSave)
				VideoLog("cursor %s on display %d", changed ? "picture set" : "picture given", ctx_display());
			set_sum = sum;
			set_on = csSave;

			csSave->cursorSet = true;
			csSave->cursorHotFlag = true;
			return noErr;
		}

		case cscDrawHardwareCursor: {
//			D(bug("DrawHardwareCursor\n"));

			if (!csSave->cursorHardware)
				return controlErr;

			uint32 oldVisible = csSave->cursorVisible;
			const int display = ctx_display();

			csSave->cursorX = ReadMacInt32(param + csCursorX);
			csSave->cursorY = ReadMacInt32(param + csCursorY);
			csSave->cursorVisible = ReadMacInt32(param + csCursorVisible);
			bool changed = (csSave->cursorVisible != oldVisible);
			if (changed) {
				if (display == 1)
					CursorLog("draw: %s at %d,%d", csSave->cursorVisible ? "show" : "hide", csSave->cursorX, csSave->cursorY);
				else
					CursorLog("draw: %s at %d,%d on display %d", csSave->cursorVisible ? "show" : "hide", csSave->cursorX, csSave->cursorY, display);
				VideoLog("cursor %s on display %d at %d,%d (shown on any display: %s)", csSave->cursorVisible ? "shown" : "hidden",
					display, (int)csSave->cursorX, (int)csSave->cursorY, VideoCursorShown() ? "yes" : "no");
			}

			// SheepRazor: the hot spot. QuickDraw draws the cursor with its
			// hot spot on the mouse (the low-memory global Mouse, which it
			// sets before it draws), so the hot spot is the mouse position
			// less the position drawn at. Taken at the first Draw that shows
			// a cursor after its Set. Upstream inferred it from the change of
			// position across the Set, and forced (1, 1) for the arrow. The
			// position drawn at is the display's own, and Mouse is global: on
			// a display other than the main one, its origin is added
			// (display_origin). As QuickDraw sets each cursor on every
			// display, the Draw that shows it is on the display the pointer
			// is on, wherever that is.
			if (csSave->cursorVisible) {
				int origin_x = 0, origin_y = 0;
				display_origin(csSave, origin_x, origin_y);
				const int hot_x = (int16)ReadMacInt16(0x832) - (origin_x + csSave->cursorX);
				const int hot_y = (int16)ReadMacInt16(0x830) - (origin_y + csSave->cursorY);
				if (cursor_is_staged) {
					if (hot_x >= 0 && hot_y >= 0 && hot_x < cursor_staged.width && hot_y < cursor_staged.height) {
						cursor_is_staged = false;
						cursor_staged.hot_x = hot_x;
						cursor_staged.hot_y = hot_y;
						MacCursorImage = cursor_staged;
						hot_other_count = 0;
						changed = true;
						CursorLog(" #%u hot spot %d,%d: to the host", MacCursorImage.serial, hot_x, hot_y);
					} else
						CursorLog(" #%u hot spot %d,%d is outside it; waiting for the next Draw", cursor_staged.serial, hot_x, hot_y);
				} else if (MacCursorImage.width && (hot_x != MacCursorImage.hot_x || hot_y != MacCursorImage.hot_y)) {
					// Not expected. Taken if it holds for three Draws in a row
					if (hot_x == hot_other_x && hot_y == hot_other_y)
						hot_other_count++;
					else {
						hot_other_x = hot_x;
						hot_other_y = hot_y;
						hot_other_count = 1;
					}
					CursorLog(" #%u hot spot %d,%d here, not %d,%d (%d in a row)", MacCursorImage.serial, hot_x, hot_y,
						MacCursorImage.hot_x, MacCursorImage.hot_y, hot_other_count);
					if (hot_other_count >= 3 && hot_x >= 0 && hot_y >= 0 && hot_x < MacCursorImage.width && hot_y < MacCursorImage.height) {
						MacCursorImage.hot_x = hot_x;
						MacCursorImage.hot_y = hot_y;
						hot_other_count = 0;
						changed = true;
						CursorLog(" #%u hot spot now %d,%d", MacCursorImage.serial, hot_x, hot_y);
					}
				} else
					hot_other_count = 0;
				if (MacCursorImage.width && (MacCursor[2] != MacCursorImage.hot_x || MacCursor[3] != MacCursorImage.hot_y)) {
					MacCursor[2] = csSave->cursorHotX = MacCursorImage.hot_x;
					MacCursor[3] = csSave->cursorHotY = MacCursorImage.hot_y;
					changed = true;
				}
			}
			csSave->cursorHotFlag = false;
			// On any display: crossing, the display left hides the cursor
			video_cursor_on_host = MacCursorImage.width && VideoCursorShown();

			if (changed && ((video_cursor_caps & VIDEO_CURSOR_COLOR) || video_can_change_cursor()))
				video_set_cursor();

			return noErr;
		}

		case 43: {	// Driver Gestalt
			uint32 sel = ReadMacInt32(pb + csParam);
			D(bug(" driver gestalt %c%c%c%c\n", sel >> 24, sel >> 16,  sel >> 8, sel));
			switch (sel) {
				case FOURCC('v','e','r','s'):
					WriteMacInt32(pb + csParam + 4, 0x01008000);
					break;
				case FOURCC('i','n','t','f'):
					WriteMacInt32(pb + csParam + 4, FOURCC('c','a','r','d'));
					break;
				case FOURCC('s','y','n','c'):
					WriteMacInt32(pb + csParam + 4, 0x01000000);
					break;
				default:
					return statusErr;
			};
			return noErr;
		}

		default:
			D(bug(" unknown control code %d\n", code));
			return controlErr;
	}
}


/*
 *  Video driver status routine
 */

// Search for given AppleID in mode table
static bool has_mode(uint32 id)
{
	if (id == ctx_hidden_id() || mode_held(id))
		return false;
	VideoInfo *p = VModes;
	while (p->viType != DIS_INVALID) {
		if (p->viAppleID == id)
			return true;
		p++;
	}
	return false;
}

// Find maximum depth for given AppleID
static uint32 max_depth(uint32 id)
{
	uint32 max = APPLE_1_BIT;
	VideoInfo *p = VModes;
	while (p->viType != DIS_INVALID) {
		if (p->viAppleID == id && p->viAppleMode > max)
			max = p->viAppleMode;
		p++;
	}
	return max;
}

// Get X/Y size of specified resolution
static void get_size_of_resolution(int id, uint32 &x, uint32 &y)
{
	VideoInfo *p = VModes;
	while (p->viType != DIS_INVALID) {
		if (p->viAppleID == id) {
			x = p->viXsize;
			y = p->viYsize;
			return;
		}
		p++;
	}
	x = y = 0;
}

static int16 VideoStatus(uint32 pb, VidLocals *csSave)
{
	int16 code = ReadMacInt16(pb + csCode);
	VideoLog("status %d%s", code, ctx->primary ? "" : " (another display)");
	D(bug("VideoStatus %d: ", code));
	uint32 param = ReadMacInt32(pb + csParam);
	switch (code) {

		case cscGetMode:							// GetMode
			D(bug("GetMode\n"));
			WriteMacInt32(param + csBaseAddr, csSave->saveBaseAddr);
			WriteMacInt16(param + csMode, csSave->saveMode);
			WriteMacInt16(param + csPage, csSave->savePage);
			D(bug("return: mode:%04x page:%04x ", ReadMacInt16(param + csMode),
				ReadMacInt16(param + csPage)));
			D(bug("base address %08lx\n", ReadMacInt32(param + csBaseAddr)));
			return noErr;

		case cscGetEntries: {						// GetEntries
			D(bug("GetEntries\n"));	
			uint32 d_pal = ReadMacInt32(param + csTable);
			uint16 start = ReadMacInt16(param + csStart);
			uint16 count = ReadMacInt16(param + csCount);
			const rgb_color *const pal = ctx->primary ? mac_pal : ctx->x->pal;	// As SetEntries
			const rgb_color *s_pal;
			if ((VModes[cur_mode].viAppleMode == APPLE_32_BIT)||
				(VModes[cur_mode].viAppleMode == APPLE_16_BIT)) {
				D(bug("ERROR: GetEntries in direct mode \n"));
				return statusErr;
			}

			if (start == 0xffff) {		// Indexed
				for (uint16 i=0;i<count;i++) {
					s_pal = pal + (ReadMacInt16(d_pal + csValue) & 0xff);
					uint8 red = (*s_pal).red;
					uint8 green = (*s_pal).green;
					uint8 blue = (*s_pal).blue;
					WriteMacInt16(d_pal + csRed, red * 0x0101);
					WriteMacInt16(d_pal + csGreen, green * 0x0101);
					WriteMacInt16(d_pal + csBlue, blue * 0x0101);
					d_pal += 8;
				}
			} else {					// Sequential
				if (start + count > 255)
					return paramErr;
				s_pal = pal + start;
				for (uint16 i=0;i<count;i++) {
					uint8 red = (*s_pal).red;
					uint8 green = (*s_pal).green;
					uint8 blue = (*s_pal).blue;
					s_pal++;
					WriteMacInt16(d_pal + csRed, red * 0x0101);
					WriteMacInt16(d_pal + csGreen, green * 0x0101);
					WriteMacInt16(d_pal + csBlue, blue * 0x0101);
					d_pal += 8;
				}
			};
			return noErr;
		}

		case cscGetPageCnt:						// GetPage
			D(bug("GetPage\n"));
			WriteMacInt16(param + csPage, 1);
			return noErr;

		case cscGetPageBase:						// GetPageBase
			D(bug("GetPageBase\n"));
			WriteMacInt32(param + csBaseAddr, csSave->saveBaseAddr);
			return noErr;

		case cscGetGray:							// GetGray
			D(bug("GetGray\n"));
			WriteMacInt8(param, csSave->luminanceMapping ? 1 : 0);
			return noErr;

		case cscGetInterrupt:						// GetInterrupt
			D(bug("GetInterrupt\n"));
			WriteMacInt8(param, csSave->interruptsEnabled ? 0 : 1);
			return noErr;

		case cscGetGamma:							// GetGamma
			D(bug("GetGamma\n"));
			WriteMacInt32(param, (uint32)csSave->gammaTable);
			return noErr;

		case cscGetDefaultMode:						// GetDefaultMode
			D(bug("GetDefaultMode\n"));
			return statusErr;

		case cscGetCurMode:							// GetCurMode
			D(bug("GetCurMode\n"));
			WriteMacInt16(param + csMode, csSave->saveMode);
			WriteMacInt32(param + csData, csSave->saveData);
			WriteMacInt16(param + csPage, csSave->savePage);
			WriteMacInt32(param + csBaseAddr, csSave->saveBaseAddr);
			
			D(bug("return: mode:%04x ID:%08lx page:%04x ", ReadMacInt16(param + csMode),
				ReadMacInt32(param + csData), ReadMacInt16(param + csPage)));
			D(bug("base address %08lx\n", ReadMacInt32(param + csBaseAddr)));
			return noErr;

		case cscGetConnection:						// GetConnection
			D(bug("GetConnection\n"));
			WriteMacInt16(param + csDisplayType, kMultiModeCRT3Connect);
			WriteMacInt8(param + csConnectTaggedType, 6);
			WriteMacInt8(param + csConnectTaggedData, 0x23);
			WriteMacInt32(param + csConnectFlags, (1<<kAllModesValid)|(1<<kAllModesSafe));
			if (ctx->x && ctx->x->generation) {
				WriteMacInt8(param + csConnectTaggedData, 0x23 + (ctx->x->generation & 1));
				WriteMacInt32(param + csConnectFlags, (1<<kAllModesValid)|(1<<kAllModesSafe)|(1<<2)
					| (ctx->x->inactive ? (1 << 9) : 0));		// Bit 9: the connection is not in use
			}
			if (connect_generation && ctx->primary) {
				// A display that reports what it is, and a different one
				// from last time: the Display Manager then lists the
				// resolutions again and switches to one of them
				WriteMacInt8(param + csConnectTaggedData, 0x23 + (connect_generation & 1));
				WriteMacInt32(param + csConnectFlags, (1<<kAllModesValid)|(1<<kAllModesSafe)|(1<<2));
			}
			WriteMacInt32(param + csDisplayComponent, 0);
			return noErr;

		case cscGetModeBaseAddress:
			D(bug("GetModeBaseAddress (obsolete !) \n"));
			return statusErr;

		case cscGetPreferredConfiguration:
			D(bug("GetPreferredConfiguration \n"));
			WriteMacInt16(param + csMode, save_conf_mode);
			WriteMacInt32(param + csData, save_conf_id);
			return noErr;

		case cscGetNextResolution: {
			D(bug("GetNextResolution \n"));
			// The flags and the reserved field after them are ours to fill:
			// nothing set (as PocketShaver does, see COPYRIGHT), whatever
			// the caller left there
			WriteMacInt32(param + csResolutionFlags, 0);
			WriteMacInt32(param + csResolutionFlags + 4, 0);
			unsigned int work_id = ReadMacInt32(param + csPreviousDisplayModeID);
			switch (work_id) {
				case kDisplayModeIDCurrent:
					work_id = csSave->saveData;
					break;
				case kDisplayModeIDFindFirstResolution:
					work_id = APPLE_ID_MIN;
					while (!has_mode(work_id)) {
						work_id ++;
						if (work_id > APPLE_ID_MAX) {		// Nothing to offer: say so, do not loop for ever
							WriteMacInt32(param + csRIDisplayModeID, kDisplayModeIDNoMoreResolutions);
							return noErr;
						}
					}
					break;
				default:
					if (!has_mode(work_id))
						return paramErr;
					work_id++;
					while (!has_mode(work_id)) {
						work_id++;
						if (work_id > APPLE_ID_MAX) {
							WriteMacInt32(param + csRIDisplayModeID, kDisplayModeIDNoMoreResolutions);
							return noErr;
						}
					}
					break;
			}
			WriteMacInt32(param + csRIDisplayModeID, work_id);
			WriteMacInt16(param + csMaxDepthMode, max_depth(work_id));
			switch (work_id) {
				case APPLE_640x480:
					WriteMacInt32(param + csHorizontalPixels, 640);
					WriteMacInt32(param + csVerticalLines, 480);
					WriteMacInt32(param + csRefreshRate, 75<<16);
					break;
				case APPLE_W_640x480:
					WriteMacInt32(param + csHorizontalPixels, 640);
					WriteMacInt32(param + csVerticalLines, 480);
					WriteMacInt32(param + csRefreshRate, 60<<16);
					break;
				case APPLE_800x600:
					WriteMacInt32(param + csHorizontalPixels, 800);
					WriteMacInt32(param + csVerticalLines, 600);
					WriteMacInt32(param + csRefreshRate, 75<<16);
					break;
				case APPLE_W_800x600:
					WriteMacInt32(param + csHorizontalPixels, 800);
					WriteMacInt32(param + csVerticalLines, 600);
					WriteMacInt32(param + csRefreshRate, 60<<16);
					break;
				case APPLE_1024x768:
					WriteMacInt32(param + csHorizontalPixels, 1024);
					WriteMacInt32(param + csVerticalLines, 768);
					WriteMacInt32(param + csRefreshRate, 75<<16);
					break;
				case APPLE_1152x768:
					WriteMacInt32(param + csHorizontalPixels, 1152);
					WriteMacInt32(param + csVerticalLines, 768);
					WriteMacInt32(param + csRefreshRate, 75<<16);
					break;
				case APPLE_1152x900:
					WriteMacInt32(param + csHorizontalPixels, 1152);
					WriteMacInt32(param + csVerticalLines, 900);
					WriteMacInt32(param + csRefreshRate, 75<<16);
					break;
				case APPLE_1280x1024:
					WriteMacInt32(param + csHorizontalPixels, 1280);
					WriteMacInt32(param + csVerticalLines, 1024);
					WriteMacInt32(param + csRefreshRate, 75<<16);
					break;
				case APPLE_1600x1200:
					WriteMacInt32(param + csHorizontalPixels, 1600);
					WriteMacInt32(param + csVerticalLines, 1200);
					WriteMacInt32(param + csRefreshRate, 75<<16);
					break;
				case APPLE_CUSTOM:
				case APPLE_CUSTOM2: {
					uint32 x, y;
					get_size_of_resolution(work_id, x, y);
					WriteMacInt32(param + csHorizontalPixels, x);
					WriteMacInt32(param + csVerticalLines, y);
					// What the guest is told, nothing more. 60 is what it
					// gets: its vertical blanking interrupt and the redraw
					// of the host window both run at about 60 Hz.
					WriteMacInt32(param + csRefreshRate, 60<<16);
					break;
				}
			}
			{
				// The size is the mode table's, where it has the ID: seamless
				// mode gives 1152x870 the ID of 1152x900 (APPLE_1152x900)
				uint32 x, y;
				get_size_of_resolution(work_id, x, y);
				if (x && y) {
					WriteMacInt32(param + csHorizontalPixels, x);
					WriteMacInt32(param + csVerticalLines, y);
				}
			}
			VideoLog("resolution %02x: %dx%d, depths to %d", work_id, (int)ReadMacInt32(param + csHorizontalPixels),
				(int)ReadMacInt32(param + csVerticalLines), (int)ReadMacInt16(param + csMaxDepthMode));
			return noErr;
		}

		case cscGetVideoParameters:					// GetVideoParameters
			D(bug("GetVideoParameters ID:%08lx Depth:%04x\n",
				ReadMacInt32(param + csDisplayModeID),
				ReadMacInt16(param + csDepthMode)));

			// find right video mode						
			for (int i=0; VModes[i].viType!=DIS_INVALID; i++) {
				if ((ReadMacInt16(param + csDepthMode) == VModes[i].viAppleMode) &&
					(ReadMacInt32(param + csDisplayModeID) == VModes[i].viAppleID)) {
					uint32 vpb = ReadMacInt32(param + csVPBlockPtr);
					WriteMacInt32(vpb + vpBaseOffset, 0);
					WriteMacInt16(vpb + vpRowBytes, VModes[i].viRowBytes);
					WriteMacInt16(vpb + vpBounds, 0);
					WriteMacInt16(vpb + vpBounds + 2, 0);
					WriteMacInt16(vpb + vpBounds + 4, VModes[i].viYsize);
					WriteMacInt16(vpb + vpBounds + 6, VModes[i].viXsize);
					WriteMacInt16(vpb + vpVersion, 0);		// Pixel Map version number
					WriteMacInt16(vpb + vpPackType, 0);
					WriteMacInt32(vpb + vpPackSize, 0);
					WriteMacInt32(vpb + vpPlaneBytes, 0);
					WriteMacInt32(vpb + vpHRes, 0x00480000);	// horiz res of the device (ppi)
					WriteMacInt32(vpb + vpVRes, 0x00480000);	// vert res of the device (ppi)
					switch (VModes[i].viAppleMode) {
						case APPLE_1_BIT:
							WriteMacInt16(vpb + vpPixelType, 0); 
							WriteMacInt16(vpb + vpPixelSize, 1);
							WriteMacInt16(vpb + vpCmpCount, 1);
							WriteMacInt16(vpb + vpCmpSize, 1);
							WriteMacInt32(param + csDeviceType, 0); // CLUT
							break;
						case APPLE_2_BIT:
							WriteMacInt16(vpb + vpPixelType, 0); 
							WriteMacInt16(vpb + vpPixelSize, 2);
							WriteMacInt16(vpb + vpCmpCount, 1);
							WriteMacInt16(vpb + vpCmpSize, 2);
							WriteMacInt32(param + csDeviceType, 0); // CLUT
							break;
						case APPLE_4_BIT:
							WriteMacInt16(vpb + vpPixelType, 0); 
							WriteMacInt16(vpb + vpPixelSize, 4);
							WriteMacInt16(vpb + vpCmpCount, 1);
							WriteMacInt16(vpb + vpCmpSize, 4);
							WriteMacInt32(param + csDeviceType, 0); // CLUT
							break;
						case APPLE_8_BIT:
							WriteMacInt16(vpb + vpPixelType, 0); 
							WriteMacInt16(vpb + vpPixelSize, 8);
							WriteMacInt16(vpb + vpCmpCount, 1);
							WriteMacInt16(vpb + vpCmpSize, 8);
							WriteMacInt32(param + csDeviceType, 0); // CLUT
							break;
						case APPLE_16_BIT:
							WriteMacInt16(vpb + vpPixelType, 0x10); 
							WriteMacInt16(vpb + vpPixelSize, 16);
							WriteMacInt16(vpb + vpCmpCount, 3);
							WriteMacInt16(vpb + vpCmpSize, 5);
							WriteMacInt32(param + csDeviceType, 2); // DIRECT
							break;
						case APPLE_32_BIT:
							WriteMacInt16(vpb + vpPixelType, 0x10); 
							WriteMacInt16(vpb + vpPixelSize, 32);
							WriteMacInt16(vpb + vpCmpCount, 3);
							WriteMacInt16(vpb + vpCmpSize, 8);
							WriteMacInt32(param + csDeviceType, 2); // DIRECT
							break;
					}
					WriteMacInt32(param + csPageCount, 1);
					WriteMacInt32(param + csDeviceType + 4, 0);	// csReserved (as PocketShaver)
					return noErr;
				}
			}
			return paramErr;

		case cscGetModeTiming:
			D(bug("GetModeTiming mode %08lx\n", ReadMacInt32(param + csTimingMode)));
			WriteMacInt32(param + csTimingFormat, kDeclROMtables);
			WriteMacInt32(param + csTimingReserved, 0);		// (as PocketShaver)
			WriteMacInt32(param + csTimingFlags, (1<<kModeValid)|(1<<kModeSafe)|(1<<kShowModeNow));		// Mode valid, safe, default and shown in Monitors panel
			for (int i=0; VModes[i].viType!=DIS_INVALID; i++) {
				if (ReadMacInt32(param + csTimingMode) == VModes[i].viAppleID && VModes[i].viAppleID != ctx_hidden_id()
				 && !mode_held(VModes[i].viAppleID)) {
					uint32 timing = timingUnknown;
					uint32 flags = (1<<kModeValid) | (1<<kShowModeNow);
					switch (VModes[i].viAppleID) {
						case APPLE_640x480:
							timing = timingVESA_640x480_75hz;
							flags |= (1<<kModeSafe);
							break;
						case APPLE_W_640x480:
							timing = timingVESA_640x480_60hz;
							flags |= (1<<kModeSafe);
							break;
						case APPLE_800x600:
							timing = timingVESA_800x600_75hz;
							flags |= (1<<kModeSafe);
							break;
						case APPLE_W_800x600:
							timing = timingVESA_800x600_60hz;
							flags |= (1<<kModeSafe);
							break;
						case APPLE_1024x768:
							timing = timingVESA_1024x768_75hz;
							break;
						case APPLE_1152x768:
							timing = timingApple_1152x870_75hz; // FIXME
							break;
						case APPLE_1152x900:
							timing = timingApple_1152x870_75hz;
							break;
						case APPLE_1280x1024:
							timing = timingVESA_1280x960_75hz;
							break;
						case APPLE_1600x1200:
							timing = timingVESA_1600x1200_75hz;
							break;
						default:
							timing = timingUnknown;
							break;
					}
					// Seamless mode offers standard sizes smaller than the
					// display beside the display's own: that one is the
					// default, the one the Display Manager goes to when the
					// display changes
					if (ctx->primary && VModes[i].viAppleID == video_display_size_id())
						flags |= (1<<kModeDefault);
					WriteMacInt32(param + csTimingData, timing);
					WriteMacInt32(param + csTimingFlags, flags);
					return noErr;
				}
			}
			return paramErr;

		case cscSupportsHardwareCursor:
			D(bug("SupportsHardwareCursor\n"));
			WriteMacInt32(param, csSave->cursorHardware);
			return noErr;

		case cscGetHardwareCursorDrawState:
			D(bug("GetHardwareCursorDrawState\n"));

			if (!csSave->cursorHardware)
				return statusErr;

			WriteMacInt32(param + csCursorX, csSave->cursorX);
			WriteMacInt32(param + csCursorY, csSave->cursorY);
			WriteMacInt32(param + csCursorVisible, csSave->cursorVisible);
			WriteMacInt32(param + csCursorSet, csSave->cursorSet);
			return noErr;

		default:
			D(bug(" unknown status code %d\n", code));
			return statusErr;
	}
}


/*
 *  Video driver close routine
 */

static int16 VideoClose(uint32 pb, VidLocals *csSave)
{
	D(bug("VideoClose\n"));

	// Delete interrupt service
	csSave->interruptsEnabled = false;
	VSLDisposeInterruptService(csSave->vslServiceID);

	return noErr;
}


/*
 *  Native (PCI) driver entry
 */

int16 VideoDoDriverIO(uint32 spaceID, uint32 commandID, uint32 commandContents, uint32 commandCode, uint32 commandKind)
{
//	D(bug("VideoDoDriverIO space %08x, command %08x, contents %08x, code %d, kind %d\n", spaceID, commandID, commandContents, commandCode, commandKind));
	int16 err = noErr;

	// Which display is this for? Initialisation names the node; every
	// other call names the driver by its reference number.
	// (A driver call can come in while another is being handled, through
	// a call into the guest; the context is put back on the way out.)
	VidLocals *data = private_data;
	VideoContext *const outer_ctx = ctx;
	ctx = &primary_ctx;
	for (int i = 0; i < VIDEO_EXTRA_MAX; i++) {
		ExtraDisplay *x = &extras[i];
		if (!x->present)
			continue;
		if (commandCode == kInitializeCommand || commandCode == kReplaceCommand) {
			if (memcmp(Mac2HostAddr(commandContents + 2), x->reg_entry, 16) != 0)
				continue;
			VideoLog("initialize: driver %d, display %d", (int)(int16)ReadMacInt16(commandContents), i + 2);
			if (x->data) {				// Left over from a restart of the guest
				if (x->data->gammaTable)
					Mac_sysfree(x->data->gammaTable);
				if (x->data->regEntryID)
					Mac_sysfree(x->data->regEntryID);
				delete x->data;
				x->data = NULL;
			}
			VidLocals *d = new VidLocals;
			memset(d, 0, sizeof(VidLocals));
			d->regEntryID = Mac_sysalloc(sizeof(RegEntryID));
			if (d->regEntryID == 0) {
				delete d;
				ctx = outer_ctx;
				return -1;
			}
			Mac2Mac_memcpy(d->regEntryID, commandContents + 2, 16);
			x->refnum = (int16)ReadMacInt16(commandContents);
			x->connect_service = 0;
			x->connect_pending = false;
			x->inactive = false;
			x->generation = 0;
			x->req_w = 0;

			// One resolution at every depth, and its frame buffer
			extern void *vm_reserved_at(size_t offset);
			x->modes[0].viType = DIS_INVALID;
			extra_set_size(x, 1024, 768);
			x->hidden_id = 0;
			uint8 *buffer = (uint8 *)vm_reserved_at(VIDEO_FIRST_BUFFER + (size_t)i * VIDEO_EXTRA_BUFFER);
			memset(buffer, 0, (size_t)1024 * 768 * 4);
			x->base = Host2MacAddr(buffer);
			if (!video_extra_end) {
				video_extra_start = Host2MacAddr((uint8 *)vm_reserved_at(VIDEO_FIRST_BUFFER));
				video_extra_end = video_extra_start + (uint32)(VIDEO_EXTRA_MAX * VIDEO_EXTRA_BUFFER);
			}
			x->data = d;
			ctx = outer_ctx;
			return commandKind == kImmediateIOCommandKind ? noErr : IOCommandIsComplete(commandID, noErr);
		} else if (x->data && (commandCode == kFinalizeCommand || commandCode == kSupersededCommand)) {
			if ((int16)ReadMacInt16(commandContents) == x->refnum) {
				VideoLog("finalize: display %d", i + 2);
				x->data->interruptsEnabled = false;
				ctx = outer_ctx;
				return commandKind == kImmediateIOCommandKind ? noErr : IOCommandIsComplete(commandID, noErr);
			}
		} else if (x->data && (int16)ReadMacInt16(commandContents + 24) == x->refnum) {
			data = x->data;
			ctx = &extra_ctx[i];
			break;
		}
	}

	switch (commandCode) {
		case kInitializeCommand:
		case kReplaceCommand:
			if (private_data != NULL) {	// Might be left over from a reboot
				if (private_data->gammaTable)
					Mac_sysfree(private_data->gammaTable);
				if (private_data->regEntryID)
					Mac_sysfree(private_data->regEntryID);
			}
			delete private_data;

			iocic_tvect = FindLibSymbol("\021DriverServicesLib", "\023IOCommandIsComplete");
			D(bug("IOCommandIsComplete TVECT at %08lx\n", iocic_tvect));
			if (iocic_tvect == 0) {
				printf("FATAL: VideoDoDriverIO(): Can't find IOCommandIsComplete()\n");
				err = -1;
				break;
			}
			vslnewis_tvect = FindLibSymbol("\020VideoServicesLib", "\026VSLNewInterruptService");
			D(bug("VSLNewInterruptService TVECT at %08lx\n", vslnewis_tvect));
			if (vslnewis_tvect == 0) {
				printf("FATAL: VideoDoDriverIO(): Can't find VSLNewInterruptService()\n");
				err = -1;
				break;
			}
			vsldisposeis_tvect = FindLibSymbol("\020VideoServicesLib", "\032VSLDisposeInterruptService");
			D(bug("VSLDisposeInterruptService TVECT at %08lx\n", vsldisposeis_tvect));
			if (vsldisposeis_tvect == 0) {
				printf("FATAL: VideoDoDriverIO(): Can't find VSLDisposeInterruptService()\n");
				err = -1;
				break;
			}
			vsldois_tvect = FindLibSymbol("\020VideoServicesLib", "\025VSLDoInterruptService");
			D(bug("VSLDoInterruptService TVECT at %08lx\n", vsldois_tvect));
			if (vsldois_tvect == 0) {
				printf("FATAL: VideoDoDriverIO(): Can't find VSLDoInterruptService()\n");
				err = -1;
				break;
			}
			nqdmisc_tvect = FindLibSymbol("\014InterfaceLib", "\007NQDMisc");
			D(bug("NQDMisc TVECT at %08lx\n", nqdmisc_tvect));
			if (nqdmisc_tvect == 0) {
				printf("FATAL: VideoDoDriverIO(): Can't find NQDMisc()\n");
				err = -1;
				break;
			}

			private_data = new VidLocals;
			private_data->gammaTable = 0;
			private_data->regEntryID = Mac_sysalloc(sizeof(RegEntryID));
			if (private_data->regEntryID == 0) {
				printf("FATAL: VideoDoDriverIO(): Can't allocate service owner\n");
				err = -1;
				break;
			}
			Mac2Mac_memcpy(private_data->regEntryID, commandContents + 2, 16);	// DriverInitInfo.deviceEntry
			private_data->interruptsEnabled = false;	// Disable interrupts
			break;

		case kFinalizeCommand:
		case kSupersededCommand:
			if (private_data != NULL) {
				if (private_data->gammaTable)
					Mac_sysfree(private_data->gammaTable);
				if (private_data->regEntryID)
					Mac_sysfree(private_data->regEntryID);
			}
			delete private_data;
			private_data = NULL;
			break;

		case kOpenCommand:
			err = VideoOpen(commandContents, data);
			break;

		case kCloseCommand:
			err = VideoClose(commandContents, data);
			break;

		case kControlCommand:
			err = VideoControl(commandContents, data);
			break;

		case kStatusCommand:
			err = VideoStatus(commandContents, data);
			break;

		case kReadCommand:
		case kWriteCommand:
			break;

		case kKillIOCommand:
			err = abortErr;
			break;

		default:
			err = paramErr;
			break;
	}

	ctx = outer_ctx;
	if (commandKind == kImmediateIOCommandKind)
		return err;
	else
		return IOCommandIsComplete(commandID, err);
}
