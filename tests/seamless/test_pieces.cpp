/*
 *  test_pieces.cpp - Check what a host window keeps of its guest window, and the stacking order
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  The pixels kept (seamless_pieces.h) are checked against the code they
 *  were taken from: refresh() of seamless_host.cpp as it was at v0.3.1,
 *  copied below without its SDL calls. Both are run through the same
 *  random frames, window lists and rectangles and must keep the same
 *  pixels and report the same rectangles. "--time" compares their speed.
 *  Run through tests/seamless/run.sh.
 */

#include "../../SheepRazor/src/seamless/seamless_pieces.h"
#include "../../SheepRazor/src/seamless/seamless_mask.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <algorithm>

using namespace seamless;

static int fails = 0, checks = 0;

static void check(bool ok, const char *what)
{
	checks++;
	if (!ok) {
		printf("FAILED: %s\n", what);
		fails++;
	}
}

static unsigned rnd(unsigned &seed)
{
	seed = seed * 1103515245u + 12345u;
	return (seed >> 16) & 0x7fff;
}

static std::vector<uint8> rect_region(int top, int left, int bottom, int right)
{
	const int v[5] = { 10, top, left, bottom, right };
	std::vector<uint8> r;
	for (int i = 0; i < 5; i++) { r.push_back((uint8)(v[i] >> 8)); r.push_back((uint8)v[i]); }
	return r;
}

// A rectangle with its top right corner cut off, 'cut' pixels each way
static std::vector<uint8> notched_region(int top, int left, int bottom, int right, int cut)
{
	const int v[] = { 0, top, left, bottom, right,
		top, left, right - cut, 0x7fff,
		top + cut, right - cut, right, 0x7fff,
		bottom, left, right, 0x7fff, 0x7fff };
	std::vector<uint8> r;
	for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) { r.push_back((uint8)(v[i] >> 8)); r.push_back((uint8)v[i]); }
	r[0] = (uint8)(r.size() >> 8); r[1] = (uint8)r.size();
	return r;
}

static Window window(uint32 addr, int top, int left, int bottom, int right, int cut = 0)
{
	Window w;
	w.addr = addr; w.app_layer = 1;
	w.top = top; w.left = left; w.bottom = bottom; w.right = right; w.content_top = top + 20;
	w.hilited = false; w.floating = false;
	w.region = cut ? notched_region(top, left, bottom, right, cut) : rect_region(top, left, bottom, right);
	return w;
}


/*
 *  The code as it was (seamless_host.cpp at v0.3.1), SDL calls left out
 */

namespace old {

struct HostWin {
	int x, y, w, h;
	std::vector<uint32> pix;
	int pix_w;
	std::vector<uint32> undo, undo_tick;
	std::vector<uint8> region;
	uint16 id;
};

static int tick_count = 0;
const uint32 UNDO_TICKS = 30;
static const uint8 *frame_ramp = NULL;
static const uint16 *owner_map = NULL;
static int restored_total = 0;
static const uint16 *OwnerMap(void) { return owner_map; }

static void make_texture(HostWin *h)
{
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
	if (frame_ramp)
		v = ((uint32)frame_ramp[(v >> 16) & 0xff] << 16) | ((uint32)frame_ramp[256 + ((v >> 8) & 0xff)] << 8) | frame_ramp[512 + (v & 0xff)];
	return v | 0xff000000;
}

// Returns false where the original returned before its texture update; the
// rectangle it would have uploaded is left in out[4] (x0, y0, x1, y1).
// (Not inlined: in the emulator its arguments were not constants either.)
__attribute__((noinline)) static bool refresh(HostWin *h, const uint8 *pixels, int pitch, int width, int height, bool swap,
                    int rx, int ry, int rw, int rh, bool full, int redraw_all, int out[4], uint32 *shape, bool grow, bool *shape_changed)
{
	const uint16 *owner = OwnerMap();
	if (!owner)
		return false;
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
					d[x] = h->undo[(size_t)y * h->w + x];
					restored++;
					ut = 0;
				}
			}
		}
		restored_total += restored;
		{
			bool changed = false;
			for (int y = 0; y < h->h; y++) {
				const uint32 *d = &h->pix[(size_t)y * h->w];
				uint32 *sp = shape + (size_t)y * h->w;
				const uint32 *up = grow && y > 0 ? d - h->w : d, *dn = grow && y < h->h - 1 ? d + h->w : d;
				for (int x = 0; x < h->w; x++) {
					const uint32 any = grow ? d[x] | up[x] | dn[x] | (x > 0 ? d[x - 1] : 0) | (x < h->w - 1 ? d[x + 1] : 0) : d[x];
					const uint32 v = (any >> 24) ? 0xffffffff : 0;
					if (sp[x] != v) {
						sp[x] = v;
						changed = true;
					}
				}
			}
			*shape_changed = changed;
		}
	} else {
		if (x0 >= x1 || y0 >= y1)
			return false;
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
			return false;
		if (!redraw_all) {
			if (cx1 <= cx0)
				return false;						// Nothing of this window changed
			x0 = cx0; x1 = cx1; y0 = cy0; y1 = cy1;
		}
	}
	out[0] = x0; out[1] = y0; out[2] = x1; out[3] = y1;
	return true;
}

}


