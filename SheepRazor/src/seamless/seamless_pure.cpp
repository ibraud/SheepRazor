/*
 *  seamless_pure.cpp - Seamless window mode: what needs neither guest nor host
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  Text, regions, stacking, layout and the mask arithmetic: functions of
 *  their arguments alone. tests/seamless builds this file by itself.
 */

#include "seamless.h"
#include "seamless_hooks.h"
#include "seamless_mask.h"
#include "seamless_pieces.h"

#include <algorithm>

#include <math.h>
#include <string.h>

namespace seamless {
/*
 *  QuickDraw region rasteriser
 *
 *  A region is: int16 size, int16 top, left, bottom, right, then (if size >
 *  10) rows of "y, x, x, ..., 0x7FFF" ending with a lone 0x7FFF. Each x in a
 *  row toggles whether pixels from that x onwards are inside, starting at
 *  that y and lasting until the next row.
 */

static const uint16 macroman_high[128] = {
	0x00c4, 0x00c5, 0x00c7, 0x00c9, 0x00d1, 0x00d6, 0x00dc, 0x00e1,
	0x00e0, 0x00e2, 0x00e4, 0x00e3, 0x00e5, 0x00e7, 0x00e9, 0x00e8,
	0x00ea, 0x00eb, 0x00ed, 0x00ec, 0x00ee, 0x00ef, 0x00f1, 0x00f3,
	0x00f2, 0x00f4, 0x00f6, 0x00f5, 0x00fa, 0x00f9, 0x00fb, 0x00fc,
	0x2020, 0x00b0, 0x00a2, 0x00a3, 0x00a7, 0x2022, 0x00b6, 0x00df,
	0x00ae, 0x00a9, 0x2122, 0x00b4, 0x00a8, 0x2260, 0x00c6, 0x00d8,
	0x221e, 0x00b1, 0x2264, 0x2265, 0x00a5, 0x00b5, 0x2202, 0x2211,
	0x220f, 0x03c0, 0x222b, 0x00aa, 0x00ba, 0x03a9, 0x00e6, 0x00f8,
	0x00bf, 0x00a1, 0x00ac, 0x221a, 0x0192, 0x2248, 0x2206, 0x00ab,
	0x00bb, 0x2026, 0x00a0, 0x00c0, 0x00c3, 0x00d5, 0x0152, 0x0153,
	0x2013, 0x2014, 0x201c, 0x201d, 0x2018, 0x2019, 0x00f7, 0x25ca,
	0x00ff, 0x0178, 0x2044, 0x20ac, 0x2039, 0x203a, 0xfb01, 0xfb02,
	0x2021, 0x00b7, 0x201a, 0x201e, 0x2030, 0x00c2, 0x00ca, 0x00c1,
	0x00cb, 0x00c8, 0x00cd, 0x00ce, 0x00cf, 0x00cc, 0x00d3, 0x00d4,
	0xf8ff, 0x00d2, 0x00da, 0x00db, 0x00d9, 0x0131, 0x02c6, 0x02dc,
	0x00af, 0x02d8, 0x02d9, 0x02da, 0x00b8, 0x02dd, 0x02db, 0x02c7,
};

std::string MacRomanToUTF8(const std::string &mac)
{
	std::string s;
	for (size_t i = 0; i < mac.size(); i++) {
		const uint8 c = (uint8)mac[i];
		const uint32 u = c < 0x80 ? c : macroman_high[c - 0x80];
		if (u < 0x20)
			s.push_back(' ');
		else if (u < 0x80)
			s.push_back((char)u);
		else if (u < 0x800) {
			s.push_back((char)(0xc0 | (u >> 6)));
			s.push_back((char)(0x80 | (u & 0x3f)));
		} else {
			s.push_back((char)(0xe0 | (u >> 12)));
			s.push_back((char)(0x80 | ((u >> 6) & 0x3f)));
			s.push_back((char)(0x80 | (u & 0x3f)));
		}
	}
	return s;
}

std::vector<uint32> PlanRaises(const std::vector<uint32> &have, const std::vector<uint32> &want)
{
	// Find the longest tail of 'want' that 'have' already holds in this
	// relative order; everything in front of it has to be raised.
	size_t k = want.size();
	size_t limit = have.size();			// The next match must come before this position
	while (k > 0) {
		size_t pos = have.size();
		for (size_t i = 0; i < limit; i++)
			if (have[i] == want[k - 1]) { pos = i; break; }
		if (pos == have.size())
			break;						// New window, or out of order
		limit = pos;
		k--;
	}
	std::vector<uint32> raise;
	for (size_t i = k; i-- > 0; )		// Backmost first, so the front one ends on top
		raise.push_back(want[i]);
	return raise;
}

static inline int16 be16(const uint8 *p) { return (int16)((p[0] << 8) | p[1]); }

static void emit_rows(const std::vector<int16> &xs, int y0, int y1, int width, int height, SpanFunc span, void *ctx)
{
	if (y0 < 0) y0 = 0;
	if (y1 > height) y1 = height;
	for (int y = y0; y < y1; y++) {
		for (size_t i = 0; i + 1 < xs.size(); i += 2) {
			int x0 = xs[i], x1 = xs[i + 1];
			if (x0 < 0) x0 = 0;
			if (x1 > width) x1 = width;
			if (x0 < x1)
				span(ctx, y, x0, x1);
		}
	}
}

bool RasteriseRegion(const uint8 *rgn, size_t size, int width, int height, SpanFunc span, void *ctx)
{
	if (size < 10)
		return false;
	const size_t rgn_size = (uint16)be16(rgn);
	if (rgn_size < 10 || rgn_size > size)
		return false;
	const int top = be16(rgn + 2), left = be16(rgn + 4), bottom = be16(rgn + 6), right = be16(rgn + 8);
	if (bottom <= top || right <= left)
		return true;					// Empty region

	std::vector<int16> xs;				// Sorted toggle points of the current band
	if (rgn_size == 10) {				// Plain rectangle
		xs.push_back(left);
		xs.push_back(right);
		emit_rows(xs, top, bottom, width, height, span, ctx);
		return true;
	}

	size_t pos = 10;
	int band_y = 0;
	bool have_band = false;
	for (;;) {
		if (pos + 2 > rgn_size)
			return false;
		const int16 y = be16(rgn + pos);
		pos += 2;
		if (y == 0x7fff)
			break;
		if (have_band) {
			if (y < band_y)
				return false;			// Rows must go downwards
			emit_rows(xs, band_y, y, width, height, span, ctx);
		}
		for (;;) {
			if (pos + 2 > rgn_size)
				return false;
			const int16 x = be16(rgn + pos);
			pos += 2;
			if (x == 0x7fff)
				break;
			// Toggle x in the sorted list
			size_t i = 0;
			while (i < xs.size() && xs[i] < x)
				i++;
			if (i < xs.size() && xs[i] == x)
				xs.erase(xs.begin() + i);
			else
				xs.insert(xs.begin() + i, x);
		}
		if (xs.size() & 1)
			return false;				// Toggle points come in pairs
		band_y = y;
		have_band = true;
	}
	return xs.empty();					// A well-formed region closes every span
}


void OffsetRegion(std::vector<uint8> &rgn, int dx, int dy)
{
	if (rgn.size() < 10 || (dx == 0 && dy == 0))
		return;
	size_t size = (uint16)be16(&rgn[0]);
	if (size > rgn.size())
		size = rgn.size();
	struct Put { static void at(uint8 *p, int d) { const int v = be16(p) + d; p[0] = (uint8)(v >> 8); p[1] = (uint8)v; } };
	Put::at(&rgn[2], dy); Put::at(&rgn[4], dx); Put::at(&rgn[6], dy); Put::at(&rgn[8], dx);
	size_t pos = 10;
	while (pos + 2 <= size) {				// Rows: y, then x values up to the end mark
		if (be16(&rgn[pos]) == 0x7fff)
			break;
		Put::at(&rgn[pos], dy);
		pos += 2;
		while (pos + 2 <= size && be16(&rgn[pos]) != 0x7fff) {
			Put::at(&rgn[pos], dx);
			pos += 2;
		}
		pos += 2;
	}
}


/*
 *  Smaller screen sizes for programs ("program mode"; prefs item
 *  seamlessmodes)
 */

int StandardModes(int dw, int dh, int *ws, int *hs, int max)
{
	static const int sizes[][2] = { { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1152, 870 }, { 1280, 1024 }, { 1600, 1200 } };
	int n = 0;
	for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]) && n < max; i++) {
		const int w = sizes[i][0], h = sizes[i][1];
		if (w <= dw && h <= dh && (w != dw || h != dh)) {
			ws[n] = w;
			hs[n] = h;
			n++;
		}
	}
	return n;
}

