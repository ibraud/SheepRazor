/*
 *  seamless.cpp - Seamless window mode: guest window tracking and screen mask
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  The guest's Window Manager keeps every window of every application in a
 *  tree of "layers". This file reads that tree straight out of guest memory
 *  and turns it into a per-pixel mask saying which parts of the guest screen
 *  belong to a window, the menu bar or an open menu. Everything else is the
 *  guest desktop, which seamless mode does not show.
 *
 *  Offsets were verified on Mac OS 9.0.4; see PLAN.md and tools/guestwin.
 */

#ifdef SEAMLESS_NO_GUEST		// Unit tests build the pure helpers on their own
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/time.h>
#endif
#include <stdint.h>
typedef uint8_t uint8; typedef int16_t int16; typedef uint16_t uint16;
typedef uint32_t uint32; typedef uint64_t uint64;
#else
#include "sysdeps.h"
#include "cpu_emulation.h"
#endif
#include "seamless.h"

#include <math.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>
#if !defined(_WIN32)
#include <sys/time.h>
#endif

#ifndef SEAMLESS_NO_GUEST
#include "main.h"
#include "emul_op.h"
#include "thunks.h"
#include "xlowmem.h"
#endif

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


#ifndef SEAMLESS_NO_GUEST

/*
 *  Guest memory access, bounds checked
 *
 *  Only low memory and RAM are mapped. A stray pointer read would crash the
 *  emulator, so every address taken from the guest is checked first.
 */

static inline bool mapped(uint32 addr, uint32 len)
{
	const uint64 end = (uint64)addr + len;
	if (end <= 0x3000)
		return true;
	return addr >= RAMBase && end <= (uint64)RAMBase + RAMSize;
}

struct Reader {
	bool ok;
	Reader() : ok(true) {}
	uint8 u8(uint32 a)   { if (!mapped(a, 1)) { ok = false; return 0; } return ReadMacInt8(a); }
	uint16 u16(uint32 a) { if (!mapped(a, 2)) { ok = false; return 0; } return ReadMacInt16(a); }
	uint32 u32(uint32 a) { if (!mapped(a, 4)) { ok = false; return 0; } return ReadMacInt32(a); }
	uint32 ptr(uint32 a) { return u32(a) & 0x7fffffff; }	// Pointers may carry a flag in the top bit
};

// Low memory
const uint32 LM_MBState    = 0x0172;	// Bit 7 set = mouse button up
const uint32 LM_LayerPtr   = 0x0A90;	// Always points at some layer
const uint32 LM_MBSaveLoc  = 0x0B5C;	// Handle to the open-menu save area
const uint32 LM_MBarHeight = 0x0BAA;

// Window and layer records
const uint32 WR_LayerMark  = 0x4A;		// int16 0xDEAD in a layer
const uint32 WR_Visible    = 0x6E;
const uint32 WR_Hilited    = 0x6F;
const uint32 WR_StrucRgn   = 0x72;
const uint32 WR_ContRgn    = 0x76;
const uint32 WR_Parent     = 0x82;		// Layers only
const uint32 WR_Title      = 0x86;		// Windows only
const uint32 WR_Next       = 0x90;
const uint32 WR_FirstChild = 0x94;		// Layers only

const int MAX_NODES = 512;
const int MAX_DEPTH = 8;
const uint32 MAX_REGION = 16384;

static bool read_region(Reader &r, uint32 handle, std::vector<uint8> &out)
{
	out.clear();
	if (!handle)
		return true;
	const uint32 p = r.ptr(handle);
	if (!r.ok || !p)
		return r.ok;
	const uint32 size = r.u16(p);
	if (!r.ok || size < 10 || size > MAX_REGION || !mapped(p, size))
		return false;
	out.resize(size);
	for (uint32 i = 0; i < size; i++)
		out[i] = ReadMacInt8(p + i);
	return true;
}

static bool walk(Reader &r, uint32 rec, uint32 app_layer, int depth, int &budget, std::vector<Window> &out, bool floating = false)
{
	bool first = true;
	while (rec) {
		// The first layer under the root holds the floating system windows
		const bool floats = floating || (depth == 1 && first);
		first = false;
		if (--budget < 0 || depth > MAX_DEPTH)
			return false;
		const bool layer = r.u16(rec + WR_LayerMark) == 0xDEAD;
		const bool visible = r.u8(rec + WR_Visible) != 0;
		if (!r.ok)
			return false;
		if (layer) {
			// Depth 0 is the root, depth 1 groups layers, depth 2 is an application
			if (visible && !walk(r, r.ptr(rec + WR_FirstChild), depth >= 1 ? rec : 0, depth + 1, budget, out, floats))
				return false;
		} else if (visible) {
			Window w;
			w.addr = rec;
			w.app_layer = app_layer;
			w.hilited = r.u8(rec + WR_Hilited) != 0;
			w.floating = floats;
			// A window whose region cannot be read is left out; it must not
			// stop the other windows from being tracked.
			Reader rr;
			if (!read_region(rr, r.ptr(rec + WR_StrucRgn), w.region) || !rr.ok)
				w.region.clear();
			if (!r.ok)
				return false;
			if (w.region.size() >= 10) {
				w.top = be16(&w.region[2]); w.left = be16(&w.region[4]);
				w.bottom = be16(&w.region[6]); w.right = be16(&w.region[8]);
				if (w.bottom > w.top && w.right > w.left) {
					// Top of the content region; bounds only, so read just those
					w.content_top = w.top;
					Reader cr;
					const uint32 ch = cr.ptr(rec + WR_ContRgn);
					const uint32 cp = ch ? cr.ptr(ch) : 0;
					if (cp) {
						const int16 ct = (int16)cr.u16(cp + 2);
						if (cr.ok && ct >= w.top && ct <= w.bottom)
							w.content_top = ct;
					}
					const uint32 th = r.ptr(rec + WR_Title);
					const uint32 tp = th ? r.ptr(th) : 0;
					if (tp) {
						const uint8 n = r.u8(tp);
						if (mapped(tp, 1 + n))
							for (uint8 i = 0; i < n; i++)
								w.title.push_back((char)ReadMacInt8(tp + 1 + i));
					}
					out.push_back(w);
				}
			}
		}
		rec = r.ptr(rec + WR_Next);
		if (!r.ok)
			return false;
	}
	return true;
}

