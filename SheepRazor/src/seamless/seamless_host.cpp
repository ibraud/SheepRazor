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
#include <vector>

#include "seamless.h"
#include "seamless_host.h"
#include "seamless_pieces.h"
#include "adb.h"

// Platform helpers (macOS: utils_macosx.mm; Windows: seamless_windows.cpp)
// and the video driver's part
#if defined(__APPLE__) || defined(_WIN32)
#include "seamless_platform.h"
#define HAVE_WINDOW_RANKS 1
#else
static void set_mouse_ignore(SDL_Window *, int) {}
static void seamless_setup_window(SDL_Window *) {}
static void VideoOverlayMakeKey(void) {}
bool seamless_app_active(void);
#endif

namespace seamless {

// One piece of a guest window (seamless_pieces.h) and its host window
struct HostWin : public Piece {
	uint32 addr;				// Guest window record
	int disp;					// Which display this piece of the window is on
	SDL_Window *win;
	SDL_Renderer *ren;
	SDL_Texture *tex;
	std::vector<uint8> region;
	std::string title;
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
static const uint8 *frame_ramp = NULL;	// HostFrameRamp()

// A click sent to the guest to make it raise a window the host raised
static int raise_phase = 0;				// 0 idle, 1 pointer moved, 2 button down
static int raise_timer = 0;
static uint32 pending_raise = 0;		// Window the host raised and the guest has not yet
static uint32 requested_raise = 0;		// Window the guest has been asked to raise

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

// Put a piece's host window where it belongs on the host
static void host_pos(const HostWin *h, int &x, int &y)
{
	const Display &d = disp[(size_t)h->disp < disp.size() ? h->disp : 0];
	x = d.host_x + h->x - d.x;
	y = d.host_y + h->y - d.y;
}

static void place(HostWin *h)
{
	int hx, hy;
	host_pos(h, hx, hy);
	SDL_SetWindowPosition(h->win, hx, hy);
}

static void destroy(HostWin *h)
{
	if (h->tex) SDL_DestroyTexture(h->tex);
	if (h->ren) SDL_DestroyRenderer(h->ren);
	if (h->win) SDL_DestroyWindow(h->win);
	delete h;
}

// A texture, and kept pixels, of the piece's size
static bool make_texture(HostWin *h)
{
	if (h->tex)
		SDL_DestroyTexture(h->tex);
	h->tex = SDL_CreateTexture(h->ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, h->w, h->h);
	if (!h->tex)
		return false;
	SDL_SetTextureBlendMode(h->tex, SDL_BLENDMODE_NONE);
	SDL_SetTextureScaleMode(h->tex, SDL_SCALEMODE_NEAREST);
	PieceResize(*h);
	return true;
}

// A borderless, transparent host window that does not take the keyboard
// when shown or raised
static SDL_Window *make_window(const char *title, int w, int h)
{
	SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
	SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_RAISED, "0");
	return SDL_CreateWindow(title, w, h, SDL_WINDOW_BORDERLESS | SDL_WINDOW_TRANSPARENT | SDL_WINDOW_HIDDEN);
}

static HostWin *create(const Window &gw, int d, int x, int y, int w, int hgt)
{
	HostWin *h = new HostWin;
	h->addr = gw.addr;
	h->disp = d;
	h->x = x; h->y = y;
	h->w = w; h->h = hgt;
	h->tex = NULL; h->ren = NULL;
	h->seen = true;
	h->ready = false; h->visible = false; h->made_in_space = in_space();
	h->title = gw.title;

	h->win = make_window(MacRomanToUTF8(gw.title).c_str(), h->w, h->h);
	if (h->win)
		h->ren = SDL_CreateRenderer(h->win, NULL);
	if (!h->win || !h->ren || !make_texture(h)) {
		destroy(h);
		return NULL;
	}
	seamless_setup_window(h->win);
	place(h);
	return h;
}

// Draw a texture over all of its window
static void present(SDL_Renderer *ren, SDL_Texture *tex)
{
	SDL_SetRenderDrawColor(ren, 0, 0, 0, 0);
	SDL_RenderClear(ren);
	SDL_RenderTexture(ren, tex, NULL, NULL);
	SDL_RenderPresent(ren);
}

// Put a piece's kept pixels on screen: 'part' of them (in the piece's own
// coordinates) are new, or all if NULL
static void draw(HostWin *h, const SDL_Rect *part)
{
	const uint64 stats_t = VideoStatsNow();		// SS_FRAME_STATS: the texture update and the present
	uint64 stats_bytes;
	if (!part) {
		SDL_UpdateTexture(h->tex, NULL, &h->pix[0], h->w * 4);
		stats_bytes = (uint64)h->w * h->h * 4;
	} else {
		SDL_UpdateTexture(h->tex, part, &h->pix[(size_t)part->y * h->w + part->x], h->w * 4);
		stats_bytes = (uint64)part->w * part->h * 4;
	}
	present(h->ren, h->tex);
	VideoStatsHostWin(stats_t, stats_bytes);
}

// The window takes clicks, and shows, where it has pixels (see HostShape)
static void update_shape(HostWin *h)
{
	// One pixel more all round than what is shown: SDL was seen to let a
	// click through on the last row of a window at the bottom edge of the
	// screen. It shows nothing more for it, the pixels there being
	// transparent. (Not on Windows, where the shape is the region, and the
	// region what shows.)
#ifdef _WIN32
	const bool grow = false;
#else
	const bool grow = true;
#endif
	const int gen = HostShapeGeneration(h->win);
	SDL_Surface *shape = HostShape(h->win, false, false);
	if (!shape || shape->w != h->w || shape->h != h->h)
		return;
	const bool fresh = HostShapeGeneration(h->win) != gen;
	if (PieceShape(*h, (uint32 *)shape->pixels, shape->pitch, grow) || fresh)
		HostShapeCommit(h->win);			// It shows where it takes clicks
}

// Copy what the guest shows of this window from the frame into its retained
// pixels and put them on screen, and rebuild the window's shape
static void refresh_all(HostWin *h, const FrameView &f)
{
	if (!f.owner)
		return;
	const int restored = PieceRefreshAll(*h, f, h->region, (uint32)tick_count);
	if (restored)
		DebugLog("'%s': %d pixels now covered put back to what they were before the window in front was drawn", h->title.c_str(), restored);
	update_shape(h);
	draw(h, NULL);
}

// SEAMLESS_REDRAW=all draws every window with a pixel of its own in the
// changed rectangle, as before (see PieceRefreshRect)
static bool redraw_all(void)
{
	static int all = -1;
	if (all < 0) {
		const char *e = getenv("SEAMLESS_REDRAW");
		all = e && strcmp(e, "all") == 0;
	}
	return all != 0;
}

// The same inside the rectangle of the frame that changed, for a window
// with a pixel there that differs from what it keeps
static void refresh_rect(HostWin *h, const FrameView &f, int rx, int ry, int rw, int rh)
{
	int x0, y0, x1, y1;
	if (!f.owner || !PieceRefreshRect(*h, f, rx, ry, rw, rh, (uint32)tick_count, redraw_all(), x0, y0, x1, y1))
		return;
	const SDL_Rect r = { x0 - h->x, y0 - h->y, x1 - x0, y1 - y0 };
	draw(h, &r);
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

// The overlay window for display k, made hidden. False if it could not be made.
static bool overlay_make(ExtraOverlay &o, const Display &d, size_t k)
{
	o.w = d.w; o.h = d.h;
	o.hx = d.host_x; o.hy = d.host_y;
	o.win = make_window("", o.w, o.h);
	if (o.win)
		o.ren = SDL_CreateRenderer(o.win, NULL);
	if (o.ren)
		o.tex = SDL_CreateTexture(o.ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, o.w, o.h);
	if (!o.tex) {
		overlay_destroy(o);
		return false;
	}
	SDL_SetTextureBlendMode(o.tex, SDL_BLENDMODE_NONE);
	SDL_SetTextureScaleMode(o.tex, SDL_SCALEMODE_NEAREST);
	seamless_setup_window(o.win);
	SDL_SetWindowPosition(o.win, o.hx, o.hy);
	HostShape(o.win, true, true);		// Solid: it shows and takes the mouse all over
	o.pix.assign((size_t)o.w * o.h, 0);
	DebugLog("overlay for display %d made: %dx%d at %d,%d", (int)k + 1, o.w, o.h, o.hx, o.hy);
	return true;
}

// Show in an overlay what the mask has of its display
static void overlay_draw(ExtraOverlay &o, const Display &d, const FrameView &f, const uint8 *mask)
{
	if (o.hx != d.host_x || o.hy != d.host_y) {
		o.hx = d.host_x; o.hy = d.host_y;
		SDL_SetWindowPosition(o.win, o.hx, o.hy);
	}
	for (int y = 0; y < o.h; y++) {
		const uint8 *m = mask + (size_t)(d.y + y) * f.width + d.x;
		const uint8 *src = f.pixels + (size_t)(d.y + y) * f.pitch + (size_t)d.x * 4;
		uint32 *dst = &o.pix[(size_t)y * o.w];
		for (int x = 0; x < o.w; x++)
			dst[x] = m[x] ? FramePixel(src + (size_t)x * 4, f.swap, f.ramp) : 0;
	}
	SDL_UpdateTexture(o.tex, NULL, &o.pix[0], o.w * 4);
	present(o.ren, o.tex);
	if (!o.shown) {
		o.shown = true;
		SDL_ShowWindow(o.win);
		SDL_RaiseWindow(o.win);				// Above the windows' pieces
	}
}

static void overlay_frame(const FrameView &f)
{
	const uint8 *mask = Mask();
	button_ticks = GuestButtonDown() ? button_ticks + 1 : 0;
	// (not while a program has the whole screen: the other displays show
	// the host's desktop then, and this would take the mouse there)
	const bool active = mask && f.pixels && !in_space() && !auto_desktop.ProgramHasScreen() && seamless_app_active()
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
		if (o.win || overlay_make(o, disp[k], k))
			overlay_draw(o, disp[k], f, mask);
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

// For tests: the host windows kept, whether the host shows them or not
const char *HostWindowReport(char *buf, int size)
{
	// Front to back as we believe the host has them, a window's pieces in
	// the order of their displays; then any the order does not name
	std::vector<const HostWin *> list;
	for (size_t i = 0; i < host_order.size(); i++)
		for (size_t d = 0; d < 8; d++)
			for (size_t k = 0; k < hosts.size(); k++)
				if (hosts[k]->addr == host_order[i] && hosts[k]->disp == (int)d)
					list.push_back(hosts[k]);
	for (size_t k = 0; k < hosts.size(); k++)
		if (std::find(list.begin(), list.end(), hosts[k]) == list.end())
			list.push_back(hosts[k]);
	int len = snprintf(buf, size, "ok %d", (int)list.size());
	for (size_t k = 0; k < list.size() && len < size; k++) {
		const HostWin *h = list[k];
		int hx = 0, hy = 0;
		if (!disp.empty())
			host_pos(h, hx, hy);
		len += snprintf(buf + len, size - len, " | %08x %d %d %d %d %d %s", h->addr, h->disp + 1, hx, hy, h->w, h->h,
			h->visible ? "shown" : h->ready ? "held" : "new");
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

// The pixels a piece's texture draws that differ from those it keeps, read
// back before they are presented; -1 if they could not be read back at the
// piece's own size
static int texture_differs(HostWin *h)
{
	int drawn = 0;
	SDL_SetRenderDrawColor(h->ren, 0, 0, 0, 0);
	SDL_RenderClear(h->ren);
	SDL_RenderTexture(h->ren, h->tex, NULL, NULL);
	SDL_Surface *got = SDL_RenderReadPixels(h->ren, NULL);
	SDL_Surface *g = got && got->format != SDL_PIXELFORMAT_ARGB8888 ? SDL_ConvertSurface(got, SDL_PIXELFORMAT_ARGB8888) : got;
	if (!g || g->w != h->w || g->h != h->h)
		drawn = -1;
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
	return drawn;
}

// Answer a HostPixelCheck() that is waiting
static void pixel_check(const FrameView &f)
{
	if (!f.pixels || !f.owner || SDL_GetAtomicInt(&pixel_check_state) != 1)
		return;
	int kept = 0, drawn = 0, unread = 0;
	for (size_t i = 0; i < hosts.size(); i++) {
		kept += PieceStale(*hosts[i], f);
		const int d = texture_differs(hosts[i]);
		if (d < 0)
			unread++;
		else
			drawn += d;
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


/*
 *  One frame: the steps of HostFrame(), in its order
 */

// Desktop mode over: the windows held back meanwhile are shown, all are
// placed again (the host may have moved them on the way back), and for
// a while a change in the host's order is taken as ours, not the user's
// (the windows shown just now come up in front)
static bool was_space = false, was_program = false;
static int space_quiet = 0;

static void note_desktop_mode(bool space, bool program)
{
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
}

// The piece of guest window number 'id' on display k, of the given bounds:
// its host window made, or brought to that size, place and title. NULL if
// it could not be made; 'made' gets the new ones.
static HostWin *sync_piece(const Window &gw, int k, int x, int y, int w, int hgt, std::vector<HostWin *> &made)
{
	HostWin *h = find_piece(gw.addr, k);
	if (!h) {
		h = create(gw, k, x, y, w, hgt);
		if (!h)
			return NULL;
		hosts.push_back(h);
		made.push_back(h);
		return h;
	}
	if (w != h->w || hgt != h->h) {
		h->w = w; h->h = hgt;
		SDL_SetWindowSize(h->win, w, hgt);
		make_texture(h);
	}
	if (x != h->x || y != h->y) {
		h->x = x; h->y = y;
		place(h);
	}
	if (gw.title != h->title) {
		h->title = gw.title;
		SDL_SetWindowTitle(h->win, MacRomanToUTF8(gw.title).c_str());
	}
	return h;
}

// Bring the host windows in line with the guest's window list: one for
// each part of a window on a display, none for windows that are gone
static void sync_pieces(const std::vector<Window> &ws, std::vector<HostWin *> &made)
{
	for (size_t i = 0; i < hosts.size(); i++)
		hosts[i]->seen = false;
	for (size_t i = 0; i < ws.size(); i++)
		for (size_t k = 0; k < disp.size(); k++) {
			int x, y, w, hgt;
			if (!VisiblePart(ws[i], disp[k], x, y, w, hgt))
				continue;					// Not on this display: no host window there
			HostWin *h = sync_piece(ws[i], (int)k, x, y, w, hgt, made);
			if (!h)
				continue;
			h->region = ws[i].region;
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

// A display is somewhere else on the host, or the host may have moved our
// windows (a display went away): place them all again
static void place_all_pieces(void)
{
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

static void hide_pieces(const std::vector<HostWin *> &to_hide, bool space, bool program)
{
	if (to_hide.empty())
		return;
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

// Pieces are shown once they have content, unless held back (HoldPiece). In
// desktop mode the Space alone shows the main display: a piece shown there
// would also be on the desktop's Space, and Mission Control and the window
// switcher would take the user to it. A piece made then would go into the
// Space, over the guest screen, and stay in front there. While a program
// has the whole screen, the other displays show the host's desktop, not the
// backdrop the program covers them with. 'made': the pieces made this frame.
static void show_or_hold_pieces(const std::vector<HostWin *> &made, bool space, bool program)
{
	for (size_t i = 0; i < made.size(); i++)
		made[i]->ready = true;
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
		} else if (hold && !h->visible && std::find(made.begin(), made.end(), h) != made.end())
			DebugLog("host window '%s' (display %d) held back from the start", h->title.c_str(), h->disp + 1);
	}
	hide_pieces(to_hide, space, program);
}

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

// How many ticks apart the host's order is read now. Host input, or the
// application brought forward or sent back: the host may have restacked our
// windows, so read at full rate again.
static int ranks_interval(void)
{
	static int ranks_input = 0;
	const bool app_active = seamless_app_active();
	if (app_active && !was_app_active)
		since_activation = 0;
	else if (since_activation < 1000000)
		since_activation++;
	const int input = VideoHostInputCount();
	const Uint64 now_ms = SDL_GetTicks();
	if (ranks_since == 0)
		ranks_since = now_ms;
	if (input != ranks_input || app_active != was_app_active) {
		ranks_input = input;
		ranks_since = now_ms;
	}
	was_app_active = app_active;
	return now_ms - ranks_since >= RANKS_QUIET_MS ? RANKS_QUIET_TICKS : RANKS_TICKS;
}

// The guest windows front to back, as the host has them stacked now
static std::vector<uint32> read_host_order(void)
{
	std::vector<SDL_Window *> wins(hosts.size());
	std::vector<int> rank(hosts.size());
	std::vector<uint32> addr(hosts.size());
	for (size_t i = 0; i < hosts.size(); i++) {
		wins[i] = hosts[i]->win;
		addr[i] = hosts[i]->addr;
	}
	const uint64 stats_ranks = VideoStatsNow();
	seamless_window_ranks(&wins[0], (int)hosts.size(), &rank[0]);
	VideoStatsRanks(stats_ranks);
	return OrderByRank(addr, rank, host_order);
}

// The host has our windows in another order than we arranged: note it,
// and whether the guest is to follow (pending_raise)
static void host_order_changed(const std::vector<uint32> &actual, const std::vector<Window> &ws, uint32 guest_front, bool space)
{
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
		return;
	if (!host_front_normal || host_front_normal == guest_front)
		return;
	if (since_activation > 60)
		DebugLog("host order changed: host front %08x, guest front %08x; not forwarded, we were already active", host_front_normal, guest_front);
	else if (host_front_normal != pending_raise && !debug_no_raise) {
		DebugLog("host order changed: host front %08x, guest front %08x -> pending raise", host_front_normal, guest_front);
		pending_raise = host_front_normal;
		restack_hold = 45;					// Time for the guest to act on a click
	}
}

static void watch_host_order(const std::vector<Window> &ws, uint32 guest_front, bool space)
{
	const int every = ranks_interval();
	if (order_settle > 0)
		order_settle--;
	else if (tick_count % every == 0 && raise_phase == 0 && !hosts.empty()) {
		const std::vector<uint32> actual = read_host_order();
		if (actual != host_order)
			host_order_changed(actual, ws, guest_front, space);
	}
}
#endif

// A raise is over once the guest has the window in front, or it is gone
static void settle_raises(uint32 guest_front)
{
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
}

// The click on a title bar, a step each tick: press, then release
static void step_title_click(void)
{
	if (--raise_timer > 0)
		return;
	if (raise_phase == 1) {
		DebugLog("raise forwarding: synthetic title click");
		ADBMouseDown(0);
		raise_phase = 2;
		raise_timer = 4;
	} else {
		ADBMouseUp(0);
		raise_phase = 0;
		restack_hold = 45;						// Time for the guest to act on it
	}
}

// The host raised a window and the guest has not followed: it was raised
// without a click the guest acted on (window switcher, Mission Control).
// Ask the guest once: through the event filter, or failing that with a
// click on the window's title bar. Only a window the host is known to have
// raised is ever clicked this way.
static void forward_raise(const std::vector<Window> &ws, const std::vector<uint32> &want, int width, int height)
{
	int cx, cy;
	HostWin *hf = find(pending_raise);
	const bool normal = hf && hf->id > 0 && !ws[hf->id - 1].floating;
	const bool can_click = normal && !GuestButtonDown() && !MenuOpen()
		&& TitlePoint(ws, OwnerMap(), pending_raise, width, height, &cx, &cy);
	const uint32 target = pending_raise;
	pending_raise = 0;							// One attempt
	if (normal && RequestSelect(target, ws[hf->id - 1].app_layer)) {
		requested_raise = target;
		restack_hold = 190;						// Until the request has been carried out or dropped
	} else if (can_click) {
		ADBMouseMoved(cx + OriginX(), cy + OriginY());
		raise_phase = 1;
		raise_timer = 4;
	} else if (want != host_order) {
		restack(want);
	}
}

// Keep the host's order and the guest's the same: the guest follows a raise
// made on the host, the host everything else
static void follow_stacking(const std::vector<Window> &ws, const std::vector<uint32> &want, uint32 guest_front, int width, int height)
{
	settle_raises(guest_front);
	if (raise_phase != 0)
		step_title_click();
	else if (restack_hold > 0)
		restack_hold--;
	else if (pending_raise && (GuestButtonDown() || MenuOpen())) {
		// Not in the middle of a drag or a menu: a window raised then is
		// redrawn under what the guest has drawn for the drag
	} else if (pending_raise)
		forward_raise(ws, want, width, height);
	else if (want != host_order)
		restack(want);
}

// Clicks go to a window only where the guest shows that window
static void set_click_through(const uint16 *owner, int px, int py, int width, int height)
{
	const uint16 under = (owner && px >= 0 && py >= 0 && px < width && py < height) ? owner[(size_t)py * width + px] : 0;
	for (size_t i = 0; i < hosts.size(); i++)
		HostClickThrough(hosts[i]->win, hosts[i]->id != under);
}

void HostFrame(const uint8 *pixels, int pitch, int width, int height, bool swap,
               int dx, int dy, int dw, int dh, int px, int py, int ox, int oy)
{
	const FrameView frame = { pixels, pitch, width, height, swap, frame_ramp, OwnerMap() };
	if (host_pixels_only) {
		if (pixels && Generation() == last_generation)
			for (size_t i = 0; i < hosts.size(); i++)
				refresh_rect(hosts[i], frame, dx, dy, dw, dh);
		return;
	}
	// The displays: as set, or the one the frame is
	std::vector<Display> now = Displays();
	if (now.empty()) {
		const Display one = { 0, 0, width, height, ox, oy };
		now.push_back(one);
	}
	const DisplayChange displays = CompareDisplays(now, disp);
	const bool space = in_space();
	const bool program = auto_desktop.ProgramHasScreen();
	note_desktop_mode(space, program);

	bool relaid = false, place_all = false;
	if (!displays.same || replace_all) {
		// The windows are placed again once they have been cut to the
		// displays as they are now
		disp = now;
		replace_all = false;
		relaid = !displays.same_guest;
		place_all = true;
	}
	const std::vector<Window> &ws = Windows();
	const bool changed = Generation() != last_generation || relaid;
	last_generation = Generation();
	tick_count++;

	(void)SDL_SetAtomicInt(&focus_id, 0);			// Focus events are not needed where the real order can be read

	std::vector<HostWin *> made;
	if (changed)
		sync_pieces(ws, made);
	if (place_all)
		place_all_pieces();

	// Pixels. A change in the window list can move pixels around without
	// the frame comparison noticing, so it refreshes every window in full.
	if (pixels)
		for (size_t i = 0; i < hosts.size(); i++) {
			if (changed)
				refresh_all(hosts[i], frame);
			else
				refresh_rect(hosts[i], frame, dx, dy, dw, dh);
		}
	pixel_check(frame);

	show_or_hold_pieces(made, space, program);
	if (disp.size() > 1 || overlays[1].win)
		overlay_frame(frame);

	// Stacking
	std::vector<uint32> want;
	for (size_t i = 0; i < ws.size(); i++)
		if (find(ws[i].addr))
			want.push_back(ws[i].addr);
	const uint32 guest_front = FrontNormal(ws);
#ifdef HAVE_WINDOW_RANKS
	watch_host_order(ws, guest_front, space);
#endif
	follow_stacking(ws, want, guest_front, width, height);

	set_click_through(frame.owner, px, py, width, height);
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