// As SDL 3's logical presentation (UpdateLogicalPresentation() in
// SDL_render.c) places it: worked out in pixels, here returned in points
FitRect FitScreen(int win_w, int win_h, float density, int gw, int gh, bool integer)
{
	FitRect r = { 0, 0, (float)win_w, (float)win_h };
	if (!(density > 0))
		density = 1;
	if (win_w <= 0 || win_h <= 0 || gw <= 0 || gh <= 0)
		return r;
	const float ow = win_w * density, oh = win_h * density;
	const float want = (float)gw / gh, real = ow / oh;
	float w, h;
	if (integer) {
		float s = want > real ? (float)((int)ow / gw) : (float)((int)oh / gh);
		if (s < 1)
			s = 1;
		w = floorf(gw * s);
		h = floorf(gh * s);
	} else if (want > real) {
		w = floorf(ow);
		h = floorf(gh * (ow / gw));
	} else {
		h = floorf(oh);
		w = floorf(gw * (oh / gh));
	}
	r.x = (ow - w) / 2 / density;
	r.y = (oh - h) / 2 / density;
	r.w = w / density;
	r.h = h / density;
	return r;
}

void FitToGuest(const FitRect &fit, int gw, int gh, float px, float py, int &gx, int &gy)
{
	gx = fit.w > 0 ? (int)floorf((px - fit.x) * gw / fit.w) : 0;
	gy = fit.h > 0 ? (int)floorf((py - fit.y) * gh / fit.h) : 0;
	gx = gx < 0 ? 0 : gx >= gw ? gw - 1 : gx;
	gy = gy < 0 ? 0 : gy >= gh ? gh - 1 : gy;
}