bool ReadWindows(std::vector<Window> &out)
{
	Reader r;
	uint32 rec = r.ptr(LM_LayerPtr);
	if (!r.ok || !rec || r.u16(rec + WR_LayerMark) != 0xDEAD || !r.ok)
		return false;
	for (int i = 0; ; i++) {				// Climb to the root layer
		const uint32 parent = r.ptr(rec + WR_Parent);
		if (!r.ok || i > MAX_DEPTH)
			return false;
		if (!parent)
			break;
		if (r.u16(parent + WR_LayerMark) != 0xDEAD || !r.ok)
			return false;
		rec = parent;
	}
	std::vector<Window> wins;
	int budget = MAX_NODES;
	if (!walk(r, rec, 0, 0, budget, wins))
		return false;
	out.swap(wins);
	return true;
}

/*
 *  Guest hook: the event filter
 */

const uint32 LM_JGNEFilter = 0x029A;

static uint32 hook_stub = 0;			// Guest address of our filter
static uint32 wne_stub = 0;				// Guest address of our WaitNextEvent routine
static uint32 err_stub = 0;				// Guest address of our SysError routine
const uint32 LM_ToolTable = 0x0E00;		// Toolbox trap table
static bool hook_installed = false;
static int hook_age = 1000000;			// Ticks since the filter last ran
static int hook_wait = 0;				// Ticks windows have been on screen
static int hook_since_reset = 0;		// Ticks the window tree has been readable since the guest started (and _OSDispatch was in)
static int os_dispatch_seen = 0;		// Whether _OSDispatch was implemented at the last look: 0 not yet looked, 1 no, 2 yes

// Has the Process Manager put in _OSDispatch (A88F)? The filter calls it
// (GetCurrentProcess, SetFrontProcess). Before the Process Manager starts,
// A88F's entry in the trap table is _Unimplemented's (A89F), and a call
// ends the boot with SysError 12, "unimplemented trap". The test is the one
// Apple documents for a trap's presence.
static bool os_dispatch_ready(void)
{
	return ReadMacInt32(LM_ToolTable + 4 * (0xA88F & 0x3ff)) != ReadMacInt32(LM_ToolTable + 4 * (0xA89F & 0x3ff));
}

static uint32 req_window = 0;			// Pending select request
static uint32 req_layer = 0;
static int req_ttl = 0;

// Process serial numbers of the applications seen so far, by layer
struct LayerProcess { uint32 layer, psn_hi, psn_lo; int learned; };
static int hook_ticks = 0;				// Ticks counted while the window tree is readable
static std::vector<LayerProcess> layer_processes;
static std::vector<std::pair<uint32, int> > layer_seen;	// Layer, tick first seen
static bool req_fronted = false;		// The owning application has been asked to come forward

// Window mode installs only the WaitNextEvent routine (WindowModeTick)
static bool window_mode = false;		// WindowModeTick runs: this is not seamless mode
static bool wm_installed = false;
static int wm_wait = 0;					// As hook_wait and hook_since_reset
static int wm_since_reset = 0;

static uint32 reset_count = 0;
uint32 ResetCount(void) { return reset_count; }

void GuestReset(void)
{
	reset_count++;
	wm_installed = false;
	wm_wait = 0;
	wm_since_reset = 0;
	hook_installed = false;
	hook_age = 1000000;
	hook_wait = 0;
	hook_since_reset = 0;
	os_dispatch_seen = 0;
	req_window = 0;
	DebugLog("guest reset");
	layer_processes.clear();
	layer_seen.clear();
}

// Put our routine ahead of WaitNextEvent (see GuestWaitNextEvent)
static void install_wne_routine(void)
{
	static const uint8 wne_template[] = {
		M68K_EMUL_OP_SEAMLESS_WNE >> 8, M68K_EMUL_OP_SEAMLESS_WNE & 0xff,
		0x2f, 0x39, 0, 0, 0, 0,		// move.l	(old_trap).l,-(sp)
		0x4e, 0x75,					// rts
		0, 0, 0, 0					// old_trap
	};
	const uint32 wne_trap = LM_ToolTable + 4 * (0xA860 & 0x3ff);
	if (wne_stub == 0) {
		wne_stub = SheepMem::ReserveProc(sizeof(wne_template));
		Host2Mac_memcpy(wne_stub, wne_template, sizeof(wne_template));
		WriteMacInt32(wne_stub + 4, wne_stub + 10);
	}
	if (ReadMacInt32(wne_trap) != wne_stub) {
		WriteMacInt32(wne_stub + 10, ReadMacInt32(wne_trap));
		WriteMacInt32(wne_trap, wne_stub);
	}
}

