/*
 *  rave_formats.h - RAVE's pixel types: which there are, and how a row of
 *                   each is read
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
 *  One table says, for each of RAVE's pixel types, whether a texture or
 *  bitmap may have it, whether a draw context can draw into memory of it,
 *  and how its pixels become 0xAARRGGBB. Rows are read from host memory as
 *  the guest stores them, big-endian.
 *
 *  Header only, with nothing of the emulator in it, so that tests/rave can
 *  check every type.
 */

#ifndef RAVE_FORMATS_H
#define RAVE_FORMATS_H

#include <stdint.h>
#include <stddef.h>

namespace rave {

enum {	// Pixel types (RAVE.h's TQAImagePixelType)
	Px_Alpha1 = 0, Px_RGB16 = 1, Px_ARGB16 = 2, Px_RGB32 = 3, Px_ARGB32 = 4, Px_CL4 = 5, Px_CL8 = 6,
	Px_RGB8_332 = 9, Px_ARGB16_4444 = 10, Px_ACL16_88 = 11, Px_I8 = 12, Px_AI16_88 = 13,
	Px_COUNT = 14
};

struct PixelFormat {
	// Reads w pixels of a row as 0xAARRGGBB and returns all of them ANDed
	// together: its top byte is 0xff if every pixel is opaque. NULL for
	// the colour-table types, and for a type that images cannot have.
	uint32_t (*read_row)(const uint8_t *row, int w, uint32_t *argb);
	int index_bits;			// Colour-table types: bits a pixel, read with read_index_row(); else 0
	int target_bytes;		// Bytes a pixel of a draw context's memory of this type, or 0 if it cannot be one
};

namespace formats {

inline uint32_t be16(const uint8_t *p) { return ((uint32_t)p[0] << 8) | p[1]; }
inline uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
inline uint32_t argb(uint32_t a, uint32_t r, uint32_t g, uint32_t b) { return (a << 24) | (r << 16) | (g << 8) | b; }

// One pixel of each type. 5-bit channels are widened by repeating their
// top bits, 4-bit ones by 17, 3-bit ones by 255/7 and 2-bit ones by 85.
struct Rgb16 {
	static uint32_t pixel(const uint8_t *row, int x, uint32_t a)
	{
		const uint32_t p = be16(row + 2 * x);
		uint32_t r = (p >> 10) & 31, g = (p >> 5) & 31, b = p & 31;
		r = (r << 3) | (r >> 2); g = (g << 3) | (g >> 2); b = (b << 3) | (b >> 2);
		return argb(a, r, g, b);
	}
	static uint32_t get(const uint8_t *row, int x) { return pixel(row, x, 255); }
};
struct Argb16 {
	static uint32_t get(const uint8_t *row, int x) { return Rgb16::pixel(row, x, (row[2 * x] & 0x80) ? 255 : 0); }
};
struct Rgb32 {
	static uint32_t get(const uint8_t *row, int x) { return be32(row + 4 * x) | 0xff000000; }
};
struct Argb32 {
	static uint32_t get(const uint8_t *row, int x) { return be32(row + 4 * x); }
};
struct Argb4444 {
	static uint32_t get(const uint8_t *row, int x)
	{
		const uint32_t p = be16(row + 2 * x);
		return argb(((p >> 12) & 15) * 17, ((p >> 8) & 15) * 17, ((p >> 4) & 15) * 17, (p & 15) * 17);
	}
};
struct Rgb332 {
	static uint32_t get(const uint8_t *row, int x)
	{
		const uint32_t p = row[x];
		return argb(255, ((p >> 5) & 7) * 255 / 7, ((p >> 2) & 7) * 255 / 7, (p & 3) * 85);
	}
};
struct I8 {
	static uint32_t get(const uint8_t *row, int x) { return argb(255, row[x], row[x], row[x]); }
};
struct Ai88 {
	static uint32_t get(const uint8_t *row, int x) { return argb(row[2 * x], row[2 * x + 1], row[2 * x + 1], row[2 * x + 1]); }
};
struct Alpha1 {
	static uint32_t get(const uint8_t *row, int x) { return argb((row[x / 8] & (0x80 >> (x & 7))) ? 255 : 0, 255, 255, 255); }
};

template <class Type>
uint32_t read_row(const uint8_t *row, int w, uint32_t *out)
{
	uint32_t all = 0xffffffff;
	for (int x = 0; x < w; x++) {
		const uint32_t p = Type::get(row, x);
		out[x] = p;
		all &= p;
	}
	return all;
}

}	// namespace formats

// The format of a pixel type, or NULL if images and draw contexts cannot have it
inline const PixelFormat *pixel_format(uint32_t type)
{
	using namespace formats;
	static const PixelFormat table[Px_COUNT] = {
		/* Px_Alpha1 */		{ read_row<Alpha1>, 0, 0 },
		/* Px_RGB16 */		{ read_row<Rgb16>, 0, 2 },
		/* Px_ARGB16 */		{ read_row<Argb16>, 0, 2 },
		/* Px_RGB32 */		{ read_row<Rgb32>, 0, 4 },
		/* Px_ARGB32 */		{ read_row<Argb32>, 0, 4 },
		/* Px_CL4 */		{ NULL, 4, 0 },
		/* Px_CL8 */		{ NULL, 8, 0 },
		/* 7 */				{ NULL, 0, 0 },
		/* 8 */				{ NULL, 0, 0 },
		/* Px_RGB8_332 */	{ read_row<Rgb332>, 0, 0 },
		/* Px_ARGB16_4444 */{ read_row<Argb4444>, 0, 0 },
		/* Px_ACL16_88 */	{ NULL, 0, 0 },
		/* Px_I8 */			{ read_row<I8>, 0, 0 },
		/* Px_AI16_88 */	{ read_row<Ai88>, 0, 0 }
	};
	if (type >= Px_COUNT || (!table[type].read_row && !table[type].index_bits))
		return NULL;
	return &table[type];
}

// A row of a colour-table type as one index a pixel; bits is 4 or 8. Of a
// byte's two 4-bit pixels the high half comes first.
inline void read_index_row(const uint8_t *row, int w, int bits, uint8_t *index)
{
	for (int x = 0; x < w; x++)
		index[x] = bits == 8 ? row[x] : ((row[x / 2] >> ((x & 1) ? 0 : 4)) & 15);
}

// The pixel types, one bit each, that a draw context's memory can have
// (for_context) or that a texture or bitmap can
inline uint32_t pixel_type_mask(bool for_context)
{
	uint32_t mask = 0;
	for (uint32_t type = 0; type < Px_COUNT; type++) {
		const PixelFormat *f = pixel_format(type);
		if (f && (for_context ? f->target_bytes != 0 : true))
			mask |= 1u << type;
	}
	return mask;
}

}

#endif
