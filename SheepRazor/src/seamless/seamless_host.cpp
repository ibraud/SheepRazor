/*
 *  seamless_host.cpp - Seamless window mode: one host window per guest window
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  Every visible guest window gets a borderless, transparent host window at
 *  the same screen position. The guest draws all its windows into one frame
 *  buffer, so a window's pixels can only be read where no other guest
 *  window covers it. Each host window therefore keeps its own copy of the
 *  last pixels seen ("retained pixels"), and only the parts the guest
 *  window currently shows in the frame buffer are refreshed.
 *
 *  The host windows are kept in the same front-to-back order as the guest
 *  windows; other host applications' windows may sit between them.
 */

#include "sysdeps.h"

#if defined(ENABLE_SEAMLESS) && defined(USE_SDL3)

#include <SDL3/SDL.h>
#include <string.h>
#include <algorithm>
#include <map>
#include <vector>
#include <math.h>

#include "seamless.h"
#include "seamless_host.h"
#include "adb.h"

// Platform helpers (macOS: utils_macosx.mm; Windows: seamless_windows.cpp)
#if defined(__APPLE__) || defined(_WIN32)
extern void set_mouse_ignore(SDL_Window *window, int flag);
extern void seamless_setup_window(SDL_Window *window);
extern void seamless_window_ranks(SDL_Window **wins, int n, int *rank);
extern uint64 VideoStatsNow(void);				// SS_FRAME_STATS (video_sdl3.cpp)
extern void VideoStatsHostWin(uint64 since, uint64 bytes);
extern void VideoStatsRanks(uint64 since);
extern int VideoHostInputCount(void);			// Batches of host events handled so far (video_sdl3.cpp)
extern void VideoOverlayMakeKey(void);			// The overlay takes the keyboard (video_sdl3.cpp)
#define HAVE_WINDOW_RANKS 1
#ifdef _WIN32
extern void seamless_window_region(SDL_Window *window, SDL_Surface *shape);
#endif
#else
static void set_mouse_ignore(SDL_Window *, int) {}
static void seamless_setup_window(SDL_Window *) {}
static void VideoOverlayMakeKey(void) {}
#endif

bool seamless_app_active(void);

namespace seamless {

struct HostWin {
	uint32 addr;				// Guest window record
	int disp;					// Which display this piece of the window is on
	SDL_Window *win;
	SDL_Renderer *ren;
	SDL_Texture *tex;
	int x, y, w, h;				// The piece's bounds on the canvas
	std::vector<uint32> pix;	// Retained pixels, ARGB, alpha 0 outside the window's shape
	int pix_w;					// Row length of pix
	// The guest draws a window it raises before we learn that the window
	// list changed, and until then what it draws over a window behind is
	// taken for that window's: raised again later, the window behind showed
	// the other's content for a moment. So what the frame comparison writes
	// can be taken back: per pixel, what was there before the first write
	// of the last UNDO_TICKS frames, and when that write was (0 = none).
	std::vector<uint32> undo, undo_tick;
	std::vector<uint8> region;
	std::string title;
	uint16 id;					// Index + 1 in the current window list
	int ignore;					// Last mouse pass-through state set, -1 = none
	bool fresh;					// No retained pixels yet
	bool seen;
	bool ready;					// Has had its first refresh: may be shown
	bool visible;				// Shown on the host (else held back: see HoldPiece)
	bool made_in_space;			// Made during this desktop mode
};

static std::vector<HostWin *> hosts;
static std::vector<uint32> host_order;	// Guest windows front to back, as stacked on the host (our belief)
static uint32 last_generation = 0;
static SDL_AtomicInt focus_id;			// SDL window ID that gained focus, 0 = none
static int restack_hold = 0;			// Ticks to wait before correcting the stacking
static int tick_count = 0;
const uint32 UNDO_TICKS = 30;
static int order_settle = 0;			// Ticks to wait after restacking before reading the host order
// The host order is read every RANKS_TICKS ticks; once the reads have found
// it as we arranged it for RANKS_QUIET_MS (10 seconds), with no host input,
// activation or restack in between, every RANKS_QUIET_TICKS (about a second)
const int RANKS_TICKS = 6, RANKS_QUIET_TICKS = 60;
const Uint64 RANKS_QUIET_MS = 10000;
static Uint64 ranks_since = 0;			// SDL_GetTicks() when the order last changed or may have; 0 = not yet
// The guest's displays as last used. A guest window gets a host window for
// each display it shows on, cut to that display: the host gives a window
// that reaches across two of its displays to one of them only.
static std::vector<Display> disp;
static bool replace_all = false;		// Place every host window again at the next frame

// Desktop mode: the guest screen has a full-screen Space of its own (or a
// test says to act as if it had), or a program has the guest's main display
// at its own size (program mode), shown in the overlay
static bool in_space(void)
{
	return space_mode || debug_space || program_mode;
}

// A piece of the window (the first, where there are several)
static HostWin *find(uint32 addr)
{
	for (size_t i = 0; i < hosts.size(); i++)
		if (hosts[i]->addr == addr)
			return hosts[i];
	return NULL;
}

static HostWin *find_piece(uint32 addr, int d)
{
	for (size_t i = 0; i < hosts.size(); i++)
		if (hosts[i]->addr == addr && hosts[i]->disp == d)
			return hosts[i];
	return NULL;
}

// Where a piece belongs on the host
static void host_pos(const HostWin *h, int &x, int &y)
{
	const Display &d = disp[(size_t)h->disp < disp.size() ? h->disp : 0];
	x = d.host_x + h->x - d.x;
	y = d.host_y + h->y - d.y;
}

static std::string host_title(const std::string &mac)
{
	return MacRomanToUTF8(mac);
}

static void destroy(HostWin *h)
{
	if (h->tex) SDL_DestroyTexture(h->tex);
	if (h->ren) SDL_DestroyRenderer(h->ren);
	if (h->win) SDL_DestroyWindow(h->win);
	delete h;
}

static bool make_texture(HostWin *h)
{
	if (h->tex)
		SDL_DestroyTexture(h->tex);
	h->tex = SDL_CreateTexture(h->ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, h->w, h->h);
	if (!h->tex)
		return false;
	SDL_SetTextureBlendMode(h->tex, SDL_BLENDMODE_NONE);
	SDL_SetTextureScaleMode(h->tex, SDL_SCALEMODE_NEAREST);
	// Keep what was retained, aligned at the top left corner, so that a
	// resized window does not lose the parts other windows cover.
	std::vector<uint32> old;
	old.swap(h->pix);
	h->pix.assign((size_t)h->w * h->h, 0);
	if (!old.empty() && h->pix_w > 0) {
		const int cw = std::min(h->w, h->pix_w), ch = std::min(h->h, (int)(old.size() / h->pix_w));
		for (int y = 0; y < ch; y++)
			memcpy(&h->pix[(size_t)y * h->w], &old[(size_t)y * h->pix_w], (size_t)cw * 4);
	}
	h->pix_w = h->w;
	h->undo.assign((size_t)h->w * h->h, 0);
	h->undo_tick.assign((size_t)h->w * h->h, 0);
	h->fresh = true;
	return true;
}

// The part of a guest window that is on a guest display. The host window
// is that part and no more: what lies beyond the display has no pixels
// there, and a host window reaching onto a neighbouring display can be
// given to that display by the host, which then shows only the empty part
// of it.
static bool visible_part(const Window &gw, const Display &d, int &x, int &y, int &w, int &h)
{
	x = std::max((int)gw.left, d.x);
	y = std::max((int)gw.top, d.y);
	w = std::min((int)gw.right, d.x + d.w) - x;
	h = std::min((int)gw.bottom, d.y + d.h) - y;
	return w > 0 && h > 0;
}

static HostWin *create(const Window &gw, int d, int x, int y, int w, int hgt)
{
	HostWin *h = new HostWin;
	h->addr = gw.addr;
	h->disp = d;
	h->x = x; h->y = y;
	h->w = w; h->h = hgt;
	h->tex = NULL; h->ren = NULL; h->pix_w = 0;
	h->id = 0; h->ignore = -1; h->fresh = true; h->seen = true;
	h->ready = false; h->visible = false; h->made_in_space = in_space();
	h->title = gw.title;

	SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
	SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_RAISED, "0");
	h->win = SDL_CreateWindow(host_title(gw.title).c_str(), h->w, h->h,
		SDL_WINDOW_BORDERLESS | SDL_WINDOW_TRANSPARENT | SDL_WINDOW_HIDDEN);
	if (h->win)
		h->ren = SDL_CreateRenderer(h->win, NULL);
	if (!h->win || !h->ren || !make_texture(h)) {
		destroy(h);
		return NULL;
	}
	seamless_setup_window(h->win);
	int hx, hy;
	host_pos(h, hx, hy);
	SDL_SetWindowPosition(h->win, hx, hy);
	return h;
}