// Called once per tick while the window tree is readable
static void hook_tick(void)
{
	if (hook_age < 1000000)
		hook_age++;
	hook_ticks++;
	if (req_window && --req_ttl <= 0)
		req_window = 0;
	if (hook_installed)
		return;
	// Let the guest finish starting up: extensions that load during
	// startup replace the same vectors, and installing among them was seen
	// to crash the guest. Wait until windows have been on screen for ten
	// seconds (the Finder is up), or two minutes at most. Both are counted
	// here: the guest's own tick count survives a restart for a while, and
	// went by it, the hooks would go in at the very start of the next boot.
	hook_since_reset++;
	// Nor before the Process Manager is up (see os_dispatch_ready). A boot
	// from a disk that was not shut down cleanly checks the disk first, and
	// that check's window stays up long enough for the wait below: the
	// hooks went in, and the filter's first GetCurrentProcess ended the boot.
	// Both waits start again once it is up: a long check runs past the
	// two minutes, and the hooks would go in while the Process Manager is
	// still starting, before the Finder.
	const uint32 a88f = ReadMacInt32(LM_ToolTable + 4 * (0xA88F & 0x3ff));
	const uint32 a89f = ReadMacInt32(LM_ToolTable + 4 * (0xA89F & 0x3ff));
	if (!os_dispatch_ready()) {
		if (os_dispatch_seen != 1 && !Windows().empty()) {
			DebugLog("guest hooks held back: windows up, but _OSDispatch is not in yet (A88F %08x, A89F %08x), guest Ticks %u",
				a88f, a89f, (unsigned)ReadMacInt32(0x16a));
			os_dispatch_seen = 1;
		}
		hook_wait = 0;
		hook_since_reset = 0;
		return;
	}
	if (os_dispatch_seen == 1)
		DebugLog("_OSDispatch is in (A88F %08x), guest Ticks %u", a88f, (unsigned)ReadMacInt32(0x16a));
	os_dispatch_seen = 2;
	if (Windows().empty())
		hook_wait = 0;
	else
		hook_wait++;
	if (hook_wait < 600 && hook_since_reset < 7200)
		return;
	DebugLog("installing guest hooks: windows up %d ticks, tree readable %d ticks, guest Ticks %u, A88F %08x, A89F %08x",
		hook_wait, hook_since_reset, (unsigned)ReadMacInt32(0x16a), a88f, a89f);
	const uint32 old = ReadMacInt32(LM_JGNEFilter);
	if (old == 0)
		return;							// Nothing to chain to; leave it alone
	if (hook_stub == 0) {
		// Our filter: tell the host, then go on to the filter that was there
		static const uint8 stub_template[] = {
			M68K_EMUL_OP_SEAMLESS_GNE >> 8, M68K_EMUL_OP_SEAMLESS_GNE & 0xff,
			0x2f, 0x39, 0, 0, 0, 0,		// move.l	(old_filter).l,-(sp)
			0x4e, 0x75,					// rts
			0, 0, 0, 0					// old_filter
		};
		hook_stub = SheepMem::ReserveProc(sizeof(stub_template));
		Host2Mac_memcpy(hook_stub, stub_template, sizeof(stub_template));
		WriteMacInt32(hook_stub + 4, hook_stub + 10);
	}
	if (old == hook_stub)
		return;
	WriteMacInt32(hook_stub + 10, old);
	WriteMacInt32(LM_JGNEFilter, hook_stub);
	// And a routine ahead of WaitNextEvent (see GuestWaitNextEvent)
	install_wne_routine();
	// And one ahead of SysError, to record what the guest reports
	static const uint8 err_template[] = {
		M68K_EMUL_OP_SEAMLESS_ERR >> 8, M68K_EMUL_OP_SEAMLESS_ERR & 0xff,
		0x2f, 0x39, 0, 0, 0, 0,		// move.l	(old_trap).l,-(sp)
		0x4e, 0x75,					// rts
		0, 0, 0, 0					// old_trap
	};
	const uint32 err_trap = LM_ToolTable + 4 * (0xA9C9 & 0x3ff);
	if (err_stub == 0) {
		err_stub = SheepMem::ReserveProc(sizeof(err_template));
		Host2Mac_memcpy(err_stub, err_template, sizeof(err_template));
		WriteMacInt32(err_stub + 4, err_stub + 10);
	}
	if (ReadMacInt32(err_trap) != err_stub) {
		WriteMacInt32(err_stub + 10, ReadMacInt32(err_trap));
		WriteMacInt32(err_trap, err_stub);
	}
	hook_installed = true;
}

static std::string cur_app_name(void);

// The guest called SysError: record it
void GuestSysError(const M68kRegisters *regs)
{
	DebugLog("GUEST SysError %d in '%s', Ticks %u", (int)(int16)regs->d[0], cur_app_name().c_str(), (unsigned)ReadMacInt32(0x16a));
	DebugLog("  d0-7 %08x %08x %08x %08x %08x %08x %08x %08x", regs->d[0], regs->d[1], regs->d[2], regs->d[3], regs->d[4], regs->d[5], regs->d[6], regs->d[7]);
	DebugLog("  a0-7 %08x %08x %08x %08x %08x %08x %08x %08x", regs->a[0], regs->a[1], regs->a[2], regs->a[3], regs->a[4], regs->a[5], regs->a[6], regs->a[7]);
	char line[400]; int n = 0;
	for (int i = 0; i < 24; i++)
		n += snprintf(line + n, sizeof(line) - n, " %08x", (unsigned)ReadMacInt32(regs->a[7] + 4 * i));
	DebugLog("  stack%s", line);
}

bool GuestHookAlive(void)
{
	return hook_installed && hook_age < 120;
}

bool RequestSelect(uint32 window, uint32 app_layer)
{
	if (!GuestHookAlive() || !window || !app_layer)
		return false;
	req_window = window;
	req_layer = app_layer;
	req_fronted = false;
	req_ttl = 180;
	DebugLog("RequestSelect window %08x layer %08x", window, app_layer);
	return true;
}


static uint32 guest_scratch(void)
{
	static uint32 scratch = 0;
	if (scratch == 0)
		scratch = SheepMem::ReserveProc(8);		// Permanent, unlike SheepMem::Reserve()
	return scratch;
}

// "regs" are the 68k registers the filter was called with. Calls into the
// guest are made with those, changed only where an argument goes: A5 in
// particular must be the application's (QuickDraw finds its globals through
// it), and calling with zeroed registers, as was done at first, made
// SelectWindow draw through whatever address 0 pointed to.
static std::string cur_app_name(void)
{
	char name[32];
	int n = ReadMacInt8(0x910);
	if (n > 31) n = 31;
	for (int i = 0; i < n; i++) name[i] = (char)ReadMacInt8(0x911 + i);
	name[n] = 0;
	return name;
}

// A call to the guest's Display Manager, asked for from the host and made
// here, where an application is fetching an event (trial).
//   op 1: move the display to x,y   2: disable it   3: enable it   4: make it the main display
static volatile int dm_op = 0;
static int dm_refnum = 0, dm_x = 0, dm_y = 0;
static int dm_result = 0;

void RequestDisplayCall(int op, int refnum, int x, int y)
{
	dm_refnum = refnum;
	dm_x = x;
	dm_y = y;
	dm_result = 1;			// Pending
	dm_op = op;
}

int DisplayCallResult(void)
{
	return dm_result;
}