int LayoutRows(int display_h, int host_mbar, int guest_mbar, int &h)
{
	const int top = host_mbar > guest_mbar ? host_mbar - guest_mbar : 0;
	h = display_h - top;
	return top;
}

Follow LayoutFollows(int space, bool by_user, bool program)
{
	if (program || !by_user)
		return FOLLOW_NONE;
	return space == 0 ? FOLLOW_DISPLAY : space == 1 ? FOLLOW_SPACE : FOLLOW_NONE;
}

int SpaceLayout(int space_w, int space_h, int top, int &w, int &h)
{
	if (space_w <= 0 || space_h <= 0 || (space_w >= w && space_h >= h))
		return top;
	w = space_w;
	h = space_h;
	return 0;
}

int BandRows(int win_h, int gh, int top)
{
	const int room = win_h - gh;
	return room < 0 ? 0 : room < top ? room : top > 0 ? top : 0;
}

void OverlayToGuest(int win_w, int win_h, float density, int gw, int gh, int rows, bool integer,
	float px, float py, int &gx, int &gy)
{
	if (rows < 0)
		rows = 0;
	const FitRect f = FitScreen(win_w, win_h, density, gw, gh + rows, integer);
	// (At 1:1 the factors are exactly 1, and this is the plain offset)
	const double sx = f.w > 0 ? (double)gw / f.w : 1, sy = f.h > 0 ? (double)(gh + rows) / f.h : 1;
	const double x = (px - f.x) * sx, y = (py - f.y) * sy - rows;
	gx = (int)x;					// (Towards zero, as before scaling was allowed for)
	gy = (int)floor(y);
	if (gy < 0 && gy >= -rows && gx >= 0 && gx < gw)
		gy = 0;
}


/*
 *  Desktop mode for a program that takes the whole screen
 */

AutoDesktop auto_desktop;