/*
 *  New against old
 */

const int W = 160, H = 120;

struct World {
	std::vector<Window> ws;
	std::vector<MenuRect> menus;
	std::vector<uint8> base, fb;
	std::vector<uint16> owner;
	int pitch;
	World() : base(W * H), fb(), owner(W * H), pitch(W * 4 + 12) { fb.assign((size_t)pitch * H, 0); }
	void build(void)
	{
		const MaskScene s = { W, H, &ws, &menus, 0, NULL, true, false };
		BuildBaseMask(s, &base[0], &owner[0]);
	}
	// New pixels in a box of the frame; few colours, so that some stay the same
	void draw(unsigned &seed, int bx, int by, int bw, int bh)
	{
		for (int y = std::max(by, 0); y < std::min(by + bh, H); y++)
			for (int x = std::max(bx, 0); x < std::min(bx + bw, W); x++) {
				const uint32 v = 0x00102030u * (rnd(seed) % 4) + (rnd(seed) % 3 == 0 ? (uint32)x : 0);
				memcpy(&fb[(size_t)y * pitch + x * 4], &v, 4);
			}
	}
};

static bool same(const Piece &p, const old::HostWin &h)
{
	return p.pix == h.pix && p.undo == h.undo && p.undo_tick == h.undo_tick && p.pix_w == h.pix_w;
}