static void display_call(const M68kRegisters *regs)
{
	const int op = dm_op;
	dm_op = 0;

	if (op == 7) {
		// DMNewDisplay for the driver dm_refnum, with mode dm_x (trial)
		static const uint8 newdisp_template[] = {
			0x55, 0x8f,					// subq.l	#2,sp
			0x2f, 0x0b,					// move.l	a3,-(sp)		where the device goes
			0x3f, 0x01,					// move.w	d1,-(sp)		driver
			0x2f, 0x02,					// move.l	d2,-(sp)		mode
			0x42, 0xa7,					// clr.l	-(sp)			reserved
			0x42, 0xa7,					// clr.l	-(sp)			display ID: a new one
			0x42, 0xa7,					// clr.l	-(sp)			no component
			0x42, 0xa7,					// clr.l	-(sp)			no display state
			0x30, 0x3c, 0x0d, 0x23,		// move.w	#$0d23,d0		DMNewDisplay
			0xab, 0xeb,					// _DisplayDispatch
			0x30, 0x1f,					// move.w	(sp)+,d0
			M68K_RTS >> 8, M68K_RTS & 0xff
		};
		BUILD_SHEEPSHAVER_PROCEDURE(newdisp);
		M68kRegisters r = *regs;
		const uint32 scratch = guest_scratch();
		WriteMacInt32(scratch, 0);
		r.a[3] = scratch;
		r.d[1] = (uint32)dm_refnum;
		r.d[2] = (uint32)dm_x;
		Execute68k(newdisp, &r);
		dm_result = (int16)r.d[0] <= 0 ? (int16)r.d[0] : -32768;
		DebugLog("display call: new display for driver %d, mode %d: result %d, device %08x", dm_refnum, dm_x, (int)(int16)r.d[0], (unsigned)ReadMacInt32(scratch));
		return;
	}

	// The device with this driver
	uint32 gd = ReadMacInt32(0x8a8);		// DeviceList
	for (int n = 0; gd && n < 16; n++) {
		const uint32 p = ReadMacInt32(gd);
		if ((int16)ReadMacInt16(p) == dm_refnum)
			break;
		gd = ReadMacInt32(p + 30);			// gdNextGD
	}
	if (!gd) {
		dm_result = -1;
		DebugLog("display call %d: no device with driver %d", op, dm_refnum);
		return;
	}

	static const uint8 move_template[] = {
		0x55, 0x8f,					// subq.l	#2,sp
		0x2f, 0x0a,					// move.l	a2,-(sp)		device
		0x3f, 0x01,					// move.w	d1,-(sp)		x
		0x3f, 0x02,					// move.w	d2,-(sp)		y
		0x42, 0xa7,					// clr.l	-(sp)			no display state: at once
		0x30, 0x3c, 0x06, 0x09,		// move.w	#$0609,d0		DMMoveDisplay
		0xab, 0xeb,					// _DisplayDispatch
		0x30, 0x1f,					// move.w	(sp)+,d0
		M68K_RTS >> 8, M68K_RTS & 0xff
	};
	static const uint8 two_template[] = {
		0x55, 0x8f,					// subq.l	#2,sp
		0x2f, 0x0a,					// move.l	a2,-(sp)		device
		0x42, 0xa7,					// clr.l	-(sp)			no display state
		0x30, 0x03,					// move.w	d3,d0			selector
		0xab, 0xeb,					// _DisplayDispatch
		0x30, 0x1f,					// move.w	(sp)+,d0
		M68K_RTS >> 8, M68K_RTS & 0xff
	};
	static const uint8 depth_template[] = {
		0x55, 0x8f,					// subq.l	#2,sp
		0x2f, 0x0a,					// move.l	a2,-(sp)		device
		0x2f, 0x02,					// move.l	d2,-(sp)		resolution
		0x2f, 0x0b,					// move.l	a3,-(sp)		pointer to the depth mode
		0x42, 0xa7,					// clr.l	-(sp)			reserved
		0x42, 0xa7,					// clr.l	-(sp)			no display state
		0x30, 0x3c, 0x0a, 0x11,		// move.w	#$0a11,d0		DMSetDisplayMode
		0xab, 0xeb,					// _DisplayDispatch
		0x30, 0x1f,					// move.w	(sp)+,d0
		M68K_RTS >> 8, M68K_RTS & 0xff
	};
	// A display the guest has no saved place for starts to the right of
	// the main one, top edges level, and a move made here is not saved by
	// itself. Saved, the next start puts the display where it was moved to
	// at once, instead of only once these calls can be made (tens of
	// seconds after start; see hook_tick).
	static const uint8 save_template[] = {
		0x55, 0x8f,					// subq.l	#2,sp
		0x42, 0xa7,					// clr.l	-(sp)			reserved1
		0x42, 0xa7,					// clr.l	-(sp)			saveFlags
		0x42, 0xa7,					// clr.l	-(sp)			reserved2
		0x30, 0x3c, 0x06, 0x32,		// move.w	#$0632,d0		DMSaveScreenPrefs
		0xab, 0xeb,					// _DisplayDispatch
		0x30, 0x1f,					// move.w	(sp)+,d0
		M68K_RTS >> 8, M68K_RTS & 0xff
	};
	BUILD_SHEEPSHAVER_PROCEDURE(depth);
	BUILD_SHEEPSHAVER_PROCEDURE(move);
	BUILD_SHEEPSHAVER_PROCEDURE(two);
	BUILD_SHEEPSHAVER_PROCEDURE(save);
	if (op == 5) {
		// The current resolution at depth mode dm_x (0x80 is 1 bit ... 0x85 is 32)
		M68kRegisters r = *regs;
		const uint32 scratch = guest_scratch();
		WriteMacInt32(scratch, (uint32)dm_x);
		r.a[2] = gd;
		r.a[3] = scratch;
		r.d[2] = (uint32)dm_y;
		Execute68k(depth, &r);
		dm_result = (int16)r.d[0] <= 0 ? (int16)r.d[0] : -32768;
		DebugLog("display call: depth mode %02x on driver %d: result %d", dm_x, dm_refnum, (int)(int16)r.d[0]);
		return;
	}
	M68kRegisters r = *regs;
	r.a[2] = gd;
	r.d[1] = (uint32)dm_x;
	r.d[2] = (uint32)dm_y;
	r.d[3] = op == 2 ? 0x040a : op == 3 ? 0x040b : op == 6 ? 0x040c : 0x0410;	// DMDisableDisplay, DMEnableDisplay, DMRemoveDisplay, DMSetMainDisplay
	Execute68k(op == 1 ? move : two, &r);
	dm_result = (int16)r.d[0] <= 0 ? (int16)r.d[0] : -32768;
	DebugLog("display call %d on driver %d (%d,%d) in '%s': result %d", op, dm_refnum, dm_x, dm_y, cur_app_name().c_str(), (int)(int16)r.d[0]);
	if (op == 1 && dm_result == 0) {
		M68kRegisters s = *regs;
		Execute68k(save, &s);
		DebugLog("display arrangement saved: result %d", (int)(int16)s.d[0]);
	}
}

