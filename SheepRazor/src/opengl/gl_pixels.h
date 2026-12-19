/*
 *  gl_pixels.h - OpenGL's picture into a guest window's pixels
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

/*
 *  The picture is host words 0xAARRGGBB. The guest's pixels are big-endian:
 *  32 bits (bytes A R G B) or 16 (x RRRRR GGGGG BBBBB). They can go through
 *  a gamma ramp on the way. Only pixels inside the window's visible region
 *  and its clip region are written. When both regions are rectangles, as
 *  they are for a window nothing covers, whole rows are copied; otherwise a
 *  mask of the regions picks the pixels.
 *
 *  Header only, and without access to guest memory, so that tests/opengl
 *  can check it against the pixel-by-pixel copy it replaced.
 */

#ifndef GL_PIXELS_H
#define GL_PIXELS_H

#include <stdint.h>
#include <string.h>
#include <vector>

// NEON for the 32-bit swap: arm64 little-endian hosts only
#if defined(__ARM_NEON) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#include <arm_neon.h>
#define GL_PIXELS_NEON 1
#else
#define GL_PIXELS_NEON 0
#endif

// SSE2 for the 32-bit swap: x86 little-endian hosts with SSE2 (x86-64 always
// has it; a 32-bit build needs -msse2)
#if !GL_PIXELS_NEON && defined(__SSE2__) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#include <emmintrin.h>
#define GL_PIXELS_SSE2 1
#else
#define GL_PIXELS_SSE2 0
#endif

namespace gl_pixels {

// A signed big-endian 16-bit value
inline int be16(const uint8_t *p)
{
	return (int16_t)(uint16_t)(p[0] << 8 | p[1]);
}

// Pixels [x0, x1) by [y0, y1)
struct Rect {
	int x0, y0, x1, y1;
};

// A QuickDraw region of 'size' bytes over the w by h pixels from (left,
// top) of its coordinates. A rectangle (or no region, rgn NULL) gives true
// and what it covers; any other shape gives false.
inline bool region_rect(const uint8_t *rgn, int size, int left, int top, int w, int h, Rect &r)
{
	r.x0 = 0; r.y0 = 0; r.x1 = w; r.y1 = h;
	if (!rgn)
		return true;
	if (size > 10)
		return false;
	const int top_r = be16(rgn + 2), left_r = be16(rgn + 4);
	const int bottom_r = be16(rgn + 6), right_r = be16(rgn + 8);
	if (left_r - left > 0) r.x0 = left_r - left;
	if (right_r - left < w) r.x1 = right_r - left;
	if (top_r - top > 0) r.y0 = top_r - top;
	if (bottom_r - top < h) r.y1 = bottom_r - top;
	return true;
}

// The region (NULL: none) as a mask over the w by h pixels from (left,
// top), ANDed into 'mask'
inline void and_region(const uint8_t *rgn, int size, int left, int top, int w, int h, std::vector<uint8_t> &mask)
{
	if (!rgn)
		return;
	const int top_r = be16(rgn + 2), left_r = be16(rgn + 4);
	const int bottom_r = be16(rgn + 6), right_r = be16(rgn + 8);
	static std::vector<uint8_t> m;
	m.assign(w * h, 0);

	// Rows y0 to y1 of the window take 'row' (w pixels)
	auto fill = [&](int y0, int y1, const uint8_t *row) {
		if (y0 < top) y0 = top;
		if (y1 > top + h) y1 = top + h;
		for (int y = y0; y < y1; y++)
			memcpy(&m[(y - top) * w], row, w);
	};

	if (size <= 10) {			// A rectangle
		std::vector<uint8_t> row(w, 0);
		const int x0 = left_r > left ? left_r - left : 0;
		const int x1 = right_r < left + w ? right_r - left : w;
		if (x0 < x1)
			memset(&row[x0], 1, x1 - x0);
		fill(top_r, bottom_r, &row[0]);
	} else {
		// Rows of (y, x x ... 0x7fff): every x toggles the row from there
		// on, and a row holds until the next y
		std::vector<uint8_t> row(w, 0);
		int p = 10;
		const int end = size;
		int y = be16(rgn + p);
		while (p + 2 <= end && y != 0x7fff) {
			p += 2;
			bool done = false;
			for (;;) {
				if (p + 2 > end) {
					done = true;
					break;
				}
				const int x = be16(rgn + p);
				p += 2;
				if (x == 0x7fff)
					break;
				for (int cx = (x - left < 0 ? 0 : x - left); cx < w; cx++)
					row[cx] ^= 1;
			}
			if (done)
				break;
			const int next_y = p + 2 <= end ? be16(rgn + p) : 0x7fff;
			fill(y, next_y == 0x7fff ? bottom_r : next_y, &row[0]);
			y = next_y;
		}
	}
	for (size_t i = 0; i < mask.size(); i++)
		mask[i] &= m[i];
}

// A host word whose bytes in memory are a b c d
inline uint32_t bytes4(uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
	const uint8_t x[4] = {a, b, c, d};
	uint32_t v;
	memcpy(&v, x, 4);
	return v;
}

inline uint16_t bytes2(uint8_t a, uint8_t b)
{
	const uint8_t x[2] = {a, b};
	uint16_t v;
	memcpy(&v, x, 2);
	return v;
}

// Rows of the picture into guest pixels of 'bytes' 2 or 4, through 'ramp'
// (red, green and blue, 256 each; NULL: none)
class Writer {
public:
	Writer(int bytes, const uint8_t *ramp) : bytes(bytes)
	{
		bool identity = true;
		if (ramp)
			for (int i = 0; i < 3 * 256; i++)
				if (ramp[i] != (i & 0xff))
					identity = false;
		swap_only = bytes == 4 && identity;
		if (swap_only)
			return;
		// Each channel's value as its bits in the guest pixel, so that a
		// pixel is the OR of its channels' entries
		for (int v = 0; v < 256; v++) {
			const int r = identity ? v : ramp[v], g = identity ? v : ramp[256 + v], b = identity ? v : ramp[512 + v];
			if (bytes == 4) {
				t32[0][v] = bytes4(v, 0, 0, 0);
				t32[1][v] = bytes4(0, r, 0, 0);
				t32[2][v] = bytes4(0, 0, g, 0);
				t32[3][v] = bytes4(0, 0, 0, b);
			} else {
				const int qr = (r >> 3) << 10, qg = (g >> 3) << 5, qb = b >> 3;
				t16[0][v] = bytes2(qr >> 8, qr);
				t16[1][v] = bytes2(qg >> 8, qg);
				t16[2][v] = bytes2(0, qb);
			}
		}
	}

