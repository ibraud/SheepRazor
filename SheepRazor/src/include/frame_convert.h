/*
 *  frame_convert.h - Guest frame rows into the host's 32-bit pixels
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
 *  One row at a time, into host words 0xAARRGGBB. Each gives the pixels
 *  SDL_BlitSurface gives for the same surfaces (RGB565 or INDEX8 into
 *  ARGB8888), which these replace on the way to the screen: tests/frame
 *  checks that. Source and destination must not overlap.
 *
 *  Header only and without SDL, so that the test can build it alone.
 */

#ifndef FRAME_CONVERT_H
#define FRAME_CONVERT_H

#include <stdint.h>
#include <string.h>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define FRAME_CONVERT_NEON 1
#endif

#if defined(__LITTLE_ENDIAN__) || defined(_WIN32) || (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
#define FRAME_CONVERT_LE 1
#endif

#if defined(__GNUC__) || defined(__clang__)
#define FRAME_CONVERT_RESTRICT __restrict__
#elif defined(_MSC_VER)
#define FRAME_CONVERT_RESTRICT __restrict
#else
#define FRAME_CONVERT_RESTRICT
#endif

namespace frame_convert {

// One pixel of Thousands as the host keeps it (RRRRRGGG GGGBBBBB in a host
// word), as SDL widens it: each field's top bits repeated below it
static inline uint32_t rgb565_pixel(uint32_t v)
{
	const uint32_t r = (v >> 11) & 0x1f, g = (v >> 5) & 0x3f, b = v & 0x1f;
	return 0xff000000 | ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
}

// w pixels of RGB565 in host byte order
static inline void rgb565_row(uint32_t *FRAME_CONVERT_RESTRICT d, const uint16_t *FRAME_CONVERT_RESTRICT s, int w)
{
	int x = 0;
#if FRAME_CONVERT_NEON && FRAME_CONVERT_LE
	// 16 pixels at a time, on their low and high bytes
	const uint8x16_t alpha = vdupq_n_u8(0xff);
	for (; x + 16 <= w; x += 16) {
		const uint8x16x2_t v = vld2q_u8((const uint8_t *)(s + x));	// val[0]: GGGBBBBB, val[1]: RRRRRGGG
		const uint8x16_t b5 = vshlq_n_u8(v.val[0], 3);				// BBBBB000
		const uint8x16_t g6 = vorrq_u8(vshlq_n_u8(v.val[1], 5), vandq_u8(vshrq_n_u8(v.val[0], 3), vdupq_n_u8(0x1c)));	// GGGGGG00
		const uint8x16_t r5 = vandq_u8(v.val[1], vdupq_n_u8(0xf8));	// RRRRR000
		uint8x16x4_t o;
		o.val[0] = vorrq_u8(b5, vshrq_n_u8(b5, 5));
		o.val[1] = vorrq_u8(g6, vshrq_n_u8(g6, 6));
		o.val[2] = vorrq_u8(r5, vshrq_n_u8(r5, 5));
		o.val[3] = alpha;
		vst4q_u8((uint8_t *)(d + x), o);
	}
#endif
	for (; x < w; x++)
		d[x] = rgb565_pixel(s[x]);
}

// w pixels of 256 colours, lut being each index's host word. Eight indices
// are read at once and the words stored in pairs: about twice as fast as a
// lookup per pixel on Apple silicon, where a table lookup in vector
// registers (TBL over four tables) was no faster than that
static inline void index8_row(uint32_t *FRAME_CONVERT_RESTRICT d, const uint8_t *FRAME_CONVERT_RESTRICT s,
	const uint32_t *FRAME_CONVERT_RESTRICT lut, int w)
{
	int x = 0;
#if FRAME_CONVERT_LE
	for (; x + 8 <= w; x += 8) {
		uint64_t v;
		memcpy(&v, s + x, 8);
		const uint64_t p0 = lut[v & 255] | (uint64_t)lut[(v >> 8) & 255] << 32;
		const uint64_t p1 = lut[(v >> 16) & 255] | (uint64_t)lut[(v >> 24) & 255] << 32;
		const uint64_t p2 = lut[(v >> 32) & 255] | (uint64_t)lut[(v >> 40) & 255] << 32;
		const uint64_t p3 = lut[(v >> 48) & 255] | (uint64_t)lut[v >> 56] << 32;
		memcpy(d + x, &p0, 8);
		memcpy(d + x + 2, &p1, 8);
		memcpy(d + x + 4, &p2, 8);
		memcpy(d + x + 6, &p3, 8);
	}
#endif
	for (; x < w; x++)
		d[x] = lut[s[x]];
}

// w pixels of Millions as the guest has them (bytes A R G B) into host
// words on a little-endian host: the bytes of each word turned round. With
// the pointers known not to overlap the compiler makes vector code of it
static inline void swap32_row(uint32_t *FRAME_CONVERT_RESTRICT d, const uint32_t *FRAME_CONVERT_RESTRICT s, int w)
{
	for (int x = 0; x < w; x++) {
		const uint32_t v = s[x];
		d[x] = v >> 24 | ((v >> 8) & 0xff00) | ((v << 8) & 0xff0000) | v << 24;
	}
}

}

#endif