struct ShapeCtx { HostWin *h; std::vector<uint8> *in; };

static void shape_span(void *ctx, int y, int x0, int x1)
{
	ShapeCtx *c = (ShapeCtx *)ctx;
	const HostWin *h = c->h;
	y -= h->y; x0 -= h->x; x1 -= h->x;
	if (y < 0 || y >= h->h) return;
	if (x0 < 0) x0 = 0;
	if (x1 > h->w) x1 = h->w;
	if (x0 < x1)
		memset(&(*c->in)[(size_t)y * h->w + x0], 1, x1 - x0);
}

static const uint8 *frame_ramp = NULL;	// HostFrameRamp()

static inline uint32 frame_pixel(const uint8 *p, bool swap)
{
	uint32 v;
	memcpy(&v, p, 4);
	if (swap)
		v = __builtin_bswap32(v);
	if (frame_ramp)
		v = ((uint32)frame_ramp[(v >> 16) & 0xff] << 16) | ((uint32)frame_ramp[256 + ((v >> 8) & 0xff)] << 8) | frame_ramp[512 + (v & 0xff)];
	return v | 0xff000000;
}

// Copy what the guest shows of this window from the frame into its retained
// pixels and put them on screen. 'full' also rebuilds the window's shape.
static void refresh(HostWin *h, const uint8 *pixels, int pitch, int width, int height, bool swap,
                    int rx, int ry, int rw, int rh, bool full)
{
	const uint16 *owner = OwnerMap();
	if (!owner)
		return;
	if (full) {
		rx = h->x; ry = h->y; rw = h->w; rh = h->h;
	}
	// Clip to the window and the screen
	int x0 = std::max(std::max(rx, h->x), 0), y0 = std::max(std::max(ry, h->y), 0);
	int x1 = std::min(std::min(rx + rw, h->x + h->w), width), y1 = std::min(std::min(ry + rh, h->y + h->h), height);

	if (full) {
		int restored = 0;
		std::vector<uint8> in((size_t)h->w * h->h, 0);
		ShapeCtx ctx = { h, &in };
		RasteriseRegion(&h->region[0], h->region.size(), width, height, shape_span, &ctx);
		for (int y = 0; y < h->h; y++) {
			const int sy = h->y + y;
			uint32 *d = &h->pix[(size_t)y * h->w];
			const uint8 *m = &in[(size_t)y * h->w];
			for (int x = 0; x < h->w; x++) {
				const int sx = h->x + x;
				if (!m[x]) {
					d[x] = 0;						// Outside the window's shape
					continue;
				}
				const bool on_screen = sx >= 0 && sy >= 0 && sx < width && sy < height;
				const bool owned = on_screen && owner[(size_t)sy * width + sx] == h->id;
				// Covered parts keep what was last seen; with nothing seen
				// yet, what is in the frame is the best guess.
				uint32 &ut = h->undo_tick[(size_t)y * h->w + x];
				if (owned || (on_screen && (d[x] >> 24) == 0)) {
					const uint32 f = frame_pixel(pixels + (size_t)sy * pitch + (size_t)sx * 4, swap);
					if ((d[x] >> 24) != 0 && d[x] != f && (!ut || (uint32)tick_count - ut > UNDO_TICKS)) {
						h->undo[(size_t)y * h->w + x] = d[x];
						ut = tick_count ? tick_count : 1;
					}
					d[x] = f;
				} else if ((d[x] >> 24) == 0)
					d[x] = 0xffffffff;
				else if (ut && (uint32)tick_count - ut <= UNDO_TICKS) {
					d[x] = h->undo[(size_t)y * h->w + x];	// Covered now: what was drawn here of late was the other window
					restored++;
					ut = 0;
				}
			}
		}
		if (restored)
			DebugLog("'%s': %d pixels now covered put back to what they were before the window in front was drawn", h->title.c_str(), restored);
		h->fresh = false;
		// The window takes clicks, and shows, where it has pixels
		const int gen = HostShapeGeneration(h->win);
		SDL_Surface *shape = HostShape(h->win, false, false);
		if (shape && shape->w == h->w && shape->h == h->h) {
			bool changed = HostShapeGeneration(h->win) != gen;
			for (int y = 0; y < h->h; y++) {
				const uint32 *d = &h->pix[(size_t)y * h->w];
				uint32 *sp = (uint32 *)((uint8 *)shape->pixels + (size_t)y * shape->pitch);
				// One pixel more all round than what is shown: SDL was seen
				// to let a click through on the last row of a window at the
				// bottom edge of the screen. It shows nothing more for it,
				// the pixels there being transparent. (Not on Windows, where
				// the shape is the region, and the region what shows.)
#ifdef _WIN32
				const uint32 *up = d, *dn = d;
				const bool grow = false;
#else
				const uint32 *up = y > 0 ? d - h->w : d, *dn = y < h->h - 1 ? d + h->w : d;
				const bool grow = true;
#endif
				for (int x = 0; x < h->w; x++) {
					const uint32 any = grow ? d[x] | up[x] | dn[x] | (x > 0 ? d[x - 1] : 0) | (x < h->w - 1 ? d[x + 1] : 0) : d[x];
					const uint32 v = (any >> 24) ? 0xffffffff : 0;
					if (sp[x] != v) {
						sp[x] = v;
						changed = true;
					}
				}
			}
			if (changed)
				HostShapeCommit(h->win);			// It shows where it takes clicks
		}
	} else {
		if (x0 >= x1 || y0 >= y1)
			return;
		// The rectangle is the frame compare's, whole 64-pixel boxes and
		// the box round them all: it takes in pixels of windows next to the
		// one that changed. Only a window with a pixel that differs from
		// what it keeps is drawn again, and of it the part that holds them
		// (in each row that has one, from the window's first pixel there to
		// its last). SEAMLESS_REDRAW=all draws every window with a pixel of
		// its own in the rectangle, as before.
		static int redraw_all = -1;
		if (redraw_all < 0) {
			const char *e = getenv("SEAMLESS_REDRAW");
			redraw_all = e && strcmp(e, "all") == 0;
		}
		bool any = false;
		int cx0 = x1, cx1 = x0, cy0 = y1, cy1 = y0;
		for (int sy = y0; sy < y1; sy++) {
			const uint16 *o = owner + (size_t)sy * width;
			const uint8 *s = pixels + (size_t)sy * pitch;
			uint32 *d = &h->pix[(size_t)(sy - h->y) * h->w];
			int rx0 = x1, rx1 = x0;				// This row: from the window's first pixel to its last
			uint32 differ = 0;					// Not 0: a pixel of this row differs (no branch on it per pixel)
			for (int sx = x0; sx < x1; sx++)
				if (o[sx] == h->id) {
					const size_t k = (size_t)(sy - h->y) * h->w + (sx - h->x);
					if (!h->undo_tick[k] || (uint32)tick_count - h->undo_tick[k] > UNDO_TICKS) {
						h->undo[k] = d[sx - h->x];
						h->undo_tick[k] = tick_count ? tick_count : 1;
					}
					const uint32 f = frame_pixel(s + (size_t)sx * 4, swap);
					differ |= d[sx - h->x] ^ f;
					d[sx - h->x] = f;
					rx0 = std::min(rx0, sx);
					rx1 = sx + 1;
				}
			any = any || rx1 > rx0;
			if (differ) {
				cx0 = std::min(cx0, rx0);
				cx1 = std::max(cx1, rx1);
				cy0 = std::min(cy0, sy);
				cy1 = sy + 1;
			}
		}
		if (!any)
			return;
		if (!redraw_all) {
			if (cx1 <= cx0)
				return;						// Nothing of this window changed
			x0 = cx0; x1 = cx1; y0 = cy0; y1 = cy1;
		}
	}

	const uint64 stats_t = VideoStatsNow();		// SS_FRAME_STATS: the texture update and the present
	uint64 stats_bytes;
	if (full) {
		SDL_UpdateTexture(h->tex, NULL, &h->pix[0], h->w * 4);
		stats_bytes = (uint64)h->w * h->h * 4;
	} else {
		SDL_Rect r = { x0 - h->x, y0 - h->y, x1 - x0, y1 - y0 };
		SDL_UpdateTexture(h->tex, &r, &h->pix[(size_t)r.y * h->w + r.x], h->w * 4);
		stats_bytes = (uint64)r.w * r.h * 4;
	}
	SDL_SetRenderDrawColor(h->ren, 0, 0, 0, 0);
	SDL_RenderClear(h->ren);
	SDL_RenderTexture(h->ren, h->tex, NULL, NULL);
	SDL_RenderPresent(h->ren);
	VideoStatsHostWin(stats_t, stats_bytes);
}

