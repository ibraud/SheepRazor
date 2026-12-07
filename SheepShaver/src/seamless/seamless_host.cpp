/*
 *  seamless_host.cpp - Seamless window mode: one host window per guest window
 *
 *  SheepShaver seamless fork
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

#include "seamless.h"
#include "seamless_host.h"

// Platform helpers (macOS: utils_macosx.mm)
#ifdef __APPLE__
extern void set_mouse_ignore(SDL_Window *window, int flag);
extern void seamless_setup_window(SDL_Window *window);
#else
static void set_mouse_ignore(SDL_Window *, int) {}
static void seamless_setup_window(SDL_Window *) {}
#endif

namespace seamless {

struct HostWin {
	uint32 addr;				// Guest window record
	SDL_Window *win;
	SDL_Renderer *ren;
	SDL_Texture *tex;
	int x, y, w, h;				// Guest bounds
	std::vector<uint32> pix;	// Retained pixels, ARGB, alpha 0 outside the window's shape
	std::vector<uint8> region;
	std::string title;
	uint16 id;					// Index + 1 in the current window list
	int ignore;					// Last mouse pass-through state set, -1 = none
	bool fresh;					// No retained pixels yet
	bool seen;
};

static std::vector<HostWin *> hosts;
static std::vector<uint32> host_order;	// Guest windows front to back, as stacked on the host (our belief)
static uint32 last_generation = 0;
static SDL_AtomicInt focus_id;			// SDL window ID that gained focus, 0 = none
static int restack_hold = 0;			// Ticks to wait before correcting the stacking
static int tick_count = 0;
static int origin_x = 0, origin_y = 0;	// Host position of the guest screen

static HostWin *find(uint32 addr)
{
	for (size_t i = 0; i < hosts.size(); i++)
		if (hosts[i]->addr == addr)
			return hosts[i];
	return NULL;
}

// MacRoman to UTF-8, plain ASCII kept and everything else replaced
static std::string host_title(const std::string &mac)
{
	std::string s;
	for (size_t i = 0; i < mac.size(); i++)
		s.push_back((mac[i] >= 0x20 && mac[i] < 0x7f) ? mac[i] : '?');
	return s;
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
	h->pix.assign((size_t)h->w * h->h, 0);
	h->fresh = true;
	return true;
}

static HostWin *create(const Window &gw)
{
	HostWin *h = new HostWin;
	h->addr = gw.addr;
	h->x = gw.left; h->y = gw.top;
	h->w = gw.right - gw.left; h->h = gw.bottom - gw.top;
	h->tex = NULL; h->ren = NULL;
	h->id = 0; h->ignore = -1; h->fresh = true; h->seen = true;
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
	SDL_SetWindowPosition(h->win, origin_x + h->x, origin_y + h->y);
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

static inline uint32 frame_pixel(const uint8 *p, bool swap)
{
	uint32 v;
	memcpy(&v, p, 4);
	if (swap)
		v = __builtin_bswap32(v);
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
				if (owned || (on_screen && (d[x] >> 24) == 0))
					d[x] = frame_pixel(pixels + (size_t)sy * pitch + (size_t)sx * 4, swap);
				else if ((d[x] >> 24) == 0)
					d[x] = 0xffffffff;
			}
		}
		h->fresh = false;
	} else {
		if (x0 >= x1 || y0 >= y1)
			return;
		bool any = false;
		for (int sy = y0; sy < y1; sy++) {
			const uint16 *o = owner + (size_t)sy * width;
			const uint8 *s = pixels + (size_t)sy * pitch;
			uint32 *d = &h->pix[(size_t)(sy - h->y) * h->w];
			for (int sx = x0; sx < x1; sx++)
				if (o[sx] == h->id) {
					d[sx - h->x] = frame_pixel(s + (size_t)sx * 4, swap);
					any = true;
				}
		}
		if (!any)
			return;
	}

	if (full) {
		SDL_UpdateTexture(h->tex, NULL, &h->pix[0], h->w * 4);
	} else {
		SDL_Rect r = { x0 - h->x, y0 - h->y, x1 - x0, y1 - y0 };
		SDL_UpdateTexture(h->tex, &r, &h->pix[(size_t)r.y * h->w + r.x], h->w * 4);
	}
	SDL_SetRenderDrawColor(h->ren, 0, 0, 0, 0);
	SDL_RenderClear(h->ren);
	SDL_RenderTexture(h->ren, h->tex, NULL, NULL);
	SDL_RenderPresent(h->ren);
}

// Make the host stacking of our windows match the guest order 'want'
// (front to back) by raising as few windows as possible, so that other
// applications' windows sitting between ours stay where they are.
static void restack(const std::vector<uint32> &want)
{
	// Find the longest tail of 'want' that is already in this relative order
	size_t k = want.size();
	size_t limit = host_order.size();		// Position in host_order the next match must come before
	while (k > 0) {
		size_t pos = host_order.size();
		for (size_t i = 0; i < limit; i++)
			if (host_order[i] == want[k - 1]) { pos = i; break; }
		if (pos == host_order.size())
			break;							// New window, or out of order
		limit = pos;
		k--;
	}
	// Raise the rest, backmost first
	for (size_t i = k; i-- > 0; ) {
		HostWin *h = find(want[i]);
		if (h)
			SDL_RaiseWindow(h->win);
	}
	host_order = want;
}

void HostFocusGained(uint32 id)
{
	SDL_SetAtomicInt(&focus_id, (int)id);
}

int HostWindowCount(void)
{
	return (int)hosts.size();
}

void HostFrame(const uint8 *pixels, int pitch, int width, int height, bool swap,
               int dx, int dy, int dw, int dh, int px, int py, int ox, int oy)
{
	origin_x = ox;
	origin_y = oy;
	const std::vector<Window> &ws = Windows();
	const bool changed = Generation() != last_generation;
	last_generation = Generation();
	tick_count++;

	// The host raised one of our windows (a click on it, or the window
	// switcher). Record that, and give the guest a moment to follow before
	// the stacking is corrected.
	const uint32 fid = (uint32)SDL_SetAtomicInt(&focus_id, 0);
	if (fid) {
		for (size_t i = 0; i < hosts.size(); i++)
			if (SDL_GetWindowID(hosts[i]->win) == fid) {
				std::vector<uint32>::iterator it = std::find(host_order.begin(), host_order.end(), hosts[i]->addr);
				if (it != host_order.end()) {
					host_order.erase(it);
					host_order.insert(host_order.begin(), hosts[i]->addr);
					restack_hold = 30;
				}
			}
	}

	std::vector<HostWin *> shown;
	if (changed) {
		for (size_t i = 0; i < hosts.size(); i++)
			hosts[i]->seen = false;
		for (size_t i = 0; i < ws.size(); i++) {
			const Window &gw = ws[i];
			const int w = gw.right - gw.left, hgt = gw.bottom - gw.top;
			HostWin *h = find(gw.addr);
			if (!h) {
				h = create(gw);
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
				if (gw.left != h->x || gw.top != h->y) {
					h->x = gw.left; h->y = gw.top;
					SDL_SetWindowPosition(h->win, origin_x + h->x, origin_y + h->y);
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
			host_order.erase(std::remove(host_order.begin(), host_order.end(), hosts[i]->addr), host_order.end());
			destroy(hosts[i]);
			hosts.erase(hosts.begin() + i);
		}
	}

	// Pixels. A change in the window list can move pixels around without
	// the frame comparison noticing, so it refreshes every window in full.
	if (pixels)
		for (size_t i = 0; i < hosts.size(); i++)
			refresh(hosts[i], pixels, pitch, width, height, swap, dx, dy, dw, dh, changed);

	for (size_t i = 0; i < shown.size(); i++)		// Shown only once they have content
		SDL_ShowWindow(shown[i]->win);

	// Stacking
	std::vector<uint32> want;
	for (size_t i = 0; i < ws.size(); i++)
		if (find(ws[i].addr))
			want.push_back(ws[i].addr);
	if (restack_hold > 0 && !want.empty() && !host_order.empty() && want[0] == host_order[0])
		restack_hold = 0;							// The guest followed
	if (restack_hold > 0)
		restack_hold--;
	else if (want != host_order)
		restack(want);

	// Clicks go to a window only where the guest shows that window
	const uint16 *owner = OwnerMap();
	const uint16 under = (owner && px >= 0 && py >= 0 && px < width && py < height) ? owner[(size_t)py * width + px] : 0;
	for (size_t i = 0; i < hosts.size(); i++) {
		const int ignore = hosts[i]->id != under;
		if (ignore != hosts[i]->ignore || (tick_count + i) % 15 == 0) {
			hosts[i]->ignore = ignore;
			set_mouse_ignore(hosts[i]->win, ignore);
		}
	}
}

void HostExit(void)
{
	for (size_t i = 0; i < hosts.size(); i++)
		destroy(hosts[i]);
	hosts.clear();
	host_order.clear();
}

}

#endif