void GuestEventFilter(const M68kRegisters *regs)
{
	hook_age = 0;
	if (dm_op)
		display_call(regs);
	if (!os_dispatch_ready())
		return;							// The calls below need the Process Manager
	const uint32 cur_layer = ReadMacInt32(LM_LayerPtr) & 0x7fffffff;
	const uint32 psn = guest_scratch();

	// Learn which process owns the current layer: once per layer, and not
	// until the layer has been seen for two seconds, to stay clear of an
	// application that is still starting up.
	bool known = false;
	if (layer_processes.size() >= 64)
		layer_processes.clear();
	for (size_t i = 0; i < layer_processes.size(); i++)
		known |= layer_processes[i].layer == cur_layer;
	bool seen = false;
	for (size_t i = 0; i < layer_seen.size(); i++) {
		if (layer_seen[i].first == cur_layer) {
			seen = true;
			if (hook_ticks - layer_seen[i].second < 120)
				known = true;			// Too early
		}
	}
	if (!seen && cur_layer) {
		if (layer_seen.size() >= 64)
			layer_seen.clear();
		layer_seen.push_back(std::make_pair(cur_layer, hook_ticks));
		known = true;
	}
	if (!known && cur_layer) {
		static const uint8 getpsn_template[] = {
			0x55, 0x8f,					// subq.l	#2,sp
			0x2f, 0x0a,					// move.l	a2,-(sp)		process serial number
			0x3f, 0x3c, 0x00, 0x37,		// move.w	#$37,-(sp)		GetCurrentProcess
			0xa8, 0x8f,					// _OSDispatch
			0x30, 0x1f,					// move.w	(sp)+,d0
			M68K_RTS >> 8, M68K_RTS & 0xff
		};
		BUILD_SHEEPSHAVER_PROCEDURE(getpsn);
		M68kRegisters r = *regs;
		r.a[2] = psn;
		Execute68k(getpsn, &r);
		DebugLog("guest call GetCurrentProcess in '%s' (layer %08x): result %d (code at %08x, serial number at %08x)",
			cur_app_name().c_str(), (unsigned)cur_layer, (int)(int16)r.d[0], (unsigned)getpsn, (unsigned)psn);
		if ((int16)r.d[0] == 0) {
			const LayerProcess lp = { cur_layer, ReadMacInt32(psn), ReadMacInt32(psn + 4), hook_ticks };
			layer_processes.push_back(lp);
		}
	}

	if (!req_window)
		return;
	// The window must still be there
	bool found = false;
	const std::vector<Window> &ws = Windows();
	for (size_t i = 0; i < ws.size(); i++)
		found |= ws[i].addr == req_window;
	if (!found) {
		req_window = 0;
		return;
	}

	if (cur_layer != req_layer) {
		// Some other application is fetching an event. Ask the owner to
		// come forward; the window is selected once the owner runs.
		if (req_fronted)
			return;
		for (size_t i = 0; i < layer_processes.size(); i++) {
			if (layer_processes[i].layer != req_layer)
				continue;
			static const uint8 front_template[] = {
				0x55, 0x8f,					// subq.l	#2,sp
				0x2f, 0x0a,					// move.l	a2,-(sp)
				0x3f, 0x3c, 0x00, 0x3b,		// move.w	#$3b,-(sp)		SetFrontProcess
				0xa8, 0x8f,					// _OSDispatch
				0x30, 0x1f,					// move.w	(sp)+,d0
				M68K_RTS >> 8, M68K_RTS & 0xff
			};
			BUILD_SHEEPSHAVER_PROCEDURE(front);
			WriteMacInt32(psn, layer_processes[i].psn_hi);
			WriteMacInt32(psn + 4, layer_processes[i].psn_lo);
			M68kRegisters r = *regs;
			r.a[2] = psn;
			Execute68k(front, &r);
			DebugLog("guest call SetFrontProcess from '%s': result %d", cur_app_name().c_str(), (int)(int16)r.d[0]);
			req_fronted = true;
		}
		return;
	}

	// In the owner's context: bring the application and the window forward
	const uint32 w = req_window;
	req_window = 0;
	static const uint8 select_template[] = {
		0x55, 0x8f,					// subq.l	#2,sp
		0x2f, 0x0a,					// move.l	a2,-(sp)		process serial number
		0x3f, 0x3c, 0x00, 0x37,		// move.w	#$37,-(sp)		GetCurrentProcess
		0xa8, 0x8f,					// _OSDispatch
		0x30, 0x1f,					// move.w	(sp)+,d0
		0x66, 0x0c,					// bne.s	select
		0x55, 0x8f,					// subq.l	#2,sp
		0x2f, 0x0a,					// move.l	a2,-(sp)
		0x3f, 0x3c, 0x00, 0x3b,		// move.w	#$3b,-(sp)		SetFrontProcess
		0xa8, 0x8f,					// _OSDispatch
		0x30, 0x1f,					// move.w	(sp)+,d0
		0x2f, 0x0b,					// select: move.l a3,-(sp)	window
		0xa9, 0x1f,					// _SelectWindow
		M68K_RTS >> 8, M68K_RTS & 0xff
	};
	BUILD_SHEEPSHAVER_PROCEDURE(select);
	M68kRegisters r = *regs;
	r.a[2] = psn;
	r.a[3] = w;
	DebugLog("guest call SelectWindow(%08x) in '%s', A5 %08x", (unsigned)w, cur_app_name().c_str(), (unsigned)r.a[5]);
	Execute68k(select, &r);
}

/*
 *  An application is about to call WaitNextEvent. sp points at the return
 *  address; above it are the mouse region, the sleep time, the event
 *  record and the event mask.
 *
 *  Some applications draw their own pointer (Kid Pix's stamp) on null
 *  events and ask to sleep for a long time without giving a mouse region.
 *  Under emulation nothing wakes them when the pointer moves, so the
 *  pointer they draw trails far behind the host's. Keep the front
 *  application's sleep short, and shorter still while the pointer moves.
 *
 *  Window mode has no seamless refresh to put the hooks in, and there the
 *  stamp moved only a few times a second. Window mode installs this
 *  routine alone (WindowModeTick) and cuts the front application's sleep,
 *  to one tick, only while the pointer moves: with the pointer still or
 *  outside the window, applications sleep as they ask and the guest idles
 *  as before. The first move after a rest still waits out the sleep in
 *  progress.
 */

const uint32 LM_Ticks = 0x016A;
const uint32 LM_MTemp = 0x0828;			// Mouse location

static uint32 wm_last_pos = 0;
static uint32 wm_last_move = 0;			// Guest Ticks at the pointer's last move
static bool wm_moved = false;

// The front application's layer: that of the frontmost window other than
// the floating system windows, or 0. The tree is read at most once a tick.
static uint32 wm_front_layer(void)
{
	static uint32 at = 0, layer = 0;
	static bool valid = false;
	const uint32 now = ReadMacInt32(LM_Ticks);
	if (!valid || now != at) {
		std::vector<Window> ws;
		layer = 0;
		if (ReadWindows(ws))
			for (size_t i = 0; i < ws.size() && !layer; i++)
				if (!ws[i].floating)
					layer = ws[i].app_layer;
		at = now;
		valid = true;
	}
	return layer;
}