// Where a window takes clicks.
//
// SDL manages a window's "ignores mouse events" setting itself: on every
// mouse-moved event it sets it from the window's shape (SDL_SetWindowShape)
// at the pointer, and clears it if the window has no shape. Setting it
// behind SDL's back therefore only lasts until the real pointer next moves
// (seen on macOS: clicks on other applications' windows were taken by our
// overlay). SDL also shows a window only where its shape is solid. So every
// window gets a shape that is solid exactly where the window shows guest
// pixels: that is both what it must show and where it must take clicks.
//
// SDL takes what a window shows from the shape as it is when the shape is
// set (and again when the window is shown or resized), but looks at the
// shape as it is now when deciding about clicks. Hence:
//
// HostShape() returns SDL's own copy of the shape, the size of the window,
// for writing 0xffffffff or 0 into. If there is none of that size yet, or
// reset is true, a new one is set first, solid or clear, and the number
// kept in the window's "seamless.shape" property goes up, which tells the
// caller to write all of it.
// HostShapeCommit() sets the shape again from that copy, so that what the
// window shows follows what was written.
#define SHAPE_GENERATION "seamless.shape"
#define SHAPE_KEPT "seamless.shape.kept"

static void SDLCALL free_kept_shape(void *, void *value)
{
	SDL_DestroySurface((SDL_Surface *)value);
}