static void test_against_old(void)
{
	uint8 ramp[768];
	for (int i = 0; i < 768; i++)
		ramp[i] = (uint8)(255 - (i % 256) / 2 - i / 256);
	unsigned seed = 4321;
	int steps = 0, fulls = 0, parts = 0, drawn = 0, restored = 0;
	for (int round = 0; round < 24 && !fails; round++) {
		const bool swap = round & 1, with_ramp = round & 2, draw_all = round & 4, grow = round & 8;
		World wd;
		wd.ws.push_back(window(0x100, 10, 20, 70, 100, round % 3 == 0 ? 12 : 0));
		wd.ws.push_back(window(0x200, 40, 60, 110, 150));
		wd.ws.push_back(window(0x300, -15, 90, 50, 175));		// Off the top and the right edge
		wd.draw(seed, 0, 0, W, H);
		wd.build();
		old::frame_ramp = with_ramp ? ramp : NULL;
		old::owner_map = &wd.owner[0];
		old::tick_count = 0;
		old::restored_total = 0;
		int restored_new = 0;
		std::vector<Piece> ps(3);
		std::vector<old::HostWin> hs(3);
		std::vector<std::vector<uint32> > shape_new(3), shape_old(3);
		uint32 addr[3] = { 0x100, 0x200, 0x300 };
		for (int tick = 1; tick <= 400 && !fails; tick++) {
			old::tick_count = tick;
			// Now and then the guest reorders its windows, or resizes one
			bool full = tick == 1;
			if (rnd(seed) % 23 == 0) {
				std::swap(wd.ws[rnd(seed) % 3], wd.ws[rnd(seed) % 3]);
				full = true;
			}
			if (rnd(seed) % 41 == 0) {
				Window &w = wd.ws[rnd(seed) % 3];
				const int right = w.left + 30 + rnd(seed) % 70, bottom = w.top + 30 + rnd(seed) % 60;
				w = window(w.addr, w.top, w.left, bottom, right);
				full = true;
			}
			if (full)
				wd.build();
			// The guest draws somewhere
			int bx = (int)(rnd(seed) % (W + 20)) - 10, by = (int)(rnd(seed) % (H + 20)) - 10, bw = 1 + rnd(seed) % 70, bh = 1 + rnd(seed) % 50;
			if (rnd(seed) % 5)
				wd.draw(seed, bx, by, bw, bh);
			if (rnd(seed) % 7 == 0)
				bw = 0;							// "Nothing changed"
			const FrameView f = { &wd.fb[0], wd.pitch, W, H, swap, with_ramp ? ramp : NULL, &wd.owner[0] };
			for (int k = 0; k < 3; k++) {
				// Each piece is its window cut to the canvas
				size_t i = 0;
				while (wd.ws[i].addr != addr[k])
					i++;
				const Window &gw = wd.ws[i];
				const Display whole = { 0, 0, W, H, 0, 0 };
				int x, y, w, h;
				VisiblePart(gw, whole, x, y, w, h);
				Piece &p = ps[k];
				old::HostWin &o = hs[k];
				if (full) {
					if (w != p.w || h != p.h) {
						p.w = w; p.h = h; o.w = w; o.h = h;
						PieceResize(p);
						old::make_texture(&o);
						shape_new[k].assign((size_t)w * h, 0x12345678);
						shape_old[k].assign((size_t)w * h, 0x12345678);
					}
					p.x = x; p.y = y; o.x = x; o.y = y;
					p.id = o.id = (uint16)(i + 1);
					o.region = gw.region;
				}
				int out_old[4] = { 0, 0, 0, 0 }, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
				bool sc_old = false, sc_new = false, did_new;
				const bool did_old = old::refresh(&o, f.pixels, f.pitch, W, H, swap, bx, by, bw, bh, full, draw_all, out_old,
					full ? &shape_old[k][0] : NULL, grow, &sc_old);
				if (full) {
					restored_new += PieceRefreshAll(p, f, gw.region, (uint32)tick);
					sc_new = PieceShape(p, &shape_new[k][0], w * 4, grow);
					did_new = true;
					x0 = std::max(p.x, 0); y0 = std::max(p.y, 0); x1 = std::min(p.x + p.w, W); y1 = std::min(p.y + p.h, H);
					fulls++;
				} else {
					did_new = PieceRefreshRect(p, f, bx, by, bw, bh, (uint32)tick, draw_all, x0, y0, x1, y1);
					parts++;
				}
				drawn += did_new;
				steps++;
				if (!same(p, o) || did_new != did_old || sc_new != sc_old || shape_new[k] != shape_old[k]
					|| (did_new && (x0 != out_old[0] || y0 != out_old[1] || x1 != out_old[2] || y1 != out_old[3]))) {
					printf("FAILED: round %d tick %d window %d (%s): pixels %d, drawn %d/%d, rectangle %d,%d-%d,%d / %d,%d-%d,%d, shape %d\n",
						round, tick, k, full ? "all" : "rectangle", (int)same(p, o), (int)did_new, (int)did_old,
						x0, y0, x1, y1, out_old[0], out_old[1], out_old[2], out_old[3], (int)(shape_new[k] == shape_old[k]));
					fails++;
					break;
				}
				if (PieceStale(p, f) != 0 && (full || bw > 0) && did_new && draw_all) {
					// (After a rectangle only that rectangle is up to date; after all of it, everything)
					if (full) {
						printf("FAILED: round %d tick %d window %d: stale pixels after a refresh of all of it\n", round, tick, k);
						fails++;
					}
				}
			}
		}
		checks++;
		if (restored_new != old::restored_total) {
			printf("FAILED: round %d: %d pixels put back, %d by the old code\n", round, restored_new, old::restored_total);
			fails++;
		}
		restored += restored_new;
	}
	printf("pixels kept, new against old: %d refreshes (%d of all, %d of a rectangle, %d drawn), %d pixels put back, %s\n",
		steps, fulls, parts, drawn, restored, fails ? "DIFFER" : "the same");
	check(restored > 0 && drawn > 1000 && fulls > 100, "the runs put pixels back, drew and refreshed windows whole");
}

static double seconds(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}