static void window_mode_wait(uint32 sp)
{
	const uint32 asked = ReadMacInt32(sp + 8);
	if (asked <= 1 || !wm_moved || ReadMacInt32(LM_Ticks) - wm_last_move >= 15)
		return;
	const uint32 cur_layer = ReadMacInt32(LM_LayerPtr) & 0x7fffffff;
	if (!cur_layer || cur_layer != wm_front_layer())
		return;
	WriteMacInt32(sp + 8, 1);
	static uint32 logged_layer = 0, logged_sleep = 0;
	if (cur_layer != logged_layer || asked != logged_sleep) {
		logged_layer = cur_layer;
		logged_sleep = asked;
		DebugLog("window mode: '%s' asks WaitNextEvent to sleep %u ticks, mouse region %08x: one tick while the pointer moves",
			cur_app_name().c_str(), (unsigned)asked, (unsigned)ReadMacInt32(sp + 4));
	}
}

void WindowModeTick(void)
{
	window_mode = true;
	const uint32 pos = ReadMacInt32(LM_MTemp);
	if (pos != wm_last_pos) {
		wm_last_pos = pos;
		wm_last_move = ReadMacInt32(LM_Ticks);
		wm_moved = true;
	}
	if (wm_installed)
		return;
	// When, as in hook_tick
	std::vector<Window> ws;
	if (!ReadWindows(ws))
		return;
	wm_since_reset++;
	if (ws.empty())
		wm_wait = 0;
	else
		wm_wait++;
	if (wm_wait < 600 && wm_since_reset < 7200)
		return;
	DebugLog("window mode: installing the WaitNextEvent routine: windows up %d ticks, tree readable %d ticks, guest Ticks %u",
		wm_wait, wm_since_reset, (unsigned)ReadMacInt32(LM_Ticks));
	install_wne_routine();
	wm_installed = true;
}

void GuestWaitNextEvent(uint32 sp)
{
	if (window_mode) {
		window_mode_wait(sp);
		return;
	}
	static uint32 last_pos = 0;
	static int last_move = -1000;
	const uint32 pos = ReadMacInt32(0x828);			// Mouse location
	if (pos != last_pos) {
		last_pos = pos;
		last_move = hook_ticks;
	}

	// Only the front application
	const uint32 cur_layer = ReadMacInt32(LM_LayerPtr) & 0x7fffffff;
	const std::vector<Window> &ws = Windows();
	uint32 front_layer = 0;
	for (size_t i = 0; i < ws.size() && !front_layer; i++)
		if (!ws[i].floating)
			front_layer = ws[i].app_layer;
	if (!cur_layer || cur_layer != front_layer)
		return;

	const uint32 limit = (hook_ticks - last_move < 15) ? 1 : 3;	// Ticks
	if (ReadMacInt32(sp + 8) > limit)
		WriteMacInt32(sp + 8, limit);
}

bool GuestButtonDown(void)
{
	return (ReadMacInt8(LM_MBState) & 0x80) == 0;
}


/*
 *  Open menus
 *
 *  The menu save area starts with the offset of the innermost open menu's
 *  entry, or 0 if no menu is open. Entries are 28 bytes, the first one at
 *  offset 28, and each begins with the menu's rectangle.
 */

struct MenuRect { int16 top, left, bottom, right; };

static void read_menus(std::vector<MenuRect> &out)
{
	out.clear();
	Reader r;
	const uint32 h = r.ptr(LM_MBSaveLoc);
	const uint32 p = h ? r.ptr(h) : 0;
	if (!r.ok || !p)
		return;
	const uint32 last = r.u16(p);
	if (!r.ok || last < 28 || last > 28 * 16 || last % 28)
		return;
	for (uint32 off = 28; off <= last; off += 28) {
		MenuRect m;
		m.top = (int16)r.u16(p + off);
		m.left = (int16)r.u16(p + off + 2);
		m.bottom = (int16)r.u16(p + off + 4);
		m.right = (int16)r.u16(p + off + 6);
		if (!r.ok)
			break;
		if (m.bottom > m.top && m.right > m.left)
			out.push_back(m);
	}
}


/*
 *  Mask
 */

static std::vector<uint8> base_mask;		// Windows, menu bar and menus
static std::vector<uint16> owner_map;		// Which window shows at each pixel
static bool per_window = false;
static volatile bool show_desktop = false;
static bool show_desktop_applied = false;
static uint32 generation = 0;
static std::vector<uint8> final_mask;		// base_mask plus drawing seen during a drag
static std::vector<uint8> prev_mask;
static std::vector<uint32> drag_ref;		// Frame at the moment the button went down
static std::vector<uint16> drag_owner;		// Which window owned each pixel at that moment
static int mask_w = 0, mask_h = 0;
static bool had_drag_ref = false;
static bool drag_mask_valid = false;		// final_mask holds a drag's mask, made from the current drag_ref

static std::vector<Display> displays;		// Main display first; empty: one display, the whole canvas
static int origin_x = 0, origin_y = 0;		// Guest global coordinates of the canvas's top left corner

// For DisplaysCopy(): a fixed array, which a reader on another thread can
// copy while it changes without reading freed memory, as it could a vector
static const int SHARED_MAX = 8;
static Display shared_displays[SHARED_MAX];
static volatile int shared_count = 0;

void SetDisplays(const std::vector<Display> &d, int ox, int oy)
{
	displays = d;
	origin_x = ox;
	origin_y = oy;
	const int n = (int)std::min(d.size(), (size_t)SHARED_MAX);
	for (int i = 0; i < n; i++)
		shared_displays[i] = d[i];
	shared_count = n;
}

int DisplaysCopy(Display *out, int max, int &ox, int &oy)
{
	const int n = std::min((int)shared_count, max);
	for (int i = 0; i < n; i++)
		out[i] = shared_displays[i];
	ox = origin_x;
	oy = origin_y;
	return n;
}
const std::vector<Display> &Displays(void) { return displays; }
int OriginX(void) { return origin_x; }
int OriginY(void) { return origin_y; }

bool ReadGuestDisplays(std::vector<GuestDisplay> &out)
{
	out.clear();
	Reader r;
	const uint32 main_gd = r.ptr(0x8a4);		// MainDevice
	uint32 gd = r.ptr(0x8a8);					// DeviceList
	for (int n = 0; gd && n < 16 && r.ok; n++) {
		const uint32 p = r.ptr(gd);
		if (!r.ok || !p)
			return false;
		GuestDisplay d;
		d.refnum = (int16)r.u16(p);
		const uint16 flags = r.u16(p + 20);
		d.active = (flags & 0x8000) != 0;
		d.main = gd == main_gd;
		d.top = (int16)r.u16(p + 34); d.left = (int16)r.u16(p + 36);
		d.bottom = (int16)r.u16(p + 38); d.right = (int16)r.u16(p + 40);
		d.base = 0; d.row_bytes = 0; d.depth = 0;
		const uint32 pmh = r.ptr(p + 22);
		const uint32 pm = pmh ? r.ptr(pmh) : 0;
		if (pm) {
			d.base = ReadMacInt32(pm);			// The frame buffer is not in RAM
			d.row_bytes = r.u16(pm + 4) & 0x3fff;
			d.depth = r.u16(pm + 32);
		}
		if (!r.ok)
			return false;
		out.push_back(d);
		gd = r.ptr(p + 30);						// gdNextGD
	}
	return r.ok && !out.empty();
}

