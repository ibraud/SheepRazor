/*
 *  rave_pixels.h - the CPU-drawn RAVE picture into guest pixels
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
 *  The picture is host words 0xAARRGGBB, w by h, at (left, top) in a guest
 *  frame of tw by th pixels with row_bytes per row. The guest's pixels are
 *  big-endian: 32 bits (bytes A R G B) or 16 (x RRRRR GGGGG BBBBB). Only
 *  the part inside the frame is written, and a clip mask (one byte a pixel,
 *  or none) picks the pixels that are written.
 *
 *  On Arm with NEON, runs of 8 pixels go through vector code: a block whose
 *  mask is all clear is skipped, one whose mask is all set is stored whole,
 *  and a mixed block, and the pixels past the last full block, go pixel by
 *  pixel. Every byte written is the same as the pixel-by-pixel result.
 *
 *  Header only, and with guest memory reached through a functor, so that
 *  tests/rave can check it against a plain loop.
 */

#ifndef RAVE_PIXELS_H
#define RAVE_PIXELS_H

#include <stdint.h>
#include <string.h>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define RAVE_PIXELS_NEON 1
#endif

// One pixel, as the guest stores it
static inline void rave_put_pixel(uint8_t *dst, uint32_t p, bool is_16)
{
	if (is_16) {
		const uint32_t q = ((p >> 9) & 0x7c00) | ((p >> 6) & 0x03e0) | ((p >> 3) & 0x001f);
		dst[0] = q >> 8; dst[1] = q;
	} else {
		dst[0] = p >> 24; dst[1] = p >> 16; dst[2] = p >> 8; dst[3] = p;
	}
}

#ifdef RAVE_PIXELS_NEON
// Eight pixels, all written
static inline void rave_put_8(uint8_t *dst, const uint32_t *src, bool is_16)
{
	const uint32x4_t lo = vld1q_u32(src), hi = vld1q_u32(src + 4);
	if (is_16) {
		const uint32x4_t m_r = vdupq_n_u32(0x7c00), m_g = vdupq_n_u32(0x03e0), m_b = vdupq_n_u32(0x001f);
		const uint32x4_t ql = vorrq_u32(vorrq_u32(vandq_u32(vshrq_n_u32(lo, 9), m_r),
			vandq_u32(vshrq_n_u32(lo, 6), m_g)), vandq_u32(vshrq_n_u32(lo, 3), m_b));
		const uint32x4_t qh = vorrq_u32(vorrq_u32(vandq_u32(vshrq_n_u32(hi, 9), m_r),
			vandq_u32(vshrq_n_u32(hi, 6), m_g)), vandq_u32(vshrq_n_u32(hi, 3), m_b));
		const uint16x8_t q = vcombine_u16(vmovn_u32(ql), vmovn_u32(qh));
		vst1q_u8(dst, vrev16q_u8(vreinterpretq_u8_u16(q)));
	} else {
		vst1q_u8(dst, vrev32q_u8(vreinterpretq_u8_u32(lo)));
		vst1q_u8(dst + 16, vrev32q_u8(vreinterpretq_u8_u32(hi)));
	}
}
#endif

// Copy the picture into the frame. host_addr(mac_address) gives the host
// address of a guest byte. color holds w * h words, clip (if not null)
// w * h bytes.
template <typename HostAddr>
void rave_present_rows(HostAddr host_addr, uint32_t base, int row_bytes, int tw, int th,
	int left, int top, int w, int h, const uint32_t *color, const uint8_t *clip, bool is_16)
{
	const int bytes_pp = is_16 ? 2 : 4;
	for (int y = 0; y < h; y++) {
		const int ty = top + y;
		if (ty < 0 || ty >= th)
			continue;
		int x0 = 0, x1 = w;
		if (left < 0) x0 = -left;
		if (left + x1 > tw) x1 = tw - left;
		if (x0 >= x1)
			continue;
		uint8_t *dst = host_addr(base + ty * row_bytes + (left + x0) * bytes_pp);
		const uint32_t *src = &color[y * w + x0];
		const uint8_t *mask = clip ? &clip[y * w + x0] : nullptr;
		const int n = x1 - x0;
		int i = 0;
#ifdef RAVE_PIXELS_NEON
		for (; i + 8 <= n; i += 8) {
			uint8_t *d = dst + i * bytes_pp;
			if (mask) {
				const uint8x8_t m = vld1_u8(mask + i);
				if (vmaxv_u8(m) == 0)
					continue;
				if (vminv_u8(m) != 0) {
					rave_put_8(d, src + i, is_16);
					continue;
				}
				// Convert all eight into a buffer, then copy the set ones
				uint8_t tmp[32];
				rave_put_8(tmp, src + i, is_16);
				if (is_16) {
					for (int k = 0; k < 8; k++)
						if (mask[i + k])
							memcpy(d + 2 * k, tmp + 2 * k, 2);
				} else {
					for (int k = 0; k < 8; k++)
						if (mask[i + k])
							memcpy(d + 4 * k, tmp + 4 * k, 4);
				}
			} else {
				rave_put_8(d, src + i, is_16);
			}
		}
#endif
		for (; i < n; i++)
			if (!mask || mask[i])
				rave_put_pixel(dst + i * bytes_pp, src[i], is_16);
	}
}

#endif
