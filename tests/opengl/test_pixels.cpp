/*
 *  test_pixels.cpp - gl_pixels.h against the pixel-by-pixel copy it replaced
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor. GNU GPL, version 2
 *  or later.
 *
 *  Random pictures, windows, pixel maps, gamma ramps and regions (none,
 *  rectangles, shapes, broken ones) go through both; every byte of the
 *  pixel map, written or not, must come out the same. Then the time per
 *  pixel of both, for a 1024 by 768 picture in an uncovered window.
 */

#include "../../SheepRazor/src/opengl/gl_pixels.h"

#include <chrono>
#include <stdio.h>
#include <stdlib.h>

namespace {

// --- The copy as it was in opengl.cpp, with guest memory reads made byte reads ---

int rd16(const uint8_t *base, int off)
{
	return (int16_t)(uint16_t)(base[off] << 8 | base[off + 1]);
}

void old_and_region(const uint8_t *rgn, int size, int left, int top, int w, int h, std::vector<uint8_t> &mask)
{
	if (!rgn)
		return;
	const int top_r = rd16(rgn, 2), left_r = rd16(rgn, 4);
	const int bottom_r = rd16(rgn, 6), right_r = rd16(rgn, 8);
	static std::vector<uint8_t> m;
	m.assign(w * h, 0);
	auto fill = [&](int y0, int y1, const uint8_t *row) {
		if (y0 < top) y0 = top;
		if (y1 > top + h) y1 = top + h;
		for (int y = y0; y < y1; y++)
			memcpy(&m[(y - top) * w], row, w);
	};
	if (size <= 10) {
		std::vector<uint8_t> row(w, 0);
		const int x0 = left_r > left ? left_r - left : 0;
		const int x1 = right_r < left + w ? right_r - left : w;
		if (x0 < x1)
			memset(&row[x0], 1, x1 - x0);
		fill(top_r, bottom_r, &row[0]);
	} else {
		std::vector<uint8_t> row(w, 0);
		int p = 10;
		const int end = size;
		int y = rd16(rgn, p);
		while (p + 2 <= end && y != 0x7fff) {
			p += 2;
			bool done = false;
			for (;;) {
				if (p + 2 > end) {
					done = true;
					break;
				}
				const int x = rd16(rgn, p);
				p += 2;
				if (x == 0x7fff)
					break;
				for (int cx = (x - left < 0 ? 0 : x - left); cx < w; cx++)
					row[cx] ^= 1;
			}
			if (done)
				break;
			const int next_y = p + 2 <= end ? rd16(rgn, p) : 0x7fff;
			fill(y, next_y == 0x7fff ? bottom_r : next_y, &row[0]);
			y = next_y;
		}
	}
	for (size_t i = 0; i < mask.size(); i++)
		mask[i] &= m[i];
}

uint8_t ramp_used[3][256];

uint32_t gamma_pixel(uint32_t p)
{
	return (p & 0xff000000) | (ramp_used[0][(p >> 16) & 0xff] << 16)
		| (ramp_used[1][(p >> 8) & 0xff] << 8) | ramp_used[2][p & 0xff];
}

void old_put(const uint32_t *picture, int w, int h, const gl_pixels::Rect &b, uint8_t *first, int row_bytes,
	const uint8_t *vis, int vis_size, const uint8_t *clip, int clip_size, int left, int top, int bytes, bool through_gamma)
{
	std::vector<uint8_t> mask(w * h, 1);
	old_and_region(vis, vis_size, left, top, w, h, mask);
	old_and_region(clip, clip_size, left, top, w, h, mask);
	for (int y = b.y0; y < b.y1; y++) {
		uint8_t *dst = first + (y - b.y0) * row_bytes;
		const uint32_t *src = &picture[y * w + b.x0];
		const uint8_t *m = &mask[y * w + b.x0];
		for (int x = b.x0; x < b.x1; x++, src++, m++, dst += bytes) {
			if (!*m)
				continue;
			const uint32_t p = through_gamma ? gamma_pixel(*src) : *src;
			if (bytes == 2) {
				const uint32_t q = ((p >> 9) & 0x7c00) | ((p >> 6) & 0x03e0) | ((p >> 3) & 0x001f);
				dst[0] = q >> 8; dst[1] = q;
			} else {
				dst[0] = p >> 24; dst[1] = p >> 16; dst[2] = p >> 8; dst[3] = p;
			}
		}
	}
}

// --- Random cases ---

uint32_t rnd()
{
	static uint32_t s = 12345;
	s ^= s << 13; s ^= s >> 17; s ^= s << 5;
	return s;
}

int range(int lo, int hi)		// lo to hi inclusive
{
	return lo + (int)(rnd() % (uint32_t)(hi - lo + 1));
}

void put16(std::vector<uint8_t> &v, int x)
{
	v.push_back((x >> 8) & 0xff);
	v.push_back(x & 0xff);
}

// A region around the window at (left, top), w by h: none, a rectangle,
// wide open, or a shape of bands of x toggles, sometimes cut short or odd
bool make_region(std::vector<uint8_t> &r, int &size, int left, int top, int w, int h)
{
	r.clear();
	const int kind = range(0, 5);
	if (kind == 0)
		return false;
	put16(r, 0);
	if (kind == 1) {
		put16(r, -32768); put16(r, -32768); put16(r, 32767); put16(r, 32767);
	} else if (kind == 2) {
		const int t = top + range(-10, h + 10), l = left + range(-10, w + 10);
		put16(r, t); put16(r, l); put16(r, t + range(-3, h + 10)); put16(r, l + range(-3, w + 10));
	} else {
		const int t = top + range(-10, h), b = t + range(1, h + 10);
		put16(r, t); put16(r, left - 5); put16(r, b); put16(r, left + w + 5);
		int y = t;
		const int bands = range(1, 6);
		for (int i = 0; i < bands && y < b; i++) {
			put16(r, y);
			int x = left + range(-10, w / 2);
			const int n = kind == 5 ? range(1, 5) : 2 * range(1, 3);
			for (int j = 0; j < n; j++) {
				put16(r, x);
				x += range(1, w / 2 + 2);
			}
			put16(r, 0x7fff);
			y += range(1, h / 2 + 2);
		}
		put16(r, 0x7fff);
	}
	size = (int)r.size();
	if (kind >= 3 && range(0, 4) == 0)
		size = range(10, size);		// Cut short
	r[0] = size >> 8; r[1] = size;
	return true;
}

int check(int cases)
{
	int bad = 0;
	std::vector<uint8_t> vis, clip, mask;
	for (int n = 0; n < cases; n++) {
		const int w = range(1, 70), h = range(1, 50);
		const int left = range(-40, 40), top = range(-40, 40);
		const int bytes = range(0, 1) ? 4 : 2;
		gl_pixels::Rect b;
		b.x0 = range(0, w - 1); b.x1 = range(b.x0 + 1, w);
		b.y0 = range(0, h - 1); b.y1 = range(b.y0 + 1, h);
		const int row_bytes = (b.x1 - b.x0) * bytes + range(0, 9);
		int vis_size = 0, clip_size = 0;
		const bool has_vis = make_region(vis, vis_size, left, top, w, h);
		const bool has_clip = make_region(clip, clip_size, left, top, w, h);

		const int ramp_kind = range(0, 2);		// None, identity, random
		for (int c = 0; c < 3; c++)
			for (int v = 0; v < 256; v++)
				ramp_used[c][v] = ramp_kind == 2 ? (uint8_t)rnd() : v;

		std::vector<uint32_t> picture(w * h);
		for (size_t i = 0; i < picture.size(); i++)
			picture[i] = rnd();
		std::vector<uint8_t> a(row_bytes * (b.y1 - b.y0) + 16);
		for (size_t i = 0; i < a.size(); i++)
			a[i] = rnd();
		std::vector<uint8_t> e = a;

		old_put(&picture[0], w, h, b, &e[0], row_bytes, has_vis ? &vis[0] : NULL, vis_size,
			has_clip ? &clip[0] : NULL, clip_size, left, top, bytes, ramp_kind != 0);
		const gl_pixels::Writer wr(bytes, ramp_kind ? &ramp_used[0][0] : NULL);
		gl_pixels::put(&picture[0], w, h, b, &a[0], row_bytes, has_vis ? &vis[0] : NULL, vis_size,
			has_clip ? &clip[0] : NULL, clip_size, left, top, wr, mask);
		if (a != e) {
			if (bad < 5)
				printf("case %d differs: %dx%d at %d,%d, %d bytes, ramp %d, vis %d, clip %d\n",
					n, w, h, left, top, bytes, ramp_kind, has_vis ? vis_size : -1, has_clip ? clip_size : -1);
			bad++;
		}
	}
	printf("%d cases, %d differ\n", cases, bad);
	return bad;
}

// gl_pixels::merge against a pixel-by-pixel one: random windows whose
// pixels were taken, then drawn on here and there (sometimes with the
// value they had), merged with a picture
int check_merge(int cases)
{
	int bad = 0;
	std::vector<uint8_t> room;
	for (int n = 0; n < cases; n++) {
		const int w = range(1, 70), rows = range(1, 50);
		const int x0 = range(0, w - 1), nn = range(1, w - x0);
		const int bytes = range(0, 1) ? 4 : 2;
		const int row_bytes = nn * bytes + range(0, 9);
		const int ramp_kind = range(0, 2);
		for (int c = 0; c < 3; c++)
			for (int v = 0; v < 256; v++)
				ramp_used[c][v] = ramp_kind == 2 ? (uint8_t)rnd() : v;
		std::vector<uint32_t> picture(w * rows);
		for (size_t i = 0; i < picture.size(); i++)
			picture[i] = rnd();
		std::vector<uint8_t> win(row_bytes * rows + 16);
		for (size_t i = 0; i < win.size(); i++)
			win[i] = rnd();
		std::vector<uint8_t> before(nn * bytes * rows);
		for (int y = 0; y < rows; y++)
			memcpy(&before[y * nn * bytes], &win[y * row_bytes], nn * bytes);
		const int draw = range(0, 3);		// None, a few pixels, a rectangle, most
		for (int y = 0; y < rows; y++)
			for (int x = 0; x < nn; x++) {
				const bool hit = draw == 1 ? range(0, 40) == 0 : draw == 2 ? (y > rows / 3 && x < nn / 2) : draw == 3 ? range(0, 3) != 0 : false;
				if (!hit)
					continue;
				uint8_t *d = &win[y * row_bytes + x * bytes];
				if (range(0, 5) == 0)
					continue;				// The value it had
				const int byte = range(0, bytes - 1);
				d[byte] ^= 1 << range(0, 7);
			}
		std::vector<uint8_t> e = win;
		const gl_pixels::Writer wr(bytes, ramp_kind ? &ramp_used[0][0] : NULL);
		std::vector<uint8_t> px(nn * bytes);
		size_t e_kept = 0;
		for (int y = 0; y < rows; y++) {
			wr.row(&px[0], &picture[y * w + x0], nn);
			for (int x = 0; x < nn; x++) {
				uint8_t *d = &e[y * row_bytes + x * bytes];
				if (memcmp(d, &before[(y * nn + x) * bytes], bytes) == 0)
					memcpy(d, &px[x * bytes], bytes);
				else
					e_kept++;
			}
		}
		const size_t kept = gl_pixels::merge(&picture[x0], w, nn, rows, &win[0], row_bytes, &before[0], wr, room);
		if (win != e || kept != e_kept) {
			if (bad < 5)
				printf("merge case %d differs: %d by %d of %d, %d bytes, ramp %d, drawn %d, kept %zu (%zu)\n",
					n, nn, rows, w, bytes, ramp_kind, draw, kept, e_kept);
			bad++;
		}
	}
	printf("%d merge cases, %d differ\n", cases, bad);
	return bad;
}

// The 32-bit swap-only path (no ramp), swept rather than drawn at random:
// every run length from 1 to 70 pixels, starting at each of the first four
// pixels of the picture, with row padding from 0 to 9 bytes, through a
// whole-window region, none, and a rectangle that cuts the run short on
// both sides
int check_swap()
{
	int bad = 0, cases = 0;
	std::vector<uint32_t> picture((70 + 3 + 2) * 3);	// w by 3 for the widest w (n + x0 + 2)
	for (size_t i = 0; i < picture.size(); i++)
		picture[i] = rnd();
	std::vector<uint8_t> rect;
	for (int n = 1; n <= 70; n++)
		for (int x0 = 0; x0 < 4; x0++)
			for (int pad = 0; pad < 10; pad++)
				for (int kind = 0; kind < 3; kind++) {
					const int w = n + x0 + 2, h = 3;
					gl_pixels::Rect b = {x0, 0, x0 + n, h};
					const int row_bytes = n * 4 + pad;
					int vis_size = 0;
					rect.clear();
					if (kind == 1) {
						put16(rect, 0); put16(rect, -32768); put16(rect, -32768); put16(rect, 32767); put16(rect, 32767);
						vis_size = (int)rect.size();
					} else if (kind == 2) {
						put16(rect, 0); put16(rect, 0); put16(rect, x0 + 1); put16(rect, h); put16(rect, x0 + n - 1);
						vis_size = (int)rect.size();
					}
					const uint8_t *vis = kind ? &rect[0] : NULL;
					std::vector<uint8_t> a(row_bytes * h + 16);
					for (size_t i = 0; i < a.size(); i++)
						a[i] = rnd();
					std::vector<uint8_t> e = a;
					old_put(&picture[0], w, h, b, &e[0], row_bytes, vis, vis_size, NULL, 0, 0, 0, 4, false);
					const gl_pixels::Writer wr(4, NULL);
					std::vector<uint8_t> mask;
					gl_pixels::put(&picture[0], w, h, b, &a[0], row_bytes, vis, vis_size, NULL, 0, 0, 0, wr, mask);
					cases++;
					if (a != e) {
						if (bad < 5)
							printf("swap case: run %d from %d, pad %d, region kind %d differs\n", n, x0, pad, kind);
						bad++;
					}
				}
	printf("%d swap cases, %d differ\n", cases, bad);
	return bad;
}

void timing()
{
	const int w = 1024, h = 768, frames = 20;
	std::vector<uint32_t> picture(w * h);
	for (size_t i = 0; i < picture.size(); i++)
		picture[i] = rnd();
	std::vector<uint8_t> fb(w * h * 4), mask;
	std::vector<uint8_t> vis;
	put16(vis, 10); put16(vis, 0); put16(vis, 0); put16(vis, h); put16(vis, w);
	const gl_pixels::Rect b = {0, 0, w, h};
	for (int c = 0; c < 3; c++)
		for (int v = 0; v < 256; v++)
			ramp_used[c][v] = 16 + v * 239 / 255;
	for (int g = 0; g < 2; g++)
		for (int bytes = 4; bytes >= 2; bytes -= 2) {
			auto t0 = std::chrono::steady_clock::now();
			for (int i = 0; i < frames; i++)
				old_put(&picture[0], w, h, b, &fb[0], w * bytes, &vis[0], 10, NULL, 0, 0, 0, bytes, g != 0);
			auto t1 = std::chrono::steady_clock::now();
			for (int i = 0; i < frames; i++) {
				const gl_pixels::Writer wr(bytes, g ? &ramp_used[0][0] : NULL);
				gl_pixels::put(&picture[0], w, h, b, &fb[0], w * bytes, &vis[0], 10, NULL, 0, 0, 0, wr, mask);
			}
			auto t2 = std::chrono::steady_clock::now();
			const double old_ms = std::chrono::duration<double, std::milli>(t1 - t0).count() / frames;
			const double new_ms = std::chrono::duration<double, std::milli>(t2 - t1).count() / frames;
			printf("%d bits, %s: %.2f ms a frame before, %.2f ms now\n", bytes * 8, g ? "through a ramp" : "no ramp", old_ms, new_ms);
		}

	// The merge of a window nothing drew on, and the copy a swap takes first
	std::vector<uint8_t> before(w * h * 4), room;
	const gl_pixels::Writer wr(4, NULL);
	double copy_ms = 0, merge_ms = 0;
	for (int i = 0; i < frames; i++) {
		auto t0 = std::chrono::steady_clock::now();
		memcpy(&before[0], &fb[0], w * h * 4);
		auto t1 = std::chrono::steady_clock::now();
		gl_pixels::merge(&picture[0], w, w, h, &fb[0], w * 4, &before[0], wr, room);
		auto t2 = std::chrono::steady_clock::now();
		copy_ms += std::chrono::duration<double, std::milli>(t1 - t0).count();
		merge_ms += std::chrono::duration<double, std::milli>(t2 - t1).count();
	}
	printf("32 bits, no ramp: %.2f ms a frame for the copy at the swap, %.2f ms for the merge\n",
		copy_ms / frames, merge_ms / frames);
}

// --- glDrawPixels and glBitmap images, from hand-worked values ---

int check_raster()
{
	using namespace gl_pixels;
	int bad = 0;
	auto expect = [&](const char *what, uint32_t got, uint32_t want) {
		if (got != want) {
			printf("raster %s: got %08x, want %08x\n", what, got, want);
			bad++;
		}
	};
	uint32_t out[16];

	const uint8_t rgb[3] = {255, 0, 0};
	raster_unpack(rgb, 1, 1, 3, RASTER_RGB, RASTER_UNSIGNED_BYTE, false, out);
	expect("RGB ubyte", out[0], 0xffff0000);

	const uint8_t bgra[4] = {10, 20, 30, 40};
	raster_unpack(bgra, 1, 1, 4, RASTER_BGRA, RASTER_UNSIGNED_BYTE, false, out);
	expect("BGRA ubyte", out[0], 0x281e140a);

	const uint8_t rgba[4] = {1, 2, 3, 4};
	raster_unpack(rgba, 1, 1, 4, RASTER_RGBA, RASTER_UNSIGNED_BYTE, true, out);
	expect("RGBA ubyte (swap ignored)", out[0], 0x04010203);

	// 5_6_5, big-endian in guest memory
	const uint8_t red565[2] = {0xf8, 0x00}, green565[2] = {0x07, 0xe0}, blue565[2] = {0x00, 0x1f};
	raster_unpack(red565, 1, 1, 2, RASTER_RGB, RASTER_UNSIGNED_SHORT_565, false, out);
	expect("565 red", out[0], 0xffff0000);
	raster_unpack(green565, 1, 1, 2, RASTER_RGB, RASTER_UNSIGNED_SHORT_565, false, out);
	expect("565 green", out[0], 0xff00ff00);
	raster_unpack(blue565, 1, 1, 2, RASTER_RGB, RASTER_UNSIGNED_SHORT_565, false, out);
	expect("565 blue", out[0], 0xff0000ff);
	// Swapped bytes {0x00, 0xf8} are the value 0xf800, red
	const uint8_t swapped_red[2] = {0x00, 0xf8};
	raster_unpack(swapped_red, 1, 1, 2, RASTER_RGB, RASTER_UNSIGNED_SHORT_565, true, out);
	expect("565 swapped red", out[0], 0xffff0000);

	// 4_4_4_4: 0x1234 is 1, 2, 3, 4 in four nibbles
	const uint8_t v4444[2] = {0x12, 0x34};
	raster_unpack(v4444, 1, 1, 2, RASTER_RGBA, RASTER_UNSIGNED_SHORT_4444, false, out);
	expect("4444 RGBA", out[0], 0x44112233);
	raster_unpack(v4444, 1, 1, 2, RASTER_BGRA, RASTER_UNSIGNED_SHORT_4444, false, out);
	expect("4444 BGRA", out[0], 0x44332211);

	// 5_5_5_1: 0x0800 is red 1 (scaled to 8), 0xffff all white and opaque, 0x0001 only alpha
	const uint8_t v5551a[2] = {0x08, 0x00}, v5551b[2] = {0xff, 0xff}, v5551c[2] = {0x00, 0x01};
	raster_unpack(v5551a, 1, 1, 2, RASTER_RGBA, RASTER_UNSIGNED_SHORT_5551, false, out);
	expect("5551 red 1", out[0], 0x00080000);
	raster_unpack(v5551b, 1, 1, 2, RASTER_RGBA, RASTER_UNSIGNED_SHORT_5551, false, out);
	expect("5551 white", out[0], 0xffffffff);
	raster_unpack(v5551c, 1, 1, 2, RASTER_RGBA, RASTER_UNSIGNED_SHORT_5551, false, out);
	expect("5551 alpha only", out[0], 0xff000000);

	// Rows are row_bytes apart: two pixels of 5_6_5 in rows padded to 4 bytes
	const uint8_t rows[8] = {0xf8, 0x00, 0, 0, 0x07, 0xe0, 0, 0};
	raster_unpack(rows, 1, 2, 4, RASTER_RGB, RASTER_UNSIGNED_SHORT_565, false, out);
	expect("565 row 0", out[0], 0xffff0000);
	expect("565 row 1", out[1], 0xff00ff00);

	// Bitmaps: 10 bits in a row of 2 bytes, most significant bit first
	const uint8_t bits[4] = {0xa0, 0x40, 0x01, 0x80};
	uint8_t cov[20];
	bitmap_unpack(bits, 10, 2, 2, 0, false, cov);
	const uint8_t want0[10] = {1, 0, 1, 0, 0, 0, 0, 0, 0, 1}, want1[10] = {0, 0, 0, 0, 0, 0, 0, 1, 1, 0};
	for (int x = 0; x < 10; x++) {
		if (cov[x] != want0[x]) { printf("bitmap row 0 bit %d: %d\n", x, cov[x]); bad++; }
		if (cov[10 + x] != want1[x]) { printf("bitmap row 1 bit %d: %d\n", x, cov[10 + x]); bad++; }
	}
	// Least significant bit first: row 0 is 0xa0 then 0x40, so pixels 5 and 7 (and 9 is clear);
	// row 1 is 0x01 then 0x80, so only pixel 0
	bitmap_unpack(bits, 10, 2, 2, 0, true, cov);
	const uint8_t lsb0[10] = {0, 0, 0, 0, 0, 1, 0, 1, 0, 0}, lsb1[10] = {1, 0, 0, 0, 0, 0, 0, 0, 0, 0};
	bool lsb_ok = true;
	for (int x = 0; x < 10; x++)
		lsb_ok = lsb_ok && cov[x] == lsb0[x] && cov[10 + x] == lsb1[x];
	if (!lsb_ok) {
		printf("bitmap lsb first: wrong bits\n");
		bad++;
	}
	// Skipping 2 bits starts at bit 2: 0xa0 has bit 2 set, bit 3 clear
	bitmap_unpack(bits, 2, 1, 2, 2, false, cov);
	if (cov[0] != 1 || cov[1] != 0) {
		printf("bitmap skip 2: %d %d\n", cov[0], cov[1]);
		bad++;
	}
	return bad;
}

}	// namespace

int main(int argc, char **argv)
{
	const int cases = argc > 1 ? atoi(argv[1]) : 20000;
	const int bad = check(cases) + check_merge(cases) + check_swap() + check_raster();
	timing();
	return bad ? 1 : 0;
}
