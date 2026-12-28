/*
 *  nqd_pixels.h - the pixel work of the Native QuickDraw acceleration
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud; the row fill is
 *  SheepShaver's, (C) 1997-2008 Marc Hellwig and Christian Bauer.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

/*
 *  What gfxaccel.cpp draws, on host pointers and plain numbers: a rectangle
 *  fill, a rectangle inversion, and a copy between pixel maps of one depth
 *  in srcCopy, the other Boolean modes and transparent. Nothing here reads
 *  the guest's records, so that tests/gfxaccel can check every operation
 *  against a pixel-by-pixel reference.
 *
 *  Pixels are 1, 2 or 4 bytes (8, 16 and 32 bits) and are loaded and stored
 *  as they lie in guest memory: the operations are bitwise, or compare
 *  whole pixels, so the byte order does not matter. A colour or a constant
 *  is given the same way, as its bytes in guest memory.
 */

#ifndef NQD_PIXELS_H
#define NQD_PIXELS_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/*
 *  Rectangle filling
 */

// One row: LENGTH bytes of the pixel, which COLOR holds repeated to 32 bits.
// BPP is the pixel's bits. With UNALIGNED_PROFITABLE the words are stored
// wherever the row starts, so they go through memcpy: a store through a
// pointer to a wider type that is not aligned is undefined in C++, and the
// compiler makes the same single store of it
template< int bpp >
static inline void nqd_fill_row(uint8_t *dest, uint32_t color, uint32_t length)
{
#define FILL_1(PTR, OFS, VAL) ((uint8_t  *)(PTR))[OFS] = (VAL)
#define FILL_2(PTR, OFS, VAL) do { const uint16_t v_ = (uint16_t)(VAL); memcpy((PTR) + (OFS) * 2, &v_, 2); } while (0)
#define FILL_4(PTR, OFS, VAL) do { const uint32_t v_ = (uint32_t)(VAL); memcpy((PTR) + (OFS) * 4, &v_, 4); } while (0)
#define FILL_8(PTR, OFS, VAL) do { const uint64_t v_ = (uint64_t)(VAL); memcpy((PTR) + (OFS) * 8, &v_, 8); } while (0)

#ifndef UNALIGNED_PROFITABLE
	// Align on 16-bit boundaries
	if (bpp < 16 && (((uintptr_t)dest) & 1)) {
		FILL_1(dest, 0, color);
		dest += 1; length -= 1;
	}

	// Align on 32-bit boundaries
	if (bpp < 32 && (((uintptr_t)dest) & 2) && length >= 2) {
		FILL_2(dest, 0, color);
		dest += 2; length -= 2;
	}
#endif

	// Fill 8-byte words
	if (length >= 8) {
		const uint64_t c = (((uint64_t)color) << 32) | color;
		const int r = (length / 8) % 8;
		dest += r * 8;

		int n = ((length / 8) + 7) / 8;
		switch (r) {
		case 0: do {
				dest += 64;
				FILL_8(dest, -8, c);
		case 7: FILL_8(dest, -7, c);
		case 6: FILL_8(dest, -6, c);
		case 5: FILL_8(dest, -5, c);
		case 4: FILL_8(dest, -4, c);
		case 3: FILL_8(dest, -3, c);
		case 2: FILL_8(dest, -2, c);
		case 1: FILL_8(dest, -1, c);
				} while (--n > 0);
		}
	}

	// 32-bit cell to fill?
	if (length & 4) {
		FILL_4(dest, 0, color);
		if (bpp <= 16)
			dest += 4;
	}

	// 16-bit cell to fill?
	if (bpp <= 16 && (length & 2)) {
		FILL_2(dest, 0, color);
		if (bpp <= 8)
			dest += 2;
	}

	// 8-bit cell to fill?
	if (bpp <= 8 && (length & 1))
		FILL_1(dest, 0, color);

#undef FILL_1
#undef FILL_2
#undef FILL_4
#undef FILL_8
}