	// n pixels from 'src' to 'dst'
	void row(uint8_t *dst, const uint32_t *src, int n) const
	{
		if (swap_only) {
			int i = 0;
#if GL_PIXELS_NEON
			// Little-endian host: each 32-bit lane is the pixel's bytes
			// low first, so reversing the bytes in each lane gives the
			// guest's order in memory. vst1q/vld1q take any alignment.
			for (; i + 16 <= n; i += 16) {
				const uint32x4_t a = vld1q_u32(src + i), b = vld1q_u32(src + i + 4);
				const uint32x4_t c = vld1q_u32(src + i + 8), d = vld1q_u32(src + i + 12);
				vst1q_u8(dst + 4 * i, vrev32q_u8(vreinterpretq_u8_u32(a)));
				vst1q_u8(dst + 4 * i + 16, vrev32q_u8(vreinterpretq_u8_u32(b)));
				vst1q_u8(dst + 4 * i + 32, vrev32q_u8(vreinterpretq_u8_u32(c)));
				vst1q_u8(dst + 4 * i + 48, vrev32q_u8(vreinterpretq_u8_u32(d)));
			}
			for (; i + 4 <= n; i += 4)
				vst1q_u8(dst + 4 * i, vrev32q_u8(vreinterpretq_u8_u32(vld1q_u32(src + i))));
#elif GL_PIXELS_SSE2
			// Little-endian host: in each dword, pshuflw and pshufhw with
			// 0xB1 swap its two 16-bit halves; shifting each 16-bit half's
			// bytes apart and ORing them back swaps the bytes within each
			// half. Together that is the byte reversal of the dword.
			// storeu/loadu take any alignment.
			for (; i + 4 <= n; i += 4) {
				__m128i y = _mm_loadu_si128((const __m128i *)(src + i));
				y = _mm_shufflehi_epi16(_mm_shufflelo_epi16(y, 0xB1), 0xB1);
				y = _mm_or_si128(_mm_slli_epi16(y, 8), _mm_srli_epi16(y, 8));
				_mm_storeu_si128((__m128i *)(dst + 4 * i), y);
			}
#endif
			for (; i < n; i++) {
				const uint32_t p = src[i];
				dst[4 * i] = p >> 24;
				dst[4 * i + 1] = p >> 16;
				dst[4 * i + 2] = p >> 8;
				dst[4 * i + 3] = p;
			}
		} else if (bytes == 4) {
			for (int i = 0; i < n; i++) {
				const uint32_t p = src[i];
				const uint32_t v = t32[0][p >> 24] | t32[1][(p >> 16) & 0xff] | t32[2][(p >> 8) & 0xff] | t32[3][p & 0xff];
				memcpy(dst + 4 * i, &v, 4);
			}
		} else {
			for (int i = 0; i < n; i++) {
				const uint32_t p = src[i];
				const uint16_t v = t16[0][(p >> 16) & 0xff] | t16[1][(p >> 8) & 0xff] | t16[2][p & 0xff];
				memcpy(dst + 2 * i, &v, 2);
			}
		}
	}