static std::vector<Window> windows;			// Last good window list
static std::vector<MenuRect> menus;
static int mbar_height = 0;
static uint32 base_sig = 0;					// Signature of what base_mask was built from

static uint32 fnv(uint32 h, const void *data, size_t n)
{
	const uint8 *p = (const uint8 *)data;
	for (size_t i = 0; i < n; i++)
		h = (h ^ p[i]) * 16777619u;
	return h;
}

static void fill_span(void *, int y, int x0, int x1)
{
	memset(&base_mask[(size_t)y * mask_w + x0], 0xff, x1 - x0);
}

static void fill_rect(int top, int left, int bottom, int right)
{
	if (top < 0) top = 0;
	if (left < 0) left = 0;
	if (bottom > mask_h) bottom = mask_h;
	if (right > mask_w) right = mask_w;
	for (int y = top; y < bottom; y++)
		if (left < right)
			memset(&base_mask[(size_t)y * mask_w + left], 0xff, right - left);
}

static void own_span(void *ctx, int y, int x0, int x1)
{
	const uint16 id = (uint16)(size_t)ctx;
	uint16 *p = &owner_map[(size_t)y * mask_w + x0];
	for (int n = x1 - x0; n > 0; n--)
		*p++ = id;
}

static void build_base(void)
{
	generation++;
	memset(&base_mask[0], 0, base_mask.size());
	memset(&owner_map[0], 0, owner_map.size() * sizeof(uint16));
	for (size_t i = windows.size(); i-- > 0; )		// Back to front, so the front window wins
		RasteriseRegion(&windows[i].region[0], windows[i].region.size(), mask_w, mask_h, own_span, (void *)(i + 1));
	if (!per_window)
		for (size_t i = 0; i < windows.size(); i++)
			RasteriseRegion(&windows[i].region[0], windows[i].region.size(), mask_w, mask_h, fill_span, NULL);
	if (show_desktop_applied)
		memset(&base_mask[0], 0xff, base_mask.size());
	if (displays.empty())
		fill_rect(0, 0, mbar_height, mask_w);
	else										// The menu bar is on the main display
		fill_rect(displays[0].y, displays[0].x, displays[0].y + mbar_height, displays[0].x + displays[0].w);
	for (size_t i = 0; i < menus.size(); i++)	// One pixel of frame, two of shadow
		fill_rect(menus[i].top - 1, menus[i].left - 1, menus[i].bottom + 2, menus[i].right + 2);
}

// SEAMLESS_DEBUG=dragcheck: after a drag's mask was brought up to date in
// one rectangle only, work it out over the whole frame too and count the
// pixels where the two differ. A pixel may differ for a call or two (the
// guest has drawn it and the frame compare has not reported it yet); one
// that goes on differing was missed. A line every 60 such calls on standard
// error, with the most pixels the drag added to the mask in that time.
static void drag_check(int width, int height, const uint8 *fb, int pitch, const uint16 *was)
{
	static std::vector<uint8> whole, scratch, age;
	static unsigned calls = 0, late_calls = 0, late_pixels = 0, missed = 0, most = 0;
	const size_t n = (size_t)width * height;
	if (age.size() != n)
		age.assign(n, 0);
	whole.resize(n);
	scratch.assign(n, 0);
	MaskRect(width, 0, 0, width, height, &base_mask[0], &whole[0], &scratch[0], fb, pitch, &drag_ref[0], &owner_map[0], was, per_window);
	unsigned late = 0, added = 0;
	for (int y = 0; y < height; y++) {
		const size_t at = (size_t)y * width;
		if (memcmp(&final_mask[at], &base_mask[at], width) != 0)
			for (int x = 0; x < width; x++)
				added += final_mask[at + x] != base_mask[at + x];
		if (memcmp(&whole[at], &final_mask[at], width) == 0) {
			memset(&age[at], 0, width);
			continue;
		}
		for (int x = 0; x < width; x++) {
			if (whole[at + x] == final_mask[at + x])
				age[at + x] = 0;
			else {
				late++;
				if (age[at + x] < 255 && ++age[at + x] == 8)
					missed++;
			}
		}
	}
	late_pixels += late;
	if (added > most)
		most = added;
	if (late)
		late_calls++;
	if (++calls % 60 == 0) {
		fprintf(stderr, "seamless dragcheck: %u calls, %u with late pixels (%u pixel-calls), %u pixels missed for 8 calls, most pixels shown for a drag %u\n",
			calls, late_calls, late_pixels, missed, most);
		most = 0;
	}
}