int AutoDesktop::Tick(bool hidden_now, bool desktop, bool settled)
{
	// A run of the other value counts once it is longer than GLITCH_TICKS,
	// from its start; a shorter one counts as more of the same
	if (hidden_now == hidden)
		contrary = 0;
	else if (++contrary > GLITCH_TICKS) {
		hidden = hidden_now;
		run = contrary - 1;
		contrary = 0;
	}
	// The menu bar shown counts only in front and settled: a game in the
	// background, and one just switched back to, shows the guest's desktop
	// until it has the screen again, and must not end desktop mode by it
	if (run < (1 << 30) && (hidden || settled))
		run++;
	const int hidden_ticks = hidden ? run : 0;
	const int shown_ticks = hidden ? 0 : run;
	if (hidden_ticks >= ENTER_TICKS)
		screen = true;
	else if (shown_ticks >= LEAVE_TICKS)
		screen = false;
	if (settled && rest > 0)		// The wait after a switch starts once it is over
		rest--;
	if (owned && !desktop) {
		// Turned off by the user, or the Space was left or never reached:
		// not again for this program
		owned = false;
		refused = true;
	}
	if (refused && shown_ticks >= LEAVE_TICKS)
		refused = false;
	if (!settled || rest > 0)
		return 0;
	if (enabled && !owned && !refused && !desktop && hidden_ticks >= ENTER_TICKS) {
		owned = true;
		rest = REST_TICKS;
		return 1;
	}
	if (owned && shown_ticks >= LEAVE_TICKS) {
		owned = false;
		rest = REST_TICKS;
		return -1;
	}
	return 0;
}


/*
 *  Which process owns a layer (see seamless_hooks.h)
 */

bool LayerProcesses::Wanted(uint32 layer, int now)
{
	bool wait = false;					// Known already, or too early to ask
	if (known.size() >= MAX_LAYERS)
		known.clear();
	for (size_t i = 0; i < known.size(); i++)
		wait |= known[i].layer == layer;
	bool seen_before = false;
	for (size_t i = 0; i < seen.size(); i++) {
		if (seen[i].first == layer) {
			seen_before = true;
			if (now - seen[i].second < SETTLE_TICKS)
				wait = true;
		}
	}
	if (!seen_before && layer) {
		if (seen.size() >= MAX_LAYERS)
			seen.clear();
		seen.push_back(std::make_pair(layer, now));
		wait = true;
	}
	return !wait && layer;
}

void LayerProcesses::Learn(uint32 layer, uint32 psn_hi, uint32 psn_lo)
{
	const Process p = { layer, psn_hi, psn_lo };
	known.push_back(p);
}

bool LayerProcesses::Find(uint32 layer, uint32 &psn_hi, uint32 &psn_lo) const
{
	for (size_t i = 0; i < known.size(); i++)
		if (known[i].layer == layer) {
			psn_hi = known[i].psn_hi;
			psn_lo = known[i].psn_lo;
			return true;
		}
	return false;
}

bool HoldPiece(int display, bool space, bool program, bool made_in_space)
{
	if (display == 0)
		return space;
	return program || (space && made_in_space);
}

int MenuBarRows(int mbar_height, int &last)
{
	if (mbar_height < 0 || mbar_height > 64)
		mbar_height = 20;
	if (mbar_height == 0)
		return last;
	last = mbar_height;
	return mbar_height;
}

bool BlankMenuBar(bool drawn, bool seen, int mbar_height)
{
	return !drawn && (!seen || mbar_height <= 0);
}


/*
 *  The base mask
 */

void ToCanvas(std::vector<Window> &windows, int origin_x, int origin_y)
{
	if (!origin_x && !origin_y)
		return;
	for (size_t i = 0; i < windows.size(); i++) {
		Window &w = windows[i];
		w.top -= origin_y; w.bottom -= origin_y; w.content_top -= origin_y;
		w.left -= origin_x; w.right -= origin_x;
		OffsetRegion(w.region, -origin_x, -origin_y);
	}
}