// HEIGHT rows of WIDTH pixels each, ROW_BYTES apart, of pixels of
// PIXEL_BYTES bytes. A row's length in bytes is an int: in 16 bits it
// would wrap from 8192 pixels of 4 bytes on (gfxaccel.cpp, "On widths")
static inline void nqd_fill_rect(uint8_t *dest, int row_bytes, int pixel_bytes, int width, int height, uint32_t color)
{
	const int row_length = width * pixel_bytes;
	switch (pixel_bytes) {
	case 1:
		for (int i = 0; i < height; i++) {
			memset(dest, color, row_length);
			dest += row_bytes;
		}
		break;
	case 2:
		for (int i = 0; i < height; i++) {
			nqd_fill_row<16>(dest, color, row_length);
			dest += row_bytes;
		}
		break;
	case 4:
		for (int i = 0; i < height; i++) {
			nqd_fill_row<32>(dest, color, row_length);
			dest += row_bytes;
		}
		break;
	}
}


/*
 *  The transfer modes drawn here besides srcCopy, for a source and a
 *  destination of one depth: the Boolean modes and transparent. Native
 *  QuickDraw calls a routine for every pixel of these.
 *
 *  What each gives was read from QuickDraw's own results on random pixels
 *  (Mac OS 9.0.4). With direct pixels (16 and 32 bits) the modes work on the
 *  colour bits as if black were 1, and the bits above the colour (the top
 *  bit of 16, the top byte of 32) are not inverted: with M the colour bits,
 *    srcOr S & D, srcXor S ^ D ^ M, srcBic (S ^ M) | D, notSrcCopy S ^ M,
 *    notSrcOr (S ^ M) & D, notSrcXor S ^ D, notSrcBic S | D.
 *  With 8-bit pixels they work on the pixel values:
 *    srcOr S | D, srcXor S ^ D, srcBic ~S & D, notSrcOr ~S | D,
 *    notSrcXor ~(S ^ D), notSrcBic S & D;
 *  notSrcCopy is left to QuickDraw, which does not simply invert the value.
 *  Transparent copies the source pixels that differ from the background
 *  pixel, compared whole.
 */

enum {
	NQD_MODE_SRC_COPY = 0,
	NQD_MODE_NOT_SRC_COPY = 4,
	NQD_MODE_TRANSPARENT = 36
};

template< class T > static inline T nqd_get(const uint8_t *p) { T v; memcpy(&v, p, sizeof(T)); return v; }
template< class T > static inline void nqd_put(uint8_t *p, T v) { memcpy(p, &v, sizeof(T)); }

// One row, from the left, a pixel at a time: where the source and the
// destination share a row the caller has checked that this order is right
#define NQD_ROW(NAME, EXPR) \
template< class T > static void NAME(uint8_t *dst, const uint8_t *src, int n, T k) \
{ \
	for (int i = 0; i < n; i++, src += sizeof(T), dst += sizeof(T)) { \
		const T s = nqd_get<T>(src), d = nqd_get<T>(dst); \
		(void)d; (void)k; \
		nqd_put<T>(dst, (T)(EXPR)); \
	} \
}
NQD_ROW(nqd_row_and, s & d)
NQD_ROW(nqd_row_or, s | d)
NQD_ROW(nqd_row_xor, s ^ d)
NQD_ROW(nqd_row_xor_k, s ^ d ^ k)
NQD_ROW(nqd_row_not, s ^ k)
NQD_ROW(nqd_row_not_or, (s ^ k) | d)
NQD_ROW(nqd_row_not_and, (s ^ k) & d)
NQD_ROW(nqd_row_transparent, s == k ? d : s)
#undef NQD_ROW

// The row routine for a mode, or NULL when the mode is left to QuickDraw
template< class T > static void (*nqd_row_proc(int mode, bool indexed))(uint8_t *, const uint8_t *, int, T)
{
	if (mode == NQD_MODE_TRANSPARENT)
		return nqd_row_transparent<T>;
	if (indexed) {
		switch (mode) {
		case 1: return nqd_row_or<T>;
		case 2: return nqd_row_xor<T>;
		case 3: return nqd_row_not_and<T>;
		case 5: return nqd_row_not_or<T>;
		case 6: return nqd_row_xor_k<T>;
		case 7: return nqd_row_and<T>;
		}
		return NULL;
	}
	switch (mode) {
	case 1: return nqd_row_and<T>;
	case 2: return nqd_row_xor_k<T>;
	case 3: return nqd_row_not_or<T>;
	case 4: return nqd_row_not<T>;
	case 5: return nqd_row_not_and<T>;
	case 6: return nqd_row_xor<T>;
	case 7: return nqd_row_or<T>;
	}
	return NULL;
}

