/*
 *  gl_image.h - Pixel images as OpenGL reads and writes them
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
 *  The images of glDrawPixels, glReadPixels, glTexImage and their kin: every
 *  format with every type, glPixelStore's layout, and glPixelTransfer's
 *  scales, biases and maps. An image is unpacked into floats (red, green,
 *  blue and alpha for colours; one value for indices, depths and stencil
 *  values), goes through the transfer, and is packed the other way.
 *
 *  The guest's memory is big-endian. Where OpenGL leaves a choice (which
 *  combinations are errors, how integers are rounded, what the maps keep),
 *  this does what Apple's OpenGL 1.2.4 software renderer did on Mac OS 9.2.2,
 *  as tools/gl/mkglscript.py measured it (tests/opengl/apple-*.txt).
 *
 *  Header only, and without access to guest memory, so that tests/opengl
 *  can check it alone.
 */

#ifndef GL_IMAGE_H
#define GL_IMAGE_H

#include <math.h>
#include <stdint.h>
#include <string.h>

// Windows' headers define NO_ERROR as a macro; the name here is an enumerator
#ifdef NO_ERROR
#undef NO_ERROR
#endif

namespace gl_image {

// A number as a 32-bit integer, cut toward zero. Past the range it is the
// greatest or the least integer, and a NaN is 0, on every host: what an
// AArch64 host's conversion gives. C++ leaves those undefined, and an x86
// host gives 0x80000000 for all of them.
inline int32_t to_int32(double f)
{
	if (!(f == f))
		return 0;
	if (f >= 2147483648.0)
		return INT32_MAX;
	if (f <= -2147483648.0)
		return INT32_MIN;
	return (int32_t)f;
}

// OpenGL's numbers for formats, types and errors
enum {
	COLOR_INDEX = 0x1900, STENCIL_INDEX = 0x1901, DEPTH_COMPONENT = 0x1902, RED = 0x1903, GREEN = 0x1904,
	BLUE = 0x1905, ALPHA = 0x1906, RGB = 0x1907, RGBA = 0x1908, LUMINANCE = 0x1909, LUMINANCE_ALPHA = 0x190a,
	ABGR_EXT = 0x8000, BGR = 0x80e0, BGRA = 0x80e1,
	BYTE = 0x1400, UNSIGNED_BYTE = 0x1401, SHORT = 0x1402, UNSIGNED_SHORT = 0x1403, INT = 0x1404,
	UNSIGNED_INT = 0x1405, FLOAT = 0x1406, BITMAP = 0x1a00,
	UNSIGNED_BYTE_3_3_2 = 0x8032, UNSIGNED_SHORT_4_4_4_4 = 0x8033, UNSIGNED_SHORT_5_5_5_1 = 0x8034,
	UNSIGNED_INT_8_8_8_8 = 0x8035, UNSIGNED_INT_10_10_10_2 = 0x8036,
	UNSIGNED_BYTE_2_3_3_REV = 0x8362, UNSIGNED_SHORT_5_6_5 = 0x8363, UNSIGNED_SHORT_5_6_5_REV = 0x8364,
	UNSIGNED_SHORT_4_4_4_4_REV = 0x8365, UNSIGNED_SHORT_1_5_5_5_REV = 0x8366,
	UNSIGNED_INT_8_8_8_8_REV = 0x8367, UNSIGNED_INT_2_10_10_10_REV = 0x8368,
	NO_ERROR = 0, INVALID_ENUM = 0x500, INVALID_VALUE = 0x501, INVALID_OPERATION = 0x502
};

// glPixelStore's values for one direction
struct Store {
	int32_t alignment = 4, row_length = 0, skip_rows = 0, skip_pixels = 0;
	bool swap = false, lsb = false;
};

// glPixelMap's ten maps, in the order of their names from GL_PIXEL_MAP_I_TO_I
enum { MAP_I_TO_I, MAP_S_TO_S, MAP_I_TO_R, MAP_I_TO_G, MAP_I_TO_B, MAP_I_TO_A, MAP_R_TO_R, MAP_G_TO_G, MAP_B_TO_B, MAP_A_TO_A, MAPS };
const int MAX_MAP = 256;
struct Map {
	int size = 1;
	float f[MAX_MAP];			// Colours, 0 to 1
	int32_t i[MAX_MAP];			// Indices and stencil values (I_TO_I and S_TO_S)
	Map() { memset(f, 0, sizeof(f)); memset(i, 0, sizeof(i)); }
};
struct Maps {
	Map map[MAPS];
};

// glPixelTransfer's values
struct Transfer {
	float scale[4] = {1, 1, 1, 1}, bias[4] = {0, 0, 0, 0};		// Red, green, blue, alpha
	float depth_scale = 1, depth_bias = 0;
	int32_t index_shift = 0, index_offset = 0;
	bool map_color = false, map_stencil = false;