// The frame compare's rectangles over a 1024x768 frame with three windows:
// time for the same work, new and old in turn, best of several
static int time_against_old(void)
{
	const int FW = 1024, FH = 768, pitch = FW * 4;
	std::vector<Window> ws;
	std::vector<MenuRect> menus;
	ws.push_back(window(0x100, 40, 40, 520, 500));
	ws.push_back(window(0x200, 200, 300, 700, 1000));
	ws.push_back(window(0x300, 0, 600, 300, 1024));
	std::vector<uint8> base((size_t)FW * FH), fb((size_t)pitch * FH);
	std::vector<uint16> owner((size_t)FW * FH);
	const MaskScene s = { FW, FH, &ws, &menus, 0, NULL, true, false };
	BuildBaseMask(s, &base[0], &owner[0]);
	unsigned seed = 99;
	for (size_t i = 0; i < fb.size(); i++)
		fb[i] = (uint8)rnd(seed);
	old::owner_map = &owner[0];
	old::frame_ramp = NULL;
	const FrameView f = { &fb[0], pitch, FW, FH, false, NULL, &owner[0] };
	std::vector<Piece> ps(3);
	std::vector<old::HostWin> hs(3);
	for (int k = 0; k < 3; k++) {
		const Display whole = { 0, 0, FW, FH, 0, 0 };
		Piece &p = ps[k];
		VisiblePart(ws[k], whole, p.x, p.y, p.w, p.h);
		p.id = (uint16)(k + 1);
		PieceResize(p);
		old::HostWin &o = hs[k];
		o.x = p.x; o.y = p.y; o.w = p.w; o.h = p.h; o.id = p.id; o.pix_w = 0;
		old::make_texture(&o);
	}
	double best_new = 1e9, best_old = 1e9;
	unsigned long sum_new = 0, sum_old = 0;
	for (int rep = 0; rep < 7; rep++) {
		for (int which = 0; which < 2; which++) {
			unsigned sd = 7;
			const double t0 = seconds();
			for (int n = 0; n < 300; n++) {
				const int rx = (rnd(sd) % 12) * 64, ry = (rnd(sd) % 8) * 64, rw = 64 * (1 + rnd(sd) % 8), rh = 64 * (1 + rnd(sd) % 6);
				fb[(size_t)(ry + 5) * pitch + (rx + 5) * 4] ^= 0x40;		// Something changed there
				old::tick_count = n + 1;
				for (int k = 0; k < 3; k++) {
					int x0, y0, x1, y1, out[4];
					bool sc;
					if (which == 0)
						sum_new += PieceRefreshRect(ps[k], f, rx, ry, rw, rh, (uint32)(n + 1), false, x0, y0, x1, y1);
					else
						sum_old += old::refresh(&hs[k], &fb[0], pitch, FW, FH, false, rx, ry, rw, rh, false, 0, out, NULL, false, &sc);
				}
			}
			const double t = seconds() - t0;
			if (which == 0) best_new = std::min(best_new, t); else best_old = std::min(best_old, t);
		}
	}
	const double ratio = best_new / best_old;
	printf("300 rectangles over 3 windows: new %.2f ms, old %.2f ms, new/old %.3f (%lu and %lu drawn)\n",
		best_new * 1e3, best_old * 1e3, ratio, sum_new, sum_old);
	if (ratio > 1.03) {
		printf("FAILED: more than 3%% slower\n");
		return 1;
	}
	printf("ok\n");
	return 0;
}

static void test_where(void)
{
	const Display main = { 100, 0, 640, 480, 0, 0 }, left = { 0, 50, 100, 300, -100, 50 };
	int x, y, w, h;
	check(VisiblePart(window(1, 10, 120, 200, 400), main, x, y, w, h) && x == 120 && y == 10 && w == 280 && h == 190, "a window inside a display: all of it");
	check(VisiblePart(window(1, 10, 60, 200, 400), main, x, y, w, h) && x == 100 && w == 300, "a window across two displays: the part on the first");
	check(VisiblePart(window(1, 10, 60, 200, 400), left, x, y, w, h) && x == 60 && y == 50 && w == 40 && h == 150, "and the part on the second");
	check(!VisiblePart(window(1, 10, 120, 200, 400), left, x, y, w, h), "a window not on a display");
	check(!VisiblePart(window(1, 480, 120, 600, 400), main, x, y, w, h), "a window just below a display");

	std::vector<Display> a, b;
	a.push_back(main); a.push_back(left);
	b = a;
	DisplayChange c = CompareDisplays(a, b);
	check(c.same && c.same_guest, "the same displays");
	b[1].host_x = -200;
	c = CompareDisplays(a, b);
	check(!c.same && c.same_guest, "a display somewhere else on the host: the guest's are the same");
	b = a; b[0].w = 800;
	c = CompareDisplays(a, b);
	check(!c.same && !c.same_guest, "a display of another size");
	b = a; b.pop_back();
	c = CompareDisplays(a, b);
	check(!c.same && !c.same_guest, "a display fewer");
	c = CompareDisplays(std::vector<Display>(), std::vector<Display>());
	check(c.same && c.same_guest, "none and none");

	std::vector<Window> ws;
	check(FrontNormal(ws) == 0, "no window: no front window");
	ws.push_back(window(0x10, 700, 0, 724, 400));
	ws[0].floating = true;
	check(FrontNormal(ws) == 0, "floating windows alone: none");
	ws.push_back(window(0x20, 10, 10, 200, 300));
	ws.push_back(window(0x30, 50, 50, 250, 350));
	check(FrontNormal(ws) == 0x20, "the first that does not float");
}