// Set a window's shape. SDL's renderer notices a new shape by its address
// alone, and SDL frees the old one as it takes the new: set twice between
// two frames (a new size, then its content), the second can be where the
// one the renderer knows was, and the renderer goes on masking the window
// with what that was, stretched to the new size. (A pop-up window, opened,
// showed as a column the width of its tab.) So the shape replaced is kept
// until the next is set, and no new one can be where either was.
static void set_shape(SDL_Window *win, SDL_Surface *s)
{
	SDL_PropertiesID props = SDL_GetWindowProperties(win);
	SDL_Surface *old = (SDL_Surface *)SDL_GetPointerProperty(props, SDL_PROP_WINDOW_SHAPE_POINTER, NULL);
	if (old)
		old->refcount++;
	SDL_SetWindowShape(win, s);
#ifdef _WIN32
	// The region, which decides what shows and what takes clicks there
	seamless_window_region(win, s);
#endif
	if (old)
		SDL_SetPointerPropertyWithCleanup(props, SHAPE_KEPT, old, free_kept_shape, NULL);	// Frees the one kept before
}

SDL_Surface *HostShape(SDL_Window *win, bool solid, bool reset)
{
	if (!win)
		return NULL;
	int ww = 0, wh = 0;
	SDL_GetWindowSize(win, &ww, &wh);
	if (ww <= 0 || wh <= 0)
		return NULL;
	SDL_PropertiesID props = SDL_GetWindowProperties(win);
	SDL_Surface *shape = (SDL_Surface *)SDL_GetPointerProperty(props, SDL_PROP_WINDOW_SHAPE_POINTER, NULL);
	if (reset || !shape || shape->w != ww || shape->h != wh) {
		SDL_Surface *s = SDL_CreateSurface(ww, wh, SDL_PIXELFORMAT_ARGB8888);
		if (s) {
			SDL_FillSurfaceRect(s, NULL, solid ? 0xffffffff : 0);
			set_shape(win, s);
			SDL_DestroySurface(s);
		}
		SDL_SetNumberProperty(props, SHAPE_GENERATION, SDL_GetNumberProperty(props, SHAPE_GENERATION, 0) + 1);
		shape = (SDL_Surface *)SDL_GetPointerProperty(props, SDL_PROP_WINDOW_SHAPE_POINTER, NULL);
	}
	if (!shape || !shape->pixels || SDL_BYTESPERPIXEL(shape->format) != 4)
		return NULL;
	return shape;
}

int HostShapeGeneration(SDL_Window *win)
{
	return win ? (int)SDL_GetNumberProperty(SDL_GetWindowProperties(win), SHAPE_GENERATION, 0) : 0;
}

void HostShapeCommit(SDL_Window *win)
{
	if (!win)
		return;
	SDL_Surface *shape = (SDL_Surface *)SDL_GetPointerProperty(SDL_GetWindowProperties(win), SDL_PROP_WINDOW_SHAPE_POINTER, NULL);
	if (!shape)
		return;
	SDL_Surface *copy = SDL_DuplicateSurface(shape);
	if (copy) {
		set_shape(win, copy);
		SDL_DestroySurface(copy);
	}
}

// Let clicks through a whole window at once, or not, where the host has
// such a setting. This acts between mouse-moved events, when SDL does not.
void HostClickThrough(SDL_Window *win, bool through)
{
	if (win)
		set_mouse_ignore(win, through);
}


// Make the host stacking of our windows match the guest order 'want'
// (front to back) by raising as few windows as possible, so that other
// applications' windows sitting between ours stay where they are.
static void restack(const std::vector<uint32> &want)
{
	order_settle = 6;
	ranks_since = SDL_GetTicks();
	if (debug_no_raise || in_space()) {
		host_order = want;
		return;
	}
	const std::vector<uint32> raise = PlanRaises(host_order, want);
	for (size_t i = 0; i < raise.size(); i++)
		for (size_t k = 0; k < hosts.size(); k++) {
			HostWin *h = hosts[k];
			if (h->addr != raise[i] || !h->visible)	// (a held piece is not raised: that could show it)
				continue;
			DebugLog("restack: raise host window of %08x '%s'", h->addr, h->title.c_str());
			SDL_RaiseWindow(h->win);
		}
	host_order = want;
}

// The front guest window that is not a floating system window
static uint32 front_normal(const std::vector<Window> &ws)
{
	for (size_t i = 0; i < ws.size(); i++)
		if (!ws[i].floating)
			return ws[i].addr;
	return 0;
}

// Find a point on a window's title bar that the guest currently shows and
// that is clear of the boxes at its ends. A click there selects the window
// and does nothing else.
static bool title_point(const std::vector<Window> &ws, uint32 addr, int width, int height, int *px, int *py)
{
	const uint16 *owner = OwnerMap();
	if (!owner)
		return false;
	for (size_t i = 0; i < ws.size(); i++) {
		const Window &w = ws[i];
		if (w.addr != addr)
			continue;
		if (w.content_top - w.top < 6)
			return false;						// No title bar to speak of
		const int y = (w.top + w.content_top) / 2;
		const int margin = std::min(40, (w.right - w.left) / 4);
		if (y < 0 || y >= height)
			return false;
		int run = 0;
		for (int x = std::max(w.left + margin, 0); x < std::min(w.right - margin, width); x++) {
			run = owner[(size_t)y * width + x] == (uint16)(i + 1) ? run + 1 : 0;
			if (run >= 12) {
				*px = x - 6;
				*py = y;
				return true;
			}
		}
		return false;
	}
	return false;
}