	// Whether colours go through unchanged
	bool plain() const
	{
		if (map_color)
			return false;
		for (int k = 0; k < 4; k++)
			if (scale[k] != 1 || bias[k] != 0)
				return false;
		return true;
	}
};

// How many values a pixel of a format has, or 0 for no format
inline int components(uint32_t format)
{
	switch (format) {
	case COLOR_INDEX: case STENCIL_INDEX: case DEPTH_COMPONENT: case RED: case GREEN: case BLUE: case ALPHA:
	case LUMINANCE:
		return 1;
	case LUMINANCE_ALPHA: return 2;
	case RGB: case BGR: return 3;
	case RGBA: case BGRA: case ABGR_EXT: return 4;
	}
	return 0;
}

// The fields of a packed type: how many, and each one's shift and width in
// the order of the format's components. n is 0 for a type that is not packed.
struct Packed {
	int n, bytes;
	uint8_t shift[4], bits[4];
};
inline Packed packed(uint32_t type)
{
	switch (type) {
	case UNSIGNED_BYTE_3_3_2: return Packed{3, 1, {5, 2, 0, 0}, {3, 3, 2, 0}};
	case UNSIGNED_BYTE_2_3_3_REV: return Packed{3, 1, {0, 3, 6, 0}, {3, 3, 2, 0}};
	case UNSIGNED_SHORT_5_6_5: return Packed{3, 2, {11, 5, 0, 0}, {5, 6, 5, 0}};
	case UNSIGNED_SHORT_5_6_5_REV: return Packed{3, 2, {0, 5, 11, 0}, {5, 6, 5, 0}};
	case UNSIGNED_SHORT_4_4_4_4: return Packed{4, 2, {12, 8, 4, 0}, {4, 4, 4, 4}};
	case UNSIGNED_SHORT_4_4_4_4_REV: return Packed{4, 2, {0, 4, 8, 12}, {4, 4, 4, 4}};
	case UNSIGNED_SHORT_5_5_5_1: return Packed{4, 2, {11, 6, 1, 0}, {5, 5, 5, 1}};
	case UNSIGNED_SHORT_1_5_5_5_REV: return Packed{4, 2, {0, 5, 10, 15}, {5, 5, 5, 1}};
	case UNSIGNED_INT_8_8_8_8: return Packed{4, 4, {24, 16, 8, 0}, {8, 8, 8, 8}};
	case UNSIGNED_INT_8_8_8_8_REV: return Packed{4, 4, {0, 8, 16, 24}, {8, 8, 8, 8}};
	case UNSIGNED_INT_10_10_10_2: return Packed{4, 4, {22, 12, 2, 0}, {10, 10, 10, 2}};
	case UNSIGNED_INT_2_10_10_10_REV: return Packed{4, 4, {0, 10, 20, 30}, {10, 10, 10, 2}};
	}
	return Packed{0, 0, {0, 0, 0, 0}, {0, 0, 0, 0}};
}

// The bytes of one value of a type (a whole pixel, for a packed type), or 0
// for no type. GL_BITMAP is 1 here; its rows are bits.
inline int type_bytes(uint32_t type)
{
	switch (type) {
	case BYTE: case UNSIGNED_BYTE: case BITMAP: return 1;
	case SHORT: case UNSIGNED_SHORT: return 2;
	case INT: case UNSIGNED_INT: case FLOAT: return 4;
	}
	return packed(type).bytes;
}

inline bool is_color(uint32_t format)
{
	return format != COLOR_INDEX && format != STENCIL_INDEX && format != DEPTH_COMPONENT;
}

// The error of a format with a type, or NO_ERROR: an unknown one of either
// is GL_INVALID_ENUM, as is GL_BITMAP with anything but indices, and a
// packed type with a format it does not go with is GL_INVALID_OPERATION
inline uint32_t check(uint32_t format, uint32_t type)
{
	// A type or a format that is none is GL_INVALID_ENUM (2.5)
	if (type_bytes(type) == 0 || components(format) == 0)
		return INVALID_ENUM;
	if (type == BITMAP)
		return format == COLOR_INDEX || format == STENCIL_INDEX ? NO_ERROR : INVALID_ENUM;
	// The types of three fields go with GL_RGB only, those of four with GL_RGBA and GL_BGRA
	const Packed p = packed(type);
	if (p.n == 3 && format != RGB)
		return INVALID_OPERATION;
	if (p.n == 4 && format != RGBA && format != BGRA)
		return INVALID_OPERATION;
	return NO_ERROR;
}

// The guest's addresses are 32 bits, so an extent of BEYOND bytes or more is
// never in its memory. The extents below stop there and cannot wrap: a
// guest's skips and row lengths can be as large as it likes.
const uint64_t BEYOND = 1ull << 32;

// a times b, or BEYOND if that is BEYOND or more; a and b below 2^63
inline uint64_t extent_mul(uint64_t a, uint64_t b)
{
	if (a == 0 || b == 0)
		return 0;
	if (a >= BEYOND || b >= BEYOND)
		return BEYOND;
	const uint64_t p = a * b;				// Below 2^64: both are below 2^32
	return p < BEYOND ? p : BEYOND;
}

// a plus b, or BEYOND if that is BEYOND or more; a and b below 2^63
inline uint64_t extent_add(uint64_t a, uint64_t b)
{
	const uint64_t s = a + b;
	return s < BEYOND ? s : BEYOND;
}

// How an image lies in memory. The extents are BEYOND for an image that
// cannot be in the guest's memory.
struct Layout {
	int n;					// Values a pixel
	int size;				// Bytes a value
	int group;				// Bytes a pixel; 0 for bitmaps
	uint64_t row_bytes;		// From one row to the next
	uint64_t skip;			// From the address given to the first row's first byte read
	int bit0;				// Bitmaps: the first bit of each row
	uint64_t bytes;			// From there to the end of the last row's last pixel
};

// The layout of a w by h image; the caller has checked the format and type,
// and that the skips and row length are not negative
inline Layout layout(const Store &st, int w, int h, uint32_t format, uint32_t type)
{
	Layout l;
	const Packed p = packed(type);
	l.n = p.n ? 1 : components(format);
	l.size = type_bytes(type);
	const uint64_t length = (uint32_t)(st.row_length > 0 ? st.row_length : w);
	const uint64_t a = (uint32_t)st.alignment;
	const uint64_t rows = (uint32_t)st.skip_rows, pixels = (uint32_t)st.skip_pixels;
	if (type == BITMAP) {
		l.group = 0;
		l.row_bytes = ((length + 7) / 8 + a - 1) / a * a;
		l.skip = extent_add(extent_mul(rows, l.row_bytes), pixels / 8);
		l.bit0 = st.skip_pixels & 7;
		l.bytes = h > 0 && w > 0 ? extent_add(extent_mul((uint32_t)(h - 1), l.row_bytes), ((uint64_t)l.bit0 + (uint32_t)w + 7) / 8) : 0;
		return l;
	}
	l.group = l.n * l.size;
	l.row_bytes = length * l.group;
	if ((uint32_t)l.size < a)
		l.row_bytes = (l.row_bytes + a - 1) / a * a;
	l.row_bytes = l.row_bytes < BEYOND ? l.row_bytes : BEYOND;
	l.skip = extent_add(extent_mul(rows, l.row_bytes), pixels * l.group);
	l.bit0 = 0;
	l.bytes = h > 0 && w > 0 ? extent_add(extent_mul((uint32_t)(h - 1), l.row_bytes), (uint64_t)(uint32_t)w * l.group) : 0;
	return l;
}

// One value of 'size' bytes: big-endian as the guest keeps it, or the other
// way round with GL_x_SWAP_BYTES
inline uint32_t get_bytes(const uint8_t *p, int size, bool swap)
{
	if (size == 1)
		return p[0];
	if (size == 2)
		return swap ? (uint32_t)(p[1] << 8 | p[0]) : (uint32_t)(p[0] << 8 | p[1]);
	return swap ? (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0]
		: (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

inline void put_bytes(uint8_t *p, int size, bool swap, uint32_t v)
{
	if (size == 1)
		p[0] = (uint8_t)v;
	else if (size == 2) {
		p[swap ? 1 : 0] = (uint8_t)(v >> 8);
		p[swap ? 0 : 1] = (uint8_t)v;
	} else
		for (int k = 0; k < 4; k++)
			p[swap ? 3 - k : k] = (uint8_t)(v >> (24 - 8 * k));
}

// A value of a type as a colour component (integers scaled to their range)
// or, with 'raw', as the number it is. A signed integer c of b bits is
// (2c + 1) / (2^b - 1) (table 2.6), which is negative for a negative one:
// the clamp after the pixel transfer makes that 0.
inline float value(const uint8_t *p, uint32_t type, bool swap, bool raw)
{
	switch (type) {
	case UNSIGNED_BYTE: return raw ? (float)p[0] : p[0] * (1.0f / 255.0f);
	case BYTE: { const int v = (int8_t)p[0]; return raw ? (float)v : (2 * v + 1) * (1.0f / 255.0f); }
	case UNSIGNED_SHORT: { const uint32_t v = get_bytes(p, 2, swap); return raw ? (float)v : v * (1.0f / 65535.0f); }
	case SHORT: { const int v = (int16_t)get_bytes(p, 2, swap); return raw ? (float)v : (2 * v + 1) * (1.0f / 65535.0f); }
	case UNSIGNED_INT: { const uint32_t v = get_bytes(p, 4, swap); return raw ? (float)v : (float)(v * (1.0 / 4294967295.0)); }
	case INT: { const int32_t v = (int32_t)get_bytes(p, 4, swap); return raw ? (float)v : (float)((2.0 * v + 1) * (1.0 / 4294967295.0)); }
	case FLOAT: { const uint32_t u = get_bytes(p, 4, swap); float f; memcpy(&f, &u, 4); return f; }
	}
	return 0;
}

// The colour of a pixel's values in a format: v has components(format) of
// them, c gets red, green, blue and alpha
inline void to_rgba(const float *v, uint32_t format, float *c)
{
	c[0] = c[1] = c[2] = 0;
	c[3] = 1;
	switch (format) {
	case RED: c[0] = v[0]; break;
	case GREEN: c[1] = v[0]; break;
	case BLUE: c[2] = v[0]; break;
	case ALPHA: c[3] = v[0]; break;
	case LUMINANCE: c[0] = c[1] = c[2] = v[0]; break;
	case LUMINANCE_ALPHA: c[0] = c[1] = c[2] = v[0]; c[3] = v[1]; break;
	case RGB: c[0] = v[0]; c[1] = v[1]; c[2] = v[2]; break;
	case BGR: c[2] = v[0]; c[1] = v[1]; c[0] = v[2]; break;
	case RGBA: c[0] = v[0]; c[1] = v[1]; c[2] = v[2]; c[3] = v[3]; break;
	case BGRA: c[2] = v[0]; c[1] = v[1]; c[0] = v[2]; c[3] = v[3]; break;
	case ABGR_EXT: c[3] = v[0]; c[2] = v[1]; c[1] = v[2]; c[0] = v[3]; break;
	}
}

// The other way: the values of a colour in a format. Luminance is the sum
// of red, green and blue, as glReadPixels makes it.
inline void from_rgba(const float *c, uint32_t format, float *v)
{
	switch (format) {
	case RED: v[0] = c[0]; break;
	case GREEN: v[0] = c[1]; break;
	case BLUE: v[0] = c[2]; break;
	case ALPHA: v[0] = c[3]; break;
	case LUMINANCE: v[0] = c[0] + c[1] + c[2]; break;
	case LUMINANCE_ALPHA: v[0] = c[0] + c[1] + c[2]; v[1] = c[3]; break;
	case RGB: v[0] = c[0]; v[1] = c[1]; v[2] = c[2]; break;
	case BGR: v[0] = c[2]; v[1] = c[1]; v[2] = c[0]; break;
	case RGBA: v[0] = c[0]; v[1] = c[1]; v[2] = c[2]; v[3] = c[3]; break;
	case BGRA: v[0] = c[2]; v[1] = c[1]; v[2] = c[0]; v[3] = c[3]; break;
	case ABGR_EXT: v[0] = c[3]; v[1] = c[2]; v[2] = c[1]; v[3] = c[0]; break;
	}
}

// One row of w pixels of a colour format into red, green, blue and alpha,
// four floats a pixel, as the image has them: not yet through the transfer
inline void unpack_color_row(const uint8_t *row, int w, uint32_t format, uint32_t type, bool swap, float *out)
{
	const Packed p = packed(type);
	if (p.n) {
		// A packed pixel is one value of its type, whose bytes are swapped as any other's (3.6.4)
		for (int x = 0; x < w; x++, row += p.bytes, out += 4) {
			const uint32_t word = get_bytes(row, p.bytes, swap);
			float v[4];
			for (int k = 0; k < p.n; k++) {
				const uint32_t max = (1u << p.bits[k]) - 1;
				v[k] = (float)((word >> p.shift[k]) & max) / (float)max;
			}
			to_rgba(v, format, out);
		}
		return;
	}
	const int n = components(format), size = type_bytes(type);
	if (format == RGBA) {
		// The values as they come, without to_rgba's copy, which an x86
		// build with SSE reads back as one 16-byte load just after four
		// 4-byte stores: a stall of some 12 cycles a pixel
		for (int i = 0; i < w * 4; i++, row += size)
			out[i] = value(row, type, swap, false);
		return;
	}
	for (int x = 0; x < w; x++, out += 4) {
		float v[4];
		for (int k = 0; k < n; k++, row += size)
			v[k] = value(row, type, swap, false);
		to_rgba(v, format, out);
	}
}

// One row of w indices, stencil values or depths, one float a pixel:
// integers as they are, depths as colours are scaled. With GL_BITMAP each
// bit is a value, from 'bit0' on, the most significant bit of a byte first
// unless 'lsb'.
inline void unpack_value_row(const uint8_t *row, int w, uint32_t format, uint32_t type, bool swap, bool lsb, int bit0, float *out)
{
	if (type == BITMAP) {
		for (int x = 0; x < w; x++) {
			const int bit = bit0 + x;
			out[x] = (float)((row[bit >> 3] >> (lsb ? bit & 7 : 7 - (bit & 7))) & 1);
		}
		return;
	}
	const int size = type_bytes(type);
	for (int x = 0; x < w; x++, row += size)
		out[x] = value(row, type, swap, format != DEPTH_COMPONENT);
}

inline float clamp01(float x)
{
	return x >= 0 ? (x > 1 ? 1 : x) : 0;		// NaN gives 0
}

// Colours through the transfer: scale and bias, the colour to colour maps
// when GL_MAP_COLOR is on, then clamped to 0 to 1. A map's entry for a
// colour is the colour times the map's size less one, rounded (3.6.5).
inline void transfer_colors(const Transfer &t, const Maps &maps, float *rgba, size_t pixels)
{
	if (t.plain()) {
		for (size_t i = 0; i < pixels * 4; i++)
			rgba[i] = clamp01(rgba[i]);
		return;
	}
	for (size_t i = 0; i < pixels; i++, rgba += 4)
		for (int k = 0; k < 4; k++) {
			float c = clamp01(rgba[k] * t.scale[k] + t.bias[k]);
			if (t.map_color) {
				const Map &m = maps.map[MAP_R_TO_R + k];
				const int at = (int)(c * (float)(m.size - 1) + 0.5f);
				c = m.f[at < m.size ? at : m.size - 1];
			}
			rgba[k] = c;
		}
}

// An index through shift and offset, in 32-bit arithmetic that wraps.
// A shift counts modulo 32.
inline int32_t shifted(const Transfer &t, float index)
{
	const int32_t i = to_int32(index);
	const int32_t s = t.index_shift >= 0 ? (int32_t)((uint32_t)i << (t.index_shift & 31))
		: i >> ((0u - (uint32_t)t.index_shift) & 31);
	return (int32_t)((uint32_t)s + (uint32_t)t.index_offset);
}

// Colour indices into colours: shift and offset, then the index to colour
// maps (and the index to index map first, when GL_MAP_COLOR is on)
inline void indices_to_colors(const Transfer &t, const Maps &maps, const float *index, size_t pixels, float *rgba)
{
	for (size_t i = 0; i < pixels; i++, rgba += 4) {
		int32_t v = shifted(t, index[i]);
		if (t.map_color)
			v = maps.map[MAP_I_TO_I].i[v & (maps.map[MAP_I_TO_I].size - 1)];
		for (int k = 0; k < 4; k++) {
			const Map &m = maps.map[MAP_I_TO_R + k];
			rgba[k] = m.f[v & (m.size - 1)];
		}
	}
}

// Stencil values through shift and offset and, when GL_MAP_STENCIL is on, their map
inline void transfer_stencil(const Transfer &t, const Maps &maps, float *value, size_t pixels)
{
	for (size_t i = 0; i < pixels; i++) {
		int32_t v = shifted(t, value[i]);
		if (t.map_stencil)
			v = maps.map[MAP_S_TO_S].i[v & (maps.map[MAP_S_TO_S].size - 1)];
		value[i] = (float)v;
	}
}

inline void transfer_depth(const Transfer &t, float *value, size_t pixels)
{
	for (size_t i = 0; i < pixels; i++)
		value[i] = clamp01(value[i] * t.depth_scale + t.depth_bias);
}

// A colour component 0 to 1 as the 8 bits a picture keeps of it: the
// nearest (2.13.9)
inline uint32_t to8(float c)
{
	return (uint32_t)(c * 255.0f + 0.5f);
}

// A colour component 0 to 1 as an integer of a type. The picture has 8
// bits a component, and Apple's makes the wider types of those 8 bits
// repeated, and the signed ones of that halved: 0x20 is 0x2020 as an
// unsigned short and 0x1010 as a short, which is table 4.7's value for the
// 8 bits to within the rounding it leaves open.
inline uint32_t color_bits(float c, uint32_t type)
{
	const uint32_t v = to8(c);
	switch (type) {
	case UNSIGNED_BYTE: return v;
	case BYTE: return v >> 1;
	case UNSIGNED_SHORT: return v * 0x101u;
	case SHORT: return v * 0x101u >> 1;
	case UNSIGNED_INT: return v * 0x01010101u;
	case INT: return v * 0x01010101u >> 1;
	case FLOAT: { uint32_t u; memcpy(&u, &c, 4); return u; }
	}
	return 0;
}

// A depth 0 to 1 as a value of a type. Apple's depths are 32-bit integers
// that it reads by way of single precision, cut off: the farthest depth
// comes out as 0xffffff00 (and 0x3f7fffff as a float, just under 1), and a
// half as 0x7fffff80. The narrower types are that integer's top bits.
inline uint32_t component_bits(float c, uint32_t type)
{
	uint32_t d = c >= 1.0f ? 0xffffffffu : (uint32_t)((double)c * 4294967295.0);
	// The 24 bits from the highest one set, which is what a float keeps
	uint32_t top = d;
	int low = 0;
	while (top >> 24) {
		top >>= 1;
		low++;
	}
	const uint32_t cut = top << low;
	switch (type) {
	case UNSIGNED_BYTE: return d >> 24;
	case BYTE: return d >> 25;
	case UNSIGNED_SHORT: return d >> 16;
	case SHORT: return d >> 17;
	case UNSIGNED_INT: return cut;
	case INT: return cut >> 1;
	case FLOAT: { const float f = (float)cut * (1.0f / 4294967296.0f); uint32_t u; memcpy(&u, &f, 4); return u; }
	}
	return 0;
}

// One row of w colours (four floats a pixel, 0 to 1) into a colour format
inline void pack_color_row(const float *rgba, int w, uint32_t format, uint32_t type, bool swap, uint8_t *row)
{
	const Packed p = packed(type);
	const int n = components(format), size = type_bytes(type);
	const bool luminance = format == LUMINANCE || format == LUMINANCE_ALPHA;
	for (int x = 0; x < w; x++, rgba += 4) {
		float v[4];
		from_rgba(rgba, format, v);
		if (p.n) {
			uint32_t word = 0;
			for (int k = 0; k < p.n; k++) {
				// The top bits of the 8 a component has; for 10, those 8 and their top 2 again
				const uint32_t v8 = to8(clamp01(v[k]));
				word |= (p.bits[k] <= 8 ? v8 >> (8 - p.bits[k]) : v8 << 2 | v8 >> 6) << p.shift[k];
			}
			put_bytes(row, p.bytes, swap, word);
			row += p.bytes;
			continue;
		}
		if (luminance && type != FLOAT) {
			// The sum of the three as integers of the type, held at the type's greatest (4.3.2)
			uint64_t sum = 0;
			for (int k = 0; k < 3; k++)
				sum += color_bits(clamp01(rgba[k]), type);
			const uint32_t max = type == UNSIGNED_BYTE ? 0xffu : type == BYTE ? 0x7fu : type == UNSIGNED_SHORT ? 0xffffu
				: type == SHORT ? 0x7fffu : type == INT ? 0x7fffffffu : 0xffffffffu;
			put_bytes(row, size, swap, sum > max ? max : (uint32_t)sum);
			row += size;
			if (n == 2) {
				put_bytes(row, size, swap, color_bits(clamp01(v[1]), type));
				row += size;
			}
			continue;
		}
		for (int k = 0; k < n; k++, row += size)
			put_bytes(row, size, swap, color_bits(clamp01(v[k]), type));
	}
}

// One row of w stencil values (integers) or depths (0 to 1) into a type.
// With GL_BITMAP a value's lowest bit is written, and the other bits of the
// row's bytes stay.
inline void pack_value_row(const float *value, int w, uint32_t format, uint32_t type, bool swap, bool lsb, int bit0, uint8_t *row)
{
	if (type == BITMAP) {
		for (int x = 0; x < w; x++) {
			const int bit = bit0 + x;
			const uint8_t mask = (uint8_t)(1 << (lsb ? bit & 7 : 7 - (bit & 7)));
			if (to_int32(value[x]) & 1)
				row[bit >> 3] |= mask;
			else
				row[bit >> 3] &= (uint8_t)~mask;
		}
		return;
	}
	const int size = type_bytes(type);
	for (int x = 0; x < w; x++, row += size) {
		uint32_t bits;
		if (format == DEPTH_COMPONENT)
			bits = component_bits(clamp01(value[x]), type);
		else if (type == FLOAT) {
			const float f = value[x];
			memcpy(&bits, &f, 4);
		} else
			bits = (uint32_t)to_int32(value[x]);
		put_bytes(row, size, swap, bits);
	}
}

// A colour as 0xAARRGGBB, and back
inline uint32_t argb(const float *c)
{
	return to8(c[3]) << 24 | to8(c[0]) << 16 | to8(c[1]) << 8 | to8(c[2]);
}

inline void from_argb(uint32_t p, float *c)
{
	// Times 1/255 in single precision, as Apple's floats come out: 240 is 0x3f70f0f2
	c[0] = (float)((p >> 16) & 255) * (1.0f / 255.0f);
	c[1] = (float)((p >> 8) & 255) * (1.0f / 255.0f);
	c[2] = (float)(p & 255) * (1.0f / 255.0f);
	c[3] = (float)(p >> 24) * (1.0f / 255.0f);
}

}	// namespace gl_image

#endif