static void test_title_point(void)
{
	const int CW = 400, CH = 300;
	std::vector<Window> ws;
	std::vector<MenuRect> menus;
	ws.push_back(window(0x20, 40, 100, 200, 300));		// In front, over the right half of the next one's title
	ws.push_back(window(0x30, 30, 20, 250, 220));
	ws.push_back(window(0x40, 100, 10, 104, 200));		// No title bar: content 4 rows down
	ws[2].content_top = 104;
	std::vector<uint8> base(CW * CH);
	std::vector<uint16> owner(CW * CH);
	const MaskScene s = { CW, CH, &ws, &menus, 0, NULL, true, false };
	BuildBaseMask(s, &base[0], &owner[0]);
	int px = -1, py = -1;
	check(TitlePoint(ws, &owner[0], 0x20, CW, CH, &px, &py) && py == 50 && px == 100 + 40 + 11 - 6, "the front window: 12 pixels past the margin, at mid height of the title bar");
	check(owner[py * CW + px] == 1, "a point the window owns");
	check(TitlePoint(ws, &owner[0], 0x30, CW, CH, &px, &py) && py == 40 && px == 20 + 40 + 11 - 6 && owner[py * CW + px] == 2, "a window behind: on the part of its title bar that shows");
	check(!TitlePoint(ws, &owner[0], 0x40, CW, CH, &px, &py), "a window without a title bar");
	check(!TitlePoint(ws, &owner[0], 0x99, CW, CH, &px, &py), "a window not in the list");
	check(!TitlePoint(ws, NULL, 0x20, CW, CH, &px, &py), "no owner map");
	// A title bar covered but for 11 pixels
	ws[0] = window(0x20, 20, 71, 200, 300);
	BuildBaseMask(s, &base[0], &owner[0]);
	check(!TitlePoint(ws, &owner[0], 0x30, CW, CH, &px, &py), "a title bar with 11 pixels showing: no point");
	ws[0] = window(0x20, 20, 72, 200, 300);
	BuildBaseMask(s, &base[0], &owner[0]);
	check(TitlePoint(ws, &owner[0], 0x30, CW, CH, &px, &py) && px == 65, "with 12: one");
	// Above the canvas
	ws[1] = window(0x30, -40, 20, 250, 220);
	check(!TitlePoint(ws, &owner[0], 0x30, CW, CH, &px, &py), "a title bar above the canvas");
}

static std::vector<uint32> list(uint32 a = 0, uint32 b = 0, uint32 c = 0, uint32 d = 0, uint32 e = 0)
{
	std::vector<uint32> v;
	if (a) v.push_back(a);
	if (b) v.push_back(b);
	if (c) v.push_back(c);
	if (d) v.push_back(d);
	if (e) v.push_back(e);
	return v;
}

static std::vector<int> ranks(int a, int b = -99, int c = -99, int d = -99, int e = -99)
{
	std::vector<int> v;
	v.push_back(a);
	if (b != -99) v.push_back(b);
	if (c != -99) v.push_back(c);
	if (d != -99) v.push_back(d);
	if (e != -99) v.push_back(e);
	return v;
}

