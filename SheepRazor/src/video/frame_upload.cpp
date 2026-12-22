/*
 *  frame_upload.cpp - The frame's 32-bit pixels on their way into a texture
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include "frame_upload.h"
#include "frame_convert.h"

#include <string.h>

#define RESTRICT FRAME_CONVERT_RESTRICT

namespace frame_upload {

static void clear_rect(const Rect &r, uint8_t *dst, int dst_pitch)
{
	for (int y = 0; y < r.h; y++)
		memset(dst + (size_t)y * dst_pitch, 0, (size_t)r.w * 4);
}

// Through the gamma ramp
static void ramp_rect(const Source &src, const Rect &r, uint8_t *dst, int dst_pitch, const uint8_t *mask, int mask_stride)
{
	const bool swap = src.guest_order;
	const gamma_ramp::Ramp &ramp = *src.ramp;
	for (int y = 0; y < r.h; y++) {
		const uint32_t *RESTRICT s = (const uint32_t *)(src.pixels + (size_t)(r.y + y) * src.pitch) + r.x;
		uint32_t *RESTRICT d = (uint32_t *)(dst + (size_t)y * dst_pitch);
		const uint8_t *m = mask ? mask + (size_t)(r.y + y) * mask_stride + r.x : NULL;
		for (int x = 0; x < r.w; x++) {
			const uint32_t g = ramp.apply(swap ? __builtin_bswap32(s[x]) : s[x]);
			d[x] = m ? g & (uint32_t)-(int32_t)(m[x] != 0) : g;
		}
	}
}

// One row of the frame with the mask applied. The copy and the mask in one
// pass with no branch in it, which the compiler makes vector code of: 3.5
// times as fast as a copy followed by a pass with a test for each pixel
static inline void masked_row(uint32_t *RESTRICT d, const uint32_t *RESTRICT s, const uint8_t *RESTRICT m, int w, bool swap)
{
	if (swap)
		for (int x = 0; x < w; x++)
			d[x] = (__builtin_bswap32(s[x]) | 0xff000000) & (uint32_t)-(int32_t)(m[x] != 0);
	else
		for (int x = 0; x < w; x++)
			d[x] = (s[x] | 0xff000000) & (uint32_t)-(int32_t)(m[x] != 0);
}

static void masked_rect(const Source &src, const Rect &r, uint8_t *dst, int dst_pitch, const uint8_t *mask, int mask_stride)
{
	const uint32_t *srcPixels = (const uint32_t *)(src.pixels + r.y * src.pitch + r.x * 4);
	uint32_t *dstPixels = (uint32_t *)dst;
	for (int y = 0; y < r.h; y++) {
		masked_row(dstPixels, srcPixels, mask + (size_t)(r.y + y) * mask_stride + r.x, r.w, src.guest_order);
		srcPixels += src.pitch >> 2;
		dstPixels += dst_pitch >> 2;
	}
}

static void plain_rect(const Source &src, const Rect &r, uint8_t *dst, int dst_pitch)
{
	const uint32_t *srcPixels = (const uint32_t *)(src.pixels + r.y * src.pitch + r.x * 4);
	uint32_t *dstPixels = (uint32_t *)dst;
	if (src.guest_order)
		for (int y = 0; y < r.h; y++) {
			frame_convert::swap32_row(dstPixels, srcPixels, r.w);	// Vector code, which the loop written here was not
			srcPixels += src.pitch >> 2;
			dstPixels += dst_pitch >> 2;
		}
	else
		for (int y = 0; y < r.h; y++) {
			memcpy(dstPixels, srcPixels, r.w << 2);
			srcPixels += src.pitch >> 2;
			dstPixels += dst_pitch >> 2;
		}
}

void copy_rect(const Source &src, const Rect &r, uint8_t *dst, int dst_pitch, const uint8_t *mask, int mask_stride)
{
	if (!src.masked)
		mask = NULL;
	if (src.masked && !mask)
		clear_rect(r, dst, dst_pitch);			// No mask: nothing of the guest shows
	else if (src.ramp)
		ramp_rect(src, r, dst, dst_pitch, mask, mask_stride);
	else if (mask)
		masked_rect(src, r, dst, dst_pitch, mask, mask_stride);
	else
		plain_rect(src, r, dst, dst_pitch);
}

int Turns::write(const Rect &r, int w, int h, Rect out[2])
{
	int n = 0;
	if (whole[next]) {
		out[n++] = Rect{0, 0, w, h};
		whole[next] = false;
	} else if (last.empty() || r.holds(last))
		out[n++] = r;
	else if (last.holds(r))
		out[n++] = last;
	else {
		// What the last present wrote into the other one, then this
		// present's rectangle
		out[n++] = last;
		out[n++] = r;
	}
	last = r;
	next ^= 1;
	return n;
}

}