void ToCanvas(std::vector<MenuRect> &menus, int origin_x, int origin_y)
{
	if (!origin_x && !origin_y)
		return;
	for (size_t i = 0; i < menus.size(); i++) {
		menus[i].top -= origin_y; menus[i].bottom -= origin_y;
		menus[i].left -= origin_x; menus[i].right -= origin_x;
	}
}

static uint32 fnv(uint32 h, const void *data, size_t n)
{
	const uint8 *p = (const uint8 *)data;
	for (size_t i = 0; i < n; i++)
		h = (h ^ p[i]) * 16777619u;
	return h;
}

uint32 SceneSignature(const std::vector<Window> &windows, const std::vector<MenuRect> &menus,
	int mbar_height, const std::vector<Display> &displays)
{
	uint32 sig = 2166136261u;
	for (size_t i = 0; i < windows.size(); i++) {
		sig = fnv(sig, &windows[i].addr, sizeof(uint32));
		sig = fnv(sig, &windows[i].region[0], windows[i].region.size());
	}
	if (!menus.empty())
		sig = fnv(sig, &menus[0], menus.size() * sizeof(MenuRect));
	sig = fnv(sig, &mbar_height, sizeof(mbar_height));
	if (!displays.empty())
		sig = fnv(sig, &displays[0], displays.size() * sizeof(Display));
	return sig;
}

struct MaskRows { uint8 *base; int width, height; };

static void fill_span(void *ctx, int y, int x0, int x1)
{
	const MaskRows *m = (const MaskRows *)ctx;
	memset(m->base + (size_t)y * m->width + x0, 0xff, x1 - x0);
}

static void fill_rect(const MaskRows &m, int top, int left, int bottom, int right)
{
	if (top < 0) top = 0;
	if (left < 0) left = 0;
	if (bottom > m.height) bottom = m.height;
	if (right > m.width) right = m.width;
	for (int y = top; y < bottom; y++)
		if (left < right)
			memset(m.base + (size_t)y * m.width + left, 0xff, right - left);
}

struct OwnerRows { uint16 *owner; int width; uint16 id; };

static void own_span(void *ctx, int y, int x0, int x1)
{
	const OwnerRows *o = (const OwnerRows *)ctx;
	uint16 *p = o->owner + (size_t)y * o->width + x0;
	for (int n = x1 - x0; n > 0; n--)
		*p++ = o->id;
}

void BuildBaseMask(const MaskScene &s, uint8 *base, uint16 *owner)
{
	const size_t pixels = (size_t)s.width * s.height;
	const std::vector<Window> &windows = *s.windows;
	MaskRows rows = { base, s.width, s.height };
	memset(base, 0, pixels);
	memset(owner, 0, pixels * sizeof(uint16));
	for (size_t i = windows.size(); i-- > 0; ) {		// Back to front, so the front window wins
		OwnerRows own = { owner, s.width, (uint16)(i + 1) };
		RasteriseRegion(&windows[i].region[0], windows[i].region.size(), s.width, s.height, own_span, &own);
	}
	if (!s.per_window)
		for (size_t i = 0; i < windows.size(); i++)
			RasteriseRegion(&windows[i].region[0], windows[i].region.size(), s.width, s.height, fill_span, &rows);
	if (s.show_desktop)
		memset(base, 0xff, pixels);
	if (!s.main)
		fill_rect(rows, 0, 0, s.mbar_height, s.width);
	else										// The menu bar is on the main display
		fill_rect(rows, s.main->y, s.main->x, s.main->y + s.mbar_height, s.main->x + s.main->w);
	for (size_t i = 0; i < s.menus->size(); i++) {	// One pixel of frame, two of shadow
		const MenuRect &m = (*s.menus)[i];
		fill_rect(rows, m.top - 1, m.left - 1, m.bottom + 2, m.right + 2);
	}
}

bool ClipToCanvas(const Rect &r, int width, int height, int &x0, int &y0, int &x1, int &y1)
{
	x0 = r.x < 0 ? 0 : r.x;
	y0 = r.y < 0 ? 0 : r.y;
	x1 = r.x + r.w > width ? width : r.x + r.w;
	y1 = r.y + r.h > height ? height : r.y + r.h;
	return r.w > 0 && r.h > 0 && x1 > x0 && y1 > y0;
}