static void test_order(void)
{
	check(OrderByRank(list(1, 2, 3), ranks(4, 0, 9), list(1, 2, 3)) == list(2, 1, 3), "by rank, whatever was arranged");
	check(OrderByRank(list(1, 2, 3), ranks(-1, -1, -1), list(3, 1, 2)) == list(3, 1, 2), "none on screen: as arranged");
	check(OrderByRank(list(1, 2, 3), ranks(7, -1, 2), list(2, 1, 3)) == list(3, 1, 2), "one not on screen goes behind those that are");
	check(OrderByRank(list(1, 2, 3, 4), ranks(-1, 5, -1, 1), list(3, 2, 1, 4)) == list(4, 2, 3, 1), "two not on screen keep their order among themselves");
	check(OrderByRank(list(1, 2, 1, 3), ranks(8, 5, 2, 3), list(1, 2, 3)) == list(1, 3, 2), "a window in two pieces counts once, by its front piece");
	check(OrderByRank(list(1, 2, 1), ranks(-1, 5, 2), list(2, 1)) == list(1, 2), "a piece not on screen does not hold its window back");
	check(OrderByRank(list(1, 2, 9), ranks(3, 1, -1), list(1, 2)) == list(2, 1, 9), "a window never arranged and not on screen: last");
	check(OrderByRank(list(), std::vector<int>(), list(1, 2)).empty(), "no pieces: no order");
}

static void test_pieces(void)
{
	// What was kept stays at the top left corner through a resize
	Piece p;
	p.w = 4; p.h = 3;
	PieceResize(p);
	check(p.pix.size() == 12 && p.undo.size() == 12 && p.undo_tick.size() == 12 && p.pix_w == 4, "sized");
	for (int i = 0; i < 12; i++)
		p.pix[i] = 0xff000000 | (i + 1);
	p.undo_tick[5] = 9;
	p.w = 6; p.h = 2;
	PieceResize(p);
	check(p.pix.size() == 12 && p.pix[0] == 0xff000001 && p.pix[3] == 0xff000004 && p.pix[4] == 0 && p.pix[6] == 0xff000005 && p.pix[9] == 0xff000008,
		"wider and shorter: the rows kept, cut and padded");
	check(p.undo_tick[5] == 0, "what could be taken back is forgotten");
	p.w = 2; p.h = 4;
	PieceResize(p);
	check(p.pix[0] == 0xff000001 && p.pix[1] == 0xff000002 && p.pix[2] == 0xff000005 && p.pix[4] == 0 && p.pix[7] == 0, "narrower and taller");

	// The shape: where there are pixels, grown by one or not
	Piece q;
	q.w = 5; q.h = 5;
	PieceResize(q);
	q.pix[2 * 5 + 2] = 0xff123456;
	std::vector<uint32> shape(25, 0x55);
	check(PieceShape(q, &shape[0], 20, false), "a new shape: changed");
	int n = 0;
	for (int i = 0; i < 25; i++)
		n += shape[i] == 0xffffffff;
	check(n == 1 && shape[12] == 0xffffffff && shape[0] == 0, "not grown: the pixel alone");
	check(!PieceShape(q, &shape[0], 20, false), "the same again: not changed");
	check(PieceShape(q, &shape[0], 20, true), "grown: changed");
	n = 0;
	for (int i = 0; i < 25; i++)
		n += shape[i] == 0xffffffff;
	check(n == 5 && shape[7] && shape[11] && shape[13] && shape[17] && !shape[6], "grown: the pixel and its four neighbours");
	q.pix[0] = 0xff000000;
	PieceShape(q, &shape[0], 20, true);
	check(shape[0] && shape[1] && shape[5] && !shape[6], "at a corner: no reading beyond the edges");

	// A frame pixel, with the bytes either way round and through a ramp
	const uint8 px[4] = { 0x11, 0x22, 0x33, 0x44 };
	uint32 native;
	memcpy(&native, px, 4);
	check(FramePixel(px, false, NULL) == (native | 0xff000000), "a frame pixel as it is, made opaque");
	check(FramePixel(px, true, NULL) == (__builtin_bswap32(native) | 0xff000000), "with its bytes swapped");
	uint8 ramp[768];
	for (int i = 0; i < 768; i++)
		ramp[i] = (uint8)(i / 256 * 0x40 + (i % 256) / 4);
	const uint32 v = native | 0xff000000;
	check(FramePixel(px, false, ramp) == (0xff000000 | ((uint32)ramp[(v >> 16) & 0xff] << 16) | ((uint32)ramp[256 + ((v >> 8) & 0xff)] << 8) | ramp[512 + (v & 0xff)]),
		"through a ramp: each channel through its own 256 values");
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "--time"))
		return time_against_old();
	test_where();
	test_title_point();
	test_order();
	test_pieces();
	test_against_old();
	printf("%d checks, %d failed\n", checks, fails);
	printf(fails ? "FAILED\n" : "ok\n");
	return fails ? 1 : 0;
}