// What the guest draws outside its windows on a display other than the
// main one: menus, and whatever a drag draws (outlines, icons). The main
// display has the overlay window of the host video code for this; each
// other display gets a window here, the size of the display, shown only
// while a menu is open or the button has been held a moment. It then takes
// the mouse everywhere, as the main overlay does.
// Like the main overlay, which the host hides (hidesOnDeactivate), it is
// shown only while the emulator is the active application. A test press
// in an emulator running in the background showed it over the whole
// display, and the user's clicks there went to the emulator.
struct ExtraOverlay {
	SDL_Window *win;
	SDL_Renderer *ren;
	SDL_Texture *tex;
	int w, h, hx, hy;
	bool shown;
	std::vector<uint32> pix;
};
static ExtraOverlay overlays[8];		// By display
static int button_ticks = 0;

static void overlay_destroy(ExtraOverlay &o)
{
	if (o.tex) SDL_DestroyTexture(o.tex);
	if (o.ren) SDL_DestroyRenderer(o.ren);
	if (o.win) SDL_DestroyWindow(o.win);
	o.tex = NULL; o.ren = NULL; o.win = NULL;
	o.shown = false;
}

static void overlay_frame(const uint8 *pixels, int pitch, int width, bool swap)
{
	const uint8 *mask = Mask();
	button_ticks = GuestButtonDown() ? button_ticks + 1 : 0;
	// (not while a program has the whole screen: the other displays show
	// the host's desktop then, and this would take the mouse there)
	const bool active = mask && pixels && !in_space() && !auto_desktop.ProgramHasScreen() && seamless_app_active()
		&& (button_ticks > 6 || MenuOpen());
	for (size_t k = 1; k < 8; k++) {
		ExtraOverlay &o = overlays[k];
		if (k >= disp.size() || (o.win && (o.w != disp[k].w || o.h != disp[k].h))) {
			overlay_destroy(o);
			if (k >= disp.size())
				continue;
		}
		if (!active) {
			if (o.shown) {
				SDL_HideWindow(o.win);
				o.shown = false;
			}
			continue;
		}
		const Display &d = disp[k];
		if (!o.win) {
			SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
			SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_RAISED, "0");
			o.w = d.w; o.h = d.h;
			o.hx = d.host_x; o.hy = d.host_y;
			o.win = SDL_CreateWindow("", o.w, o.h, SDL_WINDOW_BORDERLESS | SDL_WINDOW_TRANSPARENT | SDL_WINDOW_HIDDEN);
			if (o.win)
				o.ren = SDL_CreateRenderer(o.win, NULL);
			if (o.ren)
				o.tex = SDL_CreateTexture(o.ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, o.w, o.h);
			if (!o.tex) {
				overlay_destroy(o);
				continue;
			}
			SDL_SetTextureBlendMode(o.tex, SDL_BLENDMODE_NONE);
			SDL_SetTextureScaleMode(o.tex, SDL_SCALEMODE_NEAREST);
			seamless_setup_window(o.win);
			SDL_SetWindowPosition(o.win, o.hx, o.hy);
			HostShape(o.win, true, true);		// Solid: it shows and takes the mouse all over
			o.pix.assign((size_t)o.w * o.h, 0);
			DebugLog("overlay for display %d made: %dx%d at %d,%d", (int)k + 1, o.w, o.h, o.hx, o.hy);
		}
		if (o.hx != d.host_x || o.hy != d.host_y) {
			o.hx = d.host_x; o.hy = d.host_y;
			SDL_SetWindowPosition(o.win, o.hx, o.hy);
		}
		for (int y = 0; y < o.h; y++) {
			const uint8 *m = mask + (size_t)(d.y + y) * width + d.x;
			const uint8 *src = pixels + (size_t)(d.y + y) * pitch + (size_t)d.x * 4;
			uint32 *dst = &o.pix[(size_t)y * o.w];
			for (int x = 0; x < o.w; x++)
				dst[x] = m[x] ? frame_pixel(src + (size_t)x * 4, swap) : 0;
		}
		SDL_UpdateTexture(o.tex, NULL, &o.pix[0], o.w * 4);
		SDL_SetRenderDrawColor(o.ren, 0, 0, 0, 0);
		SDL_RenderClear(o.ren);
		SDL_RenderTexture(o.ren, o.tex, NULL, NULL);
		SDL_RenderPresent(o.ren);
		if (!o.shown) {
			o.shown = true;
			SDL_ShowWindow(o.win);
			SDL_RaiseWindow(o.win);				// Above the windows' pieces
		}
	}
}

// For tests: what the overlay of display 'd' (1 = the second) last showed,
// as a PPM file with what is transparent in magenta. -1: no such overlay.
const char *HostPixelReport(char *buf, int size)
{
	int len = snprintf(buf, size, "ok %d", (int)hosts.size());
	for (size_t k = 0; k < hosts.size() && len < size; k++) {
		const HostWin *h = hosts[k];
		uint64 n = 0, sum[3] = { 0, 0, 0 };
		uint32 top[3] = { 0, 0, 0 };
		for (size_t i = 0; i < h->pix.size(); i++) {
			const uint32 v = h->pix[i];
			if (!(v >> 24))
				continue;
			n++;
			for (int c = 0; c < 3; c++) {
				const uint32 e = (v >> (16 - 8 * c)) & 0xff;
				sum[c] += e;
				if (e > top[c]) top[c] = e;
			}
		}
		const double d = n ? (double)n : 1;
		len += snprintf(buf + len, size - len, " | %dx%d %llu mean %.1f %.1f %.1f max %u %u %u", h->w, h->h, (unsigned long long)n,
			sum[0] / d, sum[1] / d, sum[2] / d, top[0], top[1], top[2]);
	}
	return buf;
}

int HostOverlayShot(int d, const char *path)
{
	if (d < 1 || d >= 8 || !overlays[d].win)
		return -1;
	const ExtraOverlay &o = overlays[d];
	FILE *f = fopen(path, "wb");
	if (!f)
		return -1;
	fprintf(f, "P6\n%d %d\n255\n", o.w, o.h);
	int n = 0;
	for (size_t i = 0; i < o.pix.size(); i++) {
		const uint32 v = o.pix[i];
		const uint8 rgb[3] = { (uint8)((v >> 24) ? v >> 16 : 255), (uint8)((v >> 24) ? v >> 8 : 0), (uint8)((v >> 24) ? v : 255) };
		n += (v >> 24) != 0;
		fwrite(rgb, 1, 3, f);
	}
	fclose(f);
	return o.shown ? n : -2 - n;
}