// Work out the mask again inside one rectangle of a screen 'width' wide:
// 'mask' becomes 'base' plus, during a drag ('fb' and 'ref' given), every
// pixel of the frame 'fb' that differs from the frame 'ref' captured when
// the button went down. Not where a window is now ('own', with
// 'per_window') or was then ('was', may be NULL): there a change is that
// window going away or moving (a pop-up Finder window closes when
// something is dragged out of it), which uncovers the guest desktop, not
// something to show. 'prev' is brought up to date; the bounding box of
// what changed in it is returned.
Rect MaskRect(int width, int rx0, int ry0, int rx1, int ry1, const uint8 *base, uint8 *mask, uint8 *prev,
	const uint8 *fb, int pitch, const uint32 *ref, const uint16 *own, const uint16 *was, bool per_win)
{
	Rect dirty = {0, 0, 0, 0};
	if (rx1 <= rx0 || ry1 <= ry0)
		return dirty;
	const size_t rw = (size_t)(rx1 - rx0);
	int x0 = width, y0 = 0, x1 = -1, y1 = -1;
	for (int y = ry0; y < ry1; y++) {
		const size_t at = (size_t)y * width + rx0;
		uint8 *m = mask + at;
		memcpy(m, base + at, rw);
		if (fb && ref) {
			const uint8 *row = fb + (size_t)y * pitch + (size_t)rx0 * 4;
			const uint32 *r = ref + at;
			if (memcmp(row, r, rw * 4) != 0)
				for (size_t x = 0; x < rw; x++)
					if (!m[x] && !(per_win && own[at + x]) && !(was && was[at + x]) && memcmp(row + x * 4, &r[x], 4) != 0)
						m[x] = 0xff;
		}
		uint8 *b = prev + at;
		if (memcmp(m, b, rw) == 0)
			continue;
		if (y1 < 0) y0 = y;
		y1 = y;
		int l = 0, r = (int)rw - 1;
		while (m[l] == b[l]) l++;
		while (m[r] == b[r]) r--;
		if (rx0 + l < x0) x0 = rx0 + l;
		if (rx0 + r > x1) x1 = rx0 + r;
		memcpy(b, m, rw);
	}
	if (y1 >= 0) {
		dirty.x = x0; dirty.y = y0; dirty.w = x1 - x0 + 1; dirty.h = y1 - y0 + 1;
	}
	return dirty;
}


/*
 *  Host window pieces: where they are and how they are stacked
 */

bool VisiblePart(const Window &gw, const Display &d, int &x, int &y, int &w, int &h)
{
	x = std::max((int)gw.left, d.x);
	y = std::max((int)gw.top, d.y);
	w = std::min((int)gw.right, d.x + d.w) - x;
	h = std::min((int)gw.bottom, d.y + d.h) - y;
	return w > 0 && h > 0;
}

DisplayChange CompareDisplays(const std::vector<Display> &now, const std::vector<Display> &before)
{
	DisplayChange c;
	c.same = now.size() == before.size();
	c.same_guest = c.same;
	for (size_t i = 0; c.same && i < now.size(); i++) {
		c.same_guest = c.same_guest && now[i].x == before[i].x && now[i].y == before[i].y && now[i].w == before[i].w && now[i].h == before[i].h;
		c.same = c.same_guest && now[i].host_x == before[i].host_x && now[i].host_y == before[i].host_y;
	}
	return c;
}

uint32 FrontNormal(const std::vector<Window> &ws)
{
	for (size_t i = 0; i < ws.size(); i++)
		if (!ws[i].floating)
			return ws[i].addr;
	return 0;
}