Rect Update(int width, int height, const uint8 *fb, int pitch, const Rect *changed)
{
	Rect dirty = {0, 0, 0, 0};
	if (width <= 0 || height <= 0)
		return dirty;

	bool rebuilt = false;
	if (width != mask_w || height != mask_h) {
		mask_w = width; mask_h = height;
		base_mask.assign((size_t)width * height, 0);
		owner_map.assign((size_t)width * height, 0);
		final_mask.assign((size_t)width * height, 0);
		prev_mask.assign((size_t)width * height, 0);
		drag_ref.clear();
		had_drag_ref = false;
		drag_mask_valid = false;
		base_sig = 0;
		rebuilt = true;
	}

	// Gather what the base mask depends on; keep the old list on a bad read
	std::vector<Window> now;
	if (ReadWindows(now)) {
		if (origin_x || origin_y)
			for (size_t i = 0; i < now.size(); i++) {	// To canvas coordinates
				Window &w = now[i];
				w.top -= origin_y; w.bottom -= origin_y; w.content_top -= origin_y;
				w.left -= origin_x; w.right -= origin_x;
				OffsetRegion(w.region, -origin_x, -origin_y);
			}
		windows.swap(now);
		hook_tick();
	}
	read_menus(menus);
	if (origin_x || origin_y)
		for (size_t i = 0; i < menus.size(); i++) {
			menus[i].top -= origin_y; menus[i].bottom -= origin_y;
			menus[i].left -= origin_x; menus[i].right -= origin_x;
		}
	// The guest sets the menu bar height to 0 while a contextual menu is
	// open (seen with the Finder's), while a program such as a full-screen
	// game hides the menu bar, and through a restart. The overlay shows the
	// guest's top rows all the same, as high as the menu bar last was: the
	// host's menu bar is under them, and with the rows above them black
	// (video_sdl3.cpp), its lower part showed through.
	static int shown_mbar_height = 20;
	mbar_height = MenuBarRows((int16)ReadMacInt16(LM_MBarHeight), shown_mbar_height);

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
	const bool sd = show_desktop;
	if (sd != show_desktop_applied) {
		show_desktop_applied = sd;
		rebuilt = true;
	}
	if (sig != base_sig || rebuilt) {
		base_sig = sig;
		build_base();
		rebuilt = true;
	}

	// While the button is held, the guest may draw outside any window (drag
	// outlines, for instance). Show whatever differs from the frame captured
	// when the button went down.
	const bool button = GuestButtonDown();
	const bool can_ref = fb != NULL && pitch >= width * 4;
	bool new_ref = false;
	if (button && can_ref && !had_drag_ref) {
		new_ref = true;
		drag_ref.resize((size_t)width * height);
		for (int y = 0; y < height; y++)
			memcpy(&drag_ref[(size_t)y * width], fb + (size_t)y * pitch, (size_t)width * 4);
		drag_owner = owner_map;
		had_drag_ref = true;
	} else if (!button && had_drag_ref) {
		had_drag_ref = false;
		rebuilt = true;						// Drop whatever the drag added
	}

	if (!rebuilt && !had_drag_ref) {
		drag_mask_valid = false;
		return dirty;						// Nothing can have changed
	}

	// The part of the mask to work out again. All of it, unless the last
	// call left a drag's mask behind and nothing it was built from has
	// changed but the frame: then only where the caller says the frame may
	// have changed. A whole-frame compare at each call cost 14 to 40% of
	// the emulation thread while the button was held.
	const bool drag_now = had_drag_ref && menus.empty() && can_ref;
	int rx0 = 0, ry0 = 0, rx1 = width, ry1 = height;
	if (!rebuilt && !new_ref && drag_now && drag_mask_valid && changed != NULL) {
		rx0 = changed->x < 0 ? 0 : changed->x;
		ry0 = changed->y < 0 ? 0 : changed->y;
		rx1 = changed->x + changed->w > width ? width : changed->x + changed->w;
		ry1 = changed->y + changed->h > height ? height : changed->y + changed->h;
		if (changed->w <= 0 || changed->h <= 0 || rx1 <= rx0 || ry1 <= ry0)
			return dirty;					// The frame is as it was
	}
	const bool part = rx1 - rx0 < width || ry1 - ry0 < height;
	drag_mask_valid = drag_now;

	const uint16 *was = drag_owner.size() == owner_map.size() ? &drag_owner[0] : NULL;
	dirty = MaskRect(width, rx0, ry0, rx1, ry1, &base_mask[0], &final_mask[0], &prev_mask[0],
		drag_now ? fb : NULL, pitch, drag_now ? &drag_ref[0] : NULL, &owner_map[0], was, per_window);
	if (debug_drag_check && part)
		drag_check(width, height, fb, pitch, was);
	return dirty;
}

void SetPerWindow(bool on) { per_window = on; }
void SetShowDesktop(bool on) { show_desktop = on; }
bool ShowDesktop(void) { return show_desktop; }
const std::vector<Window> &Windows(void) { return windows; }
const uint16 *OwnerMap(void) { return owner_map.empty() ? NULL : &owner_map[0]; }
uint32 Generation(void) { return generation; }
bool MenuOpen(void) { return !menus.empty(); }

bool HitAt(int x, int y)
{
	if (x < 0 || y < 0 || x >= mask_w || y >= mask_h || owner_map.empty())
		return false;
	return owner_map[(size_t)y * mask_w + x] != 0 || OpaqueAt(x, y);
}

bool debug_no_raise = false;
bool debug_no_overlay = false;
bool debug_drag_check = false;
bool debug_active = false;
bool space_mode = false;
bool debug_space = false;
volatile bool program_mode = false;
bool host_pixels_only = false;

void DebugSwitchesFromEnv(void)
{
	static bool done = false;
	if (done)
		return;
	done = true;
	const char *e = getenv("SEAMLESS_DEBUG");
	if (!e || !*e)
		return;
	std::string s(e);
	size_t start = 0;
	while (start <= s.size()) {
		size_t end = s.find(',', start);
		if (end == std::string::npos)
			end = s.size();
		const std::string w = s.substr(start, end - start);
		if (w == "noraise") debug_no_raise = true;
		else if (w == "nooverlay") debug_no_overlay = true;
		else if (w == "space") debug_space = true;
		else if (w == "dragcheck") debug_drag_check = true;
		else if (!w.empty()) fprintf(stderr, "SEAMLESS_DEBUG: unknown switch '%s'\n", w.c_str());
		start = end + 1;
	}
	DebugLog("switches from SEAMLESS_DEBUG: noraise %d nooverlay %d space %d",
		(int)debug_no_raise, (int)debug_no_overlay, (int)debug_space);
}

void DebugLog(const char *fmt, ...)
{
	static FILE *f = NULL;
	static bool tried = false;
	if (!tried) {
		tried = true;
		const char *path = getenv("SEAMLESS_LOG");
		if (path && *path)
			f = fopen(path, "a");
	}
	if (!f)
		return;
#ifdef _WIN32
	SYSTEMTIME st;
	GetLocalTime(&st);
	fprintf(f, "%02d:%02d:%02d.%03d ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
#else
	struct timeval tv;
	gettimeofday(&tv, NULL);
	struct tm tmv;
	time_t t = tv.tv_sec;
	localtime_r(&t, &tmv);
	fprintf(f, "%02d:%02d:%02d.%03d ", tmv.tm_hour, tmv.tm_min, tmv.tm_sec, (int)(tv.tv_usec / 1000));
#endif
	va_list ap;
	va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	va_end(ap);
	fputc('\n', f);
	fflush(f);
}

static TickInfo tick_info = {0, 0, 0, 0, false};
void SetTickInfo(const TickInfo &info) { tick_info = info; }
TickInfo GetTickInfo(void) { return tick_info; }

const uint8 *Mask(void)
{
	return final_mask.empty() ? NULL : &final_mask[0];
}

bool OpaqueAt(int x, int y)
{
	if (x < 0 || y < 0 || x >= mask_w || y >= mask_h || prev_mask.empty())
		return false;
	return prev_mask[(size_t)y * mask_w + x] != 0;
}

#endif // SEAMLESS_NO_GUEST

}