// A click sent to the guest to make it raise a window the host raised
static int raise_phase = 0;				// 0 idle, 1 pointer moved, 2 button down
static int raise_timer = 0;
static uint32 pending_raise = 0;		// Window the host raised and the guest has not yet
static uint32 requested_raise = 0;		// Window the guest has been asked to raise

void HostFocusGained(uint32 id)
{
	SDL_SetAtomicInt(&focus_id, (int)id);
}

int HostWindowCount(void)
{
	return (int)hosts.size();
}

static SDL_AtomicInt pixel_check_state;		// 1 asked, 2 done
static SDL_AtomicInt pixel_check_result[4];

int HostPixelCheck(int out[3])
{
	SDL_SetAtomicInt(&pixel_check_state, 1);
	for (int i = 0; i < 300 && SDL_GetAtomicInt(&pixel_check_state) != 2; i++)
		SDL_Delay(10);
	if (!SDL_CompareAndSwapAtomicInt(&pixel_check_state, 2, 0)) {
		SDL_SetAtomicInt(&pixel_check_state, 0);
		return -1;
	}
	for (int i = 0; i < 3; i++)
		out[i] = SDL_GetAtomicInt(&pixel_check_result[i + 1]);
	return SDL_GetAtomicInt(&pixel_check_result[0]);
}

static void pixel_check(const uint8 *pixels, int pitch, int width, int height, bool swap)
{
	const uint16 *owner = OwnerMap();
	if (!pixels || !owner || SDL_GetAtomicInt(&pixel_check_state) != 1)
		return;
	int kept = 0, drawn = 0, unread = 0;
	for (size_t i = 0; i < hosts.size(); i++) {
		const HostWin *h = hosts[i];
		const int x0 = std::max(h->x, 0), y0 = std::max(h->y, 0), x1 = std::min(h->x + h->w, width), y1 = std::min(h->y + h->h, height);
		for (int sy = y0; sy < y1; sy++)
			for (int sx = x0; sx < x1; sx++)
				if (owner[(size_t)sy * width + sx] == h->id)
					kept += h->pix[(size_t)(sy - h->y) * h->w + (sx - h->x)] != frame_pixel(pixels + (size_t)sy * pitch + (size_t)sx * 4, swap);
		// What the texture draws, read back before it is presented
		SDL_SetRenderDrawColor(h->ren, 0, 0, 0, 0);
		SDL_RenderClear(h->ren);
		SDL_RenderTexture(h->ren, h->tex, NULL, NULL);
		SDL_Surface *got = SDL_RenderReadPixels(h->ren, NULL);
		SDL_Surface *g = got && got->format != SDL_PIXELFORMAT_ARGB8888 ? SDL_ConvertSurface(got, SDL_PIXELFORMAT_ARGB8888) : got;
		if (!g || g->w != h->w || g->h != h->h)
			unread++;
		else
			for (int y = 0; y < h->h; y++) {
				const uint32 *a = (const uint32 *)((const uint8 *)g->pixels + (size_t)y * g->pitch);
				const uint32 *b = &h->pix[(size_t)y * h->w];
				for (int x = 0; x < h->w; x++)
					drawn += (b[x] >> 24) != 0 && ((a[x] ^ b[x]) & 0xffffff) != 0;
			}
		if (g && g != got)
			SDL_DestroySurface(g);
		if (got)
			SDL_DestroySurface(got);
		SDL_RenderPresent(h->ren);
	}
	SDL_SetAtomicInt(&pixel_check_result[0], kept);
	SDL_SetAtomicInt(&pixel_check_result[1], (int)hosts.size());
	SDL_SetAtomicInt(&pixel_check_result[2], drawn);
	SDL_SetAtomicInt(&pixel_check_result[3], unread);
	SDL_SetAtomicInt(&pixel_check_state, 2);
}

void HostReplaceAll(void)
{
	replace_all = true;
}

void HostFrameRamp(const uint8 *rgb)
{
	frame_ramp = rgb;
}