bool TitlePoint(const std::vector<Window> &ws, const uint16 *owner, uint32 addr, int width, int height, int *px, int *py)
{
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

std::vector<uint32> OrderByRank(const std::vector<uint32> &piece_addr, const std::vector<int> &piece_rank,
	const std::vector<uint32> &arranged)
{
	std::vector<std::pair<int, uint32> > by_rank;
	for (size_t i = 0; i < piece_addr.size(); i++) {
		// Windows not on screen keep their place in what was last arranged
		int r = piece_rank[i];
		if (r < 0) {
			std::vector<uint32>::const_iterator it = std::find(arranged.begin(), arranged.end(), piece_addr[i]);
			r = 100000 + (int)(it - arranged.begin());
		}
		// A window in several pieces counts once, by its front piece
		size_t k = 0;
		while (k < by_rank.size() && by_rank[k].second != piece_addr[i])
			k++;
		if (k < by_rank.size())
			by_rank[k].first = std::min(by_rank[k].first, r);
		else
			by_rank.push_back(std::make_pair(r, piece_addr[i]));
	}
	std::sort(by_rank.begin(), by_rank.end());
	std::vector<uint32> order;
	for (size_t i = 0; i < by_rank.size(); i++)
		order.push_back(by_rank[i].second);
	return order;
}


/*
 *  Host window pieces: the pixels kept
 */

void PieceResize(Piece &p)
{
	std::vector<uint32> old;
	old.swap(p.pix);
	p.pix.assign((size_t)p.w * p.h, 0);
	if (!old.empty() && p.pix_w > 0) {
		const int cw = std::min(p.w, p.pix_w), ch = std::min(p.h, (int)(old.size() / p.pix_w));
		for (int y = 0; y < ch; y++)
			memcpy(&p.pix[(size_t)y * p.w], &old[(size_t)y * p.pix_w], (size_t)cw * 4);
	}
	p.pix_w = p.w;
	p.undo.assign((size_t)p.w * p.h, 0);
	p.undo_tick.assign((size_t)p.w * p.h, 0);
}

struct ShapeCtx { const Piece *p; std::vector<uint8> *in; };

static void shape_span(void *ctx, int y, int x0, int x1)
{
	ShapeCtx *c = (ShapeCtx *)ctx;
	const Piece *p = c->p;
	y -= p->y; x0 -= p->x; x1 -= p->x;
	if (y < 0 || y >= p->h) return;
	if (x0 < 0) x0 = 0;
	if (x1 > p->w) x1 = p->w;
	if (x0 < x1)
		memset(&(*c->in)[(size_t)y * p->w + x0], 1, x1 - x0);
}

int PieceRefreshAll(Piece &p, const FrameView &f, const std::vector<uint8> &region, uint32 tick)
{
	int restored = 0;
	std::vector<uint8> in((size_t)p.w * p.h, 0);
	ShapeCtx ctx = { &p, &in };
	RasteriseRegion(&region[0], region.size(), f.width, f.height, shape_span, &ctx);
	for (int y = 0; y < p.h; y++) {
		const int sy = p.y + y;
		uint32 *d = &p.pix[(size_t)y * p.w];
		const uint8 *m = &in[(size_t)y * p.w];
		for (int x = 0; x < p.w; x++) {
			const int sx = p.x + x;
			if (!m[x]) {
				d[x] = 0;						// Outside the window's shape
				continue;
			}
			const bool on_screen = sx >= 0 && sy >= 0 && sx < f.width && sy < f.height;
			const bool owned = on_screen && f.owner[(size_t)sy * f.width + sx] == p.id;
			// Covered parts keep what was last seen; with nothing seen
			// yet, what is in the frame is the best guess.
			uint32 &ut = p.undo_tick[(size_t)y * p.w + x];
			if (owned || (on_screen && (d[x] >> 24) == 0)) {
				const uint32 v = FramePixel(f.pixels + (size_t)sy * f.pitch + (size_t)sx * 4, f.swap, f.ramp);
				if ((d[x] >> 24) != 0 && d[x] != v && (!ut || tick - ut > UNDO_TICKS)) {
					p.undo[(size_t)y * p.w + x] = d[x];
					ut = tick ? tick : 1;
				}
				d[x] = v;
			} else if ((d[x] >> 24) == 0)
				d[x] = 0xffffffff;
			else if (ut && tick - ut <= UNDO_TICKS) {
				d[x] = p.undo[(size_t)y * p.w + x];	// Covered now: what was drawn here of late was the other window
				restored++;
				ut = 0;
			}
		}
	}
	return restored;
}

bool PieceShape(const Piece &p, uint32 *shape, int pitch, bool grow)
{
	bool changed = false;
	for (int y = 0; y < p.h; y++) {
		const uint32 *d = &p.pix[(size_t)y * p.w];
		uint32 *sp = (uint32 *)((uint8 *)shape + (size_t)y * pitch);
		const uint32 *up = grow && y > 0 ? d - p.w : d, *dn = grow && y < p.h - 1 ? d + p.w : d;
		for (int x = 0; x < p.w; x++) {
			const uint32 any = grow ? d[x] | up[x] | dn[x] | (x > 0 ? d[x - 1] : 0) | (x < p.w - 1 ? d[x + 1] : 0) : d[x];
			const uint32 v = (any >> 24) ? 0xffffffff : 0;
			if (sp[x] != v) {
				sp[x] = v;
				changed = true;
			}
		}
	}
	return changed;
}

bool PieceRefreshRect(Piece &p, const FrameView &f, int rx, int ry, int rw, int rh, uint32 tick, bool draw_all,
	int &out_x0, int &out_y0, int &out_x1, int &out_y1)
{
	// Clip to the piece and the frame. (Locals, not the results' own
	// places: the loop below would read those again after every pixel.)
	int x0 = std::max(std::max(rx, p.x), 0), y0 = std::max(std::max(ry, p.y), 0);
	int x1 = std::min(std::min(rx + rw, p.x + p.w), f.width), y1 = std::min(std::min(ry + rh, p.y + p.h), f.height);
	out_x0 = x0; out_y0 = y0; out_x1 = x1; out_y1 = y1;
	if (x0 >= x1 || y0 >= y1)
		return false;
	// The rectangle is the frame compare's, whole 64-pixel boxes and the
	// box round them all: it takes in pixels of windows next to the one
	// that changed. Only a window with a pixel that differs from what it
	// keeps is drawn again, and of it the part that holds them (in each
	// row that has one, from the window's first pixel there to its last).
	const uint16 id = p.id;
	const bool swap = f.swap;
	const uint8 *ramp = f.ramp;
	bool any = false;
	int cx0 = x1, cx1 = x0, cy0 = y1, cy1 = y0;
	for (int sy = y0; sy < y1; sy++) {
		const uint16 *o = f.owner + (size_t)sy * f.width;
		const uint8 *s = f.pixels + (size_t)sy * f.pitch;
		uint32 *d = &p.pix[(size_t)(sy - p.y) * p.w];
		int rx0 = x1, rx1 = x0;				// This row: from the window's first pixel to its last
		uint32 differ = 0;					// Not 0: a pixel of this row differs (no branch on it per pixel)
		for (int sx = x0; sx < x1; sx++)
			if (o[sx] == id) {
				const size_t k = (size_t)(sy - p.y) * p.w + (sx - p.x);
				if (!p.undo_tick[k] || tick - p.undo_tick[k] > UNDO_TICKS) {
					p.undo[k] = d[sx - p.x];
					p.undo_tick[k] = tick ? tick : 1;
				}
				const uint32 v = FramePixel(s + (size_t)sx * 4, swap, ramp);
				differ |= d[sx - p.x] ^ v;
				d[sx - p.x] = v;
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
		return false;
	if (!draw_all) {
		if (cx1 <= cx0)
			return false;					// Nothing of this window changed
		out_x0 = cx0; out_x1 = cx1; out_y0 = cy0; out_y1 = cy1;
	}
	return true;
}

int PieceStale(const Piece &p, const FrameView &f)
{
	int stale = 0;
	const int x0 = std::max(p.x, 0), y0 = std::max(p.y, 0), x1 = std::min(p.x + p.w, f.width), y1 = std::min(p.y + p.h, f.height);
	for (int sy = y0; sy < y1; sy++)
		for (int sx = x0; sx < x1; sx++)
			if (f.owner[(size_t)sy * f.width + sx] == p.id)
				stale += p.pix[(size_t)(sy - p.y) * p.w + (sx - p.x)] != FramePixel(f.pixels + (size_t)sy * f.pitch + (size_t)sx * 4, f.swap, f.ramp);
	return stale;
}

}