// Is there a row routine for this mode at this depth (8, 16 or 32 bits)?
static inline bool nqd_mode_drawn(int mode, int depth)
{
	switch (depth) {
	case 8: return nqd_row_proc<uint8_t>(mode, true) != NULL;
	case 16: return nqd_row_proc<uint16_t>(mode, false) != NULL;
	case 32: return nqd_row_proc<uint32_t>(mode, false) != NULL;
	}
	return false;
}

// The colour bits of a pixel, the ones the modes invert, as they lie in
// guest memory
template< class T > static inline T nqd_colour_bits(void)
{
	static const uint8_t colour_bits[4][4] = { { 0xff }, { 0x7f, 0xff }, { 0 }, { 0x00, 0xff, 0xff, 0xff } };
	return nqd_get<T>(colour_bits[sizeof(T) - 1]);
}

// The constant a mode's row routine takes: the background pixel for
// transparent (BACK_PEN holds it, repeated to 32 bits), else the bits to
// invert
template< class T > static inline T nqd_row_const(int mode, const uint8_t *back_pen)
{
	if (mode == NQD_MODE_TRANSPARENT)
		return nqd_get<T>(back_pen);
	return nqd_colour_bits<T>();
}

template< class T > static void nqd_blit_rows(int mode, const uint8_t *back_pen, uint8_t *src, uint8_t *dst, int src_step, int dst_step, int width, int height)
{
	void (*row)(uint8_t *, const uint8_t *, int, T) = nqd_row_proc<T>(mode, sizeof(T) == 1);
	const T k = nqd_row_const<T>(mode, back_pen);
	for (int i = 0; i < height; i++) {
		row(dst, src, width, k);
		src += src_step;
		dst += dst_step;
	}
}


/*
 *  Rectangle inversion: of the colour bits only, as QuickDraw does it
 */

static inline void nqd_invert_rect(uint8_t *dest, int row_bytes, int pixel_bytes, int width, int height)
{
	for (int i = 0; i < height; i++) {
		switch (pixel_bytes) {
		case 1: nqd_row_not<uint8_t>(dest, dest, width, nqd_colour_bits<uint8_t>()); break;
		case 2: nqd_row_not<uint16_t>(dest, dest, width, nqd_colour_bits<uint16_t>()); break;
		case 4: nqd_row_not<uint32_t>(dest, dest, width, nqd_colour_bits<uint32_t>()); break;
		}
		dest += row_bytes;
	}
}


/*
 *  A copy of WIDTH by HEIGHT pixels between pixel maps of one depth. SRC
 *  and DST point at the first row to copy and the steps lead to the next
 *  (negative from the bottom up); the rows may overlap. MODE is srcCopy or
 *  one that nqd_mode_drawn() accepts.
 */

static inline void nqd_blit_rect(int mode, const uint8_t *back_pen, uint8_t *src, uint8_t *dst, int src_step, int dst_step, int pixel_bytes, int width, int height)
{
	if (mode != NQD_MODE_SRC_COPY) {
		switch (pixel_bytes) {
		case 1: nqd_blit_rows<uint8_t>(mode, back_pen, src, dst, src_step, dst_step, width, height); break;
		case 2: nqd_blit_rows<uint16_t>(mode, back_pen, src, dst, src_step, dst_step, width, height); break;
		case 4: nqd_blit_rows<uint32_t>(mode, back_pen, src, dst, src_step, dst_step, width, height); break;
		}
		return;
	}
	const int row_length = width * pixel_bytes;
	for (int i = 0; i < height; i++) {
		memmove(dst, src, row_length);
		src += src_step;
		dst += dst_step;
	}
}

#endif