void HostFrame(const uint8 *pixels, int pitch, int width, int height, bool swap,
               int dx, int dy, int dw, int dh, int px, int py, int ox, int oy)
{
	if (host_pixels_only) {
		if (pixels && Generation() == last_generation)
			for (size_t i = 0; i < hosts.size(); i++)
				refresh(hosts[i], pixels, pitch, width, height, swap, dx, dy, dw, dh, false);
		return;
	}
	// The displays: as set, or the one the frame is
	std::vector<Display> now = Displays();
	if (now.empty()) {
		const Display one = { 0, 0, width, height, ox, oy };
		now.push_back(one);
	}
	bool same = now.size() == disp.size(), same_guest = same;
	for (size_t i = 0; same && i < now.size(); i++) {
		same_guest = same_guest && now[i].x == disp[i].x && now[i].y == disp[i].y && now[i].w == disp[i].w && now[i].h == disp[i].h;
		same = same_guest && now[i].host_x == disp[i].host_x && now[i].host_y == disp[i].host_y;
	}
	// Desktop mode over: the windows held back meanwhile are shown, all are
	// placed again (the host may have moved them on the way back), and for
	// a while a change in the host's order is taken as ours, not the user's
	// (the windows shown just now come up in front)
	static bool was_space = false, was_program = false;
	static int space_quiet = 0;
	const bool space = in_space();
	const bool program = auto_desktop.ProgramHasScreen();
	if (was_space && !space) {
		int held = 0;
		for (size_t i = 0; i < hosts.size(); i++)
			held += !hosts[i]->visible;
		DebugLog("desktop mode over: %d host windows, %d of them held back until now; all placed again", (int)hosts.size(), held);
		replace_all = true;
		space_quiet = 90;
	} else if (!was_space && space)
		DebugLog("desktop mode: the main display's host windows are held back, and those made from now on");
	if (program != was_program)
		DebugLog(program ? "a program has the whole screen: the other displays' host windows are held back"
			: "no program has the whole screen now");
	was_space = space;
	was_program = program;
	if (space_quiet > 0)
		space_quiet--;

	bool relaid = false, place_all = false;
	if (!same || replace_all) {
		// A display is somewhere else on the host, or the host may have
		// moved our windows (a display went away): place them all again,
		// once the windows have been cut to the displays as they are now
		disp = now;
		replace_all = false;
		relaid = !same_guest;
		place_all = true;
	}
	const std::vector<Window> &ws = Windows();
	const bool changed = Generation() != last_generation || relaid;
	last_generation = Generation();
	tick_count++;

	(void)SDL_SetAtomicInt(&focus_id, 0);			// Focus events are not needed where the real order can be read

	std::vector<HostWin *> shown;
	if (changed) {
		for (size_t i = 0; i < hosts.size(); i++)
			hosts[i]->seen = false;
		for (size_t i = 0; i < ws.size(); i++)
		 for (size_t k = 0; k < disp.size(); k++) {
			const Window &gw = ws[i];
			int wx, wy, w, hgt;
			if (!visible_part(gw, disp[k], wx, wy, w, hgt))
				continue;					// Not on this display: no host window there
			HostWin *h = find_piece(gw.addr, (int)k);
			if (!h) {
				h = create(gw, (int)k, wx, wy, w, hgt);
				if (!h)
					continue;
				hosts.push_back(h);
				shown.push_back(h);
			} else {
				if (w != h->w || hgt != h->h) {
					h->w = w; h->h = hgt;
					SDL_SetWindowSize(h->win, w, hgt);
					make_texture(h);
				}
				if (wx != h->x || wy != h->y) {
					h->x = wx; h->y = wy;
					int hx, hy;
					host_pos(h, hx, hy);
					SDL_SetWindowPosition(h->win, hx, hy);
				}
				if (gw.title != h->title) {
					h->title = gw.title;
					SDL_SetWindowTitle(h->win, host_title(gw.title).c_str());
				}
			}
			h->region = gw.region;
			h->id = (uint16)(i + 1);
			h->seen = true;
		}
		for (size_t i = 0; i < hosts.size(); ) {
			if (hosts[i]->seen) {
				i++;
				continue;
			}
			const uint32 addr = hosts[i]->addr;
			destroy(hosts[i]);
			hosts.erase(hosts.begin() + i);
			if (!find(addr))				// Its last piece
				host_order.erase(std::remove(host_order.begin(), host_order.end(), addr), host_order.end());
		}
	}

	if (place_all) {
		int moved = 0;
		for (size_t i = 0; i < hosts.size(); i++) {
			HostWin *h = hosts[i];
			int x = 0, y = 0, hx, hy;
			SDL_GetWindowPosition(h->win, &x, &y);
			host_pos(h, hx, hy);
			if (x != hx || y != hy) {
				moved++;
				DebugLog("  host window '%s' was at %d,%d, belongs at %d,%d", h->title.c_str(), x, y, hx, hy);
			}
			SDL_SetWindowPosition(h->win, hx, hy);
		}
		DebugLog("host windows placed again from %d,%d (%d of them, %d were elsewhere)", disp[0].host_x, disp[0].host_y, (int)hosts.size(), moved);
	}

	// Pixels. A change in the window list can move pixels around without
	// the frame comparison noticing, so it refreshes every window in full.
	if (pixels)
		for (size_t i = 0; i < hosts.size(); i++)
			refresh(hosts[i], pixels, pitch, width, height, swap, dx, dy, dw, dh, changed);
	pixel_check(pixels, pitch, width, height, swap);

	// Shown once they have content, unless held back (HoldPiece). In desktop
	// mode the Space alone shows the main display: a piece shown there
	// would also be on the desktop's Space, and Mission Control and the
	// window switcher would take the user to it. A piece made then would go
	// into the Space, over the guest screen, and stay in front there. While
	// a program has the whole screen, the other displays show the host's
	// desktop, not the backdrop the program covers them with.
	for (size_t i = 0; i < shown.size(); i++)
		shown[i]->ready = true;
	std::vector<HostWin *> to_hide;
	for (size_t i = 0; i < hosts.size(); i++) {
		HostWin *h = hosts[i];
		if (!space)
			h->made_in_space = false;
		if (!h->ready)
			continue;
		const bool hold = HoldPiece(h->disp, space, program, h->made_in_space);
		if (hold && h->visible)
			to_hide.push_back(h);
		else if (!hold && !h->visible) {
			h->visible = true;
			SDL_ShowWindow(h->win);
		} else if (hold && !h->visible && std::find(shown.begin(), shown.end(), h) != shown.end())
			DebugLog("host window '%s' (display %d) held back from the start", h->title.c_str(), h->disp + 1);
	}
	if (!to_hide.empty()) {
		// The keyboard first goes to the overlay, if one of these has it: the
		// host would give it to whichever window is behind
		SDL_Window *focus = SDL_GetKeyboardFocus();
		for (size_t i = 0; i < to_hide.size(); i++)
			if (to_hide[i]->win == focus) {
				DebugLog("host window '%s' has the keyboard: to the overlay first", to_hide[i]->title.c_str());
				VideoOverlayMakeKey();
				break;
			}
		for (size_t i = 0; i < to_hide.size(); i++) {
			to_hide[i]->visible = false;
			SDL_HideWindow(to_hide[i]->win);
		}
		DebugLog("%d host windows held back (desktop mode %d, program %d)", (int)to_hide.size(), (int)space, (int)program);
	}
	if (disp.size() > 1 || overlays[1].win)
		overlay_frame(pixels, pitch, width, swap);

	// Stacking
	std::vector<uint32> want;
	for (size_t i = 0; i < ws.size(); i++)
		if (find(ws[i].addr))
			want.push_back(ws[i].addr);
	const uint32 guest_front = front_normal(ws);
#ifdef HAVE_WINDOW_RANKS
	// Read how the host really has our windows stacked. If that is not what
	// we last arranged, the host changed it: a click on a window, the
	// window switcher or Mission Control raised one.
	// Only a change that comes with our application being brought forward
	// counts as the host's doing. While we are the active application the
	// user is working in the guest, and the guest opens and reorders
	// windows itself; taking that for a host raise and telling the Finder
	// to select the alert it had just put up hung it (2026-12-07).
	static bool was_app_active = true;
	static int since_activation = 1000000;
	const bool app_active = seamless_app_active();
	if (app_active && !was_app_active)
		since_activation = 0;
	else if (since_activation < 1000000)
		since_activation++;
	// Host input, or the application brought forward or sent back: the host
	// may have restacked our windows, so read at full rate again
	static int ranks_input = 0;
	const int input = VideoHostInputCount();
	const Uint64 now_ms = SDL_GetTicks();
	if (ranks_since == 0)
		ranks_since = now_ms;
	if (input != ranks_input || app_active != was_app_active) {
		ranks_input = input;
		ranks_since = now_ms;
	}
	was_app_active = app_active;
	const int ranks_every = now_ms - ranks_since >= RANKS_QUIET_MS ? RANKS_QUIET_TICKS : RANKS_TICKS;
	if (order_settle > 0)
		order_settle--;
	else if (tick_count % ranks_every == 0 && raise_phase == 0 && !hosts.empty()) {
		std::vector<SDL_Window *> wins(hosts.size());
		std::vector<int> rank(hosts.size());
		for (size_t i = 0; i < hosts.size(); i++)
			wins[i] = hosts[i]->win;
		const uint64 stats_ranks = VideoStatsNow();
		seamless_window_ranks(&wins[0], (int)hosts.size(), &rank[0]);
		VideoStatsRanks(stats_ranks);
		std::vector<std::pair<int, uint32> > by_rank;
		for (size_t i = 0; i < hosts.size(); i++) {
			// Windows not on screen keep their place in what we last arranged
			int r = rank[i];
			if (r < 0) {
				std::vector<uint32>::iterator it = std::find(host_order.begin(), host_order.end(), hosts[i]->addr);
				r = 100000 + (int)(it - host_order.begin());
			}
			// A window in several pieces counts once, by its front piece
			size_t k = 0;
			while (k < by_rank.size() && by_rank[k].second != hosts[i]->addr)
				k++;
			if (k < by_rank.size())
				by_rank[k].first = std::min(by_rank[k].first, r);
			else
				by_rank.push_back(std::make_pair(r, hosts[i]->addr));
		}
		std::sort(by_rank.begin(), by_rank.end());
		std::vector<uint32> actual;
		for (size_t i = 0; i < by_rank.size(); i++)
			actual.push_back(by_rank[i].second);
		if (actual != host_order) {
			ranks_since = SDL_GetTicks();
			host_order = actual;
			// The front window that is not a floating one
			uint32 host_front_normal = 0;
			for (size_t i = 0; i < actual.size() && !host_front_normal; i++) {
				HostWin *h = find(actual[i]);
				if (h && h->id > 0 && h->id <= ws.size() && !ws[h->id - 1].floating)
					host_front_normal = actual[i];
			}
			if (space || space_quiet > 0)
				;
			else if (host_front_normal && host_front_normal != guest_front && since_activation > 60)
				DebugLog("host order changed: host front %08x, guest front %08x; not forwarded, we were already active", host_front_normal, guest_front);
			else if (host_front_normal && host_front_normal != guest_front && host_front_normal != pending_raise && !debug_no_raise) {
				DebugLog("host order changed: host front %08x, guest front %08x -> pending raise", host_front_normal, guest_front);
				pending_raise = host_front_normal;
				restack_hold = 45;					// Time for the guest to act on a click
			}
		}
	}
#endif
	const uint32 host_front = host_order.empty() ? 0 : host_order[0];
	(void)host_front;
	if (pending_raise && (pending_raise == guest_front || !find(pending_raise))) {
		pending_raise = 0;							// The guest followed, or the window is gone
		restack_hold = 0;
	}
	if (requested_raise && (requested_raise == guest_front || !find(requested_raise))) {
		requested_raise = 0;						// The request was carried out
		restack_hold = 0;
	}
	if (restack_hold == 0)
		requested_raise = 0;
	if (raise_phase == 1) {
		if (--raise_timer <= 0) {
			DebugLog("raise forwarding: synthetic title click");
			ADBMouseDown(0);
			raise_phase = 2;
			raise_timer = 4;
		}
	} else if (raise_phase == 2) {
		if (--raise_timer <= 0) {
			ADBMouseUp(0);
			raise_phase = 0;
			restack_hold = 45;						// Time for the guest to act on it
		}
	} else if (restack_hold > 0) {
		restack_hold--;
	} else if (pending_raise && (GuestButtonDown() || MenuOpen())) {
		// Not in the middle of a drag or a menu: a window raised then is
		// redrawn under what the guest has drawn for the drag
	} else if (pending_raise) {
		// The host raised a window and the guest has not followed: it was
		// raised without a click the guest acted on (window switcher,
		// Mission Control). Ask the guest once, with a click on the
		// window's title bar. Only a window the host is known to have
		// raised is ever clicked this way.
		int cx, cy;
		HostWin *hf = find(pending_raise);
		const bool can = hf && hf->id > 0 && !ws[hf->id - 1].floating && !GuestButtonDown() && !MenuOpen()
			&& title_point(ws, pending_raise, width, height, &cx, &cy);
		const uint32 target = pending_raise;
		pending_raise = 0;							// One attempt
		if (hf && hf->id > 0 && !ws[hf->id - 1].floating && RequestSelect(target, ws[hf->id - 1].app_layer)) {
			requested_raise = target;
			restack_hold = 190;						// Until the request has been carried out or dropped
		} else if (can) {
			ADBMouseMoved(cx + OriginX(), cy + OriginY());
			raise_phase = 1;
			raise_timer = 4;
		} else if (want != host_order) {
			restack(want);
		}
	} else if (want != host_order) {
		restack(want);
	}

	// Clicks go to a window only where the guest shows that window
	const uint16 *owner = OwnerMap();
	const uint16 under = (owner && px >= 0 && py >= 0 && px < width && py < height) ? owner[(size_t)py * width + px] : 0;
	for (size_t i = 0; i < hosts.size(); i++) {
		const int ignore = hosts[i]->id != under;
		hosts[i]->ignore = ignore;
		HostClickThrough(hosts[i]->win, ignore != 0);
	}
}

void HostExit(void)
{
	for (size_t i = 0; i < hosts.size(); i++)
		destroy(hosts[i]);
	hosts.clear();
	host_order.clear();
	for (size_t k = 0; k < 8; k++)
		overlay_destroy(overlays[k]);
}

}

#endif