	int pixel_bytes() const { return bytes; }

private:
	int bytes;
	bool swap_only;					// 32 bits with no ramp: the bytes swapped
	uint32_t t32[4][256];
	uint16_t t16[3][256];
};

// The part of picture pixels 'b' (of w by h) that the visible and clip
// regions both cover, when both are rectangles (or none); false when one
// is not. The part can be empty (x0 >= x1 or y0 >= y1).
inline bool rect_part(const Rect &b, const uint8_t *vis, int vis_size, const uint8_t *clip, int clip_size,
	int left, int top, int w, int h, Rect &r)
{
	Rect v, c;
	if (!region_rect(vis, vis_size, left, top, w, h, v) || !region_rect(clip, clip_size, left, top, w, h, c))
		return false;
	r = b;
	if (r.x0 < v.x0) r.x0 = v.x0;
	if (r.x0 < c.x0) r.x0 = c.x0;
	if (r.x1 > v.x1) r.x1 = v.x1;
	if (r.x1 > c.x1) r.x1 = c.x1;
	if (r.y0 < v.y0) r.y0 = v.y0;
	if (r.y0 < c.y0) r.y0 = c.y0;
	if (r.y1 > v.y1) r.y1 = v.y1;
	if (r.y1 > c.y1) r.y1 = c.y1;
	return true;
}

// The picture (w by h) into the window's pixels: picture pixels [b.x0,
// b.x1) by [b.y0, b.y1), the part inside the pixel map, go to rows of
// 'row_bytes' from 'dst', where the visible and clip regions (NULL: none)
// both cover them. The regions are in coordinates where the picture's
// top left is (left, top). 'mask' is room for a mask of the regions.
inline void put(const uint32_t *picture, int w, int h, const Rect &b, uint8_t *dst, int row_bytes,
	const uint8_t *vis, int vis_size, const uint8_t *clip, int clip_size, int left, int top,
	const Writer &wr, std::vector<uint8_t> &mask)
{
	const int bytes = wr.pixel_bytes();
	Rect r;
	if (rect_part(b, vis, vis_size, clip, clip_size, left, top, w, h, r)) {
		if (r.x0 >= r.x1)
			return;
		for (int y = r.y0; y < r.y1; y++)
			wr.row(dst + (y - b.y0) * row_bytes + (r.x0 - b.x0) * bytes, picture + y * w + r.x0, r.x1 - r.x0);
		return;
	}

	mask.assign(w * h, 1);
	and_region(vis, vis_size, left, top, w, h, mask);
	and_region(clip, clip_size, left, top, w, h, mask);
	for (int y = b.y0; y < b.y1; y++) {
		const uint8_t *m = &mask[y * w];
		uint8_t *d = dst + (y - b.y0) * row_bytes;
		const uint32_t *s = picture + y * w;
		int x = b.x0;
		while (x < b.x1) {
			while (x < b.x1 && !m[x])
				x++;
			const int start = x;
			while (x < b.x1 && m[x])
				x++;
			if (x > start)
				wr.row(d + (start - b.x0) * bytes, s + start, x - start);
		}
	}
}

// The picture into window pixels the guest has not drawn on since 'before'
// was taken of them: 'rows' rows of n pixels, from 'src' (rows w words
// apart) to 'dst' (rows 'row_bytes' apart) and 'before' (rows n pixels
// apart). A pixel that no longer equals its copy in 'before' was drawn by
// the guest and stays. Gives the number of pixels kept.
inline size_t merge(const uint32_t *src, int w, int n, int rows, uint8_t *dst, int row_bytes,
	const uint8_t *before, const Writer &wr, std::vector<uint8_t> &room)
{
	const int bytes = wr.pixel_bytes();
	const size_t width = (size_t)n * bytes;
	size_t kept = 0;
	for (int y = 0; y < rows; y++, src += w, dst += row_bytes, before += width) {
		if (memcmp(dst, before, width) == 0) {
			wr.row(dst, src, n);
			continue;
		}
		room.resize(width);
		uint8_t *p = &room[0];
		wr.row(p, src, n);
		if (bytes == 4) {
			for (int x = 0; x < n; x++) {
				uint32_t d, b;
				memcpy(&d, dst + 4 * x, 4);
				memcpy(&b, before + 4 * x, 4);
				if (d == b)
					memcpy(dst + 4 * x, p + 4 * x, 4);
				else
					kept++;
			}
		} else {
			for (int x = 0; x < n; x++) {
				uint16_t d, b;
				memcpy(&d, dst + 2 * x, 2);
				memcpy(&b, before + 2 * x, 2);
				if (d == b)
					memcpy(dst + 2 * x, p + 2 * x, 2);
				else
					kept++;
			}
		}
	}
	return kept;
}

}	// namespace gl_pixels

#endif
