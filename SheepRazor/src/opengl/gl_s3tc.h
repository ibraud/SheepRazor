/*
 *  gl_s3tc.h - S3TC texture images: to pixels and back
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver. GNU General Public License, version 2 or later.
 *
 *  The four formats of EXT_texture_compression_s3tc (DXT1 with and without
 *  its one bit of alpha, DXT3 and DXT5), as that extension's text lays them
 *  out: an image is blocks of 4 by 4 texels, row by row from the image's
 *  first row, each of 8 bytes (DXT1) or 16, with its 16-bit colours and its
 *  code bits least significant byte first. Pixels here are 0xAARRGGBB.
 *
 *  Pure arithmetic with no OpenGL state, so that tests/opengl can check it
 *  alone. The GPU draws the pixels decode() makes; the bytes are kept for
 *  glGetCompressedTexImageARB.
 */

#ifndef GL_S3TC_H
#define GL_S3TC_H

#include <stdint.h>
#include <stddef.h>

namespace gl {
namespace s3tc {

enum { RGB_DXT1 = 0x83F0, RGBA_DXT1 = 0x83F1, RGBA_DXT3 = 0x83F2, RGBA_DXT5 = 0x83F3 };

inline bool is_format(uint32_t format)
{
	return format >= RGB_DXT1 && format <= RGBA_DXT5;
}

inline int block_bytes(uint32_t format)
{
	return format == RGBA_DXT3 || format == RGBA_DXT5 ? 16 : 8;
}

// The bytes of an image of w by h texels
inline size_t image_bytes(uint32_t format, int w, int h)
{
	return (size_t)((w + 3) / 4) * ((h + 3) / 4) * block_bytes(format);
}

// A 16-bit colour (5 bits of red, 6 of green, 5 of blue) as 0x00RRGGBB
inline uint32_t from_565(uint32_t c)
{
	const uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
	return (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
}

inline uint32_t to_565(uint32_t rgb)
{
	const uint32_t r = (rgb >> 16) & 255, g = (rgb >> 8) & 255, b = rgb & 255;
	return ((r * 31 + 127) / 255) << 11 | ((g * 63 + 127) / 255) << 5 | ((b * 31 + 127) / 255);
}

// a * (n - k) / n + b * k / n for each of red, green and blue, to the nearest
inline uint32_t mix(uint32_t a, uint32_t b, int k, int n)
{
	uint32_t out = 0;
	for (int s = 0; s < 24; s += 8) {
		const uint32_t x = (a >> s) & 255, y = (b >> s) & 255;
		out |= ((x * (n - k) + y * k + n / 2) / n) << s;
	}
	return out;
}

// The four colours a colour block's codes stand for, alpha included.
// 'three' allows the mode of three colours and black (DXT1 only), where
// the fourth is transparent in the format with alpha.
inline void palette(uint32_t c0, uint32_t c1, bool three, bool alpha, uint32_t *p)
{
	const uint32_t a = from_565(c0), b = from_565(c1);
	p[0] = 0xff000000 | a;
	p[1] = 0xff000000 | b;
	if (c0 > c1 || !three) {
		p[2] = 0xff000000 | mix(a, b, 1, 3);
		p[3] = 0xff000000 | mix(a, b, 2, 3);
	} else {
		p[2] = 0xff000000 | mix(a, b, 1, 2);
		p[3] = alpha ? 0 : 0xff000000;
	}
}

// The eight alphas a DXT5 block's codes stand for
inline void alphas(uint32_t a0, uint32_t a1, uint32_t *p)
{
	p[0] = a0;
	p[1] = a1;
	if (a0 > a1)
		for (int k = 1; k < 7; k++)
			p[k + 1] = (a0 * (7 - k) + a1 * k + 3) / 7;
	else {
		for (int k = 1; k < 5; k++)
			p[k + 1] = (a0 * (5 - k) + a1 * k + 2) / 5;
		p[6] = 0;
		p[7] = 255;
	}
}

// One block's 16 texels, the first row first
inline void decode_block(const uint8_t *b, uint32_t format, uint32_t *out)
{
	const uint8_t *colour = block_bytes(format) == 16 ? b + 8 : b;
	uint32_t p[4];
	palette(colour[0] | colour[1] << 8, colour[2] | colour[3] << 8, block_bytes(format) == 8, format == RGBA_DXT1, p);
	for (int i = 0; i < 16; i++)
		out[i] = p[(colour[4 + i / 4] >> (2 * (i % 4))) & 3];
	if (format == RGBA_DXT3) {
		for (int i = 0; i < 16; i++) {
			const uint32_t a = (b[i / 2] >> (4 * (i % 2))) & 15;
			out[i] = (out[i] & 0xffffff) | (a << 4 | a) << 24;
		}
	} else if (format == RGBA_DXT5) {
		uint32_t a[8];
		alphas(b[0], b[1], a);
		uint64_t codes = 0;
		for (int k = 0; k < 6; k++)
			codes |= (uint64_t)b[2 + k] << (8 * k);
		for (int i = 0; i < 16; i++)
			out[i] = (out[i] & 0xffffff) | a[(codes >> (3 * i)) & 7] << 24;
	}
}

// An image of w by h texels from its blocks. Texels of the last blocks
// that are beyond the image are left out.
inline void decode(const uint8_t *data, uint32_t format, int w, int h, uint32_t *out)
{
	const int n = block_bytes(format);
	for (int by = 0; by < h; by += 4)
		for (int bx = 0; bx < w; bx += 4, data += n) {
			uint32_t t[16];
			decode_block(data, format, t);
			for (int y = by; y < by + 4 && y < h; y++)
				for (int x = bx; x < bx + 4 && x < w; x++)
					out[(size_t)y * w + x] = t[(y - by) * 4 + (x - bx)];
		}
}

inline int distance(uint32_t a, uint32_t b)
{
	int d = 0;
	for (int s = 0; s < 24; s += 8) {
		const int x = (int)((a >> s) & 255) - (int)((b >> s) & 255);
		d += x * x;
	}
	return d;
}

// A colour block for 16 texels: its two colours are the two texels
// furthest apart, and each texel takes the nearest of the four colours
// they make. 'skip' marks texels that take no part (bit i for texel i):
// with it the block has three colours, and those texels the fourth code.
inline void encode_colours(const uint32_t *t, uint32_t skip, uint8_t *b)
{
	int first = -1, far_a = 0, far_b = 0, furthest = -1;
	for (int i = 0; i < 16; i++) {
		if (skip & (1u << i))
			continue;
		if (first < 0)
			first = far_a = far_b = i;
		for (int j = i + 1; j < 16; j++)
			if (!(skip & (1u << j)) && distance(t[i], t[j]) > furthest) {
				furthest = distance(t[i], t[j]);
				far_a = i;
				far_b = j;
			}
	}
	uint32_t c0 = to_565(t[far_a]), c1 = to_565(t[far_b]);
	// Four colours where the first is the greater, three where it is not
	if (skip ? c0 > c1 : c0 < c1) {
		const uint32_t s = c0;
		c0 = c1;
		c1 = s;
	}
	uint32_t p[4];
	palette(c0, c1, skip != 0, false, p);
	const int colours = skip || c0 == c1 ? 3 : 4;
	b[0] = (uint8_t)c0; b[1] = (uint8_t)(c0 >> 8);
	b[2] = (uint8_t)c1; b[3] = (uint8_t)(c1 >> 8);
	b[4] = b[5] = b[6] = b[7] = 0;
	for (int i = 0; i < 16; i++) {
		int code = 3;
		if (!(skip & (1u << i))) {
			code = 0;
			for (int k = 1; k < colours; k++)
				if (distance(t[i], p[k]) < distance(t[i], p[code]))
					code = k;
		}
		b[4 + i / 4] |= (uint8_t)(code << (2 * (i % 4)));
	}
}

// One block from 16 texels, the first row first
inline void encode_block(const uint32_t *t, uint32_t format, uint8_t *b)
{
	if (format == RGB_DXT1) {
		// Where its two colours come out alike the block reads as three
		// colours and black: no texel is given the fourth code then
		encode_colours(t, 0, b);
		return;
	}
	if (format == RGBA_DXT1) {
		// Alpha under a half is the transparent code
		uint32_t skip = 0;
		for (int i = 0; i < 16; i++)
			if ((t[i] >> 24) < 128)
				skip |= 1u << i;
		if (skip == 0xffff) {
			for (int i = 0; i < 4; i++)
				b[i] = 0;
			for (int i = 4; i < 8; i++)
				b[i] = 0xff;
		} else
			encode_colours(t, skip, b);
		return;
	}
	if (format == RGBA_DXT3) {
		for (int i = 0; i < 8; i++)
			b[i] = 0;
		for (int i = 0; i < 16; i++)
			b[i / 2] |= (uint8_t)((((t[i] >> 24) * 15 + 127) / 255) << (4 * (i % 2)));
	} else {
		// The greatest and the least alpha, and six between them
		uint32_t hi = 0, lo = 255;
		for (int i = 0; i < 16; i++) {
			const uint32_t a = t[i] >> 24;
			if (a > hi) hi = a;
			if (a < lo) lo = a;
		}
		uint32_t a[8];
		alphas(hi, lo, a);
		uint64_t codes = 0;
		for (int i = 0; i < 16; i++) {
			const int want = (int)(t[i] >> 24);
			int code = 0;
			for (int k = 1; k < 8 && hi > lo; k++) {
				const int d = (int)a[k] - want, e = (int)a[code] - want;
				if (d * d < e * e)
					code = k;
			}
			codes |= (uint64_t)code << (3 * i);
		}
		b[0] = (uint8_t)hi;
		b[1] = (uint8_t)lo;
		for (int k = 0; k < 6; k++)
			b[2 + k] = (uint8_t)(codes >> (8 * k));
	}
	// In these two the colour block has four colours whichever of its two is the greater
	encode_colours(t, 0, b + 8);
}

// The blocks of an image of w by h texels. A block that reaches beyond the
// image repeats the image's last column and row there.
inline void encode(const uint32_t *image, uint32_t format, int w, int h, uint8_t *data)
{
	const int n = block_bytes(format);
	for (int by = 0; by < h; by += 4)
		for (int bx = 0; bx < w; bx += 4, data += n) {
			uint32_t t[16];
			for (int y = 0; y < 4; y++)
				for (int x = 0; x < 4; x++) {
					const int sx = bx + x < w ? bx + x : w - 1, sy = by + y < h ? by + y : h - 1;
					t[y * 4 + x] = image[(size_t)sy * w + sx];
				}
			encode_block(t, format, data);
		}
}

}	// namespace s3tc
}	// namespace gl

#endif
